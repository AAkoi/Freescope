#include "ui_theme.hpp"
#include "ui_cjk_font_data.hpp"

#if defined(FREESCOPE_STATIC_BARLOW_FONT)
#include "barlow_font_data.h"
#else
#include "font_data.hpp"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace freescope::ui {
namespace {

constexpr std::array<int, 4> kPixelSizes{17, 20, 24, 34};

struct StaticCjkFont {
    lv_font_t font{};
    const BakedCjkFont* data = nullptr;
};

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
    std::array<StaticCjkFont, 4> cjk{};
};

FontSet& fonts()
{
    static FontSet set;
    return set;
}

bool cjkGlyphDescriptor(const lv_font_t* font, lv_font_glyph_dsc_t* descriptor,
                        std::uint32_t codepoint, std::uint32_t)
{
    const auto* baked = static_cast<const StaticCjkFont*>(font->user_data);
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
    const auto& glyph = baked->data->glyphs[first];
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
    descriptor->gid.index = static_cast<std::uint32_t>(first);
    descriptor->entry = nullptr;
    return true;
}

const void* cjkGlyphBitmap(lv_font_glyph_dsc_t* descriptor, lv_draw_buf_t* drawBuf)
{
    const auto* baked = static_cast<const StaticCjkFont*>(descriptor->resolved_font->user_data);
    const auto& glyph = baked->data->glyphs[descriptor->gid.index];
    const std::uint8_t* src = baked->data->bitmap + glyph.bitmap_offset;
    if(descriptor->req_raw_bitmap || drawBuf == nullptr) {
        return src;
    }
    for(std::uint32_t row = 0; row < glyph.height; ++row) {
        std::memcpy(drawBuf->data + row * drawBuf->header.stride,
                    src + row * glyph.stride, glyph.width);
    }
    return drawBuf;
}

void installCjkFonts(FontSet& set)
{
    for(std::size_t i = 0; i < 4U; ++i) {
        auto& dst = set.cjk[i];
        dst.data = &kBakedCjkFonts[i];
        dst.font = {};
        dst.font.get_glyph_dsc = cjkGlyphDescriptor;
        dst.font.get_glyph_bitmap = cjkGlyphBitmap;
        dst.font.line_height = kBakedCjkFonts[i].line_height;
        dst.font.base_line = kBakedCjkFonts[i].baseline;
        dst.font.static_bitmap = 1;
        dst.font.user_data = &dst;
        dst.font.fallback = LV_FONT_DEFAULT;
    }
}

const lv_font_t* nearestCjkFallback(const FontSet& set, int pixelSize)
{
    std::size_t best = 0U;
    int bestDiff = std::abs(kBakedCjkSizes[0] - pixelSize);
    for(std::size_t i = 1U; i < 4U; ++i) {
        const int diff = std::abs(kBakedCjkSizes[i] - pixelSize);
        if(diff < bestDiff) {
            bestDiff = diff;
            best = i;
        }
    }
    return &set.cjk[best].font;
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

void installStaticFont(FontSet::StaticFont& output, const FreescopeC4BakedFont& data,
                       const lv_font_t* fallback)
{
    output.data = &data;
    output.font = {};
    output.font.get_glyph_dsc = bakedGlyphDescriptor;
    output.font.get_glyph_bitmap = bakedGlyphBitmap;
    output.font.line_height = data.line_height;
    output.font.base_line = data.baseline;
    output.font.static_bitmap = 1;
    output.font.user_data = &output;
    output.font.fallback = fallback;
}
#else
lv_font_t* makeFont(EmbeddedFont face, int size, const lv_font_t* fallback)
{
    if(face.data == nullptr) {
        return nullptr;
    }
    auto* result = lv_tiny_ttf_create_data(face.data, face.size, size);
    if(result != nullptr) {
        /* Glyphs the Barlow face lacks (including Chinese UI glyphs) fall back to static A8 CJK -> LVGL default. */
        result->fallback = fallback;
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
    installCjkFonts(set);
#if defined(FREESCOPE_STATIC_BARLOW_FONT)
    for(std::size_t i = 0; i < kPixelSizes.size(); ++i) {
        const lv_font_t* fb = nearestCjkFallback(set, kPixelSizes[i]);
        installStaticFont(set.regular[i], freescope_c4_barlow_regular[i], fb);
        installStaticFont(set.medium[i], freescope_c4_barlow_medium[i], fb);
    }
#else
    for(std::size_t i = 0; i < kPixelSizes.size(); ++i) {
        if(set.regular[i] != nullptr) lv_tiny_ttf_destroy(set.regular[i]);
        if(set.medium[i] != nullptr) lv_tiny_ttf_destroy(set.medium[i]);
        const int scaledPx = px(kPixelSizes[i]);
        const lv_font_t* fb = nearestCjkFallback(set, scaledPx);
        set.regular[i] = makeFont(barlowRegular, scaledPx, fb);
        set.medium[i] = makeFont(barlowMedium, scaledPx, fb);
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
