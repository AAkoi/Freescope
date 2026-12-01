#pragma once

#include "c4_results.h"
#include "capture_pipeline.hpp"
#include "rgb565_waveform.hpp"
#include "scope_model.hpp"
#include "scope_view.hpp"

#include <cstdint>

namespace freescope::c4 {

struct WorkloadContext {
    ScopeModel* model = nullptr;
    ScopeView* view = nullptr;
    std::uint16_t* framebuffer = nullptr;
    std::uint16_t* background = nullptr;
    Rgb565WaveformRenderer* waveform_renderer = nullptr;
    FreescopeC4Results* results = nullptr;
    std::uint64_t last_model_revision = 0;
    std::uint32_t last_allocation_count = 0;
    std::uint32_t expected_crc[3]{};
};

std::uint32_t framebufferCrc32(const std::uint16_t* framebuffer);
void runWorkload(WorkloadContext& context);
void writeExpectedCrcHeader(const char* path, const std::uint32_t crc[3],
                            const std::uint16_t* framebuffer);

} // namespace freescope::c4
