#include "scope_server.h"

#include "fs_scpi.h"
#include "gem0_driver.h"
#include "lwip/pbuf.h"
#include "lwip/stats.h"
#include "lwip/tcp.h"
#include "lwip/udp.h"
#include "timer.h"
#include "web_server.h"
#if defined(FREESCOPE_AMP_BUILD)
#include "amp_ipc.h"
#endif

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define MAX_CTRL_CLIENTS 4u
#define CTRL_TX_BUF_SIZE 2048u /* Power of 2 for zero-copy ring buffer. */
#define CTRL_TX_BUF_MASK (CTRL_TX_BUF_SIZE - 1u)
#define CTRL_IDLE_TIMEOUT_US 10000000ULL /* 10 s silence timeout. */
#define CTRL_LINE_TIMEOUT_US 10000000ULL /* 10 s absolute incomplete-line deadline (anti-trickle). */
#define WAVE_FRAME_BUF_SIZE (FREESCOPE_WAVE_HDR_BYTES + FREESCOPE_MAX_CHANNELS * FREESCOPE_MAX_DEPTH)
#define WAVE_RING_SLOTS 4u
#define UDP_PBUF_HEADROOM 64u
#define UDP_STATIC_FRAME_SIZE (UDP_PBUF_HEADROOM + FREESCOPE_WAVE_HDR_BYTES + FREESCOPE_UDP_MAX_PAYLOAD)
#define BENCH_SOURCE_CHUNK 65536u

typedef struct {
    struct tcp_pcb *pcb;
    uint8_t active;
    uint8_t aborted;
    uint64_t last_activity_cycles;
    uint64_t line_start_cycles;
    FreescopeLineAccumulator line_acc;
    char tx_buf[CTRL_TX_BUF_SIZE];
    uint32_t tx_ack_tail;
    uint32_t tx_send_head;
    uint32_t tx_write_head;
} CtrlClient;

typedef struct {
    size_t len;
    size_t sent;
    size_t acked;
} WaveTxSlotMeta;

static CtrlClient g_ctrl_clients[MAX_CTRL_CLIENTS];
static struct tcp_pcb *g_ctrl_listen = NULL;
static struct tcp_pcb *g_data_listen = NULL;
static struct tcp_pcb *g_data_client = NULL;
static struct udp_pcb *g_udp_pcb = NULL;
static ip_addr_t g_udp_peer_ip;

static FreescopeScopeConfig g_cfg;
static uint32_t g_stream_seq = 0u;
static uint32_t g_stream_frames_sent = 0u;
static uint32_t g_stream_frames_dropped = 0u;
static uint32_t g_udp_tx_frames = 0u;
static uint64_t g_udp_tx_bytes = 0u;

static uint64_t g_bench_sink_bytes = 0u;
static uint64_t g_bench_sink_start_cycles = 0u;
static uint64_t g_bench_sink_last_cycles = 0u;

static uint64_t g_bench_source_bytes = 0u;
static uint64_t g_bench_source_start_cycles = 0u;
static uint64_t g_bench_source_last_cycles = 0u;

static uint64_t g_next_stream_cycles = 0u;
static uint64_t g_teardown_armed_cycles = 0u;
static CtrlClient *g_teardown_cli = NULL;
static int g_teardown_reply_acked = 0;
static uint64_t g_net_work_us = 0u;
static uint64_t g_loop_total_us = 0u;
static FreescopeFsBackend g_scope_fs_backend;

void freescope_scope_server_set_fs_backend(const FreescopeFsBackend *backend)
{
    if (backend != NULL) g_scope_fs_backend = *backend;
    else memset(&g_scope_fs_backend, 0, sizeof(g_scope_fs_backend));
}

#if defined(FREESCOPE_AMP_BUILD)
static volatile FreescopeAmpIpc *g_amp_ipc =
    (volatile FreescopeAmpIpc *)(uintptr_t)0x0F000000u;
static uint32_t g_amp_command_seq;

static int is_amp_scope_command(const char *line)
{
    return strncmp(line, "ACQ:", 4u) == 0 || strncmp(line, "CH", 2u) == 0 ||
           strncmp(line, "TIM:", 4u) == 0 || strncmp(line, "TRIG:", 5u) == 0 ||
           strncmp(line, "UI:", 3u) == 0 || strncmp(line, "WAVES:", 6u) == 0 ||
           strncmp(line, "DISP:", 5u) == 0 || strncmp(line, "SPEC:", 5u) == 0 ||
           strncmp(line, "BUS:", 4u) == 0 || strncmp(line, "LINK:", 5u) == 0;
}

static size_t append_amp_text(char *out, size_t cap, size_t pos, const char *text)
{
    while (*text != '\0' && pos + 1u < cap) out[pos++] = *text++;
    if (cap != 0u) out[pos] = '\0';
    return pos;
}

static size_t append_amp_uint(char *out, size_t cap, size_t pos, uint32_t value)
{
    char digits[10];
    size_t count = 0u;
    do { digits[count++] = (char)('0' + value % 10u); value /= 10u; } while (value != 0u);
    while (count > 0u && pos + 1u < cap) out[pos++] = digits[--count];
    if (cap != 0u) out[pos] = '\0';
    return pos;
}

static size_t amp_generate_wave_frame(uint32_t seq, uint32_t timestamp_us,
                                      size_t max_payload, uint8_t version,
                                      uint8_t *out, size_t out_cap)
{
    FreescopeAmpWaveSlot wave;
    if (!freescope_amp_copy_latest_wave(g_amp_ipc, &wave) || wave.point_count == 0u || out == NULL)
        return 0u;
    uint32_t channels = freescope_active_channel_count(wave.channel_mask);
    if (channels == 0u) return 0u;
    uint32_t points = wave.point_count;
    if (points > FREESCOPE_AMP_POINTS) points = FREESCOPE_AMP_POINTS;
    if (max_payload != 0u && points * channels > max_payload) points = (uint32_t)(max_payload / channels);
    size_t header_bytes = version == FREESCOPE_WAVE_V2_VERSION ? FREESCOPE_WAVE_V2_HDR_BYTES : FREESCOPE_WAVE_HDR_BYTES;
    size_t payload_bytes = (size_t)points * channels;
    if (points == 0u || payload_bytes + header_bytes > out_cap) return 0u;

    size_t offset = 0u;
    for (uint32_t ch = 0u; ch < FREESCOPE_MAX_CHANNELS; ++ch) {
        if ((wave.channel_mask & (1u << ch)) == 0u) continue;
        for (uint32_t point = 0u; point < points; ++point)
            out[header_bytes + offset++] = (uint8_t)wave.samples[ch][point];
    }
    FreescopeWaveHeader header = {0};
    header.magic = FREESCOPE_WAVE_MAGIC;
    header.version = version;
    header.header_bytes = (uint16_t)header_bytes;
    header.seq = seq;
    header.timestamp_us = timestamp_us;
    header.channel_mask = wave.channel_mask;
    header.sample_format = 0u;
    header.flags = g_cfg.stream_crc_enabled ? 4u : 0u;
    header.point_count = points;
    header.payload_bytes = (uint32_t)payload_bytes;
    header.payload_crc32 = g_cfg.stream_crc_enabled ? freescope_crc32(out + header_bytes, payload_bytes) : 0u;
    if (version != FREESCOPE_WAVE_V2_VERSION)
        return freescope_pack_wave_header(&header, out, out_cap) == FREESCOPE_WAVE_HDR_BYTES
            ? header_bytes + payload_bytes : 0u;

    FreescopeWaveMetaV2 meta = {0};
    meta.sample_rate_hz = wave.sample_rate_hz;
    meta.timebase_ns_div = wave.timebase_ns_div;
    meta.trig_level_uv = wave.trig_level_uv;
    meta.acq_mode = wave.acq_mode;
    meta.trig_source = wave.trig_source;
    meta.trig_edge = wave.trig_edge;
    for (uint32_t ch = 0u; ch < FREESCOPE_MAX_CHANNELS; ++ch) {
        meta.volts_per_div_uv[ch] = wave.volts_per_div_uv[ch];
        meta.offset_uv[ch] = wave.offset_uv[ch];
        meta.ch_coupling[ch] = wave.ch_coupling[ch];
    }
    return freescope_pack_wave_header_v2(&header, &meta, out, out_cap) == header_bytes
        ? header_bytes + payload_bytes : 0u;
}
#endif

FreescopeScopeConfig *freescope_scope_server_config(void) { return &g_cfg; }

size_t freescope_scope_server_handle_command(const char *line, char *out, size_t out_cap)
{
    if (freescope_is_fs_scpi_command(line)) {
        return freescope_fs_handle_scpi(&g_scope_fs_backend, line, out, out_cap);
    }
#if defined(FREESCOPE_AMP_BUILD)
    if (strcmp(line, "STATE?") == 0) {
        FreescopeAmpWaveSlot wave;
        if (!freescope_amp_copy_latest_wave(g_amp_ipc, &wave)) return 0u;
        size_t length = 0u;
        while (length + 2u < out_cap && wave.state_json[length] != '\0') {
            out[length] = wave.state_json[length];
            ++length;
        }
        if (length + 1u < out_cap) out[length++] = '\n';
        out[length] = '\0';
        return length;
    }
    if (strcmp(line, "REF?") == 0) {
        FreescopeAmpRefSnapshot ref;
        uint32_t gen = 0u;
        if (!freescope_amp_ref_copy(g_amp_ipc, &ref, &gen) || !ref.valid) {
            static const char kNone[] = "NONE\n";
            if (out_cap < sizeof(kNone)) return 0u;
            memcpy(out, kNone, sizeof(kNone));
            return sizeof(kNone) - 1u;
        }
        uint64_t vs_bits = 0u, t0_bits = 0u, sp_bits = 0u;
        uint32_t vd_bits = 0u, sd_bits = 0u;
        memcpy(&vs_bits, &ref.voltage_scale, sizeof(vs_bits));
        memcpy(&t0_bits, &ref.start_time, sizeof(t0_bits));
        memcpy(&sp_bits, &ref.span_seconds, sizeof(sp_bits));
        memcpy(&vd_bits, &ref.volts_per_div, sizeof(vd_bits));
        memcpy(&sd_bits, &ref.sec_per_div, sizeof(sd_bits));
        /* Fixed exact length: "R c p i " (8) + gen (9) + 3*(16+1) + 2*(8+1) + 512 + "\n\0" = 600 bytes */
        if (out_cap < 86u + FREESCOPE_AMP_REF_SAMPLES * 4u + 2u) return 0u;
        static const char kHex[] = "0123456789ABCDEF";
        size_t pos = 0u;
        out[pos++] = 'R'; out[pos++] = ' ';
        out[pos++] = (char)('0' + (ref.channel < 5u ? ref.channel : 0u)); out[pos++] = ' ';
        out[pos++] = ref.peak_mode ? '1' : '0'; out[pos++] = ' ';
        out[pos++] = ref.inverted ? '1' : '0'; out[pos++] = ' ';
        for (int sh = 28; sh >= 0; sh -= 4) out[pos++] = kHex[(ref.ref_generation >> sh) & 0xFu];
        out[pos++] = ' ';
        uint64_t f64[3] = {vs_bits, t0_bits, sp_bits};
        for (size_t k = 0u; k < 3u; ++k) {
            for (int sh = 60; sh >= 0; sh -= 4) out[pos++] = kHex[(f64[k] >> sh) & 0xFu];
            out[pos++] = ' ';
        }
        uint32_t f32[2] = {vd_bits, sd_bits};
        for (size_t k = 0u; k < 2u; ++k) {
            for (int sh = 28; sh >= 0; sh -= 4) out[pos++] = kHex[(f32[k] >> sh) & 0xFu];
            out[pos++] = ' ';
        }
        for (size_t i = 0u; i < FREESCOPE_AMP_REF_SAMPLES; ++i) {
            uint16_t u = (uint16_t)ref.samples[i];
            out[pos++] = kHex[(u >> 12) & 0xFu];
            out[pos++] = kHex[(u >> 8) & 0xFu];
            out[pos++] = kHex[(u >> 4) & 0xFu];
            out[pos++] = kHex[u & 0xFu];
        }
        out[pos++] = '\n';
        out[pos] = '\0';
        return pos;
    }
    if (is_amp_scope_command(line)) {
        if (strlen(line) >= FREESCOPE_AMP_COMMAND_BYTES) {
            const char too_long[] = "ERR command too long\n";
            size_t n = sizeof(too_long) - 1u;
            if (n >= out_cap) n = out_cap == 0u ? 0u : out_cap - 1u;
            if (n != 0u) memcpy(out, too_long, n);
            if (out_cap != 0u) out[n] = '\0';
            return n;
        }
        uint32_t seq = ++g_amp_command_seq;
        if (!freescope_amp_command_push(g_amp_ipc, seq, line)) {
            const char busy[] = "ERR command queue full\n";
            size_t n = sizeof(busy) - 1u;
            if (n >= out_cap) n = out_cap == 0u ? 0u : out_cap - 1u;
            if (n != 0u) memcpy(out, busy, n);
            if (out_cap != 0u) out[n] = '\0';
            return n;
        }
        uint64_t start = freescope_timer_cycles();
        uint64_t timeout = strncmp(line, "WAVES:", 6u) == 0
            ? (uint64_t)freescope_timer_hz()
            : (((uint64_t)freescope_timer_hz() * 3u) / 20u);
        while (g_amp_ipc->resp_seq != seq && freescope_timer_cycles() - start < timeout) { }
        if (g_amp_ipc->resp_seq != seq) {
            const char timeout_text[] = "ERR CPU0 timeout\n";
            size_t n = sizeof(timeout_text) - 1u;
            if (n >= out_cap) n = out_cap == 0u ? 0u : out_cap - 1u;
            if (n != 0u) memcpy(out, timeout_text, n);
            if (out_cap != 0u) out[n] = '\0';
            return n;
        }
        freescope_amp_dmb();
        size_t n = 0u;
        while (n + 1u < out_cap && g_amp_ipc->resp[n] != '\0') {
            out[n] = g_amp_ipc->resp[n];
            ++n;
        }
        if (out_cap != 0u) out[n] = '\0';
        return n;
    }
#endif
    FreescopeServerTelemetry tel;
    freescope_scope_server_get_telemetry(&tel);
    size_t response_length = freescope_proto_handle_command(&g_cfg, &tel, line, out, out_cap);
#if defined(FREESCOPE_AMP_BUILD)
    if (strcmp(line, "SYST:STAT?") == 0 && response_length > 0u && response_length < out_cap &&
        out[response_length - 1u] == '\n') {
        const size_t prefix_length = response_length - 1u;
        size_t pos = append_amp_text(out, out_cap, prefix_length, " cpu0_ui_fps=");
        pos = append_amp_uint(out, out_cap, pos, g_amp_ipc->ui_fps_milli / 1000u);
        pos = append_amp_text(out, out_cap, pos, " cpu0_model_revision=");
        pos = append_amp_uint(out, out_cap, pos, g_amp_ipc->model_revision);
        pos = append_amp_text(out, out_cap, pos, " steady_heap_allocs=");
        pos = append_amp_uint(out, out_cap, pos, g_amp_ipc->steady_heap_allocs);
        pos = append_amp_text(out, out_cap, pos, "\n");
        response_length = pos;
    }
#endif
    return response_length;
}

/* Static zero-copy TCP waveform ring buffers (ACK-tracked, zero payload heap copy). */
static uint8_t g_wave_slots[WAVE_RING_SLOTS][WAVE_FRAME_BUF_SIZE]
    __attribute__((section(".dma_buf"), aligned(64)));
static WaveTxSlotMeta g_wave_meta[WAVE_RING_SLOTS];
static uint32_t g_wave_ack_idx = 0u;
static uint32_t g_wave_send_idx = 0u;
static uint32_t g_wave_prod_idx = 0u;
static uint32_t g_wave_slots_used = 0u;

/* Static zero-allocation UDP custom pbuf + backing buffer with transport/IP/ETH headroom. */
static struct pbuf_custom g_udp_pbuf_custom;
static uint8_t g_udp_frame_buf[UDP_STATIC_FRAME_SIZE]
    __attribute__((section(".dma_buf"), aligned(64)));

/* Static pattern buffer for zero-copy BENCH:SOURCE throughput testing. */
static uint8_t g_source_buf[BENCH_SOURCE_CHUNK] __attribute__((section(".dma_buf"), aligned(64)));

static void udp_static_pbuf_free(struct pbuf *p)
{
    (void)p;
}

static uint64_t cycles_to_us(uint64_t cycles)
{
    return freescope_cycles_to_us(cycles, freescope_timer_hz());
}

static void reset_wave_ring(void)
{
    memset(g_wave_meta, 0, sizeof(g_wave_meta));
    g_wave_ack_idx = 0u;
    g_wave_send_idx = 0u;
    g_wave_prod_idx = 0u;
    g_wave_slots_used = 0u;
}

static uint32_t active_ctrl_count(void)
{
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < MAX_CTRL_CLIENTS; ++i) {
        if (g_ctrl_clients[i].active) {
            ++n;
        }
    }
    return n;
}

void freescope_scope_server_set_work_stats(uint64_t net_work_us, uint64_t loop_total_us)
{
    g_net_work_us = net_work_us;
    g_loop_total_us = loop_total_us;
}

void freescope_scope_server_get_telemetry(FreescopeServerTelemetry *out)
{
    FreescopeGem0Stats gem;
    freescope_gem0_read_stats(&gem);
    memset(out, 0, sizeof(*out));
    out->phy_addr = gem.phy_addr;
    out->phy_id = gem.phy_id;
    out->link_speed_mbps = gem.link_speed_mbps;
    out->full_duplex = gem.full_duplex;
    out->uptime_ms = (uint32_t)(cycles_to_us(freescope_timer_cycles()) / 1000ULL);
    out->irq_count = gem.irq_count;
    out->rx_frames = gem.rx_frames;
    out->tx_frames = gem.tx_frames;
    out->rx_drops = gem.rx_drops;
    out->tx_drops = gem.tx_drops;
    out->rx_bytes = gem.rx_bytes;
    out->tx_bytes = gem.tx_bytes;
    out->hw_fcs_errors = gem.hw_fcs_errors;
    out->hw_align_errors = gem.hw_align_errors;
    out->hw_rx_res_errors = gem.hw_rx_res_errors;
    out->hw_rx_overruns = gem.hw_rx_overruns;
    out->hw_tx_underruns = gem.hw_tx_underruns;
    out->ctrl_clients = active_ctrl_count();
    out->stream_clients = (g_data_client != NULL) ? 1u : 0u;
    out->stream_frames = g_stream_frames_sent;
    out->stream_drops = g_stream_frames_dropped;
    out->bench_sink_bytes = g_bench_sink_bytes;
    out->bench_sink_us = (g_bench_sink_last_cycles > g_bench_sink_start_cycles)
                             ? (uint32_t)cycles_to_us(g_bench_sink_last_cycles -
                                                      g_bench_sink_start_cycles)
                             : 0u;
    out->bench_source_bytes = g_bench_source_bytes;
    out->bench_source_us = (g_bench_source_last_cycles > g_bench_source_start_cycles)
                               ? (uint32_t)cycles_to_us(g_bench_source_last_cycles -
                                                        g_bench_source_start_cycles)
                               : 0u;
    out->udp_tx_frames = g_udp_tx_frames;
    out->udp_tx_bytes = g_udp_tx_bytes;
    out->lwip_mem_err = (uint32_t)lwip_stats.mem.err;
    out->lwip_mem_max = (uint32_t)lwip_stats.mem.max;
    out->lwip_pbuf_err = (uint32_t)lwip_stats.memp[MEMP_PBUF_POOL]->err;
    out->lwip_seg_err = (uint32_t)lwip_stats.memp[MEMP_TCP_SEG]->err;
    uint32_t other_pool_err = 0u;
    for (uint32_t i = 0u; i < (uint32_t)MEMP_MAX; ++i) {
        if (i != (uint32_t)MEMP_PBUF_POOL && i != (uint32_t)MEMP_TCP_SEG &&
            lwip_stats.memp[i] != NULL) {
            other_pool_err += (uint32_t)lwip_stats.memp[i]->err;
        }
    }
    out->lwip_other_pool_err = other_pool_err;
    out->net_work_us = g_net_work_us;
    out->loop_total_us = g_loop_total_us;
    freescope_web_server_get_stats(&out->web_http_requests, &out->ws_clients,
                                   &out->ws_frames_sent, &out->ws_frames_dropped);
}

static int ctrl_close_client(CtrlClient *cli)
{
    if (cli == NULL || !cli->active) {
        return 0;
    }
    struct tcp_pcb *pcb = cli->pcb;
    /* If lwIP still holds unacked no-copy references into cli->tx_buf, we MUST abort
       synchronously before releasing this slot for reuse to prevent stale retransmit corruption. */
    int has_unacked = (cli->tx_send_head != cli->tx_ack_tail);
    cli->pcb = NULL;
    cli->active = 0u;
    cli->line_start_cycles = 0u;
    cli->tx_ack_tail = 0u;
    cli->tx_send_head = 0u;
    cli->tx_write_head = 0u;
    freescope_line_accum_init(&cli->line_acc);
    if (pcb != NULL) {
        tcp_arg(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_sent(pcb, NULL);
        tcp_err(pcb, NULL);
        tcp_poll(pcb, NULL, 0u);
        if (has_unacked || tcp_close(pcb) != ERR_OK) {
            tcp_abort(pcb);
            cli->aborted = 1u;
            return 1;
        }
    }
    return 0;
}

static void ctrl_flush_tx(CtrlClient *cli)
{
    if (cli == NULL || !cli->active || cli->pcb == NULL) {
        return;
    }
    int sent_any = 0;
    while (cli->tx_write_head != cli->tx_send_head) {
        u16_t avail = tcp_sndbuf(cli->pcb);
        if (avail == 0u) {
            break;
        }
        uint32_t pending = cli->tx_write_head - cli->tx_send_head;
        uint32_t pos = cli->tx_send_head & CTRL_TX_BUF_MASK;
        uint32_t contig = CTRL_TX_BUF_SIZE - pos;
        uint32_t chunk = (pending < contig) ? pending : contig;
        if (chunk > (uint32_t)avail) {
            chunk = (uint32_t)avail;
        }
        if (chunk > 0xFFFFu) {
            chunk = 0xFFFFu;
        }
        /* Zero-copy write from ACK-tracked static ring buffer (no PBUF_RAM payload copy). */
        err_t err = tcp_write(cli->pcb, cli->tx_buf + pos, (u16_t)chunk, 0u);
        if (err != ERR_OK) {
            break;
        }
        cli->tx_send_head += chunk;
        sent_any = 1;
    }
    if (sent_any) {
        tcp_output(cli->pcb);
    }
}

static void ctrl_queue_response(CtrlClient *cli, const char *resp, size_t resp_len)
{
    if (cli == NULL || !cli->active || cli->pcb == NULL || resp_len == 0u) {
        return;
    }
    uint32_t used = cli->tx_write_head - cli->tx_ack_tail;
    if (used > CTRL_TX_BUF_SIZE || resp_len > (size_t)(CTRL_TX_BUF_SIZE - used)) {
        /* Explicit backpressure protection: close client rather than overwriting unacked data. */
        (void)ctrl_close_client(cli);
        return;
    }
    uint32_t pos = cli->tx_write_head & CTRL_TX_BUF_MASK;
    uint32_t first = CTRL_TX_BUF_SIZE - pos;
    if (first > (uint32_t)resp_len) {
        first = (uint32_t)resp_len;
    }
    memcpy(cli->tx_buf + pos, resp, first);
    if (resp_len > (size_t)first) {
        memcpy(cli->tx_buf, resp + first, resp_len - (size_t)first);
    }
    cli->tx_write_head += (uint32_t)resp_len;
    ctrl_flush_tx(cli);
}

static void on_ctrl_line(const char *line, int line_status, void *ctx)
{
    CtrlClient *cli = (CtrlClient *)ctx;
    if (cli == NULL || !cli->active || cli->pcb == NULL) {
        return;
    }
    cli->line_start_cycles = 0u;

    char resp[FREESCOPE_CTRL_RESP_MAX];
    size_t resp_len = 0u;
    if (line_status == FREESCOPE_LINE_ERR_OVERFLOW) {
        static const char k_err[] = "ERR LINE_TOO_LONG\n";
        memcpy(resp, k_err, sizeof(k_err));
        resp_len = sizeof(k_err) - 1u;
    } else if (line_status == FREESCOPE_LINE_ERR_INVALID_CHAR) {
        static const char k_err[] = "ERR INVALID_LINE\n";
        memcpy(resp, k_err, sizeof(k_err));
        resp_len = sizeof(k_err) - 1u;
    } else {
        uint8_t prev_sink = g_cfg.bench_sink_enabled;
        uint32_t prev_src = g_cfg.bench_source_remaining;
        FreescopeStreamTransport prev_stream = g_cfg.stream_transport;

        FreescopeServerTelemetry tel;
        freescope_scope_server_get_telemetry(&tel);
        resp_len = freescope_scope_server_handle_command(line, resp, sizeof(resp));

        /* Remember control peer IP as UDP waveform destination. */
        if (g_cfg.stream_transport == FS_STREAM_UDP && prev_stream != FS_STREAM_UDP) {
            ip_addr_copy(g_udp_peer_ip, cli->pcb->remote_ip);
            g_udp_tx_frames = 0u;
            g_udp_tx_bytes = 0u;
            g_stream_seq = 0u;
            g_next_stream_cycles = freescope_timer_cycles();
        }
        if (g_cfg.stream_transport == FS_STREAM_TCP && prev_stream != FS_STREAM_TCP) {
            g_stream_seq = 0u;
            g_next_stream_cycles = freescope_timer_cycles();
        }
        if (g_cfg.bench_sink_enabled && !prev_sink) {
            g_bench_sink_bytes = 0u;
            g_bench_sink_start_cycles = 0u;
            g_bench_sink_last_cycles = 0u;
        }
        if (g_cfg.bench_source_remaining > 0u && prev_src == 0u) {
            g_bench_source_bytes = 0u;
            g_bench_source_start_cycles = freescope_timer_cycles();
            g_bench_source_last_cycles = g_bench_source_start_cycles;
        }
        if (g_cfg.teardown_requested && g_teardown_armed_cycles == 0u) {
            g_teardown_armed_cycles = freescope_timer_cycles();
            g_teardown_cli = cli;
            g_teardown_reply_acked = 0;
        }
    }

    ctrl_queue_response(cli, resp, resp_len);
}

static err_t ctrl_sent_cb(void *arg, struct tcp_pcb *tpcb, u16_t len)
{
    (void)tpcb;
    CtrlClient *cli = (CtrlClient *)arg;
    if (cli == NULL || !cli->active) {
        return ERR_OK;
    }
    uint32_t in_flight = cli->tx_send_head - cli->tx_ack_tail;
    uint32_t acked = ((uint32_t)len <= in_flight) ? (uint32_t)len : in_flight;
    cli->tx_ack_tail += acked;
    cli->last_activity_cycles = freescope_timer_cycles();
    if (cli == g_teardown_cli && cli->tx_write_head == cli->tx_ack_tail) {
        g_teardown_reply_acked = 1;
    }
    ctrl_flush_tx(cli);
    return ERR_OK;
}

static err_t ctrl_poll_cb(void *arg, struct tcp_pcb *tpcb)
{
    (void)tpcb;
    CtrlClient *cli = (CtrlClient *)arg;
    if (cli == NULL || !cli->active) {
        return ERR_OK;
    }
    uint64_t now = freescope_timer_cycles();
    uint64_t idle_us = cycles_to_us(now - cli->last_activity_cycles);
    int has_partial = cli->line_acc.has_pending != 0u;
    int line_expired = (has_partial && cli->line_start_cycles != 0u &&
                        cycles_to_us(now - cli->line_start_cycles) >= CTRL_LINE_TIMEOUT_US);
    if (idle_us >= CTRL_IDLE_TIMEOUT_US || line_expired) {
        int aborted = ctrl_close_client(cli);
        cli->aborted = 0u;
        return aborted ? ERR_ABRT : ERR_OK;
    }
    ctrl_flush_tx(cli);
    return ERR_OK;
}

static err_t ctrl_recv_cb(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err)
{
    CtrlClient *cli = (CtrlClient *)arg;
    if (cli == NULL || err != ERR_OK) {
        if (p != NULL) {
            pbuf_free(p);
        }
        if (cli != NULL) {
            int aborted = ctrl_close_client(cli);
            cli->aborted = 0u;
            return aborted ? ERR_ABRT : ERR_OK;
        }
        tcp_abort(tpcb);
        return ERR_ABRT;
    }
    if (p == NULL) {
        int aborted = ctrl_close_client(cli);
        cli->aborted = 0u;
        return aborted ? ERR_ABRT : ERR_OK;
    }

    uint64_t now = freescope_timer_cycles();
    cli->last_activity_cycles = now;
    if (cli->line_start_cycles == 0u) {
        cli->line_start_cycles = now;
    }
    cli->aborted = 0u;
    u16_t tot_len = p->tot_len;

    struct pbuf *q = p;
    while (q != NULL && cli->active) {
        freescope_line_accum_feed(&cli->line_acc, (const uint8_t *)q->payload, (size_t)q->len,
                                  on_ctrl_line, cli);
        q = q->next;
    }
    pbuf_free(p);

    if (cli->aborted) {
        cli->aborted = 0u;
        return ERR_ABRT;
    }
    if (cli->active) {
        if (cli->line_acc.has_pending == 0u) {
            cli->line_start_cycles = 0u;
        } else if (cli->line_start_cycles == 0u) {
            cli->line_start_cycles = now;
        }
        tcp_recved(tpcb, tot_len);
    }
    return ERR_OK;
}

static void ctrl_err_cb(void *arg, err_t err)
{
    (void)err;
    CtrlClient *cli = (CtrlClient *)arg;
    if (cli != NULL) {
        cli->pcb = NULL;
        cli->active = 0u;
        cli->aborted = 0u;
        cli->line_start_cycles = 0u;
        cli->tx_ack_tail = 0u;
        cli->tx_send_head = 0u;
        cli->tx_write_head = 0u;
        freescope_line_accum_init(&cli->line_acc);
    }
}

static err_t ctrl_accept_cb(void *arg, struct tcp_pcb *newpcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || newpcb == NULL) {
        return ERR_VAL;
    }
    CtrlClient *slot = NULL;
    for (uint32_t i = 0u; i < MAX_CTRL_CLIENTS; ++i) {
        if (!g_ctrl_clients[i].active) {
            slot = &g_ctrl_clients[i];
            break;
        }
    }
    if (slot == NULL) {
        tcp_abort(newpcb);
        return ERR_ABRT;
    }
    slot->pcb = newpcb;
    slot->active = 1u;
    slot->aborted = 0u;
    slot->last_activity_cycles = freescope_timer_cycles();
    slot->line_start_cycles = 0u;
    slot->tx_ack_tail = 0u;
    slot->tx_send_head = 0u;
    slot->tx_write_head = 0u;
    freescope_line_accum_init(&slot->line_acc);

    tcp_nagle_disable(newpcb);
    ip_set_option(newpcb, SOF_KEEPALIVE);
    tcp_arg(newpcb, slot);
    tcp_recv(newpcb, ctrl_recv_cb);
    tcp_sent(newpcb, ctrl_sent_cb);
    tcp_err(newpcb, ctrl_err_cb);
    tcp_poll(newpcb, ctrl_poll_cb, 2u);
    return ERR_OK;
}

static int data_close_client(void)
{
    struct tcp_pcb *pcb = g_data_client;
    int has_unacked_wave = (g_wave_slots_used > 0u);
    g_data_client = NULL;
    int aborted = 0;
    if (pcb != NULL) {
        tcp_arg(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_sent(pcb, NULL);
        tcp_err(pcb, NULL);
        /* If lwIP still holds unacked no-copy references into g_wave_slots[], abort
           synchronously BEFORE resetting g_wave_slots so no future connection can overwrite
           data still pending retransmission on the old PCB. */
        if (has_unacked_wave || tcp_close(pcb) != ERR_OK) {
            tcp_abort(pcb);
            aborted = 1;
        }
    }
    reset_wave_ring();
    return aborted;
}

static uint32_t pump_tcp_bench_source(void)
{
    if (g_data_client == NULL || g_cfg.bench_source_remaining == 0u) {
        return 0u;
    }
    uint32_t queued_any = 0u;
    while (g_cfg.bench_source_remaining > 0u) {
        u16_t avail = tcp_sndbuf(g_data_client);
        if (avail < TCP_MSS && avail < g_cfg.bench_source_remaining) {
            break;
        }
        uint32_t chunk = g_cfg.bench_source_remaining;
        if (chunk > (uint32_t)avail) {
            chunk = (uint32_t)avail;
        }
        if (chunk > BENCH_SOURCE_CHUNK) {
            chunk = BENCH_SOURCE_CHUNK;
        }
        if (chunk > 0xFFFFu) {
            chunk = 0xFFFFu;
        }
        /* Zero-copy write from static immutable DDR pattern buffer. */
        err_t err = tcp_write(g_data_client, g_source_buf, (u16_t)chunk, 0u);
        if (err != ERR_OK) {
            break;
        }
        g_cfg.bench_source_remaining -= chunk;
        g_bench_source_bytes += (uint64_t)chunk;
        g_bench_source_last_cycles = freescope_timer_cycles();
        queued_any = 1u;
    }
    if (queued_any != 0u) {
        tcp_output(g_data_client);
    }
    return queued_any;
}

static uint32_t pump_tcp_wave_stream(void)
{
    if (g_data_client == NULL || g_cfg.stream_transport != FS_STREAM_TCP) {
        return 0u;
    }
    uint32_t did_work = 0u;
    uint64_t now = freescope_timer_cycles();
    uint64_t interval =
        (uint64_t)freescope_timer_hz() / (uint64_t)((g_cfg.stream_fps > 0u) ? g_cfg.stream_fps : 1u);

    /* Produce next frame into an ACKed free slot if pacing interval elapsed. */
    if (g_wave_slots_used < WAVE_RING_SLOTS && now >= g_next_stream_cycles) {
        uint32_t idx = g_wave_prod_idx;
        uint32_t ts_us = (uint32_t)cycles_to_us(now);
#if defined(FREESCOPE_AMP_BUILD)
        size_t len = amp_generate_wave_frame(g_stream_seq, ts_us, 0u, FREESCOPE_WAVE_VERSION,
                                             g_wave_slots[idx], WAVE_FRAME_BUF_SIZE);
#else
        size_t len = freescope_generate_wave_frame(&g_cfg, g_stream_seq, ts_us, 0u,
                                                   g_wave_slots[idx], WAVE_FRAME_BUF_SIZE);
#endif
        did_work = 1u;
        if (len == 0u) {
            ++g_stream_frames_dropped;
        } else {
            g_wave_meta[idx].len = len;
            g_wave_meta[idx].sent = 0u;
            g_wave_meta[idx].acked = 0u;
            g_wave_prod_idx = (idx + 1u) % WAVE_RING_SLOTS;
            ++g_wave_slots_used;
            ++g_stream_seq;
            g_next_stream_cycles = now + interval;
        }
    }

    uint32_t queued_any = 0u;
    while (g_wave_send_idx != g_wave_prod_idx ||
           (g_wave_slots_used == WAVE_RING_SLOTS && g_wave_meta[g_wave_send_idx].sent < g_wave_meta[g_wave_send_idx].len)) {
        WaveTxSlotMeta *m = &g_wave_meta[g_wave_send_idx];
        if (m->sent >= m->len) {
            break;
        }
        u16_t avail = tcp_sndbuf(g_data_client);
        size_t rem = m->len - m->sent;
        if (avail == 0u || (avail < TCP_MSS && avail < rem)) {
            break;
        }
        size_t chunk = (rem < (size_t)avail) ? rem : (size_t)avail;
        if (chunk > 0xFFFFu) {
            chunk = 0xFFFFu;
        }
        /* Zero-copy write from ACK-tracked static DDR wave slot (no PBUF_RAM payload copy). */
        err_t err = tcp_write(g_data_client, g_wave_slots[g_wave_send_idx] + m->sent,
                              (u16_t)chunk, 0u);
        if (err != ERR_OK) {
            break;
        }
        m->sent += chunk;
        queued_any = 1u;
        if (m->sent >= m->len) {
            g_wave_send_idx = (g_wave_send_idx + 1u) % WAVE_RING_SLOTS;
            ++g_stream_frames_sent;
        }
    }
    if (queued_any != 0u) {
        tcp_output(g_data_client);
        did_work = 1u;
    }
    return did_work;
}

static uint32_t pump_udp_wave_stream(void)
{
    if (g_udp_pcb == NULL || g_cfg.stream_transport != FS_STREAM_UDP) {
        return 0u;
    }
    uint64_t now = freescope_timer_cycles();
    if (now < g_next_stream_cycles) {
        return 0u;
    }
    uint64_t interval =
        (uint64_t)freescope_timer_hz() / (uint64_t)((g_cfg.stream_fps > 0u) ? g_cfg.stream_fps : 1u);
    g_next_stream_cycles = now + interval;

    uint32_t ts_us = (uint32_t)cycles_to_us(now);
    uint8_t *payload_dst = g_udp_frame_buf + UDP_PBUF_HEADROOM;
#if defined(FREESCOPE_AMP_BUILD)
    size_t len = amp_generate_wave_frame(g_stream_seq, ts_us, FREESCOPE_UDP_MAX_PAYLOAD,
                                         FREESCOPE_WAVE_VERSION, payload_dst,
                                         sizeof(g_udp_frame_buf) - UDP_PBUF_HEADROOM);
#else
    size_t len = freescope_generate_wave_frame(&g_cfg, g_stream_seq, ts_us,
                                               FREESCOPE_UDP_MAX_PAYLOAD, payload_dst,
                                               sizeof(g_udp_frame_buf) - UDP_PBUF_HEADROOM);
#endif
    if (len == 0u) {
        ++g_stream_frames_dropped;
        return 1u;
    }
    /* Zero dynamic allocation: wrap static DDR buffer (with headroom for ETH+IP+UDP headers). */
    g_udp_pbuf_custom.custom_free_function = udp_static_pbuf_free;
    struct pbuf *p = pbuf_alloced_custom(PBUF_TRANSPORT, (u16_t)len, PBUF_RAM,
                                         &g_udp_pbuf_custom, g_udp_frame_buf,
                                         (u16_t)sizeof(g_udp_frame_buf));
    if (p == NULL) {
        ++g_stream_frames_dropped;
        return 1u;
    }
    /* Ensure payload pointer aligns with our generated frame after header headroom. */
    if ((uint8_t *)p->payload != payload_dst) {
        memmove(p->payload, payload_dst, len);
    }
    err_t err = udp_sendto(g_udp_pcb, p, &g_udp_peer_ip, g_cfg.stream_udp_port);
    if (err == ERR_OK) {
        ++g_stream_seq;
        ++g_stream_frames_sent;
        ++g_udp_tx_frames;
        g_udp_tx_bytes += (uint64_t)len;
    } else {
        ++g_stream_frames_dropped;
    }
    pbuf_free(p);
    return 1u;
}

static err_t data_recv_cb(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err)
{
    (void)arg;
    if (err != ERR_OK || p == NULL) {
        if (p != NULL) {
            pbuf_free(p);
        }
        return data_close_client() ? ERR_ABRT : ERR_OK;
    }
    if (g_cfg.bench_sink_enabled) {
        uint64_t now = freescope_timer_cycles();
        if (g_bench_sink_start_cycles == 0u) {
            g_bench_sink_start_cycles = now;
        }
        g_bench_sink_bytes += (uint64_t)p->tot_len;
        g_bench_sink_last_cycles = now;
    }
    tcp_recved(tpcb, p->tot_len);
    pbuf_free(p);
    return ERR_OK;
}

static err_t data_sent_cb(void *arg, struct tcp_pcb *tpcb, u16_t len)
{
    (void)arg;
    (void)tpcb;
    size_t ack_rem = (size_t)len;
    while (ack_rem > 0u && g_wave_slots_used > 0u) {
        WaveTxSlotMeta *m = &g_wave_meta[g_wave_ack_idx];
        size_t unacked = (m->sent > m->acked) ? (m->sent - m->acked) : 0u;
        if (unacked == 0u) {
            break;
        }
        size_t take = (ack_rem < unacked) ? ack_rem : unacked;
        m->acked += take;
        ack_rem -= take;
        if (m->acked >= m->len) {
            m->len = 0u;
            m->sent = 0u;
            m->acked = 0u;
            g_wave_ack_idx = (g_wave_ack_idx + 1u) % WAVE_RING_SLOTS;
            --g_wave_slots_used;
        }
    }
    if (g_cfg.bench_source_remaining > 0u) {
        pump_tcp_bench_source();
    } else if (g_cfg.stream_transport == FS_STREAM_TCP) {
        pump_tcp_wave_stream();
    }
    return ERR_OK;
}

static void data_err_cb(void *arg, err_t err)
{
    (void)arg;
    (void)err;
    g_data_client = NULL;
    reset_wave_ring();
}

static err_t data_accept_cb(void *arg, struct tcp_pcb *newpcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || newpcb == NULL) {
        return ERR_VAL;
    }
    if (g_data_client != NULL) {
        /* Replace stale data client cleanly (newpcb is unaffected if old client aborts). */
        (void)data_close_client();
    }
    g_data_client = newpcb;
    reset_wave_ring();

    tcp_nagle_disable(newpcb);
    tcp_arg(newpcb, NULL);
    tcp_recv(newpcb, data_recv_cb);
    tcp_sent(newpcb, data_sent_cb);
    tcp_err(newpcb, data_err_cb);
    return ERR_OK;
}

int freescope_scope_server_init(void)
{
    memset(g_ctrl_clients, 0, sizeof(g_ctrl_clients));
    freescope_scope_config_init(&g_cfg);
    g_stream_seq = 0u;
    g_stream_frames_sent = 0u;
    g_stream_frames_dropped = 0u;
    g_udp_tx_frames = 0u;
    g_udp_tx_bytes = 0u;
    g_bench_sink_bytes = 0u;
    g_bench_source_bytes = 0u;
    g_teardown_armed_cycles = 0u;
    reset_wave_ring();

    for (size_t i = 0u; i < sizeof(g_source_buf); ++i) {
        g_source_buf[i] = (uint8_t)((i * 131u + 17u) & 0xFFu);
    }

    IP4_ADDR(&g_udp_peer_ip, 192, 168, 2, 10);

    struct tcp_pcb *ctrl = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (ctrl == NULL || tcp_bind(ctrl, IP_ANY_TYPE, FREESCOPE_CTRL_PORT) != ERR_OK) {
        if (ctrl != NULL) {
            tcp_abort(ctrl);
        }
        return 0;
    }
    g_ctrl_listen = tcp_listen_with_backlog(ctrl, 4u);
    if (g_ctrl_listen == NULL) {
        tcp_abort(ctrl);
        return 0;
    }
    tcp_accept(g_ctrl_listen, ctrl_accept_cb);

    struct tcp_pcb *data = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (data == NULL || tcp_bind(data, IP_ANY_TYPE, FREESCOPE_DATA_TCP_PORT) != ERR_OK) {
        if (data != NULL) {
            tcp_abort(data);
        }
        return 0;
    }
    g_data_listen = tcp_listen_with_backlog(data, 2u);
    if (g_data_listen == NULL) {
        tcp_abort(data);
        return 0;
    }
    tcp_accept(g_data_listen, data_accept_cb);

    g_udp_pcb = udp_new_ip_type(IPADDR_TYPE_V4);
    if (g_udp_pcb == NULL || udp_bind(g_udp_pcb, IP_ANY_TYPE, FREESCOPE_DATA_UDP_PORT) != ERR_OK) {
        if (g_udp_pcb != NULL) {
            udp_remove(g_udp_pcb);
            g_udp_pcb = NULL;
        }
        return 0;
    }

    return 1;
}

uint32_t freescope_scope_server_poll(void)
{
    if (g_cfg.bench_source_remaining > 0u) {
        return pump_tcp_bench_source();
    } else if (g_cfg.stream_transport == FS_STREAM_TCP) {
        return pump_tcp_wave_stream();
    } else if (g_cfg.stream_transport == FS_STREAM_UDP) {
        return pump_udp_wave_stream();
    }
    return 0u;
}

int freescope_scope_server_teardown_ready(void)
{
    if (!g_cfg.teardown_requested || g_teardown_armed_cycles == 0u) {
        return 0;
    }
    uint64_t elapsed_us = cycles_to_us(freescope_timer_cycles() - g_teardown_armed_cycles);
    /* Wait for explicit TCP ACK of "OK TEARDOWN\n" (via ctrl_sent_cb), with 1 s safety fallback. */
    if (g_teardown_reply_acked && elapsed_us >= 10000ULL) {
        return 1;
    }
    return (elapsed_us >= 1000000ULL) ? 1 : 0;
}

int freescope_scope_server_teardown_acked(void)
{
    return g_teardown_reply_acked;
}

void freescope_scope_server_teardown(void)
{
    data_close_client();
    for (uint32_t i = 0u; i < MAX_CTRL_CLIENTS; ++i) {
        ctrl_close_client(&g_ctrl_clients[i]);
    }
    if (g_data_listen != NULL) {
        tcp_close(g_data_listen);
        g_data_listen = NULL;
    }
    if (g_ctrl_listen != NULL) {
        tcp_close(g_ctrl_listen);
        g_ctrl_listen = NULL;
    }
    if (g_udp_pcb != NULL) {
        udp_remove(g_udp_pcb);
        g_udp_pcb = NULL;
    }
}
