#ifndef FREESCOPE_LINK_PROTO_H
#define FREESCOPE_LINK_PROTO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Shared 28-byte Zynq <-> STM32 link header (byte-for-byte identical to GM-1 storage/fsrpc/fsrpc_proto.h):
 *   [0..3]   magic       = 0x46534C4B ("FSLK" LE)
 *   [4]      version     = 1
 *   [5]      channel     = 0 (Control) | 1 (Event) | 2 (FSRPC)
 *   [6..7]   seq         = uint16 LE
 *   [8..9]   cmd         = uint16 LE
 *   [10..11] flags       = uint16 LE
 *   [12..15] session_id  = uint32 LE
 *   [16..19] payload_len = uint32 LE (<= FSLINK_MAX_PAYLOAD)
 *   [20..23] header_crc  = IEEE CRC32 of bytes [0..19]
 *   [24..27] payload_crc = IEEE CRC32 of payload bytes (0 when payload_len == 0)
 */
#define FSLINK_MAGIC         0x46534C4Bu /* "FSLK" LE */
#define FSLINK_VERSION       1u
#define FSLINK_HDR_BYTES     28u
#define FSLINK_MAX_PAYLOAD   (32768u + 64u) /* Matches GM-1 FREESCOPE_FSRPC_MAX_PAYLOAD */

#define FSLINK_CH_CONTROL    0u
#define FSLINK_CH_EVENT      1u
#define FSLINK_CH_FSRPC      2u

#define FSLINK_FLAG_RESPONSE (1u << 0)
#define FSLINK_FLAG_ERROR    (1u << 1)
#define FSLINK_FLAG_MORE     (1u << 2)
#define FSLINK_FLAG_ACK_REQ  (1u << 3)

typedef enum {
    FSLINK_CMD_PING             = 0x0001u,
    FSLINK_CMD_SET_FRONTEND     = 0x0010u,
    FSLINK_CMD_GET_FRONTEND_ALL = 0x0011u,
    FSLINK_CMD_SYNC_SNAPSHOT    = 0x0020u,
    FSLINK_CMD_KEY_EVENT        = 0x0101u,
    FSLINK_CMD_KNOB_EVENT       = 0x0102u,
    FSLINK_CMD_TOUCH_EVENT      = 0x0103u,
    FSLINK_CMD_FRONTEND_STATUS  = 0x0104u
} FsLinkCommand;

typedef enum {
    FSLINK_OK         =  0,
    FSLINK_ERR_INVAL  = -1,
    FSLINK_ERR_CRC    = -2,
    FSLINK_ERR_TRUNC  = -3,
    FSLINK_ERR_LARGE  = -4,
    FSLINK_ERR_IO     = -5,
    FSLINK_ERR_TIMEOUT= -6,
    FSLINK_ERR_SESSION= -7
} FsLinkStatus;

typedef struct {
    uint32_t magic;
    uint8_t  version;
    uint8_t  channel;
    uint16_t seq;
    uint16_t cmd;
    uint16_t flags;
    uint32_t session_id;
    uint32_t payload_len;
    uint32_t header_crc;
    uint32_t payload_crc;
} FsLinkHeader;

typedef struct {
    void* ctx;
    int (*send_frame)(void* ctx, const uint8_t* frame, size_t len);
    int (*recv_frame)(void* ctx, uint8_t* out_buf, size_t cap, size_t* out_len, uint32_t timeout_ms);
    int (*irq_pending)(void* ctx);
    void (*backoff_ms)(void* ctx, uint32_t delay_ms);
} FsLinkTransport;

/* Zero-allocation byte-stream framer / resynchronizer.
 * Handles arbitrary noise, false "FSLK" preambles, truncated frames, and CRC errors. */
typedef struct {
    uint8_t* buf;
    size_t   cap;
    size_t   len;
    uint32_t resync_bytes_skipped;
    uint32_t hdr_crc_errors;
    uint32_t payload_crc_errors;
    uint32_t frames_ok;
} FsLinkStreamRx;

uint32_t fslink_crc32(const void* data, size_t len);
size_t fslink_encode(const FsLinkHeader* hdr, const uint8_t* payload, size_t payload_len,
                     uint8_t* out_buf, size_t out_cap);
int fslink_decode(const uint8_t* frame_buf, size_t frame_len,
                  FsLinkHeader* out_hdr, const uint8_t** out_payload);

/* Stream resynchronization API:
 * Returns 1 when a complete validated frame is written to out_frame (and decoded into out_hdr),
 *         0 when more bytes are needed,
 *        <0 on invalid arguments.
 * Always writes how many bytes of `data` were consumed into `*out_consumed`. */
int  fslink_stream_init(FsLinkStreamRx* rx, uint8_t* scratch_buf, size_t scratch_cap);
void fslink_stream_reset(FsLinkStreamRx* rx);
int  fslink_stream_feed(FsLinkStreamRx* rx,
                        const uint8_t* data, size_t data_len,
                        size_t* out_consumed,
                        uint8_t* out_frame, size_t out_frame_cap, size_t* out_frame_len,
                        FsLinkHeader* out_hdr);

#ifdef __cplusplus
}
#endif

#endif /* FREESCOPE_LINK_PROTO_H */
