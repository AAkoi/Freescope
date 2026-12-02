#include "ch32_bridge.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

int main(void)
{
    static uint8_t ring_mem[512];
    Ch32Bridge br;
    uint8_t out_buf[256];
    size_t out_len = 0u;
    uint8_t f1[100], f2[100];
    size_t i;

    CHECK(ch32_crc32("123456789", 9u) == 0xCBF43926u);
    {
        uint32_t c = ch32_crc32_update(0u, "1234", 4u);
        c = ch32_crc32_update(c, "56789", 5u);
        CHECK(c == 0xCBF43926u);
    }

    /* FSDX header round-trip */
    {
        Ch32FsdxHeader tx, rx;
        uint8_t wire[CH32_FSDX_HDR_BYTES];
        memset(&tx, 0, sizeof(tx));
        tx.msg_type = CH32_FSDX_CHUNK;
        tx.flags = CH32_FSDX_FLAG_MORE | CH32_FSDX_FLAG_RESUMED;
        tx.transfer_id = 0x12345678u;
        tx.channel_mask = 0x010Fu;
        tx.offset_points = 5000000u;
        tx.count_points = 65536u;
        tx.payload_bytes = 131072u;
        tx.chunk_crc32 = 0xCAFEBABEu;
        CHECK(ch32_fsdx_encode_hdr(&tx, wire) == CH32_FSDX_HDR_BYTES);
        CHECK(ch32_fsdx_decode_hdr(wire, sizeof(wire), &rx) == 0);
        CHECK(rx.transfer_id == tx.transfer_id && rx.offset_points == 5000000u &&
              rx.count_points == 65536u && rx.chunk_crc32 == 0xCAFEBABEu &&
              rx.flags == tx.flags);
        wire[0] ^= 0xFFu;
        CHECK(ch32_fsdx_decode_hdr(wire, sizeof(wire), &rx) != 0);
    }

    /* Bridge init, hotplug, credit backpressure, wraparound & whole-frame overflow drop */
    CHECK(ch32_bridge_init(&br, ring_mem, sizeof(ring_mem), 2u) == 0);
    for (i = 0u; i < sizeof(f1); ++i) {
        f1[i] = (uint8_t)(i + 1u);
        f2[i] = (uint8_t)(0xA0u + (i & 0x3Fu));
    }

    /* Disconnected state rejects frames */
    CHECK(ch32_bridge_push_in_frame(&br, f1, sizeof(f1)) == -2);

    ch32_bridge_on_hotplug(&br, 1);
    CHECK(br.link_state == CH32_LINK_CONNECTED && br.credits == 2u);

    /* Push 4 frames of 100B (4*(4+100)=416 <= 512), 5th overflows cleanly */
    CHECK(ch32_bridge_push_in_frame(&br, f1, sizeof(f1)) == 0);
    CHECK(ch32_bridge_push_in_frame(&br, f2, sizeof(f2)) == 0);
    CHECK(ch32_bridge_push_in_frame(&br, f1, sizeof(f1)) == 0);
    CHECK(ch32_bridge_push_in_frame(&br, f2, sizeof(f2)) == 0);
    CHECK(ch32_bridge_push_in_frame(&br, f1, sizeof(f1)) == -4);
    CHECK(br.stats.fifo_overflows == 1u);

    /* Pop 2 frames -> exhausts 2 credits -> 3rd pop stalls with backpressure */
    CHECK(ch32_bridge_pop_in_frame(&br, out_buf, sizeof(out_buf), &out_len) == 1);
    CHECK(out_len == sizeof(f1) && memcmp(out_buf, f1, sizeof(f1)) == 0);
    CHECK(ch32_bridge_pop_in_frame(&br, out_buf, sizeof(out_buf), &out_len) == 1);
    CHECK(out_len == sizeof(f2) && memcmp(out_buf, f2, sizeof(f2)) == 0);
    CHECK(ch32_bridge_pop_in_frame(&br, out_buf, sizeof(out_buf), &out_len) == -5);
    CHECK(br.stats.backpressure_stalls == 1u);

    /* Grant credits + overflow-safe huge grant clamp + push more to exercise ring wraparound */
    ch32_bridge_grant_credits(&br, 0xFFFFFFFFu);
    CHECK(br.credits == 2u); /* saturated cleanly to max_credits without uint32 wrap! */
    CHECK(ch32_bridge_push_in_frame(&br, f1, sizeof(f1)) == 0); /* wraps around 512B buffer */
    CHECK(ch32_bridge_pop_in_frame(&br, out_buf, sizeof(out_buf), &out_len) == 1);
    CHECK(memcmp(out_buf, f1, sizeof(f1)) == 0);
    CHECK(ch32_bridge_pop_in_frame(&br, out_buf, sizeof(out_buf), &out_len) == 1);
    CHECK(memcmp(out_buf, f2, sizeof(f2)) == 0);
    ch32_bridge_grant_credits(&br, 1u);
    CHECK(ch32_bridge_pop_in_frame(&br, out_buf, sizeof(out_buf), &out_len) == 1);
    CHECK(memcmp(out_buf, f1, sizeof(f1)) == 0);
    CHECK(ch32_bridge_pop_in_frame(&br, out_buf, sizeof(out_buf), &out_len) == 0);

    /* Fault + hotplug disconnect/reconnect recovery */
    ch32_bridge_report_fault(&br);
    CHECK(br.link_state == CH32_LINK_FAULT && br.stats.link_faults == 1u);
    ch32_bridge_on_hotplug(&br, 0);
    CHECK(br.link_state == CH32_LINK_DISCONNECTED && br.stats.hotplug_resets == 1u);
    ch32_bridge_on_hotplug(&br, 1);
    CHECK(ch32_bridge_push_in_frame(&br, f2, sizeof(f2)) == 0);
    CHECK(ch32_bridge_pop_in_frame(&br, out_buf, sizeof(out_buf), &out_len) == 1);
    CHECK(memcmp(out_buf, f2, sizeof(f2)) == 0);

    printf("ch32_bridge_tests PASSED (frames=%llu, bytes=%llu, overflows=%u, stalls=%u, resets=%u).\n",
           (unsigned long long)br.stats.frames_forwarded,
           (unsigned long long)br.stats.bytes_forwarded,
           br.stats.fifo_overflows, br.stats.backpressure_stalls, br.stats.hotplug_resets);
    return 0;
}
