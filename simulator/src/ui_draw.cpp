#include "ui_draw.hpp"

#include <algorithm>
#include <array>
#include <cstdint>

namespace freescope::ui {
namespace {

constexpr std::string_view kOhmSign = "\xE2\x84\xA6";
constexpr std::string_view kOmega = "\xCE\xA9";

void normalizedLabelText(std::string_view text, std::array<char, 512>& storage,
                         const char*& output, std::size_t& output_length)
{
    output = text.data();
    output_length = text.size();
    if(text.find(kOhmSign) == std::string_view::npos || text.size() > storage.size()) {
        return;
    }
    std::size_t input = 0;
    output_length = 0;
    while(input < text.size()) {
        if(text.substr(input, kOhmSign.size()) == kOhmSign) {
            storage[output_length++] = kOmega[0];
            storage[output_length++] = kOmega[1];
            input += kOhmSign.size();
        }
        else {
            storage[output_length++] = text[input++];
        }
    }
    output = storage.data();
}

} // namespace

void drawLine(lv_layer_t* layer, int x1, int y1, int x2, int y2, lv_color_t color,
              int width, lv_opa_t opacity, int dash, int gap)
{
    lv_draw_line_dsc_t dsc;
    lv_draw_line_dsc_init(&dsc);
    dsc.base.obj = measuredDrawObject;
    dsc.p1.x = px(x1);
    dsc.p1.y = px(y1);
    dsc.p2.x = px(x2);
    dsc.p2.y = px(y2);
    dsc.color = color;
    dsc.width = scale.stroke(width);
    dsc.opa = opacity;
    dsc.dash_width = dash > 0 ? scale.stroke(dash) : 0;
    dsc.dash_gap = gap > 0 ? std::max(2, px(gap)) : 0;
    lv_draw_line(layer, &dsc);
}

void fillRect(lv_layer_t* layer, int x1, int y1, int x2, int y2, lv_color_t color,
              lv_opa_t opacity)
{
    const lv_area_t area = pixelArea(x1, y1, x2, y2);
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.base.obj = measuredDrawObject;
    dsc.bg_color = color;
    dsc.bg_opa = opacity;
    dsc.border_width = 0;
    dsc.radius = 0;
    lv_draw_rect(layer, &dsc, &area);
}

void strokeRect(lv_layer_t* layer, int x1, int y1, int x2, int y2, lv_color_t color,
                int width)
{
    const lv_area_t area = pixelArea(x1, y1, x2, y2);
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.base.obj = measuredDrawObject;
    dsc.bg_opa = LV_OPA_TRANSP;
    dsc.border_color = color;
    dsc.border_width = scale.stroke(width);
    dsc.border_opa = LV_OPA_COVER;
    dsc.radius = 0;
    lv_draw_rect(layer, &dsc, &area);
}

void fillTriangle(lv_layer_t* layer, int x1, int y1, int x2, int y2, int x3, int y3,
                  lv_color_t color)
{
    lv_draw_triangle_dsc_t dsc;
    lv_draw_triangle_dsc_init(&dsc);
    dsc.base.obj = measuredDrawObject;
    dsc.p[0].x = px(x1);
    dsc.p[0].y = px(y1);
    dsc.p[1].x = px(x2);
    dsc.p[1].y = px(y2);
    dsc.p[2].x = px(x3);
    dsc.p[2].y = px(y3);
    dsc.color = color;
    dsc.opa = LV_OPA_COVER;
    lv_draw_triangle(layer, &dsc);
}

void drawText(lv_layer_t* layer, std::string_view text, int x, int y, int width,
              const lv_font_t* font, lv_color_t color, lv_text_align_t align)
{
    if(text.empty()) {
        return;
    }
    lv_draw_label_dsc_t dsc;
    lv_draw_label_dsc_init(&dsc);
    dsc.base.obj = measuredDrawObject;
    dsc.font = font;
    dsc.color = color;
    dsc.align = align;
    dsc.opa = LV_OPA_COVER;
    std::array<char, 512> normalized{};
    const char* label_text = nullptr;
    std::size_t label_length = 0;
    normalizedLabelText(text, normalized, label_text, label_length);
    dsc.text = label_text;
    dsc.text_length = static_cast<std::uint32_t>(label_length);
    dsc.text_local = 1;
    const int lines = 1 + static_cast<int>(std::count(text.begin(), text.end(), '\n'));
    const int left = px(x);
    const int top = px(y);
    lv_area_t area{left, top, std::max(left, px(x + width) - 1),
                   top + lv_font_get_line_height(font) * lines};
    lv_draw_label(layer, &dsc, &area);
}

int textWidth(std::string_view text, const lv_font_t* font)
{
    std::array<char, 512> normalized{};
    const char* label_text = nullptr;
    std::size_t label_length = 0;
    normalizedLabelText(text, normalized, label_text, label_length);
    return unpx(lv_text_get_width(label_text, static_cast<uint32_t>(label_length), font, 0));
}

} // namespace freescope::ui
