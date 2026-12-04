#include "pc_host/sim_adc_engine.hpp"

#include "../../../zynq/c4/capture_pipeline.hpp"
#include "../../../zynq/c4/deep_memory.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>

namespace freescope::pc_host {

struct SimAdcEngine::HistoryRing {
    static constexpr std::size_t kCapacity = 16u;
    static constexpr std::size_t kMaxPoints = 4096u;
    struct Slot {
        std::uint64_t frameIndex = 0u;
        ExternalCaptureView view{};
        std::int16_t samples[kChannelCount][kMaxPoints]{};
    };
    Slot slots[kCapacity]{};
    std::uint64_t seq = 0u;
};

namespace {

c4::DeepTriggerConfig buildDeepTriggerConfig(const ScopeModel& m)
{
    c4::DeepTriggerConfig cfg{};
    cfg.type = m.triggerType();
    cfg.slope = m.triggerSlope();
    cfg.pulseCondition = m.pulseCondition();
    cfg.pulseWidthSeconds = m.pulseWidthSeconds();
    cfg.levelVolts = m.triggerLevelVolts();
    cfg.lowerVolts = m.triggerLowerLevelVolts();
    cfg.upperVolts = m.triggerUpperLevelVolts();
    cfg.source = m.triggerSource();
    cfg.captureMode = m.captureMode();
    cfg.injectDemoGlitch = false;
    cfg.requestedSampleRateHz = m.manualSampleRateHz();
    cfg.maxSampleRateHz = m.maxAdcSampleRateHz();
    return cfg;
}

} // namespace

SimAdcEngine::SimAdcEngine() = default;
SimAdcEngine::~SimAdcEngine() = default;

bool SimAdcEngine::ensureInitialized()
{
    if(initialized_) {
        return true;
    }
    if(!c4::initializeCapturePipeline(dsp::AdcMode::Quad) || !c4::prepareCaptureSlots()) {
        return false;
    }
    bankA_.reset(new (std::nothrow) c4::DeepMemoryStorage());
    bankB_.reset(new (std::nothrow) c4::DeepMemoryStorage());
    historyRing_.reset(new (std::nothrow) HistoryRing());
    if(bankA_) {
        (void)c4::deepMemoryPool().attach(bankA_.get(), bankB_.get());
    }
    initialized_ = true;
    return true;
}

void SimAdcEngine::pushHistoryFrame(const ExternalCaptureView& src, ScopeModel& model)
{
    if(!historyRing_ || src.channelCount == 0u) {
        return;
    }
    const std::uint64_t nextSeq = ++historyRing_->seq;
    auto& slot = historyRing_->slots[(nextSeq - 1u) % HistoryRing::kCapacity];
    slot.frameIndex = nextSeq;
    slot.view = src;
    slot.view.channelCount = std::min<std::size_t>(src.channelCount, kChannelCount);
    for(std::size_t ch = 0u; ch < slot.view.channelCount; ++ch) {
        const auto& sCh = src.channels[ch];
        auto& dCh = slot.view.channels[ch];
        dCh = sCh;
        dCh.maximumSamples = nullptr;
        if(sCh.samples == nullptr || sCh.sampleCount == 0u) {
            dCh.samples = slot.samples[ch];
            dCh.sampleCount = 0u;
            continue;
        }
        if(sCh.sampleCount <= HistoryRing::kMaxPoints) {
            std::memcpy(slot.samples[ch], sCh.samples, sCh.sampleCount * sizeof(std::int16_t));
            dCh.samples = slot.samples[ch];
            dCh.sampleCount = sCh.sampleCount;
        } else {
            const std::size_t stride = std::max<std::size_t>(1u, sCh.sampleCount / HistoryRing::kMaxPoints);
            const std::size_t outCount = std::min<std::size_t>(HistoryRing::kMaxPoints, sCh.sampleCount / stride);
            for(std::size_t i = 0u; i < outCount; ++i) {
                slot.samples[ch][i] = sCh.samples[i * stride];
            }
            dCh.samples = slot.samples[ch];
            dCh.sampleCount = outCount;
            dCh.sampleRateHz = sCh.sampleRateHz / static_cast<double>(stride);
            dCh.firstSample = sCh.firstSample / static_cast<std::int64_t>(stride);
        }
    }
    const std::uint64_t oldest = nextSeq > HistoryRing::kCapacity
                                     ? (nextSeq - HistoryRing::kCapacity + 1u)
                                     : 1u;
    model.setExternalHistoryRange(oldest, nextSeq, nextSeq);
}

bool SimAdcEngine::selectHistoryFrame(std::uint64_t frameIndex, ScopeModel& model)
{
    if(!historyRing_ || frameIndex == 0u) {
        return false;
    }
    for(std::size_t i = 0u; i < HistoryRing::kCapacity; ++i) {
        auto& slot = historyRing_->slots[i];
        if(slot.frameIndex == frameIndex && slot.view.channelCount > 0u) {
            historyBrowseActive_ = true;
            ExternalCaptureView v = slot.view;
            v.revision = ++deepRevision_;
            return model.ingestExternalCapture(v);
        }
    }
    return false;
}

double SimAdcEngine::maxActiveTimebase(const ScopeModel& m)
{
    double maxTb = 0.0;
    for(std::size_t ch = 0u; ch < kChannelCount; ++ch) {
        if(m.channels()[ch].enabled) {
            maxTb = std::max(maxTb, m.channelSecondsPerDivision(ch));
        }
    }
    return maxTb > 0.0 ? maxTb : m.secondsPerDivision();
}

std::size_t SimAdcEngine::effectiveTargetDepth(const ScopeModel& m)
{
    std::size_t depth = m.targetRecordLength();
    if(m.memoryDepth() == MemoryDepth::Auto && m.spectrumEnabled()) {
        const std::size_t fftPts = m.spectrumFftPointCount();
        if(fftPts > depth) {
            depth = fftPts;
        }
    }
    return depth;
}

std::uint64_t SimAdcEngine::computeTriggerConfigHash(const ScopeModel& m)
{
    std::uint64_t h = 1469598103934665603ULL;
    auto mix = [&](std::uint64_t v) {
        h ^= v;
        h *= 1099511628211ULL;
    };
    mix(static_cast<std::uint64_t>(m.triggerType()));
    mix(static_cast<std::uint64_t>(m.triggerSlope()));
    mix(static_cast<std::uint64_t>(m.pulseCondition()));
    mix(static_cast<std::uint64_t>(std::llround(m.pulseWidthSeconds() * 1e12)));
    mix(static_cast<std::uint64_t>(std::llround(m.triggerLevelVolts() * 1e6)));
    mix(static_cast<std::uint64_t>(std::llround(m.triggerLowerLevelVolts() * 1e6)));
    mix(static_cast<std::uint64_t>(std::llround(m.triggerUpperLevelVolts() * 1e6)));
    mix(static_cast<std::uint64_t>(m.triggerSource()));
    mix(static_cast<std::uint64_t>(m.captureMode()));
    mix(static_cast<std::uint64_t>(m.manualSampleRateIndex()));
    mix(static_cast<std::uint64_t>(std::llround(m.maxAdcSampleRateHz())));
    return h;
}

bool SimAdcEngine::wantDeepCapture(const ScopeModel& m) const
{
    const std::size_t targetDepth = effectiveTargetDepth(m);
    const double tb = maxActiveTimebase(m);
    const double shallowSpan = static_cast<double>(c4::kCapturePoints) / 250.0e6;
    const bool nonDefaultTrigger =
        (m.triggerType() != TriggerType::Edge) ||
        (m.triggerSource() != 0u) ||
        (m.triggerSlope() != TriggerSlope::Rising) ||
        (std::fabs(m.triggerLevelVolts()) > 1e-6) ||
        (m.captureMode() != CaptureMode::Auto);
    const bool customRate = (m.manualSampleRateIndex() != 0u) || (m.maxAdcSampleRateHz() > 250.0e6);
    return c4::deepMemoryPool().attached() &&
           ((targetDepth > c4::kCapturePoints) || (10.0 * tb > shallowSpan) || nonDefaultTrigger || customRate);
}

void SimAdcEngine::prepareAutoSet(ScopeModel& model)
{
    singleShotArmed_ = false;
    const ExternalCaptureView* cur = model.externalCapture();
    if(cur != nullptr && cur->channelCount > 0u && cur->channels[0].sampleRateHz < 249.0e6) {
        deepModeActive_ = false;
        captureIndex_ = 0u;
        c4::deepMemoryPool().cancelStaging();
        (void)model.ingestExternalCapture(c4::captureSlot(0u).view);
    }
    deepConfigDirty_ = true;
}

void SimAdcEngine::activate(ScopeModel& model)
{
    if(!ensureInitialized()) {
        return;
    }
    active_ = true;
    boundModel_ = &model;
    deepModeActive_ = false;
    deepConfigDirty_ = true;
    singleShotArmed_ = (model.captureMode() == CaptureMode::Single && model.isRunning());
    prevCaptureMode_ = model.captureMode();
    prevRunning_ = model.isRunning();
    rollPhaseSec_ = 0.0;
    rollSampleOffset_ = 0u;

    model.setPreAutoSetHook(
        [](void* ctx) {
            auto* self = static_cast<SimAdcEngine*>(ctx);
            if(self != nullptr && self->boundModel_ != nullptr) {
                self->prepareAutoSet(*self->boundModel_);
            }
        },
        this);
    model.setExternalHistoryHook(
        [](std::uint64_t frameIdx, void* ctx) -> bool {
            auto* self = static_cast<SimAdcEngine*>(ctx);
            return (self != nullptr && self->boundModel_ != nullptr)
                       ? self->selectHistoryFrame(frameIdx, *self->boundModel_)
                       : false;
        },
        this);
    historyBrowseActive_ = false;
    if(historyRing_) {
        historyRing_->seq = 0u;
        for(auto& s : historyRing_->slots) s.frameIndex = 0u;
    }

    /* Immediately ingest a coherent real-ADC frame so frame 0 (including headless --capture) is populated. */
    if(wantDeepCapture(model)) {
        const std::size_t depth = effectiveTargetDepth(model);
        const double tb = maxActiveTimebase(model);
        const auto cfg = buildDeepTriggerConfig(model);
        if(c4::deepMemoryPool().captureSimulated(depth, tb, ++deepRevision_, cfg, elapsedSeconds_)) {
            deepModeActive_ = true;
            deepConfigDirty_ = false;
            deepLastDepth_ = depth;
            deepLastTb_ = tb;
            deepLastTrigHash_ = computeTriggerConfigHash(model);
            ExternalCaptureView v = c4::deepMemoryPool().captureView();
            v.rollSampleOffset = rollSampleOffset_;
            (void)model.ingestExternalCapture(v);
            pushHistoryFrame(v, model);
            return;
        }
    }
    ExternalCaptureView v = c4::captureSlot(captureIndex_).view;
    v.rollSampleOffset = rollSampleOffset_;
    (void)model.ingestExternalCapture(v);
    pushHistoryFrame(v, model);
}

void SimAdcEngine::deactivate(ScopeModel& model)
{
    if(!active_) {
        return;
    }
    active_ = false;
    boundModel_ = nullptr;
    singleShotArmed_ = false;
    historyBrowseActive_ = false;
    c4::deepMemoryPool().cancelStaging();
    model.setPreAutoSetHook(nullptr, nullptr);
    model.setExternalHistoryHook(nullptr, nullptr);
    model.clearExternalCapture();
}

void SimAdcEngine::updateRollOffset(ScopeModel& model, double dtSeconds)
{
    const ExternalCaptureView* active = model.externalCapture();
    const std::size_t sampleCount = (active != nullptr && active->channelCount > 0u)
                                        ? active->channels[0].sampleCount
                                        : 0u;
    const double fs = (active != nullptr && active->channelCount > 0u && active->channels[0].sampleRateHz > 0.0)
                          ? active->channels[0].sampleRateHz
                          : 250.0e6;
    const double recordDur = (sampleCount > 0u)
                                 ? std::max(1e-6, static_cast<double>(sampleCount) / fs)
                                 : 1.0;
    const double maxTb = maxActiveTimebase(model);

    if(model.isRunning() && maxTb >= 100e-3) {
        const double dt = std::clamp(dtSeconds, 0.0, 0.25);
        rollPhaseSec_ = std::fmod(rollPhaseSec_ + dt, recordDur);
        if(rollPhaseSec_ < 0.0) rollPhaseSec_ += recordDur;
    } else if(maxTb < 100e-3) {
        rollPhaseSec_ = 0.0;
    }

    if(maxTb >= 100e-3 && sampleCount > 0u) {
        const double rawSamples = std::fmod(rollPhaseSec_, recordDur) * fs;
        rollSampleOffset_ = static_cast<std::size_t>(std::llround(std::max(0.0, rawSamples))) % sampleCount;
    } else {
        rollSampleOffset_ = 0u;
    }
    model.setExternalRollSampleOffset(rollSampleOffset_);
}

void SimAdcEngine::tick(ScopeModel& model, double dtSeconds)
{
    if(!active_) {
        activate(model);
        if(!active_) {
            return;
        }
    }
    if(std::isfinite(dtSeconds) && dtSeconds > 0.0) {
        elapsedSeconds_ += std::min(dtSeconds, 0.25);
    }

    const CaptureMode mode = model.captureMode();
    const bool running = model.isRunning();
    if(mode == CaptureMode::Single && running &&
       (prevCaptureMode_ != CaptureMode::Single || !prevRunning_)) {
        singleShotArmed_ = true;
        singleArmedRev_ = c4::deepMemoryPool().revision();
        deepConfigDirty_ = true;
    } else if(!running) {
        singleShotArmed_ = false;
    }
    prevCaptureMode_ = mode;
    prevRunning_ = running;

    updateRollOffset(model, dtSeconds);

    if(!running && !singleShotArmed_) {
        if(c4::deepMemoryPool().captureInProgress()) {
            c4::deepMemoryPool().cancelStaging();
        }
        return;
    }
    historyBrowseActive_ = false;

    const std::size_t targetDepth = effectiveTargetDepth(model);
    const double tb = maxActiveTimebase(model);
    const std::uint64_t trigHash = computeTriggerConfigHash(model);
    const bool wantDeep = wantDeepCapture(model);

    if(!wantDeep) {
        if(c4::deepMemoryPool().captureInProgress()) {
            c4::deepMemoryPool().cancelStaging();
        }
        deepModeActive_ = false;
        deepConfigDirty_ = false;
        deepLastDepth_ = targetDepth;
        deepLastTb_ = tb;
        deepLastTrigHash_ = trigHash;
        ++captureIndex_;
        ExternalCaptureView v = c4::captureSlot(captureIndex_).view;
        v.rollSampleOffset = rollSampleOffset_;
        (void)model.ingestExternalCapture(v);
        pushHistoryFrame(v, model);
        if(singleShotArmed_) {
            singleShotArmed_ = false;
            if(model.isRunning()) {
                model.dispatch(UiAction::RunStop);
                prevRunning_ = model.isRunning();
            }
        }
        return;
    }

    const bool cfgChanged = deepConfigDirty_ ||
                            (targetDepth != deepLastDepth_) ||
                            (std::fabs(tb - deepLastTb_) > tb * 1e-6) ||
                            (trigHash != deepLastTrigHash_);
    const std::uint32_t cadence = targetDepth >= 10000000u ? 90u :
                                  (targetDepth >= 1048576u ? 18u :
                                   (targetDepth >= 65536u ? 4u : 2u));

    if(cfgChanged && c4::deepMemoryPool().captureInProgress()) {
        c4::deepMemoryPool().cancelStaging();
    }
    if(!c4::deepMemoryPool().captureInProgress()) {
        const bool needShot = (!deepModeActive_) || cfgChanged || singleShotArmed_ || (++deepTickCounter_ >= cadence);
        if(!needShot) {
            return;
        }
        deepTickCounter_ = 0u;
        deepConfigDirty_ = false;
        deepLastDepth_ = targetDepth;
        deepLastTb_ = tb;
        deepLastTrigHash_ = trigHash;
        const auto trigCfg = buildDeepTriggerConfig(model);
        if(!c4::deepMemoryPool().beginChunkedCapture(
               targetDepth, tb, ++deepRevision_, trigCfg, elapsedSeconds_)) {
            return;
        }
    }

    /* 262k samples/tick keeps PC UI smooth at 60 FPS even during 10 Mpts 4-ch captures. */
    constexpr std::size_t kPcChunkSamples = 262144u;
    if(c4::deepMemoryPool().stepChunkedCapture(kPcChunkSamples)) {
        deepModeActive_ = true;
        ExternalCaptureView v = c4::deepMemoryPool().captureView();
        v.rollSampleOffset = rollSampleOffset_;
        (void)model.ingestExternalCapture(v);
        pushHistoryFrame(v, model);
        if(singleShotArmed_ && c4::deepMemoryPool().revision() > singleArmedRev_) {
            singleShotArmed_ = false;
            if(model.isRunning()) {
                model.dispatch(UiAction::RunStop);
                prevRunning_ = model.isRunning();
            }
        }
    }
}

} // namespace freescope::pc_host
