#include "cache.h"
#include "gem0_driver.h"
#include "gic.h"
#include "lwip/init.h"
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"
#include "lwip/timeouts.h"
#include "net_status.h"
#include "netif/ethernet.h"
#include "scope_server.h"
#include "web_server.h"
#include "timer.h"

#include <stdint.h>
#include <string.h>

#define SCU_CONTROL_REG 0xF8F00000u
#define PL310_CONTROL_REG 0xF8F02100u
#define GEM0_NWCTRL_REG 0xE000B000u
#define GEM0_TXSR_REG 0xE000B014u
#define GEM0_IMR_REG 0xE000B030u
#define GICD_CTLR_REG 0xF8F01000u
#define GICC_CTLR_REG 0xF8F00100u

/* OCM 0x00020000 telemetry block (Normal Non-Cacheable in MMU section 0). */
static volatile FreescopeNetStatus g_net_status __attribute__((section(".net_status")));

static struct netif g_netif;
static uint8_t g_mac_addr[6] = {0x02u, 0x46u, 0x53u, 0x43u, 0x50u, 0x01u};

static uint32_t read_sctlr(void)
{
    uint32_t v;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(v));
    return v;
}

static uint32_t read_ttbr0(void)
{
    uint32_t v;
    __asm__ volatile("mrc p15, 0, %0, c2, c0, 0" : "=r"(v));
    return v;
}

static uint32_t read_actlr(void)
{
    uint32_t v;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 1" : "=r"(v));
    return v;
}

static void publish_telemetry(uint32_t state, uint32_t err_code)
{
    FreescopeServerTelemetry tel;
    freescope_scope_server_get_telemetry(&tel);

    g_net_status.magic = FREESCOPE_NET_STATUS_MAGIC;
    g_net_status.version = FREESCOPE_NET_STATUS_VERSION;
    g_net_status.state = state;
    g_net_status.error_code = err_code;
    g_net_status.phy_addr = tel.phy_addr;
    g_net_status.phy_id = tel.phy_id;
    g_net_status.link_speed_mbps = tel.link_speed_mbps;
    g_net_status.full_duplex = tel.full_duplex;
    g_net_status.timer_hz = freescope_timer_hz();
    g_net_status.uptime_ms = tel.uptime_ms;
    g_net_status.irq_count = freescope_gic_total_irqs();
    g_net_status.spurious_irq_count = freescope_gic_spurious_irqs();
    g_net_status.rx_frames = tel.rx_frames;
    g_net_status.tx_frames = tel.tx_frames;
    g_net_status.rx_drops = tel.rx_drops;
    g_net_status.tx_drops = tel.tx_drops;
    g_net_status.hw_fcs_errors = tel.hw_fcs_errors;
    g_net_status.hw_align_errors = tel.hw_align_errors;
    g_net_status.hw_rx_res_errors = tel.hw_rx_res_errors;
    g_net_status.hw_rx_overruns = tel.hw_rx_overruns;
    g_net_status.hw_tx_underruns = tel.hw_tx_underruns;
    g_net_status.lwip_mem_err = tel.lwip_mem_err;
    g_net_status.lwip_mem_max = tel.lwip_mem_max;
    g_net_status.lwip_pbuf_err = tel.lwip_pbuf_err;
    g_net_status.lwip_seg_err = tel.lwip_seg_err;
    g_net_status.lwip_other_pool_err = tel.lwip_other_pool_err;
    g_net_status.net_work_ms = (uint32_t)(tel.net_work_us / 1000ULL);
    g_net_status.ctrl_connections = tel.ctrl_clients;
    g_net_status.stream_frames_sent = tel.stream_frames;
    g_net_status.stream_frames_dropped = tel.stream_drops;
    g_net_status.bench_sink_bytes = (uint32_t)tel.bench_sink_bytes;
    g_net_status.bench_source_bytes = (uint32_t)tel.bench_source_bytes;
    g_net_status.web_http_requests = tel.web_http_requests;
    g_net_status.ws_clients = tel.ws_clients;
    g_net_status.ws_frames_sent = tel.ws_frames_sent;
    g_net_status.ws_frames_dropped = tel.ws_frames_dropped;
    __asm__ volatile("dsb sy" ::: "memory");
}

void __attribute__((noinline, used)) freescope_net_teardown_park(void)
{
    for (;;) {
        __asm__ volatile("wfi");
    }
}

int main(void)
{
    memset((void *)&g_net_status, 0, sizeof(g_net_status));
    g_net_status.magic = FREESCOPE_NET_STATUS_MAGIC;
    g_net_status.version = FREESCOPE_NET_STATUS_VERSION;
    g_net_status.state = FREESCOPE_NET_STATE_BOOTING;
    __asm__ volatile("dsb sy" ::: "memory");

    /* Enable MMU (with Non-Cacheable DMA BD section 0x080) + L1 + PL310 L2. */
    freescope_cache_enable();
    freescope_timer_init();
    freescope_gic_init();

    g_net_status.active_sctlr = read_sctlr();
    g_net_status.active_ttbr0 = read_ttbr0();
    g_net_status.active_actlr = read_actlr();
    g_net_status.active_scu_ctrl = *(volatile uint32_t *)SCU_CONTROL_REG;
    g_net_status.active_l2_ctrl = *(volatile uint32_t *)PL310_CONTROL_REG;

    lwip_init();

    ip4_addr_t ipaddr;
    ip4_addr_t netmask;
    ip4_addr_t gw;
    IP4_ADDR(&ipaddr, 192, 168, 2, 1);
    IP4_ADDR(&netmask, 255, 255, 255, 0);
    IP4_ADDR(&gw, 192, 168, 2, 10);

    g_net_status.ip_addr_be = ipaddr.addr;
    g_net_status.netmask_be = netmask.addr;
    g_net_status.gw_addr_be = gw.addr;
    g_net_status.mac_hi = ((uint32_t)g_mac_addr[0] << 8) | g_mac_addr[1];
    g_net_status.mac_lo = ((uint32_t)g_mac_addr[2] << 24) | ((uint32_t)g_mac_addr[3] << 16) |
                          ((uint32_t)g_mac_addr[4] << 8) | g_mac_addr[5];

    if (netif_add(&g_netif, &ipaddr, &netmask, &gw, g_mac_addr, freescope_gem0_netif_init,
                  ethernet_input) == NULL) {
        publish_telemetry(FREESCOPE_NET_STATE_ERROR, 1u);
        freescope_gic_disable();
        freescope_cache_disable();
        __asm__ volatile("bkpt #1");
        return 1;
    }

    netif_set_default(&g_netif);
    netif_set_up(&g_netif);
    publish_telemetry(FREESCOPE_NET_STATE_PHY_READY, 0u);

    if (!freescope_scope_server_init()) {
        publish_telemetry(FREESCOPE_NET_STATE_ERROR, 2u);
        freescope_gem0_teardown();
        freescope_gic_disable();
        freescope_cache_disable();
        __asm__ volatile("bkpt #1");
        return 2;
    }
    if (!freescope_web_server_init()) {
        publish_telemetry(FREESCOPE_NET_STATE_ERROR, 5u);
        freescope_scope_server_teardown();
        freescope_gem0_teardown();
        freescope_gic_disable();
        freescope_cache_disable();
        __asm__ volatile("bkpt #1");
        return 5;
    }

    freescope_gic_enable_cpu_irqs();
    publish_telemetry(FREESCOPE_NET_STATE_RUNNING, 0u);

    uint64_t loop_start_cycles = freescope_timer_cycles();
    uint64_t last_pub_cycles = loop_start_cycles;
    uint64_t net_work_cycles = 0u;
    uint32_t timer_hz = freescope_timer_hz();
    uint64_t pub_interval = (uint64_t)timer_hz / 10ULL; /* 100 ms OCM refresh */

    while (!freescope_scope_server_teardown_ready()) {
        uint64_t iter_start = freescope_timer_cycles();
        uint32_t rx_work = freescope_gem0_poll(&g_netif);
        sys_check_timeouts();
        uint32_t tx_work = freescope_scope_server_poll();
        tx_work += freescope_web_server_poll();
        uint64_t iter_end = freescope_timer_cycles();

        if (rx_work != 0u || tx_work != 0u) {
            net_work_cycles += (iter_end - iter_start);
            freescope_scope_server_set_work_stats(
                freescope_cycles_to_us(net_work_cycles, timer_hz),
                freescope_cycles_to_us(iter_end - loop_start_cycles, timer_hz));
        }

        if ((iter_end - last_pub_cycles) >= pub_interval) {
            freescope_scope_server_set_work_stats(
                freescope_cycles_to_us(net_work_cycles, timer_hz),
                freescope_cycles_to_us(iter_end - loop_start_cycles, timer_hz));
            publish_telemetry(FREESCOPE_NET_STATE_RUNNING, 0u);
            last_pub_cycles = iter_end;
        }
    }

    /* Clean teardown: verify reply ACK, stop server, stop GEM0 DMA, disable GIC, snapshot, disable caches/MMU. */
    int td_acked = freescope_scope_server_teardown_acked();
    freescope_web_server_teardown();
    freescope_scope_server_teardown();
    int gem_idle = freescope_gem0_teardown();
    freescope_gic_disable();
    g_net_status.teardown_gem_nwctrl = *(volatile uint32_t *)GEM0_NWCTRL_REG;
    g_net_status.teardown_gem_imr = *(volatile uint32_t *)GEM0_IMR_REG;
    g_net_status.teardown_gem_txsr = *(volatile uint32_t *)GEM0_TXSR_REG;
    g_net_status.teardown_gicd_ctlr = *(volatile uint32_t *)GICD_CTLR_REG;
    g_net_status.teardown_gicc_ctlr = *(volatile uint32_t *)GICC_CTLR_REG;
    uint32_t td_state = (gem_idle && td_acked) ? FREESCOPE_NET_STATE_TEARDOWN_DONE : FREESCOPE_NET_STATE_ERROR;
    uint32_t td_err = !gem_idle ? 3u : (!td_acked ? 4u : 0u);
    publish_telemetry(td_state, td_err);

    freescope_cache_disable();

    g_net_status.teardown_sctlr = read_sctlr();
    g_net_status.teardown_actlr = read_actlr();
    g_net_status.teardown_scu_ctrl = *(volatile uint32_t *)SCU_CONTROL_REG;
    g_net_status.teardown_l2_ctrl = *(volatile uint32_t *)PL310_CONTROL_REG;
    __asm__ volatile("dsb sy" ::: "memory");

    /* Park cleanly in SVC mode at symbol freescope_net_teardown_park (verified by OpenOCD). */
    freescope_net_teardown_park();
    return 0;
}
