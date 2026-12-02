#include "fsrpc_proto.h"

#include <string.h>

static void put_le16(uint8_t* p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
}

static void put_le32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
    p[2] = (uint8_t)((v >> 16u) & 0xFFu);
    p[3] = (uint8_t)((v >> 24u) & 0xFFu);
}

static uint16_t get_le16(const uint8_t* p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8u));
}

static uint32_t get_le32(const uint8_t* p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8u) |
           ((uint32_t)p[2] << 16u) |
           ((uint32_t)p[3] << 24u);
}

uint32_t fsrpc_crc32(const void* data, size_t len)
{
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    if (p == NULL) {
        return 0u;
    }
    for (i = 0u; i < len; ++i) {
        unsigned b;
        crc ^= (uint32_t)p[i];
        for (b = 0u; b < 8u; ++b) {
            uint32_t mask = 0u - (crc & 1u);
            crc = (crc >> 1u) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

size_t fsrpc_encode_frame(const FreescopeLinkHeader* hdr,
                          const uint8_t* payload, size_t payload_len,
                          uint8_t* out_buf, size_t out_cap)
{
    uint32_t hcrc;
    uint32_t pcrc;
    if (hdr == NULL || out_buf == NULL) {
        return 0u;
    }
    if (payload_len > FREESCOPE_FSRPC_MAX_PAYLOAD || (payload_len > 0u && payload == NULL)) {
        return 0u;
    }
    if (out_cap < FREESCOPE_LINK_HDR_BYTES + payload_len) {
        return 0u;
    }

    put_le32(out_buf + 0u, FREESCOPE_LINK_MAGIC);
    out_buf[4u] = FREESCOPE_LINK_VERSION;
    out_buf[5u] = hdr->channel;
    put_le16(out_buf + 6u, hdr->seq);
    put_le16(out_buf + 8u, hdr->cmd);
    put_le16(out_buf + 10u, hdr->flags);
    put_le32(out_buf + 12u, hdr->session_id);
    put_le32(out_buf + 16u, (uint32_t)payload_len);
    hcrc = fsrpc_crc32(out_buf, 20u);
    pcrc = (payload_len > 0u) ? fsrpc_crc32(payload, payload_len) : 0u;
    put_le32(out_buf + 20u, hcrc);
    put_le32(out_buf + 24u, pcrc);
    if (payload_len > 0u) {
        memcpy(out_buf + FREESCOPE_LINK_HDR_BYTES, payload, payload_len);
    }
    return FREESCOPE_LINK_HDR_BYTES + payload_len;
}

int fsrpc_decode_frame(const uint8_t* frame_buf, size_t frame_len,
                       FreescopeLinkHeader* out_hdr,
                       const uint8_t** out_payload)
{
    uint32_t magic;
    uint32_t plen;
    uint32_t hcrc;
    uint32_t pcrc;
    if (frame_buf == NULL || out_hdr == NULL || frame_len < FREESCOPE_LINK_HDR_BYTES) {
        return FSRPC_ERR_IO;
    }
    magic = get_le32(frame_buf + 0u);
    if (magic != FREESCOPE_LINK_MAGIC || frame_buf[4u] != FREESCOPE_LINK_VERSION) {
        return FSRPC_ERR_IO;
    }
    hcrc = get_le32(frame_buf + 20u);
    if (fsrpc_crc32(frame_buf, 20u) != hcrc) {
        return FSRPC_ERR_CRC;
    }
    plen = get_le32(frame_buf + 16u);
    if (plen > FREESCOPE_FSRPC_MAX_PAYLOAD) {
        return FSRPC_ERR_TOO_LARGE;
    }
    if (frame_len != FREESCOPE_LINK_HDR_BYTES + (size_t)plen) {
        return FSRPC_ERR_IO;
    }
    pcrc = get_le32(frame_buf + 24u);
    if (plen == 0u) {
        if (pcrc != 0u) {
            return FSRPC_ERR_CRC;
        }
    } else if (fsrpc_crc32(frame_buf + FREESCOPE_LINK_HDR_BYTES, (size_t)plen) != pcrc) {
        return FSRPC_ERR_CRC;
    }

    out_hdr->magic = magic;
    out_hdr->version = frame_buf[4u];
    out_hdr->channel = frame_buf[5u];
    out_hdr->seq = get_le16(frame_buf + 6u);
    out_hdr->cmd = get_le16(frame_buf + 8u);
    out_hdr->flags = get_le16(frame_buf + 10u);
    out_hdr->session_id = get_le32(frame_buf + 12u);
    out_hdr->payload_len = plen;
    out_hdr->header_crc = hcrc;
    out_hdr->payload_crc = pcrc;
    if (out_payload != NULL) {
        *out_payload = (plen > 0u) ? (frame_buf + FREESCOPE_LINK_HDR_BYTES) : NULL;
    }
    return FSRPC_OK;
}

size_t fsrpc_encode_error_payload(int32_t err_code, uint32_t retry_after_ms, uint8_t out[8])
{
    if (out == NULL) {
        return 0u;
    }
    put_le32(out + 0u, (uint32_t)err_code);
    put_le32(out + 4u, retry_after_ms);
    return 8u;
}

int fsrpc_decode_error_payload(const uint8_t* payload, size_t len,
                               int32_t* out_err_code, uint32_t* out_retry_after_ms)
{
    if (payload == NULL || len < 8u) {
        return FSRPC_ERR_IO;
    }
    if (out_err_code != NULL) {
        *out_err_code = (int32_t)get_le32(payload + 0u);
    }
    if (out_retry_after_ms != NULL) {
        *out_retry_after_ms = get_le32(payload + 4u);
    }
    return FSRPC_OK;
}
