#ifndef FREESCOPE_SCOPE_PROTO_H
#define FREESCOPE_SCOPE_PROTO_H

#include <stddef.h>
#include <stdint.h>

#define FREESCOPE_WAVE_MAGIC 0x46535746u /* Little-endian uint32 magic (wire bytes 46 57 53 46) */
#define FREESCOPE_WAVE_VERSION 1u
#define FREESCOPE_WAVE_HDR_BYTES 32u
#define FREESCOPE_WAVE_V2_VERSION 2u
#define FREESCOPE_WAVE_V2_HDR_BYTES 96u
#define FREESCOPE_MAX_CHANNELS 4u
#define FREESCOPE_MIN_DEPTH 64u
#define FREESCOPE_MAX_DEPTH 16384u
#define FREESCOPE_UDP_MAX_PAYLOAD 1408u
#define FREESCOPE_CTRL_LINE_MAX 256u
#define FREESCOPE_CTRL_RESP_MAX 1024u

typedef enum {
    FS_ACQ_STOP = 0,
    FS_ACQ_RUN = 1,
    FS_ACQ_SINGLE = 2
} FreescopeAcqMode;

typedef enum {
    FS_TRIG_RISE = 0,
    FS_TRIG_FALL = 1
} FreescopeTrigEdge;

typedef enum {
    FS_STREAM_NONE = 0,
    FS_STREAM_TCP = 1,
    FS_STREAM_UDP = 2
} FreescopeStreamTransport;

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t header_bytes;
    uint32_t seq;
    uint32_t timestamp_us;
    uint8_t channel_mask;
    uint8_t sample_format; /* 0 = int8 (+/-125), 1 = int16 LE (+/-25000) */
    uint16_t flags;        /* bit0=triggered, bit1=clipping, bit2=crc_valid */
    uint32_t point_count;
    uint32_t payload_bytes;
    uint32_t payload_crc32;
} FreescopeWaveHeader;

typedef struct {
    uint64_t sample_rate_hz;
    int64_t trigger_offset_ps;
    uint32_t timebase_ns_div;
    int32_t trig_level_uv;
    uint8_t acq_mode;
    uint8_t trig_source;
    uint8_t trig_edge;
    uint8_t reserved;
    uint32_t volts_per_div_uv[4];
    int32_t offset_uv[4];
    uint8_t ch_coupling[4];
    uint8_t meta_reserved[4];
} FreescopeWaveMetaV2;

typedef struct {
    FreescopeAcqMode acq_mode;
    uint32_t sample_rate_hz;
    uint32_t depth_points;
    uint8_t channel_mask; /* bit0..3 -> CH1..CH4 */
    int32_t trig_level_mv;
    FreescopeTrigEdge trig_edge;
    uint32_t volts_per_div_mv[4];
    int32_t offset_mv[4];
    uint8_t ch_coupling[4];
    uint32_t timebase_ns_div;
    uint8_t trig_source;
    uint8_t stream_crc_enabled;
    FreescopeStreamTransport stream_transport;
    uint32_t stream_fps;
    uint16_t stream_udp_port;
    uint8_t bench_sink_enabled;
    uint32_t bench_source_remaining;
    uint8_t teardown_requested;
} FreescopeScopeConfig;

typedef struct {
    uint32_t phy_addr;
    uint32_t phy_id;
    uint32_t link_speed_mbps;
    uint32_t full_duplex;
    uint32_t uptime_ms;
    uint32_t irq_count;
    uint32_t rx_frames;
    uint32_t tx_frames;
    uint32_t rx_drops;
    uint32_t tx_drops;
    uint64_t rx_bytes;
    uint64_t tx_bytes;
    uint32_t hw_fcs_errors;
    uint32_t hw_align_errors;
    uint32_t hw_rx_res_errors;
    uint32_t hw_rx_overruns;
    uint32_t hw_tx_underruns;
    uint32_t lwip_mem_err;
    uint32_t lwip_mem_max;
    uint32_t lwip_pbuf_err;
    uint32_t lwip_seg_err;
    uint32_t lwip_other_pool_err;
    uint64_t net_work_us;
    uint64_t loop_total_us;
    uint32_t ctrl_clients;
    uint32_t stream_clients;
    uint32_t stream_frames;
    uint32_t stream_drops;
    uint64_t bench_sink_bytes;
    uint32_t bench_sink_us;
    uint64_t bench_source_bytes;
    uint32_t bench_source_us;
    uint32_t udp_tx_frames;
    uint64_t udp_tx_bytes;
    uint32_t web_http_requests;
    uint32_t ws_clients;
    uint32_t ws_frames_sent;
    uint32_t ws_frames_dropped;
} FreescopeServerTelemetry;

#define FREESCOPE_LINE_OK 0
#define FREESCOPE_LINE_ERR_OVERFLOW 1
#define FREESCOPE_LINE_ERR_INVALID_CHAR 2

typedef struct {
    char buf[FREESCOPE_CTRL_LINE_MAX];
    size_t len;
    uint8_t overflowed;
    uint8_t bad_char;
    uint8_t has_pending;
} FreescopeLineAccumulator;

void freescope_scope_config_init(FreescopeScopeConfig *cfg);
void freescope_line_accum_init(FreescopeLineAccumulator *acc);

/* Feed bytes into line accumulator. Calls handler once per '\n'-terminated line
   (stripped of '\r'). Oversized lines or lines containing embedded NUL / disallowed
   control characters are discarded cleanly and reported via line_status once '\n' arrives. */
typedef void (*FreescopeLineCallback)(const char *line, int line_status, void *ctx);
void freescope_line_accum_feed(FreescopeLineAccumulator *acc, const uint8_t *data, size_t len,
                               FreescopeLineCallback cb, void *ctx);

/* Handle one SCPI-lite command line. Writes NUL-terminated response (ending with '\n')
   into out_buf and returns response byte length (excluding NUL). */
size_t freescope_proto_handle_command(FreescopeScopeConfig *cfg,
                                      const FreescopeServerTelemetry *telemetry,
                                      const char *line, char *out_buf, size_t out_cap);

/* Overflow-safe 64-bit cycle-to-microsecond conversion (safe beyond decades of uptime). */
uint64_t freescope_cycles_to_us(uint64_t cycles, uint32_t timer_hz);

/* IEEE 802.3 CRC32 (Ethernet polynomial 0xEDB88320). */
uint32_t freescope_crc32(const uint8_t *data, size_t len);

/* Count active channels in channel_mask (bit0..3). */
uint32_t freescope_active_channel_count(uint8_t channel_mask);

/* Serialize 32-byte little-endian waveform frame header. Returns 32 on success, 0 on error. */
size_t freescope_pack_wave_header(const FreescopeWaveHeader *hdr, uint8_t *out, size_t out_cap);

/* Deserialize 32-byte little-endian waveform frame header. Returns 1 on valid header, 0 otherwise. */
int freescope_unpack_wave_header(const uint8_t *in, size_t in_len, FreescopeWaveHeader *hdr);

/* Generate deterministic multi-channel int8 waveform frame (32B header + payload) into out_buf.
   If max_payload_bytes > 0, point_count is clamped so payload fits within max_payload_bytes.
   Returns total frame bytes written (32 + payload_bytes), or 0 if buffer is too small. */
size_t freescope_generate_wave_frame(const FreescopeScopeConfig *cfg, uint32_t seq,
                                     uint32_t timestamp_us, size_t max_payload_bytes,
                                     uint8_t *out_buf, size_t out_cap);

size_t freescope_pack_wave_header_v2(const FreescopeWaveHeader *hdr,
                                     const FreescopeWaveMetaV2 *meta,
                                     uint8_t *out, size_t out_cap);
int freescope_unpack_wave_header_v2(const uint8_t *in, size_t in_len,
                                    FreescopeWaveHeader *hdr, FreescopeWaveMetaV2 *meta);
size_t freescope_generate_wave_frame_v2(const FreescopeScopeConfig *cfg, uint32_t seq,
                                        uint32_t timestamp_us, size_t max_payload_bytes,
                                        uint8_t *out_buf, size_t out_cap);

#endif
