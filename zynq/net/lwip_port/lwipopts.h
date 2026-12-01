#ifndef FREESCOPE_LWIPOPTS_H
#define FREESCOPE_LWIPOPTS_H

/* Bare-metal RAW API mode (Phase 1 baseline). */
#define NO_SYS 1
#define LWIP_SOCKET 0
#define LWIP_NETCONN 0
#define SYS_LIGHTWEIGHT_PROT 0

/* IPv4 core protocols only (no DHCP/DNS/IGMP/IPv6 overhead). */
#define LWIP_IPV4 1
#define LWIP_IPV6 0
#define LWIP_ARP 1
#define ETHARP_SUPPORT_STATIC_ENTRIES 0
#define LWIP_ICMP 1
#define LWIP_RAW 0
#define LWIP_DHCP 0
#define LWIP_AUTOIP 0
#define LWIP_IGMP 0
#define LWIP_DNS 0
#define LWIP_UDP 1
#define LWIP_TCP 1
#define LWIP_STATS 1
#define LWIP_STATS_DISPLAY 0

/* Memory sizing: placed in DDR (.bss/.dma_buf) with generous headroom for gigabit bursts. */
#define MEM_ALIGNMENT 32
#define MEM_SIZE (512 * 1024)
#define MEMP_NUM_PBUF 256
#define MEMP_NUM_UDP_PCB 8
#define MEMP_NUM_TCP_PCB 16
#define MEMP_NUM_TCP_PCB_LISTEN 8
#define MEMP_NUM_TCP_SEG 512
#define MEMP_NUM_SYS_TIMEOUT 16
#define PBUF_POOL_SIZE 512
#define PBUF_POOL_BUFSIZE 1600
#define PBUF_LINK_HLEN 16

/* Gigabit TCP tuning balanced for single-core bare-metal RX FIFO headroom. */
#define TCP_MSS 1460
#define LWIP_WND_SCALE 0
#define TCP_WND (44 * TCP_MSS)
#define TCP_SND_BUF (40 * TCP_MSS)
#define TCP_SND_QUEUELEN 256
#define TCP_QUEUE_OOSEQ 1
#define TCP_OVERSIZE TCP_MSS
#define LWIP_TCP_KEEPALIVE 1
#define LWIP_TCP_TIMESTAMPS 0

/* Hardware RX checksum offload for IPv4/TCP/UDP (ICMP stays in software).
   TX uses fast software checksums so ICMP/TCP/UDP all transmit uniformly. */
#define CHECKSUM_GEN_IP 1
#define CHECKSUM_GEN_UDP 1
#define CHECKSUM_GEN_TCP 1
#define CHECKSUM_GEN_ICMP 1
#define CHECKSUM_CHECK_IP 0
#define CHECKSUM_CHECK_UDP 0
#define CHECKSUM_CHECK_TCP 0
#define CHECKSUM_CHECK_ICMP 1

#define LWIP_NETIF_STATUS_CALLBACK 0
#define LWIP_NETIF_LINK_CALLBACK 0
#define LWIP_NETIF_HWADDRHINT 0
#define LWIP_CHECKSUM_ON_COPY 0
#define LWIP_SUPPORT_CUSTOM_PBUF 1

#define LWIP_DBG_MIN_LEVEL LWIP_DBG_LEVEL_OFF
#define LWIP_NOASSERT 1

#endif
