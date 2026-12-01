#ifndef FREESCOPE_LVGL_SCOPE_SCENE_H
#define FREESCOPE_LVGL_SCOPE_SCENE_H

#include "lvgl_port.h"
#include "lvgl.h"

#include <stdint.h>

#define FREESCOPE_SCOPE_WIDTH 2160u
#define FREESCOPE_SCOPE_HEIGHT 1080u
#define FREESCOPE_SCOPE_PHASE_COUNT 3u
#define FREESCOPE_SCOPE_FRAMES_PER_PHASE 12u
#define FREESCOPE_SCOPE_FRAME_COUNT (FREESCOPE_SCOPE_PHASE_COUNT * FREESCOPE_SCOPE_FRAMES_PER_PHASE)

typedef enum {
    FREESCOPE_SCOPE_LIVE_WAVEFORM = 0,
    FREESCOPE_SCOPE_MENU_INTERACT = 1,
    FREESCOPE_SCOPE_IDLE_CLOCK = 2
} FreescopeScopePhase;

typedef struct {
    lv_obj_t *waveform_canvas;
    lv_obj_t *clock_label;
    lv_obj_t *overlay_panel;
    lv_obj_t *channel_slider;
    lv_obj_t *channel_value_label;
    lv_obj_t *measurement_label;
    lv_obj_t *status_label;
    lv_obj_t *tabview;
    lv_obj_t *acquisition_bar;
    uint32_t tick_ms;
    uint32_t selected_channel;
} FreescopeScopeScene;

void freescope_scope_scene_create(FreescopeScopeScene *scene, int rgb565);
void freescope_scope_scene_prime(FreescopeScopeScene *scene);
void freescope_scope_scene_step(FreescopeScopeScene *scene, FreescopeScopePhase phase,
                                uint32_t frame);
void freescope_scope_scene_prepare_idle(FreescopeScopeScene *scene);
uint32_t freescope_scope_crc32(const void *data, uint32_t size);

#endif
