#include "link_proto.h"
#include "link_transports.h"
#include "link_zynq_client.h"
#include "stm32_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

typedef struct {
    int mode; /* 0 = sync applied, 1 = async accepted, -1 = fail */
    uint32_t apply_calls;
} FakeFrontendHal;

static int fake_apply_frontend(void* ctx, uint8_t ch, uint8_t term, uint8_t atten, uint8_t coup)
{
    FakeFrontendHal* hal = (FakeFrontendHal*)ctx;
    (void)ch; (void)term; (void)atten; (void)coup;
    ++hal->apply_calls;
    return hal->mode;
}

static uint32_t next_rng(uint32_t* s)
{
    uint32_t x = *s;
    x ^= x << 13u;
    x ^= x >> 17u;
    x ^= x << 5u;
    *s = x;
    return x;
}

static void test_wire_vector_matches_gm1_fsrpc(void)
{
    static const uint8_t kGoldenWire[32] = {
        0x4Bu, 0x4Cu, 0x53u, 0x46u, 0x01u, 0x02u, 0x2Au, 0x00u,
        0x06u, 0x00u, 0x00u, 0x00u, 0x78u, 0x56u, 0x34u, 0x12u,
        0x04u, 0x00u, 0x00u, 0x00u, 0x4Fu, 0x18u, 0xDDu, 0xE2u,
        0xCDu, 0xFBu, 0x3Cu, 0xB6u, 0x01u, 0x02u, 0x03u, 0x04u
    };
    FsLinkHeader hdr;
    const uint8_t* pl = NULL;
    uint8_t re_enc[64];
    size_t n;

    CHECK(fslink_decode(kGoldenWire, sizeof(kGoldenWire), &hdr, &pl) == FSLINK_OK);
    CHECK(hdr.channel == FSLINK_CH_FSRPC && hdr.seq == 42u && hdr.cmd == 0x0006u);
    CHECK(hdr.session_id == 0x12345678u && hdr.payload_len == 4u && pl != NULL);
    n = fslink_encode(&hdr, pl, 4u, re_enc, sizeof(re_enc));
    CHECK(n == sizeof(kGoldenWire) && memcmp(re_enc, kGoldenWire, sizeof(kGoldenWire)) == 0);

    /* Max FSRPC payload (32768 + 64 = 32832 bytes) */
    {
        static uint8_t big_pl[FSLINK_MAX_PAYLOAD];
        static uint8_t big_wire[FSLINK_HDR_BYTES + FSLINK_MAX_PAYLOAD];
        FsLinkHeader big_rx;
        const uint8_t* big_rx_pl = NULL;
        size_t big_n;
        big_pl[0] = 0xA5u;
        big_pl[FSLINK_MAX_PAYLOAD - 1u] = 0x5Au;
        big_n = fslink_encode(&hdr, big_pl, sizeof(big_pl), big_wire, sizeof(big_wire));
        CHECK(big_n == sizeof(big_wire));
        CHECK(fslink_decode(big_wire, big_n, &big_rx, &big_rx_pl) == FSLINK_OK);
        CHECK(big_rx.payload_len == FSLINK_MAX_PAYLOAD);
        CHECK(big_rx_pl[0] == 0xA5u && big_rx_pl[FSLINK_MAX_PAYLOAD - 1u] == 0x5Au);
    }
}

static void test_stream_resync_noise_truncation_and_missing_payload(void)
{
    uint8_t scratch[256];
    FsLinkStreamRx rx;
    uint8_t frame1[64], frame2[64], stream_buf[256], out_frame[128];
    FsLinkHeader h1, h2, out_h;
    uint8_t pl1[4] = { 10u, 20u, 30u, 40u };
    uint8_t pl2[3] = { 0xDEu, 0xADu, 0xBEu };
    size_t n1, n2, pos = 0u, off = 0u, out_len = 0u;
    int got_count = 0;

    CHECK(fslink_stream_init(&rx, scratch, sizeof(scratch)) == FSLINK_OK);

    memset(&h1, 0, sizeof(h1));
    h1.channel = FSLINK_CH_CONTROL; h1.seq = 1u; h1.cmd = FSLINK_CMD_PING; h1.session_id = 0x11u;
    n1 = fslink_encode(&h1, pl1, sizeof(pl1), frame1, sizeof(frame1));
    CHECK(n1 == 32u);

    memset(&h2, 0, sizeof(h2));
    h2.channel = FSLINK_CH_EVENT; h2.seq = 2u; h2.cmd = FSLINK_CMD_TOUCH_EVENT; h2.session_id = 0x11u;
    n2 = fslink_encode(&h2, pl2, sizeof(pl2), frame2, sizeof(frame2));
    CHECK(n2 == 31u);

    /* R2 High #1 exact regression: valid 28-byte header declaring 100-byte payload (payload omitted!)
     * immediately followed by a valid 28-byte empty-payload PING frame -> MUST NOT stall! */
    {
        uint8_t big_frame[160], small_frame[64], combined[128];
        uint8_t big_pl[100];
        FsLinkHeader hbig, hsmall;
        size_t nbig, nsmall, c_consumed = 0u, c_len = 0u;
        int rc;
        memset(big_pl, 0x33, sizeof(big_pl));
        memset(&hbig, 0, sizeof(hbig));
        hbig.channel = FSLINK_CH_CONTROL; hbig.seq = 90u; hbig.cmd = FSLINK_CMD_PING; hbig.session_id = 0x11u;
        nbig = fslink_encode(&hbig, big_pl, sizeof(big_pl), big_frame, sizeof(big_frame));
        CHECK(nbig == 128u);

        memset(&hsmall, 0, sizeof(hsmall));
        hsmall.channel = FSLINK_CH_CONTROL; hsmall.seq = 91u; hsmall.cmd = FSLINK_CMD_PING; hsmall.session_id = 0x11u;
        nsmall = fslink_encode(&hsmall, NULL, 0u, small_frame, sizeof(small_frame));
        CHECK(nsmall == 28u);

        memcpy(combined, big_frame, 28u);            /* header only, 100B payload missing! */
        memcpy(combined + 28u, small_frame, nsmall); /* immediate valid 28B frame */
        rc = fslink_stream_feed(&rx, combined, 28u + nsmall, &c_consumed,
                                out_frame, sizeof(out_frame), &c_len, &out_h);
        CHECK(rc == 1 && c_len == 28u && out_h.seq == 91u);
        fslink_stream_reset(&rx);
    }

    /* Full nasty stream: noise + false magic + truncated prefix + CRC flip + valid frames */
    {
        static const uint8_t kJunk[12] = { 0x12u, 0x34u, 0x4Bu, 0x4Cu, 0x53u, 0x46u, 0x01u, 0xFFu, 0xEEu, 0xDDu, 0xCCu, 0xBBu };
        uint8_t bad_f1[64];
        memcpy(bad_f1, frame1, n1);
        bad_f1[n1 - 1u] ^= 0x01u;

        memcpy(stream_buf + pos, kJunk, sizeof(kJunk)); pos += sizeof(kJunk);
        memcpy(stream_buf + pos, frame1, 20u); pos += 20u;
        memcpy(stream_buf + pos, bad_f1, n1); pos += n1;
        memcpy(stream_buf + pos, frame1, n1); pos += n1;
        stream_buf[pos++] = 0xAAu;
        stream_buf[pos++] = 0x4Bu;
        stream_buf[pos++] = 0x4Cu;
        memcpy(stream_buf + pos, frame2, n2); pos += n2;
    }

    while (off < pos) {
        size_t chunk = ((pos - off) > 5u) ? 5u : (pos - off);
        size_t consumed = 0u;
        int rc = fslink_stream_feed(&rx, stream_buf + off, chunk, &consumed,
                                    out_frame, sizeof(out_frame), &out_len, &out_h);
        off += consumed;
        while (rc == 1) {
            ++got_count;
            if (got_count == 1) {
                CHECK(out_len == n1 && out_h.seq == 1u && memcmp(out_frame, frame1, n1) == 0);
            } else if (got_count == 2) {
                CHECK(out_len == n2 && out_h.seq == 2u && memcmp(out_frame, frame2, n2) == 0);
            }
            rc = fslink_stream_feed(&rx, NULL, 0u, &consumed,
                                    out_frame, sizeof(out_frame), &out_len, &out_h);
        }
        CHECK(rc == 0);
    }
    CHECK(got_count == 2 && rx.hdr_crc_errors > 0u && rx.payload_crc_errors > 0u);
}

typedef struct {
    Stm32Core* peer;
    int fail_sync_snapshot;
    int force_crc_once;
    uint8_t resp[128];
    size_t resp_len;
    uint32_t last_backoff;
} FaultControlSim;

static void fc_backoff(void* ctx, uint32_t d) { ((FaultControlSim*)ctx)->last_backoff = d; }

static int fc_send(void* ctx, const uint8_t* frame, size_t len)
{
    FaultControlSim* s = (FaultControlSim*)ctx;
    FsLinkHeader h;
    s->resp_len = 0u;
    if (fslink_decode(frame, len, &h, NULL) == FSLINK_OK &&
        h.cmd == FSLINK_CMD_SYNC_SNAPSHOT && s->fail_sync_snapshot) {
        return -1; /* force snapshot failure */
    }
    if (stm32_core_handle_frame(s->peer, frame, len, s->resp, sizeof(s->resp), &s->resp_len) != FSLINK_OK) {
        return -1;
    }
    if (s->force_crc_once && s->resp_len > 28u) {
        s->force_crc_once = 0;
        s->resp[s->resp_len - 1u] ^= 0xAAu;
    }
    return 0;
}

static int fc_recv(void* ctx, uint8_t* out_buf, size_t cap, size_t* out_len, uint32_t timeout_ms)
{
    FaultControlSim* s = (FaultControlSim*)ctx;
    (void)timeout_ms;
    if (s->resp_len == 0u || s->resp_len > cap) return FSLINK_ERR_TIMEOUT;
    memcpy(out_buf, s->resp, s->resp_len);
    *out_len = s->resp_len;
    s->resp_len = 0u;
    return FSLINK_OK;
}

static void test_inputs_touch_3state_tokens_and_resync_failure(void)
{
    Stm32Core core;
    FakeFrontendHal fhal;
    Stm32BoardHal hal;
    FsLinkI2cSim i2c_sim;
    FsLinkTransport i2c_tr;
    FsLinkZynqClient cli;
    char ui_cmd[64];
    uint8_t ack = 99u;
    uint32_t tok_a, tok_b;

    memset(&fhal, 0, sizeof(fhal));
    memset(&hal, 0, sizeof(hal));
    hal.ctx = &fhal;
    hal.apply_frontend = fake_apply_frontend;

    stm32_core_init(&core, 0x55AA1234u, &hal);
    fslink_i2c_sim_init(&i2c_sim, &core, &i2c_tr);
    fslink_client_init(&cli, &i2c_tr);

    /* 1. Button + Knob + Touch polled directly via transport IRQ -> fslink_client_poll_event() */
    stm32_core_poll_button(&core, 3u, 1u, 10u);
    CHECK(fslink_client_poll_event(&cli, ui_cmd, sizeof(ui_cmd)) == 0);
    stm32_core_poll_button(&core, 3u, 1u, 15u);
    stm32_core_poll_button(&core, 3u, 1u, 10u);
    CHECK(fslink_client_poll_event(&cli, ui_cmd, sizeof(ui_cmd)) == 1 && strcmp(ui_cmd, "UI:KEY 3 1") == 0);

    stm32_core_poll_button(&core, 3u, 1u, 750u);
    CHECK(fslink_client_poll_event(&cli, ui_cmd, sizeof(ui_cmd)) == 1 && strcmp(ui_cmd, "UI:KEY 3 2") == 0);

    {
        static const uint8_t seq_cw[4] = { 2u, 3u, 1u, 0u };
        int i;
        for (i = 0; i < 4; ++i) stm32_core_poll_knob(&core, 0u, seq_cw[i], 100u);
        CHECK(fslink_client_poll_event(&cli, ui_cmd, sizeof(ui_cmd)) == 1 && strcmp(ui_cmd, "UI:KNOB 1") == 0);
        for (i = 0; i < 4; ++i) stm32_core_poll_knob(&core, 0u, seq_cw[i], 110u);
        CHECK(fslink_client_poll_event(&cli, ui_cmd, sizeof(ui_cmd)) == 1 && strcmp(ui_cmd, "UI:KNOB 4") == 0);
    }

    stm32_core_push_touch(&core, 1u, 1080u, 540u);
    CHECK(fslink_client_poll_event(&cli, ui_cmd, sizeof(ui_cmd)) == 1 && strcmp(ui_cmd, "UI:TOUCH DOWN 1080 540") == 0);
    stm32_core_push_touch(&core, 2u, 1100u, 550u);
    CHECK(fslink_client_poll_event(&cli, ui_cmd, sizeof(ui_cmd)) == 1 && strcmp(ui_cmd, "UI:TOUCH MOVE 1100 550") == 0);
    stm32_core_push_touch(&core, 0u, 1100u, 550u);
    CHECK(fslink_client_poll_event(&cli, ui_cmd, sizeof(ui_cmd)) == 1 && strcmp(ui_cmd, "UI:TOUCH UP 1100 550") == 0);

    /* 2. Sync APPLIED, Async ACCEPTED + completion via poll_event, and R2 High #3 late-token rejection! */
    fhal.mode = 0;
    CHECK(fslink_client_set_frontend(&cli, 0u, 1u, 1u, 1u, &ack) == FSLINK_OK && ack == STM32_FE_APPLIED);

    /* Request A accepted async, then timed out -> applied stays (1,1,1) */
    fhal.mode = 1;
    stm32_core_tick(&core, 1000u);
    CHECK(fslink_client_set_frontend(&cli, 0u, 0u, 0u, 2u, &ack) == FSLINK_OK && ack == STM32_FE_ACCEPTED);
    tok_a = core.fe[0].in_flight_token;
    stm32_core_tick(&core, 1200u);
    CHECK(core.fe[0].status == STM32_FE_FAILED && core.fe[0].applied.term_50ohm == 1u);
    CHECK(fslink_client_poll_event(&cli, ui_cmd, sizeof(ui_cmd)) == 1);
    CHECK(cli.fe[0].status == STM32_FE_FAILED && cli.fe[0].applied.term_50ohm == 1u);

    /* Request B accepted async -> now deliver Request A's LATE completion (tok_a) -> MUST be rejected! */
    CHECK(fslink_client_set_frontend(&cli, 0u, 0u, 1u, 0u, &ack) == FSLINK_OK && ack == STM32_FE_ACCEPTED);
    tok_b = core.fe[0].in_flight_token;
    CHECK(tok_b != tok_a);
    CHECK(stm32_core_complete_frontend(&core, 0u, tok_a, 1, 1210u) == FSLINK_ERR_INVAL);
    CHECK(core.fe[0].has_in_flight == 1u && core.fe[0].status == STM32_FE_ACCEPTED && core.fe[0].applied.term_50ohm == 1u);

    /* Now deliver Request B's genuine completion (tok_b) -> transitions to APPLIED via poll_event! */
    CHECK(stm32_core_complete_frontend(&core, 0u, tok_b, 1, 1220u) == FSLINK_OK);
    CHECK(fslink_client_poll_event(&cli, ui_cmd, sizeof(ui_cmd)) == 1);
    CHECK(cli.fe[0].has_in_flight == 0u && cli.fe[0].status == STM32_FE_APPLIED);
    CHECK(cli.fe[0].applied.term_50ohm == 0u && cli.fe[0].applied.atten_10x == 1u && cli.fe[0].applied.coupling == 0u);

    /* 3. R2 Medium #1: Stale-session SET_FRONTEND MUST NOT call HAL (and replay returns cached error)! */
    fhal.mode = 0;
    {
        FsLinkHeader req_hdr;
        uint8_t pl_a[4] = { 1u, 1u, 0u, 0u };
        uint8_t pl_b[4] = { 1u, 0u, 1u, 1u };
        uint8_t wire_stale[64], wire_a[64], wire_b[64], resp1[64], resp2[64];
        size_t ns, na, nb, r1 = 0u, r2 = 0u;
        uint32_t calls_before = fhal.apply_calls;

        memset(&req_hdr, 0, sizeof(req_hdr));
        req_hdr.channel = FSLINK_CH_CONTROL;
        req_hdr.seq = 777u;
        req_hdr.cmd = FSLINK_CMD_SET_FRONTEND;
        req_hdr.flags = FSLINK_FLAG_ACK_REQ;
        req_hdr.session_id = core.session_id - 1u; /* STALE session */
        ns = fslink_encode(&req_hdr, pl_a, sizeof(pl_a), wire_stale, sizeof(wire_stale));

        CHECK(stm32_core_handle_frame(&core, wire_stale, ns, resp1, sizeof(resp1), &r1) == FSLINK_OK);
        CHECK(stm32_core_handle_frame(&core, wire_stale, ns, resp2, sizeof(resp2), &r2) == FSLINK_OK);
        CHECK(fhal.apply_calls == calls_before); /* ZERO HAL calls on stale session! */

        /* Valid session: exact retry dedups; different payload executes fresh */
        req_hdr.session_id = core.session_id;
        na = fslink_encode(&req_hdr, pl_a, sizeof(pl_a), wire_a, sizeof(wire_a));
        nb = fslink_encode(&req_hdr, pl_b, sizeof(pl_b), wire_b, sizeof(wire_b));
        CHECK(stm32_core_handle_frame(&core, wire_a, na, resp1, sizeof(resp1), &r1) == FSLINK_OK);
        CHECK(fhal.apply_calls == calls_before + 1u);
        CHECK(stm32_core_handle_frame(&core, wire_a, na, resp2, sizeof(resp2), &r2) == FSLINK_OK);
        CHECK(fhal.apply_calls == calls_before + 1u);
        CHECK(stm32_core_handle_frame(&core, wire_b, nb, resp2, sizeof(resp2), &r2) == FSLINK_OK);
        CHECK(fhal.apply_calls == calls_before + 2u);
    }

    /* 4. R2 High #2 + #4: 32-bit backoff overflow saturation + reset resync failure propagation! */
    {
        Stm32Core c2;
        FaultControlSim fcs;
        FsLinkTransport tr;
        FsLinkZynqClient cli2;
        uint8_t a = 0u;

        stm32_core_init(&c2, 100u, &hal);
        memset(&fcs, 0, sizeof(fcs));
        fcs.peer = &c2;
        memset(&tr, 0, sizeof(tr));
        tr.ctx = &fcs;
        tr.send_frame = fc_send;
        tr.recv_frame = fc_recv;
        tr.backoff_ms = fc_backoff;
        fslink_client_init(&cli2, &tr);
        cli2.base_backoff_ms = 0x80000000u; /* Must NOT wrap to 0 on shift! */
        cli2.max_backoff_ms = 32u;

        CHECK(fslink_client_ping(&cli2) == FSLINK_OK);
        CHECK(fslink_client_set_frontend(&cli2, 0u, 1u, 0u, 1u, &a) == FSLINK_OK && a == STM32_FE_APPLIED);
        CHECK(fslink_client_set_frontend(&cli2, 1u, 0u, 1u, 2u, &a) == FSLINK_OK && a == STM32_FE_APPLIED);
        CHECK(fslink_client_set_frontend(&cli2, 2u, 1u, 1u, 2u, &a) == FSLINK_OK && a == STM32_FE_APPLIED);
        CHECK(fslink_client_set_frontend(&cli2, 3u, 1u, 0u, 0u, &a) == FSLINK_OK && a == STM32_FE_APPLIED);

        /* Verify huge base_backoff_ms clamps to 32 ms (never wraps to 0) on CRC retry */
        fcs.force_crc_once = 1;
        CHECK(fslink_client_ping(&cli2) == FSLINK_OK);
        CHECK(cli2.crc_errors == 1u && fcs.last_backoff == 32u);

        /* Reset STM32 -> force SYNC_SNAPSHOT failure -> ping MUST return FSLINK_ERR_SESSION! */
        stm32_core_init(&c2, 101u, &hal);
        fcs.fail_sync_snapshot = 1;
        CHECK(fslink_client_ping(&cli2) == FSLINK_ERR_SESSION);
        CHECK(cli2.needs_resync == 1u);
        CHECK(fslink_client_ping(&cli2) == FSLINK_ERR_SESSION); /* stays failed until resync succeeds! */

        /* Allow SYNC_SNAPSHOT -> next ping succeeds and restores ALL 4 channels on STM32 & Zynq! */
        fcs.fail_sync_snapshot = 0;
        CHECK(fslink_client_ping(&cli2) == FSLINK_OK);
        CHECK(cli2.needs_resync == 0u && cli2.peer_session_id == 101u);
        {
            uint8_t ch;
            for (ch = 0u; ch < 4u; ++ch) {
                CHECK(c2.fe[ch].applied.term_50ohm == cli2.fe[ch].desired.term_50ohm);
                CHECK(c2.fe[ch].applied.atten_10x == cli2.fe[ch].desired.atten_10x);
                CHECK(c2.fe[ch].applied.coupling == cli2.fe[ch].desired.coupling);
                CHECK(cli2.fe[ch].applied.term_50ohm == cli2.fe[ch].desired.term_50ohm);
                CHECK(cli2.fe[ch].applied.atten_10x == cli2.fe[ch].desired.atten_10x);
                CHECK(cli2.fe[ch].applied.coupling == cli2.fe[ch].desired.coupling);
            }
        }
    }
}

static void test_one_million_wire_frames_fault_injection(void)
{
    Stm32Core core;
    FakeFrontendHal fhal;
    Stm32BoardHal hal;
    FsLinkSpiIrqSim spi_sim;
    FsLinkTransport spi_tr;
    FsLinkZynqClient cli;
    uint32_t i;
    uint32_t rng = 0x9E3779B9u;

    memset(&fhal, 0, sizeof(fhal));
    memset(&hal, 0, sizeof(hal));
    hal.ctx = &fhal;
    hal.apply_frontend = fake_apply_frontend;

    stm32_core_init(&core, 0x10000001u, &hal);
    fslink_spi_sim_init(&spi_sim, &core, 0xCAFEBABEu,
                        FSLINK_FAULT_DROP | FSLINK_FAULT_CRC | FSLINK_FAULT_NOISE |
                        FSLINK_FAULT_TRUNCATE | FSLINK_FAULT_SEND_ERR,
                        &spi_tr);
    fslink_client_init(&cli, &spi_tr);
    cli.max_retries = 10u;

    CHECK(fslink_client_ping(&cli) == FSLINK_OK);

    /* Phase A: 200,000 end-to-end client<->STM32 SPI+IRQ bidirectional FsLinkStreamRx transactions */
    for (i = 0u; i < 200000u; ++i) {
        uint8_t ch = (uint8_t)(i & 3u);
        uint8_t term = (uint8_t)((i >> 2u) & 1u);
        uint8_t atten = (uint8_t)((i >> 3u) & 1u);
        uint8_t coup = (uint8_t)(i % 3u);
        uint8_t ack = 99u;
        int reset_now = (i > 0u && (i % 25000u) == 0u);

        if (reset_now) {
            stm32_core_init(&core, 0x10000001u + (i / 25000u), &hal);
        }
        CHECK(fslink_client_set_frontend(&cli, ch, term, atten, coup, &ack) == FSLINK_OK);
        CHECK(ack == STM32_FE_APPLIED);
        if (reset_now) {
            /* Verify ALL 4 channels were genuinely restored on STM32 after reset resync! */
            uint8_t c;
            for (c = 0u; c < 4u; ++c) {
                CHECK(core.fe[c].applied.term_50ohm == cli.fe[c].desired.term_50ohm);
                CHECK(core.fe[c].applied.atten_10x == cli.fe[c].desired.atten_10x);
                CHECK(core.fe[c].applied.coupling == cli.fe[c].desired.coupling);
            }
        }
    }

    CHECK(cli.resync_count == 7u);
    CHECK(cli.send_errors > 0u);
    CHECK(cli.crc_errors > 0u); /* CRC flips genuinely accounted in cli.crc_errors! */
    CHECK(cli.timeouts > 0u);
    CHECK(cli.total_backoff_ms > 0u);
    CHECK(spi_sim.peer_rx_stream.frames_ok >= 200000u);

    /* Phase B: 800,000 end-to-end byte-stream resync frames through FsLinkStreamRx */
    {
        uint8_t scratch[256];
        FsLinkStreamRx stream;
        uint8_t wire[128], out_frame[128];
        uint32_t stream_ok = 0u;
        CHECK(fslink_stream_init(&stream, scratch, sizeof(scratch)) == FSLINK_OK);

        for (i = 0u; i < 800000u; ++i) {
            uint32_t r = next_rng(&rng);
            FsLinkHeader tx, rx;
            uint8_t pl[8];
            size_t n, consumed = 0u, out_len = 0u, split;
            int got;

            if ((r & 15u) == 0u) {
                uint8_t noise[7];
                noise[0] = (uint8_t)(r & 0xFFu);
                noise[1] = 0x4Bu; noise[2] = 0x4Cu; noise[3] = 0x53u; noise[4] = 0x46u;
                noise[5] = (uint8_t)((r >> 8u) & 0xFFu);
                noise[6] = (uint8_t)((r >> 16u) & 0xFFu);
                (void)fslink_stream_feed(&stream, noise, sizeof(noise), &consumed,
                                         out_frame, sizeof(out_frame), &out_len, &rx);
            }

            memset(&tx, 0, sizeof(tx));
            tx.channel = (uint8_t)(r % 3u);
            tx.seq = (uint16_t)(i & 0xFFFFu);
            tx.cmd = (uint16_t)(0x0010u + (r & 7u));
            tx.session_id = 0x42424242u;
            pl[0] = (uint8_t)(r & 0xFFu);
            pl[1] = (uint8_t)((r >> 8u) & 0xFFu);
            pl[2] = (uint8_t)((r >> 16u) & 0xFFu);
            pl[3] = (uint8_t)((r >> 24u) & 0xFFu);
            n = fslink_encode(&tx, pl, 4u, wire, sizeof(wire));
            CHECK(n == 32u);

            if ((r & 31u) == 7u) {
                size_t cut = 5u + (r % 24u);
                (void)fslink_stream_feed(&stream, wire, cut, &consumed,
                                         out_frame, sizeof(out_frame), &out_len, &rx);
            }

            split = 1u + (r % (n - 1u));
            got = fslink_stream_feed(&stream, wire, split, &consumed,
                                     out_frame, sizeof(out_frame), &out_len, &rx);
            CHECK(got == 0 && consumed == split);
            got = fslink_stream_feed(&stream, wire + split, n - split, &consumed,
                                     out_frame, sizeof(out_frame), &out_len, &rx);
            CHECK(got == 1 && out_len == n && rx.seq == tx.seq && rx.cmd == tx.cmd);
            ++stream_ok;
        }
        CHECK(stream_ok == 800000u && stream.frames_ok == 800000u);
        printf("1,000,000-frame end-to-end wire fault-injection PASSED: "
               "ctrl=200000 (resyncs=%u, send_err=%u, crc_err=%u, timeouts=%u, backoff_ms=%u, "
               "noise_B=%u, trunc=%u), stream_resync=800000 (skipped_B=%u).\n",
               cli.resync_count, cli.send_errors, cli.crc_errors, cli.timeouts, cli.total_backoff_ms,
               spi_sim.injected_noise_bytes, spi_sim.injected_truncations, stream.resync_bytes_skipped);
    }
}

int main(void)
{
    test_wire_vector_matches_gm1_fsrpc();
    test_stream_resync_noise_truncation_and_missing_payload();
    test_inputs_touch_3state_tokens_and_resync_failure();
    test_one_million_wire_frames_fault_injection();
    printf("All GM-2 tests PASSED.\n");
    return 0;
}
