#include "ui_draw.hpp"

#include <algorithm>
#include <string>

namespace freescope::ui {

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

/* Replace U+2126 with U+03A9, which the UI face contains. */
static std::string normalizeText(std::string_view text)
{
    constexpr std::string_view ohmSign = "\xE2\x84\xA6";
    std::string out(text);
    std::size_t pos = 0;
    while((pos = out.find(ohmSign, pos)) != std::string::npos) {
        out.replace(pos, ohmSign.size(), "\xCE\xA9");
    }
    return out;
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
    const std::string normalized = normalizeText(text);
    dsc.text = normalized.c_str();
    dsc.text_local = 1;
    const int lines = 1 + static_cast<int>(std::count(normalized.begin(), normalized.end(), '\n'));
    const int left = px(x);
    const int top = px(y);
    lv_area_t area{left, top, std::max(left, px(x + width) - 1),
                   top + lv_font_get_line_height(font) * lines};
    lv_draw_label(layer, &dsc, &area);
}

int textWidth(std::string_view text, const lv_font_t* font)
{
    const std::string normalized = normalizeText(text);
    return unpx(lv_text_get_width(normalized.c_str(),
                                              static_cast<uint32_t>(normalized.size()),
                                              font, 0));
}

} // namespace freescope::ui
