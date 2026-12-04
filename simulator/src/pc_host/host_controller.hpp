#pragma once

#include "pc_host/frame_recorder.hpp"
#include "pc_host/sim_adc_engine.hpp"
#include "pc_host/transport.hpp"
#include "pc_host/usb3_virtual_device.hpp"
#include "scope_model.hpp"
#include "scope_view.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace freescope::pc_host {

/* Orchestrates the "one codebase, dual mode" desktop oscilloscope host:
   - Offline Simulator mode (DeviceMode::Sim): drives local ScopeModel::advance().
   - Live Hardware / Mock mode (Tcp / Mock / Usb3): runs async transport, feeds real frames
     into ScopeModel::ingestExternalCapture(), performs bidirectional ControlSync, manages
     lossless raw frame recording, and publishes a compact status badge to ScopeView. */
class HostController {
public:
    explicit HostController(TransportConfig config);
    ~HostController();

    HostController(const HostController&) = delete;
    HostController& operator=(const HostController&) = delete;

    void attach(ScopeModel& model, ScopeView& view);
    void tick(ScopeModel& model, ScopeView& view, double dtSeconds);
    void shutdown(ScopeModel& model);

    void toggleLiveMode(ScopeModel& model, ScopeView& view);
    void toggleRecording(ScopeView& view);
    void setMode(DeviceMode mode, ScopeModel& model, ScopeView& view);
    void setHostIp(std::string_view ip, ScopeModel& model, ScopeView& view);
    void setUsb3Target(std::string_view target, ScopeModel& model, ScopeView& view);
    void startUsb3DeepExport(ScopeView& view, const std::string& binPath = "freescope-10m.bin",
                             const std::string& csvPath = "freescope-10m.csv");
    void simulateUsb3HotUnplug(ScopeView& view, int detachMs = 250);
    void reconnect(ScopeModel& model, ScopeView& view);
    bool isUsb3Exporting() const { return exportRunning_.load(std::memory_order_acquire); }
    std::string usb3ExportStatus() const;

    bool isLiveMode() const { return activeMode_ != DeviceMode::Sim; }
    DeviceMode activeMode() const { return activeMode_; }
    std::uint64_t ingestedFrameCount() const { return ingestedFrames_; }
    TransportStats transportStats() const;
    HostBadgeState badgeState() const { return badge_; }

private:
    struct ControlSnapshot {
        bool running = true;
        CaptureMode captureMode = CaptureMode::Auto;
        double secondsPerDivision = 1e-6;
        double horizontalPosDivs = 0.0;
        std::size_t triggerSource = 0;
        double triggerLevelVolts = 0.0;
        TriggerSlope triggerSlope = TriggerSlope::Rising;
        TriggerType triggerType = TriggerType::Edge;
        MemoryDepth memoryDepth = MemoryDepth::Auto;
        std::uint8_t manualSampleRateIndex = 0;
        SpectrumFftSize spectrumFftSize = SpectrumFftSize::Pts1024;
        SpectrumWindow spectrumWindow = SpectrumWindow::Hann;
        SpectrumAvgMode spectrumAvgMode = SpectrumAvgMode::Off;
        int spectrumSpanIndex = 3;
        AcquisitionMode acqMode = AcquisitionMode::Sample;
        PersistenceMode persistence = PersistenceMode::Off;
        TraceStyle traceStyle = TraceStyle::Vectors;
        int intensity = 100;
        bool xyMode = false;
        std::uint32_t autoSetGen = 0;
        std::size_t selectedChannel = 0;
        std::uint32_t refGen = 0;
        bool refValid = false;
        bool refEnabled = false;
        std::size_t refChannel = 0;
        std::size_t refSource = 0;
        bool mathEnabled = false;
        MathOperation mathOp = MathOperation::Add;
        bool chinese = false;
        std::array<bool, kChannelCount> chEnabled{};
        std::array<double, kChannelCount> chVoltsPerDiv{};
        std::array<double, kChannelCount> chOffsetVolts{};
        std::array<Coupling, kChannelCount> chCoupling{};
        std::array<bool, kChannelCount> chInvert{};
        std::array<int, kChannelCount> chProbeIndex{};
        std::array<double, kChannelCount> chTimebaseSec{};
        std::array<std::string, kChannelCount> chLabel{};
        std::array<std::uint16_t, kChannelCount> chLabelX{};
        std::array<std::uint16_t, kChannelCount> chLabelY{};
    };

    static ControlSnapshot captureSnapshot(const ScopeModel& model);
    void startActiveTransport(ScopeModel& model);
    void stopActiveTransport(ScopeModel& model);
    void joinAsyncTasks();
    void applyRemoteStateToModel(ScopeModel& model, const RemoteScopeState& remote);
    void syncModelChangesToDevice(const ScopeModel& model);
    void pushBadgeToView(ScopeView& view);

    TransportConfig config_;
    std::string usb3Target_ = "virtual://ch32-v3";
    DeviceMode activeMode_ = DeviceMode::Sim;
    DeviceMode liveTargetMode_ = DeviceMode::Tcp;

    std::shared_ptr<ITransport> transport_;
    SimAdcEngine simAdc_;
    FrameRecorder recorder_;
    std::thread exportThread_;
    std::atomic<bool> exportRunning_{false};
    std::atomic<bool> cancelExport_{false};
    std::thread unplugThread_;
    std::atomic<bool> unplugRunning_{false};
    std::atomic<bool> stopUnplug_{false};
    mutable std::mutex exportMutex_;
    std::string exportStatus_;
    std::string unplugStatus_;
    std::optional<DeepExportResult> exportCheckpoint_;
    std::string exportBinPath_;
    std::string exportCsvPath_;

    /* Double-buffered frame storage so pointers given to ScopeModel::ingestExternalCapture()
       stay valid until the next frame replaces them. */
    std::unique_ptr<DecodedWaveFrame> activeFrame_;
    std::unique_ptr<DecodedWaveFrame> pendingFrame_;

    ControlSnapshot lastSynced_{};
    std::uint64_t lastSyncedRevision_ = 0;
    std::uint64_t lastRemoteStateVersion_ = 0;
    std::uint64_t lastConnectionEpoch_ = 0;
    std::uint32_t lastRemoteRefGen_ = 0;
    bool lastRemoteRefWasAuthoritative_ = false;
    bool connectedFrameIngested_ = false;
    bool pendingRemoteRefCapture_ = false;
    bool pendingRemoteRefEnabled_ = false;
    std::size_t pendingRemoteRefChannel_ = 0;
    std::size_t pendingRemoteRefSource_ = 0;
    std::uint32_t pendingRemoteRefGen_ = 0;
    double secondsSinceUserEdit_ = 10.0;
    double badgeRefreshAccum_ = 0.0;

    std::uint64_t ingestedFrames_ = 0;
    std::uint64_t displaySkippedFrames_ = 0;
    std::uint64_t badgeRevision_ = 0;
    HostBadgeState badge_{};
};

} // namespace freescope::pc_host
