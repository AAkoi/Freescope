#include "amp_ipc.h"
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
#include "timer.h"
#include "web_server.h"
#include "fs_ram_backend.h"

#include <stdint.h>
#include <string.h>

#define GEM0_NWCTRL 0xE000B000u
#define SCU_CONTROL 0xF8F00000u
#define PL310_CONTROL 0xF8F02100u
#define GICC_CONTROL 0xF8F00100u
#define IPC ((volatile FreescopeAmpIpc *)(uintptr_t)0x0F000000u)

void amp_cpu1_mmu_enable(void);

static struct netif netif0;
static uint8_t mac[6] = {0x02u, 0x46u, 0x53u, 0x43u, 0x50u, 0x01u};
static volatile FreescopeNetStatus status __attribute__((section(".amp_cpu1_status")));

static uint32_t read_sctlr(void)
{
    uint32_t value;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(value));
    return value;
}

static uint32_t read_actlr(void)
{
    uint32_t value;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 1" : "=r"(value));
    return value;
}

void __attribute__((noinline, used)) amp_cpu1_teardown_park(void)
{
    for (;;) __asm__ volatile("wfi");
}

static void write_status(uint32_t state)
{
    FreescopeServerTelemetry tel;
    freescope_scope_server_get_telemetry(&tel);
    status.magic = FREESCOPE_NET_STATUS_MAGIC;
    status.version = FREESCOPE_NET_STATUS_VERSION;
    status.state = state;
    status.phy_addr = tel.phy_addr;
    status.phy_id = tel.phy_id;
    status.link_speed_mbps = tel.link_speed_mbps;
    status.full_duplex = tel.full_duplex;
    status.irq_count = freescope_gic_total_irqs();
    status.rx_frames = tel.rx_frames;
    status.tx_frames = tel.tx_frames;
    status.rx_drops = tel.rx_drops;
    status.tx_drops = tel.tx_drops;
    status.ws_clients = tel.ws_clients;
    status.ws_frames_sent = tel.ws_frames_sent;
    status.ws_frames_dropped = tel.ws_frames_dropped;
    __asm__ volatile("dsb sy" ::: "memory");
}

int main(void)
{
    while (IPC->magic != FREESCOPE_AMP_MAGIC || IPC->cpu0_ready != FREESCOPE_AMP_CPU0_READY)
        __asm__ volatile("nop");
    amp_cpu1_mmu_enable();
    freescope_gic_init();
    lwip_init();

    ip4_addr_t ip, mask, gateway;
    IP4_ADDR(&ip, 192, 168, 2, 1);
    IP4_ADDR(&mask, 255, 255, 255, 0);
    IP4_ADDR(&gateway, 192, 168, 2, 10);
    if (netif_add(&netif0, &ip, &mask, &gateway, mac, freescope_gem0_netif_init,
                  ethernet_input) == NULL) {
        write_status(FREESCOPE_NET_STATE_ERROR);
        (void)freescope_gem0_teardown();
        freescope_gic_disable();
        freescope_cache_disable();
        IPC->teardown_req = 1u;
        IPC->cpu1_parked = 1u;
        __asm__ volatile("dsb sy" ::: "memory");
        amp_cpu1_teardown_park();
    }
    netif_set_default(&netif0);
    netif_set_up(&netif0);
    status.active_sctlr = read_sctlr();
    status.active_actlr = read_actlr();
    status.active_scu_ctrl = *(volatile uint32_t *)SCU_CONTROL;
    status.active_l2_ctrl = *(volatile uint32_t *)PL310_CONTROL;
    if (!freescope_scope_server_init() || !freescope_web_server_init()) {
        write_status(FREESCOPE_NET_STATE_ERROR);
        (void)freescope_gem0_teardown();
        freescope_gic_disable();
        freescope_cache_disable();
        IPC->teardown_req = 1u;
        IPC->cpu1_parked = 1u;
        __asm__ volatile("dsb sy" ::: "memory");
        amp_cpu1_teardown_park();
    }
    static FreescopeRamFs g_ram_fs;
    freescope_ram_fs_init(&g_ram_fs);
    FreescopeFsBackend ram_fs_backend = freescope_ram_fs_make_backend(&g_ram_fs);
    freescope_web_server_set_fs_backend(&ram_fs_backend);
    freescope_scope_server_set_fs_backend(&ram_fs_backend);
    IPC->cpu1_ready = FREESCOPE_AMP_CPU1_READY;
    __asm__ volatile("dsb sy" ::: "memory");
    freescope_gic_enable_cpu_irqs();
    write_status(FREESCOPE_NET_STATE_RUNNING);

    while (!freescope_scope_server_teardown_ready()) {
        (void)freescope_gem0_poll(&netif0);
        sys_check_timeouts();
        (void)freescope_scope_server_poll();
        (void)freescope_web_server_poll();
    }

    int teardown_acked = freescope_scope_server_teardown_acked();
    freescope_web_server_teardown();
    freescope_scope_server_teardown();
    int gem_stopped = freescope_gem0_teardown();
    freescope_gic_disable();
    *(volatile uint32_t *)&status.teardown_gem_nwctrl = *(volatile uint32_t *)GEM0_NWCTRL;
    status.state = gem_stopped && teardown_acked ? FREESCOPE_NET_STATE_TEARDOWN_DONE : FREESCOPE_NET_STATE_ERROR;
    status.error_code = !gem_stopped ? 3u : (!teardown_acked ? 4u : 0u);
    __asm__ volatile("dsb sy" ::: "memory");
    freescope_cache_disable();
    status.teardown_sctlr = read_sctlr();
    status.teardown_actlr = read_actlr();
    status.teardown_scu_ctrl = *(volatile uint32_t *)SCU_CONTROL;
    status.teardown_l2_ctrl = *(volatile uint32_t *)PL310_CONTROL;
    status.teardown_gicc_ctlr = *(volatile uint32_t *)GICC_CONTROL;
    status.teardown_gem_imr = *(volatile uint32_t *)0xE000B030u;
    status.teardown_gem_txsr = *(volatile uint32_t *)0xE000B014u;
    IPC->teardown_req = 1u;
    IPC->cpu1_parked = 1u;
    __asm__ volatile("dsb sy" ::: "memory");
    amp_cpu1_teardown_park();
    return 0;
}
