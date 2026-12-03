#include "fs_ram_backend.h"
#include "fs_scpi.h"
#include "scope_proto.h"
#include "ws_proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures = 0;

#define CHECK(cond, msg)                                                           \
    do {                                                                           \
        if (!(cond)) {                                                             \
            fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg));      \
            ++g_failures;                                                          \
        }                                                                          \
    } while (0)

typedef struct {
    int count;
    int overflow_count;
    int invalid_count;
    char last[FREESCOPE_CTRL_LINE_MAX];
} LineLog;

static void on_line(const char *line, int line_status, void *ctx)
{
    LineLog *log = (LineLog *)ctx;
    ++log->count;
    if (line_status == FREESCOPE_LINE_ERR_OVERFLOW) {
        ++log->overflow_count;
    } else if (line_status == FREESCOPE_LINE_ERR_INVALID_CHAR) {
        ++log->invalid_count;
    } else {
        strncpy(log->last, line, sizeof(log->last) - 1u);
        log->last[sizeof(log->last) - 1u] = '\0';
    }
}

static void test_commands(void)
{
    FreescopeScopeConfig cfg;
    FreescopeServerTelemetry tel;
    memset(&tel, 0, sizeof(tel));
    tel.phy_addr = 1u;
    tel.phy_id = 0x001CC870u;
    tel.link_speed_mbps = 1000u;
    tel.full_duplex = 1u;
    tel.uptime_ms = 12345u;
    tel.rx_frames = 100u;
    tel.tx_frames = 200u;
    tel.rx_bytes = 64000u;
    tel.tx_bytes = 128000u;

    freescope_scope_config_init(&cfg);
    char resp[FREESCOPE_CTRL_RESP_MAX];

    size_t n = freescope_proto_handle_command(&cfg, &tel, "*IDN?", resp, sizeof(resp));
    CHECK(n > 0 && strcmp(resp, "Freescope,Z7020-NetBase,0001,v0.2-web\n") == 0,
          "*IDN? response mismatch");

    n = freescope_proto_handle_command(&cfg, &tel, "  syst:stat?  ", resp, sizeof(resp));
    CHECK(n > 0 && strstr(resp, "phy_id=0x001cc870") != NULL &&
              strstr(resp, "link_mbps=1000") != NULL && strstr(resp, "duplex=full") != NULL,
          "SYST:STAT? fields missing");

    freescope_proto_handle_command(&cfg, &tel, "ACQ:MODE SINGLE", resp, sizeof(resp));
    CHECK(strcmp(resp, "OK\n") == 0 && cfg.acq_mode == FS_ACQ_SINGLE, "ACQ:MODE SINGLE");
    freescope_proto_handle_command(&cfg, &tel, "ACQ:MODE?", resp, sizeof(resp));
    CHECK(strcmp(resp, "SINGLE\n") == 0, "ACQ:MODE? query");

    freescope_proto_handle_command(&cfg, &tel, "ACQ:MODE BOGUS", resp, sizeof(resp));
    CHECK(strncmp(resp, "ERR", 3) == 0 && cfg.acq_mode == FS_ACQ_SINGLE, "ACQ:MODE invalid");

    freescope_proto_handle_command(&cfg, &tel, "ACQ:DEPTH 8192", resp, sizeof(resp));
    CHECK(strcmp(resp, "OK\n") == 0 && cfg.depth_points == 8192u, "ACQ:DEPTH valid");
    freescope_proto_handle_command(&cfg, &tel, "ACQ:DEPTH 999999", resp, sizeof(resp));
    CHECK(strncmp(resp, "ERR", 3) == 0 && cfg.depth_points == 8192u, "ACQ:DEPTH overflow");
    /* 64-bit wraparound defense (18446744073709551616 + 1024 would wrap to 1024 if unchecked) */
    freescope_proto_handle_command(&cfg, &tel, "ACQ:DEPTH 18446744073709552640", resp, sizeof(resp));
    CHECK(strncmp(resp, "ERR", 3) == 0 && cfg.depth_points == 8192u, "ACQ:DEPTH u64 wraparound rejected");
    freescope_proto_handle_command(&cfg, &tel, "ACQ:RATE 999999999999999999999999", resp, sizeof(resp));
    CHECK(strncmp(resp, "ERR", 3) == 0, "ACQ:RATE huge integer rejected");

    freescope_proto_handle_command(&cfg, &tel, "CH2:STATE OFF", resp, sizeof(resp));
    CHECK(strcmp(resp, "OK\n") == 0 && cfg.channel_mask == 0x0Du, "CH2 OFF");
    freescope_proto_handle_command(&cfg, &tel, "CH2:STATE?", resp, sizeof(resp));
    CHECK(strcmp(resp, "OFF\n") == 0, "CH2 query");

    freescope_proto_handle_command(&cfg, &tel, "TRIG:LEVEL -250", resp, sizeof(resp));
    CHECK(strcmp(resp, "OK\n") == 0 && cfg.trig_level_mv == -250, "TRIG:LEVEL negative");
    freescope_proto_handle_command(&cfg, &tel, "TRIG:LEVEL?", resp, sizeof(resp));
    CHECK(strcmp(resp, "-250\n") == 0, "TRIG:LEVEL? negative");
    freescope_proto_handle_command(&cfg, &tel, "TRIG:LEVEL 99999", resp, sizeof(resp));
    CHECK(strncmp(resp, "ERR", 3) == 0 && cfg.trig_level_mv == -250, "TRIG:LEVEL out of range");
    freescope_proto_handle_command(&cfg, &tel, "TRIG:LEVEL -18446744073709551716", resp, sizeof(resp));
    CHECK(strncmp(resp, "ERR", 3) == 0 && cfg.trig_level_mv == -250, "TRIG:LEVEL i64 wraparound rejected");

    freescope_proto_handle_command(&cfg, &tel, "TRIG:EDGE FALL", resp, sizeof(resp));
    CHECK(strcmp(resp, "OK\n") == 0 && cfg.trig_edge == FS_TRIG_FALL, "TRIG:EDGE FALL");
    freescope_proto_handle_command(&cfg, &tel, "CH1:SCALE 500", resp, sizeof(resp));
    CHECK(strcmp(resp, "OK\n") == 0 && cfg.volts_per_div_mv[0] == 500u, "CH1 scale control");
    freescope_proto_handle_command(&cfg, &tel, "CH1:OFFSET -125", resp, sizeof(resp));
    CHECK(strcmp(resp, "OK\n") == 0 && cfg.offset_mv[0] == -125, "CH1 offset control");
    freescope_proto_handle_command(&cfg, &tel, "TIM:SCALE 500", resp, sizeof(resp));
    CHECK(strcmp(resp, "OK\n") == 0 && cfg.timebase_ns_div == 500u, "timebase control");
    freescope_proto_handle_command(&cfg, &tel, "TRIG:SOUR 4", resp, sizeof(resp));
    CHECK(strcmp(resp, "OK\n") == 0 && cfg.trig_source == 3u, "trigger source control");
    freescope_proto_handle_command(&cfg, &tel, "STATE?", resp, sizeof(resp));
    CHECK(strstr(resp, "\"rate\":100000000") != NULL && strstr(resp, "\"mv\":500") != NULL,
          "STATE snapshot fields");
    freescope_proto_handle_command(&cfg, &tel, "ACQ:AUTO", resp, sizeof(resp));
    CHECK(strcmp(resp, "OK\n") == 0 && cfg.timebase_ns_div == 1000u &&
          cfg.volts_per_div_mv[0] == 200u && cfg.acq_mode == FS_ACQ_RUN, "ACQ:AUTO defaults");

    freescope_proto_handle_command(&cfg, &tel, "STREAM:START TCP 120", resp, sizeof(resp));
    CHECK(strcmp(resp, "OK\n") == 0 && cfg.stream_transport == FS_STREAM_TCP &&
              cfg.stream_fps == 120u,
          "STREAM:START TCP 120");
    freescope_proto_handle_command(&cfg, &tel, "STREAM:START UDP 500 5027", resp, sizeof(resp));
    CHECK(strcmp(resp, "OK\n") == 0 && cfg.stream_transport == FS_STREAM_UDP &&
              cfg.stream_fps == 500u && cfg.stream_udp_port == 5027u,
          "STREAM:START UDP");
    freescope_proto_handle_command(&cfg, &tel, "STREAM:STOP", resp, sizeof(resp));
    CHECK(strcmp(resp, "OK\n") == 0 && cfg.stream_transport == FS_STREAM_NONE, "STREAM:STOP");

    freescope_proto_handle_command(&cfg, &tel, "BENCH:ECHO hello_world", resp, sizeof(resp));
    CHECK(strcmp(resp, "ECHO hello_world\n") == 0, "BENCH:ECHO");

    freescope_proto_handle_command(&cfg, &tel, "BENCH:SOURCE 1048576", resp, sizeof(resp));
    CHECK(strcmp(resp, "OK\n") == 0 && cfg.bench_source_remaining == 1048576u, "BENCH:SOURCE");

    freescope_proto_handle_command(&cfg, &tel, "SYST:TEARDOWN", resp, sizeof(resp));
    CHECK(strcmp(resp, "OK TEARDOWN\n") == 0 && cfg.teardown_requested == 1u, "SYST:TEARDOWN");
}

static void test_line_framing(void)
{
    FreescopeLineAccumulator acc;
    LineLog log;
    memset(&log, 0, sizeof(log));
    freescope_line_accum_init(&acc);

    /* Partial + coalesced + CRLF */
    const char *p1 = "*ID";
    const char *p2 = "N?\r\nACQ:MODE?\n";
    freescope_line_accum_feed(&acc, (const uint8_t *)p1, strlen(p1), on_line, &log);
    CHECK(log.count == 0 && acc.has_pending != 0u, "partial line should be pending");
    freescope_line_accum_feed(&acc, (const uint8_t *)p2, strlen(p2), on_line, &log);
    CHECK(log.count == 2 && log.overflow_count == 0 && strcmp(log.last, "ACQ:MODE?") == 0,
          "coalesced lines failed");
    CHECK(acc.has_pending == 0u, "newline resets pending-line state");
    const uint8_t cr = '\r';
    freescope_line_accum_feed(&acc, &cr, 1u, on_line, &log);
    CHECK(acc.has_pending != 0u, "pure carriage return arms pending-line deadline");
    freescope_line_accum_feed(&acc, &cr, 1u, on_line, &log);
    CHECK(acc.has_pending != 0u, "continued carriage return trickle remains pending");
    const uint8_t newline = '\n';
    freescope_line_accum_feed(&acc, &newline, 1u, on_line, &log);
    CHECK(acc.has_pending == 0u, "carriage return line completes only on newline");

    /* Oversized line defense */
    uint8_t huge[400];
    memset(huge, 'A', sizeof(huge) - 1u);
    huge[sizeof(huge) - 1u] = '\n';
    freescope_line_accum_feed(&acc, huge, sizeof(huge), on_line, &log);
    CHECK(log.count == 4 && log.overflow_count == 1, "oversized line must be flagged");

    /* Recovery after overflow */
    const char *ok = "*IDN?\n";
    freescope_line_accum_feed(&acc, (const uint8_t *)ok, strlen(ok), on_line, &log);
    CHECK(log.count == 5 && log.overflow_count == 1 && log.invalid_count == 0 &&
              strcmp(log.last, "*IDN?") == 0,
          "line accumulator did not recover after overflow");

    /* Embedded NUL injection defense */
    static const uint8_t nul_cmd[] = "ACQ:RATE 1000\0junk\n";
    freescope_line_accum_feed(&acc, nul_cmd, sizeof(nul_cmd) - 1u, on_line, &log);
    CHECK(log.count == 6 && log.invalid_count == 1, "embedded NUL must be rejected");

    /* Recovery after invalid control character */
    freescope_line_accum_feed(&acc, (const uint8_t *)ok, strlen(ok), on_line, &log);
    CHECK(log.count == 7 && log.invalid_count == 1 && strcmp(log.last, "*IDN?") == 0,
          "line accumulator did not recover after embedded NUL");
}

static void test_wave_frames(void)
{
    /* Standard IEEE CRC32 test vector "123456789" -> 0xCBF43926 */
    const uint8_t vec[] = "123456789";
    CHECK(freescope_crc32(vec, 9u) == 0xCBF43926u, "CRC32 standard vector failed");

    FreescopeScopeConfig cfg;
    freescope_scope_config_init(&cfg);
    cfg.depth_points = 4096u;
    cfg.channel_mask = 0x0Fu;

    static uint8_t frame_buf[FREESCOPE_WAVE_HDR_BYTES + 4u * 4096u];
    size_t total = freescope_generate_wave_frame(&cfg, 42u, 987654u, 0u, frame_buf, sizeof(frame_buf));
    CHECK(total == FREESCOPE_WAVE_HDR_BYTES + 16384u, "4ch x 4096 frame byte size mismatch");

    FreescopeWaveHeader hdr;
    CHECK(freescope_unpack_wave_header(frame_buf, total, &hdr) == 1, "header unpack failed");
    CHECK(hdr.seq == 42u && hdr.timestamp_us == 987654u && hdr.channel_mask == 0x0Fu &&
              hdr.flags == 0x0005u && hdr.point_count == 4096u && hdr.payload_bytes == 16384u,
          "header fields/flags mismatch (CRC ON)");
    uint32_t calc_crc = freescope_crc32(frame_buf + FREESCOPE_WAVE_HDR_BYTES, hdr.payload_bytes);
    CHECK(hdr.payload_crc32 == calc_crc, "waveform payload CRC32 mismatch");

    cfg.stream_crc_enabled = 0u;
    size_t total_nocrc = freescope_generate_wave_frame(&cfg, 43u, 987700u, 0u, frame_buf, sizeof(frame_buf));
    CHECK(total_nocrc == FREESCOPE_WAVE_HDR_BYTES + 16384u, "CRC OFF frame size mismatch");
    CHECK(freescope_unpack_wave_header(frame_buf, total_nocrc, &hdr) == 1 &&
              hdr.flags == 0x0001u && hdr.payload_crc32 == 0u,
          "header flags/crc mismatch (CRC OFF)");
    cfg.stream_crc_enabled = 1u;

    /* Overflow-safe cycles_to_us check beyond 15.4 hours (~25 hours at 333.333 MHz) */
    uint64_t cycles_25h = 90000ULL * 333333343ULL + 166666671ULL; /* 90000.5 s */
    uint64_t us_25h = freescope_cycles_to_us(cycles_25h, 333333343u);
    CHECK(us_25h >= 90000499999ULL && us_25h <= 90000500001ULL,
          "cycles_to_us 25-hour overflow check failed");

    /* UDP MTU-clamped frame (<= 1408 payload bytes) */
    uint8_t udp_buf[FREESCOPE_WAVE_HDR_BYTES + FREESCOPE_UDP_MAX_PAYLOAD];
    size_t udp_total = freescope_generate_wave_frame(&cfg, 7u, 1000u, FREESCOPE_UDP_MAX_PAYLOAD,
                                                     udp_buf, sizeof(udp_buf));
    CHECK(udp_total == FREESCOPE_WAVE_HDR_BYTES + 1408u, "UDP clamped frame size mismatch");
    CHECK(freescope_unpack_wave_header(udp_buf, udp_total, &hdr) == 1 &&
              hdr.point_count == 352u && hdr.payload_bytes == 1408u,
          "UDP clamped header mismatch");

    static uint8_t v2_buf[96u + 4u * 1024u];
    cfg.depth_points = 1024u;
    size_t v2_total = freescope_generate_wave_frame_v2(&cfg, 91u, 1234u, 0u, v2_buf, sizeof(v2_buf));
    FreescopeWaveMetaV2 meta;
    CHECK(v2_total == 96u + 4096u, "v2 frame size");
    CHECK(freescope_unpack_wave_header_v2(v2_buf, v2_total, &hdr, &meta) == 1 &&
          hdr.version == 2u && hdr.header_bytes == 96u && hdr.seq == 91u &&
          meta.sample_rate_hz == cfg.sample_rate_hz && meta.timebase_ns_div == cfg.timebase_ns_div,
          "v2 header/meta round trip");
    CHECK(hdr.payload_crc32 == freescope_crc32(v2_buf + 96u, hdr.payload_bytes), "v2 payload CRC");
}

static void test_ws_protocol(void)
{
    char accept[29];
    CHECK(freescope_ws_accept_value("dGhlIHNhbXBsZSBub25jZQ==", accept) == 28u &&
          strcmp(accept, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") == 0, "RFC6455 accept vector");
    FreescopeHttpParser parser;
    freescope_http_parser_init(&parser);
    const char *part1 = "GET /ws HTTP/1.1\r\nHost: scope\r\nUpgrade: web";
    const char *part2 = "socket\r\nConnection: keep-alive, Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n";
    CHECK(freescope_http_parser_feed(&parser, (const uint8_t *)part1, strlen(part1)) == 0,
          "HTTP parser retains partial request");
    CHECK(freescope_http_parser_feed(&parser, (const uint8_t *)part2, strlen(part2)) == 1 &&
          parser.route == WEB_ROUTE_WS_UPGRADE && parser.status == 200u, "HTTP websocket route");
    /* Reject substring Connection token ("notupgrade") and non-16-byte Base64 keys */
    freescope_http_parser_init(&parser);
    const char *bad_conn = "GET /ws HTTP/1.1\r\nHost: scope\r\nUpgrade: websocket\r\nConnection: notupgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n";
    CHECK(freescope_http_parser_feed(&parser, (const uint8_t *)bad_conn, strlen(bad_conn)) < 0 &&
          parser.status == 400u, "HTTP rejects Connection: notupgrade");
    freescope_http_parser_init(&parser);
    const char *bad_key = "GET /ws HTTP/1.1\r\nHost: scope\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: shortkey\r\n\r\n";
    CHECK(freescope_http_parser_feed(&parser, (const uint8_t *)bad_key, strlen(bad_key)) < 0 &&
          parser.status == 400u, "HTTP rejects non-16-byte Sec-WebSocket-Key");
    uint8_t header[10];
    CHECK(freescope_ws_encode_header(2u, 1u, 65536u, header, sizeof(header)) == 10u &&
          header[0] == 0x82u && header[1] == 127u && header[7] == 1u && header[8] == 0u && header[9] == 0u,
          "large websocket header encoding");
    /* Reject 1-byte Close payload and invalid Close code (1005) per RFC 6455 §5.5.1 */
    FreescopeWsDecoder dec;
    freescope_ws_decoder_init(&dec);
    const uint8_t bad_close_1b[7] = {0x88u, 0x81u, 0u, 0u, 0u, 0u, 0x03u};
    CHECK(freescope_ws_decoder_feed(&dec, bad_close_1b, sizeof(bad_close_1b), NULL, NULL) == 1002u,
          "WS rejects 1-byte Close frame");
    freescope_ws_decoder_init(&dec);
    const uint8_t bad_close_1005[8] = {0x88u, 0x82u, 0u, 0u, 0u, 0u, 0x03u, 0xEDu};
    CHECK(freescope_ws_decoder_feed(&dec, bad_close_1005, sizeof(bad_close_1005), NULL, NULL) == 1002u,
          "WS rejects reserved Close code 1005");
}

typedef struct {
    int deleted;
    int moved;
    int hcopy_count;
    char last_path[256];
    char last_dst[256];
} MockFsCtx;

static int mock_sd_online(void *ctx) { (void)ctx; return 1; }
static int mock_list_page(void *ctx, const char *path, uint32_t cursor,
                          FreescopeFsEntry *entries, size_t max_entries,
                          size_t *out_count, uint32_t *out_next_cursor, uint8_t *out_eof)
{
    (void)ctx; (void)path; (void)cursor;
    if (max_entries < 2u) return FREESCOPE_FS_ERR_NO_SPACE;
    strcpy(entries[0].name, "int:/\xE6\xB3\xA2\xE5\xBD\xA2.png");
    entries[0].size = 12345u; entries[0].is_dir = 0u;
    strcpy(entries[1].name, "sd:/Freescope/report.pdf");
    entries[1].size = 54321u; entries[1].is_dir = 0u;
    *out_count = 2u; *out_next_cursor = 0u; *out_eof = 1u;
    return FREESCOPE_FS_OK;
}
static int mock_read_range(void *ctx, const char *path, uint64_t offset,
                           uint8_t *out_buf, size_t max_len, size_t *out_len)
{
    (void)ctx;
    static const char data[] = "PNG_MOCK_PAYLOAD_0123456789";
    if (strcmp(path, "int:/\xE6\xB3\xA2\xE5\xBD\xA2.png") != 0) return FREESCOPE_FS_ERR_NOT_FOUND;
    size_t total = sizeof(data) - 1u;
    if (offset >= total) { *out_len = 0u; return FREESCOPE_FS_OK; }
    size_t n = total - (size_t)offset;
    if (n > max_len) n = max_len;
    memcpy(out_buf, data + offset, n);
    *out_len = n;
    return FREESCOPE_FS_OK;
}
static int mock_remove(void *ctx, const char *path)
{
    MockFsCtx *m = (MockFsCtx *)ctx;
    if (strcmp(path, "int:/missing.png") == 0) return FREESCOPE_FS_ERR_NOT_FOUND;
    strncpy(m->last_path, path, sizeof(m->last_path) - 1u);
    ++m->deleted;
    return FREESCOPE_FS_OK;
}
static int mock_rename(void *ctx, const char *src, const char *dst)
{
    MockFsCtx *m = (MockFsCtx *)ctx;
    strncpy(m->last_path, src, sizeof(m->last_path) - 1u);
    strncpy(m->last_dst, dst, sizeof(m->last_dst) - 1u);
    ++m->moved;
    return FREESCOPE_FS_OK;
}
static int mock_hcopy(void *ctx, char *out_path, size_t out_cap)
{
    MockFsCtx *m = (MockFsCtx *)ctx;
    ++m->hcopy_count;
    strncpy(out_path, "sd:/Freescope/Freescope_0001.png", out_cap - 1u);
    out_path[out_cap - 1u] = '\0';
    return FREESCOPE_FS_OK;
}

static void test_fs_http_and_scpi(void)
{
    /* 1. HTTP /fs routes + UTF-8 %XX Chinese percent-decoding */
    FreescopeHttpParser p;
    freescope_http_parser_init(&p);
    const char *req_list = "GET /fs/list?path=int%3A%2F&cursor=16 HTTP/1.1\r\nHost: scope\r\n\r\n";
    CHECK(freescope_http_parser_feed(&p, (const uint8_t *)req_list, strlen(req_list)) == 1 &&
          p.route == WEB_ROUTE_FS_LIST && p.status == 200u, "GET /fs/list route");
    char decoded[256];
    CHECK(freescope_http_query_param(p.query, "path", decoded, sizeof(decoded)) == 1 &&
          strcmp(decoded, "int:/") == 0, "query decode path=int:/");
    CHECK(freescope_http_query_param(p.query, "cursor", decoded, sizeof(decoded)) == 1 &&
          strcmp(decoded, "16") == 0, "query decode cursor=16");

    freescope_http_parser_init(&p);
    const char *req_get = "GET /fs/file?path=int:/%E6%B3%A2%E5%BD%A2.png HTTP/1.1\r\nHost: scope\r\n\r\n";
    CHECK(freescope_http_parser_feed(&p, (const uint8_t *)req_get, strlen(req_get)) == 1 &&
          p.route == WEB_ROUTE_FS_FILE_GET, "GET /fs/file UTF-8 route");
    CHECK(freescope_http_query_param(p.query, "path", decoded, sizeof(decoded)) == 1 &&
          strcmp(decoded, "int:/\xE6\xB3\xA2\xE5\xBD\xA2.png") == 0, "UTF-8 Chinese filename decode");
    /* Reject %00 embedded NUL and truncated %E */
    CHECK(freescope_http_query_param("path=a%00b", "path", decoded, sizeof(decoded)) == -1, "reject %00");
    CHECK(freescope_http_query_param("path=abc%E", "path", decoded, sizeof(decoded)) == -1, "reject truncated %");

    freescope_http_parser_init(&p);
    const char *req_del = "DELETE /fs/file?path=int:/a.png HTTP/1.1\r\nHost: scope\r\n\r\n";
    CHECK(freescope_http_parser_feed(&p, (const uint8_t *)req_del, strlen(req_del)) == 1 &&
          p.route == WEB_ROUTE_FS_FILE_DELETE, "DELETE /fs/file route");

    freescope_http_parser_init(&p);
    const char *req_patch = "PATCH /fs/file?path=int:/a.png&to=sd:/Freescope/b.png HTTP/1.1\r\nHost: scope\r\n\r\n";
    CHECK(freescope_http_parser_feed(&p, (const uint8_t *)req_patch, strlen(req_patch)) == 1 &&
          p.route == WEB_ROUTE_FS_FILE_PATCH, "PATCH /fs/file route");
    CHECK(freescope_http_query_param(p.query, "to", decoded, sizeof(decoded)) == 1 &&
          strcmp(decoded, "sd:/Freescope/b.png") == 0, "PATCH query to=");

    /* Reject DELETE on non-/fs/file route */
    freescope_http_parser_init(&p);
    const char *bad_del = "DELETE /health HTTP/1.1\r\nHost: scope\r\n\r\n";
    CHECK(freescope_http_parser_feed(&p, (const uint8_t *)bad_del, strlen(bad_del)) < 0 &&
          p.status == 405u, "DELETE /health -> 405");

    /* 2. JSON formatter + SCPI MMEM:* / HCOP:IMM */
    MockFsCtx m;
    memset(&m, 0, sizeof(m));
    FreescopeFsBackend fs;
    memset(&fs, 0, sizeof(fs));
    fs.ctx = &m;
    fs.is_sd_online = mock_sd_online;
    fs.list_page = mock_list_page;
    fs.read_range = mock_read_range;
    fs.remove_file = mock_remove;
    fs.rename_file = mock_rename;
    fs.trigger_hcopy = mock_hcopy;

    char json[1024];
    size_t jn = freescope_fs_format_list_json(&fs, "", 0u, json, sizeof(json));
    CHECK(jn > 0u && strstr(json, "\"sd_online\":1") != NULL &&
          strstr(json, "sd:/Freescope/report.pdf") != NULL, "FS list JSON format");

    char resp[512];
    CHECK(freescope_is_fs_scpi_command("MMEMory:CATalog?") == 1, "MMEM:CAT? recognized");
    CHECK(freescope_fs_handle_scpi(&fs, "MMEM:CAT?", resp, sizeof(resp)) > 0u &&
          strstr(resp, "int:/\xE6\xB3\xA2\xE5\xBD\xA2.png,12345") != NULL &&
          strstr(resp, "sd:/Freescope/report.pdf,54321") != NULL, "MMEM:CAT? output");

    size_t dn = freescope_fs_handle_scpi(&fs, "MMEM:DATA? \"int:/\xE6\xB3\xA2\xE5\xBD\xA2.png\",4,8", resp, sizeof(resp));
    CHECK(dn > 0u && strncmp(resp, "#18MOCK_PAY\n", 12u) == 0, "MMEM:DATA? IEEE 488.2 block");

    CHECK(freescope_fs_handle_scpi(&fs, "MMEM:DEL int:/a.png", resp, sizeof(resp)) > 0u &&
          strcmp(resp, "OK\n") == 0 && m.deleted == 1, "MMEM:DEL OK");
    CHECK(freescope_fs_handle_scpi(&fs, "MMEM:DEL int:/missing.png", resp, sizeof(resp)) > 0u &&
          strncmp(resp, "ERR NOT_FOUND", 13u) == 0, "MMEM:DEL NOT_FOUND");

    CHECK(freescope_fs_handle_scpi(&fs, "MMEM:MOVE int:/a.png,sd:/Freescope/b.png", resp, sizeof(resp)) > 0u &&
          strcmp(resp, "OK\n") == 0 && m.moved == 1 &&
          strcmp(m.last_dst, "sd:/Freescope/b.png") == 0, "MMEM:MOVE OK");

    CHECK(freescope_fs_handle_scpi(&fs, "HCOPy:IMMediate", resp, sizeof(resp)) > 0u &&
          strcmp(resp, "OK sd:/Freescope/Freescope_0001.png\n") == 0 && m.hcopy_count == 1,
          "HCOP:IMM OK");

    CHECK(freescope_fs_handle_scpi(NULL, "MMEM:CAT?", resp, sizeof(resp)) > 0u &&
          strncmp(resp, "ERR STORAGE_OFFLINE", 19u) == 0, "offline backend rejected cleanly");

    /* 3. Volatile RAM FS backend (runtime Zynq CPU1 backend) */
    static FreescopeRamFs ram_fs;
    freescope_ram_fs_init(&ram_fs);
    FreescopeFsBackend ram_b = freescope_ram_fs_make_backend(&ram_fs);
    CHECK(freescope_fs_handle_scpi(&ram_b, "MMEM:CAT?", resp, sizeof(resp)) > 0u &&
          strstr(resp, "int:/README.txt") != NULL, "RAM FS initial README listed");
    CHECK(freescope_fs_handle_scpi(&ram_b, "HCOP:IMM", resp, sizeof(resp)) > 0u &&
          strstr(resp, "OK int:/Freescope_0001.txt") != NULL, "RAM FS HCOP:IMM");
    /* Rename conflict must fail with ERR EXISTS without overwriting README.txt */
    CHECK(freescope_fs_handle_scpi(&ram_b, "MMEM:MOVE int:/Freescope_0001.txt,int:/README.txt", resp, sizeof(resp)) > 0u &&
          strncmp(resp, "ERR EXISTS", 10u) == 0, "RAM FS rename conflict preserves destination");
    CHECK(freescope_fs_handle_scpi(&ram_b, "MMEM:MOVE int:/Freescope_0001.txt,int:/snap.txt", resp, sizeof(resp)) > 0u &&
          strcmp(resp, "OK\n") == 0, "RAM FS rename OK");
    CHECK(freescope_fs_handle_scpi(&ram_b, "MMEM:DATA? int:/snap.txt,0,9", resp, sizeof(resp)) > 0u &&
          strncmp(resp, "#19Freescope\n", 13u) == 0, "RAM FS read_range OK");
    CHECK(freescope_fs_handle_scpi(&ram_b, "MMEM:DEL int:/../README.txt", resp, sizeof(resp)) > 0u &&
          strncmp(resp, "ERR INVALID_PATH", 16u) == 0, "RAM FS rejects path traversal");
    CHECK(freescope_fs_handle_scpi(&ram_b, "MMEM:DEL int:/snap.txt", resp, sizeof(resp)) > 0u &&
          strcmp(resp, "OK\n") == 0, "RAM FS delete OK");

    /* 4. TCP SCPI line accumulator accepts UTF-8 Chinese filenames */
    FreescopeLineAccumulator utf8_acc;
    LineLog utf8_log;
    memset(&utf8_log, 0, sizeof(utf8_log));
    freescope_line_accum_init(&utf8_acc);
    const char *utf8_cmd = "MMEM:DATA? \"int:/\xE6\xB3\xA2\xE5\xBD\xA2.png\",0,8\n";
    freescope_line_accum_feed(&utf8_acc, (const uint8_t *)utf8_cmd, strlen(utf8_cmd), on_line, &utf8_log);
    CHECK(utf8_log.count == 1 && utf8_log.invalid_count == 0 &&
          strstr(utf8_log.last, "\xE6\xB3\xA2\xE5\xBD\xA2.png") != NULL,
          "TCP SCPI line accumulator accepts UTF-8 Chinese path");

    /* 5. Long percent-encoded PATCH query (> 450 bytes) fits widened query[1024] */
    freescope_http_parser_init(&p);
    char long_req[1200];
    int lpos = snprintf(long_req, sizeof(long_req), "PATCH /fs/file?path=int%%3A%%2F");
    for (int i = 0; i < 25; ++i) lpos += snprintf(long_req + lpos, sizeof(long_req) - (size_t)lpos, "%%E6%%B3%%A2");
    lpos += snprintf(long_req + lpos, sizeof(long_req) - (size_t)lpos, ".png&to=sd%%3A%%2FFreescope%%2F");
    for (int i = 0; i < 25; ++i) lpos += snprintf(long_req + lpos, sizeof(long_req) - (size_t)lpos, "%%E5%%BD%%A2");
    lpos += snprintf(long_req + lpos, sizeof(long_req) - (size_t)lpos, ".png HTTP/1.1\r\nHost: scope\r\n\r\n");
    CHECK(lpos > 450 && freescope_http_parser_feed(&p, (const uint8_t *)long_req, (size_t)lpos) == 1 &&
          p.route == WEB_ROUTE_FS_FILE_PATCH, "long UTF-8 PATCH query accepted");
    CHECK(freescope_http_query_param(p.query, "to", decoded, sizeof(decoded)) == 1 &&
          strncmp(decoded, "sd:/Freescope/", 14u) == 0, "long UTF-8 PATCH to= decoded");
}

int main(void)
{
    test_commands();
    test_line_framing();
    test_wave_frames();
    test_ws_protocol();
    test_fs_http_and_scpi();
    if (g_failures != 0) {
        fprintf(stderr, "net_proto_tests FAILED (%d failures)\n", g_failures);
        return 1;
    }
    printf("net_proto_tests PASSED (all assertions)\n");
    return 0;
}
