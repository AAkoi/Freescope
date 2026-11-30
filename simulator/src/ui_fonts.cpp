#include "ui_theme.hpp"

#include "font_data.hpp"

#include <array>

namespace freescope::ui {
namespace {

constexpr std::array<int, 4> kPixelSizes{17, 20, 24, 34};

struct FontSet {
    std::array<lv_font_t*, 4> regular{};
    std::array<lv_font_t*, 4> medium{};
};

FontSet& fonts()
{
    static FontSet set;
    return set;
}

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

} // namespace

void initFonts()
{
    FontSet& set = fonts();
    for(std::size_t i = 0; i < kPixelSizes.size(); ++i) {
        if(set.regular[i] != nullptr) lv_tiny_ttf_destroy(set.regular[i]);
        if(set.medium[i] != nullptr) lv_tiny_ttf_destroy(set.medium[i]);
        set.regular[i] = makeFont(barlowRegular, px(kPixelSizes[i]));
        set.medium[i] = makeFont(barlowMedium, px(kPixelSizes[i]));
    }
}

const lv_font_t* font(FontSize size, bool medium)
{
    const FontSet& set = fonts();
    const auto index = static_cast<std::size_t>(size);
    const auto* selected = medium ? set.medium[index] : set.regular[index];
    return selected != nullptr ? selected : fallbackFont(size);
}

} // namespace freescope::ui
