// Strict Sprint 1 Golden Evaluator: tests freescope::dsp (measurements + spectrum),
// freescope::ScopeModel (all 12 measurements + rawMeasurements + stateLevels + coupling/probe/peak),
// and freescope::calculateFft() against NumPy/SciPy ground truth.

#include "measurements.hpp"
#include "spectrum.hpp"
#include "scope_model.hpp"
#include "core_fft.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using namespace freescope;

static void printNum(const char* key, double v, bool valid, bool comma = true)
{
    if(!valid || std::isnan(v)) {
        std::printf("\"%s\":null%s", key, comma ? "," : "");
    } else if(std::isinf(v)) {
        std::printf("\"%s\":\"%s\"%s", key, v > 0 ? "inf" : "-inf", comma ? "," : "");
    } else {
        std::printf("\"%s\":%.12g%s", key, v, comma ? "," : "");
    }
}

static void runScopeMetrics(ScopeModel& model, double smVals[12], bool smValid[12])
{
    for(int mt = 0; mt < 12; ++mt) {
        model.clearMeasurementItems();
        model.addMeasurementItem(0, static_cast<MeasurementType>(mt));
        const auto& res = model.measurementResults();
        smValid[mt] = !res.empty() && res[0].valid;
        smVals[mt] = smValid[mt] ? res[0].current : 0.0;
    }
}

int main()
{
    std::string line;
    std::vector<std::int16_t> bufA, bufB;
    std::vector<double> re(16384), im(16384);
    std::vector<float> bins(8193);
    std::printf("{\"results\":[\n");
    bool first = true;
    while(std::getline(std::cin, line)) {
        if(line.empty()) continue;
        std::istringstream iss(line);
        std::string kind, name;
        double fs = 0.0, vpc = 0.0, off = 0.0;
        std::size_t n = 0;
        iss >> kind >> name >> fs >> vpc >> off >> n;
        if(!first) std::printf(",\n");
        first = false;
        if(kind == "SINGLE") {
            bufA.resize(n);
            for(std::size_t i = 0; i < n; ++i) { int v = 0; iss >> v; bufA[i] = static_cast<std::int16_t>(v); }
            dsp::WaveformView w{{bufA.data(), bufA.size()}, {vpc, off}, 1.0 / fs, 0.0};
            auto t0 = std::chrono::steady_clock::now();
            dsp::Measurements m{};
            constexpr int kIters = 100;
            for(int it = 0; it < kIters; ++it) m = dsp::measure(w);
            auto t1 = std::chrono::steady_clock::now();
            const double dspUs = std::chrono::duration<double, std::micro>(t1 - t0).count() / kIters;

            ScopeModel model;
            ExternalCaptureView ext{};
            ext.channelCount = 1;
            ext.triggerTimeSeconds = static_cast<double>(n / 2) / fs;
            ext.revision = 1;
            ext.channels[0].samples = bufA.data();
            ext.channels[0].sampleCount = bufA.size();
            ext.channels[0].firstSample = 0;
            ext.channels[0].sampleRateHz = fs;
            ext.channels[0].voltsPerCode = vpc;
            ext.channels[0].offsetVolts = off;
            model.setTimebaseSecondsPerDivision((static_cast<double>(n) / fs) / 10.0);
            model.ingestExternalCapture(ext);

            double smVals[12]{};
            bool smValid[12]{};
            runScopeMetrics(model, smVals, smValid);
            const auto smRaw = model.rawMeasurements(0);
            const auto smLevels = model.stateLevels(0);

            bool hasSpec = false;
            double specFundHz = 0.0, specFundDbv = 0.0, specThd = 0.0, specSnr = 0.0, specSinad = 0.0, specEnob = 0.0, specUs = 0.0;
            bool hasSimFft = false;
            double simDcDbv = 0.0, simBin1Dbv = 0.0, simFundDbv = 0.0;
            if(n >= 64 && n <= 16384 && (n & (n - 1)) == 0) {
                auto s0 = std::chrono::steady_clock::now();
                dsp::SpectrumView sv{};
                for(int it = 0; it < 50; ++it) {
                    sv = dsp::computeSpectrum({bufA.data(), n}, {vpc, off}, fs,
                                              dsp::SpectrumWindow::Hann,
                                              {re.data(), n}, {im.data(), n},
                                              {bins.data(), n / 2 + 1});
                }
                auto s1 = std::chrono::steady_clock::now();
                specUs = std::chrono::duration<double, std::micro>(s1 - s0).count() / 50.0;
                const auto sm = dsp::spectralMetrics(sv);
                if(sm.valid && sm.fundamental.valid) {
                    hasSpec = true;
                    specFundHz = sm.fundamental.frequencyHz;
                    specFundDbv = dsp::spectrumValue(sm.fundamental.vrms, dsp::SpectrumUnit::Dbv);
                    specThd = sm.thdDb;
                    specSnr = sm.snrDb;
                    specSinad = sm.sinadDb;
                    specEnob = sm.enob;
                }
                if(n == 4096) {
                    // Test ScopeModel calculateFft (kFftSize=1024 over full 4096-sample span -> exact bin 32!)
                    double simBins[kFftMagnitudeBinCount]{};
                    SpectrumAxis axis{};
                    // Span exactly 1024*(4/fs) = 4096/fs so bin 32 is coherent!
                    // Note: ScopeModel snaps timebase to table; use direct 1024-sample exact capture window at 200 ns/div (2us = 500 samples)
                    // Or even better: set capture sampleRate so 1024 samples span 10*200ns = 2us -> exact coherent bin 32!
                    ScopeModel fftModel;
                    ExternalCaptureView fext = ext;
                    fext.channels[0].sampleRateHz = static_cast<double>(n) / (fftModel.secondsPerDivision() * 10.0);
                    fext.triggerTimeSeconds = static_cast<double>(n / 2) / fext.channels[0].sampleRateHz;
                    fftModel.ingestExternalCapture(fext);
                    if(calculateFft(fftModel, simBins, kFftMagnitudeBinCount, axis)) {
                        hasSimFft = true;
                        simDcDbv = simBins[0];
                        simBin1Dbv = simBins[1];
                        simFundDbv = simBins[32];
                    }
                }
            }

            std::printf("{\"name\":\"%s\",\"dsp_us\":%.2f,\"spec_us\":%.2f,\"dsp\":{", name.c_str(), dspUs, specUs);
            printNum("frequency_hz", m.frequency.value, m.frequency.valid);
            printNum("period_s", m.period.value, m.period.valid);
            printNum("vpp_v", m.vpp.value, m.vpp.valid);
            printNum("vmax_v", m.vmax.value, m.vmax.valid);
            printNum("vmin_v", m.vmin.value, m.vmin.valid);
            printNum("vtop_v", m.vtop.value, m.vtop.valid);
            printNum("vbase_v", m.vbase.value, m.vbase.valid);
            printNum("vamp_v", m.vamp.value, m.vamp.valid);
            printNum("raw_mean_v", m.mean.value, m.mean.valid);
            printNum("raw_rms_v", m.rms.value, m.rms.valid);
            printNum("mean_v", m.cycleMean.valid ? m.cycleMean.value : m.mean.value, m.cycleMean.valid || m.mean.valid);
            printNum("rms_v", m.cycleRms.valid ? m.cycleRms.value : m.rms.value, m.cycleRms.valid || m.rms.valid);
            printNum("rise_s", m.riseTime.value, m.riseTime.valid);
            printNum("fall_s", m.fallTime.value, m.fallTime.valid);
            printNum("duty_pct", m.posDuty.value, m.posDuty.valid);
            printNum("overshoot_pos_pct", m.overshootPosPct.value, m.overshootPosPct.valid);
            std::printf("\"flags\":%u},\"scope_model\":{", static_cast<unsigned>(m.flags));
            printNum("frequency_hz", smVals[0], smValid[0]);
            printNum("period_s", smVals[1], smValid[1]);
            printNum("vpp_v", smVals[2], smValid[2]);
            printNum("vmax_v", smVals[3], smValid[3]);
            printNum("vmin_v", smVals[4], smValid[4]);
            printNum("vamp_v", smVals[5], smValid[5]);
            printNum("vtop_v", smLevels.topVolts, smLevels.valid);
            printNum("vbase_v", smLevels.baseVolts, smLevels.valid);
            printNum("rms_v", smVals[6], smValid[6]);
            printNum("mean_v", smVals[7], smValid[7]);
            printNum("raw_rms_v", smRaw.rmsVolts, true);
            printNum("raw_mean_v", smRaw.meanVolts, true);
            printNum("rise_s", smVals[8], smValid[8]);
            printNum("fall_s", smVals[9], smValid[9]);
            printNum("duty_pct", smVals[10] * 100.0, smValid[10], false);
            std::printf("}");
            if(hasSpec) {
                std::printf(",\"spectrum\":{");
                printNum("fund_hz", specFundHz, true);
                printNum("fund_rms_dbv", specFundDbv, true);
                printNum("thd_db", specThd, true);
                printNum("snr_db", specSnr, true);
                printNum("sinad_db", specSinad, true);
                printNum("enob", specEnob, true, false);
                std::printf("}");
            }
            if(hasSimFft) {
                std::printf(",\"sim_fft\":{");
                printNum("dc_dbv", simDcDbv, true);
                printNum("bin1_dbv", simBin1Dbv, true);
                printNum("fund_dbv", simFundDbv, true, false);
                std::printf("}");
            }
            std::printf("}");
        } else if(kind == "PEAK") {
            bufA.resize(n);
            bufB.resize(n);
            for(std::size_t i = 0; i < n; ++i) { int v = 0; iss >> v; bufA[i] = static_cast<std::int16_t>(v); }
            for(std::size_t i = 0; i < n; ++i) { int v = 0; iss >> v; bufB[i] = static_cast<std::int16_t>(v); }
            ScopeModel model;
            ExternalCaptureView ext{};
            ext.channelCount = 1;
            ext.revision = 1;
            ext.channels[0].samples = bufA.data();
            ext.channels[0].maximumSamples = bufB.data();
            ext.channels[0].sampleCount = n;
            ext.channels[0].sampleRateHz = fs;
            ext.channels[0].voltsPerCode = vpc;
            ext.channels[0].offsetVolts = off;
            model.ingestExternalCapture(ext);
            double smVals[12]{}; bool smValid[12]{};
            runScopeMetrics(model, smVals, smValid);
            std::printf("{\"name\":\"%s\",\"scope_model\":{", name.c_str());
            printNum("vpp_v", smVals[2], smValid[2]);
            printNum("vmax_v", smVals[3], smValid[3]);
            printNum("vmin_v", smVals[4], smValid[4], false);
            std::printf("}}");
        } else if(kind == "CHCFG") {
            std::string coup; int inv = 0, pidx = 0;
            iss >> coup >> inv >> pidx;
            bufA.resize(n);
            for(std::size_t i = 0; i < n; ++i) { int v = 0; iss >> v; bufA[i] = static_cast<std::int16_t>(v); }
            ScopeModel model;
            // Configure CH1: Coupling, Invert, Probe via Vertical dialog controls
            auto findTile = [](const ScopeModel& m, std::string_view title) -> int {
                const auto& tiles = m.dialog().tiles;
                for(std::size_t idx = 0; idx < tiles.size(); ++idx) {
                    if(tiles[idx].title == title) return static_cast<int>(idx);
                }
                return -1;
            };
            model.dispatch(UiAction::SelectPage, static_cast<int>(MenuPage::Vertical));
            const int coupIdx = findTile(model, "Coupling");
            const int invIdx = findTile(model, "Invert channel");
            if(coup == "AC" && coupIdx >= 0) model.selectDropdownOption(coupIdx, 1);
            else if(coup == "GND" && coupIdx >= 0) model.selectDropdownOption(coupIdx, 2);
            if(inv && invIdx >= 0) model.dispatch(UiAction::TileActivate, invIdx, 0);
            if(pidx > 0) {
                model.dispatch(UiAction::SelectSection, 2); // Probe section
                model.selectDropdownOption(0, pidx); // Probe ratio
            }
            ExternalCaptureView ext{};
            ext.channelCount = 1;
            ext.triggerTimeSeconds = static_cast<double>(n / 2) / fs;
            ext.revision = 1;
            ext.channels[0].samples = bufA.data();
            ext.channels[0].sampleCount = n;
            ext.channels[0].sampleRateHz = fs;
            ext.channels[0].voltsPerCode = vpc;
            ext.channels[0].offsetVolts = off;
            model.ingestExternalCapture(ext);
            double smVals[12]{}; bool smValid[12]{};
            runScopeMetrics(model, smVals, smValid);
            // Also verify sampleAnalogVoltage reflects AC coupling!
            double sSum = 0.0;
            for(std::size_t i = 0; i < n; ++i) {
                const double tSample = (static_cast<double>(i) / fs) - ext.triggerTimeSeconds;
                sSum += model.sampleVoltage(0, tSample);
            }
            const double sMean = sSum / static_cast<double>(n);
            std::printf("{\"name\":\"%s\",\"scope_model\":{", name.c_str());
            printNum("vpp_v", smVals[2], smValid[2]);
            printNum("vmax_v", smVals[3], smValid[3]);
            printNum("vmin_v", smVals[4], smValid[4]);
            printNum("rms_v", smVals[6], smValid[6]);
            printNum("mean_v", smVals[7], smValid[7]);
            printNum("sample_mean_v", sMean, true, false);
            std::printf("}}");
        } else if(kind == "BIN1") {
            bufA.resize(n);
            for(std::size_t i = 0; i < n; ++i) { int v = 0; iss >> v; bufA[i] = static_cast<std::int16_t>(v); }
            const auto sv = dsp::computeSpectrum({bufA.data(), n}, {vpc, off}, fs,
                                                 dsp::SpectrumWindow::Hann,
                                                 {re.data(), n}, {im.data(), n},
                                                 {bins.data(), n / 2 + 1});
            const auto sm = dsp::spectralMetrics(sv);
            std::printf("{\"name\":\"%s\",\"spec_valid\":%s}", name.c_str(), sm.valid ? "true" : "false");
        } else if(kind == "EXTREME") {
            bufA.resize(n);
            for(std::size_t i = 0; i < n; ++i) { int v = 0; iss >> v; bufA[i] = static_cast<std::int16_t>(v); }
            dsp::WaveformView w{{bufA.data(), n}, {vpc, off}, 1.0 / fs, 0.0};
            const auto m = dsp::measure(w);
            const auto sv = dsp::computeSpectrum({bufA.data(), n}, {vpc, off}, fs,
                                                 dsp::SpectrumWindow::Hann,
                                                 {re.data(), n}, {im.data(), n},
                                                 {bins.data(), n / 2 + 1});
            ScopeModel model;
            ExternalCaptureView ext{};
            ext.channelCount = 1; ext.revision = 1;
            ext.channels[0].samples = bufA.data(); ext.channels[0].sampleCount = n;
            ext.channels[0].sampleRateHz = fs; ext.channels[0].voltsPerCode = vpc; ext.channels[0].offsetVolts = off;
            const bool accepted = model.ingestExternalCapture(ext);
            std::printf("{\"name\":\"%s\",\"dsp_invalid\":%s,\"spec_invalid\":%s,\"ingest_rejected\":%s}",
                        name.c_str(), (!m.vpp.valid) ? "true" : "false",
                        (sv.bins.data == nullptr) ? "true" : "false",
                        (!accepted) ? "true" : "false");
        } else if(kind == "PAIR") {
            bufA.resize(n); bufB.resize(n);
            for(std::size_t i = 0; i < n; ++i) { int v = 0; iss >> v; bufA[i] = static_cast<std::int16_t>(v); }
            for(std::size_t i = 0; i < n; ++i) { int v = 0; iss >> v; bufB[i] = static_cast<std::int16_t>(v); }
            dsp::WaveformView wa{{bufA.data(), n}, {vpc, off}, 1.0 / fs, 0.0};
            dsp::WaveformView wb{{bufB.data(), n}, {vpc, off}, 1.0 / fs, 0.0};
            const auto ct = dsp::measureChannelTiming(wa, wb, true);
            std::printf("{\"name\":\"%s\",\"pair\":{", name.c_str());
            printNum("delay_s", ct.delay.value, ct.delay.valid);
            printNum("phase_deg", ct.phaseDegrees.value, ct.phaseDegrees.valid, false);
            std::printf("}}");
        }
    }
    std::printf("\n]}\n");
    return 0;
}
