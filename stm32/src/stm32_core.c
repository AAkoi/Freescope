#include "stm32_core.h"

#include <string.h>

static void push_ev(Stm32Core* core, uint16_t cmd, const uint8_t* payload, uint8_t len)
{
    Stm32QueuedEvent* slot;
    if (core == NULL || len > 8u) return;
    if (core->ev_count >= STM32_EVENT_QUEUE) {
        /* Drop oldest event to remain bounded and non-blocking */
        core->ev_tail = (uint8_t)((core->ev_tail + 1u) % STM32_EVENT_QUEUE);
        --core->ev_count;
    }
    slot = &core->ev_q[core->ev_head];
    slot->cmd = cmd;
    slot->len = len;
    if (len > 0u) memcpy(slot->payload, payload, len);
    core->ev_head = (uint8_t)((core->ev_head + 1u) % STM32_EVENT_QUEUE);
    ++core->ev_count;
}

static void push_fe_status_ev(Stm32Core* core, uint8_t ch)
{
    uint8_t ev[5];
    if (core == NULL || ch >= STM32_CHANNEL_COUNT) return;
    ev[0] = ch;
    ev[1] = core->fe[ch].status;
    ev[2] = core->fe[ch].applied.term_50ohm;
    ev[3] = core->fe[ch].applied.atten_10x;
    ev[4] = core->fe[ch].applied.coupling;
    push_ev(core, FSLINK_CMD_FRONTEND_STATUS, ev, 5u);
}

void stm32_core_init(Stm32Core* core, uint32_t session_id, const Stm32BoardHal* hal)
{
    uint8_t ch;
    if (core == NULL) return;
    memset(core, 0, sizeof(*core));
    core->session_id = (session_id != 0u) ? session_id : 1u;
    core->debounce_ms = 20u;
    core->long_press_ms = 700u;
    core->fe_timeout_ms = 100u;
    if (hal != NULL) {
        core->hal = *hal;
    }
    for (ch = 0u; ch < STM32_CHANNEL_COUNT; ++ch) {
        core->fe[ch].status = STM32_FE_APPLIED;
        core->fe[ch].in_flight_timeout_ms = core->fe_timeout_ms;
    }
}

void stm32_core_tick(Stm32Core* core, uint32_t now_ms)
{
    uint8_t ch;
    if (core == NULL) return;
    core->now_ms = now_ms;
    for (ch = 0u; ch < STM32_CHANNEL_COUNT; ++ch) {
        Stm32FrontendChannel* f = &core->fe[ch];
        if (f->has_in_flight) {
            uint32_t elapsed = now_ms - f->in_flight_started_ms;
            uint32_t limit = (f->in_flight_timeout_ms > 0u) ? f->in_flight_timeout_ms : core->fe_timeout_ms;
            if (elapsed >= limit) {
                f->has_in_flight = 0u;
                f->status = STM32_FE_FAILED;
                /* Preserve previous `applied` config intact; report failure to Zynq. */
                push_fe_status_ev(core, ch);
            }
        }
    }
}

int stm32_core_complete_frontend(Stm32Core* core, uint8_t ch, uint32_t token, int applied_ok, uint32_t now_ms)
{
    Stm32FrontendChannel* f;
    if (core == NULL || ch >= STM32_CHANNEL_COUNT || token == 0u) return FSLINK_ERR_INVAL;
    core->now_ms = now_ms;
    f = &core->fe[ch];
    if (!f->has_in_flight || f->in_flight_token != token) {
        return FSLINK_ERR_INVAL; /* Reject late/stale completion for an old or timed-out request! */
    }
    f->has_in_flight = 0u;
    if (applied_ok) {
        f->applied = f->in_flight;
        f->status = STM32_FE_APPLIED;
    } else {
        f->status = STM32_FE_FAILED;
    }
    push_fe_status_ev(core, ch);
    return FSLINK_OK;
}

void stm32_core_poll_button(Stm32Core* core, uint8_t key_id, uint8_t raw_pressed, uint16_t dt_ms)
{
    Stm32ButtonState* b;
    uint8_t pressed = raw_pressed ? 1u : 0u;
    uint8_t ev[4];
    if (core == NULL || key_id >= STM32_BUTTON_COUNT) return;
    b = &core->buttons[key_id];
    if (pressed != b->candidate_state) {
        b->candidate_state = pressed;
        b->stable_ms = 0u;
    } else if (b->stable_ms < 60000u) {
        uint32_t next = (uint32_t)b->stable_ms + (uint32_t)dt_ms;
        b->stable_ms = (next > 60000u) ? 60000u : (uint16_t)next;
    }

    if (b->stable_ms >= core->debounce_ms && b->candidate_state != b->stable_state) {
        b->stable_state = b->candidate_state;
        if (b->stable_state != 0u) {
            b->hold_ms = 0u;
            b->long_reported = 0u;
            ev[0] = key_id; ev[1] = 1u; ev[2] = 0u; ev[3] = 0u;
            push_ev(core, FSLINK_CMD_KEY_EVENT, ev, 4u);
        } else {
            ev[0] = key_id; ev[1] = 0u;
            ev[2] = (uint8_t)(b->hold_ms & 0xFFu);
            ev[3] = (uint8_t)((b->hold_ms >> 8u) & 0xFFu);
            push_ev(core, FSLINK_CMD_KEY_EVENT, ev, 4u);
            b->hold_ms = 0u;
            b->long_reported = 0u;
        }
    } else if (b->stable_state != 0u) {
        uint32_t next = (uint32_t)b->hold_ms + (uint32_t)dt_ms;
        b->hold_ms = (next > 60000u) ? 60000u : (uint16_t)next;
        if (!b->long_reported && b->hold_ms >= core->long_press_ms) {
            b->long_reported = 1u;
            ev[0] = key_id; ev[1] = 2u;
            ev[2] = (uint8_t)(b->hold_ms & 0xFFu);
            ev[3] = (uint8_t)((b->hold_ms >> 8u) & 0xFFu);
            push_ev(core, FSLINK_CMD_KEY_EVENT, ev, 4u);
        }
    }
}

void stm32_core_poll_knob(Stm32Core* core, uint8_t knob_id, uint8_t ab_bits, uint32_t now_ms)
{
    /* Standard 4x Gray-code quadrature transition table indexed by (prev << 2) | cur */
    static const int8_t kQuadLut[16] = {
         0, -1, +1,  0,
        +1,  0,  0, -1,
        -1,  0,  0, +1,
         0, +1, -1,  0
    };
    Stm32KnobState* k;
    uint8_t cur = ab_bits & 3u;
    int8_t delta;
    if (core == NULL || knob_id >= STM32_KNOB_COUNT) return;
    k = &core->knobs[knob_id];
    delta = kQuadLut[((k->prev_ab & 3u) << 2u) | cur];
    k->prev_ab = cur;
    if (delta == 0) return;

    k->quarter_accum = (int8_t)(k->quarter_accum + delta);
    if (k->quarter_accum >= 4 || k->quarter_accum <= -4) {
        int16_t dir = (k->quarter_accum >= 4) ? 1 : -1;
        uint32_t dt = now_ms - k->last_detent_ms;
        uint8_t accel = (k->last_detent_ms != 0u && dt < 25u) ? 4u
                      : ((k->last_detent_ms != 0u && dt < 60u) ? 2u : 1u);
        int16_t steps = (int16_t)(dir * (int16_t)accel);
        uint8_t ev[4];
        k->quarter_accum = 0;
        k->last_detent_ms = now_ms;
        ev[0] = knob_id;
        ev[1] = (uint8_t)((uint16_t)steps & 0xFFu);
        ev[2] = (uint8_t)(((uint16_t)steps >> 8u) & 0xFFu);
        ev[3] = accel;
        push_ev(core, FSLINK_CMD_KNOB_EVENT, ev, 4u);
    }
}

void stm32_core_push_touch(Stm32Core* core, uint8_t state, uint16_t x, uint16_t y)
{
    uint8_t ev[5];
    if (core == NULL) return;
    ev[0] = state;
    ev[1] = (uint8_t)(x & 0xFFu);
    ev[2] = (uint8_t)((x >> 8u) & 0xFFu);
    ev[3] = (uint8_t)(y & 0xFFu);
    ev[4] = (uint8_t)((y >> 8u) & 0xFFu);
    push_ev(core, FSLINK_CMD_TOUCH_EVENT, ev, 5u);
}

int stm32_core_pop_event_frame(Stm32Core* core, uint8_t* out_buf, size_t out_cap, size_t* out_len)
{
    Stm32QueuedEvent ev;
    FsLinkHeader hdr;
    size_t n;
    if (core == NULL || out_buf == NULL || out_len == NULL) return FSLINK_ERR_INVAL;
    if (core->ev_count == 0u) {
        *out_len = 0u;
        return 0;
    }
    ev = core->ev_q[core->ev_tail];
    core->ev_tail = (uint8_t)((core->ev_tail + 1u) % STM32_EVENT_QUEUE);
    --core->ev_count;

    memset(&hdr, 0, sizeof(hdr));
    hdr.channel = FSLINK_CH_EVENT;
    hdr.seq = ++core->event_seq;
    hdr.cmd = ev.cmd;
    hdr.flags = 0u;
    hdr.session_id = core->session_id;
    n = fslink_encode(&hdr, ev.payload, ev.len, out_buf, out_cap);
    if (n == 0u) return FSLINK_ERR_LARGE;
    *out_len = n;
    return 1;
}

static uint8_t apply_one_channel(Stm32Core* core, uint8_t ch, uint8_t term, uint8_t atten, uint8_t coup)
{
    Stm32FrontendChannel* f;
    Stm32FrontendConfig req;
    int rc = 0;
    if (ch >= STM32_CHANNEL_COUNT || term > 1u || atten > 1u || coup > 2u) {
        return STM32_FE_FAILED;
    }
    f = &core->fe[ch];
    req.term_50ohm = term;
    req.atten_10x = atten;
    req.coupling = coup;
    f->desired = req;

    if (core->hal.apply_frontend != NULL) {
        rc = core->hal.apply_frontend(core->hal.ctx, ch, term, atten, coup);
    }
    if (rc < 0) {
        f->has_in_flight = 0u;
        f->status = STM32_FE_FAILED;
        return STM32_FE_FAILED;
    }
    if (rc == 0) {
        f->has_in_flight = 0u;
        f->in_flight = req;
        f->applied = req;
        f->status = STM32_FE_APPLIED;
        return STM32_FE_APPLIED;
    }
    /* Asynchronous acceptance (> 0): assign unique monotonic token & mark in_flight until completion or timeout */
    f->in_flight = req;
    f->has_in_flight = 1u;
    f->in_flight_token = ++core->next_fe_token;
    if (f->in_flight_token == 0u) f->in_flight_token = ++core->next_fe_token;
    f->in_flight_started_ms = core->now_ms;
    if (f->in_flight_timeout_ms == 0u) f->in_flight_timeout_ms = core->fe_timeout_ms;
    f->status = STM32_FE_ACCEPTED;
    return STM32_FE_ACCEPTED;
}

int stm32_core_handle_frame(Stm32Core* core,
                            const uint8_t* rx_frame, size_t rx_len,
                            uint8_t* tx_frame, size_t tx_cap, size_t* out_tx_len)
{
    FsLinkHeader rx_hdr;
    const uint8_t* payload = NULL;
    FsLinkHeader tx_hdr;
    uint8_t resp[20];
    size_t resp_len = 0u;
    int rc;

    if (core == NULL || rx_frame == NULL || tx_frame == NULL || out_tx_len == NULL) {
        return FSLINK_ERR_INVAL;
    }
    *out_tx_len = 0u;
    rc = fslink_decode(rx_frame, rx_len, &rx_hdr, &payload);
    if (rc != FSLINK_OK) {
        return rc;
    }
    if (rx_hdr.channel != FSLINK_CH_CONTROL) {
        return FSLINK_ERR_INVAL;
    }

    /* Idempotent replay protection keyed on full request identity
     * (req_session_id, channel, seq, cmd, payload_len, payload_crc32). */
    if (rx_hdr.cmd != FSLINK_CMD_PING &&
        core->has_last_ctrl &&
        rx_hdr.session_id == core->last_ctrl_req_session_id &&
        rx_hdr.channel == core->last_ctrl_channel &&
        rx_hdr.seq == core->last_ctrl_seq &&
        rx_hdr.cmd == core->last_ctrl_cmd &&
        rx_hdr.payload_len == core->last_ctrl_req_len &&
        rx_hdr.payload_crc == core->last_ctrl_req_crc &&
        core->last_ctrl_resp_len <= tx_cap) {
        memcpy(tx_frame, core->last_ctrl_resp, core->last_ctrl_resp_len);
        *out_tx_len = core->last_ctrl_resp_len;
        return FSLINK_OK;
    }

    memset(&tx_hdr, 0, sizeof(tx_hdr));
    tx_hdr.channel = FSLINK_CH_CONTROL;
    tx_hdr.seq = rx_hdr.seq;
    tx_hdr.cmd = rx_hdr.cmd;
    tx_hdr.flags = FSLINK_FLAG_RESPONSE;
    tx_hdr.session_id = core->session_id;

    /* Reject stale-session mutating SET_FRONTEND before Zynq completes SYNC_SNAPSHOT!
     * Response carries core->session_id so Zynq detects reset and resyncs all 4 channels. */
    if (rx_hdr.cmd == FSLINK_CMD_SET_FRONTEND &&
        rx_hdr.session_id != 0u && rx_hdr.session_id != core->session_id) {
        tx_hdr.flags |= FSLINK_FLAG_ERROR;
        resp[0] = (payload != NULL && rx_hdr.payload_len >= 1u) ? payload[0] : 0u;
        resp[1] = STM32_FE_FAILED;
        resp_len = 2u;
    } else if (rx_hdr.cmd == FSLINK_CMD_PING) {
        resp[0] = FSLINK_VERSION;
        resp[1] = STM32_CHANNEL_COUNT;
        resp[2] = 0u;
        resp[3] = 0u;
        resp_len = 4u;
    } else if (rx_hdr.cmd == FSLINK_CMD_SET_FRONTEND) {
        if (rx_hdr.payload_len != 4u || payload == NULL) {
            tx_hdr.flags |= FSLINK_FLAG_ERROR;
            resp[0] = STM32_FE_FAILED;
            resp_len = 1u;
        } else {
            uint8_t st = apply_one_channel(core, payload[0], payload[1], payload[2], payload[3]);
            if (st == STM32_FE_FAILED) tx_hdr.flags |= FSLINK_FLAG_ERROR;
            resp[0] = payload[0];
            resp[1] = st;
            resp_len = 2u;
        }
    } else if (rx_hdr.cmd == FSLINK_CMD_SYNC_SNAPSHOT) {
        if (rx_hdr.payload_len != STM32_CHANNEL_COUNT * 3u || payload == NULL) {
            tx_hdr.flags |= FSLINK_FLAG_ERROR;
            resp[0] = STM32_FE_FAILED;
            resp_len = 1u;
        } else {
            uint8_t ch;
            uint8_t any_fail = 0u;
            for (ch = 0u; ch < STM32_CHANNEL_COUNT; ++ch) {
                uint8_t st = apply_one_channel(core, ch,
                                               payload[ch * 3u + 0u],
                                               payload[ch * 3u + 1u],
                                               payload[ch * 3u + 2u]);
                resp[ch] = st;
                if (st == STM32_FE_FAILED) any_fail = 1u;
            }
            if (any_fail) tx_hdr.flags |= FSLINK_FLAG_ERROR;
            resp_len = STM32_CHANNEL_COUNT;
        }
    } else if (rx_hdr.cmd == FSLINK_CMD_GET_FRONTEND_ALL) {
        uint8_t ch;
        for (ch = 0u; ch < STM32_CHANNEL_COUNT; ++ch) {
            resp[ch * 4u + 0u] = core->fe[ch].applied.term_50ohm;
            resp[ch * 4u + 1u] = core->fe[ch].applied.atten_10x;
            resp[ch * 4u + 2u] = core->fe[ch].applied.coupling;
            resp[ch * 4u + 3u] = core->fe[ch].status;
        }
        resp_len = STM32_CHANNEL_COUNT * 4u;
    } else {
        tx_hdr.flags |= FSLINK_FLAG_ERROR;
        resp[0] = STM32_FE_FAILED;
        resp_len = 1u;
    }

    *out_tx_len = fslink_encode(&tx_hdr, resp, resp_len, tx_frame, tx_cap);
    if (*out_tx_len == 0u) {
        return FSLINK_ERR_LARGE;
    }
    if (rx_hdr.cmd != FSLINK_CMD_PING && *out_tx_len <= sizeof(core->last_ctrl_resp)) {
        core->has_last_ctrl = 1u;
        core->last_ctrl_channel = rx_hdr.channel;
        core->last_ctrl_seq = rx_hdr.seq;
        core->last_ctrl_cmd = rx_hdr.cmd;
        core->last_ctrl_req_session_id = rx_hdr.session_id;
        core->last_ctrl_req_len = rx_hdr.payload_len;
        core->last_ctrl_req_crc = rx_hdr.payload_crc;
        memcpy(core->last_ctrl_resp, tx_frame, *out_tx_len);
        core->last_ctrl_resp_len = *out_tx_len;
    }
    return FSLINK_OK;
}
