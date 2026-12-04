#include "ui_json.hpp"
#include "scope_format.hpp"
#include "ui_i18n.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace freescope::amp {
namespace {

class Out {
public:
    Out(char* buffer, std::size_t capacity) : buffer_(buffer), capacity_(capacity) { buffer_[0] = '\0'; }

    bool ok() const { return !overflow_; }
    std::size_t size() const { return size_; }

    void raw(const char* text)
    {
        while(*text != '\0') put(*text++);
    }

    void key(const char* name)
    {
        comma();
        put('"');
        raw(name);
        put('"');
        put(':');
        pendingComma_ = false;
    }

    void str(std::string_view text)
    {
        put('"');
        for(const char ch : text) {
            const auto code = static_cast<unsigned char>(ch);
            if(ch == '"' || ch == '\\') {
                put('\\');
                put(ch);
            }
            else if(code < 0x20U) {
                put(' ');
            }
            else {
                put(ch);
            }
        }
        put('"');
        pendingComma_ = true;
    }

    void num(long long value)
    {
        char tmp[24];
        std::snprintf(tmp, sizeof(tmp), "%lld", value);
        raw(tmp);
        pendingComma_ = true;
    }

    void boolean(bool value)
    {
        raw(value ? "1" : "0");
        pendingComma_ = true;
    }

    void real(double value, int decimals)
    {
        char tmp[40];
        if(!std::isfinite(value)) value = 0.0;
        std::snprintf(tmp, sizeof(tmp), "%.*f", decimals, value);
        raw(tmp);
        pendingComma_ = true;
    }

    void open(char bracket)
    {
        comma();
        put(bracket);
        pendingComma_ = false;
    }

    void close(char bracket)
    {
        put(bracket);
        pendingComma_ = true;
    }

    /* Element separator for array items that are written with str()/num()/... */
    void item() { comma(); pendingComma_ = false; }

private:
    void comma()
    {
        if(pendingComma_) put(',');
    }

    void put(char ch)
    {
        if(size_ + 1U >= capacity_) {
            overflow_ = true;
            return;
        }
        buffer_[size_++] = ch;
        buffer_[size_] = '\0';
    }

    char* buffer_;
    std::size_t capacity_;
    std::size_t size_ = 0;
    bool overflow_ = false;
    bool pendingComma_ = false;
};

void strItem(Out& out, std::string_view text)
{
    out.item();
    out.str(text);
}

} // namespace

std::size_t buildUiJson(const ScopeModel& m, char* buffer, std::size_t capacity)
{
    const bool zh = m.isChinese();
    auto trStr = [zh](Out& out, std::string_view text) {
        if(!zh) {
            out.str(text);
        } else {
            const auto t = freescope::i18n::trDynamic(text, true);
            out.str(t.view());
        }
    };
    auto trItem = [&](Out& out, std::string_view text) {
        out.item();
        trStr(out, text);
    };
    for(int pass = 0; pass < 2; ++pass) {
        const bool lite = pass == 1;
        Out o(buffer, capacity);
        o.open('{');
        o.key("ui");
        o.num(1);

        /* Status header: identical strings to the on-board header. */
        const StatusHeaderState& h = m.statusHeader();
        o.key("hdr");
        o.open('{');
        o.key("tc"); o.num(static_cast<long long>(h.triggerChannel));
        o.key("tt"); trStr(o, h.triggerType.view());
        o.key("tl"); o.str(h.triggerLevel.view());
        o.key("tm"); trStr(o, h.triggerMode.view());
        o.key("ts"); trStr(o, h.triggerState.view());
        o.key("rise"); o.boolean(h.triggerRising);
        o.key("pd"); o.str(h.timePerDiv.view());
        o.key("hp"); o.str(h.horizontalPos.view());
        o.key("sr"); o.str(h.sampleRate.view());
        o.key("rl"); o.str(h.recordLength.view());
        o.key("am"); trStr(o, h.acquisitionMode.view());
        o.key("hi"); trStr(o, h.history.view());
        o.key("nc"); o.num(h.notificationCount);
        o.key("ns"); o.num(static_cast<int>(h.notificationSeverity));
        o.key("dt"); o.str(h.date.view());
        o.key("tz"); o.str(h.time.view());
        o.close('}');

        /* Toolbar item states in ToolbarCommand order (Undo..Settings). */
        o.key("tb");
        o.open('[');
        for(int c = 0; c <= static_cast<int>(ToolbarCommand::Settings); ++c) {
            const ToolbarItemState s = m.toolbarState(static_cast<ToolbarCommand>(c));
            o.item();
            o.open('[');
            o.boolean(s.enabled);
            o.item();
            o.boolean(s.active);
            o.close(']');
        }
        o.close(']');
        o.key("run"); o.boolean(m.isRunning());
        o.key("sgl"); o.boolean(m.captureMode() == CaptureMode::Single && m.isRunning());

        o.key("cards");
        o.open('[');
        for(const SignalCardState& card : m.signalCards()) {
            o.item();
            o.open('{');
            o.key("n"); o.str(card.name.view());
            o.key("e"); o.boolean(card.enabled);
            o.key("s"); o.boolean(card.selected);
            o.key("sc"); o.str(card.scale.view());
            o.key("of"); o.str(card.offset.view());
            o.key("bw"); trStr(o, card.bandwidth.view());
            o.key("cp"); o.str(card.coupling.view());
            o.close('}');
        }
        o.close(']');

        o.key("act");
        o.open('[');
        for(const ActivatorState& a : m.activators()) {
            o.item();
            o.open('{');
            o.key("l"); trStr(o, a.label.view());
            o.key("p"); o.boolean(a.plus);
            o.key("a"); o.boolean(a.active);
            o.close('}');
        }
        o.close(']');

        o.key("nav");
        o.open('[');
        for(const NavItemState& n : m.navItems()) {
            o.item();
            o.open('{');
            o.key("l"); trStr(o, n.label.view());
            o.key("pg"); o.num(n.page);
            o.key("e"); o.boolean(n.enabled);
            o.key("s"); o.boolean(n.selected);
            o.close('}');
        }
        o.close(']');

        o.key("menu"); o.boolean(m.menuOpen());
        o.key("page"); o.num(static_cast<int>(m.page()));

        o.key("dset");
        o.open('[');
        for(const DiagramSetState& d : m.diagramSets()) trItem(o, d.name.view());
        o.close(']');
        o.key("dsa"); o.num(static_cast<long long>(m.activeDiagramSet()));

        /* Active diagram panes, selected channel, zoom, cursors, trigger & zero-level flag divisions. */
        const auto& dsets = m.diagramSets();
        const std::size_t activeDs = m.activeDiagramSet();
        o.key("panes");
        o.open('[');
        if(activeDs < dsets.size()) {
            for(std::size_t i = 0; i < dsets[activeDs].masks.size() && i < 4U; ++i) {
                o.item();
                o.num(static_cast<long long>(dsets[activeDs].masks[i]));
            }
        }
        o.close(']');
        o.key("sel"); o.num(static_cast<long long>(m.selectedChannelIndex()));
        o.key("tbns"); o.num(static_cast<long long>(std::llround(m.secondsPerDivision() * 1e9)));
        o.key("uni"); o.boolean(m.isUnifiedTimebaseMode());
        o.key("ctb");
        o.open('[');
        for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
            o.item();
            o.num(static_cast<long long>(std::llround(m.channelSecondsPerDivision(ch) * 1e9)));
        }
        o.close(']');
        o.key("lbls");
        o.open('[');
        for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
            o.item();
            o.open('[');
            o.str(m.channels()[ch].label.view());
            o.item();
            o.num(m.channelLabelPosX(ch));
            o.item();
            o.num(m.channelLabelPosY(ch));
            o.close(']');
        }
        o.close(']');
        o.key("hpos"); o.num(static_cast<long long>(std::llround(m.horizontalPositionDivisions() * 1000.0)));
        o.key("spec"); o.boolean(m.spectrumEnabled());
        o.key("spw"); o.num(static_cast<int>(m.spectrumWindow()));
        o.key("spn"); o.num(static_cast<long long>(m.spectrumFftPointCount()));
        o.key("spa"); o.num(static_cast<int>(m.spectrumAvgMode()));
        o.key("sps"); o.num(static_cast<long long>(std::llround(m.spectrumSpanHz())));
        o.key("math"); o.boolean(m.mathEnabled());
        o.key("mop"); o.num(static_cast<int>(m.mathOperation()));
        o.key("msa"); o.num(static_cast<long long>(m.mathSourceA()));
        o.key("msb"); o.num(static_cast<long long>(m.mathSourceB()));
        if(m.mathEnabled()) {
            o.key("mrf"); o.num(static_cast<long long>(std::llround(m.mathReferenceFrequencyHz(m.mathSourceA()))));
        }
        o.key("xy"); o.boolean(m.xyMode());
        o.key("roll"); o.boolean(m.rollModeActive());
        o.key("ref"); o.boolean(m.refEnabled());
        o.key("rch"); o.num(static_cast<long long>(m.refChannel()));
        o.key("rsrc"); o.num(static_cast<long long>(m.refSource()));
        o.key("refg"); o.num(static_cast<long long>(m.refGeneration()));
        o.key("lang"); o.str(m.isChinese() ? "zh" : "en");
        if(m.refEnabled()) {
            const auto span = m.refScreenSpan();
            const auto tbTxt = format::time(m.refSecondsPerDivision());
            char refTag[40];
            if(m.refChannel() >= kChannelCount) {
                std::snprintf(refTag, sizeof(refTag), "REF M1 %s/", tbTxt.c_str());
            } else {
                std::snprintf(refTag, sizeof(refTag), "REF C%u %s/",
                              static_cast<unsigned>(m.refChannel() + 1U), tbTxt.c_str());
            }
            o.key("refm"); o.str(refTag);
            const std::size_t smoothPts = lite ? 128U : 256U;
            const std::size_t pairCount = lite ? 96U : 192U;
            const bool usePairs = span.visible &&
                                  (span.peakMode || span.coveredSamples > static_cast<double>(smoothPts) * 2.5);
            o.key("refp"); o.boolean(usePairs);
            o.key("refx");
            o.open('[');
            o.item(); o.num(span.visible ? static_cast<long long>(std::llround(span.x0Fraction * 1000.0)) : 0);
            o.item(); o.num(span.visible ? static_cast<long long>(std::llround(span.x1Fraction * 1000.0)) : 0);
            o.close(']');
            o.key("refd");
            o.open('[');
            if(span.visible) {
                const double visFrac = span.x1Fraction - span.x0Fraction;
                if(usePairs) {
                    for(std::size_t i = 0; i < pairCount; ++i) {
                        const double f0 = span.x0Fraction + (static_cast<double>(i) / static_cast<double>(pairCount)) * visFrac;
                        const double f1 = span.x0Fraction + (static_cast<double>(i + 1U) / static_cast<double>(pairCount)) * visFrac;
                        double loDiv = 0.0;
                        double hiDiv = 0.0;
                        (void)m.sampleRefScreenRange(f0, f1, loDiv, hiDiv);
                        o.item(); o.num(static_cast<long long>(std::llround(loDiv * 1000.0)));
                        o.item(); o.num(static_cast<long long>(std::llround(hiDiv * 1000.0)));
                    }
                } else {
                    for(std::size_t i = 0; i < smoothPts; ++i) {
                        const double f = span.x0Fraction +
                            (static_cast<double>(i) / static_cast<double>(smoothPts - 1U)) * visFrac;
                        double loDiv = 0.0;
                        double hiDiv = 0.0;
                        (void)m.sampleRefScreenRange(f, f, loDiv, hiDiv);
                        o.item(); o.num(static_cast<long long>(std::llround(0.5 * (loDiv + hiDiv) * 1000.0)));
                    }
                }
            }
            o.close(']');
        }
        if(m.xyMode()) {
            o.key("xyd");
            o.open('[');
            const std::size_t xyPts = lite ? 96U : 192U;
            const double t0 = m.screenTime(0.0);
            const double span = m.screenTime(1.0) - t0;
            const bool offlineSim = (m.externalCapture() == nullptr);
            const double xySpan = offlineSim ? std::min(span, 4.0e-6) : span;
            const double xyT0 = (offlineSim && xySpan < span) ? (m.screenTime(0.5) - 0.5 * xySpan) : t0;
            const bool c1On = m.channels()[0].enabled;
            const bool c2On = m.channels()[1].enabled;
            for(std::size_t i = 0; i < xyPts; ++i) {
                const double t = xyT0 + (static_cast<double>(i) / static_cast<double>(xyPts - 1U)) * xySpan;
                const double vx = c1On ? m.sampleVoltage(0, t) : 0.0;
                const double vy = c2On ? m.sampleVoltage(1, t) : 0.0;
                const double dx = std::clamp(m.displayDivisions(0, vx) / 5.0, -0.96, 0.96);
                const double dy = std::clamp(m.displayDivisions(1, vy) / 5.0, -0.96, 0.96);
                o.item(); o.num(static_cast<long long>(std::llround(dx * 1000.0)));
                o.item(); o.num(static_cast<long long>(std::llround(dy * 1000.0)));
            }
            o.close(']');
        }

        const ZoomState& zs = m.zoomState();
        o.key("zm");
        o.open('{');
        o.key("a"); o.boolean(zs.active);
        o.key("c"); o.real(zs.centerFraction, 4);
        o.key("w"); o.real(zs.widthFraction, 4);
        o.key("ns"); o.num(static_cast<long long>(std::llround(m.zoomSecondsPerDivision() * 1e9)));
        o.close('}');

        const std::size_t curYCh = m.cursorTracksWaveform() ? m.cursorTrackChannel() : m.selectedChannelIndex();
        o.key("cur");
        o.open('{');
        o.key("on"); o.boolean(m.cursorsEnabled());
        o.key("trk"); o.boolean(m.cursorTracksWaveform());
        o.key("x");
        o.open('[');
        o.real(m.cursorOneFraction(), 4);
        o.item();
        o.real(m.cursorTwoFraction(), 4);
        o.close(']');
        o.key("y");
        o.open('[');
        o.real(m.displayDivisions(curYCh, m.cursorYVolts(0)), 4);
        o.item();
        o.real(m.displayDivisions(curYCh, m.cursorYVolts(1)), 4);
        o.close(']');
        o.close('}');

        const std::size_t trigCh = std::min(m.triggerSource(), kChannelCount - 1U);
        o.key("trig");
        o.open('{');
        o.key("ch"); o.num(static_cast<long long>(trigCh));
        o.key("div"); o.real(m.displayDivisions(trigCh, m.triggerLevelVolts()), 4);
        o.key("mv"); o.num(static_cast<long long>(std::llround(m.triggerLevelVolts() * 1000.0)));
        o.close('}');

        /* Zero-level divisions, V/div (mV with probe), and offset divisions per channel. */
        static constexpr double kProbeMult[4] = {1.0, 10.0, 100.0, 1000.0};
        o.key("chm");
        o.open('[');
        for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
            const auto& c = m.channels()[ch];
            const double probe = kProbeMult[std::clamp(c.probeRatioIndex, 0, 3)];
            o.item();
            o.open('[');
            o.real(m.displayDivisions(ch, 0.0), 4);
            o.item();
            o.num(static_cast<long long>(std::llround(c.voltsPerDivision * probe * 1000.0)));
            o.item();
            o.real(c.offsetDivisions, 4);
            o.item();
            o.boolean(c.invert);
            o.item();
            o.num(static_cast<long long>(std::llround(c.offsetVolts * probe * 1000.0)));
            o.close(']');
        }
        o.close(']');

        const auto& disp = m.displaySettings();
        o.key("disp");
        o.open('{');
        o.key("pers"); o.num(static_cast<int>(disp.persistence));
        o.key("style"); o.num(static_cast<int>(disp.traceStyle));
        o.key("int"); o.num(disp.intensity);
        o.key("grid"); o.num(disp.gridIntensity);
        o.key("pgen"); o.num(static_cast<long long>(m.persistenceGeneration()));
        o.close('}');

        if(!lite) {
            const auto& notifs = m.notifications();
            o.key("notifs");
            o.open('[');
            const std::size_t start = notifs.size() > 6U ? notifs.size() - 6U : 0U;
            for(std::size_t i = notifs.size(); i > start; --i) {
                const auto& ni = notifs[i - 1U];
                o.item();
                o.open('[');
                o.num(static_cast<int>(ni.severity));
                o.item();
                o.str(i18n::trDynamic(ni.text.view(), zh).view());
                o.close(']');
            }
            o.close(']');
        }

        /* Axis tick labels exactly as the on-board diagram draws them (vertical per channel, 11 ticks). */
        o.key("vt");
        o.open('[');
        for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
            o.item();
            o.open('[');
            for(int j = 0; j <= 10; ++j) strItem(o, m.verticalTickLabel(ch, 5 - j).view());
            o.close(']');
        }
        o.close(']');
        o.key("ht");
        o.open('[');
        for(int i = 1; i < 10; ++i) strItem(o, m.horizontalTickLabel(i).view());
        o.close(']');
        if(!m.isUnifiedTimebaseMode() && activeDs < dsets.size()) {
            o.key("pht");
            o.open('[');
            for(std::size_t p = 0; p < dsets[activeDs].masks.size() && p < 4U; ++p) {
                const std::uint32_t pm = dsets[activeDs].masks[p];
                std::size_t pri = m.selectedChannelIndex();
                if((pm & (1U << pri)) == 0U) {
                    bool foundAnalog = false;
                    for(std::size_t c = 0; c < kChannelCount; ++c) {
                        if((pm & (1U << c)) != 0U) { pri = c; foundAnalog = true; break; }
                    }
                    if(!foundAnalog && (pm & (1U << kChannelCount)) != 0U) {
                        pri = kChannelCount;
                    }
                }
                o.item();
                o.open('[');
                for(int i = 1; i < 10; ++i) strItem(o, m.horizontalTickLabelFor(pri, i).view());
                o.close(']');
            }
            o.close(']');
        }

        if(m.toastState().visible) {
            o.key("toast");
            trStr(o, m.toastState().text.view());
        }

        const auto& bus = m.busConfig();
        o.key("bus"); o.open('{');
        o.key("on"); o.boolean(bus.enabled);
        o.key("type"); o.str(busProtocolName(bus.protocol));
        o.key("src"); o.open('[');
        for(std::size_t i = 0; i < bus.sourceCount; ++i) {
            o.item(); o.num(bus.sources[i] + 1);
        }
        o.close(']');
        o.key("baud"); o.num(bus.baudRate);
        o.key("mv"); o.real(static_cast<double>(bus.thresholdMv), 3);
        o.key("hys"); o.real(static_cast<double>(bus.hysteresisMv), 3);
        o.key("auto"); o.boolean(bus.autoBaud);
        o.key("order"); o.num(static_cast<int>(bus.bitOrder));
        o.key("pol"); o.num(bus.polarity);
        o.key("sample"); o.real(static_cast<double>(bus.samplePoint), 4);
        o.key("fmt"); o.num(bus.displayFormat);
        o.key("mode"); o.num(static_cast<int>(bus.searchMode));
        o.key("value"); o.num(bus.searchValue);
        o.key("demo"); o.boolean(bus.demo);
        o.key("length"); o.num(bus.linLength);
        o.key("page"); o.num(static_cast<long long>(m.busEventPage() + 1u));
        o.key("pages"); o.num(static_cast<long long>(m.busEventPageCount()));
        o.key("busy"); o.boolean(m.busSearchActive());
        o.key("exhausted"); o.boolean(m.busSearchExhausted());
        if(m.busSearchMatch()) {
            o.key("match"); o.num(m.busSearchMatch()->startSample);
        }
        o.key("events"); o.open('[');
        const double firstTime = m.screenTime(0.0);
        const double screenSpan = m.screenTime(1.0) - firstTime;
        const auto pageFirst = m.busEventPage() * kBusEventPageSize;
        for(std::size_t i = 0; i < m.busEventCount(); ++i) {
            const auto& event = m.busEvents()[i];
            const double start = m.busEventTime(event.startSample);
            const double end = m.busEventTime(event.endSample);
            o.item(); o.open('[');
            o.real(screenSpan > 0.0 ? (start - firstTime) / screenSpan : -1.0, 6);
            o.item(); o.real(screenSpan > 0.0 ? (end - firstTime) / screenSpan : -1.0, 6);
            o.item(); o.str(busEventLabel(event, bus.displayFormat).view());
            o.item(); o.num(busEventColor(event));
            if(i >= pageFirst && i < pageFirst + kBusEventPageSize) {
                o.item(); o.str(format::time(start).view());
                o.item(); o.num(event.errorFlags);
            }
            o.close(']');
        }
        o.close(']'); o.close('}');

        const ResultTableState& rt = m.resultTable();
        o.key("rv"); o.boolean(rt.visible);
        o.key("cursor"); o.boolean(m.cursorsEnabled());
        if(rt.visible && !lite) {
            o.key("rt");
            o.open('[');
            std::size_t shown = 0;
            for(const ResultCell& cell : rt.cells) {
                if(shown++ >= 24U) break;
                o.item();
                o.open('[');
                o.str(cell.first.view());
                o.item();
                o.str(cell.second.view());
                o.close(']');
            }
            o.close(']');
            o.key("mr");
            o.open('[');
            for(const MeasurementResult& r : m.measurementResults()) {
                o.item();
                o.open('{');
                o.key("s"); o.num(static_cast<long long>(r.source));
                o.key("t"); o.num(static_cast<int>(r.type));
                o.key("v"); o.boolean(r.valid);
                o.key("n"); o.num(static_cast<long long>(r.count));
                o.key("c"); o.real(r.current, 9);
                o.key("m"); o.real(r.mean, 9);
                o.key("lo"); o.real(r.minimum, 9);
                o.key("hi"); o.real(r.maximum, 9);
                o.key("sd"); o.real(r.standardDeviation, 9);
                o.close('}');
            }
            o.close(']');
        }

        if(m.menuOpen()) {
            const DialogState& d = m.dialog();
            o.key("dlg");
            o.open('{');
            o.key("t"); trStr(o, d.title.view());
            o.key("tabs");
            o.open('[');
            for(const Text8& t : d.channelTabs) strItem(o, t.view());
            o.close(']');
            o.key("te");
            o.open('[');
            for(const bool e : d.channelTabEnabled) {
                o.item();
                o.boolean(e);
            }
            o.close(']');
            o.key("at"); o.num(d.activeChannelTab);
            o.key("secs");
            o.open('[');
            for(const Text24& s : d.sections) trItem(o, s.view());
            o.close(']');
            o.key("as"); o.num(d.activeSection);
            o.key("act"); o.num(m.activeTile());
            o.key("tiles");
            o.open('[');
            int index = 0;
            for(const DialogTile& t : d.tiles) {
                o.item();
                o.open('{');
                o.key("t"); trStr(o, t.title.view());
                o.key("v"); trStr(o, t.value.view());
                o.key("k"); o.num(static_cast<int>(t.kind));
                o.key("on"); o.boolean(t.on);
                o.key("e"); o.boolean(t.enabled);
                o.key("c"); o.num(t.column);
                o.key("r"); o.num(t.row);
                o.key("cs"); o.num(t.columnSpan);
                o.key("p"); o.num(t.valuePercent);
                if(t.kind == TileKind::Value) {
                    o.key("u"); o.num(static_cast<int>(m.tileUnitKind(index)));
                }
                if(t.kind == TileKind::Dropdown && t.enabled) {
                    const DropdownOptionList opts = m.dropdownOptions(index);
                    o.key("os"); o.num(opts.selected);
                    o.key("o");
                    o.open('[');
                    for(std::size_t i = 0; i < opts.count; ++i) trItem(o, opts.labels[i]);
                    o.close(']');
                }
                o.close('}');
                ++index;
            }
            o.close(']');
            o.close('}');
        }
        o.close('}');
        if(o.ok()) return o.size();
    }
    return 0;
}

} // namespace freescope::amp
