#ifndef FREESCOPE_CH32_BRIDGE_H
#define FREESCOPE_CH32_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CH32_FSDX_MAGIC       0x58445346u /* "FSDX" LE */
#define CH32_FSDX_VERSION     1u
#define CH32_FSDX_HDR_BYTES   32u

#define CH32_FSDX_FLAG_MORE    (1u << 0)
#define CH32_FSDX_FLAG_EOF     (1u << 1)
#define CH32_FSDX_FLAG_RESUMED (1u << 2)

typedef enum {
    CH32_FSDX_REQ    = 1u,
    CH32_FSDX_CHUNK  = 2u,
    CH32_FSDX_ACK    = 3u,
    CH32_FSDX_NACK   = 4u,
    CH32_FSDX_CANCEL = 5u
} Ch32FsdxMsgType;

typedef enum {
    CH32_LINK_DISCONNECTED = 0u,
    CH32_LINK_CONNECTED    = 1u,
    CH32_LINK_FAULT        = 2u
} Ch32LinkState;

typedef struct {
    uint32_t magic;
    uint8_t  version;
    uint8_t  msg_type;
    uint16_t flags;
    uint32_t transfer_id;
    uint32_t channel_mask; /* bits[0..3]=chMask, bit[8]=sampleFormat(0=i8,1=i16) */
    uint32_t offset_points;
    uint32_t count_points;
    uint32_t payload_bytes;
    uint32_t chunk_crc32;
} Ch32FsdxHeader;

typedef struct {
    uint64_t frames_forwarded;
    uint64_t bytes_forwarded;
    uint32_t fifo_overflows;
    uint32_t backpressure_stalls;
    uint32_t link_faults;
    uint32_t hotplug_resets;
} Ch32BridgeStats;

/* Zero-allocation portable CH32 Bulk EP <-> Zynq FIFO ring bridge core.
 * Caller supplies fixed backing ring buffer (e.g. SRAM DMA buffer on CH32H417). */
typedef struct {
    uint8_t* ring;
    size_t   ring_cap;
    size_t   head;
    size_t   tail;
    size_t   used;
    uint32_t credits;
    uint32_t max_credits;
    Ch32LinkState link_state;
    Ch32BridgeStats stats;
} Ch32Bridge;

uint32_t ch32_crc32(const void* data, size_t len);
uint32_t ch32_crc32_update(uint32_t running_crc, const void* data, size_t len);

/* FSDX 32-byte deep-memory transfer header encode/decode */
size_t ch32_fsdx_encode_hdr(const Ch32FsdxHeader* hdr, uint8_t out[CH32_FSDX_HDR_BYTES]);
int    ch32_fsdx_decode_hdr(const uint8_t* in, size_t len, Ch32FsdxHeader* out_hdr);

/* Bridge lifecycle & hot-plug / fault control */
int  ch32_bridge_init(Ch32Bridge* br, uint8_t* ring_buf, size_t ring_cap, uint32_t initial_credits);
void ch32_bridge_on_hotplug(Ch32Bridge* br, int connected);
void ch32_bridge_report_fault(Ch32Bridge* br);
void ch32_bridge_grant_credits(Ch32Bridge* br, uint32_t credits);

/* Push one length-prefixed frame from Zynq FIFO into CH32 Bulk IN queue (drops whole frame on overflow). */
int  ch32_bridge_push_in_frame(Ch32Bridge* br, const uint8_t* frame, size_t len);

/* Pop next complete frame for USB Bulk IN endpoint (consumes 1 credit when credit-gating enabled). */
int  ch32_bridge_pop_in_frame(Ch32Bridge* br, uint8_t* out_buf, size_t out_cap, size_t* out_len);

#ifdef __cplusplus
}
#endif

#endif /* FREESCOPE_CH32_BRIDGE_H */
