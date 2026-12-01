#ifndef FREESCOPE_NET_STATUS_H
#define FREESCOPE_NET_STATUS_H

#include <stdint.h>

#define FREESCOPE_NET_STATUS_MAGIC 0x46534E31u /* 'FSN1' */
#define FREESCOPE_NET_STATUS_VERSION 1u

#define FREESCOPE_NET_STATE_BOOTING 0u
#define FREESCOPE_NET_STATE_PHY_READY 1u
#define FREESCOPE_NET_STATE_RUNNING 2u
#define FREESCOPE_NET_STATE_TEARDOWN_DONE 3u
#define FREESCOPE_NET_STATE_ERROR 0xDEAD0001u

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t state;
    uint32_t error_code;
    uint32_t ip_addr_be;
    uint32_t netmask_be;
    uint32_t gw_addr_be;
    uint32_t mac_hi;
    uint32_t mac_lo;
    uint32_t phy_addr;
    uint32_t phy_id;
    uint32_t link_speed_mbps;
    uint32_t full_duplex;
    uint32_t timer_hz;
    uint32_t uptime_ms;
    uint32_t irq_count;
    uint32_t spurious_irq_count;
    uint32_t rx_frames;
    uint32_t tx_frames;
    uint32_t rx_drops;
    uint32_t tx_drops;
    uint32_t hw_fcs_errors;
    uint32_t hw_align_errors;
    uint32_t hw_rx_res_errors;
    uint32_t hw_rx_overruns;
    uint32_t hw_tx_underruns;
    uint32_t ctrl_connections;
    uint32_t stream_frames_sent;
    uint32_t stream_frames_dropped;
    uint32_t bench_sink_bytes;
    uint32_t bench_source_bytes;
    uint32_t active_sctlr;
    uint32_t active_ttbr0;
    uint32_t active_actlr;
    uint32_t active_scu_ctrl;
    uint32_t active_l2_ctrl;
    uint32_t teardown_sctlr;
    uint32_t teardown_actlr;
    uint32_t teardown_scu_ctrl;
    uint32_t teardown_l2_ctrl;
    uint32_t teardown_gem_nwctrl;
    uint32_t teardown_gem_imr;
    uint32_t teardown_gem_txsr;
    uint32_t teardown_gicd_ctlr;
    uint32_t teardown_gicc_ctlr;
    uint32_t lwip_mem_err;
    uint32_t lwip_mem_max;
    uint32_t lwip_pbuf_err;
    uint32_t lwip_seg_err;
    uint32_t lwip_other_pool_err;
    uint32_t net_work_ms;
    uint32_t web_http_requests;
    uint32_t ws_clients;
    uint32_t ws_frames_sent;
    uint32_t ws_frames_dropped;
} FreescopeNetStatus;

#endif
