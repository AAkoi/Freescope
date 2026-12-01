#ifndef FREESCOPE_C4_BARLOW_FONT_DATA_H
#define FREESCOPE_C4_BARLOW_FONT_DATA_H

#include <stdint.h>

typedef struct {
    uint32_t codepoint;
    uint32_t bitmap_offset;
    uint16_t advance_8_4;
    uint8_t width;
    uint8_t height;
    uint8_t stride;
    int8_t offset_x;
    int8_t offset_y;
} FreescopeC4BakedGlyph;

typedef struct {
    const FreescopeC4BakedGlyph *glyphs;
    const uint8_t *bitmap;
    uint16_t glyph_count;
    uint8_t line_height;
    uint8_t baseline;
} FreescopeC4BakedFont;

extern const FreescopeC4BakedFont freescope_c4_barlow_regular[4];
extern const FreescopeC4BakedFont freescope_c4_barlow_medium[4];

#endif
