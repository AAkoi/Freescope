#include "ui_icons.hpp"

namespace freescope::ui {

void drawNavIcon(const Pen& pen, Icon icon)
{
    switch(icon) {
        case Icon::Vertical:
            pen.poly({{-3, 11}, {-3, -11}});
            pen.poly({{-9, -5}, {-3, -11}, {3, -5}});
            pen.poly({{3, 11}, {3, -11}});
            pen.poly({{9, 5}, {3, 11}, {-3, 5}});
            break;
        case Icon::Horizontal:
            pen.poly({{-12, 6}, {-3, 6}, {-3, -6}, {12, -6}});
            pen.poly({{-12, 12}, {12, 12}});
            break;
        case Icon::Trigger:
            pen.poly({{-12, 8}, {-4, 8}, {10, -10}});
            pen.poly({{3, -10}, {10, -10}, {10, -3}});
            break;
        case Icon::Acquisition:
            pen.box(-12, -10, 12, 10);
            pen.poly({{-12, 0}, {-6, -6}, {0, 6}, {6, -6}, {12, 0}});
            break;
        case Icon::Measure:
            pen.poly({{-12, 6}, {6, -12}, {12, -6}, {-6, 12}}, true);
            pen.line(-6, 0, -2, 4);
            pen.line(0, -6, 4, -2);
            break;
        case Icon::Cursor:
            pen.poly({{-12, 3}, {-7, -7}, {-2, 5}, {3, -7}, {8, 3}, {12, -4}});
            pen.line(-6, -12, -6, 12, 2, 3, 3);
            pen.line(7, -12, 7, 12, 2, 3, 3);
            break;
        case Icon::Spectrum:
            for(int i = 0; i < 5; ++i) {
                const double heights[5] = {5, 11, 19, 10, 6};
                pen.line(-10 + i * 5, 11, -10 + i * 5, 11 - heights[i], 3);
            }
            break;
        case Icon::Math:
            drawText(pen.layer, "f(x)", pen.px(-16), pen.py(-11), static_cast<int>(32 * pen.scale),
                     font(FontSize::Small, true), pen.color, LV_TEXT_ALIGN_CENTER);
            break;
        case Icon::Settings:
            pen.circle(0, 0, 7, 12);
            pen.circle(0, 0, 3, 8);
            for(int i = 0; i < 8; ++i) {
                const double a = i * 0.785398;
                pen.line(7 * std::cos(a), 7 * std::sin(a), 11 * std::cos(a), 11 * std::sin(a), 4);
            }
            break;
        case Icon::SaveRecall:
            pen.poly({{-8, -12}, {4, -12}, {9, -7}, {9, 12}, {-8, 12}}, true);
            pen.poly({{4, -12}, {4, -7}, {9, -7}});
            break;
        case Icon::Keyboard:
            pen.box(-13, -6, 13, 6);
            for(int i = 0; i < 5; ++i) {
                pen.line(-9 + i * 4.5, -1, -9 + i * 4.5, -1);
            }
            pen.line(-8, 3, 8, 3);
            break;
        case Icon::Power:
            pen.circle(0, 2, 9, 14);
            pen.line(0, -12, 0, 1, 3);
            break;
        default:
            break;
    }
}

} // namespace freescope::ui
