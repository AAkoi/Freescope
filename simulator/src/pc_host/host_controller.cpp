#include "pc_host/host_controller.hpp"
#include "pc_host/usb3_transport.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>

namespace freescope::pc_host {
namespace {

constexpr std::array<double, kTimebaseCount> kModelTimebases{
    20e-9, 50e-9, 100e-9, 200e-9, 500e-9, 1e-6,
    2e-6, 5e-6, 10e-6, 20e-6, 50e-6, 100e-6,
    200e-6, 500e-6, 1e-3, 2e-3, 5e-3, 10e-3,
    20e-3, 50e-3, 100e-3, 200e-3, 500e-3,
};
constexpr std::array<double, 9> kModelVoltsPerDiv{
    0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 5.0,
};

template<std::size_t N>
double snapToNearest(double value, const std::array<double, N>& table)
{
    double best = table[0];
    double bestErr = std::abs(std::log(table[0] / std::max(value, 1e-12)));
    for(std::size_t i = 1; i < N; ++i) {
        const double err = std::abs(std::log(table[i] / std::max(value, 1e-12)));
        if(err < bestErr) {
            bestErr = err;
            best = table[i];
        }
    }
    return best;
}

double probeScaleOf(int probeRatioIndex)
{
    static constexpr double kScales[4] = {1.0, 10.0, 100.0, 1000.0};
    return kScales[static_cast<std::size_t>(std::clamp(probeRatioIndex, 0, 3))];
}

int probeIndexFromRatio(std::uint16_t ratio)
{
    if(ratio >= 1000) return 3;
    if(ratio >= 100) return 2;
    if(ratio >= 10) return 1;
    return 0;
}

double effectiveChannelOffsetVolts(const ChannelState& ch)
{
    return (ch.offsetVolts + ch.offsetDivisions * ch.voltsPerDivision) * probeScaleOf(ch.probeRatioIndex);
}

void setVerticalDropdownInModel(ScopeModel& model, std::size_t ch, int section,
                                std::string_view tileTitle, int optionIndex)
{
    const bool wasOpen = model.menuOpen();
    const MenuPage prevPage = model.page();
    const std::size_t prevCh = model.selectedChannelIndex();
    model.dispatch(UiAction::SelectChannel, static_cast<int>(ch));
    model.dispatch(UiAction::SelectPage, static_cast<int>(MenuPage::Vertical));
    model.dispatch(UiAction::SelectSection, section);
    const auto& tiles = model.dialog().tiles;
    for(std::size_t i = 0; i < tiles.size(); ++i) {
        if(tiles[i].title.view() == tileTitle) {
            (void)model.selectDropdownOption(static_cast<int>(i), optionIndex);
            break;
        }
    }
    if(prevCh != ch) model.dispatch(UiAction::SelectChannel, static_cast<int>(prevCh));
    if(wasOpen) model.dispatch(UiAction::SelectPage, static_cast<int>(prevPage));
    else if(model.menuOpen()) model.dispatch(UiAction::CloseMenu);
}

void setVerticalInvertInModel(ScopeModel& model, std::size_t ch, bool requested)
{
    if(model.channels()[ch].invert == requested) return;
    const bool wasOpen = model.menuOpen();
    const MenuPage prevPage = model.page();
    const std::size_t prevCh = model.selectedChannelIndex();
    model.dispatch(UiAction::SelectChannel, static_cast<int>(ch));
    model.dispatch(UiAction::SelectPage, static_cast<int>(MenuPage::Vertical));
    model.dispatch(UiAction::SelectSection, 0);
    const auto& tiles = model.dialog().tiles;
    for(std::size_t i = 0; i < tiles.size(); ++i) {
        if(tiles[i].title.view() == "Invert channel") {
            model.dispatch(UiAction::TileActivate, static_cast<int>(i), 1);
            break;
        }
    }
    if(prevCh != ch) model.dispatch(UiAction::SelectChannel, static_cast<int>(prevCh));
    if(wasOpen) model.dispatch(UiAction::SelectPage, static_cast<int>(prevPage));
    else if(model.menuOpen()) model.dispatch(UiAction::CloseMenu);
}

bool nearlyEqual(double a, double b, double relTol = 1e-4, double absTol = 1e-6)
{
    return std::abs(a - b) <= std::max(absTol, relTol * std::max(std::abs(a), std::abs(b)));
}

} // namespace

static bool isUsb3Uri(std::string_view s)
{
    return s.rfind("virtual://", 0) == 0 || s.rfind("usb3://", 0) == 0;
}

HostController::HostController(TransportConfig config)
    : config_(std::move(config)),
      usb3Target_((config_.mode == DeviceMode::Usb3 && !config_.host.empty())
                      ? config_.host
                      : (isUsb3Uri(config_.host) ? config_.host : std::string("virtual://ch32-v3"))),
      activeMode_(config_.mode),
      liveTargetMode_(config_.mode == DeviceMode::Sim ? DeviceMode::Tcp : config_.mode),
      activeFrame_(std::make_unique<DecodedWaveFrame>()),
      pendingFrame_(std::make_unique<DecodedWaveFrame>())
{
    /* Never leave a USB3 URI inside TCP config_.host so switching USB3 -> TCP uses a valid IPv4 default. */
    if(isUsb3Uri(config_.host)) {
        config_.host = "192.168.2.1";
    }
}

HostController::~HostController()
{
    joinAsyncTasks();
    recorder_.stop();
    if(transport_) {
        transport_->setRecorder(nullptr);
        transport_->stop();
        transport_.reset();
    }
}

void HostController::joinAsyncTasks()
{
    stopUnplug_.store(true, std::memory_order_release);
    cancelExport_.store(true, std::memory_order_release);
    if(unplugThread_.joinable()) {
        unplugThread_.join();
    }
    unplugRunning_.store(false, std::memory_order_release);
    if(exportThread_.joinable()) {
        exportThread_.join();
    }
    exportRunning_.store(false, std::memory_order_release);
    cancelExport_.store(false, std::memory_order_release);
    stopUnplug_.store(false, std::memory_order_release);
}

HostController::ControlSnapshot HostController::captureSnapshot(const ScopeModel& model)
{
    ControlSnapshot snap{};
    snap.running = model.isRunning();
    snap.captureMode = model.captureMode();
    snap.secondsPerDivision = model.secondsPerDivision();
    snap.triggerSource = model.triggerSource();
    snap.triggerLevelVolts = model.triggerLevelVolts();
    snap.triggerSlope = model.triggerSlope();
    const auto& channels = model.channels();
    for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
        snap.chEnabled[ch] = channels[ch].enabled;
        snap.chVoltsPerDiv[ch] = channels[ch].voltsPerDivision * probeScaleOf(channels[ch].probeRatioIndex);
        snap.chOffsetVolts[ch] = effectiveChannelOffsetVolts(channels[ch]);
        snap.chCoupling[ch] = channels[ch].coupling;
        snap.chInvert[ch] = channels[ch].invert;
        snap.chProbeIndex[ch] = channels[ch].probeRatioIndex;
    }
    return snap;
}

void HostController::attach(ScopeModel& model, ScopeView& view)
{
    lastSynced_ = captureSnapshot(model);
    lastSyncedRevision_ = model.revision();
    lastRemoteStateVersion_ = 0;

    if(activeMode_ != DeviceMode::Sim) {
        startActiveTransport(model);
        if(!config_.recordPath.empty()) {
            recorder_.start(config_.recordPath);
        }
    }
    pushBadgeToView(view);
}

void HostController::startActiveTransport(ScopeModel& model)
{
    TransportConfig cfg = config_;
    cfg.mode = activeMode_;
    if(activeMode_ == DeviceMode::Usb3) {
        cfg.host = usb3Target_;
    }
    transport_ = std::shared_ptr<ITransport>(createTransport(cfg).release());
    lastRemoteStateVersion_ = 0;
    lastSynced_ = captureSnapshot(model);
    lastSyncedRevision_ = model.revision();
    if(transport_) {
        transport_->setFallbackScaling(lastSynced_.chVoltsPerDiv,
                                       lastSynced_.secondsPerDivision, 100.0e6);
        transport_->setRecorder(&recorder_);
        transport_->start();
    }
}

void HostController::stopActiveTransport(ScopeModel& model)
{
    joinAsyncTasks();
    recorder_.stop();
    if(transport_) {
        transport_->setRecorder(nullptr);
        transport_->stop();
        transport_.reset();
    }
    model.clearExternalCapture();
    lastRemoteStateVersion_ = 0;
    lastSynced_ = captureSnapshot(model);
    lastSyncedRevision_ = model.revision();
}

void HostController::shutdown(ScopeModel& model)
{
    stopActiveTransport(model);
}

void HostController::toggleLiveMode(ScopeModel& model, ScopeView& view)
{
    if(activeMode_ == DeviceMode::Sim) {
        activeMode_ = liveTargetMode_;
        startActiveTransport(model);
    }
    else {
        stopActiveTransport(model);
        {
            std::lock_guard<std::mutex> lock(exportMutex_);
            exportCheckpoint_.reset();
            unplugStatus_.clear();
        }
        activeMode_ = DeviceMode::Sim;
    }
    pushBadgeToView(view);
}

void HostController::toggleRecording(ScopeView& view)
{
    if(activeMode_ == DeviceMode::Sim) {
        return;
    }
    if(recorder_.isRecording()) {
        recorder_.stop();
    }
    else {
        const std::string target =
            config_.recordPath.empty() ? std::string("freescope-capture.fsw") : config_.recordPath;
        recorder_.start(target);
    }
    pushBadgeToView(view);
}

void HostController::setMode(DeviceMode mode, ScopeModel& model, ScopeView& view)
{
    if(mode == activeMode_) {
        pushBadgeToView(view);
        return;
    }
    stopActiveTransport(model);
    if(mode != DeviceMode::Usb3) {
        std::lock_guard<std::mutex> lock(exportMutex_);
        exportCheckpoint_.reset();
        unplugStatus_.clear();
    }
    activeMode_ = mode;
    if(mode != DeviceMode::Sim) {
        liveTargetMode_ = mode;
        config_.mode = mode;
        startActiveTransport(model);
    }
    pushBadgeToView(view);
}

void HostController::setHostIp(std::string_view ip, ScopeModel& model, ScopeView& view)
{
    std::string trimmed(ip);
    while(!trimmed.empty() && (trimmed.front() == ' ' || trimmed.front() == '\t')) trimmed.erase(trimmed.begin());
    while(!trimmed.empty() && (trimmed.back() == ' ' || trimmed.back() == '\t')) trimmed.pop_back();
    if(trimmed.empty()) return;
    config_.host = trimmed;
    if(activeMode_ == DeviceMode::Tcp) {
        stopActiveTransport(model);
        startActiveTransport(model);
    }
    pushBadgeToView(view);
}

void HostController::setUsb3Target(std::string_view target, ScopeModel& model, ScopeView& view)
{
    std::string trimmed(target);
    while(!trimmed.empty() && (trimmed.front() == ' ' || trimmed.front() == '\t')) trimmed.erase(trimmed.begin());
    while(!trimmed.empty() && (trimmed.back() == ' ' || trimmed.back() == '\t')) trimmed.pop_back();
    if(trimmed.empty()) return;
    usb3Target_ = trimmed;
    if(activeMode_ == DeviceMode::Usb3) {
        stopActiveTransport(model);
    }
    {
        std::lock_guard<std::mutex> lock(exportMutex_);
        exportStatus_.clear();
        unplugStatus_.clear();
        exportCheckpoint_.reset();
    }
    if(activeMode_ == DeviceMode::Usb3) {
        startActiveTransport(model);
    }
    pushBadgeToView(view);
}

std::string HostController::usb3ExportStatus() const
{
    std::lock_guard<std::mutex> lock(exportMutex_);
    if(!exportStatus_.empty()) return exportStatus_;
    return unplugStatus_;
}

void HostController::startUsb3DeepExport(ScopeView& view, const std::string& binPath,
                                         const std::string& csvPath)
{
    if(activeMode_ != DeviceMode::Usb3 || !transport_) {
        return;
    }
    auto usb3 = std::dynamic_pointer_cast<Usb3Transport>(transport_);
    if(!usb3 || usb3->state() != TransportState::Connected) {
        {
            std::lock_guard<std::mutex> lock(exportMutex_);
            exportStatus_ = "10M export requires active USB3 connection";
        }
        pushBadgeToView(view);
        return;
    }
    if(exportRunning_.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    if(exportThread_.joinable()) {
        exportThread_.join();
    }
    cancelExport_.store(false, std::memory_order_release);

    std::optional<DeepExportResult> resumeSeed;
    {
        std::lock_guard<std::mutex> lock(exportMutex_);
        if(exportCheckpoint_.has_value() && exportBinPath_ == binPath && exportCsvPath_ == csvPath) {
            resumeSeed = exportCheckpoint_;
            exportStatus_ = "Resuming 10 Mpts FSDX from checkpoint...";
        }
        else {
            exportCheckpoint_.reset();
            exportBinPath_ = binPath;
            exportCsvPath_ = csvPath;
            exportStatus_ = "Exporting 10 Mpts FSDX (.bin/.csv)...";
        }
    }
    pushBadgeToView(view);

    exportThread_ = std::thread([this, usb3, binPath, csvPath, resumeSeed]() mutable {
        DeepExportRequest req{};
        req.transferId = 1U;
        req.channelMask = 0x01U;
        req.sampleFormat = 1U;
        req.totalPoints = 10000000U;
        req.chunkPoints = 65536U;
        req.creditWindow = 8U;
        DeepExportResult* seedPtr = resumeSeed.has_value() ? &(*resumeSeed) : nullptr;
        const DeepExportResult res = usb3->exportDeepMemory(req, seedPtr, binPath, csvPath, 1024U, &cancelExport_);
        char msg[160]{};
        if(res.completed && res.crcMatched) {
            std::snprintf(msg, sizeof(msg), "10M OK: %.1f MB · CRC=0x%08X · %.0f MiB/s (loopback)",
                          static_cast<double>(res.totalBytes) / (1024.0 * 1024.0),
                          static_cast<unsigned>(res.runningCrc32),
                          res.loopbackMiBps);
        }
        else if(res.interrupted) {
            std::snprintf(msg, sizeof(msg), "10M paused at %u/%u pts (click Resume 10M)",
                          static_cast<unsigned>(res.verifiedPoints),
                          static_cast<unsigned>(req.totalPoints));
        }
        else {
            std::snprintf(msg, sizeof(msg), "10M export failed (io=%d crc=%d)",
                          res.ioError ? 1 : 0, res.crcMatched ? 1 : 0);
        }
        {
            std::lock_guard<std::mutex> lock(exportMutex_);
            exportStatus_ = msg;
            if(res.interrupted && !res.completed && !res.ioError && res.verifiedPoints > 0U) {
                exportCheckpoint_ = res;
            }
            else {
                exportCheckpoint_.reset();
            }
        }
        exportRunning_.store(false, std::memory_order_release);
    });
}

void HostController::simulateUsb3HotUnplug(ScopeView& view, int detachMs)
{
    if(activeMode_ != DeviceMode::Usb3 || !transport_) {
        return;
    }
    auto usb3 = std::dynamic_pointer_cast<Usb3Transport>(transport_);
    if(!usb3 || !usb3->isVirtualBackend()) {
        return;
    }
    if(unplugRunning_.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    if(unplugThread_.joinable()) {
        unplugThread_.join();
    }
    {
        std::lock_guard<std::mutex> lock(exportMutex_);
        unplugStatus_ = "Simulating USB3 hot-unplug (waiting worker reconnect)...";
    }
    pushBadgeToView(view);

    const int clampedMs = std::clamp(detachMs, 50, 2000);
    unplugThread_ = std::thread([this, usb3, clampedMs]() {
        (void)usb3->setVirtualAttached(false);
        int waited = 0;
        while(waited < clampedMs && !stopUnplug_.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            waited += 25;
        }
        (void)usb3->setVirtualAttached(true);
        {
            std::lock_guard<std::mutex> lock(exportMutex_);
            if(!stopUnplug_.load(std::memory_order_acquire)) {
                unplugStatus_ = "Virtual USB3 reattached (link status synced from worker)";
            }
            else {
                unplugStatus_.clear();
            }
        }
        unplugRunning_.store(false, std::memory_order_release);
    });
}

void HostController::reconnect(ScopeModel& model, ScopeView& view)
{
    if(activeMode_ == DeviceMode::Sim) {
        activeMode_ = liveTargetMode_;
        config_.mode = activeMode_;
    }
    else {
        stopActiveTransport(model);
    }
    startActiveTransport(model);
    pushBadgeToView(view);
}

void HostController::applyRemoteStateToModel(ScopeModel& model, const RemoteScopeState& remote)
{
    if(!remote.valid) return;

    const bool wantRunning = (remote.acqMode != 0);
    if(model.isRunning() != wantRunning) {
        model.dispatch(UiAction::RunStop);
    }
    if(remote.timebaseNsDiv > 0) {
        const double snappedTb = snapToNearest(static_cast<double>(remote.timebaseNsDiv) * 1e-9, kModelTimebases);
        (void)model.setTimebaseSecondsPerDivision(snappedTb);
    }
    if(remote.trigSource < kChannelCount && model.triggerSource() != remote.trigSource) {
        model.setTriggerSource(remote.trigSource);
    }
    const TriggerSlope wantSlope = remote.trigEdge == 1 ? TriggerSlope::Falling
                                                        : (remote.trigEdge == 2 ? TriggerSlope::Both : TriggerSlope::Rising);
    if(model.triggerSlope() != wantSlope) {
        model.configureTrigger(model.triggerType(), wantSlope,
                               model.pulseCondition(), model.pulseWidthSeconds(),
                               model.triggerNoiseReject());
    }
    for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
        const auto& rch = remote.channels[ch];
        if(model.channels()[ch].enabled != rch.enabled) {
            model.dispatch(UiAction::ToggleChannel, static_cast<int>(ch));
        }
        const int wantProbeIdx = probeIndexFromRatio(rch.probeRatio);
        if(model.channels()[ch].probeRatioIndex != wantProbeIdx) {
            setVerticalDropdownInModel(model, ch, 2, "Attenuation", wantProbeIdx);
        }
        const Coupling wantCoup = rch.coupling == 1 ? Coupling::AC : (rch.coupling == 2 ? Coupling::GND : Coupling::DC);
        if(model.channels()[ch].coupling != wantCoup) {
            setVerticalDropdownInModel(model, ch, 0, "Coupling", static_cast<int>(rch.coupling));
        }
        if(model.channels()[ch].invert != rch.invert) {
            setVerticalInvertInModel(model, ch, rch.invert);
        }
        const double probe = probeScaleOf(model.channels()[ch].probeRatioIndex);
        if(rch.voltsPerDivMv > 0) {
            const double rawV = (static_cast<double>(rch.voltsPerDivMv) * 1e-3) / probe;
            const double snappedV = snapToNearest(rawV, kModelVoltsPerDiv);
            (void)model.setChannelVoltsPerDivision(ch, snappedV);
        }
        const double effVDiv = model.channels()[ch].voltsPerDivision * probe;
        if(effVDiv > 0.0) {
            const double offDivs = (static_cast<double>(rch.offsetMv) * 1e-3) / effVDiv;
            if(!nearlyEqual(model.channels()[ch].offsetDivisions, offDivs, 1e-3, 1e-3)) {
                model.setChannelOffsetDivisions(ch, offDivs);
            }
        }
    }
    const double trigV = static_cast<double>(remote.trigLevelMv) * 1e-3;
    if(!nearlyEqual(model.triggerLevelVolts(), trigV)) {
        model.setTriggerLevelVolts(trigV);
    }

    lastSynced_ = captureSnapshot(model);
    lastSyncedRevision_ = model.revision();
}

void HostController::syncModelChangesToDevice(const ScopeModel& model)
{
    if(!transport_ || model.revision() == lastSyncedRevision_) {
        return;
    }
    const ControlSnapshot cur = captureSnapshot(model);
    secondsSinceUserEdit_ = 0.0;

    transport_->setFallbackScaling(cur.chVoltsPerDiv, cur.secondsPerDivision, 100.0e6);

    if(cur.running != lastSynced_.running || cur.captureMode != lastSynced_.captureMode) {
        if(!cur.running) {
            transport_->enqueueCommand("ACQ:MODE STOP");
        }
        else if(cur.captureMode == CaptureMode::Single) {
            transport_->enqueueCommand("ACQ:MODE SINGLE");
        }
        else {
            transport_->enqueueCommand("ACQ:MODE RUN");
        }
    }

    if(!nearlyEqual(cur.secondsPerDivision, lastSynced_.secondsPerDivision)) {
        const long nsDiv = std::clamp(
            static_cast<long>(std::lround(cur.secondsPerDivision * 1e9)), 20L, 500000000L);
        transport_->enqueueCommand("TIM:SCALE " + std::to_string(nsDiv));
    }

    if(cur.triggerSource != lastSynced_.triggerSource) {
        const unsigned src = static_cast<unsigned>(std::min<std::size_t>(cur.triggerSource, 3) + 1);
        transport_->enqueueCommand("TRIG:SOUR " + std::to_string(src));
    }

    if(!nearlyEqual(cur.triggerLevelVolts, lastSynced_.triggerLevelVolts)) {
        const long mv = std::clamp(
            static_cast<long>(std::lround(cur.triggerLevelVolts * 1000.0)), -10000L, 10000L);
        transport_->enqueueCommand("TRIG:LEVEL " + std::to_string(mv));
    }

    if(cur.triggerSlope != lastSynced_.triggerSlope) {
        const char* edge = cur.triggerSlope == TriggerSlope::Falling ? "TRIG:EDGE FALL"
                                                                     : (cur.triggerSlope == TriggerSlope::Both ? "TRIG:EDGE BOTH" : "TRIG:EDGE RISE");
        transport_->enqueueCommand(edge);
    }

    for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
        const std::string prefix = "CH" + std::to_string(ch + 1);
        if(cur.chEnabled[ch] != lastSynced_.chEnabled[ch]) {
            transport_->enqueueCommand(prefix + (cur.chEnabled[ch] ? ":STATE ON" : ":STATE OFF"));
        }
        if(cur.chProbeIndex[ch] != lastSynced_.chProbeIndex[ch]) {
            static constexpr int kProbes[4] = {1, 10, 100, 1000};
            transport_->enqueueCommand(prefix + ":PROBE " +
                                       std::to_string(kProbes[std::clamp(cur.chProbeIndex[ch], 0, 3)]));
        }
        if(cur.chCoupling[ch] != lastSynced_.chCoupling[ch]) {
            const char* cStr = cur.chCoupling[ch] == Coupling::AC ? ":COUP AC"
                                                                  : (cur.chCoupling[ch] == Coupling::GND ? ":COUP GND" : ":COUP DC");
            transport_->enqueueCommand(prefix + cStr);
        }
        if(cur.chInvert[ch] != lastSynced_.chInvert[ch]) {
            transport_->enqueueCommand(prefix + (cur.chInvert[ch] ? ":INV ON" : ":INV OFF"));
        }
        if(!nearlyEqual(cur.chVoltsPerDiv[ch], lastSynced_.chVoltsPerDiv[ch])) {
            const long mv = std::clamp(
                static_cast<long>(std::lround(cur.chVoltsPerDiv[ch] * 1000.0)), 10L, 5000000L);
            transport_->enqueueCommand(prefix + ":SCALE " + std::to_string(mv));
        }
        if(!nearlyEqual(cur.chOffsetVolts[ch], lastSynced_.chOffsetVolts[ch])) {
            const long mv = std::clamp(
                static_cast<long>(std::lround(cur.chOffsetVolts[ch] * 1000.0)), -5000000L, 5000000L);
            transport_->enqueueCommand(prefix + ":OFFSET " + std::to_string(mv));
        }
    }

    lastSynced_ = cur;
    lastSyncedRevision_ = model.revision();
}

void HostController::tick(ScopeModel& model, ScopeView& view, double dtSeconds)
{
    secondsSinceUserEdit_ += dtSeconds;
    badgeRefreshAccum_ += dtSeconds;

    if(activeMode_ == DeviceMode::Sim) {
        model.advance(dtSeconds);
        if(badgeRefreshAccum_ >= 0.5) {
            badgeRefreshAccum_ = 0.0;
            pushBadgeToView(view);
        }
        return;
    }

    /* Live mode: sync local UI edits to remote hardware, then pull remote state & newest frame. */
    syncModelChangesToDevice(model);

    if(transport_) {
        const TransportStats st = transport_->stats();
        if(st.remoteState.valid && st.remoteStateVersion != lastRemoteStateVersion_ &&
           (lastRemoteStateVersion_ == 0 || secondsSinceUserEdit_ >= 0.5)) {
            applyRemoteStateToModel(model, st.remoteState);
            lastRemoteStateVersion_ = st.remoteStateVersion;
        }

        if(transport_->popLatestFrame(*pendingFrame_, displaySkippedFrames_)) {
            if(model.isRunning() || ingestedFrames_ == 0) {
                std::swap(activeFrame_, pendingFrame_);
                ExternalCaptureView ext{};
                ext.channelCount = kChannelCount;
                ext.triggerTimeSeconds = activeFrame_->triggerTimeSeconds;
                ext.revision = ++ingestedFrames_;
                for(std::size_t ch = 0; ch < kChannelCount; ++ch) {
                    auto& dst = ext.channels[ch];
                    dst.samples = activeFrame_->samplesQ88[ch].data();
                    dst.maximumSamples = nullptr;
                    dst.sampleCount = std::max<std::size_t>(1, activeFrame_->pointsPerChannel);
                    dst.firstSample = 0;
                    dst.sampleRateHz = activeFrame_->effectiveSampleRateHz;
                    dst.voltsPerCode = activeFrame_->voltsPerCode[ch] > 0.0
                                           ? activeFrame_->voltsPerCode[ch]
                                           : (5.0 * model.channels()[ch].voltsPerDivision / 125.0);
                    const double probe = probeScaleOf(model.channels()[ch].probeRatioIndex);
                    /* Zynq AMP V1 stream encodes screen-space divisions (with offsetDivisions baked in);
                       undo the baked screen shift so true Volts & displayDivisions() never double-offset. */
                    dst.offsetVolts = activeFrame_->hasMetaV2
                                          ? activeFrame_->offsetVolts[ch]
                                          : (-model.channels()[ch].offsetDivisions *
                                             model.channels()[ch].voltsPerDivision * probe);
                    dst.measurements = activeFrame_->measurements[ch];
                }
                (void)model.ingestExternalCapture(ext);
            }
        }
    }

    if(badgeRefreshAccum_ >= 0.2) {
        badgeRefreshAccum_ = 0.0;
        pushBadgeToView(view);
    }
}

TransportStats HostController::transportStats() const
{
    if(transport_) return transport_->stats();
    TransportStats s{};
    s.state = TransportState::Disconnected;
    s.modeLabel = "SIM";
    s.endpoint = "offline";
    return s;
}

void HostController::pushBadgeToView(ScopeView& view)
{
    HostBadgeState next{};
    next.visible = true;
    next.liveMode = (activeMode_ != DeviceMode::Sim);
    next.recording = recorder_.isRecording();
    next.canRecord = next.liveMode;
    next.modeIndex = activeMode_ == DeviceMode::Sim ? 0
                                                    : (activeMode_ == DeviceMode::Mock ? 1 : (activeMode_ == DeviceMode::Tcp ? 2 : 3));
    next.hostIp = config_.host;
    next.ctrlPort = config_.ctrlPort;
    next.dataPort = config_.dataPort;
    next.recordPath = config_.recordPath.empty() ? std::string("freescope-capture.fsw") : config_.recordPath;
    next.usb3Target = usb3Target_;
    next.usb3Exporting = exportRunning_.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> lock(exportMutex_);
        next.usb3ExportResumable = exportCheckpoint_.has_value();
        next.usb3ExportText = (unplugRunning_.load(std::memory_order_acquire) && !unplugStatus_.empty())
                                  ? unplugStatus_
                                  : (!exportStatus_.empty() ? exportStatus_ : unplugStatus_);
    }

    if(!next.liveMode) {
        next.connected = false;
        next.warning = false;
        next.modeLabel = "SIM";
        next.detailText = std::string("Offline | Click for ") + deviceModeName(liveTargetMode_);
        next.idnText = "Offline Local Simulator";
        next.statsText = "Local synthetic waveforms · Click TCP/Mock/USB3 to connect";
    }
    else {
        const TransportStats st = transportStats();
        auto usb3 = (activeMode_ == DeviceMode::Usb3)
                        ? std::dynamic_pointer_cast<Usb3Transport>(transport_)
                        : nullptr;
        next.usb3CanExport = (usb3 != nullptr && st.state == TransportState::Connected);
        next.usb3CanSimulateUnplug =
            (usb3 != nullptr && usb3->isVirtualBackend() && !unplugRunning_.load(std::memory_order_acquire));
        if(activeMode_ == DeviceMode::Usb3 && next.usb3ExportText.empty()) {
            next.usb3ExportText = next.usb3CanExport
                                      ? "FSDX 10 Mpts resumable export ready (.bin + .csv)"
                                      : "Select Virtual CH32 v3 to stream/export without hardware";
        }
        next.modeLabel = st.modeLabel.empty() ? deviceModeName(activeMode_) : st.modeLabel;
        next.idnText = st.deviceIdn.empty() ? (st.endpoint.empty() ? config_.host : st.endpoint) : st.deviceIdn;
        char sbuf[180]{};
        if(st.seqGaps > 0) {
            std::snprintf(sbuf, sizeof(sbuf), "%.0f FPS · %.2f MB/s · Rx %llu · Drop %llu · Gap %llu",
                          st.measuredFps, st.measuredMbps / 8.0,
                          static_cast<unsigned long long>(st.rxFrames),
                          static_cast<unsigned long long>(st.droppedFrames),
                          static_cast<unsigned long long>(st.seqGaps));
        }
        else {
            std::snprintf(sbuf, sizeof(sbuf), "%.0f FPS · %.2f MB/s · Rx %llu · Drop %llu · CRC %llu",
                          st.measuredFps, st.measuredMbps / 8.0,
                          static_cast<unsigned long long>(st.rxFrames),
                          static_cast<unsigned long long>(st.droppedFrames),
                          static_cast<unsigned long long>(st.crcErrors));
        }
        next.statsText = sbuf;
        char buf[160]{};
        if(st.state == TransportState::Connected) {
            next.connected = true;
            next.warning = false;
            const double mbPerSec = st.measuredMbps / 8.0;
            if(next.recording) {
                std::snprintf(buf, sizeof(buf), "%s | %.0f FPS | %.2f MB/s | REC %llu",
                              activeMode_ == DeviceMode::Tcp ? config_.host.c_str() : st.endpoint.c_str(),
                              st.measuredFps, mbPerSec,
                              static_cast<unsigned long long>(recorder_.framesWritten()));
            }
            else if(st.crcErrors > 0 || st.droppedFrames > 0) {
                std::snprintf(buf, sizeof(buf), "%s | %.0f FPS | %.2f MB/s | drop=%llu crc=%llu",
                              activeMode_ == DeviceMode::Tcp ? config_.host.c_str() : st.endpoint.c_str(),
                              st.measuredFps, mbPerSec,
                              static_cast<unsigned long long>(st.droppedFrames),
                              static_cast<unsigned long long>(st.crcErrors));
            }
            else {
                std::snprintf(buf, sizeof(buf), "%s | %.0f FPS | %.2f MB/s",
                              activeMode_ == DeviceMode::Tcp ? config_.host.c_str() : st.endpoint.c_str(),
                              st.measuredFps, mbPerSec);
            }
            next.detailText = buf;
        }
        else if(st.state == TransportState::Connecting || st.state == TransportState::Reconnecting) {
            next.connected = false;
            next.warning = true;
            std::snprintf(buf, sizeof(buf), "%s | %s...",
                          activeMode_ == DeviceMode::Tcp ? config_.host.c_str() : st.endpoint.c_str(),
                          st.state == TransportState::Reconnecting ? "Reconnecting" : "Connecting");
            next.detailText = buf;
        }
        else if(st.state == TransportState::Unavailable) {
            next.connected = false;
            next.warning = true;
            next.detailText = "CH32H417WEU6 Reserved (Stage 3)";
        }
        else {
            next.connected = false;
            next.warning = false;
            next.detailText = st.lastError.empty() ? "Disconnected" : st.lastError;
        }
    }

    if(next.visible != badge_.visible || next.liveMode != badge_.liveMode ||
       next.connected != badge_.connected || next.warning != badge_.warning ||
       next.recording != badge_.recording || next.canRecord != badge_.canRecord ||
       next.modeIndex != badge_.modeIndex || next.hostIp != badge_.hostIp ||
       next.idnText != badge_.idnText || next.statsText != badge_.statsText ||
       next.modeLabel != badge_.modeLabel || next.detailText != badge_.detailText ||
       next.usb3Target != badge_.usb3Target || next.usb3Exporting != badge_.usb3Exporting ||
       next.usb3ExportResumable != badge_.usb3ExportResumable ||
       next.usb3CanExport != badge_.usb3CanExport ||
       next.usb3CanSimulateUnplug != badge_.usb3CanSimulateUnplug ||
       next.usb3ExportText != badge_.usb3ExportText) {
        next.revision = ++badgeRevision_;
        badge_ = next;
        view.setHostBadge(badge_);
    }
}

} // namespace freescope::pc_host
