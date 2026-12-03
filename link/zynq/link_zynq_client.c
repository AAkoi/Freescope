#include "link_zynq_client.h"

#include <string.h>

static void apply_backoff(FsLinkZynqClient* cli, uint8_t attempt)
{
    uint64_t delay64;
    uint32_t delay;
    uint8_t shift = (attempt < 8u) ? attempt : 8u;
    if (cli == NULL || cli->base_backoff_ms == 0u) return;
    delay64 = ((uint64_t)cli->base_backoff_ms) << shift;
    if (cli->max_backoff_ms > 0u && delay64 > (uint64_t)cli->max_backoff_ms) {
        delay64 = (uint64_t)cli->max_backoff_ms;
    }
    if (delay64 > 0xFFFFFFFFu) {
        delay64 = 0xFFFFFFFFu;
    }
    delay = (uint32_t)delay64;
    cli->total_backoff_ms += delay;
    if (cli->transport.backoff_ms != NULL) {
        cli->transport.backoff_ms(cli->transport.ctx, delay);
    }
}

static int transact(FsLinkZynqClient* cli, uint16_t cmd,
                    const uint8_t* payload, size_t plen,
                    FsLinkHeader* out_rx_hdr, uint8_t* out_rx_payload, size_t out_cap)
{
    uint8_t tx_buf[128];
    uint8_t rx_buf[128];
    FsLinkHeader tx_hdr;
    uint16_t seq;
    uint8_t attempt;

    if (cli == NULL || cli->transport.send_frame == NULL || cli->transport.recv_frame == NULL) {
        return FSLINK_ERR_INVAL;
    }
    seq = ++cli->next_seq;
    memset(&tx_hdr, 0, sizeof(tx_hdr));
    tx_hdr.channel = FSLINK_CH_CONTROL;
    tx_hdr.seq = seq;
    tx_hdr.cmd = cmd;
    tx_hdr.flags = FSLINK_FLAG_ACK_REQ;
    tx_hdr.session_id = cli->peer_session_id;

    for (attempt = 0u; attempt <= cli->max_retries; ++attempt) {
        size_t tx_len = fslink_encode(&tx_hdr, payload, plen, tx_buf, sizeof(tx_buf));
        size_t rx_len = 0u;
        FsLinkHeader rx_hdr;
        const uint8_t* rx_pl = NULL;
        int rc;

        if (tx_len == 0u) return FSLINK_ERR_LARGE;
        if (cli->transport.send_frame(cli->transport.ctx, tx_buf, tx_len) != 0) {
            ++cli->send_errors;
            if (attempt < cli->max_retries) apply_backoff(cli, attempt);
            continue;
        }
        rc = cli->transport.recv_frame(cli->transport.ctx, rx_buf, sizeof(rx_buf), &rx_len, 20u);
        if (rc != 0) {
            if (rc == FSLINK_ERR_CRC) {
                ++cli->crc_errors;
            } else {
                ++cli->timeouts;
            }
            if (attempt < cli->max_retries) apply_backoff(cli, attempt);
            continue;
        }
        rc = fslink_decode(rx_buf, rx_len, &rx_hdr, &rx_pl);
        if (rc != FSLINK_OK) {
            if (rc == FSLINK_ERR_CRC) ++cli->crc_errors;
            if (attempt < cli->max_retries) apply_backoff(cli, attempt);
            continue;
        }
        if (rx_hdr.channel != FSLINK_CH_CONTROL ||
            (rx_hdr.flags & FSLINK_FLAG_RESPONSE) == 0u ||
            rx_hdr.seq != seq || rx_hdr.cmd != cmd) {
            if (attempt < cli->max_retries) apply_backoff(cli, attempt);
            continue; /* ignore stale/reordered frame and retry */
        }
        if (cmd != FSLINK_CMD_SYNC_SNAPSHOT &&
            (cli->needs_resync || (cli->peer_session_id != 0u && rx_hdr.session_id != cli->peer_session_id))) {
            /* Do NOT advance peer_session_id until SYNC_SNAPSHOT succeeds!
             * If resync fails, keep needs_resync=1 and propagate FSLINK_ERR_SESSION so callers know. */
            int sync_rc;
            cli->needs_resync = 1u;
            sync_rc = fslink_client_resync_all(cli);
            if (sync_rc != FSLINK_OK) {
                return FSLINK_ERR_SESSION;
            }
            /* peer_session_id and needs_resync were updated by fslink_client_resync_all() from the fresh
             * SYNC_SNAPSHOT reply; never overwrite them with the older rx_hdr.session_id. */
            /* If STM32 rejected this command due to stale session, re-issue once under synced session! */
            if (cmd == FSLINK_CMD_SET_FRONTEND && (rx_hdr.flags & FSLINK_FLAG_ERROR) != 0u) {
                tx_hdr.session_id = cli->peer_session_id;
                seq = ++cli->next_seq;
                tx_hdr.seq = seq;
                continue;
            }
        } else if (cli->peer_session_id == 0u && cmd != FSLINK_CMD_SYNC_SNAPSHOT) {
            cli->peer_session_id = rx_hdr.session_id;
        } else if (cmd == FSLINK_CMD_SYNC_SNAPSHOT) {
            if ((rx_hdr.flags & FSLINK_FLAG_ERROR) == 0u &&
                rx_hdr.payload_len >= 4u && rx_hdr.payload_len <= out_cap) {
                cli->peer_session_id = rx_hdr.session_id;
            }
        }
        if (out_rx_hdr != NULL) *out_rx_hdr = rx_hdr;
        if (out_rx_payload != NULL && rx_pl != NULL && rx_hdr.payload_len <= out_cap) {
            memcpy(out_rx_payload, rx_pl, rx_hdr.payload_len);
        }
        return FSLINK_OK;
    }
    return FSLINK_ERR_TIMEOUT;
}

void fslink_client_init(FsLinkZynqClient* cli, const FsLinkTransport* transport)
{
    uint8_t ch;
    if (cli == NULL) return;
    memset(cli, 0, sizeof(*cli));
    if (transport != NULL) cli->transport = *transport;
    cli->max_retries = 4u;
    cli->base_backoff_ms = 2u;
    cli->max_backoff_ms = 32u;
    for (ch = 0u; ch < 4u; ++ch) {
        cli->fe[ch].status = 1u; /* APPLIED default */
    }
}

int fslink_client_ping(FsLinkZynqClient* cli)
{
    FsLinkHeader rx_hdr;
    return transact(cli, FSLINK_CMD_PING, NULL, 0u, &rx_hdr, NULL, 0u);
}

int fslink_client_resync_all(FsLinkZynqClient* cli)
{
    uint8_t pl[12];
    uint8_t resp[8];
    FsLinkHeader rx_hdr;
    uint8_t ch;
    int rc;
    if (cli == NULL) return FSLINK_ERR_INVAL;
    memset(resp, 0, sizeof(resp));
    memset(&rx_hdr, 0, sizeof(rx_hdr));
    for (ch = 0u; ch < 4u; ++ch) {
        pl[ch * 3u + 0u] = cli->fe[ch].desired.term_50ohm;
        pl[ch * 3u + 1u] = cli->fe[ch].desired.atten_10x;
        pl[ch * 3u + 2u] = cli->fe[ch].desired.coupling;
        cli->fe[ch].in_flight = cli->fe[ch].desired;
        cli->fe[ch].has_in_flight = 1u;
    }
    rc = transact(cli, FSLINK_CMD_SYNC_SNAPSHOT, pl, sizeof(pl), &rx_hdr, resp, sizeof(resp));
    if (rc != FSLINK_OK || (rx_hdr.flags & FSLINK_FLAG_ERROR) != 0u ||
        rx_hdr.payload_len < 4u || rx_hdr.payload_len > sizeof(resp)) {
        cli->needs_resync = 1u;
        if (rc == FSLINK_OK && rx_hdr.payload_len >= 4u && rx_hdr.payload_len <= sizeof(resp)) {
            for (ch = 0u; ch < 4u; ++ch) {
                cli->fe[ch].status = resp[ch];
                if (resp[ch] == 1u) {
                    cli->fe[ch].applied = cli->fe[ch].in_flight;
                    cli->fe[ch].has_in_flight = 0u;
                } else if (resp[ch] != 0u) {
                    cli->fe[ch].has_in_flight = 0u;
                }
            }
        } else {
            for (ch = 0u; ch < 4u; ++ch) {
                cli->fe[ch].status = 2u;
                cli->fe[ch].has_in_flight = 0u;
            }
        }
        return (rc != FSLINK_OK) ? rc : FSLINK_ERR_IO;
    }
    cli->needs_resync = 0u;
    ++cli->resync_count;
    for (ch = 0u; ch < 4u; ++ch) {
        cli->fe[ch].status = resp[ch];
        if (resp[ch] == 1u) {
            cli->fe[ch].applied = cli->fe[ch].in_flight;
            cli->fe[ch].has_in_flight = 0u;
        } else if (resp[ch] == 2u) {
            cli->fe[ch].has_in_flight = 0u;
        }
    }
    return FSLINK_OK;
}

int fslink_client_set_frontend(FsLinkZynqClient* cli, uint8_t ch,
                               uint8_t term_50ohm, uint8_t atten_10x, uint8_t coupling,
                               uint8_t* out_ack_status)
{
    uint8_t pl[4];
    uint8_t resp[4];
    FsLinkHeader rx_hdr;
    FsZynqFrontendConfig req;
    int rc;
    if (cli == NULL || ch >= 4u) return FSLINK_ERR_INVAL;
    req.term_50ohm = term_50ohm;
    req.atten_10x = atten_10x;
    req.coupling = coupling;
    cli->fe[ch].desired = req;
    cli->fe[ch].in_flight = req;
    cli->fe[ch].has_in_flight = 1u;

    pl[0] = ch; pl[1] = term_50ohm; pl[2] = atten_10x; pl[3] = coupling;
    rc = transact(cli, FSLINK_CMD_SET_FRONTEND, pl, sizeof(pl), &rx_hdr, resp, sizeof(resp));
    if (rc == FSLINK_OK && rx_hdr.payload_len >= 2u) {
        uint8_t st = resp[1];
        cli->fe[ch].status = st;
        if (st == 1u) { /* APPLIED */
            cli->fe[ch].applied = req;
            cli->fe[ch].has_in_flight = 0u;
        } else if (st == 2u) { /* FAILED */
            cli->fe[ch].has_in_flight = 0u;
        }
        if (out_ack_status != NULL) {
            *out_ack_status = st;
        }
    } else if (rc != FSLINK_OK) {
        cli->fe[ch].has_in_flight = 0u;
        cli->fe[ch].status = 2u; /* FAILED */
    }
    return rc;
}

static size_t append_str(char* dst, size_t cap, size_t pos, const char* s)
{
    while (*s != '\0' && pos + 1u < cap) dst[pos++] = *s++;
    if (cap > 0u) dst[pos] = '\0';
    return pos;
}

static size_t append_int(char* dst, size_t cap, size_t pos, int32_t v)
{
    char tmp[16];
    size_t n = 0u;
    uint32_t uv;
    if (v < 0) {
        if (pos + 1u < cap) dst[pos++] = '-';
        uv = (uint32_t)(-(v + 1)) + 1u;
    } else {
        uv = (uint32_t)v;
    }
    do {
        tmp[n++] = (char)('0' + (uv % 10u));
        uv /= 10u;
    } while (uv != 0u && n < sizeof(tmp));
    while (n > 0u && pos + 1u < cap) dst[pos++] = tmp[--n];
    if (cap > 0u) dst[pos] = '\0';
    return pos;
}

int fslink_event_to_ui_cmd(const uint8_t* frame, size_t len, char* out_cmd, size_t out_cap)
{
    FsLinkHeader hdr;
    const uint8_t* pl = NULL;
    size_t pos = 0u;
    int rc;
    if (out_cmd == NULL || out_cap < 24u) return FSLINK_ERR_INVAL;
    out_cmd[0] = '\0';
    rc = fslink_decode(frame, len, &hdr, &pl);
    if (rc != FSLINK_OK) return rc;
    if (hdr.channel != FSLINK_CH_EVENT || pl == NULL) return FSLINK_ERR_INVAL;

    if (hdr.cmd == FSLINK_CMD_KNOB_EVENT && hdr.payload_len >= 4u) {
        int16_t steps = (int16_t)((uint16_t)pl[1] | ((uint16_t)pl[2] << 8u));
        pos = append_str(out_cmd, out_cap, pos, "UI:KNOB ");
        (void)append_int(out_cmd, out_cap, pos, (int32_t)steps);
        return FSLINK_OK;
    }
    if (hdr.cmd == FSLINK_CMD_KEY_EVENT && hdr.payload_len >= 4u) {
        pos = append_str(out_cmd, out_cap, pos, "UI:KEY ");
        pos = append_int(out_cmd, out_cap, pos, (int32_t)pl[0]);
        pos = append_str(out_cmd, out_cap, pos, " ");
        (void)append_int(out_cmd, out_cap, pos, (int32_t)pl[1]);
        return FSLINK_OK;
    }
    if (hdr.cmd == FSLINK_CMD_TOUCH_EVENT && hdr.payload_len >= 5u) {
        uint16_t x = (uint16_t)((uint16_t)pl[1] | ((uint16_t)pl[2] << 8u));
        uint16_t y = (uint16_t)((uint16_t)pl[3] | ((uint16_t)pl[4] << 8u));
        const char* act = (pl[0] == 1u) ? "DOWN " : ((pl[0] == 2u) ? "MOVE " : "UP ");
        pos = append_str(out_cmd, out_cap, pos, "UI:TOUCH ");
        pos = append_str(out_cmd, out_cap, pos, act);
        pos = append_int(out_cmd, out_cap, pos, (int32_t)x);
        pos = append_str(out_cmd, out_cap, pos, " ");
        (void)append_int(out_cmd, out_cap, pos, (int32_t)y);
        return FSLINK_OK;
    }
    return FSLINK_ERR_INVAL;
}

int fslink_client_handle_event(FsLinkZynqClient* cli,
                               const uint8_t* frame, size_t len,
                               char* out_cmd, size_t out_cap)
{
    FsLinkHeader hdr;
    const uint8_t* pl = NULL;
    int rc;
    if (cli == NULL) return FSLINK_ERR_INVAL;
    if (out_cmd != NULL && out_cap > 0u) out_cmd[0] = '\0';
    rc = fslink_decode(frame, len, &hdr, &pl);
    if (rc != FSLINK_OK) return rc;
    if (hdr.channel != FSLINK_CH_EVENT || pl == NULL) return FSLINK_ERR_INVAL;
    if (hdr.session_id != 0u) {
        if (cli->peer_session_id == 0u) {
            cli->peer_session_id = hdr.session_id;
        } else if (cli->peer_session_id != hdr.session_id) {
            /* Keep old peer_session_id until SYNC_SNAPSHOT succeeds; mark needs_resync immediately. */
            cli->needs_resync = 1u;
        }
    }

    if (hdr.cmd == FSLINK_CMD_FRONTEND_STATUS && hdr.payload_len >= 5u) {
        uint8_t ch = pl[0];
        if (ch >= 4u) return FSLINK_ERR_INVAL;
        cli->fe[ch].status = pl[1];
        cli->fe[ch].applied.term_50ohm = pl[2];
        cli->fe[ch].applied.atten_10x = pl[3];
        cli->fe[ch].applied.coupling = pl[4];
        if (pl[1] != 0u) {
            cli->fe[ch].has_in_flight = 0u;
        }
        return FSLINK_OK;
    }
    return fslink_event_to_ui_cmd(frame, len, out_cmd, out_cap);
}

int fslink_client_poll_event(FsLinkZynqClient* cli, char* out_cmd, size_t out_cap)
{
    uint8_t ev_buf[128];
    size_t ev_len = 0u;
    int rc;
    if (cli == NULL || cli->transport.recv_frame == NULL) return FSLINK_ERR_INVAL;
    if (cli->transport.irq_pending != NULL && !cli->transport.irq_pending(cli->transport.ctx)) {
        return 0;
    }
    rc = cli->transport.recv_frame(cli->transport.ctx, ev_buf, sizeof(ev_buf), &ev_len, 0u);
    if (rc != 0 || ev_len == 0u) {
        return 0;
    }
    rc = fslink_client_handle_event(cli, ev_buf, ev_len, out_cmd, out_cap);
    return (rc == FSLINK_OK) ? 1 : rc;
}
