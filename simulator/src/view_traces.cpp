#include "scope_view.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <charconv>

#include "ui_draw.hpp"
#include "waveform_raster.hpp"

namespace freescope {
using namespace ui;

namespace {

int divisionToY(const lv_area_t& a, double divisions)
{
    const double h = a.y2 - a.y1 + 1;
    return static_cast<int>(std::lround(a.y1 + h / 2.0 - divisions * h / 10.0));
}

struct TraceSamples {
    const ScopeModel& model;
    std::size_t channel;
    double firstTime;
    double timeSpan;
    double height;
};

double traceRow(const void* context, double fraction)
{
    const auto& trace = *static_cast<const TraceSamples*>(context);
    const double volts = trace.model.sampleVoltage(trace.channel, trace.firstTime + fraction * trace.timeSpan);
    const double row = (0.5 - trace.model.displayDivisions(trace.channel, volts) * 0.1) * trace.height;
    const double inset = std::min(1.0, trace.height / 2.0);
    return std::clamp(row, inset, trace.height - inset);
}

void drawFlag(lv_layer_t* layer, int x, int y, bool pointRight, std::string_view label,
              lv_color_t color)
{
    constexpr int w = 34;
    constexpr int h = 20;
    const int x1 = pointRight ? x : x - w;
    fillRect(layer, x1, y - h / 2, x1 + w - 1, y + h / 2, color);
    const int tipX = pointRight ? x1 + w + 9 : x1 - 9;
    const int baseX = pointRight ? x1 + w - 1 : x1;
    fillTriangle(layer, baseX, y - h / 2, baseX, y + h / 2, tipX, y, color);
    drawText(layer, label, x1, y - 11, w, font(FontSize::Tiny), hex(0x000000), LV_TEXT_ALIGN_CENTER);
}

std::uint64_t computeTraceAxisHash(const ScopeModel& model, const DiagramGeometry& g)
{
    std::uint64_t h = 1469598103934665603ULL;
    auto mix = [&](std::uint64_t v) {
        h ^= v;
        h *= 1099511628211ULL;
    };
    mix(static_cast<std::uint64_t>(g.count));
    mix(static_cast<std::uint64_t>(g.splitX));
    mix(static_cast<std::uint64_t>(g.splitY));
    mix(static_cast<std::uint64_t>(g.bounds.y2));
    for(int i = 0; i < g.count; ++i) mix(g.masks[static_cast<std::size_t>(i)]);
    mix(static_cast<std::uint64_t>(std::llround(model.secondsPerDivision() * 1e12)));
    mix(static_cast<std::uint64_t>(std::llround(model.horizontalPositionDivisions() * 1e4)));
    mix(static_cast<std::uint64_t>(std::llround(model.triggerDelaySeconds() * 1e12)));
    mix(model.zoomState().active ? 1ULL : 0ULL);
    mix(model.mathEnabled() ? (1ULL + static_cast<std::uint64_t>(model.mathOperation())) : 0ULL);
    for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
        const auto& c = model.channels()[ch];
        mix(c.enabled ? 1ULL : 0ULL);
        mix(static_cast<std::uint64_t>(std::llround(c.voltsPerDivision * 1e6)));
        mix(static_cast<std::uint64_t>(std::llround(c.offsetVolts * 1e6)));
        mix(static_cast<std::uint64_t>(std::llround(c.offsetDivisions * 1e4)));
        mix(static_cast<std::uint64_t>(c.coupling));
        mix(c.invert ? 1ULL : 0ULL);
        mix(static_cast<std::uint64_t>(c.probeRatioIndex));
    }
    return h;
}

} // namespace

void ScopeView::prepareTraces(const DiagramGeometry& geometry)
{
    const auto& disp = model_.displaySettings();
    const std::uint64_t axisHash = computeTraceAxisHash(model_, geometry);
    const bool geometrySame = traceGeometry_.count == geometry.count &&
                              traceGeometry_.splitX == geometry.splitX &&
                              traceGeometry_.splitY == geometry.splitY &&
                              traceGeometry_.bounds.y2 == geometry.bounds.y2;
    const bool persistReset = (disp.persistence == PersistenceMode::Off) || !geometrySame ||
                              axisHash != traceAxisHash_ ||
                              disp.persistence != tracePersistenceMode_ ||
                              disp.traceStyle != traceStyle_ ||
                              model_.persistenceGeneration() != tracePersistenceGen_;
    if(traceRevision_ == model_.revision() && traceWaveformRevision_ == model_.waveformRevision() &&
       geometrySame && !persistReset) {
        return;
    }
    const bool waveformAdvanced = traceWaveformRevision_ != model_.waveformRevision();
    traceRevision_ = model_.revision();
    traceWaveformRevision_ = model_.waveformRevision();
    traceAxisHash_ = axisHash;
    tracePersistenceMode_ = disp.persistence;
    tracePersistenceGen_ = model_.persistenceGeneration();
    traceStyle_ = disp.traceStyle;
    traceGeometry_ = geometry;

    if(directWaveformMode_) {
        traceImages_ = {};
        return;
    }

    const bool dots = disp.traceStyle == TraceStyle::Dots;
    const bool phosphor = disp.persistence != PersistenceMode::Off;
    std::size_t offset = 0;
    const double t0 = model_.screenTime(0.0);
    const double span = model_.screenTime(1.0) - t0;
    for(int slot = 0; slot < geometry.count; ++slot) {
        const auto index = static_cast<std::size_t>(slot);
        const auto& a = geometry.areas[index];
        const auto area = pixelArea(a.x1, a.y1, a.x2, a.y2);
        const int width = lv_area_get_width(&area);
        const int height = lv_area_get_height(&area);
        const auto count = static_cast<std::size_t>(width) * height;
        auto& descriptor = traceImages_[index];
        descriptor = {};
        const auto mask = geometry.masks[index];
        if(mask == 0 || count > tracePixels_.size() - offset) {
            continue;
        }
        waveform::Image image{tracePixels_.data() + offset, count, width, height};
        if(persistReset) {
            waveform::clear(image);
        }
        else if(disp.persistence == PersistenceMode::Short && waveformAdvanced) {
            waveform::decay(image, 224U);
        }
        if(persistReset || waveformAdvanced || !phosphor) {
            for(int pass = 0; pass < 2; ++pass) {
                for(std::size_t ch = 0; ch < kTraceCount; ++ch) {
                    const bool isMath = ch == kChannelCount;
                    const bool enabled = isMath ? (model_.mathEnabled() && model_.mathOperation() != MathOperation::Fft)
                                                : model_.channels()[ch].enabled;
                    const bool selected = !isMath && ch == model_.selectedChannelIndex();
                    if((mask & (1U << ch)) == 0U || !enabled ||
                       static_cast<int>(selected) != pass) {
                        continue;
                    }
                    const auto color = isMath ? mathTeal() : channelColor(ch);
                    const std::uint32_t rgb = (static_cast<std::uint32_t>(color.red) << 16) |
                                              (static_cast<std::uint32_t>(color.green) << 8) | color.blue;
                    const TraceSamples samples{model_, ch, t0, span, static_cast<double>(height)};
                    waveform::rasterizeStyled(image, traceRow, &samples, rgb, scale.stroke(2), dots, phosphor);
                }
            }
        }
        descriptor.header.magic = LV_IMAGE_HEADER_MAGIC;
        descriptor.header.cf = LV_COLOR_FORMAT_ARGB8888;
        descriptor.header.w = static_cast<std::uint16_t>(width);
        descriptor.header.h = static_cast<std::uint16_t>(height);
        descriptor.header.stride = static_cast<std::uint16_t>(width * 4);
        descriptor.data_size = static_cast<std::uint32_t>(count * sizeof(std::uint32_t));
        descriptor.data = reinterpret_cast<const std::uint8_t*>(image.pixels);
        offset += count;
    }
}

void ScopeView::drawTraces(lv_layer_t* layer, int slot)
{
    const auto index = static_cast<std::size_t>(slot);
    const auto& image = traceImages_[index];
    if(image.data == nullptr) {
        return;
    }
    const auto& a = traceGeometry_.areas[index];
    const auto area = pixelArea(a.x1, a.y1, a.x2, a.y2);
    const auto& clip = layer->_clip_area;
    if(area.x2 < clip.x1 || area.x1 > clip.x2 || area.y2 < clip.y1 || area.y1 > clip.y2) {
        return;
    }
    lv_draw_image_dsc_t descriptor;
    lv_draw_image_dsc_init(&descriptor);
    descriptor.base.obj = measuredDrawObject;
    descriptor.src = &image;
    /* Display settings: trace intensity dims the rasterised trace without
       touching its data, so a settings change costs no re-rasterisation. */
    const int intensity = std::clamp(model_.displaySettings().intensity, 0, 100);
    descriptor.opa = static_cast<lv_opa_t>(intensity * 255 / 100);
    lv_draw_image(layer, &descriptor, &area);
}

void ScopeView::drawMarkers(lv_layer_t* layer, const lv_area_t& a, std::uint32_t mask)
{
    /* Zero-level flags from different channels often land on the same row.
       DESIGN §7 item 4: stack colliding flags downward in 22 px steps so every
       channel stays readable instead of painting over the previous flag. */
    constexpr int kFlagStep = 22;
    std::array<int, kChannelCount> flagRows{};
    std::size_t flagCount = 0;
    for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
        if((mask & (1U << ch)) == 0U || !model_.channels()[ch].enabled) {
            continue;
        }
        const int trueY = std::clamp(divisionToY(a, model_.displayDivisions(ch, 0.0)),
                                     static_cast<int>(a.y1 + 12), static_cast<int>(a.y2 - 12));
        drawLine(layer, a.x1, trueY, a.x2, trueY, channelColor(ch), 1, LV_OPA_50, 4, 8);
        int y = trueY;
        for(std::size_t placed = 0; placed < flagCount; ++placed) {
            if(std::abs(y - flagRows[placed]) < kFlagStep) {
                y = flagRows[placed] + kFlagStep;
            }
        }
        y = std::clamp(y, static_cast<int>(a.y1 + 12), static_cast<int>(a.y2 - 12));
        flagRows[flagCount++] = y;
        char channel_label[16]{'C'};
        const auto channel_text = std::to_chars(channel_label + 1,
                                                channel_label + sizeof(channel_label), ch + 1);
        drawFlag(layer, a.x1, y, true,
                 std::string_view(channel_label,
                     static_cast<std::size_t>(channel_text.ptr - channel_label)), channelColor(ch));
    }

    const std::size_t source = model_.triggerSource();
    if(source < kChannelCount && (mask & (1U << source)) != 0U) {
        const int y = std::clamp(
            divisionToY(a, model_.displayDivisions(source, model_.triggerLevelVolts())),
            static_cast<int>(a.y1 + 12), static_cast<int>(a.y2 - 12));
        if((model_.menuOpen() && model_.page() == MenuPage::Trigger) || drag_ == DragTriggerLevel) {
            drawLine(layer, a.x1, y, a.x2, y, triggerCyan(), 1, LV_OPA_COVER, 8, 6);
        }
        drawFlag(layer, a.x2 - 12, y, false, "T", triggerCyan());
    }

    const double t0 = model_.screenTime(0.0);
    const double t1 = model_.screenTime(1.0);
    if(t1 > t0) {
        const double f = (0.0 - t0) / (t1 - t0);
        if(f >= 0.0 && f <= 1.0) {
            const int x = a.x1 + static_cast<int>(std::lround(f * (a.x2 - a.x1)));
            fillTriangle(layer, x - 11, a.y1 + 1, x + 11, a.y1 + 1, x, a.y1 + 15, triggerCyan());
        }
    }
}

void ScopeView::drawOverlays(lv_layer_t* layer, const DiagramGeometry& g)
{
    int pane = 0;
    for(int slot = 0; slot < g.count; ++slot) {
        if((g.masks[static_cast<std::size_t>(slot)] & (1U << model_.selectedChannelIndex())) != 0U) {
            pane = slot;
            break;
        }
    }
    const lv_area_t& a = g.areas[static_cast<std::size_t>(pane)];
    const int w = a.x2 - a.x1;

    if(model_.cursorsEnabled()) {
        const double fractions[2] = {model_.cursorOneFraction(), model_.cursorTwoFraction()};
        const bool zActive = model_.zoomState().active && pane == 0;
        const int zTop = zActive ? (a.y2 - (a.y2 - a.y1) * 30 / 100) : a.y2;
        const double z0 = zActive ? std::clamp(model_.zoomState().centerFraction - model_.zoomState().widthFraction * 0.5, 0.0, 1.0) : 0.0;
        const double z1 = zActive ? std::clamp(model_.zoomState().centerFraction + model_.zoomState().widthFraction * 0.5, 0.0, 1.0) : 1.0;
        for(int i = 0; i < 2; ++i) {
            const int x = a.x1 + static_cast<int>(fractions[i] * w);
            drawLine(layer, x, a.y1, x, zTop, cursorSteel(), 2, LV_OPA_COVER, 10, 8);
            drawText(layer, i == 0 ? "X1" : "X2", x + 6, a.y1 + 40, 40, font(FontSize::Tiny), cursorSteel());
            if(zActive && z1 > z0 && fractions[i] >= z0 && fractions[i] <= z1) {
                const int zx = a.x1 + static_cast<int>(((fractions[i] - z0) / (z1 - z0)) * w);
                drawLine(layer, zx, zTop + 2, zx, a.y2, cursorSteel(), 2, LV_OPA_COVER, 8, 5);
                drawText(layer, i == 0 ? "X1" : "X2", zx + 5, zTop + 18, 32, font(FontSize::Tiny), cursorSteel());
            }
        }
        const std::size_t yChannel = model_.cursorTracksWaveform()
                                         ? model_.cursorTrackChannel()
                                         : model_.selectedChannelIndex();
        for(int i = 0; i < 2; ++i) {
            const int y = std::clamp(divisionToY(a, model_.displayDivisions(yChannel, model_.cursorYVolts(i))),
                                     static_cast<int>(a.y1 + 14), static_cast<int>(a.y2 - 28));
            drawLine(layer, a.x1, y, a.x2, y, triggerCyan(), 1, LV_OPA_80, 8, 6);
            drawText(layer, i == 0 ? "Y1" : "Y2", a.x2 - 42, y - 18, 36, font(FontSize::Tiny), triggerCyan(),
                     LV_TEXT_ALIGN_RIGHT);
        }
    }

    if(model_.spectrumEnabled()) {
        drawSpectrumPane(layer, a);
    }
}

/* Spectrum inset: real FFT magnitudes from the model, dBV on the vertical
   axis, linear frequency horizontally scaled by spectrumSpanHz(), peak marker with readout. */
void ScopeView::drawSpectrumPane(lv_layer_t* layer, const lv_area_t& a)
{
    static double bins[kFftMagnitudeBinCount];
    SpectrumAxis axis{};
    if(!model_.fftMagnitudes(bins, kFftMagnitudeBinCount, axis)) {
        return;
    }
    const std::size_t spanBins = axis.stepHz > 0.0
                                     ? static_cast<std::size_t>(std::ceil(model_.spectrumSpanHz() / axis.stepHz))
                                     : std::size_t{256};
    const std::size_t visibleBins = std::clamp<std::size_t>(spanBins, 16, kFftMagnitudeBinCount - 1);

    const int iw = (a.x2 - a.x1) * 44 / 100;
    const int ih = (a.y2 - a.y1) * 38 / 100;
    const int right = a.x2 - 12;
    const int top = a.y1 + 44;
    const int left = right - iw;
    fillRect(layer, left, top, right, top + ih, resultBlack(), LV_OPA_90);
    strokeRect(layer, left, top, right, top + ih, seam(), 1);

    /* Axis ranges: -140..0 dBV across the pane; 0..visibleBins of the FFT. */
    constexpr double kTopDb = 0.0;
    constexpr double kBottomDb = -140.0;
    const auto width = static_cast<double>(iw);
    const int plotTop = top + 18;
    const int plotBottom = top + ih - 22;
    const auto dbToY = [&](double db) {
        const double t = (db - kBottomDb) / (kTopDb - kBottomDb);
        return plotBottom - static_cast<int>(std::clamp(t, 0.0, 1.0) * (plotBottom - plotTop));
    };

    /* Dotted horizontal grid every 20 dBV, labelled on the left. */
    for(int db = -20; db > -140; db -= 20) {
        const int y = dbToY(static_cast<double>(db));
        for(int x = left + 4; x < right - 4; x += 8) {
            fillRect(layer, x, y, x + 2, y, gridDot());
        }
        char level_label[16]{};
        const auto level_text = std::to_chars(level_label, level_label + sizeof(level_label), db);
        drawText(layer, std::string_view(level_label,
                 static_cast<std::size_t>(level_text.ptr - level_label)), left + 4, y - 11,
                 40, font(FontSize::Tiny), textDisabled());
    }

    /* Peak search over the visible bins. */
    std::size_t peak = 1;
    for(std::size_t bin = 2; bin <= visibleBins && bin < kFftMagnitudeBinCount; ++bin) {
        if(bins[bin] > bins[peak]) {
            peak = bin;
        }
    }

    const lv_color_t ink = channelColor(model_.selectedChannelIndex());
    const double binStep = width / static_cast<double>(visibleBins);
    int previousX = -1;
    int previousY = 0;
    for(std::size_t bin = 1; bin <= visibleBins && bin < kFftMagnitudeBinCount; ++bin) {
        const int x = left + static_cast<int>(static_cast<double>(bin) * binStep);
        const int y = dbToY(bins[bin]);
        fillRect(layer, x, y, x + 1, plotBottom, ink, LV_OPA_30);
        if(previousX >= 0) {
            drawLine(layer, previousX, previousY, x, y, ink, 1);
        }
        previousX = x;
        previousY = y;
    }

    /* Peak marker + harmonics / THD / ENOB summary readout. */
    const int px = left + static_cast<int>(static_cast<double>(peak) * binStep);
    const int py = dbToY(bins[peak]);
    const double peakHz = axis.startHz + axis.stepHz * static_cast<double>(peak);
    drawLine(layer, px, py - 14, px, py, accent(), 2);

    const auto binPwr = [&](std::size_t b) {
        return std::pow(10.0, bins[b] / 10.0);
    };
    double fundPwr = 0.0, harmPwr = 0.0, noisePwr = 0.0;
    for(std::size_t b = 2; b < kFftMagnitudeBinCount; ++b) {
        const double pwr = binPwr(b);
        if(b + 2 >= peak && b <= peak + 2) {
            fundPwr += pwr;
            continue;
        }
        bool isHarm = false;
        for(std::size_t h = 2; h <= 5; ++h) {
            const std::size_t hb = h * peak;
            if(hb < kFftMagnitudeBinCount && b + 2 >= hb && b <= hb + 2) {
                isHarm = true;
                break;
            }
        }
        if(isHarm) harmPwr += pwr;
        else noisePwr += pwr;
    }
    const double thdPct = fundPwr > 0.0 ? (100.0 * std::sqrt(harmPwr / fundPwr)) : 0.0;
    const double sinadDb = (harmPwr + noisePwr) > 1e-18 && fundPwr > 0.0
                               ? 10.0 * std::log10(fundPwr / (harmPwr + noisePwr))
                               : 90.0;
    const double enob = std::clamp((sinadDb - 1.76) / 6.02, 0.0, 16.0);

    char label[80];
    if(peakHz >= 1e6) {
        std::snprintf(label, sizeof(label), "%.3f MHz %.1f dBV  THD %.1f%%  ENOB %.1f",
                      peakHz / 1e6, bins[peak], thdPct, enob);
    }
    else {
        std::snprintf(label, sizeof(label), "%.3g kHz %.1f dBV  THD %.1f%%  ENOB %.1f",
                      peakHz / 1e3, bins[peak], thdPct, enob);
    }
    static constexpr const char* kWinNames[6] = {"Hann", "Hamming", "Rect", "Blackman", "BH4", "FlatTop"};
    const int winIdx = std::clamp(static_cast<int>(model_.spectrumWindow()), 0, 5);
    char hdr[40];
    std::snprintf(hdr, sizeof(hdr), "FFT C%u (%s)", static_cast<unsigned>(model_.selectedChannelIndex() + 1), kWinNames[winIdx]);
    drawText(layer, hdr, left + 6, top + 3, 160, font(FontSize::Tiny), textSecondary());
    drawText(layer, label, left + 170, top + 3, std::max(120, right - left - 176),
             font(FontSize::Tiny), textPrimary(), LV_TEXT_ALIGN_RIGHT);

    const double maxShownHz = axis.startHz + axis.stepHz * static_cast<double>(visibleBins);
    char spanLabel[40];
    if(maxShownHz >= 1e6) {
        std::snprintf(spanLabel, sizeof(spanLabel), "0 .. %.2f MHz", maxShownHz / 1e6);
    }
    else {
        std::snprintf(spanLabel, sizeof(spanLabel), "0 .. %.0f kHz", maxShownHz / 1e3);
    }
    drawText(layer, spanLabel, right - 150, plotBottom + 2, 144, font(FontSize::Tiny), textSecondary(),
             LV_TEXT_ALIGN_RIGHT);
}

void ScopeView::drawDropPreview(lv_layer_t* layer, const DiagramGeometry& g)
{
    if(drag_ != DragChannelCard || !dragMoved_) {
        return;
    }
    if(dropPane_ >= 0 && dropPane_ < g.count) {
        const lv_area_t& a = g.areas[static_cast<std::size_t>(dropPane_)];
        const int w = a.x2 - a.x1;
        const int h = a.y2 - a.y1;
        lv_area_t r = a;
        switch(dropZone_) {
            case DropZone::Left: r.x2 = a.x1 + w / 3; break;
            case DropZone::Right: r.x1 = a.x2 - w / 3; break;
            case DropZone::Above: r.y2 = a.y1 + h / 3; break;
            case DropZone::Below: r.y1 = a.y2 - h / 3; break;
            case DropZone::Overlay: break;
        }
        fillRect(layer, r.x1, r.y1, r.x2, r.y2, accent(), LV_OPA_30);
        strokeRect(layer, r.x1, r.y1, r.x2, r.y2, accent(), 3);
    }
    const bool isMathDrag = dragChannel_ == static_cast<int>(kChannelCount);
    const lv_color_t color = isMathDrag ? mathTeal() : channelColor(static_cast<std::size_t>(std::max(0, dragChannel_)));
    fillRect(layer, dragNow_.x - 40, dragNow_.y - 14, dragNow_.x + 40, dragNow_.y + 14, color, LV_OPA_80);
    char channel_label[16]{'C'};
    std::string_view labelText;
    if(isMathDrag) {
        labelText = "M1";
    }
    else {
        const auto channel_text = std::to_chars(channel_label + 1,
                                                channel_label + sizeof(channel_label),
                                                dragChannel_ + 1);
        labelText = std::string_view(channel_label,
                                     static_cast<std::size_t>(channel_text.ptr - channel_label));
    }
    drawText(layer, labelText, dragNow_.x - 40,
             dragNow_.y - 10, 80, font(FontSize::Small, true), hex(0x000000), LV_TEXT_ALIGN_CENTER);
}

} // namespace freescope
