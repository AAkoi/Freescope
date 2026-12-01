#ifndef FREESCOPE_GEM0_DRIVER_H
#define FREESCOPE_GEM0_DRIVER_H

#include "lwip/netif.h"

#include <stdint.h>

typedef struct {
    uint32_t phy_addr;
    uint32_t phy_id;
    uint32_t link_speed_mbps;
    uint32_t full_duplex;
    uint32_t link_up;
    uint32_t irq_count;
    uint32_t rx_frames;
    uint32_t tx_frames;
    uint64_t rx_bytes;
    uint64_t tx_bytes;
    uint32_t rx_drops;
    uint32_t tx_drops;
    uint32_t hw_fcs_errors;
    uint32_t hw_align_errors;
    uint32_t hw_rx_res_errors;
    uint32_t hw_rx_overruns;
    uint32_t hw_tx_underruns;
} FreescopeGem0Stats;

/* lwIP netif init callback (pass pointer to uint8_t[6] MAC address as state). */
err_t freescope_gem0_netif_init(struct netif *netif);

/* Poll GEM0 RX/TX rings from main loop (never called from ISR).
   Returns number of RX/TX events processed (>0 means active work occurred). */
uint32_t freescope_gem0_poll(struct netif *netif);

/* Refresh hardware statistics counters from GEM0 registers into out. */
void freescope_gem0_read_stats(FreescopeGem0Stats *out);

/* Cleanly stop GEM0 DMA, disable GEM0 interrupts, and mask IRQ #54.
   Returns 1 if TX DMA went idle cleanly before disabling, 0 on timeout. */
int freescope_gem0_teardown(void);

#endif
