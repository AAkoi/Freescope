#pragma once

/* Immediate-mode drawing helpers used by the custom draw callbacks. */

#include <string_view>

#include "lvgl.h"
#include "ui_theme.hpp"

namespace freescope::ui {

/* Custom draw descriptors need their originating object for LVGL task events. */
inline lv_obj_t* measuredDrawObject = nullptr;

enum class Icon {
    Undo, Redo, Measure, Zoom, Annotate, AddSpectrum, Delete, AddCursor,
    Run, Stop, Preset, Gear, Chevron, Menu, Bell, Search, Help, Close,
    Vertical, Horizontal, Trigger, Acquisition, Cursor, Spectrum, Math,
    Settings, SaveRecall, Keyboard, Power,
};

void drawLine(lv_layer_t* layer, int x1, int y1, int x2, int y2, lv_color_t color,
              int width = 1, lv_opa_t opacity = LV_OPA_COVER, int dash = 0, int gap = 0);
void fillRect(lv_layer_t* layer, int x1, int y1, int x2, int y2, lv_color_t color,
              lv_opa_t opacity = LV_OPA_COVER);
void strokeRect(lv_layer_t* layer, int x1, int y1, int x2, int y2, lv_color_t color,
                int width = 1);
void fillTriangle(lv_layer_t* layer, int x1, int y1, int x2, int y2, int x3, int y3,
                  lv_color_t color);

/* Text is copied into the draw task, so temporaries are safe. */
void drawText(lv_layer_t* layer, std::string_view text, int x, int y, int width,
              const lv_font_t* font, lv_color_t color,
              lv_text_align_t align = LV_TEXT_ALIGN_LEFT);

/* Width in design units of a single-line string in the given font. */
int textWidth(std::string_view text, const lv_font_t* font);

/* Draws a 2 px line icon centred on (cx, cy), about 32 px square. */
void drawIcon(lv_layer_t* layer, Icon icon, int cx, int cy, lv_color_t color,
              double scale = 1.0);

} // namespace freescope::ui
