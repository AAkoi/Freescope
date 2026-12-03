#ifndef FREESCOPE_AMP_IPC_H
#define FREESCOPE_AMP_IPC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FREESCOPE_AMP_MAGIC 0x4653414Du
#define FREESCOPE_AMP_VERSION 1u
#define FREESCOPE_AMP_CPU0_READY 0xA4900001u
#define FREESCOPE_AMP_CPU1_READY 0xA4910001u
#define FREESCOPE_AMP_COMMAND_COUNT 16u
#define FREESCOPE_AMP_COMMAND_BYTES 120u
#define FREESCOPE_AMP_WAVE_SLOTS 3u
#define FREESCOPE_AMP_POINTS 1024u
#define FREESCOPE_AMP_ZOOM_POINTS 256u
#define FREESCOPE_AMP_SPEC_BINS 512u
#define FREESCOPE_AMP_SPEC_PEAKS 5u
#define FREESCOPE_SPEC_MAGIC 0x46535350u
#define FREESCOPE_AMP_REF_SAMPLES 128u
#define FREESCOPE_AMP_STATE_JSON_BYTES 1024u
#define FREESCOPE_AMP_UI_JSON_BYTES 12288u

typedef struct {
    uint32_t seq;
    char cmd[FREESCOPE_AMP_COMMAND_BYTES];
    uint32_t reserved;
} FreescopeAmpCommand;

typedef struct {
    uint32_t seq;
    uint32_t timestamp_us;
    uint32_t model_revision;
    uint32_t waveform_revision;
    uint64_t sample_rate_hz;
    uint32_t timebase_ns_div;
    int32_t trig_level_uv;
    uint8_t acq_mode;
    uint8_t trig_source;
    uint8_t trig_edge;
    uint8_t channel_mask;
    uint8_t selected_channel;
    uint8_t menu_open;
    uint8_t menu_page;
    uint8_t arrangement;
    uint8_t cursor_enabled;
    uint8_t zoom_active;
    uint8_t meas_enabled;
    uint8_t active_pane_count;
    uint8_t reserved[3];
    uint32_t pane_masks[4];
    uint32_t volts_per_div_uv[4];
    int32_t offset_uv[4];
    int32_t offset_div_milli[4];
    uint8_t ch_coupling[4];
    uint16_t cursor_x_milli[2];
    int32_t meas_freq_hz[4];
    int32_t meas_vpp_uv[4];
    int32_t meas_rms_uv[4];
    int32_t meas_mean_uv[4];
    uint32_t point_count;
    int8_t samples[4][FREESCOPE_AMP_POINTS];
    int16_t samples16[4][FREESCOPE_AMP_POINTS];      /* +/-25000 = +/-5 div (5000 codes/div) */
    int16_t zoom_samples16[4][FREESCOPE_AMP_ZOOM_POINTS]; /* raw DDR3 slice for Zoom window */
    char state_json[FREESCOPE_AMP_STATE_JSON_BYTES];
} FreescopeAmpWaveSlot;

typedef struct {
    float freq_hz;
    float dbv;
    uint8_t harmonic;
    uint8_t pad[3];
} FreescopeAmpSpecPeak;

typedef struct {
    uint32_t magic;
    uint32_t seq;
    uint32_t fft_size;
    uint16_t bin_count;
    uint8_t source_ch;
    uint8_t window;
    uint8_t avg_mode;
    uint8_t peak_count;
    uint8_t metrics_valid;
    uint8_t active;
    float rbw_hz;
    float max_shown_hz;
    float fund_hz;
    float fund_dbv;
    float thd_db;
    float thd_pct;
    float snr_db;
    float sinad_db;
    float sfdr_db;
    float enob;
    FreescopeAmpSpecPeak peaks[FREESCOPE_AMP_SPEC_PEAKS];
    int16_t bins_cdbv[FREESCOPE_AMP_SPEC_BINS];
} FreescopeAmpSpectrum;

typedef struct {
    uint8_t valid;
    uint8_t channel;
    uint8_t peak_mode;
    uint8_t inverted;
    uint32_t ref_generation;
    double voltage_scale;
    double start_time;
    double span_seconds;
    float volts_per_div;
    float sec_per_div;
    int16_t samples[FREESCOPE_AMP_REF_SAMPLES];
} FreescopeAmpRefSnapshot;

typedef struct {
    uint32_t magic;
    uint32_t version;
    volatile uint32_t cpu0_ready;
    volatile uint32_t cpu1_ready;
    volatile uint32_t teardown_req;
    volatile uint32_t cpu1_parked;
    volatile uint32_t cpu0_parked;
    volatile uint32_t ui_frames_rendered;
    volatile uint32_t ui_last_frame_us;
    volatile uint32_t ui_mean_frame_us;
    volatile uint32_t ui_p95_frame_us;
    volatile uint32_t ui_fps_milli;
    volatile uint32_t model_revision;
    volatile uint32_t waveform_revision;
    volatile uint32_t steady_heap_allocs;
    volatile uint32_t adc_mode;
    volatile uint32_t rle_encoded_bytes;
    volatile uint32_t framebuffer_crc32;
    volatile uint32_t cmd_head;
    volatile uint32_t cmd_tail;
    FreescopeAmpCommand commands[FREESCOPE_AMP_COMMAND_COUNT];
    volatile uint32_t resp_seq;
    char resp[128];
    volatile uint32_t wave_write_idx;
    volatile uint32_t wave_latest_idx;
    volatile uint32_t wave_seq;
    volatile uint32_t wave_generation[FREESCOPE_AMP_WAVE_SLOTS];
    FreescopeAmpWaveSlot waves[FREESCOPE_AMP_WAVE_SLOTS];
    /* Model-driven UI view-model (JSON), including serial bus settings and event pages.
       Published by CPU0 for the Web client. ui_gen is a seqlock:
       odd while CPU0 is writing, even and non-zero when ui_json[0..ui_len) is stable. */
    volatile uint32_t ui_gen;
    volatile uint32_t ui_len;
    char ui_json[FREESCOPE_AMP_UI_JSON_BYTES];
    /* CPU0-unified FFT spectrum & metrics (seqlock: odd while writing, even when stable). */
    volatile uint32_t spec_gen;
    FreescopeAmpSpectrum spectrum;
    /* Reference waveform snapshot (seqlock: odd while writing, even when stable). */
    volatile uint32_t ref_seq;
    FreescopeAmpRefSnapshot ref_snap;
} FreescopeAmpIpc;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t state;
    uint32_t error_code;
    uint32_t cpu0_ready;
    uint32_t cpu1_ready;
    uint32_t teardown_req;
    uint32_t cpu1_parked;
    uint32_t cpu0_parked;
    uint32_t ui_frames_rendered;
    uint32_t ui_last_frame_us;
    uint32_t ui_mean_frame_us;
    uint32_t ui_p95_frame_us;
    uint32_t ui_fps_milli;
    uint32_t model_revision;
    uint32_t waveform_revision;
    uint32_t steady_heap_allocs;
    uint32_t adc_mode;
    uint32_t rle_encoded_bytes;
    uint32_t framebuffer_crc32;
    uint32_t active_sctlr;
    uint32_t active_actlr;
    uint32_t active_scu_ctrl;
    uint32_t active_l2_ctrl;
    uint32_t teardown_sctlr;
    uint32_t teardown_actlr;
    uint32_t teardown_scu_ctrl;
    uint32_t teardown_l2_ctrl;
    uint32_t teardown_gicd_ctlr;
    uint32_t teardown_gicc_ctlr;
    uint32_t teardown_timer_ctlr;
} FreescopeAmpStatus;

#if defined(__cplusplus)
static_assert(sizeof(FreescopeAmpCommand) == 128u, "AMP command slots must be 128 bytes");
static_assert(sizeof(FreescopeAmpSpectrum) == 1144u, "AMP spectrum layout must be exact 1144 bytes");
static_assert(sizeof(FreescopeAmpIpc) <= 0x00100000u, "AMP IPC must fit its 1 MiB region");
static_assert(sizeof(FreescopeAmpStatus) <= 0x80u, "CPU0 OCM status must leave room for CPU1 status");
#else
_Static_assert(sizeof(FreescopeAmpCommand) == 128u, "AMP command slots must be 128 bytes");
_Static_assert(sizeof(FreescopeAmpSpectrum) == 1144u, "AMP spectrum layout must be exact 1144 bytes");
_Static_assert(sizeof(FreescopeAmpIpc) <= 0x00100000u, "AMP IPC must fit its 1 MiB region");
_Static_assert(sizeof(FreescopeAmpStatus) <= 0x80u, "CPU0 OCM status must leave room for CPU1 status");
#endif

void freescope_amp_dmb(void);
int freescope_amp_command_push(volatile FreescopeAmpIpc *ipc, uint32_t seq, const char *cmd);
int freescope_amp_command_pop(volatile FreescopeAmpIpc *ipc, FreescopeAmpCommand *out);
void freescope_amp_set_response(volatile FreescopeAmpIpc *ipc, uint32_t seq, const char *response);
int freescope_amp_publish_wave(volatile FreescopeAmpIpc *ipc, const FreescopeAmpWaveSlot *wave);
const volatile FreescopeAmpWaveSlot *freescope_amp_latest_wave(const volatile FreescopeAmpIpc *ipc);
int freescope_amp_copy_latest_wave(const volatile FreescopeAmpIpc *ipc, FreescopeAmpWaveSlot *out);
int freescope_amp_ui_publish(volatile FreescopeAmpIpc *ipc, const char *json, size_t len);
size_t freescope_amp_ui_copy(const volatile FreescopeAmpIpc *ipc, char *out, size_t capacity, uint32_t *generation);
int freescope_amp_spec_publish(volatile FreescopeAmpIpc *ipc, const FreescopeAmpSpectrum *spec);
int freescope_amp_spec_copy(const volatile FreescopeAmpIpc *ipc, FreescopeAmpSpectrum *out, uint32_t *generation);
int freescope_amp_ref_publish(volatile FreescopeAmpIpc *ipc, const FreescopeAmpRefSnapshot *ref);
int freescope_amp_ref_copy(const volatile FreescopeAmpIpc *ipc, FreescopeAmpRefSnapshot *out, uint32_t *generation);

#ifdef __cplusplus
}
#endif

#endif
