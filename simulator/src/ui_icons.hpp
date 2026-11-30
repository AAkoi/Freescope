#pragma once

/* Internal helper shared by the icon translation units. */

#include <cmath>
#include <initializer_list>
#include <utility>

#include "ui_draw.hpp"

namespace freescope::ui {

struct Pen {
    lv_layer_t* layer;
    int cx;
    int cy;
    lv_color_t color;
    double scale;
    int width;

    int px(double x) const { return cx + static_cast<int>(std::lround(x * scale)); }
    int py(double y) const { return cy + static_cast<int>(std::lround(y * scale)); }

    void line(double x1, double y1, double x2, double y2, int w = 0, int dash = 0, int gap = 0) const
    {
        drawLine(layer, px(x1), py(y1), px(x2), py(y2), color, w > 0 ? w : width,
                 LV_OPA_COVER, dash, gap);
    }

    void poly(std::initializer_list<std::pair<double, double>> points, bool closed = false) const
    {
        const std::pair<double, double>* previous = nullptr;
        const std::pair<double, double>* first = nullptr;
        for(const auto& p : points) {
            if(previous != nullptr) {
                line(previous->first, previous->second, p.first, p.second);
            }
            else {
                first = &p;
            }
            previous = &p;
        }
        if(closed && first != nullptr && previous != nullptr) {
            line(previous->first, previous->second, first->first, first->second);
        }
    }

    void circle(double x, double y, double radius, int segments = 16) const
    {
        const double step = 6.283185307179586 / segments;
        for(int i = 0; i < segments; ++i) {
            line(x + radius * std::cos(i * step), y + radius * std::sin(i * step),
                 x + radius * std::cos((i + 1) * step), y + radius * std::sin((i + 1) * step));
        }
    }

    void triangle(double x1, double y1, double x2, double y2, double x3, double y3) const
    {
        fillTriangle(layer, px(x1), py(y1), px(x2), py(y2), px(x3), py(y3), color);
    }

    void box(double x1, double y1, double x2, double y2) const
    {
        poly({{x1, y1}, {x2, y1}, {x2, y2}, {x1, y2}}, true);
    }
};

void drawNavIcon(const Pen& pen, Icon icon);

} // namespace freescope::ui
