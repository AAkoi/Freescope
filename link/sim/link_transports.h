#ifndef FREESCOPE_LINK_TRANSPORTS_H
#define FREESCOPE_LINK_TRANSPORTS_H

#include "link_proto.h"
#include "stm32_core.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Simulated SPI + IRQ byte-stream transport (uses FsLinkStreamRx for BOTH directions).
 * Supports fault injection: random noise bytes, fake "FSLK" preambles, truncation,
 * CRC bit-flips, dropped frames, send errors, and peer resets. */
typedef struct {
    Stm32Core* peer;
    uint32_t rng;
    uint32_t fault_mask;
    uint8_t  wire_buf[512];
    size_t   wire_len;
    uint8_t  rx_scratch[512];
    FsLinkStreamRx rx_stream;
    uint8_t  peer_scratch[512];
    FsLinkStreamRx peer_rx_stream;
    uint32_t injected_noise_bytes;
    uint32_t injected_truncations;
    uint32_t injected_crc_flips;
    uint32_t injected_drops;
    uint32_t injected_send_errors;
    uint32_t backoff_calls;
} FsLinkSpiIrqSim;

/* Simulated I2C master/slave transaction transport (framing over I2C START/STOP transfers). */
typedef struct {
    Stm32Core* peer;
    uint8_t  last_resp[128];
    size_t   last_resp_len;
    int      has_resp;
    uint32_t transactions;
} FsLinkI2cSim;

#define FSLINK_FAULT_DROP       (1u << 0)
#define FSLINK_FAULT_CRC        (1u << 1)
#define FSLINK_FAULT_NOISE      (1u << 2)
#define FSLINK_FAULT_TRUNCATE   (1u << 3)
#define FSLINK_FAULT_SEND_ERR   (1u << 4)

void fslink_spi_sim_init(FsLinkSpiIrqSim* sim, Stm32Core* peer, uint32_t seed, uint32_t fault_mask,
                         FsLinkTransport* out_transport);

void fslink_i2c_sim_init(FsLinkI2cSim* sim, Stm32Core* peer, FsLinkTransport* out_transport);

#ifdef __cplusplus
}
#endif

#endif /* FREESCOPE_LINK_TRANSPORTS_H */
