#include "ch32_bridge.h"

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

uint32_t ch32_crc32_update(uint32_t running_crc, const void* data, size_t len)
{
    /* Compile-time immutable IEEE 802.3 CRC32 lookup table (.rodata, 100% thread-safe). */
    static const uint32_t kTable[256] = {
        0x00000000u, 0x77073096u, 0xEE0E612Cu, 0x990951BAu, 0x076DC419u, 0x706AF48Fu, 0xE963A535u, 0x9E6495A3u,
        0x0EDB8832u, 0x79DCB8A4u, 0xE0D5E91Eu, 0x97D2D988u, 0x09B64C2Bu, 0x7EB17CBDu, 0xE7B82D07u, 0x90BF1D91u,
        0x1DB71064u, 0x6AB020F2u, 0xF3B97148u, 0x84BE41DEu, 0x1ADAD47Du, 0x6DDDE4EBu, 0xF4D4B551u, 0x83D385C7u,
        0x136C9856u, 0x646BA8C0u, 0xFD62F97Au, 0x8A65C9ECu, 0x14015C4Fu, 0x63066CD9u, 0xFA0F3D63u, 0x8D080DF5u,
        0x3B6E20C8u, 0x4C69105Eu, 0xD56041E4u, 0xA2677172u, 0x3C03E4D1u, 0x4B04D447u, 0xD20D85FDu, 0xA50AB56Bu,
        0x35B5A8FAu, 0x42B2986Cu, 0xDBBBC9D6u, 0xACBCF940u, 0x32D86CE3u, 0x45DF5C75u, 0xDCD60DCFu, 0xABD13D59u,
        0x26D930ACu, 0x51DE003Au, 0xC8D75180u, 0xBFD06116u, 0x21B4F4B5u, 0x56B3C423u, 0xCFBA9599u, 0xB8BDA50Fu,
        0x2802B89Eu, 0x5F058808u, 0xC60CD9B2u, 0xB10BE924u, 0x2F6F7C87u, 0x58684C11u, 0xC1611DABu, 0xB6662D3Du,
        0x76DC4190u, 0x01DB7106u, 0x98D220BCu, 0xEFD5102Au, 0x71B18589u, 0x06B6B51Fu, 0x9FBFE4A5u, 0xE8B8D433u,
        0x7807C9A2u, 0x0F00F934u, 0x9609A88Eu, 0xE10E9818u, 0x7F6A0DBBu, 0x086D3D2Du, 0x91646C97u, 0xE6635C01u,
        0x6B6B51F4u, 0x1C6C6162u, 0x856530D8u, 0xF262004Eu, 0x6C0695EDu, 0x1B01A57Bu, 0x8208F4C1u, 0xF50FC457u,
        0x65B0D9C6u, 0x12B7E950u, 0x8BBEB8EAu, 0xFCB9887Cu, 0x62DD1DDFu, 0x15DA2D49u, 0x8CD37CF3u, 0xFBD44C65u,
        0x4DB26158u, 0x3AB551CEu, 0xA3BC0074u, 0xD4BB30E2u, 0x4ADFA541u, 0x3DD895D7u, 0xA4D1C46Du, 0xD3D6F4FBu,
        0x4369E96Au, 0x346ED9FCu, 0xAD678846u, 0xDA60B8D0u, 0x44042D73u, 0x33031DE5u, 0xAA0A4C5Fu, 0xDD0D7CC9u,
        0x5005713Cu, 0x270241AAu, 0xBE0B1010u, 0xC90C2086u, 0x5768B525u, 0x206F85B3u, 0xB966D409u, 0xCE61E49Fu,
        0x5EDEF90Eu, 0x29D9C998u, 0xB0D09822u, 0xC7D7A8B4u, 0x59B33D17u, 0x2EB40D81u, 0xB7BD5C3Bu, 0xC0BA6CADu,
        0xEDB88320u, 0x9ABFB3B6u, 0x03B6E20Cu, 0x74B1D29Au, 0xEAD54739u, 0x9DD277AFu, 0x04DB2615u, 0x73DC1683u,
        0xE3630B12u, 0x94643B84u, 0x0D6D6A3Eu, 0x7A6A5AA8u, 0xE40ECF0Bu, 0x9309FF9Du, 0x0A00AE27u, 0x7D079EB1u,
        0xF00F9344u, 0x8708A3D2u, 0x1E01F268u, 0x6906C2FEu, 0xF762575Du, 0x806567CBu, 0x196C3671u, 0x6E6B06E7u,
        0xFED41B76u, 0x89D32BE0u, 0x10DA7A5Au, 0x67DD4ACCu, 0xF9B9DF6Fu, 0x8EBEEFF9u, 0x17B7BE43u, 0x60B08ED5u,
        0xD6D6A3E8u, 0xA1D1937Eu, 0x38D8C2C4u, 0x4FDFF252u, 0xD1BB67F1u, 0xA6BC5767u, 0x3FB506DDu, 0x48B2364Bu,
        0xD80D2BDAu, 0xAF0A1B4Cu, 0x36034AF6u, 0x41047A60u, 0xDF60EFC3u, 0xA867DF55u, 0x316E8EEFu, 0x4669BE79u,
        0xCB61B38Cu, 0xBC66831Au, 0x256FD2A0u, 0x5268E236u, 0xCC0C7795u, 0xBB0B4703u, 0x220216B9u, 0x5505262Fu,
        0xC5BA3BBEu, 0xB2BD0B28u, 0x2BB45A92u, 0x5CB36A04u, 0xC2D7FFA7u, 0xB5D0CF31u, 0x2CD99E8Bu, 0x5BDEAE1Du,
        0x9B64C2B0u, 0xEC63F226u, 0x756AA39Cu, 0x026D930Au, 0x9C0906A9u, 0xEB0E363Fu, 0x72076785u, 0x05005713u,
        0x95BF4A82u, 0xE2B87A14u, 0x7BB12BAEu, 0x0CB61B38u, 0x92D28E9Bu, 0xE5D5BE0Du, 0x7CDCEFB7u, 0x0BDBDF21u,
        0x86D3D2D4u, 0xF1D4E242u, 0x68DDB3F8u, 0x1FDA836Eu, 0x81BE16CDu, 0xF6B9265Bu, 0x6FB077E1u, 0x18B74777u,
        0x88085AE6u, 0xFF0F6A70u, 0x66063BCAu, 0x11010B5Cu, 0x8F659EFFu, 0xF862AE69u, 0x616BFFD3u, 0x166CCF45u,
        0xA00AE278u, 0xD70DD2EEu, 0x4E048354u, 0x3903B3C2u, 0xA7672661u, 0xD06016F7u, 0x4969474Du, 0x3E6E77DBu,
        0xAED16A4Au, 0xD9D65ADCu, 0x40DF0B66u, 0x37D83BF0u, 0xA9BCAE53u, 0xDEBB9EC5u, 0x47B2CF7Fu, 0x30B5FFE9u,
        0xBDBDF21Cu, 0xCABAC28Au, 0x53B39330u, 0x24B4A3A6u, 0xBAD03605u, 0xCDD70693u, 0x54DE5729u, 0x23D967BFu,
        0xB3667A2Eu, 0xC4614AB8u, 0x5D681B02u, 0x2A6F2B94u, 0xB40BBE37u, 0xC30C8EA1u, 0x5A05DF1Bu, 0x2D02EF8Du
    };
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = running_crc ^ 0xFFFFFFFFu;
    size_t i;

    if (p == NULL) return running_crc;
    for (i = 0u; i < len; ++i) {
        crc = kTable[(crc ^ (uint32_t)p[i]) & 0xFFu] ^ (crc >> 8u);
    }
    return crc ^ 0xFFFFFFFFu;
}

uint32_t ch32_crc32(const void* data, size_t len)
{
    return ch32_crc32_update(0u, data, len);
}

size_t ch32_fsdx_encode_hdr(const Ch32FsdxHeader* hdr, uint8_t out[CH32_FSDX_HDR_BYTES])
{
    if (hdr == NULL || out == NULL) return 0u;
    wr32(out + 0u, CH32_FSDX_MAGIC);
    out[4u] = CH32_FSDX_VERSION;
    out[5u] = hdr->msg_type;
    wr16(out + 6u, hdr->flags);
    wr32(out + 8u, hdr->transfer_id);
    wr32(out + 12u, hdr->channel_mask);
    wr32(out + 16u, hdr->offset_points);
    wr32(out + 20u, hdr->count_points);
    wr32(out + 24u, hdr->payload_bytes);
    wr32(out + 28u, hdr->chunk_crc32);
    return CH32_FSDX_HDR_BYTES;
}

int ch32_fsdx_decode_hdr(const uint8_t* in, size_t len, Ch32FsdxHeader* out_hdr)
{
    uint32_t magic;
    if (in == NULL || out_hdr == NULL || len < CH32_FSDX_HDR_BYTES) return -1;
    magic = rd32(in + 0u);
    if (magic != CH32_FSDX_MAGIC || in[4u] != CH32_FSDX_VERSION) return -1;
    out_hdr->magic = magic;
    out_hdr->version = in[4u];
    out_hdr->msg_type = in[5u];
    out_hdr->flags = rd16(in + 6u);
    out_hdr->transfer_id = rd32(in + 8u);
    out_hdr->channel_mask = rd32(in + 12u);
    out_hdr->offset_points = rd32(in + 16u);
    out_hdr->count_points = rd32(in + 20u);
    out_hdr->payload_bytes = rd32(in + 24u);
    out_hdr->chunk_crc32 = rd32(in + 28u);
    return 0;
}

static void ring_write_bytes(Ch32Bridge* br, const uint8_t* src, size_t len)
{
    size_t first = br->ring_cap - br->head;
    if (first >= len) {
        memcpy(br->ring + br->head, src, len);
        br->head = (br->head + len) % br->ring_cap;
    } else {
        memcpy(br->ring + br->head, src, first);
        memcpy(br->ring, src + first, len - first);
        br->head = len - first;
    }
    br->used += len;
}

static void ring_read_bytes(Ch32Bridge* br, uint8_t* dst, size_t len)
{
    size_t first = br->ring_cap - br->tail;
    if (first >= len) {
        if (dst != NULL) memcpy(dst, br->ring + br->tail, len);
        br->tail = (br->tail + len) % br->ring_cap;
    } else {
        if (dst != NULL) {
            memcpy(dst, br->ring + br->tail, first);
            memcpy(dst + first, br->ring, len - first);
        }
        br->tail = len - first;
    }
    br->used -= len;
}

int ch32_bridge_init(Ch32Bridge* br, uint8_t* ring_buf, size_t ring_cap, uint32_t initial_credits)
{
    if (br == NULL || ring_buf == NULL || ring_cap < 64u) return -1;
    memset(br, 0, sizeof(*br));
    br->ring = ring_buf;
    br->ring_cap = ring_cap;
    br->credits = initial_credits;
    br->max_credits = (initial_credits > 0u) ? initial_credits : 16u;
    br->link_state = CH32_LINK_DISCONNECTED;
    return 0;
}

void ch32_bridge_on_hotplug(Ch32Bridge* br, int connected)
{
    if (br == NULL) return;
    br->head = 0u;
    br->tail = 0u;
    br->used = 0u;
    if (connected) {
        br->link_state = CH32_LINK_CONNECTED;
        br->credits = br->max_credits;
    } else {
        br->link_state = CH32_LINK_DISCONNECTED;
        ++br->stats.hotplug_resets;
    }
}

void ch32_bridge_report_fault(Ch32Bridge* br)
{
    if (br == NULL) return;
    br->link_state = CH32_LINK_FAULT;
    ++br->stats.link_faults;
}

void ch32_bridge_grant_credits(Ch32Bridge* br, uint32_t credits)
{
    if (br == NULL) return;
    if (br->credits >= br->max_credits || credits >= (br->max_credits - br->credits)) {
        br->credits = br->max_credits;
    } else {
        br->credits += credits;
    }
}

int ch32_bridge_push_in_frame(Ch32Bridge* br, const uint8_t* frame, size_t len)
{
    uint8_t len_hdr[4];
    size_t needed;
    if (br == NULL || frame == NULL || len == 0u || len > 0x7FFFFFFFu) return -1;
    if (br->link_state != CH32_LINK_CONNECTED) return -2;
    needed = 4u + len;
    if (needed > br->ring_cap) return -3;
    if (br->ring_cap - br->used < needed) {
        ++br->stats.fifo_overflows;
        return -4; /* Whole-frame drop on FIFO overflow: zero torn frames */
    }
    wr32(len_hdr, (uint32_t)len);
    ring_write_bytes(br, len_hdr, 4u);
    ring_write_bytes(br, frame, len);
    return 0;
}

int ch32_bridge_pop_in_frame(Ch32Bridge* br, uint8_t* out_buf, size_t out_cap, size_t* out_len)
{
    uint8_t len_hdr[4];
    uint32_t flen;
    if (br == NULL || out_buf == NULL || out_len == NULL) return -1;
    *out_len = 0u;
    if (br->link_state != CH32_LINK_CONNECTED) return -2;
    if (br->used < 4u) return 0; /* empty */
    if (br->credits == 0u) {
        ++br->stats.backpressure_stalls;
        return -5; /* credit backpressure */
    }
    /* Peek frame length by reading into len_hdr; if caller buffer too small, drop frame cleanly */
    ring_read_bytes(br, len_hdr, 4u);
    flen = rd32(len_hdr);
    if ((size_t)flen > br->used) {
        /* Corrupt ring invariant guard */
        br->head = br->tail = br->used = 0u;
        ++br->stats.link_faults;
        return -6;
    }
    if ((size_t)flen > out_cap) {
        ring_read_bytes(br, NULL, (size_t)flen);
        return -3;
    }
    ring_read_bytes(br, out_buf, (size_t)flen);
    --br->credits;
    *out_len = (size_t)flen;
    ++br->stats.frames_forwarded;
    br->stats.bytes_forwarded += (uint64_t)flen;
    return 1;
}
