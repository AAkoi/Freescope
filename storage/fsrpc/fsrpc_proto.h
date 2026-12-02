#ifndef FREESCOPE_FSRPC_PROTO_H
#define FREESCOPE_FSRPC_PROTO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Shared Zynq <-> STM32 link header (aligned with link/ channel mux: 0=Control, 1=Event, 2=FSRPC). */
#define FREESCOPE_LINK_MAGIC      0x46534C4Bu /* "FSLK" LE */
#define FREESCOPE_LINK_VERSION    1u
#define FREESCOPE_LINK_HDR_BYTES  28u
#define FREESCOPE_CH_CONTROL      0u
#define FREESCOPE_CH_EVENT        1u
#define FREESCOPE_CH_FSRPC        2u

#define FREESCOPE_FSRPC_DEFAULT_CHUNK 4096u
#define FREESCOPE_FSRPC_MAX_CHUNK     32768u
#define FREESCOPE_FSRPC_MAX_PAYLOAD   (FREESCOPE_FSRPC_MAX_CHUNK + 64u) /* 32 KiB data + RPC command header */

#define FREESCOPE_LINK_FLAG_RESPONSE  (1u << 0)
#define FREESCOPE_LINK_FLAG_ERROR     (1u << 1)
#define FREESCOPE_LINK_FLAG_MORE      (1u << 2)

typedef enum {
    FSRPC_CMD_HELLO   = 0x0001u,
    FSRPC_CMD_STATFS  = 0x0002u,
    FSRPC_CMD_LIST    = 0x0003u,
    FSRPC_CMD_STAT    = 0x0004u,
    FSRPC_CMD_OPEN    = 0x0005u,
    FSRPC_CMD_READ    = 0x0006u,
    FSRPC_CMD_WRITE   = 0x0007u,
    FSRPC_CMD_CLOSE   = 0x0008u,
    FSRPC_CMD_RENAME  = 0x0009u,
    FSRPC_CMD_REMOVE  = 0x000Au,
    FSRPC_CMD_MKDIR   = 0x000Bu,
    FSRPC_CMD_SETTIME = 0x000Cu,
    FSRPC_CMD_EVENT   = 0x00F0u
} FsrpcCommand;

typedef enum {
    FSRPC_OK              =  0,
    FSRPC_ERR_IO          = -1,
    FSRPC_ERR_NO_CARD     = -2,
    FSRPC_ERR_NOT_FOUND   = -3,
    FSRPC_ERR_EXISTS      = -4,
    FSRPC_ERR_NO_SPACE    = -5,
    FSRPC_ERR_READ_ONLY   = -6,
    FSRPC_ERR_INVALID_PATH= -7,
    FSRPC_ERR_BAD_HANDLE  = -8,
    FSRPC_ERR_SESSION     = -9,
    FSRPC_ERR_BUSY        = -10,
    FSRPC_ERR_CRC         = -11,
    FSRPC_ERR_TOO_LARGE   = -12
} FsrpcError;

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
} FreescopeLinkHeader;

uint32_t fsrpc_crc32(const void* data, size_t len);

/* Encode full frame (28-byte header + payload) into out_buf. Returns total bytes or 0 on error. */
size_t fsrpc_encode_frame(const FreescopeLinkHeader* hdr,
                          const uint8_t* payload, size_t payload_len,
                          uint8_t* out_buf, size_t out_cap);

/* Validate & decode frame header + verify header_crc and payload_crc. Returns FSRPC_OK or negative FsrpcError. */
int fsrpc_decode_frame(const uint8_t* frame_buf, size_t frame_len,
                       FreescopeLinkHeader* out_hdr,
                       const uint8_t** out_payload);

/* Encode/decode standard error payload (8 bytes: int32 err_code + uint32 retry_after_ms). */
size_t fsrpc_encode_error_payload(int32_t err_code, uint32_t retry_after_ms, uint8_t out[8]);
int fsrpc_decode_error_payload(const uint8_t* payload, size_t len,
                               int32_t* out_err_code, uint32_t* out_retry_after_ms);

#ifdef __cplusplus
}
#endif

#endif /* FREESCOPE_FSRPC_PROTO_H */
