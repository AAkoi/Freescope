#include "gem0_driver.h"

#include "cache.h"
#include "gic.h"
#include "lwip/pbuf.h"
#include "netif/etharp.h"
#include "timer.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define GEM0_BASE 0xE000B000u
#define GEM0_IRQ_ID 54u

/* GEM0 registers (UG585 / xemacps_hw.h) */
#define GEM_NWCTRL (GEM0_BASE + 0x000u)
#define GEM_NWCFG (GEM0_BASE + 0x004u)
#define GEM_NWSR (GEM0_BASE + 0x008u)
#define GEM_DMACR (GEM0_BASE + 0x010u)
#define GEM_TXSR (GEM0_BASE + 0x014u)
#define GEM_RXQBASE (GEM0_BASE + 0x018u)
#define GEM_TXQBASE (GEM0_BASE + 0x01Cu)
#define GEM_RXSR (GEM0_BASE + 0x020u)
#define GEM_ISR (GEM0_BASE + 0x024u)
#define GEM_IER (GEM0_BASE + 0x028u)
#define GEM_IDR (GEM0_BASE + 0x02Cu)
#define GEM_PHYMNTNC (GEM0_BASE + 0x034u)
#define GEM_LADDR1L (GEM0_BASE + 0x088u)
#define GEM_LADDR1H (GEM0_BASE + 0x08Cu)

/* Hardware statistics registers (clear-on-read in Zynq-7000 GEM!) */
#define GEM_TXURUNCNT (GEM0_BASE + 0x134u)
#define GEM_RXFCSCNT (GEM0_BASE + 0x190u)
#define GEM_RXALIGNCNT (GEM0_BASE + 0x19Cu)
#define GEM_RXRESERRCNT (GEM0_BASE + 0x1A0u)
#define GEM_RXORCNT (GEM0_BASE + 0x1A4u)

/* SLCR registers */
#define SLCR_LOCK 0xF8000004u
#define SLCR_UNLOCK 0xF8000008u
#define SLCR_APER_CLK_CTRL 0xF800012Cu
#define SLCR_GEM0_RCLK_CTRL 0xF8000138u
#define SLCR_GEM0_CLK_CTRL 0xF8000140u
#define SLCR_GEM_RST_CTRL 0xF8000214u

/* NWCTRL bits */
#define NWCTRL_STARTTX (1u << 9)
#define NWCTRL_STATCLR (1u << 5)
#define NWCTRL_MDEN (1u << 4)
#define NWCTRL_TXEN (1u << 3)
#define NWCTRL_RXEN (1u << 2)

/* NWCFG bits */
#define NWCFG_RXCHKSUMEN (1u << 24)
#define NWCFG_PAUSECOPYDI (1u << 23)
#define NWCFG_MDC_DIV96 (5u << 18)
#define NWCFG_FCSREM (1u << 17)
#define NWCFG_PAUSEEN (1u << 13)
#define NWCFG_1000 (1u << 10)
#define NWCFG_1536RXEN (1u << 8)
#define NWCFG_FDEN (1u << 1)
#define NWCFG_100 (1u << 0)

/* DMACR bits: RXBUF=32 (2048 B), TXSIZE=4KB, RXSIZE=8KB, INCR16 AHB burst */
#define DMACR_VALUE ((32u << 16) | 0x0400u | 0x0300u | 0x0010u)

/* TXSR / RXSR / ISR bits */
#define TXSR_TXGO (1u << 3)
#define RXSR_RXOVR (1u << 2)
#define RXSR_FRAMERX (1u << 1)
#define RXSR_BUFFNA (1u << 0)

#define IXR_HRESPNOK (1u << 11)
#define IXR_RXOVR (1u << 10)
#define IXR_TXCOMPL (1u << 7)
#define IXR_TXEXH (1u << 6)
#define IXR_URUN (1u << 4)
#define IXR_RXUSED (1u << 2)
#define IXR_FRAMERX (1u << 1)
#define IXR_ACTIVE_MASK \
    (IXR_FRAMERX | IXR_RXUSED | IXR_RXOVR | IXR_HRESPNOK | IXR_TXCOMPL | IXR_TXEXH | IXR_URUN)

/* BD bit masks */
#define RXBD_WRAP (1u << 1)
#define RXBD_NEW (1u << 0)
#define RXBD_EOF (1u << 15)
#define RXBD_SOF (1u << 14)
#define RXBD_LEN_MASK 0x1FFFu

#define TXBD_USED (1u << 31)
#define TXBD_WRAP (1u << 30)
#define TXBD_LAST (1u << 15)
#define TXBD_LEN_MASK 0x3FFFu

/* IEEE 802.3 Clause-22 standard registers ONLY (0..15) */
#define FREESCOPE_EXPECTED_PHY_ID 0x001CC870u
#define PHY_REG_BMCR 0u
#define PHY_REG_BMSR 1u
#define PHY_REG_ID1 2u
#define PHY_REG_ID2 3u
#define PHY_REG_ANAR 4u
#define PHY_REG_ANLPAR 5u
#define PHY_REG_CTRL1000 9u
#define PHY_REG_STAT1000 10u

#define RX_RING_SIZE 512u
#define TX_RING_SIZE 256u
#define DMA_BUF_STRIDE 2048u
#define MAX_ETH_FRAME 1536u
#define MAX_RX_PER_POLL 128u

typedef struct {
    volatile uint32_t addr;
    volatile uint32_t status;
} GemBd;

/* Placed strictly in 1 MiB Non-Cacheable MMU section 0x08000000 (.dma_nc). */
static GemBd g_rx_bds[RX_RING_SIZE] __attribute__((section(".dma_nc"), aligned(64)));
static GemBd g_tx_bds[TX_RING_SIZE] __attribute__((section(".dma_nc"), aligned(64)));

/* 32-byte cache-line aligned packet buffers in Cacheable WB-WA DDR (.dma_buf). */
static uint8_t g_rx_bufs[RX_RING_SIZE][DMA_BUF_STRIDE]
    __attribute__((section(".dma_buf"), aligned(64)));
static uint8_t g_tx_bufs[TX_RING_SIZE][DMA_BUF_STRIDE]
    __attribute__((section(".dma_buf"), aligned(64)));

static uint32_t g_rx_tail = 0u;
static uint32_t g_tx_head = 0u;
static uint32_t g_tx_tail = 0u;
static uint32_t g_tx_inflight = 0u;

static volatile uint32_t g_irq_count = 0u;
static volatile uint32_t g_irq_rx_pending = 0u;
static volatile uint32_t g_irq_tx_pending = 0u;
static volatile uint32_t g_irq_err_flags = 0u;

static FreescopeGem0Stats g_stats;

static inline uint32_t r32(uint32_t addr)
{
    return *(volatile uint32_t *)addr;
}

static inline void w32(uint32_t addr, uint32_t val)
{
    *(volatile uint32_t *)addr = val;
}

static inline void dsb(void)
{
    __asm__ volatile("dsb sy" ::: "memory");
}

static void delay_us(uint32_t us)
{
    uint64_t start = freescope_timer_cycles();
    uint64_t ticks = ((uint64_t)us * (uint64_t)freescope_timer_hz()) / 1000000ULL;
    while ((freescope_timer_cycles() - start) < ticks) {
    }
}

static int mdio_wait_idle(uint32_t timeout_us)
{
    uint64_t start = freescope_timer_cycles();
    uint64_t ticks = ((uint64_t)timeout_us * (uint64_t)freescope_timer_hz()) / 1000000ULL;
    while ((r32(GEM_NWSR) & 0x4u) == 0u) {
        if ((freescope_timer_cycles() - start) >= ticks) {
            return 0;
        }
    }
    return 1;
}

/* Standard IEEE 802.3 Clause-22 MDIO read (regs 0..15 only). */
static int mdio_read(uint32_t phy_addr, uint32_t reg, uint16_t *out)
{
    if (phy_addr >= 32u || reg > 15u || !mdio_wait_idle(50000u)) {
        return 0;
    }
    uint32_t cmd = 0x60020000u | (phy_addr << 23) | (reg << 18);
    w32(GEM_PHYMNTNC, cmd);
    if (!mdio_wait_idle(50000u)) {
        return 0;
    }
    *out = (uint16_t)(r32(GEM_PHYMNTNC) & 0xFFFFu);
    return 1;
}

/* Standard IEEE 802.3 Clause-22 MDIO write (regs 0..15 only, NEVER vendor pages). */
static int mdio_write(uint32_t phy_addr, uint32_t reg, uint16_t val)
{
    if (phy_addr >= 32u || reg > 15u || !mdio_wait_idle(50000u)) {
        return 0;
    }
    uint32_t cmd = 0x50020000u | (phy_addr << 23) | (reg << 18) | (uint32_t)val;
    w32(GEM_PHYMNTNC, cmd);
    return mdio_wait_idle(50000u);
}

static void slcr_configure_gem0_clock(uint32_t speed_mbps)
{
    /* IO PLL = 1000 MHz (33.333333 MHz * 30). Verified on board:
       1000M -> div0=8, div1=1 (125 MHz)
       100M  -> div0=40, div1=1 (25 MHz)
       10M   -> div0=40, div1=10 (2.5 MHz) */
    uint32_t div0 = 8u;
    uint32_t div1 = 1u;
    if (speed_mbps == 100u) {
        div0 = 40u;
        div1 = 1u;
    } else if (speed_mbps == 10u) {
        div0 = 40u;
        div1 = 10u;
    }

    w32(SLCR_UNLOCK, 0xDF0Du);
    w32(SLCR_APER_CLK_CTRL, r32(SLCR_APER_CLK_CTRL) | 0x40u);
    w32(SLCR_GEM0_RCLK_CTRL, r32(SLCR_GEM0_RCLK_CTRL) | 0x1u);
    w32(SLCR_GEM0_CLK_CTRL, 0u);
    dsb();
    w32(SLCR_GEM0_CLK_CTRL, (div1 << 20) | (div0 << 8) | 0x1u);
    dsb();
    w32(SLCR_LOCK, 0x767Bu);
    dsb();
}

static int phy_discover_and_negotiate(uint32_t *out_addr, uint32_t *out_id,
                                      uint32_t *out_speed, uint32_t *out_duplex)
{
    uint32_t found_addr = 32u;
    uint32_t found_id = 0u;

    /* Probe address 1 first (board's verified PHY address), then scan 0..31.
       Strictly require the board-verified PHY ID 0x001CC870 before any BMCR write. */
    for (uint32_t attempt = 0u; attempt < 33u; ++attempt) {
        uint32_t addr = (attempt == 0u) ? 1u : (attempt - 1u);
        uint16_t id1 = 0u;
        uint16_t id2 = 0u;
        if (!mdio_read(addr, PHY_REG_ID1, &id1) || !mdio_read(addr, PHY_REG_ID2, &id2)) {
            continue;
        }
        uint32_t id = ((uint32_t)id1 << 16) | (uint32_t)id2;
        if (id == FREESCOPE_EXPECTED_PHY_ID) {
            found_addr = addr;
            found_id = id;
            break;
        }
    }
    if (found_addr >= 32u || found_id != FREESCOPE_EXPECTED_PHY_ID) {
        *out_addr = found_addr;
        *out_id = found_id;
        return -1;
    }

    uint16_t bmcr = 0u;
    uint16_t bmsr = 0u;
    mdio_read(found_addr, PHY_REG_BMCR, &bmcr);
    mdio_read(found_addr, PHY_REG_BMSR, &bmsr);
    mdio_read(found_addr, PHY_REG_BMSR, &bmsr);

    /* Ensure auto-negotiation is enabled (standard BMCR only) if link not already up. */
    if ((bmsr & 0x0024u) != 0x0024u) {
        uint16_t desired = (uint16_t)((bmcr & ~0x4800u) | 0x1200u); /* Clear loopback/pd, AN+restart */
        mdio_write(found_addr, PHY_REG_BMCR, desired);
        for (uint32_t wait_ms = 0u; wait_ms < 5000u; wait_ms += 20u) {
            delay_us(20000u);
            mdio_read(found_addr, PHY_REG_BMSR, &bmsr);
            mdio_read(found_addr, PHY_REG_BMSR, &bmsr);
            if ((bmsr & 0x0024u) == 0x0024u) {
                break;
            }
        }
    }

    uint16_t ctrl1000 = 0u;
    uint16_t stat1000 = 0u;
    uint16_t anar = 0u;
    uint16_t anlpar = 0u;
    mdio_read(found_addr, PHY_REG_CTRL1000, &ctrl1000);
    mdio_read(found_addr, PHY_REG_STAT1000, &stat1000);
    mdio_read(found_addr, PHY_REG_ANAR, &anar);
    mdio_read(found_addr, PHY_REG_ANLPAR, &anlpar);

    uint32_t speed = 1000u;
    uint32_t duplex = 1u;
    if (((ctrl1000 & 0x0200u) != 0u) && ((stat1000 & 0x0800u) != 0u)) {
        speed = 1000u;
        duplex = 1u;
    } else if (((ctrl1000 & 0x0100u) != 0u) && ((stat1000 & 0x0400u) != 0u)) {
        speed = 1000u;
        duplex = 0u;
    } else {
        uint16_t common = (uint16_t)(anar & anlpar);
        if ((common & 0x0100u) != 0u) {
            speed = 100u;
            duplex = 1u;
        } else if ((common & 0x0080u) != 0u) {
            speed = 100u;
            duplex = 0u;
        } else if ((common & 0x0040u) != 0u) {
            speed = 10u;
            duplex = 1u;
        } else if ((common & 0x0020u) != 0u) {
            speed = 10u;
            duplex = 0u;
        }
    }

    *out_addr = found_addr;
    *out_id = found_id;
    *out_speed = speed;
    *out_duplex = duplex;
    return (bmsr & 0x0004u) ? 1 : 0;
}

static void gem0_irq_handler(void *context)
{
    (void)context;
    uint32_t isr = r32(GEM_ISR);
    if (isr != 0u) {
        w32(GEM_ISR, isr);
    }
    ++g_irq_count;
    if ((isr & (IXR_FRAMERX | IXR_RXUSED | IXR_RXOVR)) != 0u) {
        g_irq_rx_pending = 1u;
    }
    if ((isr & (IXR_TXCOMPL | IXR_TXEXH | IXR_URUN)) != 0u) {
        g_irq_tx_pending = 1u;
    }
    if ((isr & (IXR_RXUSED | IXR_RXOVR | IXR_HRESPNOK | IXR_TXEXH | IXR_URUN)) != 0u) {
        g_irq_err_flags |= isr;
    }
}

static void reclaim_tx_bds(void)
{
    while (g_tx_inflight > 0u) {
        uint32_t status = g_tx_bds[g_tx_tail].status;
        if ((status & TXBD_USED) == 0u) {
            break;
        }
        g_tx_tail = (g_tx_tail + 1u) % TX_RING_SIZE;
        --g_tx_inflight;
    }
}

static err_t gem0_linkoutput(struct netif *netif, struct pbuf *p)
{
    (void)netif;
    if (p == NULL || p->tot_len == 0u || p->tot_len > MAX_ETH_FRAME) {
        ++g_stats.tx_drops;
        return ERR_VAL;
    }

    reclaim_tx_bds();

    /* Keep at least 1 sentinel USED BD free so DMA prefetcher never wraps into active BD. */
    uint32_t spins = 0u;
    while (g_tx_inflight >= (TX_RING_SIZE - 1u)) {
        reclaim_tx_bds();
        if (++spins > 200000u) {
            ++g_stats.tx_drops;
            return ERR_MEM;
        }
    }

    uint32_t idx = g_tx_head;
    uint8_t *buf = g_tx_bufs[idx];
    uint16_t len = p->tot_len;
    if (pbuf_copy_partial(p, buf, len, 0u) != len) {
        ++g_stats.tx_drops;
        return ERR_BUF;
    }

    /* Clean L1 then PL310 L2 so GEM0 DMA reads fresh payload from physical DDR. */
    freescope_cache_clean_range(buf, (size_t)len);

    uint32_t wrap = (idx == (TX_RING_SIZE - 1u)) ? TXBD_WRAP : 0u;
    g_tx_bds[idx].addr = (uint32_t)(uintptr_t)buf;
    dsb();
    /* Writing status with TXBD_USED=0 hands descriptor ownership to DMA. */
    g_tx_bds[idx].status = wrap | TXBD_LAST | ((uint32_t)len & TXBD_LEN_MASK);
    dsb();
    /* Strongly-ordered readback guarantees the BD write has reached DDR before STARTTX. */
    (void)g_tx_bds[idx].status;
    dsb();

    g_tx_head = (idx + 1u) % TX_RING_SIZE;
    ++g_tx_inflight;
    ++g_stats.tx_frames;
    g_stats.tx_bytes += (uint64_t)len;

    /* Clear stale USEDREAD status and kick TX DMA engine. */
    w32(GEM_TXSR, 0x1u);
    w32(GEM_NWCTRL, r32(GEM_NWCTRL) | NWCTRL_STARTTX);
    return ERR_OK;
}

static void init_dma_rings(void)
{
    /* Invalidate entire RX buffer pool before DMA owns any descriptor. */
    freescope_cache_invalidate_range(g_rx_bufs, sizeof(g_rx_bufs));

    for (uint32_t i = 0u; i < RX_RING_SIZE; ++i) {
        uint32_t addr = (uint32_t)(uintptr_t)g_rx_bufs[i];
        if (i == (RX_RING_SIZE - 1u)) {
            addr |= RXBD_WRAP;
        }
        g_rx_bds[i].status = 0u;
        g_rx_bds[i].addr = addr; /* NEW bit = 0 -> owned by DMA */
    }
    for (uint32_t i = 0u; i < TX_RING_SIZE; ++i) {
        uint32_t st = TXBD_USED;
        if (i == (TX_RING_SIZE - 1u)) {
            st |= TXBD_WRAP;
        }
        g_tx_bds[i].addr = (uint32_t)(uintptr_t)g_tx_bufs[i];
        g_tx_bds[i].status = st; /* USED bit = 1 -> owned by CPU */
    }
    dsb();

    g_rx_tail = 0u;
    g_tx_head = 0u;
    g_tx_tail = 0u;
    g_tx_inflight = 0u;
}

static void drain_hw_stats(void)
{
    /* GEM0 stats registers clear on read, so accumulate into software counters. */
    g_stats.hw_fcs_errors += r32(GEM_RXFCSCNT);
    g_stats.hw_align_errors += r32(GEM_RXALIGNCNT);
    g_stats.hw_rx_res_errors += r32(GEM_RXRESERRCNT);
    g_stats.hw_rx_overruns += r32(GEM_RXORCNT);
    g_stats.hw_tx_underruns += r32(GEM_TXURUNCNT);
}

err_t freescope_gem0_netif_init(struct netif *netif)
{
    const uint8_t *mac = (const uint8_t *)netif->state;
    memset(&g_stats, 0, sizeof(g_stats));
    g_irq_count = 0u;
    g_irq_rx_pending = 0u;
    g_irq_tx_pending = 0u;
    g_irq_err_flags = 0u;

    netif->name[0] = 'e';
    netif->name[1] = '0';
    netif->output = etharp_output;
    netif->linkoutput = gem0_linkoutput;
    netif->mtu = 1500u;
    netif->hwaddr_len = ETHARP_HWADDR_LEN;
    for (int i = 0; i < 6; ++i) {
        netif->hwaddr[i] = mac[i];
    }
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET;

    /* Reset GEM0 cleanly via SLCR and enable MDIO. */
    w32(SLCR_UNLOCK, 0xDF0Du);
    w32(SLCR_APER_CLK_CTRL, r32(SLCR_APER_CLK_CTRL) | 0x40u);
    w32(SLCR_GEM_RST_CTRL, 0x51u); /* GEM0_CPU1X_RST | GEM0_RX_RST | GEM0_REF_RST */
    dsb();
    delay_us(100u);
    w32(SLCR_GEM_RST_CTRL, 0u);
    dsb();
    w32(SLCR_LOCK, 0x767Bu);
    delay_us(100u);

    w32(GEM_IDR, 0xFFFFFFFFu);
    w32(GEM_NWCTRL, NWCTRL_STATCLR | NWCTRL_MDEN);
    w32(GEM_NWCFG, NWCFG_MDC_DIV96);
    w32(GEM_ISR, 0xFFFFFFFFu);
    w32(GEM_TXSR, 0xFFFFFFFFu);
    w32(GEM_RXSR, 0xFFFFFFFFu);

    uint32_t phy_addr = 0u;
    uint32_t phy_id = 0u;
    uint32_t speed = 1000u;
    uint32_t duplex = 1u;
    int link_up = phy_discover_and_negotiate(&phy_addr, &phy_id, &speed, &duplex);
    g_stats.phy_addr = phy_addr;
    g_stats.phy_id = phy_id;
    g_stats.link_speed_mbps = speed;
    g_stats.full_duplex = duplex;
    if (link_up < 0) {
        g_stats.link_up = 0u;
        return ERR_IF;
    }
    g_stats.link_up = (uint32_t)(link_up != 0);

    slcr_configure_gem0_clock(speed);

    uint32_t nwcfg = NWCFG_RXCHKSUMEN | NWCFG_PAUSECOPYDI | NWCFG_MDC_DIV96 |
                     NWCFG_FCSREM | NWCFG_PAUSEEN | NWCFG_1536RXEN;
    if (speed == 1000u) {
        nwcfg |= NWCFG_1000;
    } else if (speed == 100u) {
        nwcfg |= NWCFG_100;
    }
    if (duplex != 0u) {
        nwcfg |= NWCFG_FDEN;
    }
    w32(GEM_NWCFG, nwcfg);
    w32(GEM_DMACR, DMACR_VALUE);

    /* Program unicast MAC address (little-endian LADDR1L then LADDR1H). */
    uint32_t mac_lo = (uint32_t)mac[0] | ((uint32_t)mac[1] << 8) |
                      ((uint32_t)mac[2] << 16) | ((uint32_t)mac[3] << 24);
    uint32_t mac_hi = (uint32_t)mac[4] | ((uint32_t)mac[5] << 8);
    w32(GEM_LADDR1L, mac_lo);
    w32(GEM_LADDR1H, mac_hi);

    init_dma_rings();
    w32(GEM_RXQBASE, (uint32_t)(uintptr_t)g_rx_bds);
    w32(GEM_TXQBASE, (uint32_t)(uintptr_t)g_tx_bds);
    dsb();

    /* Clear hardware stats before enabling RX/TX. */
    w32(GEM_NWCTRL, NWCTRL_STATCLR | NWCTRL_MDEN);
    drain_hw_stats();
    g_stats.hw_fcs_errors = 0u;
    g_stats.hw_align_errors = 0u;
    g_stats.hw_rx_res_errors = 0u;
    g_stats.hw_rx_overruns = 0u;
    g_stats.hw_tx_underruns = 0u;

    /* Register GEM0 IRQ #54 (level-sensitive, priority 0x80) in GIC. */
    freescope_gic_register(GEM0_IRQ_ID, gem0_irq_handler, NULL, 0x80u, 0u);
    freescope_gic_enable_irq(GEM0_IRQ_ID);

    w32(GEM_ISR, 0xFFFFFFFFu);
    w32(GEM_IER, IXR_ACTIVE_MASK);
    w32(GEM_NWCTRL, NWCTRL_MDEN | NWCTRL_TXEN | NWCTRL_RXEN);
    dsb();

    if (link_up != 0) {
        netif->flags |= NETIF_FLAG_LINK_UP;
    }
    return ERR_OK;
}

uint32_t freescope_gem0_poll(struct netif *netif)
{
    uint32_t work = 0u;
    if (g_irq_tx_pending != 0u) {
        g_irq_tx_pending = 0u;
        w32(GEM_TXSR, 0xFFFFFFFFu);
        ++work;
    }
    reclaim_tx_bds();

    g_irq_rx_pending = 0u;
    uint32_t processed = 0u;
    while (processed < MAX_RX_PER_POLL) {
        uint32_t idx = g_rx_tail;
        uint32_t addr_word = g_rx_bds[idx].addr;
        if ((addr_word & RXBD_NEW) == 0u) {
            break;
        }
        uint32_t status = g_rx_bds[idx].status;
        uint32_t len = status & RXBD_LEN_MASK;
        uint8_t *buf = g_rx_bufs[idx];

        if (((status & (RXBD_SOF | RXBD_EOF)) == (RXBD_SOF | RXBD_EOF)) &&
            len >= 14u && len <= MAX_ETH_FRAME) {
            /* Invalidate PL310 L2 then L1 BEFORE reading DMA-written RX frame. */
            freescope_cache_invalidate_range(buf, (size_t)len);

            struct pbuf *p = pbuf_alloc(PBUF_RAW, (u16_t)len, PBUF_POOL);
            if (p != NULL) {
                if (pbuf_take(p, buf, (u16_t)len) == ERR_OK) {
                    ++g_stats.rx_frames;
                    g_stats.rx_bytes += (uint64_t)len;
                    if (netif->input(p, netif) != ERR_OK) {
                        pbuf_free(p);
                        ++g_stats.rx_drops;
                    }
                } else {
                    pbuf_free(p);
                    ++g_stats.rx_drops;
                }
            } else {
                ++g_stats.rx_drops;
            }
        } else {
            ++g_stats.rx_drops;
        }

        /* Return BD ownership to GEM0 DMA (clear RXBD_NEW). */
        uint32_t wrap = (idx == (RX_RING_SIZE - 1u)) ? RXBD_WRAP : 0u;
        g_rx_bds[idx].status = 0u;
        dsb();
        g_rx_bds[idx].addr = (uint32_t)(uintptr_t)buf | wrap;
        dsb();
        (void)g_rx_bds[idx].addr;
        dsb();

        g_rx_tail = (idx + 1u) % RX_RING_SIZE;
        ++processed;
    }

    /* Recover cleanly if RX ring hit buffer-unavailable or overrun. */
    uint32_t rxsr = r32(GEM_RXSR);
    if ((rxsr & (RXSR_BUFFNA | RXSR_RXOVR | RXSR_FRAMERX)) != 0u) {
        w32(GEM_RXSR, rxsr);
    }
    if ((g_irq_err_flags & (IXR_RXUSED | IXR_RXOVR)) != 0u) {
        g_irq_err_flags &= ~(IXR_RXUSED | IXR_RXOVR);
        uint32_t ctrl = r32(GEM_NWCTRL);
        if ((ctrl & NWCTRL_RXEN) == 0u) {
            w32(GEM_NWCTRL, ctrl | NWCTRL_RXEN);
        }
    }
    return work + processed;
}

void freescope_gem0_read_stats(FreescopeGem0Stats *out)
{
    drain_hw_stats();
    g_stats.irq_count = g_irq_count;
    *out = g_stats;
}

int freescope_gem0_teardown(void)
{
    w32(GEM_IDR, 0xFFFFFFFFu);
    freescope_gic_disable_irq(GEM0_IRQ_ID);

    /* Wait up to 20 ms for any active TX frame to finish. */
    int tx_idle = 0;
    for (uint32_t i = 0u; i < 200u; ++i) {
        if ((r32(GEM_TXSR) & TXSR_TXGO) == 0u) {
            tx_idle = 1;
            break;
        }
        delay_us(100u);
    }
    w32(GEM_NWCTRL, NWCTRL_MDEN);
    w32(GEM_ISR, 0xFFFFFFFFu);
    w32(GEM_TXSR, 0xFFFFFFFFu);
    w32(GEM_RXSR, 0xFFFFFFFFu);
    dsb();
    drain_hw_stats();
    return tx_idle;
}
