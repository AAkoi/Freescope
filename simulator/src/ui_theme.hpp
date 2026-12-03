#pragma once

/* Visual constants of the MXO5-style UI.  Values are documented in DESIGN.md. */

#include <cstddef>
#include <algorithm>
#include <cmath>

#include "lvgl.h"

namespace freescope::ui {

struct UiScale {
    double factor = 1.0;

    int px(double value) const { return static_cast<int>(std::lround(value * factor)); }
    int unpx(double value) const { return static_cast<int>(std::lround(value / factor)); }
    int stroke(int width) const { return std::max(1, px(width)); }
};

inline UiScale scale;

inline int px(double value) { return scale.px(value); }
inline int unpx(double value) { return scale.unpx(value); }

/* Rectangles use inclusive coordinates. Convert their shared boundaries once. */
inline lv_area_t pixelArea(int x1, int y1, int x2, int y2)
{
    const int left = px(x1);
    const int top = px(y1);
    return {left, top, std::max(left, px(x2 + 1) - 1), std::max(top, px(y2 + 1) - 1)};
}

/* Canvas bands (2160 x 1080). */
constexpr int kScreenW = 2160;
constexpr int kScreenH = 1080;
constexpr int kToolbarH = 88;
constexpr int kSignalBarH = 96;
constexpr int kDiagramY = kToolbarH;
constexpr int kDiagramH = kScreenH - kToolbarH - kSignalBarH;
constexpr int kSignalBarY = kScreenH - kSignalBarH;

/* Toolbar and status header. */
constexpr int kToolButtonW = 92;
constexpr int kStatusHeaderH = 22;
constexpr int kStatusX = 1020;

/* Result table strip under the diagrams (44 px touch-friendly tab strip). */
constexpr int kResultTableH = 114;
constexpr int kBusTableH = 114;
constexpr int kResultTabH = 44;
constexpr int kResultTab1W = 240;
constexpr int kResultTab2W = 200;

/* Signal bar. */
constexpr int kCardW = 290;
constexpr int kCardHeaderH = 26;
constexpr int kActivatorW = 66;
constexpr int kMenuButtonW = 112;

/* Menu overlay. */
constexpr int kNavW = 215;
constexpr int kDialogW = 760;
constexpr int kMenuTop = 226;
constexpr int kDialogHeaderH = 56;
constexpr int kSectionRailW = 150;
constexpr lv_area_t kNavArea{kScreenW - kNavW, kMenuTop, kScreenW - 1, kSignalBarY - 1};
constexpr lv_area_t kDialogArea{kScreenW - kNavW - kDialogW, kMenuTop,
                                kScreenW - kNavW - 1, kSignalBarY - 1};

/* Diagram internals. */
constexpr int kGapSeam = 4;
constexpr int kAxisGutter = 74;
constexpr int kTabH = 40;

inline lv_color_t hex(unsigned v) { return lv_color_hex(v); }

inline lv_color_t slateSteel() { return hex(0x435561); }
inline lv_color_t deepSlate() { return hex(0x323F48); }
inline lv_color_t duskSlate() { return hex(0x313D46); }
inline lv_color_t wellSlate() { return hex(0x232C32); }
inline lv_color_t inkSlate() { return hex(0x181F23); }
inline lv_color_t resultBlack() { return hex(0x080B0C); }
inline lv_color_t seam() { return hex(0x485861); }
inline lv_color_t accent() { return hex(0x008FF5); }
inline lv_color_t textPrimary() { return hex(0xF2F5F7); }
inline lv_color_t textSecondary() { return hex(0xA8B6BF); }
inline lv_color_t textDisabled() { return hex(0x899AA5); }
inline lv_color_t gridDot() { return hex(0x4A555C); }
inline lv_color_t gridAxis() { return hex(0x7C8890); }
inline lv_color_t triggerCyan() { return hex(0x14C8F0); }
inline lv_color_t cursorSteel() { return hex(0xA9C7E8); }
inline lv_color_t runGreen() { return hex(0x30D050); }
inline lv_color_t stopRed() { return hex(0xE5483C); }
inline lv_color_t pressedBlue() { return hex(0x0070C0); }

/* Activator accent colours for Math (teal), Ref (grey-violet), Spec (pink). */
inline lv_color_t mathTeal() { return hex(0x12D6D0); }
inline lv_color_t refViolet() { return hex(0xB8B0D8); }
inline lv_color_t specPink() { return hex(0xFF70C8); }

/* Channel data colors (C1..C4).  The model stores the same four values in
   ChannelState::color, so a card, trace and dialog tab stay in step. */
inline lv_color_t channelColor(std::size_t index)
{
    static const unsigned colors[4] = {0xFFEB00, 0x30F030, 0xFF6A00, 0x8A94FF};
    return hex(colors[index < 4 ? index : 3]);
}
inline unsigned channelColorValue(std::size_t index)
{
    static const unsigned colors[4] = {0xFFEB00, 0x30F030, 0xFF6A00, 0x8A94FF};
    return colors[index < 4 ? index : 3];
}

/* Fonts.  initFonts must run after lv_init and before the view is built. */
enum class FontSize { Tiny, Small, Body, Value };
void initFonts();
const lv_font_t* font(FontSize size, bool medium = false);

} // namespace freescope::ui
