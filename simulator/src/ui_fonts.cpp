#include "ui_theme.hpp"

#if defined(FREESCOPE_STATIC_BARLOW_FONT)
#include "barlow_font_data.h"
#else
#include "font_data.hpp"
#endif

#include <array>
#include <cstdint>

namespace freescope::ui {
namespace {

constexpr std::array<int, 4> kPixelSizes{17, 20, 24, 34};

struct FontSet {
#if defined(FREESCOPE_STATIC_BARLOW_FONT)
    struct StaticFont {
        lv_font_t font{};
        const FreescopeC4BakedFont* data = nullptr;
    };
    std::array<StaticFont, 4> regular{};
    std::array<StaticFont, 4> medium{};
#else
    std::array<lv_font_t*, 4> regular{};
    std::array<lv_font_t*, 4> medium{};
#endif
};

FontSet& fonts()
{
    static FontSet set;
    return set;
}

#if defined(FREESCOPE_STATIC_BARLOW_FONT)
bool bakedGlyphDescriptor(const lv_font_t* font, lv_font_glyph_dsc_t* descriptor,
                          std::uint32_t codepoint, std::uint32_t)
{
    const auto* baked = static_cast<const FontSet::StaticFont*>(font->user_data);
    if(baked == nullptr || baked->data == nullptr) {
        return false;
    }
    std::size_t first = 0;
    std::size_t last = baked->data->glyph_count;
    while(first < last) {
        const std::size_t middle = first + (last - first) / 2U;
        if(baked->data->glyphs[middle].codepoint < codepoint) {
            first = middle + 1U;
        }
        else {
            last = middle;
        }
    }
    if(first >= baked->data->glyph_count ||
       baked->data->glyphs[first].codepoint != codepoint) {
        return false;
    }
    const auto index = first;
    const auto& glyph = baked->data->glyphs[index];
    descriptor->resolved_font = font;
    descriptor->adv_w = (glyph.advance_8_4 + 8U) >> 4U;
    descriptor->box_w = glyph.width;
    descriptor->box_h = glyph.height;
    descriptor->ofs_x = glyph.offset_x;
    descriptor->ofs_y = glyph.offset_y;
    descriptor->stride = glyph.stride;
    descriptor->format = LV_FONT_GLYPH_FORMAT_A8;
    descriptor->is_placeholder = 0;
    descriptor->req_raw_bitmap = 1;
    descriptor->gid.index = static_cast<std::uint32_t>(index);
    descriptor->entry = nullptr;
    return true;
}

const void* bakedGlyphBitmap(lv_font_glyph_dsc_t* descriptor, lv_draw_buf_t*)
{
    const auto* baked = static_cast<const FontSet::StaticFont*>(descriptor->resolved_font->user_data);
    const auto& glyph = baked->data->glyphs[descriptor->gid.index];
    return baked->data->bitmap + glyph.bitmap_offset;
}

void installStaticFont(FontSet::StaticFont& output, const FreescopeC4BakedFont& data)
{
    output.data = &data;
    output.font = {};
    output.font.get_glyph_dsc = bakedGlyphDescriptor;
    output.font.get_glyph_bitmap = bakedGlyphBitmap;
    output.font.line_height = data.line_height;
    output.font.base_line = data.baseline;
    output.font.static_bitmap = 1;
    output.font.user_data = &output;
    output.font.fallback = LV_FONT_DEFAULT;
}
#else
lv_font_t* makeFont(EmbeddedFont face, int size)
{
    if(face.data == nullptr) {
        return nullptr;
    }
    auto* result = lv_tiny_ttf_create_data(face.data, face.size, size);
    if(result != nullptr) {
        /* Glyphs the Barlow face lacks come from LVGL's built-in font. */
        result->fallback = LV_FONT_DEFAULT;
    }
    return result;
}
#endif

#if !defined(FREESCOPE_STATIC_BARLOW_FONT)
const lv_font_t* fallbackFont(FontSize size)
{
    switch(size) {
        case FontSize::Tiny: return &lv_font_montserrat_14;
        case FontSize::Small: return &lv_font_montserrat_20;
        case FontSize::Body: return &lv_font_montserrat_24;
        case FontSize::Value: return &lv_font_montserrat_32;
    }
    return &lv_font_montserrat_20;
}
#endif

} // namespace

void initFonts()
{
    FontSet& set = fonts();
#if defined(FREESCOPE_STATIC_BARLOW_FONT)
    for(std::size_t i = 0; i < kPixelSizes.size(); ++i) {
        installStaticFont(set.regular[i], freescope_c4_barlow_regular[i]);
        installStaticFont(set.medium[i], freescope_c4_barlow_medium[i]);
    }
#else
    for(std::size_t i = 0; i < kPixelSizes.size(); ++i) {
        if(set.regular[i] != nullptr) lv_tiny_ttf_destroy(set.regular[i]);
        if(set.medium[i] != nullptr) lv_tiny_ttf_destroy(set.medium[i]);
        set.regular[i] = makeFont(barlowRegular, px(kPixelSizes[i]));
        set.medium[i] = makeFont(barlowMedium, px(kPixelSizes[i]));
    }
#endif
}

const lv_font_t* font(FontSize size, bool medium)
{
    const FontSet& set = fonts();
    const auto index = static_cast<std::size_t>(size);
#if defined(FREESCOPE_STATIC_BARLOW_FONT)
    const auto& selected = medium ? set.medium[index].font : set.regular[index].font;
    return &selected;
#else
    const auto* selected = medium ? set.medium[index] : set.regular[index];
    return selected != nullptr ? selected : fallbackFont(size);
#endif
}

} // namespace freescope::ui
