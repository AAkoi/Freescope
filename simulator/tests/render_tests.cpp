#include "waveform_raster.hpp"
#include "../../zynq/c4/rgb565_waveform.hpp"

extern "C" {
#include "cache.h"
#include "timer.h"

void freescope_cache_clean_ranges(const FreescopeCacheRange*, std::size_t) {}
std::uint64_t freescope_timer_cycles() { return 0; }
std::uint32_t freescope_timer_hz() { return 1; }
}

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <limits>

using namespace freescope::waveform;

void testBusOverlay()
{
    using namespace freescope;
    constexpr auto width = ui::kScreenW;
    constexpr auto height = ui::kScreenH;
    alignas(64) static std::array<std::uint16_t, width * height> pixels{};
    alignas(64) static std::array<std::uint16_t, width * height> background{};
    lv_init();
    auto* display = lv_display_create(width, height);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, pixels.data(), nullptr, sizeof(pixels), LV_DISPLAY_RENDER_MODE_DIRECT);
    struct Flushes {
        std::array<lv_area_t, 4> areas{};
        std::size_t count = 0;
    } flushes;
    lv_display_set_user_data(display, &flushes);
    lv_display_set_flush_cb(display, [](lv_display_t* d, const lv_area_t* area, std::uint8_t*) {
        auto& log = *static_cast<Flushes*>(lv_display_get_user_data(d));
        if(log.count < log.areas.size()) log.areas[log.count++] = *area;
        lv_display_flush_ready(d);
    });
    ScopeModel model;
    ScopeView view(model, nullptr);
    view.setDirectWaveformMode(true);
    view.build();
    model.setBusProtocol(dsp::ProtocolKind::I2c);
    auto config = model.busConfig();
    config.enabled = true;
    config.demo = true;
    assert(model.configureBus(config));
    assert(model.setTimebaseSecondsPerDivision(50e-6));
    model.tickBus();
    assert(model.busEventCount() == 6);
    const auto geometry = view.diagramGeometry();
    const auto table = view.busTableArea();
    const auto ribbon = view.busRibbonArea(geometry);
    assert(geometry.bounds.y2 + 1 == table.y1);
    assert(ribbon.x2 >= ribbon.x1 && ribbon.y2 < table.y1);
    view.refresh();
    lv_refr_now(display);
    const auto at = [&](int x, int y) { return pixels[static_cast<std::size_t>(y * width + x)]; };
    const auto countColor = [&](lv_area_t area, std::uint32_t color) {
        const auto packed = static_cast<std::uint16_t>(((color >> 8) & 0xf800u) |
            ((color >> 5) & 0x07e0u) | ((color >> 3) & 0x001fu));
        std::size_t count = 0;
        for(int y = area.y1; y <= area.y2; ++y)
            for(int x = area.x1; x <= area.x2; ++x) count += at(x, y) == packed;
        return count;
    };
    assert(countColor(ribbon, 0xf37676) != 0u);
    assert(countColor(ribbon, 0xafa6ff) != 0u);
    assert(countColor(table, 0xf37676) == 0u);
    auto* pointer = lv_indev_create();
    lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_mode(pointer, LV_INDEV_MODE_EVENT);
    lv_indev_data_t input{};
    lv_indev_set_user_data(pointer, &input);
    lv_indev_set_read_cb(pointer, [](lv_indev_t* device, lv_indev_data_t* reading) {
        *reading = *static_cast<lv_indev_data_t*>(lv_indev_get_user_data(device));
    });
    const auto tap = [&](int x, int y) {
        input.point = {x, y};
        input.state = LV_INDEV_STATE_PRESSED;
        lv_indev_read(pointer);
        input.state = LV_INDEV_STATE_RELEASED;
        lv_indev_read(pointer);
        lv_refr_now(display);
    };
    tap(table.x2 - 22, table.y1 + 12);
    assert(model.busEventPage() == 1u);
    lv_refr_now(display);
    assert(countColor(table, 0xf37676) != 0u);
    static c4::Rgb565WaveformRenderer renderer;
    const auto stats = renderer.render(model, view, pixels.data(), background.data(), true);
    assert(stats.drawnPixels != 0u);
    for(const auto area : {ribbon, table}) {
        for(int y = area.y1; y <= area.y2; ++y) {
            for(int x = area.x1; x <= area.x2; ++x) {
                assert(at(x, y) == background[static_cast<std::size_t>(y * width + x)]);
            }
        }
    }
    tap(table.x2 - 122, table.y1 + 12);
    assert(model.busEventPage() == 0u);

    auto capture = model.busDemoCapture();
    config.demo = false;
    assert(model.configureBus(config));
    assert(model.setChannelVoltsPerDivision(0, 0.1));
    assert(model.ingestExternalCapture(capture));
    view.refresh();
    lv_refr_now(display);
    assert(model.busEventCount() == 0u);
    const auto emptyRibbon = view.busRibbonArea(view.diagramGeometry());
    assert(emptyRibbon.x1 == ribbon.x1 && emptyRibbon.x2 == ribbon.x2 &&
           emptyRibbon.y1 == ribbon.y1 && emptyRibbon.y2 == ribbon.y2);
    assert(renderer.render(model, view, pixels.data(), background.data(), true).copiedBackground);

    const auto liveRevision = model.revision();
    const auto liveBusRevision = model.busDataRevision();
    model.tickBus();
    assert(model.busEventCount() == 6u);
    assert(model.revision() == liveRevision);
    assert(model.busDataRevision() == liveBusRevision + 1u);
    lv_tick_inc(100U);
    view.refresh();
    flushes.count = 0;
    lv_refr_now(display);
    assert(flushes.count == 2u);
    for(const auto& area : {table, ribbon}) {
        assert(std::any_of(flushes.areas.begin(), flushes.areas.begin() + flushes.count, [&](const lv_area_t& actual) {
            return actual.x1 == area.x1 && actual.x2 == area.x2 &&
                   actual.y1 == area.y1 && actual.y2 == area.y2;
        }));
    }
    const auto ribbonPixels = countColor(ribbon, 0xafa6ff);
    assert(ribbonPixels != 0u);
    const auto liveStats = renderer.render(model, view, pixels.data(), background.data(), false);
    assert(!liveStats.copiedBackground && liveStats.drawnPixels != 0u);
    assert(countColor(ribbon, 0xafa6ff) == ribbonPixels);
    renderer.render(model, view, pixels.data(), background.data(), false);
    assert(countColor(ribbon, 0xafa6ff) == ribbonPixels);

    model.clearExternalCapture();
    model.tickBus();
    assert(model.revision() == liveRevision);
    assert(model.busDataRevision() == liveBusRevision + 2u);
    view.refresh();
    lv_refr_now(display);
    assert(countColor(ribbon, 0xafa6ff) == ribbonPixels);
    lv_tick_inc(100U);
    view.refresh();
    lv_refr_now(display);
    assert(countColor(ribbon, 0xafa6ff) == 0u);
    assert(!renderer.render(model, view, pixels.data(), background.data(), false).copiedBackground);

    config.demo = true;
    assert(model.configureBus(config));
    view.setDiagramSetIndex(1);
    model.setHorizontalPositionDivisions(4.0);
    model.dispatch(UiAction::Toolbar, static_cast<int>(ToolbarCommand::AddSpectrum));
    model.dispatch(UiAction::Toolbar, static_cast<int>(ToolbarCommand::Zoom));
    model.showInfoToast("Overlay clipping");
    model.tickBus();
    view.setMenuVisible(true);
    lv_refr_now(display);
    tap(ui::kStatusX + 880, ui::kToolbarH / 2);
    tap(ui::kNavArea.x1 + 40, ui::kNavArea.y2 - 56);

    const auto combinedGeometry = view.diagramGeometry();
    const auto combinedRibbon = view.busRibbonArea(combinedGeometry);
    assert(combinedGeometry.count == 1 && combinedRibbon.x1 <= combinedRibbon.x2);
    assert(model.menuOpen() && model.busConfig().enabled && model.toastState().visible);
    assert(view.notificationsOpen() && view.keyboardOpen());
    assert(model.spectrumEnabled() && model.zoomState().active);

    const auto pane = combinedGeometry.areas[0];
    // Sample the XY inset below the bus ribbon, clear of the other overlays.
    const lv_area_t xyInterior{pane.x1 + 120, combinedRibbon.y2 + 1, pane.x1 + 440, pane.y1 + 430};
    const auto changedPixels = [&](lv_area_t area) {
        std::size_t changed = 0;
        for(int y = area.y1; y <= area.y2; ++y) {
            for(int x = area.x1; x <= area.x2; ++x) {
                changed += at(x, y) != background[static_cast<std::size_t>(y * width + x)];
            }
        }
        return changed;
    };
    const auto render = [&] {
        view.refresh();
        view.invalidateDiagram();
        lv_refr_now(display);
        return renderer.render(model, view, pixels.data(), background.data(), true);
    };
    assert(render().drawnPixels != 0u && changedPixels(xyInterior) != 0u);
    model.setXyMode(true);
    assert(model.xyMode());
    assert(render().drawnPixels != 0u);
    assert(changedPixels(xyInterior) == 0u);
    assert(changedPixels(combinedRibbon) == 0u);
    assert(changedPixels(view.busTableArea()) == 0u);

    /* USB3 Host Connection popover rendering & click dispatch test (GM-3 UI) */
    view.setMenuVisible(false);
    struct Usb3UiLog {
        int exportClicks = 0;
        int unplugClicks = 0;
        std::string lastTarget;
    } usb3Log;
    view.setHostActionHandler(
        [](HostUiEvent ev, const char* arg, void* ctx) {
            auto* log = static_cast<Usb3UiLog*>(ctx);
            if(ev == HostUiEvent::Usb3Export10M) ++log->exportClicks;
            else if(ev == HostUiEvent::Usb3SimulateUnplug) ++log->unplugClicks;
            else if(ev == HostUiEvent::SetUsb3Target && arg != nullptr) log->lastTarget = arg;
        },
        &usb3Log);
    HostBadgeState usb3Badge{};
    usb3Badge.visible = true;
    usb3Badge.liveMode = true;
    usb3Badge.connected = true;
    usb3Badge.canRecord = true;
    usb3Badge.modeIndex = 3;
    usb3Badge.modeLabel = "USB3";
    usb3Badge.detailText = "virtual://ch32-v3 | 60 FPS";
    usb3Badge.idnText = "Freescope Virtual CH32H417 USB3 v3";
    usb3Badge.statsText = "60 FPS · 1.20 MB/s · Rx 100 · Drop 0 · CRC 0";
    usb3Badge.usb3Target = "virtual://ch32-v3";
    usb3Badge.usb3CanExport = true;
    usb3Badge.usb3CanSimulateUnplug = true;
    usb3Badge.usb3ExportText = "FSDX 10 Mpts resumable export ready (.bin + .csv)";
    usb3Badge.revision = 1;
    view.setHostBadge(usb3Badge);
    view.refresh();
    lv_refr_now(display);

    /* Open Host Connection popover via top-right host badge pill */
    tap(ui::kScreenW - 140, ui::kDiagramY + ui::kTabH / 2);
    const int popX = ui::kScreenW - 460 - 12;
    const int popY = ui::kDiagramY + ui::kTabH + 10;
    /* Tap Export 10M, Hot-Unplug Sim, and Hardware CH32 target preset */
    tap(popX + 140, popY + 156);
    tap(popX + 340, popY + 156);
    tap(popX + 340, popY + 114);
    assert(usb3Log.exportClicks == 1);
    assert(usb3Log.unplugClicks == 1);
    assert(usb3Log.lastTarget == "usb3://ch32");

    lv_indev_delete(pointer);
    lv_display_delete(display);
    lv_deinit();
}

int main()
{
    constexpr int width = 32;
    constexpr int height = 24;
    constexpr std::uint32_t ink = 0x00FFEB00U;
    constexpr std::uint32_t bright = 0xFF000000U | ink;
    constexpr std::uint32_t guard = 0x12345678U;
    std::array<std::uint32_t, width * height + 2> pixels{};
    pixels.front() = pixels.back() = guard;
    Image image{pixels.data() + 1, width * height, width, height};
    const auto at = [&](int x, int y) { return image.pixels[y * width + x]; };

    rasterize(image, nullptr, nullptr, ink, 2);
    rasterize(image, [](const void*, double) { return std::numeric_limits<double>::quiet_NaN(); },
              nullptr, ink, 2);
    clear({nullptr, 0, 0, 0});
    rasterize({nullptr, 0, 0, 0}, nullptr, nullptr, ink, 2);
    for(std::size_t i = 0; i < image.capacity; ++i) assert(image.pixels[i] == 0);

    rasterize(image, [](const void*, double) { return 12.0; }, nullptr, ink, 2);
    for(int x = 0; x < width; ++x) {
        assert(at(x, 10) == 0 && at(x, 11) == bright && at(x, 12) == bright && at(x, 13) == 0);
    }
    clear(image);
    rasterize(image, [](const void*, double f) { return 12.0 + 5.5 * std::sin(f * 6.283185307179586); },
              nullptr, ink, 2);
    assert(at(8, 17) == bright && at(24, 6) == bright);
    assert(at(8, 18) >> 24 > 0 && at(8, 18) >> 24 < 255);

    clear(image);
    rasterize(image, [](const void*, double f) { return f >= 13.1 / width && f < 14.1 / width ? 5.0 : 18.0; },
              nullptr, ink, 2);
    assert(at(13, 5) == bright && at(13, 12) == bright && at(13, 17) == bright);
    assert(at(12, 12) == 0 && at(15, 12) == 0);

    clear(image);
    rasterize(image, [](const void*, double f) { return f < 0.5 ? -100.0 : 100.0; }, nullptr, ink, 2);
    assert(at(0, 0) == bright && at(width - 1, height - 1) == bright);
    assert(at(0, height - 1) == 0 && at(width - 1, 0) == 0);
    const Image shortBuffer{image.pixels, image.capacity - 1, width, height};
    const auto before = pixels;
    clear(shortBuffer);
    rasterize(shortBuffer, [](const void*, double) { return 4.0; }, nullptr, ink, 2);
    assert(pixels == before);
    assert(pixels.front() == guard && pixels.back() == guard);
    testBusOverlay();
    std::puts("Render tests passed");
}
