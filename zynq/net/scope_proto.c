#include "scope_proto.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static size_t str_len(const char *s)
{
    size_t n = 0u;
    while (s[n] != '\0') {
        ++n;
    }
    return n;
}

static char to_upper_ascii(char c)
{
    if (c >= 'a' && c <= 'z') {
        return (char)(c - ('a' - 'A'));
    }
    return c;
}

static int str_ieq(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        if (to_upper_ascii(*a) != to_upper_ascii(*b)) {
            return 0;
        }
        ++a;
        ++b;
    }
    return (*a == '\0' && *b == '\0') ? 1 : 0;
}

static int str_iprefix(const char *s, const char *prefix, const char **rest)
{
    while (*prefix != '\0') {
        if (*s == '\0' || to_upper_ascii(*s) != to_upper_ascii(*prefix)) {
            return 0;
        }
        ++s;
        ++prefix;
    }
    if (rest != NULL) {
        *rest = s;
    }
    return 1;
}

static const char *skip_spaces(const char *s)
{
    while (*s == ' ' || *s == '\t') {
        ++s;
    }
    return s;
}

static int parse_u32_token(const char *s, uint32_t *out, const char **next)
{
    s = skip_spaces(s);
    if (*s < '0' || *s > '9') {
        return 0;
    }
    uint32_t val = 0u;
    while (*s >= '0' && *s <= '9') {
        uint32_t digit = (uint32_t)(*s - '0');
        if (val > (0xFFFFFFFFu - digit) / 10u) {
            return 0;
        }
        val = val * 10u + digit;
        ++s;
    }
    if (*s != '\0' && *s != ' ' && *s != '\t') {
        return 0;
    }
    *out = val;
    if (next != NULL) {
        *next = skip_spaces(s);
    }
    return 1;
}

static int parse_i32_token(const char *s, int32_t *out, const char **next)
{
    s = skip_spaces(s);
    int neg = 0;
    if (*s == '-') {
        neg = 1;
        ++s;
    } else if (*s == '+') {
        ++s;
    }
    if (*s < '0' || *s > '9') {
        return 0;
    }
    uint32_t limit = neg ? 2147483648u : 2147483647u;
    uint32_t val = 0u;
    while (*s >= '0' && *s <= '9') {
        uint32_t digit = (uint32_t)(*s - '0');
        if (val > (limit - digit) / 10u) {
            return 0;
        }
        val = val * 10u + digit;
        ++s;
    }
    if (*s != '\0' && *s != ' ' && *s != '\t') {
        return 0;
    }
    if (neg) {
        *out = (val == 2147483648u) ? INT32_MIN : -(int32_t)val;
    } else {
        *out = (int32_t)val;
    }
    if (next != NULL) {
        *next = skip_spaces(s);
    }
    return 1;
}

typedef struct {
    char *buf;
    size_t cap;
    size_t pos;
} StrBuilder;

static void sb_init(StrBuilder *sb, char *buf, size_t cap)
{
    sb->buf = buf;
    sb->cap = cap;
    sb->pos = 0u;
    if (cap > 0u) {
        buf[0] = '\0';
    }
}

static void sb_putc(StrBuilder *sb, char c)
{
    if (sb->cap > 1u && sb->pos + 1u < sb->cap) {
        sb->buf[sb->pos++] = c;
        sb->buf[sb->pos] = '\0';
    }
}

static void sb_puts(StrBuilder *sb, const char *s)
{
    while (*s != '\0') {
        sb_putc(sb, *s++);
    }
}

static void sb_put_u64(StrBuilder *sb, uint64_t v)
{
    char tmp[24];
    size_t n = 0u;
    if (v == 0u) {
        sb_putc(sb, '0');
        return;
    }
    while (v > 0u && n < sizeof(tmp)) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0u) {
        sb_putc(sb, tmp[--n]);
    }
}

static void sb_put_i32(StrBuilder *sb, int32_t v)
{
    if (v < 0) {
        sb_putc(sb, '-');
        uint64_t mag = (v == INT32_MIN) ? 2147483648ULL : (uint64_t)(-v);
        sb_put_u64(sb, mag);
    } else {
        sb_put_u64(sb, (uint64_t)v);
    }
}

static void sb_put_hex32(StrBuilder *sb, uint32_t v)
{
    static const char hex[] = "0123456789abcdef";
    sb_puts(sb, "0x");
    for (int shift = 28; shift >= 0; shift -= 4) {
        sb_putc(sb, hex[(v >> (unsigned)shift) & 0xFu]);
    }
}

void freescope_scope_config_init(FreescopeScopeConfig *cfg)
{
    cfg->acq_mode = FS_ACQ_RUN;
    cfg->sample_rate_hz = 100000000u; /* 100 MSPS nominal simulation default */
    cfg->depth_points = 4096u;
    cfg->channel_mask = 0x0Fu; /* CH1..CH4 enabled */
    cfg->trig_level_mv = 0;
    cfg->trig_edge = FS_TRIG_RISE;
    for (size_t i = 0u; i < FREESCOPE_MAX_CHANNELS; ++i) {
        cfg->volts_per_div_mv[i] = 200u;
        cfg->offset_mv[i] = 0;
        cfg->ch_coupling[i] = 0u;
    }
    cfg->timebase_ns_div = 1000u;
    cfg->trig_source = 0u;
    cfg->stream_crc_enabled = 1u;
    cfg->stream_transport = FS_STREAM_NONE;
    cfg->stream_fps = 60u;
    cfg->stream_udp_port = 5027u;
    cfg->bench_sink_enabled = 0u;
    cfg->bench_source_remaining = 0u;
    cfg->teardown_requested = 0u;
}

void freescope_line_accum_init(FreescopeLineAccumulator *acc)
{
    acc->len = 0u;
    acc->overflowed = 0u;
    acc->bad_char = 0u;
    acc->has_pending = 0u;
    acc->buf[0] = '\0';
}

void freescope_line_accum_feed(FreescopeLineAccumulator *acc, const uint8_t *data, size_t len,
                               FreescopeLineCallback cb, void *ctx)
{
    for (size_t i = 0u; i < len; ++i) {
        uint8_t b = data[i];
        if (b != (uint8_t)'\n') {
            acc->has_pending = 1u;
        }
        if (b == (uint8_t)'\r') {
            continue;
        }
        if (b == (uint8_t)'\n') {
            acc->buf[acc->len] = '\0';
            int status = FREESCOPE_LINE_OK;
            if (acc->overflowed != 0u) {
                status = FREESCOPE_LINE_ERR_OVERFLOW;
            } else if (acc->bad_char != 0u) {
                status = FREESCOPE_LINE_ERR_INVALID_CHAR;
            }
            if (cb != NULL) {
                cb(acc->buf, status, ctx);
            }
            acc->len = 0u;
            acc->overflowed = 0u;
            acc->bad_char = 0u;
            acc->has_pending = 0u;
            acc->buf[0] = '\0';
            continue;
        }
        if (acc->overflowed != 0u || acc->bad_char != 0u) {
            continue;
        }
        /* Reject embedded NUL and disallowed ASCII control / DEL bytes; allow UTF-8 (>= 0x80). */
        if (b == 0u || (b < 0x20u && b != (uint8_t)'\t') || b == 0x7Fu) {
            acc->bad_char = 1u;
            acc->len = 0u;
            acc->buf[0] = '\0';
            continue;
        }
        if (acc->len + 1u >= FREESCOPE_CTRL_LINE_MAX) {
            acc->overflowed = 1u;
            acc->len = 0u;
            acc->buf[0] = '\0';
        } else {
            acc->buf[acc->len++] = (char)b;
        }
    }
}

size_t freescope_proto_handle_command(FreescopeScopeConfig *cfg,
                                      const FreescopeServerTelemetry *t,
                                      const char *line, char *out_buf, size_t out_cap)
{
    StrBuilder sb;
    sb_init(&sb, out_buf, out_cap);

    if (cfg == NULL || line == NULL || out_buf == NULL || out_cap == 0u) {
        return 0u;
    }

    /* Trim leading and trailing whitespace into a small stack copy. */
    char clean[FREESCOPE_CTRL_LINE_MAX];
    const char *start = skip_spaces(line);
    size_t n = str_len(start);
    while (n > 0u && (start[n - 1u] == ' ' || start[n - 1u] == '\t')) {
        --n;
    }
    if (n == 0u) {
        sb_puts(&sb, "ERR EMPTY\n");
        return sb.pos;
    }
    if (n >= sizeof(clean)) {
        sb_puts(&sb, "ERR LINE_TOO_LONG\n");
        return sb.pos;
    }
    for (size_t i = 0u; i < n; ++i) {
        clean[i] = start[i];
    }
    clean[n] = '\0';

    const char *arg = NULL;

    if (str_ieq(clean, "*IDN?")) {
        sb_puts(&sb, "Freescope,Z7020-NetBase,0001,v0.2-web\n");
        return sb.pos;
    }

    if (str_ieq(clean, "STATE?")) {
        sb_puts(&sb, "{\"acq\":\"");
        sb_puts(&sb, cfg->acq_mode == FS_ACQ_RUN ? "RUN" :
                     (cfg->acq_mode == FS_ACQ_SINGLE ? "SINGLE" : "STOP"));
        sb_puts(&sb, "\",\"rate\":"); sb_put_u64(&sb, cfg->sample_rate_hz);
        sb_puts(&sb, ",\"depth\":"); sb_put_u64(&sb, cfg->depth_points);
        sb_puts(&sb, ",\"tb_ns\":"); sb_put_u64(&sb, cfg->timebase_ns_div);
        sb_puts(&sb, ",\"mask\":"); sb_put_u64(&sb, cfg->channel_mask);
        sb_puts(&sb, ",\"trig_src\":"); sb_put_u64(&sb, (uint32_t)cfg->trig_source + 1u);
        sb_puts(&sb, ",\"trig_mv\":"); sb_put_i32(&sb, cfg->trig_level_mv);
        sb_puts(&sb, ",\"trig_edge\":\"");
        sb_puts(&sb, cfg->trig_edge == FS_TRIG_RISE ? "RISE" : "FALL");
        sb_puts(&sb, "\",\"crc\":"); sb_put_u64(&sb, cfg->stream_crc_enabled);
        sb_puts(&sb, ",\"ch\":[");
        for (size_t i = 0u; i < FREESCOPE_MAX_CHANNELS; ++i) {
            if (i != 0u) sb_putc(&sb, ',');
            sb_puts(&sb, "{\"on\":"); sb_put_u64(&sb, (cfg->channel_mask >> i) & 1u);
            sb_puts(&sb, ",\"mv\":"); sb_put_u64(&sb, cfg->volts_per_div_mv[i]);
            sb_puts(&sb, ",\"off\":"); sb_put_i32(&sb, cfg->offset_mv[i]);
            sb_putc(&sb, '}');
        }
        sb_puts(&sb, "]}\n");
        return sb.pos;
    }

    if (str_ieq(clean, "ACQ:AUTO")) {
        cfg->acq_mode = FS_ACQ_RUN;
        cfg->timebase_ns_div = 1000u;
        cfg->trig_source = 0u;
        cfg->trig_level_mv = 0;
        cfg->trig_edge = FS_TRIG_RISE;
        for (size_t i = 0u; i < FREESCOPE_MAX_CHANNELS; ++i) {
            cfg->volts_per_div_mv[i] = 200u;
            cfg->offset_mv[i] = 0;
        }
        sb_puts(&sb, "OK\n");
        return sb.pos;
    }

    if (str_iprefix(clean, "WS:FPS ", &arg) || str_iprefix(clean, "WS:DEPTH ", &arg)) {
        int depth_command = (to_upper_ascii(clean[3]) == 'D');
        uint32_t value = 0u; const char *rest = NULL;
        if (!parse_u32_token(arg, &value, &rest) || *rest != '\0' ||
            (depth_command ? (value < 256u || value > 2048u) : (value < 1u || value > 60u))) {
            sb_puts(&sb, "ERR RANGE\n");
        } else if (depth_command) { cfg->depth_points = value; sb_puts(&sb, "OK\n"); }
        else { cfg->stream_fps = value; sb_puts(&sb, "OK\n"); }
        return sb.pos;
    }
    if (str_iprefix(clean, "WS:STREAM ", &arg)) {
        arg = skip_spaces(arg);
        if (str_ieq(arg, "ON")) cfg->acq_mode = FS_ACQ_RUN;
        else if (str_ieq(arg, "OFF")) cfg->acq_mode = FS_ACQ_STOP;
        else { sb_puts(&sb, "ERR BAD_ARG\n"); return sb.pos; }
        sb_puts(&sb, "OK\n");
        return sb.pos;
    }

    if (str_iprefix(clean, "TIM:SCALE ", &arg)) {
        uint32_t ns = 0u;
        const char *rest = NULL;
        if (!parse_u32_token(arg, &ns, &rest) || *rest != '\0' || ns < 20u || ns > 1000000u) {
            sb_puts(&sb, "ERR RANGE\n");
        } else {
            cfg->timebase_ns_div = ns;
            sb_puts(&sb, "OK\n");
        }
        return sb.pos;
    }
    if (str_iprefix(clean, "TRIG:SOUR ", &arg)) {
        uint32_t source = 0u;
        const char *rest = NULL;
        if (!parse_u32_token(arg, &source, &rest) || *rest != '\0' || source < 1u || source > 4u) {
            sb_puts(&sb, "ERR RANGE\n");
        } else {
            cfg->trig_source = (uint8_t)(source - 1u);
            sb_puts(&sb, "OK\n");
        }
        return sb.pos;
    }

    if ((clean[0] == 'C' || clean[0] == 'c') && (clean[1] == 'H' || clean[1] == 'h') &&
        clean[2] >= '1' && clean[2] <= '4') {
        uint8_t ch = (uint8_t)(clean[2] - '1');
        uint8_t bit = (uint8_t)(1u << ch);
        const char *field = clean + 3;
        if (str_ieq(field, ":STATE?")) {
            sb_puts(&sb, (cfg->channel_mask & bit) ? "ON\n" : "OFF\n");
            return sb.pos;
        }
        if (str_iprefix(field, ":STATE ", &arg)) {
            arg = skip_spaces(arg);
            if (str_ieq(arg, "ON") || str_ieq(arg, "1")) {
                cfg->channel_mask |= bit;
                sb_puts(&sb, "OK\n");
            } else if (str_ieq(arg, "OFF") || str_ieq(arg, "0")) {
                cfg->channel_mask &= (uint8_t)(~bit);
                sb_puts(&sb, "OK\n");
            } else {
                sb_puts(&sb, "ERR BAD_ARG\n");
            }
            return sb.pos;
        }
        if (str_iprefix(field, ":SCALE ", &arg)) {
            uint32_t mv = 0u; const char *rest = NULL;
            if (!parse_u32_token(arg, &mv, &rest) || *rest != '\0' || mv < 10u || mv > 5000u) {
                sb_puts(&sb, "ERR RANGE\n");
            } else { cfg->volts_per_div_mv[ch] = mv; sb_puts(&sb, "OK\n"); }
            return sb.pos;
        }
        if (str_iprefix(field, ":OFFSET ", &arg)) {
            int32_t mv = 0; const char *rest = NULL;
            if (!parse_i32_token(arg, &mv, &rest) || *rest != '\0' || mv < -5000 || mv > 5000) {
                sb_puts(&sb, "ERR RANGE\n");
            } else { cfg->offset_mv[ch] = mv; sb_puts(&sb, "OK\n"); }
            return sb.pos;
        }
    }

    if (str_ieq(clean, "SYST:STAT?")) {
        if (t == NULL) {
            sb_puts(&sb, "mode=baremetal\n");
            return sb.pos;
        }
        sb_puts(&sb, "mode=baremetal phy_addr=");
        sb_put_u64(&sb, t->phy_addr);
        sb_puts(&sb, " phy_id=");
        sb_put_hex32(&sb, t->phy_id);
        sb_puts(&sb, " link_mbps=");
        sb_put_u64(&sb, t->link_speed_mbps);
        sb_puts(&sb, " duplex=");
        sb_puts(&sb, t->full_duplex ? "full" : "half");
        sb_puts(&sb, " uptime_ms=");
        sb_put_u64(&sb, t->uptime_ms);
        sb_puts(&sb, " irq=");
        sb_put_u64(&sb, t->irq_count);
        sb_puts(&sb, " rx_frames=");
        sb_put_u64(&sb, t->rx_frames);
        sb_puts(&sb, " tx_frames=");
        sb_put_u64(&sb, t->tx_frames);
        sb_puts(&sb, " rx_drops=");
        sb_put_u64(&sb, t->rx_drops);
        sb_puts(&sb, " tx_drops=");
        sb_put_u64(&sb, t->tx_drops);
        sb_puts(&sb, " rx_bytes=");
        sb_put_u64(&sb, t->rx_bytes);
        sb_puts(&sb, " tx_bytes=");
        sb_put_u64(&sb, t->tx_bytes);
        sb_puts(&sb, " hw_fcs=");
        sb_put_u64(&sb, t->hw_fcs_errors);
        sb_puts(&sb, " hw_align=");
        sb_put_u64(&sb, t->hw_align_errors);
        sb_puts(&sb, " hw_rx_res=");
        sb_put_u64(&sb, t->hw_rx_res_errors);
        sb_puts(&sb, " hw_rx_ovr=");
        sb_put_u64(&sb, t->hw_rx_overruns);
        sb_puts(&sb, " hw_tx_urun=");
        sb_put_u64(&sb, t->hw_tx_underruns);
        sb_puts(&sb, " mem_err=");
        sb_put_u64(&sb, t->lwip_mem_err);
        sb_puts(&sb, " mem_max=");
        sb_put_u64(&sb, t->lwip_mem_max);
        sb_puts(&sb, " pbuf_err=");
        sb_put_u64(&sb, t->lwip_pbuf_err);
        sb_puts(&sb, " seg_err=");
        sb_put_u64(&sb, t->lwip_seg_err);
        sb_puts(&sb, " pool_err=");
        sb_put_u64(&sb, t->lwip_other_pool_err);
        sb_puts(&sb, " net_work_us=");
        sb_put_u64(&sb, t->net_work_us);
        sb_puts(&sb, " loop_total_us=");
        sb_put_u64(&sb, t->loop_total_us);
        sb_puts(&sb, " ctrl_cli=");
        sb_put_u64(&sb, t->ctrl_clients);
        sb_puts(&sb, " stream_cli=");
        sb_put_u64(&sb, t->stream_clients);
        sb_puts(&sb, " stream_frames=");
        sb_put_u64(&sb, t->stream_frames);
        sb_puts(&sb, " stream_drops=");
        sb_put_u64(&sb, t->stream_drops);
        sb_puts(&sb, " web_http_requests="); sb_put_u64(&sb, t->web_http_requests);
        sb_puts(&sb, " ws_clients="); sb_put_u64(&sb, t->ws_clients);
        sb_puts(&sb, " ws_frames_sent="); sb_put_u64(&sb, t->ws_frames_sent);
        sb_puts(&sb, " ws_frames_dropped="); sb_put_u64(&sb, t->ws_frames_dropped);
        sb_putc(&sb, '\n');
        return sb.pos;
    }

    if (str_ieq(clean, "SYST:TEARDOWN")) {
        cfg->teardown_requested = 1u;
        cfg->stream_transport = FS_STREAM_NONE;
        cfg->bench_source_remaining = 0u;
        cfg->bench_sink_enabled = 0u;
        sb_puts(&sb, "OK TEARDOWN\n");
        return sb.pos;
    }

    if (str_ieq(clean, "ACQ:MODE?")) {
        const char *m = (cfg->acq_mode == FS_ACQ_RUN) ? "RUN" :
                        (cfg->acq_mode == FS_ACQ_SINGLE) ? "SINGLE" : "STOP";
        sb_puts(&sb, m);
        sb_putc(&sb, '\n');
        return sb.pos;
    }
    if (str_iprefix(clean, "ACQ:MODE ", &arg)) {
        arg = skip_spaces(arg);
        if (str_ieq(arg, "RUN")) {
            cfg->acq_mode = FS_ACQ_RUN;
        } else if (str_ieq(arg, "STOP")) {
            cfg->acq_mode = FS_ACQ_STOP;
        } else if (str_ieq(arg, "SINGLE")) {
            cfg->acq_mode = FS_ACQ_SINGLE;
        } else {
            sb_puts(&sb, "ERR BAD_ARG\n");
            return sb.pos;
        }
        sb_puts(&sb, "OK\n");
        return sb.pos;
    }

    if (str_ieq(clean, "ACQ:RATE?")) {
        sb_put_u64(&sb, cfg->sample_rate_hz);
        sb_putc(&sb, '\n');
        return sb.pos;
    }
    if (str_iprefix(clean, "ACQ:RATE ", &arg)) {
        uint32_t rate = 0u;
        const char *rest = NULL;
        if (!parse_u32_token(arg, &rate, &rest) || *rest != '\0' ||
            rate < 1000u || rate > 1000000000u) {
            sb_puts(&sb, "ERR RANGE\n");
            return sb.pos;
        }
        cfg->sample_rate_hz = rate;
        sb_puts(&sb, "OK\n");
        return sb.pos;
    }

    if (str_ieq(clean, "ACQ:DEPTH?")) {
        sb_put_u64(&sb, cfg->depth_points);
        sb_putc(&sb, '\n');
        return sb.pos;
    }
    if (str_iprefix(clean, "ACQ:DEPTH ", &arg)) {
        uint32_t depth = 0u;
        const char *rest = NULL;
        if (!parse_u32_token(arg, &depth, &rest) || *rest != '\0' ||
            depth < FREESCOPE_MIN_DEPTH || depth > FREESCOPE_MAX_DEPTH) {
            sb_puts(&sb, "ERR RANGE\n");
            return sb.pos;
        }
        cfg->depth_points = depth;
        sb_puts(&sb, "OK\n");
        return sb.pos;
    }

    if (str_ieq(clean, "TRIG:LEVEL?")) {
        sb_put_i32(&sb, cfg->trig_level_mv);
        sb_putc(&sb, '\n');
        return sb.pos;
    }
    if (str_iprefix(clean, "TRIG:LEVEL ", &arg)) {
        int32_t mv = 0;
        const char *rest = NULL;
        if (!parse_i32_token(arg, &mv, &rest) || *rest != '\0' || mv < -10000 || mv > 10000) {
            sb_puts(&sb, "ERR RANGE\n");
            return sb.pos;
        }
        cfg->trig_level_mv = mv;
        sb_puts(&sb, "OK\n");
        return sb.pos;
    }

    if (str_ieq(clean, "TRIG:EDGE?")) {
        sb_puts(&sb, cfg->trig_edge == FS_TRIG_RISE ? "RISE\n" : "FALL\n");
        return sb.pos;
    }
    if (str_iprefix(clean, "TRIG:EDGE ", &arg)) {
        arg = skip_spaces(arg);
        if (str_ieq(arg, "RISE")) {
            cfg->trig_edge = FS_TRIG_RISE;
            sb_puts(&sb, "OK\n");
        } else if (str_ieq(arg, "FALL")) {
            cfg->trig_edge = FS_TRIG_FALL;
            sb_puts(&sb, "OK\n");
        } else {
            sb_puts(&sb, "ERR BAD_ARG\n");
        }
        return sb.pos;
    }

    if (str_ieq(clean, "STREAM:CRC?")) {
        sb_puts(&sb, cfg->stream_crc_enabled ? "ON\n" : "OFF\n");
        return sb.pos;
    }
    if (str_iprefix(clean, "STREAM:CRC ", &arg)) {
        arg = skip_spaces(arg);
        if (str_ieq(arg, "ON") || str_ieq(arg, "1")) {
            cfg->stream_crc_enabled = 1u;
            sb_puts(&sb, "OK\n");
        } else if (str_ieq(arg, "OFF") || str_ieq(arg, "0")) {
            cfg->stream_crc_enabled = 0u;
            sb_puts(&sb, "OK\n");
        } else {
            sb_puts(&sb, "ERR BAD_ARG\n");
        }
        return sb.pos;
    }

    if (str_iprefix(clean, "STREAM:START ", &arg)) {
        arg = skip_spaces(arg);
        FreescopeStreamTransport mode = FS_STREAM_NONE;
        const char *rest = NULL;
        if (str_iprefix(arg, "TCP", &rest) && (*rest == '\0' || *rest == ' ' || *rest == '\t')) {
            mode = FS_STREAM_TCP;
        } else if (str_iprefix(arg, "UDP", &rest) &&
                   (*rest == '\0' || *rest == ' ' || *rest == '\t')) {
            mode = FS_STREAM_UDP;
        } else {
            sb_puts(&sb, "ERR BAD_ARG\n");
            return sb.pos;
        }
        uint32_t fps = cfg->stream_fps;
        uint32_t udp_port = cfg->stream_udp_port;
        rest = skip_spaces(rest);
        if (*rest != '\0') {
            if (!parse_u32_token(rest, &fps, &rest) || fps < 1u || fps > 50000u) {
                sb_puts(&sb, "ERR RANGE\n");
                return sb.pos;
            }
            if (*rest != '\0') {
                if (mode != FS_STREAM_UDP ||
                    !parse_u32_token(rest, &udp_port, &rest) || *rest != '\0' ||
                    udp_port < 1024u || udp_port > 65535u) {
                    sb_puts(&sb, "ERR BAD_ARG\n");
                    return sb.pos;
                }
            }
        }
        cfg->stream_transport = mode;
        cfg->stream_fps = fps;
        cfg->stream_udp_port = (uint16_t)udp_port;
        cfg->bench_source_remaining = 0u;
        cfg->bench_sink_enabled = 0u;
        sb_puts(&sb, "OK\n");
        return sb.pos;
    }

    if (str_ieq(clean, "STREAM:STOP")) {
        cfg->stream_transport = FS_STREAM_NONE;
        sb_puts(&sb, "OK\n");
        return sb.pos;
    }

    if (str_iprefix(clean, "BENCH:ECHO ", &arg)) {
        sb_puts(&sb, "ECHO ");
        sb_puts(&sb, arg);
        sb_putc(&sb, '\n');
        return sb.pos;
    }

    if (str_iprefix(clean, "BENCH:SINK ", &arg)) {
        arg = skip_spaces(arg);
        if (str_ieq(arg, "ON") || str_ieq(arg, "1")) {
            cfg->bench_sink_enabled = 1u;
            cfg->bench_source_remaining = 0u;
            cfg->stream_transport = FS_STREAM_NONE;
            sb_puts(&sb, "OK\n");
        } else if (str_ieq(arg, "OFF") || str_ieq(arg, "0")) {
            cfg->bench_sink_enabled = 0u;
            sb_puts(&sb, "OK\n");
        } else {
            sb_puts(&sb, "ERR BAD_ARG\n");
        }
        return sb.pos;
    }

    if (str_iprefix(clean, "BENCH:SOURCE ", &arg)) {
        uint32_t bytes = 0u;
        const char *rest = NULL;
        if (!parse_u32_token(arg, &bytes, &rest) || *rest != '\0' || bytes == 0u ||
            bytes > 536870912u) {
            sb_puts(&sb, "ERR RANGE\n");
            return sb.pos;
        }
        cfg->stream_transport = FS_STREAM_NONE;
        cfg->bench_sink_enabled = 0u;
        cfg->bench_source_remaining = bytes;
        sb_puts(&sb, "OK\n");
        return sb.pos;
    }

    if (str_ieq(clean, "BENCH:STAT?")) {
        if (t == NULL) {
            sb_puts(&sb, "sink_bytes=0 sink_us=0 source_bytes=0 source_us=0 udp_frames=0 udp_bytes=0\n");
            return sb.pos;
        }
        sb_puts(&sb, "sink_bytes=");
        sb_put_u64(&sb, t->bench_sink_bytes);
        sb_puts(&sb, " sink_us=");
        sb_put_u64(&sb, t->bench_sink_us);
        sb_puts(&sb, " source_bytes=");
        sb_put_u64(&sb, t->bench_source_bytes);
        sb_puts(&sb, " source_us=");
        sb_put_u64(&sb, t->bench_source_us);
        sb_puts(&sb, " udp_frames=");
        sb_put_u64(&sb, t->udp_tx_frames);
        sb_puts(&sb, " udp_bytes=");
        sb_put_u64(&sb, t->udp_tx_bytes);
        sb_putc(&sb, '\n');
        return sb.pos;
    }

    sb_puts(&sb, "ERR UNKNOWN\n");
    return sb.pos;
}

uint64_t freescope_cycles_to_us(uint64_t cycles, uint32_t timer_hz)
{
    if (timer_hz == 0u) {
        return 0ULL;
    }
    uint64_t hz = (uint64_t)timer_hz;
    uint64_t sec = cycles / hz;
    uint64_t rem = cycles % hz;
    return sec * 1000000ULL + (rem * 1000000ULL) / hz;
}

uint32_t freescope_crc32(const uint8_t *data, size_t len)
{
    static uint32_t table[256];
    static int initialized = 0;
    if (!initialized) {
        for (uint32_t i = 0u; i < 256u; ++i) {
            uint32_t c = i;
            for (int b = 0; b < 8; ++b) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            table[i] = c;
        }
        initialized = 1;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0u; i < len; ++i) {
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

uint32_t freescope_active_channel_count(uint8_t channel_mask)
{
    uint32_t count = 0u;
    for (uint32_t ch = 0u; ch < FREESCOPE_MAX_CHANNELS; ++ch) {
        if ((channel_mask & (1u << ch)) != 0u) {
            ++count;
        }
    }
    return count;
}

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void put_le64(uint8_t *p, uint64_t v)
{
    put_le32(p, (uint32_t)v);
    put_le32(p + 4, (uint32_t)(v >> 32));
}

static uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t get_le64(const uint8_t *p)
{
    return (uint64_t)get_le32(p) | ((uint64_t)get_le32(p + 4) << 32);
}

size_t freescope_pack_wave_header(const FreescopeWaveHeader *hdr, uint8_t *out, size_t out_cap)
{
    if (hdr == NULL || out == NULL || out_cap < FREESCOPE_WAVE_HDR_BYTES) {
        return 0u;
    }
    put_le32(out + 0, hdr->magic);
    put_le16(out + 4, hdr->version);
    put_le16(out + 6, hdr->header_bytes);
    put_le32(out + 8, hdr->seq);
    put_le32(out + 12, hdr->timestamp_us);
    out[16] = hdr->channel_mask;
    out[17] = hdr->sample_format;
    put_le16(out + 18, hdr->flags);
    put_le32(out + 20, hdr->point_count);
    put_le32(out + 24, hdr->payload_bytes);
    put_le32(out + 28, hdr->payload_crc32);
    return FREESCOPE_WAVE_HDR_BYTES;
}

int freescope_unpack_wave_header(const uint8_t *in, size_t in_len, FreescopeWaveHeader *hdr)
{
    if (in == NULL || hdr == NULL || in_len < FREESCOPE_WAVE_HDR_BYTES) {
        return 0;
    }
    hdr->magic = get_le32(in + 0);
    hdr->version = get_le16(in + 4);
    hdr->header_bytes = get_le16(in + 6);
    hdr->seq = get_le32(in + 8);
    hdr->timestamp_us = get_le32(in + 12);
    hdr->channel_mask = in[16];
    hdr->sample_format = in[17];
    hdr->flags = get_le16(in + 18);
    hdr->point_count = get_le32(in + 20);
    hdr->payload_bytes = get_le32(in + 24);
    hdr->payload_crc32 = get_le32(in + 28);
    if (hdr->magic != FREESCOPE_WAVE_MAGIC || hdr->version != FREESCOPE_WAVE_VERSION ||
        hdr->header_bytes != FREESCOPE_WAVE_HDR_BYTES) {
        return 0;
    }
    return 1;
}

/* 64-entry quarter-to-full deterministic int8 sine lookup table (amplitude +-100). */
static const int8_t k_sine64[64] = {
      0,  10,  20,  29,  38,  47,  56,  63,  71,  77,  83,  88,  92,  96,  98, 100,
    100, 100,  98,  96,  92,  88,  83,  77,  71,  63,  56,  47,  38,  29,  20,  10,
      0, -10, -20, -29, -38, -47, -56, -63, -71, -77, -83, -88, -92, -96, -98,-100,
   -100,-100, -98, -96, -92, -88, -83, -77, -71, -63, -56, -47, -38, -29, -20, -10
};

size_t freescope_generate_wave_frame(const FreescopeScopeConfig *cfg, uint32_t seq,
                                     uint32_t timestamp_us, size_t max_payload_bytes,
                                     uint8_t *out_buf, size_t out_cap)
{
    if (cfg == NULL || out_buf == NULL || out_cap < FREESCOPE_WAVE_HDR_BYTES) {
        return 0u;
    }
    uint8_t mask = (uint8_t)(cfg->channel_mask & 0x0Fu);
    if (mask == 0u) {
        mask = 0x01u;
    }
    uint32_t ch_count = freescope_active_channel_count(mask);
    uint32_t pts = cfg->depth_points;
    if (pts < FREESCOPE_MIN_DEPTH) {
        pts = FREESCOPE_MIN_DEPTH;
    } else if (pts > FREESCOPE_MAX_DEPTH) {
        pts = FREESCOPE_MAX_DEPTH;
    }

    size_t cap_payload = out_cap - FREESCOPE_WAVE_HDR_BYTES;
    if (max_payload_bytes > 0u && max_payload_bytes < cap_payload) {
        cap_payload = max_payload_bytes;
    }
    uint32_t max_pts = (uint32_t)(cap_payload / ch_count);
    if (max_pts == 0u) {
        return 0u;
    }
    if (pts > max_pts) {
        pts = max_pts;
    }

    size_t payload_bytes = (size_t)ch_count * (size_t)pts;
    uint8_t *payload = out_buf + FREESCOPE_WAVE_HDR_BYTES;
    size_t offset = 0u;

    for (uint32_t ch = 0u; ch < FREESCOPE_MAX_CHANNELS; ++ch) {
        if ((mask & (1u << ch)) == 0u) {
            continue;
        }
        uint32_t phase = (seq * (ch + 1u) * 3u) & 63u;
        for (uint32_t i = 0u; i < pts; ++i) {
            uint32_t idx = (i + phase) & 63u;
            int8_t sample = 0;
            if (ch == 0u) {
                sample = k_sine64[idx];
            } else if (ch == 1u) {
                sample = (idx < 32u) ? (int8_t)90 : (int8_t)-90;
            } else if (ch == 2u) {
                int32_t tri = (idx < 32u) ? ((int32_t)idx * 6 - 96)
                                          : ((63 - (int32_t)idx) * 6 - 96);
                sample = (int8_t)tri;
            } else {
                sample = (int8_t)((int32_t)idx * 3 - 96);
            }
            payload[offset++] = (uint8_t)sample;
        }
    }

    FreescopeWaveHeader hdr;
    hdr.magic = FREESCOPE_WAVE_MAGIC;
    hdr.version = FREESCOPE_WAVE_VERSION;
    hdr.header_bytes = FREESCOPE_WAVE_HDR_BYTES;
    hdr.seq = seq;
    hdr.timestamp_us = timestamp_us;
    hdr.channel_mask = mask;
    hdr.sample_format = 0u;
    hdr.flags = 0x0001u | (cfg->stream_crc_enabled ? 0x0004u : 0x0000u);
    hdr.point_count = pts;
    hdr.payload_bytes = (uint32_t)payload_bytes;
    hdr.payload_crc32 = cfg->stream_crc_enabled ? freescope_crc32(payload, payload_bytes) : 0u;

    if (freescope_pack_wave_header(&hdr, out_buf, out_cap) != FREESCOPE_WAVE_HDR_BYTES) {
        return 0u;
    }
    return FREESCOPE_WAVE_HDR_BYTES + payload_bytes;
}

size_t freescope_pack_wave_header_v2(const FreescopeWaveHeader *hdr,
                                     const FreescopeWaveMetaV2 *meta,
                                     uint8_t *out, size_t out_cap)
{
    if (hdr == NULL || meta == NULL || out == NULL || out_cap < FREESCOPE_WAVE_V2_HDR_BYTES) {
        return 0u;
    }
    FreescopeWaveHeader v2 = *hdr;
    v2.version = FREESCOPE_WAVE_V2_VERSION;
    v2.header_bytes = FREESCOPE_WAVE_V2_HDR_BYTES;
    if (freescope_pack_wave_header(&v2, out, out_cap) != FREESCOPE_WAVE_HDR_BYTES) {
        return 0u;
    }
    size_t p = FREESCOPE_WAVE_HDR_BYTES;
    put_le64(out + p, meta->sample_rate_hz); p += 8u;
    put_le64(out + p, (uint64_t)meta->trigger_offset_ps); p += 8u;
    put_le32(out + p, meta->timebase_ns_div); p += 4u;
    put_le32(out + p, (uint32_t)meta->trig_level_uv); p += 4u;
    out[p++] = meta->acq_mode; out[p++] = meta->trig_source;
    out[p++] = meta->trig_edge; out[p++] = meta->reserved;
    for (size_t i = 0u; i < 4u; ++i, p += 4u) put_le32(out + p, meta->volts_per_div_uv[i]);
    for (size_t i = 0u; i < 4u; ++i, p += 4u) put_le32(out + p, (uint32_t)meta->offset_uv[i]);
    for (size_t i = 0u; i < 4u; ++i) out[p++] = meta->ch_coupling[i];
    return p;
}

int freescope_unpack_wave_header_v2(const uint8_t *in, size_t in_len,
                                    FreescopeWaveHeader *hdr, FreescopeWaveMetaV2 *meta)
{
    if (in == NULL || hdr == NULL || meta == NULL || in_len < FREESCOPE_WAVE_V2_HDR_BYTES) return 0;
    hdr->magic = get_le32(in); hdr->version = get_le16(in + 4); hdr->header_bytes = get_le16(in + 6);
    hdr->seq = get_le32(in + 8); hdr->timestamp_us = get_le32(in + 12);
    hdr->channel_mask = in[16]; hdr->sample_format = in[17]; hdr->flags = get_le16(in + 18);
    hdr->point_count = get_le32(in + 20); hdr->payload_bytes = get_le32(in + 24);
    hdr->payload_crc32 = get_le32(in + 28);
    if (hdr->magic != FREESCOPE_WAVE_MAGIC || hdr->version != FREESCOPE_WAVE_V2_VERSION ||
        hdr->header_bytes != FREESCOPE_WAVE_V2_HDR_BYTES) return 0;
    size_t p = FREESCOPE_WAVE_HDR_BYTES;
    meta->sample_rate_hz = get_le64(in + p); p += 8u;
    meta->trigger_offset_ps = (int64_t)get_le64(in + p); p += 8u;
    meta->timebase_ns_div = get_le32(in + p); p += 4u;
    meta->trig_level_uv = (int32_t)get_le32(in + p); p += 4u;
    meta->acq_mode = in[p++]; meta->trig_source = in[p++]; meta->trig_edge = in[p++]; meta->reserved = in[p++];
    for (size_t i = 0u; i < 4u; ++i, p += 4u) meta->volts_per_div_uv[i] = get_le32(in + p);
    for (size_t i = 0u; i < 4u; ++i, p += 4u) meta->offset_uv[i] = (int32_t)get_le32(in + p);
    for (size_t i = 0u; i < 4u; ++i) meta->ch_coupling[i] = in[p++];
    memset(meta->meta_reserved, 0, sizeof(meta->meta_reserved));
    return 1;
}

size_t freescope_generate_wave_frame_v2(const FreescopeScopeConfig *cfg, uint32_t seq,
                                        uint32_t timestamp_us, size_t max_payload_bytes,
                                        uint8_t *out_buf, size_t out_cap)
{
    if (cfg == NULL || out_buf == NULL || out_cap < FREESCOPE_WAVE_V2_HDR_BYTES) return 0u;
    uint8_t mask = (uint8_t)(cfg->channel_mask & 0x0Fu);
    if (mask == 0u) mask = 1u;
    uint32_t channels = freescope_active_channel_count(mask);
    uint32_t pts = cfg->depth_points;
    if (pts < FREESCOPE_MIN_DEPTH) pts = FREESCOPE_MIN_DEPTH;
    if (pts > FREESCOPE_MAX_DEPTH) pts = FREESCOPE_MAX_DEPTH;
    size_t payload_cap = out_cap - FREESCOPE_WAVE_V2_HDR_BYTES;
    if (max_payload_bytes > 0u && max_payload_bytes < payload_cap) payload_cap = max_payload_bytes;
    uint32_t max_pts = (uint32_t)(payload_cap / channels);
    if (pts > max_pts) pts = max_pts;
    if (pts == 0u) return 0u;
    uint8_t *payload = out_buf + FREESCOPE_WAVE_V2_HDR_BYTES;
    size_t at = 0u;
    uint32_t cycles = (cfg->timebase_ns_div * 10u) / 1000u;
    if (cycles < 1u) cycles = 1u;
    if (cycles > 32u) cycles = 32u;
    for (uint32_t ch = 0u; ch < FREESCOPE_MAX_CHANNELS; ++ch) {
        if ((mask & (1u << ch)) == 0u) continue;
        uint32_t scale = cfg->volts_per_div_mv[ch] == 0u ? 200u : cfg->volts_per_div_mv[ch];
        int32_t amplitude = (int32_t)(20000u / scale);
        if (amplitude < 16) amplitude = 16;
        if (amplitude > 112) amplitude = 112;
        uint32_t trigger_phase = (uint32_t)(((int64_t)cfg->trig_level_mv + 10000LL) * 64LL / 20000LL) & 63u;
        if (cfg->trig_edge == FS_TRIG_FALL) trigger_phase = (trigger_phase + 32u) & 63u;
        if (cfg->acq_mode == FS_ACQ_STOP) trigger_phase = 0u;
        uint32_t phase_shift = ((ch * 7u) + trigger_phase) & 63u;
        for (uint32_t i = 0u; i < pts; ++i) {
            uint32_t idx = (uint32_t)(((uint64_t)i * cycles * 64u) / pts + phase_shift) & 63u;
            int32_t raw;
            if (ch == 0u) raw = k_sine64[idx];
            else if (ch == 1u) raw = k_sine64[(idx + 16u) & 63u];
            else if (ch == 2u) raw = idx < 32u ? 90 : -90;
            else raw = idx < 32u ? (int32_t)idx * 6 - 96 : (63 - (int32_t)idx) * 6 - 96;
            int32_t sample = raw * amplitude / 100;
            if (sample > 127) sample = 127;
            if (sample < -128) sample = -128;
            payload[at++] = (uint8_t)(int8_t)sample;
        }
    }
    FreescopeWaveHeader hdr = {FREESCOPE_WAVE_MAGIC, FREESCOPE_WAVE_V2_VERSION,
        FREESCOPE_WAVE_V2_HDR_BYTES, seq, timestamp_us, mask, 0u,
        (uint16_t)(1u | (cfg->stream_crc_enabled ? 4u : 0u)), pts,
        (uint32_t)at, cfg->stream_crc_enabled ? freescope_crc32(payload, at) : 0u};
    FreescopeWaveMetaV2 meta = {0};
    meta.sample_rate_hz = cfg->sample_rate_hz;
    meta.timebase_ns_div = cfg->timebase_ns_div;
    meta.trig_level_uv = cfg->trig_level_mv * 1000;
    meta.acq_mode = (uint8_t)cfg->acq_mode;
    meta.trig_source = cfg->trig_source;
    meta.trig_edge = (uint8_t)cfg->trig_edge;
    for (size_t i = 0u; i < 4u; ++i) {
        meta.volts_per_div_uv[i] = cfg->volts_per_div_mv[i] * 1000u;
        meta.offset_uv[i] = cfg->offset_mv[i] * 1000;
        meta.ch_coupling[i] = cfg->ch_coupling[i];
    }
    size_t header_size = freescope_pack_wave_header_v2(&hdr, &meta, out_buf, out_cap);
    return header_size == FREESCOPE_WAVE_V2_HDR_BYTES ? header_size + at : 0u;
}
