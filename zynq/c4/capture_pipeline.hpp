#pragma once

#include "scope_model.hpp"

#include "acquisition.hpp"

#include <cstddef>
#include <cstdint>

namespace freescope::c4 {

constexpr std::size_t kCaptureSlotCount = 16;
constexpr std::size_t kCapturePoints = 4096;

struct CaptureSlot {
    std::int16_t samples[dsp::kMaxChannels][kCapturePoints]{};
    ExternalCaptureView view{};
    std::uint64_t sourceRevision = 0;
    std::uint32_t adc_sim_us = 0;
};

bool initializeCapturePipeline(dsp::AdcMode mode);
bool prepareCaptureSlots();
bool processLiveCapture(CaptureSlot& output, std::uint32_t maximumBeats,
                        bool calculateMeasurements = true);
const CaptureSlot& captureSlot(std::size_t index);
std::size_t captureChannelCount();
std::uint64_t capturePipelineBeats();

} // namespace freescope::c4
