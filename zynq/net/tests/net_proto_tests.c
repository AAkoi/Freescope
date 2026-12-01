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

int main(void)
{
    test_commands();
    test_line_framing();
    test_wave_frames();
    test_ws_protocol();
    if (g_failures != 0) {
        fprintf(stderr, "net_proto_tests FAILED (%d failures)\n", g_failures);
        return 1;
    }
    printf("net_proto_tests PASSED (all assertions)\n");
    return 0;
}
