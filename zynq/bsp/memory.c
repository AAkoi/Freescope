#include <stddef.h>
#include <stdint.h>

void *memset(void *destination, int value, size_t size)
{
    unsigned char *bytes = (unsigned char *)destination;
    unsigned char byte = (unsigned char)value;
    while (size > 0u && (((uintptr_t)bytes & 3u) != 0u)) {
        *bytes++ = byte;
        --size;
    }
    if (size >= 4u) {
        uint32_t word = (uint32_t)byte | ((uint32_t)byte << 8) |
                        ((uint32_t)byte << 16) | ((uint32_t)byte << 24);
        uint32_t *words = (uint32_t *)bytes;
        while (size >= 16u) {
            words[0] = word;
            words[1] = word;
            words[2] = word;
            words[3] = word;
            words += 4;
            size -= 16u;
        }
        while (size >= 4u) {
            *words++ = word;
            size -= 4u;
        }
        bytes = (unsigned char *)words;
    }
    while (size > 0u) {
        *bytes++ = byte;
        --size;
    }
    return destination;
}

void *memcpy(void *destination, const void *source, size_t size)
{
    unsigned char *out = (unsigned char *)destination;
    const unsigned char *in = (const unsigned char *)source;
    if ((((uintptr_t)out ^ (uintptr_t)in) & 3u) == 0u) {
        while (size > 0u && (((uintptr_t)out & 3u) != 0u)) {
            *out++ = *in++;
            --size;
        }
        uint32_t *out32 = (uint32_t *)out;
        const uint32_t *in32 = (const uint32_t *)in;
        while (size >= 16u) {
            out32[0] = in32[0];
            out32[1] = in32[1];
            out32[2] = in32[2];
            out32[3] = in32[3];
            out32 += 4;
            in32 += 4;
            size -= 16u;
        }
        while (size >= 4u) {
            *out32++ = *in32++;
            size -= 4u;
        }
        out = (unsigned char *)out32;
        in = (const unsigned char *)in32;
    }
    while (size > 0u) {
        *out++ = *in++;
        --size;
    }
    return destination;
}

int memcmp(const void *left, const void *right, size_t size)
{
    const unsigned char *a = (const unsigned char *)left;
    const unsigned char *b = (const unsigned char *)right;
    for (size_t index = 0; index < size; ++index) {
        if (a[index] != b[index]) {
            return a[index] < b[index] ? -1 : 1;
        }
    }
    return 0;
}
