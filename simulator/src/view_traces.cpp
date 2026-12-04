#include "scope_view.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <charconv>

#include "core_fft.hpp"
#include "scope_format.hpp"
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

double voltsToRow(const TraceSamples& trace, double volts)
{
    const double row = (0.5 - trace.model.displayDivisions(trace.channel, volts) * 0.1) * trace.height;
    const double inset = std::min(1.0, trace.height / 2.0);
    return std::clamp(row, inset, trace.height - inset);
}

bool traceExternalRange(const void* context, int col, int width, double& minRow, double& maxRow)
{
    const auto& trace = *static_cast<const TraceSamples*>(context);
    if(width <= 0) return false;
    const double invW = 1.0 / static_cast<double>(width);
    const double t0 = trace.firstTime + static_cast<double>(col) * invW * trace.timeSpan;
    const double t1 = trace.firstTime + static_cast<double>(col + 1) * invW * trace.timeSpan;
    double loV = 0.0;
    double hiV = 0.0;
    if(trace.model.sampleExternalVoltageRange(trace.channel, t0, t1, loV, hiV)) {
        const double r0 = voltsToRow(trace, loV);
        const double r1 = voltsToRow(trace, hiV);
        minRow = std::min(r0, r1);
        maxRow = std::max(r0, r1);
        return true;
    }
    const double midFrac = (static_cast<double>(col) + 0.5) * invW;
    const double r = traceRow(context, midFrac);
    minRow = r;
    maxRow = r;
    return true;
}

#if !defined(__arm__)
struct CachedColumnRange {
    const float* minRows = nullptr;
    const float* maxRows = nullptr;
    int width = 0;
};

bool cachedRangeCallback(const void* context, int col, int width, double& minRow, double& maxRow)
{
    const auto& c = *static_cast<const CachedColumnRange*>(context);
    if(col < 0 || col >= c.width || col >= width || !c.minRows || !c.maxRows) {
        return false;
    }
    minRow = static_cast<double>(c.minRows[col]);
    maxRow = static_cast<double>(c.maxRows[col]);
    return true;
}
#endif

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
    mix(static_cast<std::uint64_t>(model.acquisitionMode()));
    mix(static_cast<std::uint64_t>(model.averageCount()));
    for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
        const auto& c = model.channels()[ch];
        mix(c.enabled ? 1ULL : 0ULL);
        mix(static_cast<std::uint64_t>(model.channelTimebaseIndex(ch)));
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

void ScopeView::drawBusRibbon(lv_layer_t* layer, const lv_area_t& area)
{
    if(area.x2 < area.x1) return;
    fillRect(layer, area.x1, area.y1, area.x2, area.y2, hex(0x10191e));
    const double first = model_.screenTime(0.0);
    const double span = model_.screenTime(1.0) - first;
    if(!(span > 0.0)) return;
    const double width = area.x2 - area.x1;
    for(std::size_t i = 0; i < model_.busEventCount(); ++i) {
        const auto& event = model_.busEvents()[i];
        const double start = (model_.busEventTime(event.startSample) - first) / span;
        const double end = (model_.busEventTime(event.endSample) - first) / span;
        if(end < 0.0 || start > 1.0 || end < start) continue;
        const int x1 = area.x1 + static_cast<int>(std::lround(std::max(0.0, start) * width));
        const int x2 = std::min(static_cast<int>(area.x2), std::max(x1 + 2, static_cast<int>(area.x1) +
            static_cast<int>(std::lround(std::min(1.0, end) * width))));
        const auto ink = hex(busEventColor(event));
        fillRect(layer, x1, area.y1 + 1, x2, area.y2 - 1, hex(0x16262d));
        strokeRect(layer, x1, area.y1 + 1, x2, area.y2 - 1, ink, 1);
        const auto label = busEventLabel(event, model_.busConfig().displayFormat);
        if(x2 - x1 >= 10 * static_cast<int>(label.size())) {
            drawText(layer, label, x1, area.y1 + 2, x2 - x1 + 1, font(FontSize::Tiny), ink,
                     LV_TEXT_ALIGN_CENTER);
        }
    }
}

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
#if !defined(__arm__)
    const bool acqAccumReset = !geometrySame || axisHash != traceAxisHash_ ||
                               model_.persistenceGeneration() != tracePersistenceGen_;
#endif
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
#if !defined(__arm__)
    if(persistReset || acqAccumReset) {
        for(auto& acc : pcAcqAccum_) {
            acc.frameCount = 0;
        }
    }
#endif
    const ExternalCaptureView* extCap = model_.externalCapture();
    const AcquisitionMode acqMode = model_.acquisitionMode();
    std::size_t offset = 0;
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
                    const double t0 = model_.screenTimeForChannel(ch, 0.0);
                    const double span = model_.screenTimeForChannel(ch, 1.0) - t0;
                    const auto color = isMath ? mathTeal() : channelColor(ch);
                    const std::uint32_t rgb = (static_cast<std::uint32_t>(color.red) << 16) |
                                              (static_cast<std::uint32_t>(color.green) << 8) | color.blue;
                    const TraceSamples samples{model_, ch, t0, span, static_cast<double>(height)};
                    const int stroke = scale.stroke(2);
                    const bool hasExtCh = !isMath && extCap != nullptr && ch < extCap->channelCount &&
                                          extCap->channels[ch].samples != nullptr &&
                                          extCap->channels[ch].sampleCount > 0U &&
                                          !(model_.busConfig().enabled && model_.busConfig().demo);
#if !defined(__arm__)
                    if(hasExtCh && (acqMode == AcquisitionMode::Average || acqMode == AcquisitionMode::Envelope) &&
                       width > 0 && height > 0) {
                        auto& acc = pcAcqAccum_[ch];
                        if(acc.width != width || acc.height != height) {
                            acc.width = width;
                            acc.height = height;
                            acc.frameCount = 0;
                            acc.avgRow.assign(static_cast<std::size_t>(width), 0.0f);
                            acc.envMinRow.assign(static_cast<std::size_t>(width), 0.0f);
                            acc.envMaxRow.assign(static_cast<std::size_t>(width), 0.0f);
                        }
                        if(acc.frameCount == 0U || waveformAdvanced) {
                            const double invW = 1.0 / static_cast<double>(width);
                            if(acqMode == AcquisitionMode::Average) {
                                const std::uint32_t targetN = std::max<std::uint32_t>(
                                    2U, static_cast<std::uint32_t>(model_.averageCount()));
                                const std::uint32_t nextN = std::min(targetN, acc.frameCount + 1U);
                                const float alpha = 1.0f / static_cast<float>(nextN);
                                for(int x = 0; x < width; ++x) {
                                    double rLo = 0.0;
                                    double rHi = 0.0;
                                    traceExternalRange(&samples, x, width, rLo, rHi);
                                    const float mid = static_cast<float>(0.5 * (rLo + rHi));
                                    const auto ux = static_cast<std::size_t>(x);
                                    acc.avgRow[ux] = (acc.frameCount == 0U)
                                                         ? mid
                                                         : (acc.avgRow[ux] + alpha * (mid - acc.avgRow[ux]));
                                }
                                acc.frameCount = nextN;
                            } else {
                                for(int x = 0; x < width; ++x) {
                                    double rLo = 0.0;
                                    double rHi = 0.0;
                                    const double colT0 = t0 + static_cast<double>(x) * invW * span;
                                    const double colT1 = t0 + static_cast<double>(x + 1) * invW * span;
                                    double loV = 0.0;
                                    double hiV = 0.0;
                                    if(model_.sampleExternalVoltageRange(ch, colT0, colT1, loV, hiV)) {
                                        const double r0 = voltsToRow(samples, loV);
                                        const double r1 = voltsToRow(samples, hiV);
                                        rLo = std::min(r0, r1);
                                        rHi = std::max(r0, r1);
                                    } else {
                                        rLo = static_cast<double>(height);
                                        rHi = 0.0;
                                        for(int sub = 0; sub < 4; ++sub) {
                                            const double f = (static_cast<double>(x) + (sub + 0.5) * 0.25) * invW;
                                            const double r = traceRow(&samples, f);
                                            rLo = std::min(rLo, r);
                                            rHi = std::max(rHi, r);
                                        }
                                    }
                                    const auto ux = static_cast<std::size_t>(x);
                                    if(acc.frameCount == 0U) {
                                        acc.envMinRow[ux] = static_cast<float>(rLo);
                                        acc.envMaxRow[ux] = static_cast<float>(rHi);
                                    } else {
                                        acc.envMinRow[ux] = std::min(acc.envMinRow[ux], static_cast<float>(rLo));
                                        acc.envMaxRow[ux] = std::max(acc.envMaxRow[ux], static_cast<float>(rHi));
                                    }
                                }
                                ++acc.frameCount;
                            }
                        }
                        if(acqMode == AcquisitionMode::Average) {
                            const CachedColumnRange range{acc.avgRow.data(), acc.avgRow.data(), width};
                            waveform::rasterizeRange(image, cachedRangeCallback, &range, rgb, stroke, dots, phosphor, 255U);
                        } else {
                            const CachedColumnRange band{acc.envMinRow.data(), acc.envMaxRow.data(), width};
                            const CachedColumnRange topEdge{acc.envMinRow.data(), acc.envMinRow.data(), width};
                            const CachedColumnRange botEdge{acc.envMaxRow.data(), acc.envMaxRow.data(), width};
                            waveform::rasterizeRange(image, cachedRangeCallback, &band, rgb, 1, false, false, 88U);
                            waveform::rasterizeRange(image, cachedRangeCallback, &topEdge, rgb, stroke, dots, phosphor, 255U);
                            waveform::rasterizeRange(image, cachedRangeCallback, &botEdge, rgb, stroke, dots, phosphor, 255U);
                        }
                        continue;
                    }
#endif
                    if(hasExtCh && width > 0) {
                        const double samplesPerCol =
                            (span * extCap->channels[ch].sampleRateHz) / static_cast<double>(width);
                        if(samplesPerCol > 1.5 || acqMode == AcquisitionMode::HighRes) {
                            waveform::rasterizeRange(image, traceExternalRange, &samples, rgb, stroke, dots, phosphor, 255U);
                            continue;
                        }
                    }
                    waveform::rasterizeStyled(image, traceRow, &samples, rgb, stroke, dots, phosphor);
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

void ScopeView::drawMarkers(lv_layer_t* layer, const lv_area_t& a, std::uint32_t mask, int slot)
{
    /* Zero-level flags from different channels often land on the same row.
       DESIGN §7 item 4: stack colliding flags downward in 22 px steps so every
       channel stays readable instead of painting over the previous flag. */
    constexpr int kFlagStep = 22;
    std::array<int, kChannelCount> flagRows{};
    std::size_t flagCount = 0;
    const int paneW = std::max(1, static_cast<int>(a.x2 - a.x1));
    const int paneH = std::max(1, static_cast<int>(a.y2 - a.y1));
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

        /* Draggable custom channel label badge (MXO5-style pill with drag grip). */
        const auto& customLabel = model_.channels()[ch].label;
        if(!customLabel.empty()) {
            FixedString<80> pillText;
            pillText.format("C%u: ", static_cast<unsigned>(ch + 1U));
            pillText.append(customLabel.view());
            const lv_font_t* f = font(FontSize::Tiny, true);
            const int pillW = std::clamp(textWidth(pillText, f) + 28, 76, std::max(76, paneW - kAxisGutter - 24));
            constexpr int pillH = 26;
            const int minX = a.x1 + kAxisGutter + 6;
            const int maxX = std::max(minX, static_cast<int>(a.x2) - pillW - 6);
            const int minY = a.y1 + (slot == 0 ? (kTabH + 8) : 8);
            const bool zoomHere = model_.zoomState().active &&
                                  ((mask & (1U << model_.selectedChannelIndex())) != 0U);
            const int bottomLim = zoomHere ? (a.y2 - (a.y2 - a.y1) * 30 / 100 - pillH - 6)
                                           : (static_cast<int>(a.y2) - 54);
            const int maxY = std::max(minY, bottomLim);
            const int cx = a.x1 + static_cast<int>(std::lround((model_.channelLabelPosX(ch) / 1000.0) * paneW));
            const int cy = a.y1 + static_cast<int>(std::lround((model_.channelLabelPosY(ch) / 1000.0) * paneH));
            const int bx1 = std::clamp(cx - pillW / 2, minX, maxX);
            const int by1 = std::clamp(cy - pillH / 2, minY, maxY);
            const int bx2 = bx1 + pillW - 1;
            const int by2 = by1 + pillH - 1;
            const lv_color_t chCol = channelColor(ch);
            /* Subtle dashed leader line from pill to the channel zero-level reference. */
            const int anchorX = bx1 + pillW / 2;
            const int anchorY = (by1 + pillH / 2 < trueY) ? by2 : by1;
            drawLine(layer, anchorX, anchorY, anchorX, trueY, chCol, 1, LV_OPA_50, 3, 4);
            fillRect(layer, bx1, by1, bx2, by2, hex(0x0E151A), LV_OPA_90);
            strokeRect(layer, bx1, by1, bx2, by2, chCol, 1);
            fillRect(layer, bx1, by1, bx1 + 4, by2, chCol);
            /* Subtle 2x3 drag-grip dots indicating mouse/touch draggability. */
            for(int r = 0; r < 3; ++r) {
                fillRect(layer, bx1 + 8, by1 + 6 + r * 6, bx1 + 9, by1 + 7 + r * 6, textSecondary());
                fillRect(layer, bx1 + 12, by1 + 6 + r * 6, bx1 + 13, by1 + 7 + r * 6, textSecondary());
            }
            drawText(layer, pillText, bx1 + 18, by1 + 4, pillW - 22, f, chCol);
            diagramHits_.push_back({{bx1 - 4, by1 - 4, bx2 + 4, by2 + 4},
                                    HitChannelLabel, static_cast<int>(ch), slot});
        }
    }

    const std::size_t source = model_.triggerSource();
    if(source < kChannelCount && (mask & (1U << source)) != 0U) {
        const bool dualLevel = model_.triggerType() == TriggerType::Runt ||
                               model_.triggerType() == TriggerType::Window ||
                               model_.triggerType() == TriggerType::SlewRate;
        const bool showLines = (model_.menuOpen() && model_.page() == MenuPage::Trigger) || drag_ == DragTriggerLevel;
        if(dualLevel && showLines) {
            const int yHi = std::clamp(divisionToY(a, model_.displayDivisions(source, model_.triggerUpperLevelVolts())),
                                       static_cast<int>(a.y1 + 12), static_cast<int>(a.y2 - 12));
            const int yLo = std::clamp(divisionToY(a, model_.displayDivisions(source, model_.triggerLowerLevelVolts())),
                                       static_cast<int>(a.y1 + 12), static_cast<int>(a.y2 - 12));
            drawLine(layer, a.x1, yHi, a.x2, yHi, triggerCyan(), 1, LV_OPA_80, 6, 6);
            drawLine(layer, a.x1, yLo, a.x2, yLo, triggerCyan(), 1, LV_OPA_80, 6, 6);
            drawText(layer, "Hi", a.x2 - 36, yHi - 16, 24, font(FontSize::Tiny), triggerCyan(), LV_TEXT_ALIGN_RIGHT);
            drawText(layer, "Lo", a.x2 - 36, yLo + 2, 24, font(FontSize::Tiny), triggerCyan(), LV_TEXT_ALIGN_RIGHT);
        }
        const int y = std::clamp(
            divisionToY(a, model_.displayDivisions(source, model_.triggerLevelVolts())),
            static_cast<int>(a.y1 + 12), static_cast<int>(a.y2 - 12));
        if(showLines && !dualLevel) {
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
    const int pane = selectedPaneSlot(g);
    const lv_area_t& a = g.areas[static_cast<std::size_t>(pane)];
    const int w = a.x2 - a.x1;
    const bool paneTouchesTop = (a.y1 == g.bounds.y1);

    if(model_.cursorsEnabled()) {
        const double fractions[2] = {model_.cursorOneFraction(), model_.cursorTwoFraction()};
        const bool zActive = model_.zoomState().active;
        const int zTop = zActive ? (a.y2 - (a.y2 - a.y1) * 30 / 100) : a.y2;
        const double z0 = zActive ? std::clamp(model_.zoomState().centerFraction - model_.zoomState().widthFraction * 0.5, 0.0, 1.0) : 0.0;
        const double z1 = zActive ? std::clamp(model_.zoomState().centerFraction + model_.zoomState().widthFraction * 0.5, 0.0, 1.0) : 1.0;
        for(int i = 0; i < 2; ++i) {
            const int x = a.x1 + static_cast<int>(fractions[i] * w);
            drawLine(layer, x, a.y1, x, zTop, cursorSteel(), 2, LV_OPA_COVER, 10, 8);
            drawText(layer, i == 0 ? "X1" : "X2", x + 6, a.y1 + (paneTouchesTop ? (kTabH + 12) : 14), 40, font(FontSize::Tiny), cursorSteel());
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

    if(model_.refEnabled()) {
        const std::size_t refCh = model_.refChannel();
        int refPane = pane;
        for(int slot = 0; slot < g.count; ++slot) {
            if((g.masks[static_cast<std::size_t>(slot)] & (1U << refCh)) != 0U) {
                refPane = slot;
                break;
            }
        }
        const lv_area_t& ra = g.areas[static_cast<std::size_t>(refPane)];
        const int rw = ra.x2 - ra.x1;
        const lv_color_t refCol = hex(0xB8B0D8);
        const auto span = model_.refScreenSpan();
        if(span.visible && rw >= 2) {
            const int x0 = ra.x1 + static_cast<int>(std::lround(span.x0Fraction * rw));
            const int x1 = ra.x1 + static_cast<int>(std::lround(span.x1Fraction * rw));
            const int visW = std::max(1, x1 - x0);
            const int cols = std::clamp(visW + 1, 2, 512);
            const double visFrac = span.x1Fraction - span.x0Fraction;
            const bool useEnvelope = span.peakMode || (span.coveredSamples > static_cast<double>(cols) * 2.5);
            int prevX = x0;
            int prevY = 0;
            bool hasPrev = false;
            for(int i = 0; i < cols; ++i) {
                const double tA = span.x0Fraction + (static_cast<double>(i) / static_cast<double>(cols)) * visFrac;
                const double tB = useEnvelope
                    ? (span.x0Fraction + (static_cast<double>(i + 1) / static_cast<double>(cols)) * visFrac)
                    : (span.x0Fraction + (static_cast<double>(i) / static_cast<double>(cols - 1)) * visFrac);
                double loDiv = 0.0;
                double hiDiv = 0.0;
                if(!model_.sampleRefScreenRange(useEnvelope ? tA : tB, tB, loDiv, hiDiv)) {
                    hasPrev = false;
                    continue;
                }
                const int px = x0 + static_cast<int>(std::lround(
                    (static_cast<double>(i) / static_cast<double>(cols - 1)) * visW));
                const int yTop = std::clamp(divisionToY(ra, hiDiv),
                                            static_cast<int>(ra.y1 + 2), static_cast<int>(ra.y2 - 2));
                const int yBot = std::clamp(divisionToY(ra, loDiv),
                                            static_cast<int>(ra.y1 + 2), static_cast<int>(ra.y2 - 2));
                if(useEnvelope && (yBot - yTop) > 1) {
                    drawLine(layer, px, yTop, px, yBot, refCol, 2, LV_OPA_40);
                    drawLine(layer, px, yTop, px, yTop + 1, refCol, 2, LV_OPA_80);
                    drawLine(layer, px, yBot - 1, px, yBot, refCol, 2, LV_OPA_80);
                    hasPrev = false;
                } else {
                    const int py = (yTop + yBot) / 2;
                    if(hasPrev) {
                        drawLine(layer, prevX, prevY, px, py, refCol, 2, LV_OPA_80, 6, 3);
                    }
                    prevX = px;
                    prevY = py;
                    hasPrev = true;
                }
            }
        }
        const auto tbTxt = format::time(model_.refSecondsPerDivision());
        char refTag[40];
        if(refCh >= kChannelCount) {
            std::snprintf(refTag, sizeof(refTag), "REF M1 %s/", tbTxt.c_str());
        } else {
            std::snprintf(refTag, sizeof(refTag), "REF C%u %s/", static_cast<unsigned>(refCh + 1), tbTxt.c_str());
        }
        const int refTagY = ra.y1 + ((ra.y1 == g.bounds.y1) ? (kTabH + 10) : 6);
        drawText(layer, refTag, ra.x2 - 170, refTagY, 158, font(FontSize::Tiny), refCol, LV_TEXT_ALIGN_RIGHT);
    }

    if(model_.xyMode()) {
        const int xl = a.x1 + 92;
        const int yt = a.y1 + (paneTouchesTop ? (kTabH + 10) : 14);
        const int yLim = model_.zoomState().active
            ? (a.y2 - (a.y2 - a.y1) * 30 / 100 - 8) : (a.y2 - 26);
        const int xLim = model_.spectrumEnabled()
            ? (a.x2 - 12 - (a.x2 - a.x1) * 48 / 100 - 8) : (a.x2 - 22);
        const int sz = std::min<int>({static_cast<int>((a.x2 - a.x1) * 38 / 100), yLim - yt, xLim - xl});
        if(sz >= 72) {
            const int xr = xl + sz;
            const int yb = yt + sz;
            const int cx = (xl + xr) / 2;
            const int cy = (yt + yb) / 2;
            fillRect(layer, xl, yt, xr, yb, resultBlack(), LV_OPA_90);
            strokeRect(layer, xl, yt, xr, yb, seam(), 1);
            drawLine(layer, xl, cy, xr, cy, gridDot(), 1, LV_OPA_70);
            drawLine(layer, cx, yt, cx, yb, gridDot(), 1, LV_OPA_70);
            drawText(layer, "XY (C1 vs C2)", xl + 6, yt + 3, sz - 12, font(FontSize::Tiny), triggerCyan());
            static constexpr double kProbeMult[4] = {1.0, 10.0, 100.0, 1000.0};
            const auto& ch1 = model_.channels()[0];
            const auto& ch2 = model_.channels()[1];
            const auto xScaleTxt = format::voltage(ch1.voltsPerDivision * kProbeMult[std::clamp(ch1.probeRatioIndex, 0, 3)]);
            const auto yScaleTxt = format::voltage(ch2.voltsPerDivision * kProbeMult[std::clamp(ch2.probeRatioIndex, 0, 3)]);
            char yLbl[32];
            char xLbl[32];
            std::snprintf(yLbl, sizeof(yLbl), "Y:C2 %s/", yScaleTxt.c_str());
            std::snprintf(xLbl, sizeof(xLbl), "X:C1 %s/", xScaleTxt.c_str());
            drawText(layer, yLbl, xl + 6, yt + 19, sz - 12, font(FontSize::Tiny), channelColor(1));
            drawText(layer, xLbl, xl + 6, yb - 18, sz - 12, font(FontSize::Tiny), channelColor(0), LV_TEXT_ALIGN_RIGHT);
            const double t0 = model_.screenTime(0.0);
            const double span = model_.screenTime(1.0) - t0;
            /* Offline sim: cap XY sweep to 4 us (full 4:3 Lissajous period) at 512 pts so slow
               timebases never undersample/alias into jagged chord polygons. */
            const bool offlineSim = (model_.externalCapture() == nullptr);
            const double xySpan = offlineSim ? std::min(span, 4.0e-6) : span;
            const double xyT0 = (offlineSim && xySpan < span)
                                    ? (model_.screenTime(0.5) - 0.5 * xySpan)
                                    : t0;
            constexpr int kXyPts = 512;
            int ox = cx, oy = cy;
            for(int i = 0; i < kXyPts; ++i) {
                const double t = xyT0 + (static_cast<double>(i) / static_cast<double>(kXyPts - 1)) * xySpan;
                const double vx = ch1.enabled ? model_.sampleVoltage(0, t) : 0.0;
                const double vy = ch2.enabled ? model_.sampleVoltage(1, t) : 0.0;
                const double dx = std::clamp(model_.displayDivisions(0, vx) / 5.0, -0.94, 0.94);
                const double dy = std::clamp(model_.displayDivisions(1, vy) / 5.0, -0.94, 0.94);
                const int nx = cx + static_cast<int>(std::lround(dx * (sz * 0.44)));
                const int ny = cy - static_cast<int>(std::lround(dy * (sz * 0.44)));
                if(i > 0) drawLine(layer, ox, oy, nx, ny, triggerCyan(), 1, LV_OPA_COVER);
                ox = nx;
                oy = ny;
            }
            if(!ch1.enabled || !ch2.enabled) {
                drawText(layer, !ch1.enabled && !ch2.enabled ? "C1/C2 Off" : (!ch1.enabled ? "C1 Off" : "C2 Off"),
                         xl + 6, cy - 8, sz - 12, font(FontSize::Tiny), textSecondary(), LV_TEXT_ALIGN_CENTER);
            }
            diagramHits_.push_back({{xl, yt, xr, yb}, HitOverlayPassive, 0, 0});
        }
    }

    if(model_.spectrumEnabled()) {
        drawSpectrumPane(layer, a, paneTouchesTop, model_.zoomState().active);
    }
}

/* Spectrum inset: unified high-precision FFT from calculateSpectrumAnalysis(),
   dBV vertical axis, linear frequency X-axis ticks & vertical grid scaled by spectrumSpanHz(),
   Top-5 harmonic peak markers, RBW, and ENBW-calibrated THD/SNR/SFDR/ENOB metrics. */
void ScopeView::drawSpectrumPane(lv_layer_t* layer, const lv_area_t& a, bool belowTopStrip, bool zoomActive)
{
    static SpectrumAnalysisResult spec{};
    if(!calculateSpectrumAnalysis(model_, spec) || !spec.valid || spec.displayCount < 2) {
        return;
    }

    const int iw = (a.x2 - a.x1) * 48 / 100;
    const lv_area_t ribbon = busRibbonArea(computeGeometry());
    const bool hasRibbonInPane = (ribbon.x2 >= ribbon.x1 && ribbon.y1 >= a.y1 && ribbon.y1 <= a.y2 &&
                                  ribbon.x1 >= a.x1 && ribbon.x2 <= a.x2);
    const int topClearance = std::max<int>(belowTopStrip ? (kTabH + 10) : 14,
                                           hasRibbonInPane ? (ribbon.y2 - a.y1 + 6) : 14);
    int top = a.y1 + topClearance;
    const int yMax = zoomActive ? (a.y2 - (a.y2 - a.y1) * 30 / 100 - 8) : (a.y2 - 26);
    int availH = yMax - top;
    if(availH < 72 && hasRibbonInPane) {
        /* Fallback in ultra-short split panes: align to top clearance so Spectrum stays visible. */
        top = a.y1 + (belowTopStrip ? (kTabH + 6) : 4);
        availH = yMax - top;
    }
    if(availH < 44 || iw < 200) {
        return;
    }
    const int ih = std::min<int>(availH, std::max<int>(160, static_cast<int>((a.y2 - a.y1) * 40 / 100)));
    const bool compact = (ih < 120);
    const bool ultraCompact = (ih < 72);
    const int right = a.x2 - 12;
    const int left = right - iw;
    fillRect(layer, left, top, right, top + ih, resultBlack(), LV_OPA_90);
    strokeRect(layer, left, top, right, top + ih, seam(), 1);
    diagramHits_.push_back({{left, top, right, top + ih}, HitOverlayPassive, 0, 0});

    constexpr double kTopDb = 0.0;
    constexpr double kBottomDb = -140.0;
    const int plotLeft = left + 36;
    const int plotRight = right - 8;
    const auto plotW = static_cast<double>(std::max(1, plotRight - plotLeft));
    const int plotTop = top + (compact ? 18 : 36);
    const int plotBottom = top + ih - (ultraCompact ? 4 : 22);
    const auto dbToY = [&](double db) {
        const double t = (db - kBottomDb) / (kTopDb - kBottomDb);
        return plotBottom - static_cast<int>(std::clamp(t, 0.0, 1.0) * std::max(1, plotBottom - plotTop));
    };

    /* Dotted horizontal grid every 20 dBV, labelled in left axis gutter. */
    if(!ultraCompact) {
        for(int db = -20; db > -140; db -= 20) {
            const int y = dbToY(static_cast<double>(db));
            for(int x = plotLeft; x < plotRight; x += 8) {
                fillRect(layer, x, y, x + 2, y, gridDot());
            }
            char level_label[16]{};
            const auto level_text = std::to_chars(level_label, level_label + sizeof(level_label), db);
            drawText(layer, std::string_view(level_label,
                     static_cast<std::size_t>(level_text.ptr - level_label)), left + 2, y - 9,
                     32, font(FontSize::Tiny), textDisabled(), LV_TEXT_ALIGN_RIGHT);
        }
    }

    /* Dotted vertical frequency grid & X-axis frequency tick labels (0, 25%, 50%, 75%, 100%). */
    const auto formatFreqTick = [](double hz, char* buf, std::size_t cap) {
        if(hz < 1.0) {
            std::snprintf(buf, cap, "0 Hz");
        } else if(hz >= 1e6) {
            const double m = hz / 1e6;
            if(m >= 10.0) std::snprintf(buf, cap, "%.1fM", m);
            else std::snprintf(buf, cap, "%.2fM", m);
        } else if(hz >= 1e3) {
            const double k = hz / 1e3;
            if(k >= 100.0) std::snprintf(buf, cap, "%.0fk", k);
            else if(k >= 10.0) std::snprintf(buf, cap, "%.1fk", k);
            else std::snprintf(buf, cap, "%.2fk", k);
        } else {
            std::snprintf(buf, cap, "%.0fHz", hz);
        }
    };
    drawLine(layer, plotLeft, plotBottom, plotRight, plotBottom, gridAxis(), 1, LV_OPA_70);
    if(!ultraCompact) {
        for(int tick = 0; tick <= 4; ++tick) {
            const double frac = static_cast<double>(tick) * 0.25;
            const int tx = plotLeft + static_cast<int>(std::lround(frac * plotW));
            if(tick > 0 && tick < 4) {
                for(int y = plotTop; y < plotBottom; y += 8) {
                    fillRect(layer, tx, y, tx, y + 2, gridDot());
                }
            }
            drawLine(layer, tx, plotBottom, tx, plotBottom + 4, gridAxis(), 1);
            char fLbl[20]{};
            formatFreqTick(frac * spec.maxShownHz, fLbl, sizeof(fLbl));
            const int lblW = 64;
            const lv_text_align_t align = tick == 0 ? LV_TEXT_ALIGN_LEFT
                                                    : (tick == 4 ? LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_CENTER);
            const int lx = tick == 0 ? plotLeft : (tick == 4 ? (plotRight - lblW) : (tx - lblW / 2));
            drawText(layer, fLbl, lx, plotBottom + 5, lblW, font(FontSize::Tiny), textSecondary(), align);
        }
    }

    const lv_color_t ink = channelColor(spec.sourceChannel);
    const double xDen = static_cast<double>(spec.displayCount - 1U);
    int previousX = -1;
    int previousY = 0;
    for(std::size_t i = 0; i < spec.displayCount; ++i) {
        const int x = plotLeft + static_cast<int>((static_cast<double>(i) / xDen) * plotW);
        const int y = dbToY(static_cast<double>(spec.displayDbv[i]));
        fillRect(layer, x, y, x + 1, plotBottom, ink, LV_OPA_30);
        if(previousX >= 0) {
            drawLine(layer, previousX, previousY, x, y, ink, 1);
        }
        previousX = x;
        previousY = y;
    }

    /* Top-5 peak markers with harmonic order badges (H1..H9, S for spur). */
    for(std::size_t p = 0; p < spec.peakCount; ++p) {
        const auto& pk = spec.peaks[p];
        if(!pk.valid) continue;
        const int px = plotLeft + static_cast<int>(pk.displayFrac * plotW);
        const int py = dbToY(pk.dbv);
        const lv_color_t badgeCol = pk.harmonicOrder == 1 ? accent()
                                    : (pk.harmonicOrder >= 2 ? hex(0xF5B700) : cursorSteel());
        drawLine(layer, px, std::max(plotTop, py - 12), px, py, badgeCol, pk.harmonicOrder == 1 ? 2 : 1);
        char tag[8];
        if(pk.harmonicOrder >= 1) std::snprintf(tag, sizeof(tag), "H%u", static_cast<unsigned>(pk.harmonicOrder));
        else std::snprintf(tag, sizeof(tag), "S%u", static_cast<unsigned>(p + 1));
        drawText(layer, tag, std::clamp(px - 13, plotLeft, plotRight - 26), std::max(plotTop, py - 24),
                 26, font(FontSize::Tiny), badgeCol, LV_TEXT_ALIGN_CENTER);
    }

    static constexpr const char* kWinNames[7] = {"Hann", "Hamming", "Rect", "Blackman", "BH4", "FlatTop", "Kaiser"};
    static constexpr const char* kAvgNames[4] = {"", " RMS", " Max", " Min"};
    const int winIdx = std::clamp(static_cast<int>(model_.spectrumWindow()), 0, 6);
    const int avgIdx = std::clamp(static_cast<int>(model_.spectrumAvgMode()), 0, 3);
    char hdr[64];
    std::snprintf(hdr, sizeof(hdr), "FFT C%u (%s %u%s)",
                  static_cast<unsigned>(spec.sourceChannel + 1), kWinNames[winIdx],
                  static_cast<unsigned>(spec.fftSize), kAvgNames[avgIdx]);
    const int innerW = std::max(40, iw - 12);
    const int leftW = std::min(220, innerW * 52 / 100);
    drawText(layer, hdr, left + 6, top + 2, leftW, font(FontSize::Tiny), textSecondary());

    char line1[64];
    char line2[96];
    if(spec.metricsValid) {
        const auto f1Txt = format::frequency(spec.fundHz);
        std::snprintf(line1, sizeof(line1), "f1 %s  %.1f dBV", f1Txt.c_str(), spec.fundDbv);
        std::snprintf(line2, sizeof(line2), "THD %.1f dB  SNR %.1f  SFDR %.1f  ENOB %.1f",
                      spec.thdDb, spec.snrDb, spec.sfdrDb, spec.enob);
    } else {
        std::snprintf(line1, sizeof(line1), "No dominant AC tone");
        line2[0] = '\0';
    }
    drawText(layer, line1, left + 6 + leftW, top + 2, std::max(20, innerW - leftW),
             font(FontSize::Tiny), textPrimary(), LV_TEXT_ALIGN_RIGHT);

    if(!compact) {
        char rbwLabel[40];
        if(spec.rbwHz >= 1e6) std::snprintf(rbwLabel, sizeof(rbwLabel), "RBW %.2f MHz", spec.rbwHz / 1e6);
        else if(spec.rbwHz >= 1e3) std::snprintf(rbwLabel, sizeof(rbwLabel), "RBW %.2f kHz", spec.rbwHz / 1e3);
        else std::snprintf(rbwLabel, sizeof(rbwLabel), "RBW %.1f Hz", spec.rbwHz);
        const int rbwW = std::min(130, innerW * 34 / 100);
        drawText(layer, rbwLabel, left + 6, top + 18, rbwW, font(FontSize::Tiny), textSecondary());
        if(line2[0] != '\0') {
            drawText(layer, line2, left + 6 + rbwW, top + 18, std::max(20, innerW - rbwW),
                     font(FontSize::Tiny), textSecondary(), LV_TEXT_ALIGN_RIGHT);
        }
    }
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
