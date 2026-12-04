#pragma once

#include "scope_model.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>

namespace freescope::c4 {
struct DeepMemoryStorage;
}

namespace freescope::pc_host {

/* Runs the exact Zynq-7020 HMCAD1511 8-bit ADC + 200 MHz Bessel4 front-end + DDR3-equivalent
   DeepMemoryPool (4k..10Mpts) directly inside PC SIM mode so the desktop simulator matches
   the on-board Zynq-7020 display, quantization floor, FFT, deep memory, triggers, and Roll 1:1. */
class SimAdcEngine {
public:
    SimAdcEngine();
    ~SimAdcEngine();

    SimAdcEngine(const SimAdcEngine&) = delete;
    SimAdcEngine& operator=(const SimAdcEngine&) = delete;

    void activate(ScopeModel& model);
    void deactivate(ScopeModel& model);
    void tick(ScopeModel& model, double dtSeconds);

private:
    bool ensureInitialized();
    void prepareAutoSet(ScopeModel& model);
    static double maxActiveTimebase(const ScopeModel& model);
    static std::size_t effectiveTargetDepth(const ScopeModel& model);
    static std::uint64_t computeTriggerConfigHash(const ScopeModel& model);
    bool wantDeepCapture(const ScopeModel& model) const;
    void updateRollOffset(ScopeModel& model, double dtSeconds);
    void pushHistoryFrame(const ExternalCaptureView& view, ScopeModel& model);
    bool selectHistoryFrame(std::uint64_t frameIndex, ScopeModel& model);

    struct HistoryRing;

    bool initialized_ = false;
    bool active_ = false;
    bool deepModeActive_ = false;
    bool deepConfigDirty_ = false;
    bool singleShotArmed_ = false;
    bool historyBrowseActive_ = false;
    CaptureMode prevCaptureMode_ = CaptureMode::Auto;
    bool prevRunning_ = true;

    std::size_t deepLastDepth_ = 0u;
    double deepLastTb_ = 0.0;
    std::uint64_t deepLastTrigHash_ = 0u;
    std::uint64_t deepRevision_ = 1000u;
    std::uint32_t deepTickCounter_ = 0u;
    std::uint32_t captureIndex_ = 0u;
    std::uint64_t singleArmedRev_ = 0u;

    double elapsedSeconds_ = 0.0;
    double rollPhaseSec_ = 0.0;
    std::size_t rollSampleOffset_ = 0u;

    ScopeModel* boundModel_ = nullptr;
    std::unique_ptr<c4::DeepMemoryStorage> bankA_;
    std::unique_ptr<c4::DeepMemoryStorage> bankB_;
    std::unique_ptr<HistoryRing> historyRing_;
};

} // namespace freescope::pc_host
