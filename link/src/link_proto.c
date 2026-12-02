#include "link_proto.h"

#include <string.h>

static void wr16(uint8_t* p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
}

static void wr32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
    p[2] = (uint8_t)((v >> 16u) & 0xFFu);
    p[3] = (uint8_t)((v >> 24u) & 0xFFu);
}

static uint16_t rd16(const uint8_t* p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8u));
}

static uint32_t rd32(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8u) |
           ((uint32_t)p[2] << 16u) | ((uint32_t)p[3] << 24u);
}

uint32_t fslink_crc32(const void* data, size_t len)
{
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    if (p == NULL) return 0u;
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

size_t fslink_encode(const FsLinkHeader* hdr, const uint8_t* payload, size_t payload_len,
                     uint8_t* out_buf, size_t out_cap)
{
    uint32_t hcrc;
    uint32_t pcrc;
    if (hdr == NULL || out_buf == NULL) return 0u;
    if (payload_len > FSLINK_MAX_PAYLOAD || (payload_len > 0u && payload == NULL)) return 0u;
    if (out_cap < FSLINK_HDR_BYTES + payload_len) return 0u;

    wr32(out_buf + 0u, FSLINK_MAGIC);
    out_buf[4u] = FSLINK_VERSION;
    out_buf[5u] = hdr->channel;
    wr16(out_buf + 6u, hdr->seq);
    wr16(out_buf + 8u, hdr->cmd);
    wr16(out_buf + 10u, hdr->flags);
    wr32(out_buf + 12u, hdr->session_id);
    wr32(out_buf + 16u, (uint32_t)payload_len);
    hcrc = fslink_crc32(out_buf, 20u);
    pcrc = (payload_len > 0u) ? fslink_crc32(payload, payload_len) : 0u;
    wr32(out_buf + 20u, hcrc);
    wr32(out_buf + 24u, pcrc);
    if (payload_len > 0u) {
        memcpy(out_buf + FSLINK_HDR_BYTES, payload, payload_len);
    }
    return FSLINK_HDR_BYTES + payload_len;
}

int fslink_decode(const uint8_t* frame_buf, size_t frame_len,
                  FsLinkHeader* out_hdr, const uint8_t** out_payload)
{
    uint32_t magic, plen, hcrc, pcrc;
    if (frame_buf == NULL || out_hdr == NULL || frame_len < FSLINK_HDR_BYTES) {
        return FSLINK_ERR_TRUNC;
    }
    magic = rd32(frame_buf + 0u);
    if (magic != FSLINK_MAGIC || frame_buf[4u] != FSLINK_VERSION) {
        return FSLINK_ERR_INVAL;
    }
    hcrc = rd32(frame_buf + 20u);
    if (fslink_crc32(frame_buf, 20u) != hcrc) {
        return FSLINK_ERR_CRC;
    }
    plen = rd32(frame_buf + 16u);
    if (plen > FSLINK_MAX_PAYLOAD) {
        return FSLINK_ERR_LARGE;
    }
    if (frame_len != FSLINK_HDR_BYTES + (size_t)plen) {
        return FSLINK_ERR_TRUNC;
    }
    pcrc = rd32(frame_buf + 24u);
    if (plen == 0u) {
        if (pcrc != 0u) return FSLINK_ERR_CRC;
    } else if (fslink_crc32(frame_buf + FSLINK_HDR_BYTES, (size_t)plen) != pcrc) {
        return FSLINK_ERR_CRC;
    }

    out_hdr->magic = magic;
    out_hdr->version = frame_buf[4u];
    out_hdr->channel = frame_buf[5u];
    out_hdr->seq = rd16(frame_buf + 6u);
    out_hdr->cmd = rd16(frame_buf + 8u);
    out_hdr->flags = rd16(frame_buf + 10u);
    out_hdr->session_id = rd32(frame_buf + 12u);
    out_hdr->payload_len = plen;
    out_hdr->header_crc = hcrc;
    out_hdr->payload_crc = pcrc;
    if (out_payload != NULL) {
        *out_payload = (plen > 0u) ? (frame_buf + FSLINK_HDR_BYTES) : NULL;
    }
    return FSLINK_OK;
}

static void stream_drop(FsLinkStreamRx* rx, size_t n, int count_resync)
{
    if (n == 0u) return;
    if (n >= rx->len) {
        if (count_resync) rx->resync_bytes_skipped += (uint32_t)rx->len;
        rx->len = 0u;
    } else {
        if (count_resync) rx->resync_bytes_skipped += (uint32_t)n;
        memmove(rx->buf, rx->buf + n, rx->len - n);
        rx->len -= n;
    }
}

/* Shift buffer until either buf[0..3] starts with the LE magic bytes 4B 4C 53 46
 * or fewer than 4 bytes remain (keeping any trailing partial magic prefix). */
static void stream_align_magic(FsLinkStreamRx* rx)
{
    static const uint8_t kMagic[4] = { 0x4Bu, 0x4Cu, 0x53u, 0x46u }; /* 0x46534C4B LE */
    size_t i;
    for (i = 0u; i < rx->len; ++i) {
        size_t rem = rx->len - i;
        if (rem >= 4u) {
            if (rx->buf[i] == kMagic[0] && rx->buf[i + 1u] == kMagic[1] &&
                rx->buf[i + 2u] == kMagic[2] && rx->buf[i + 3u] == kMagic[3]) {
                stream_drop(rx, i, 1);
                return;
            }
        } else {
            /* Keep partial prefix at end of buffer if it matches kMagic[0..rem-1] */
            size_t k;
            int match = 1;
            for (k = 0u; k < rem; ++k) {
                if (rx->buf[i + k] != kMagic[k]) {
                    match = 0;
                    break;
                }
            }
            if (match) {
                stream_drop(rx, i, 1);
                return;
            }
        }
    }
    stream_drop(rx, rx->len, 1);
}

int fslink_stream_init(FsLinkStreamRx* rx, uint8_t* scratch_buf, size_t scratch_cap)
{
    if (rx == NULL || scratch_buf == NULL || scratch_cap < FSLINK_HDR_BYTES) {
        return FSLINK_ERR_INVAL;
    }
    memset(rx, 0, sizeof(*rx));
    rx->buf = scratch_buf;
    rx->cap = scratch_cap;
    return FSLINK_OK;
}

void fslink_stream_reset(FsLinkStreamRx* rx)
{
    if (rx == NULL) return;
    rx->len = 0u;
}

int fslink_stream_feed(FsLinkStreamRx* rx,
                       const uint8_t* data, size_t data_len,
                       size_t* out_consumed,
                       uint8_t* out_frame, size_t out_frame_cap, size_t* out_frame_len,
                       FsLinkHeader* out_hdr)
{
    size_t consumed = 0u;
    if (rx == NULL || rx->buf == NULL || out_frame == NULL || out_frame_len == NULL || out_hdr == NULL) {
        return FSLINK_ERR_INVAL;
    }
    if (data_len > 0u && data == NULL) {
        return FSLINK_ERR_INVAL;
    }
    *out_frame_len = 0u;
    if (out_consumed != NULL) *out_consumed = 0u;

    for (;;) {
        /* Top up scratch buffer with incoming bytes if space allows */
        if (consumed < data_len && rx->len < rx->cap) {
            size_t avail = rx->cap - rx->len;
            size_t take = data_len - consumed;
            if (take > avail) take = avail;
            memcpy(rx->buf + rx->len, data + consumed, take);
            rx->len += take;
            consumed += take;
        }

        /* Try to parse frames out of current buffer */
        for (;;) {
            uint32_t plen;
            size_t total_len;
            FsLinkHeader hdr;
            int rc;

            stream_align_magic(rx);
            if (rx->len < FSLINK_HDR_BYTES) {
                break; /* need more bytes */
            }
            if (rx->buf[4u] != FSLINK_VERSION) {
                stream_drop(rx, 1u, 1);
                continue;
            }
            if (fslink_crc32(rx->buf, 20u) != rd32(rx->buf + 20u)) {
                ++rx->hdr_crc_errors;
                stream_drop(rx, 1u, 1); /* slide past false magic or corrupted header */
                continue;
            }
            plen = rd32(rx->buf + 16u);
            if (plen > FSLINK_MAX_PAYLOAD || (size_t)plen > rx->cap - FSLINK_HDR_BYTES) {
                ++rx->hdr_crc_errors;
                stream_drop(rx, 1u, 1);
                continue;
            }
            total_len = FSLINK_HDR_BYTES + (size_t)plen;
            if (rx->len < total_len) {
                /* Guard against a truncated frame whose valid header declared a large payload,
                 * followed immediately by a complete valid frame in rx->buf[1..rx->len):
                 * scan ahead for an embedded complete valid frame so we never stall! */
                size_t probe;
                int found_embedded = 0;
                for (probe = 1u; probe + FSLINK_HDR_BYTES <= rx->len; ++probe) {
                    if (rx->buf[probe] == 0x4Bu && rx->buf[probe + 1u] == 0x4Cu &&
                        rx->buf[probe + 2u] == 0x53u && rx->buf[probe + 3u] == 0x46u &&
                        rx->buf[probe + 4u] == FSLINK_VERSION &&
                        fslink_crc32(rx->buf + probe, 20u) == rd32(rx->buf + probe + 20u)) {
                        uint32_t eplen = rd32(rx->buf + probe + 16u);
                        if (eplen <= FSLINK_MAX_PAYLOAD &&
                            probe + FSLINK_HDR_BYTES + (size_t)eplen <= rx->len) {
                            FsLinkHeader ehdr;
                            if (fslink_decode(rx->buf + probe, FSLINK_HDR_BYTES + (size_t)eplen, &ehdr, NULL) == FSLINK_OK) {
                                stream_drop(rx, probe, 1);
                                found_embedded = 1;
                                break;
                            }
                        }
                    }
                }
                if (found_embedded) {
                    continue;
                }
                break; /* genuinely waiting for more payload bytes */
            }
            rc = fslink_decode(rx->buf, total_len, &hdr, NULL);
            if (rc != FSLINK_OK) {
                ++rx->payload_crc_errors;
                /* Payload corrupt or truncated by a subsequent valid frame embedded inside:
                 * slide past the leading magic byte so any embedded next frame is found! */
                stream_drop(rx, 1u, 1);
                continue;
            }
            if (total_len > out_frame_cap) {
                stream_drop(rx, total_len, 1);
                if (out_consumed != NULL) *out_consumed = consumed;
                return FSLINK_ERR_LARGE;
            }
            memcpy(out_frame, rx->buf, total_len);
            stream_drop(rx, total_len, 0);
            *out_frame_len = total_len;
            *out_hdr = hdr;
            ++rx->frames_ok;
            if (out_consumed != NULL) *out_consumed = consumed;
            return 1;
        }

        if (consumed >= data_len) {
            break;
        }
        /* Buffer full without a valid frame: drop 1 byte to guarantee forward progress */
        if (rx->len >= rx->cap) {
            stream_drop(rx, 1u, 1);
        }
    }

    if (out_consumed != NULL) *out_consumed = consumed;
    return 0;
}
