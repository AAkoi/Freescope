#include "amp_ipc.h"
#include "scope_proto.h"
#include "ws_proto.h"

#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(condition, message) do { \
    if (!(condition)) { fprintf(stderr, "FAIL: %s\n", (message)); ++failures; } \
} while (0)

static void test_command_ring(void)
{
    static FreescopeAmpIpc ipc;
    FreescopeAmpCommand command;
    memset(&ipc, 0, sizeof(ipc));
    for (uint32_t seq = 0u; seq < FREESCOPE_AMP_COMMAND_COUNT; ++seq) {
        char text[32];
        (void)snprintf(text, sizeof(text), "CH%u:STATE ON", (unsigned)(seq % 4u + 1u));
        CHECK(freescope_amp_command_push(&ipc, seq, text), "command ring accepts available slot");
    }
    CHECK(!freescope_amp_command_push(&ipc, 99u, "overflow"), "command ring reports full");
    for (uint32_t seq = 0u; seq < FREESCOPE_AMP_COMMAND_COUNT; ++seq) {
        CHECK(freescope_amp_command_pop(&ipc, &command), "command ring pops queued slot");
        CHECK(command.seq == seq && strncmp(command.cmd, "CH", 2u) == 0,
              "command sequence and payload survive transfer");
    }
    CHECK(!freescope_amp_command_pop(&ipc, &command), "command ring reports empty");
    for (uint32_t seq = 0u; seq < 128u; ++seq) {
        CHECK(freescope_amp_command_push(&ipc, seq, "ACQ:AUTO"), "command ring wraps repeatedly");
        CHECK(freescope_amp_command_pop(&ipc, &command) && command.seq == seq,
              "wrapped command keeps sequence");
    }
}

static void test_response_and_wave_handoff(void)
{
    static FreescopeAmpIpc ipc;
    FreescopeAmpWaveSlot source;
    memset(&ipc, 0, sizeof(ipc));
    memset(&source, 0, sizeof(source));
    freescope_amp_set_response(&ipc, 41u, "OK\n");
    CHECK(ipc.resp_seq == 41u && strcmp(ipc.resp, "OK\n") == 0,
          "response publishes data before sequence");

    source.seq = 17u;
    source.model_revision = 82u;
    source.waveform_revision = 103u;
    source.channel_mask = 0x0fu;
    source.point_count = FREESCOPE_AMP_POINTS;
    source.pane_masks[0] = 0x5u;
    source.pane_masks[1] = 0xau;
    source.samples[2][511] = -37;
    strcpy(source.state_json, "{\"model_revision\":82,\"ch\":[1,1,1,1]}");
    CHECK(freescope_amp_publish_wave(&ipc, &source), "wave slot publishes");
    const volatile FreescopeAmpWaveSlot *latest = freescope_amp_latest_wave(&ipc);
    FreescopeAmpWaveSlot copy;
    CHECK(freescope_amp_copy_latest_wave(&ipc, &copy), "triple-buffer snapshot copies consistently");
    CHECK(latest != NULL && latest->seq == source.seq && latest->model_revision == 82u,
          "latest waveform metadata is visible");
    CHECK(latest != NULL && latest->pane_masks[1] == 0xau && latest->samples[2][511] == -37,
          "pane geometry and ADC sample are visible");
    CHECK(latest != NULL && strcmp((const char *)latest->state_json, source.state_json) == 0,
          "model JSON snapshot accompanies waveform");
    CHECK(copy.seq == source.seq && copy.model_revision == source.model_revision,
          "copied triple-buffer snapshot preserves revisions");

    const char *ui_sample = "{\"ui\":1,\"menu\":1,\"page\":2}";
    char ui_copy[64];
    uint32_t ui_gen = 0u;
    CHECK(freescope_amp_ui_publish(&ipc, ui_sample, strlen(ui_sample)),
          "ui JSON publishes cleanly");
    CHECK(freescope_amp_ui_copy(&ipc, ui_copy, sizeof(ui_copy), &ui_gen) == strlen(ui_sample),
          "ui JSON seqlock copies exact length");
    CHECK(strcmp(ui_copy, ui_sample) == 0 && ui_gen != 0u && (ui_gen & 1u) == 0u,
          "ui JSON contents and even generation match");

    FreescopeAmpSpectrum spec_src, spec_dst;
    memset(&spec_src, 0, sizeof(spec_src));
    memset(&spec_dst, 0, sizeof(spec_dst));
    spec_src.magic = FREESCOPE_SPEC_MAGIC;
    spec_src.seq = 7u;
    spec_src.fft_size = 4096u;
    spec_src.bin_count = 512u;
    spec_src.source_ch = 2u;
    spec_src.window = 6u;
    spec_src.active = 1u;
    spec_src.fund_hz = 500000.0f;
    spec_src.bins_cdbv[123] = -1097;
    uint32_t spec_gen = 0u;
    CHECK(freescope_amp_spec_publish(&ipc, &spec_src), "spectrum publishes cleanly");
    CHECK(freescope_amp_spec_copy(&ipc, &spec_dst, &spec_gen), "spectrum seqlock copies cleanly");
    CHECK(spec_dst.magic == FREESCOPE_SPEC_MAGIC && spec_dst.fft_size == 4096u &&
          spec_dst.bins_cdbv[123] == -1097 && spec_gen != 0u && (spec_gen & 1u) == 0u,
          "spectrum payload and even generation match");
}

static void test_http_and_websocket_validation(void)
{
    FreescopeHttpParser parser;
    const uint8_t request[] = "GET /ws HTTP/1.1\r\nHost: scope\r\nUpgrade: websocket\r\n"
                              "Connection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
                              "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n";
    freescope_http_parser_init(&parser);
    CHECK(freescope_http_parser_feed(&parser, request, sizeof(request) - 1u) == 1,
          "valid WebSocket upgrade parses");
    CHECK(parser.route == WEB_ROUTE_WS_UPGRADE, "WebSocket route is recognized");
    CHECK(freescope_http_parser_feed(&parser, (const uint8_t *)"X", 1u) == -1,
          "completed HTTP parser rejects trailing bytes");
}

extern int test_amp_bus(void);
extern int test_amp_link(void);

int main(void)
{
    test_command_ring();
    test_response_and_wave_handoff();
    test_http_and_websocket_validation();
    failures += test_amp_bus();
    failures += test_amp_link();
    if (failures != 0) {
        fprintf(stderr, "%d AMP IPC test(s) failed\n", failures);
        return 1;
    }
    puts("amp_ipc_tests: PASS");
    return 0;
}
