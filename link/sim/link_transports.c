#include "link_transports.h"

#include <string.h>

static uint32_t next_rng(uint32_t* s)
{
    uint32_t x = *s;
    x ^= x << 13u;
    x ^= x >> 17u;
    x ^= x << 5u;
    *s = x;
    return x;
}

static void spi_backoff_cb(void* ctx, uint32_t delay_ms)
{
    FsLinkSpiIrqSim* sim = (FsLinkSpiIrqSim*)ctx;
    (void)delay_ms;
    ++sim->backoff_calls;
}

static int spi_irq_pending(void* ctx)
{
    FsLinkSpiIrqSim* sim = (FsLinkSpiIrqSim*)ctx;
    return (sim->wire_len > 0u || sim->peer->ev_count > 0u) ? 1 : 0;
}

static int spi_send_frame(void* ctx, const uint8_t* frame, size_t len)
{
    FsLinkSpiIrqSim* sim = (FsLinkSpiIrqSim*)ctx;
    uint8_t peer_req[128];
    size_t peer_req_len = 0u;
    size_t peer_consumed = 0u;
    FsLinkHeader peer_hdr;
    uint8_t resp[128];
    size_t resp_len = 0u;
    uint32_t r = next_rng(&sim->rng);

    sim->wire_len = 0u;
    if ((sim->fault_mask & FSLINK_FAULT_SEND_ERR) != 0u && (r % 97u) == 0u) {
        ++sim->injected_send_errors;
        return -1;
    }
    if ((sim->fault_mask & FSLINK_FAULT_DROP) != 0u && (r % 41u) == 0u) {
        ++sim->injected_drops;
        return 0; /* peer never sees frame -> client times out and retries */
    }

    /* Route request bytes through peer-side FsLinkStreamRx too (symmetric SPI byte-stream framing) */
    if (fslink_stream_feed(&sim->peer_rx_stream, frame, len, &peer_consumed,
                           peer_req, sizeof(peer_req), &peer_req_len, &peer_hdr) != 1) {
        return 0;
    }

    if (stm32_core_handle_frame(sim->peer, peer_req, peer_req_len, resp, sizeof(resp), &resp_len) != FSLINK_OK) {
        return 0;
    }

    /* Optionally inject leading random noise + fake "FSLK" preamble before valid response */
    if ((sim->fault_mask & FSLINK_FAULT_NOISE) != 0u && (r % 19u) == 0u) {
        static const uint8_t kNoise[10] = { 0xFFu, 0x00u, 0x4Bu, 0x4Cu, 0x53u, 0x46u, 0x01u, 0xAAu, 0x55u, 0x7Eu };
        memcpy(sim->wire_buf + sim->wire_len, kNoise, sizeof(kNoise));
        sim->wire_len += sizeof(kNoise);
        sim->injected_noise_bytes += (uint32_t)sizeof(kNoise);
    }

    /* Optionally inject a truncated frame prefix immediately before the real frame */
    if ((sim->fault_mask & FSLINK_FAULT_TRUNCATE) != 0u && (r % 29u) == 0u && resp_len > 12u) {
        size_t cut = 10u + (r % (resp_len - 10u));
        memcpy(sim->wire_buf + sim->wire_len, resp, cut);
        sim->wire_len += cut;
        ++sim->injected_truncations;
    }

    /* Optionally corrupt a response byte to force CRC detection & retry */
    if ((sim->fault_mask & FSLINK_FAULT_CRC) != 0u && (r % 53u) == 0u && resp_len > 28u) {
        resp[resp_len - 1u] ^= 0x55u;
        ++sim->injected_crc_flips;
    }

    if (sim->wire_len + resp_len <= sizeof(sim->wire_buf)) {
        memcpy(sim->wire_buf + sim->wire_len, resp, resp_len);
        sim->wire_len += resp_len;
    }
    return 0;
}

static int spi_recv_frame(void* ctx, uint8_t* out_buf, size_t cap, size_t* out_len, uint32_t timeout_ms)
{
    FsLinkSpiIrqSim* sim = (FsLinkSpiIrqSim*)ctx;
    FsLinkHeader hdr;
    size_t consumed = 0u;
    uint32_t prev_crc_errs;
    int got;
    (void)timeout_ms;

    if (sim->wire_len == 0u) {
        /* If no control response is pending on wire, deliver queued STM32 event frame when IRQ asserted! */
        if (sim->peer != NULL && sim->peer->ev_count > 0u) {
            if (stm32_core_pop_event_frame(sim->peer, out_buf, cap, out_len) == 1) {
                return FSLINK_OK;
            }
        }
        return FSLINK_ERR_TIMEOUT;
    }

    prev_crc_errs = sim->rx_stream.hdr_crc_errors + sim->rx_stream.payload_crc_errors;
    got = fslink_stream_feed(&sim->rx_stream, sim->wire_buf, sim->wire_len,
                             &consumed, out_buf, cap, out_len, &hdr);
    if (consumed >= sim->wire_len) {
        sim->wire_len = 0u;
    } else {
        memmove(sim->wire_buf, sim->wire_buf + consumed, sim->wire_len - consumed);
        sim->wire_len -= consumed;
    }
    if (got == 1) {
        return FSLINK_OK;
    }
    if ((sim->rx_stream.hdr_crc_errors + sim->rx_stream.payload_crc_errors) > prev_crc_errs) {
        return FSLINK_ERR_CRC; /* Surface CRC failure distinctly to client retry accounting! */
    }
    return FSLINK_ERR_TIMEOUT;
}

void fslink_spi_sim_init(FsLinkSpiIrqSim* sim, Stm32Core* peer, uint32_t seed, uint32_t fault_mask,
                         FsLinkTransport* out_transport)
{
    memset(sim, 0, sizeof(*sim));
    sim->peer = peer;
    sim->rng = (seed != 0u) ? seed : 0xCAFEBABEu;
    sim->fault_mask = fault_mask;
    (void)fslink_stream_init(&sim->rx_stream, sim->rx_scratch, sizeof(sim->rx_scratch));
    (void)fslink_stream_init(&sim->peer_rx_stream, sim->peer_scratch, sizeof(sim->peer_scratch));
    out_transport->ctx = sim;
    out_transport->send_frame = spi_send_frame;
    out_transport->recv_frame = spi_recv_frame;
    out_transport->irq_pending = spi_irq_pending;
    out_transport->backoff_ms = spi_backoff_cb;
}

static int i2c_send_frame(void* ctx, const uint8_t* frame, size_t len)
{
    FsLinkI2cSim* sim = (FsLinkI2cSim*)ctx;
    sim->has_resp = 0;
    sim->last_resp_len = 0u;
    if (stm32_core_handle_frame(sim->peer, frame, len,
                                sim->last_resp, sizeof(sim->last_resp), &sim->last_resp_len) == FSLINK_OK) {
        sim->has_resp = 1;
        ++sim->transactions;
        return 0;
    }
    return -1;
}

static int i2c_recv_frame(void* ctx, uint8_t* out_buf, size_t cap, size_t* out_len, uint32_t timeout_ms)
{
    FsLinkI2cSim* sim = (FsLinkI2cSim*)ctx;
    (void)timeout_ms;
    if (!sim->has_resp) {
        /* Drain queued STM32 event frame when IRQ asserted over I2C */
        if (sim->peer != NULL && sim->peer->ev_count > 0u) {
            if (stm32_core_pop_event_frame(sim->peer, out_buf, cap, out_len) == 1) {
                return FSLINK_OK;
            }
        }
        return FSLINK_ERR_TIMEOUT;
    }
    if (sim->last_resp_len > cap) return FSLINK_ERR_LARGE;
    memcpy(out_buf, sim->last_resp, sim->last_resp_len);
    *out_len = sim->last_resp_len;
    sim->has_resp = 0;
    return FSLINK_OK;
}

static int i2c_irq_pending(void* ctx)
{
    FsLinkI2cSim* sim = (FsLinkI2cSim*)ctx;
    return (sim->has_resp || sim->peer->ev_count > 0u) ? 1 : 0;
}

void fslink_i2c_sim_init(FsLinkI2cSim* sim, Stm32Core* peer, FsLinkTransport* out_transport)
{
    memset(sim, 0, sizeof(*sim));
    sim->peer = peer;
    out_transport->ctx = sim;
    out_transport->send_frame = i2c_send_frame;
    out_transport->recv_frame = i2c_recv_frame;
    out_transport->irq_pending = i2c_irq_pending;
    out_transport->backoff_ms = NULL;
}
