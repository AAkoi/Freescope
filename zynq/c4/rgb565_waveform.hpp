#pragma once

#include "scope_model.hpp"
#include "scope_view.hpp"

#include <cstdint>

namespace freescope::c4 {

struct WaveformRenderStats {
    std::uint32_t restoredPixels = 0;
    std::uint32_t drawnPixels = 0;
    std::uint32_t cacheLines = 0;
    std::uint32_t cleanRanges = 0;
    std::uint32_t cache_clean_us = 0;
    bool copiedBackground = false;
};

class Rgb565WaveformRenderer {
public:
    void reset();
    WaveformRenderStats render(const ScopeModel& model, const ScopeView& view,
                               std::uint16_t* framebuffer, std::uint16_t* background,
                               bool fullDiagramRedraw);
    std::uint64_t waveformRevision() const { return waveform_revision_; }

private:
    struct Span {
        std::int16_t first = -1;
        std::int16_t last = -1;
    };

    void cacheBackground(const std::uint16_t* framebuffer, std::uint16_t* background,
                         std::uint64_t revision);
    void clearPhosphor();
    void rebuildPhosphorLut(int intensity);
    void decayPhosphor(std::uint16_t* framebuffer, const std::uint16_t* background,
                       const lv_area_t* global_clips, int global_clip_count,
                       WaveformRenderStats& stats);
    void compositePhosphor(std::uint16_t* framebuffer,
                           const lv_area_t* global_clips, int global_clip_count,
                           WaveformRenderStats& stats);
    void restorePrevious(std::uint16_t* framebuffer, const std::uint16_t* background,
                         const lv_area_t& busRibbon, WaveformRenderStats& stats);
    void drawCurrent(const ScopeModel& model, const ScopeView& view,
                     std::uint16_t* framebuffer, WaveformRenderStats& stats);
    void markDirty(int left, int right, int y);

    Span previous_[4][4][2160]{};
    std::int16_t dirty_min_x_[1080]{};
    std::int16_t dirty_max_x_[1080]{};
    std::int16_t phosphor_row_min_[1080]{};
    std::int16_t phosphor_row_max_[1080]{};
    std::uint16_t phosphor_lut_[4][64]{};
    int phosphor_lut_intensity_ = -1;
    std::int16_t pane_left_[4]{};
    std::int16_t pane_right_[4]{};
    std::uint32_t pane_masks_[4]{};
    int pane_count_ = 0;
    std::uint64_t background_revision_ = 0;
    std::uint64_t waveform_revision_ = 0;
    std::uint64_t phosphor_axis_hash_ = 0;
    std::uint32_t phosphor_generation_ = 0;
    std::uint64_t env_axis_hash_ = 0;
    std::uint32_t env_generation_ = 0;
    bool env_active_ = false;
    PersistenceMode phosphor_mode_ = PersistenceMode::Off;
    TraceStyle phosphor_style_ = TraceStyle::Vectors;
    std::uint8_t phosphor_decay_phase_ = 0;
    bool phosphor_has_data_ = false;
    bool background_valid_ = false;
};

} // namespace freescope::c4
