#pragma once

#include <cstddef>
#include <cstdint>

namespace freescope::ui {

struct BakedCjkGlyph {
    std::uint32_t codepoint;
    std::uint32_t bitmap_offset;
    std::uint16_t advance_8_4;
    std::uint8_t width;
    std::uint8_t height;
    std::uint8_t stride;
    std::int8_t offset_x;
    std::int8_t offset_y;
};

struct BakedCjkFont {
    const BakedCjkGlyph* glyphs;
    const std::uint8_t* bitmap;
    std::size_t glyph_count;
    std::uint8_t line_height;
    std::uint8_t baseline;
};

extern const BakedCjkFont kBakedCjkFonts[4];
inline constexpr int kBakedCjkSizes[4] = {14, 17, 20, 24};

} // namespace freescope::ui
