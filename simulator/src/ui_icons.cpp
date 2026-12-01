#include "ui_icons.hpp"

namespace freescope::ui {

void drawIcon(lv_layer_t* layer, Icon icon, int cx, int cy, lv_color_t color, double icon_scale)
{
    const Pen pen{layer, cx, cy, color, icon_scale, icon_scale < 0.9 ? 2 : 3};
    switch(icon) {
        case Icon::Undo:
            pen.poly({{12, 10}, {12, 2}, {7, -4}, {-2, -6}, {-9, -6}});
            pen.poly({{-3, -13}, {-11, -6}, {-3, 1}});
            break;
        case Icon::Redo:
            pen.poly({{-12, 10}, {-12, 2}, {-7, -4}, {2, -6}, {9, -6}});
            pen.poly({{3, -13}, {11, -6}, {3, 1}});
            break;
        case Icon::Measure:
            pen.poly({{-13, 7}, {7, -13}, {13, -7}, {-7, 13}}, true);
            for(int i = 1; i <= 4; ++i) {
                const double t = i * 0.2;
                pen.line(-13 + 20 * t, 7 - 20 * t, -13 + 20 * t + 4, 7 - 20 * t + 4);
            }
            break;
        case Icon::Zoom:
            pen.circle(-3, -3, 9);
            pen.line(4, 4, 13, 13, 4);
            pen.line(-7, -3, 1, -3);
            pen.line(-3, -7, -3, 1);
            break;
        case Icon::Annotate:
            pen.line(-7, 7, 8, -8, 7);
            pen.triangle(-13, 13, -10, 4, -4, 10);
            break;
        case Icon::AddSpectrum:
            for(int i = 0; i < 5; ++i) {
                const double heights[5] = {6, 13, 20, 11, 6};
                pen.line(-12 + i * 6, 12, -12 + i * 6, 12 - heights[i], 4);
            }
            break;
        case Icon::Delete:
            pen.line(-11, -8, 11, -8);
            pen.poly({{-4, -8}, {-4, -12}, {4, -12}, {4, -8}});
            pen.poly({{-8, -6}, {-7, 12}, {7, 12}, {8, -6}});
            pen.line(-3, -2, -3, 8);
            pen.line(3, -2, 3, 8);
            break;
        case Icon::AddCursor:
            pen.poly({{-13, 4}, {-9, -6}, {-4, 2}, {1, -8}, {6, 4}, {11, -6}});
            pen.line(-7, -13, -7, 13, 2, 3, 3);
            pen.line(8, -13, 8, 13, 2, 3, 3);
            break;
        case Icon::Run:
            pen.triangle(-8, -11, 11, 0, -8, 11);
            break;
        case Icon::Stop:
            fillRect(layer, pen.px(-9), pen.py(-9), pen.px(9), pen.py(9), color);
            break;
        case Icon::Preset:
            pen.box(-13, -10, 13, 10);
            pen.line(-7, -3, 7, -3);
            pen.line(-7, 3, 2, 3);
            break;
        case Icon::Gear:
            pen.circle(0, 0, 8, 12);
            pen.circle(0, 0, 3.5, 8);
            for(int i = 0; i < 8; ++i) {
                const double a = i * 0.785398;
                pen.line(8 * std::cos(a), 8 * std::sin(a), 12 * std::cos(a), 12 * std::sin(a), 4);
            }
            break;
        case Icon::Chevron:
            pen.triangle(-7, -3, 7, -3, 0, 5);
            break;
        case Icon::Menu:
            pen.line(-11, -8, 11, -8);
            pen.line(-11, 0, 11, 0);
            pen.line(-11, 8, 11, 8);
            break;
        case Icon::Bell:
            pen.poly({{-9, 8}, {9, 8}});
            pen.poly({{-6, 8}, {-6, -2}, {-3, -8}, {3, -8}, {6, -2}, {6, 8}});
            pen.line(-2, 12, 2, 12);
            break;
        case Icon::Search:
            pen.circle(-3, -3, 7, 12);
            pen.line(3, 3, 10, 10, 3);
            break;
        case Icon::Help:
            pen.circle(0, 0, 12);
            drawText(layer, "?", cx - 20, cy - unpx(lv_font_get_line_height(font(FontSize::Small, true))) / 2,
                     40, font(FontSize::Small, true), color, LV_TEXT_ALIGN_CENTER);
            break;
        case Icon::Close:
            pen.line(-9, -9, 9, 9, 3);
            pen.line(-9, 9, 9, -9, 3);
            break;
        default:
            drawNavIcon(pen, icon);
            break;
    }
}

} // namespace freescope::ui
