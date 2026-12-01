#include "lvgl_scope_scene.h"

#include "lvgl.h"

#include <stddef.h>
#include <stdint.h>

#define WAVEFORM_WIDTH 1440u
#define WAVEFORM_HEIGHT 640u

static uint32_t waveform_pixels[WAVEFORM_WIDTH * WAVEFORM_HEIGHT] __attribute__((aligned(64)));

static const int16_t wave_shape[64] = {
    0, 12, 24, 36, 48, 59, 70, 80, 90, 99, 107, 115, 121, 126, 130, 133,
    134, 133, 130, 126, 121, 115, 107, 99, 90, 80, 70, 59, 48, 36, 24, 12,
    0, -12, -24, -36, -48, -59, -70, -80, -90, -99, -107, -115, -121, -126, -130, -133,
    -134, -133, -130, -126, -121, -115, -107, -99, -90, -80, -70, -59, -48, -36, -24, -12
};

static const char *const time_labels[FREESCOPE_SCOPE_FRAMES_PER_PHASE] = {
    "15:42:00", "15:42:01", "15:42:02", "15:42:03", "15:42:04", "15:42:05",
    "15:42:06", "15:42:07", "15:42:08", "15:42:09", "15:42:10", "15:42:11"
};

static const char *const measurement_values[FREESCOPE_SCOPE_FRAMES_PER_PHASE] = {
    "2.48 V", "2.51 V", "2.49 V", "2.52 V", "2.50 V", "2.47 V",
    "2.53 V", "2.50 V", "2.48 V", "2.51 V", "2.49 V", "2.52 V"
};

static lv_color_t color(uint32_t value)
{
    return lv_color_hex(value);
}

static void style_panel(lv_obj_t *object, uint32_t background, uint32_t border)
{
    lv_obj_set_style_bg_color(object, color(background), 0);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(object, color(border), 0);
    lv_obj_set_style_border_width(object, 1, 0);
    lv_obj_set_style_radius(object, 8, 0);
    lv_obj_set_style_pad_all(object, 12, 0);
}

static lv_obj_t *make_label(lv_obj_t *parent, const char *text, uint32_t text_color,
                            const lv_font_t *font)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_color(label, color(text_color), 0);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_bg_opa(label, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(label, 0, 0);
    lv_obj_set_style_pad_all(label, 0, 0);
    return label;
}

static void make_button(lv_obj_t *parent, const char *text, int32_t x, int32_t y,
                        uint32_t background)
{
    lv_obj_t *button = lv_button_create(parent);
    lv_obj_set_pos(button, x, y);
    lv_obj_set_size(button, 142, 54);
    lv_obj_set_style_bg_color(button, color(background), LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_border_color(button, color(0x355064), LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_border_width(button, 1, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_radius(button, 6, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_text_color(button, color(0xe2edf4), LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_text_font(button, &lv_font_montserrat_14, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_t *label = lv_label_create(button);
    lv_label_set_text(label, text);
    lv_obj_center(label);
}

static void draw_waveform(uint32_t phase_index)
{
    const uint32_t background = lv_color_to_u32(color(0x071019));
    const uint32_t minor_grid = lv_color_to_u32(color(0x102431));
    const uint32_t major_grid = lv_color_to_u32(color(0x1b3b4a));
    const uint32_t trace = lv_color_to_u32(color(0x2af0c5));
    const uint32_t trace_edge = lv_color_to_u32(color(0x147e78));
    const uint32_t center = WAVEFORM_HEIGHT / 2u;

    for (uint32_t y = 0u; y < WAVEFORM_HEIGHT; ++y) {
        uint32_t row_color = background;
        if (y % 160u == 0u) {
            row_color = major_grid;
        }
        else if (y % 40u == 0u) {
            row_color = minor_grid;
        }
        uint32_t *row = waveform_pixels + (size_t)y * WAVEFORM_WIDTH;
        for (uint32_t x = 0u; x < WAVEFORM_WIDTH; ++x) {
            row[x] = row_color;
        }
    }

    for (uint32_t x = 0u; x < WAVEFORM_WIDTH; ++x) {
        if (x % 240u == 0u) {
            for (uint32_t y = 0u; y < WAVEFORM_HEIGHT; ++y) {
                waveform_pixels[(size_t)y * WAVEFORM_WIDTH + x] = major_grid;
            }
        }
        else if (x % 60u == 0u) {
            for (uint32_t y = 0u; y < WAVEFORM_HEIGHT; ++y) {
                waveform_pixels[(size_t)y * WAVEFORM_WIDTH + x] = minor_grid;
            }
        }

        uint32_t sample = (x / 3u + phase_index * 5u) & 63u;
        int32_t y = (int32_t)center - ((int32_t)wave_shape[sample] * 2);
        if (x > 0u) {
            uint32_t previous_sample = ((x - 1u) / 3u + phase_index * 5u) & 63u;
            int32_t previous_y = (int32_t)center - ((int32_t)wave_shape[previous_sample] * 2);
            int32_t low = previous_y < y ? previous_y : y;
            int32_t high = previous_y > y ? previous_y : y;
            for (int32_t line_y = low; line_y <= high; ++line_y) {
                if (line_y > 1 && line_y < (int32_t)WAVEFORM_HEIGHT - 2) {
                    size_t index = (size_t)line_y * WAVEFORM_WIDTH + x;
                    waveform_pixels[index - WAVEFORM_WIDTH] = trace_edge;
                    waveform_pixels[index - 1u] = trace_edge;
                    waveform_pixels[index] = trace;
                    waveform_pixels[index + 1u] = trace_edge;
                    waveform_pixels[index + WAVEFORM_WIDTH] = trace_edge;
                }
            }
        }
    }
}

static void refresh_waveform_canvas(FreescopeScopeScene *scene, uint32_t frame)
{
    draw_waveform(frame);
    lv_canvas_set_buffer(scene->waveform_canvas, waveform_pixels, (int32_t)WAVEFORM_WIDTH,
                         (int32_t)WAVEFORM_HEIGHT, LV_COLOR_FORMAT_XRGB8888);
    lv_obj_invalidate(scene->waveform_canvas);
}

void freescope_scope_scene_create(FreescopeScopeScene *scene, int rgb565)
{
    (void)rgb565;
    *scene = (FreescopeScopeScene){0};
    lv_obj_t *screen = lv_screen_active();
    lv_obj_remove_style_all(screen);
    lv_obj_set_style_bg_color(screen, color(0x050b10), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);

    lv_obj_t *header = lv_obj_create(screen);
    lv_obj_remove_style_all(header);
    lv_obj_set_pos(header, 0, 0);
    lv_obj_set_size(header, (int32_t)FREESCOPE_SCOPE_WIDTH, 102);
    lv_obj_set_style_bg_color(header, color(0x101a22), 0);
    lv_obj_set_style_bg_opa(header, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(header, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(header, color(0x29414f), 0);
    lv_obj_set_style_border_width(header, 2, 0);

    lv_obj_t *brand = make_label(header, "FREESCOPE  /  MXO5", 0x37e4be, &lv_font_montserrat_28);
    lv_obj_set_pos(brand, 54, 30);
    lv_obj_t *model = make_label(header, "2160 x 1080     4-channel digital oscilloscope",
                                 0x9bb0bb, &lv_font_montserrat_14);
    lv_obj_set_pos(model, 490, 43);
    scene->clock_label = make_label(header, "15:42:00", 0xf0f5f5, &lv_font_montserrat_20);
    lv_obj_set_pos(scene->clock_label, 1890, 38);
    lv_obj_t *record = make_label(header, "[RUN]", 0x45e3a7, &lv_font_montserrat_14);
    lv_obj_set_pos(record, 2070, 43);

    lv_obj_t *diagram_panel = lv_obj_create(screen);
    lv_obj_set_pos(diagram_panel, 42, 126);
    lv_obj_set_size(diagram_panel, 1508, 854);
    style_panel(diagram_panel, 0x0b141c, 0x2d4656);
    lv_obj_t *diagram_title = make_label(diagram_panel, "CH1  /  LIVE ACQUISITION", 0xe5f0f4,
                                         &lv_font_montserrat_20);
    lv_obj_set_pos(diagram_title, 18, 8);
    lv_obj_t *scale = make_label(diagram_panel, "500 mV/div       1.00 ms/div       1.000 GS/s",
                                 0x8da6b1, &lv_font_montserrat_14);
    lv_obj_set_pos(scale, 850, 15);
    scene->waveform_canvas = lv_canvas_create(screen);
    lv_obj_set_pos(scene->waveform_canvas, 76, 207);
    lv_obj_set_size(scene->waveform_canvas, (int32_t)WAVEFORM_WIDTH, (int32_t)WAVEFORM_HEIGHT);
    lv_canvas_set_buffer(scene->waveform_canvas, waveform_pixels, (int32_t)WAVEFORM_WIDTH,
                         (int32_t)WAVEFORM_HEIGHT, LV_COLOR_FORMAT_XRGB8888);

    lv_obj_t *cursor = make_label(screen, "△  T1  4.250 ms", 0xffd36a, &lv_font_montserrat_14);
    lv_obj_set_pos(cursor, 90, 866);
    lv_obj_t *trigger = make_label(screen, "EDGE  CH1  1.20 V  AUTO", 0xd7e2e8,
                                   &lv_font_montserrat_14);
    lv_obj_set_pos(trigger, 920, 866);

    lv_obj_t *right_panel = lv_obj_create(screen);
    lv_obj_set_pos(right_panel, 1574, 126);
    lv_obj_set_size(right_panel, 544, 854);
    style_panel(right_panel, 0x0b141c, 0x2d4656);
    lv_obj_t *channel_title = make_label(right_panel, "CHANNELS", 0xdbe8ed, &lv_font_montserrat_20);
    lv_obj_set_pos(channel_title, 16, 8);
    const uint32_t channel_colors[4] = {0x41d8ff, 0xffcf55, 0xff6f74, 0x93dc79};
    const char *channel_names[4] = {"CH1  500 mV/div", "CH2  1.00 V/div",
                                    "CH3  200 mV/div", "CH4  2.00 V/div"};
    for (uint32_t channel = 0u; channel < 4u; ++channel) {
        lv_obj_t *card = lv_obj_create(right_panel);
        lv_obj_set_pos(card, 14, 53 + (int32_t)channel * 94);
        lv_obj_set_size(card, 486, 78);
        style_panel(card, 0x14232e, channel_colors[channel]);
        lv_obj_t *name = make_label(card, channel_names[channel], channel_colors[channel],
                                    &lv_font_montserrat_14);
        lv_obj_set_pos(name, 10, 17);
        lv_obj_t *badge = make_label(card, "ON     DC", 0xe3edf1, &lv_font_montserrat_14);
        lv_obj_set_pos(badge, 344, 17);
    }

    lv_obj_t *tab_title = make_label(right_panel, "MEASUREMENTS", 0xdbe8ed, &lv_font_montserrat_14);
    lv_obj_set_pos(tab_title, 18, 444);
    scene->tabview = lv_tabview_create(right_panel);
    lv_obj_set_pos(scene->tabview, 14, 477);
    lv_obj_set_size(scene->tabview, 486, 188);
    lv_obj_t *measure_tab = lv_tabview_add_tab(scene->tabview, "MEAS");
    lv_obj_t *cursor_tab = lv_tabview_add_tab(scene->tabview, "CURSORS");
    lv_obj_t *math_tab = lv_tabview_add_tab(scene->tabview, "MATH");
    (void)cursor_tab;
    (void)math_tab;
    scene->measurement_label = make_label(measure_tab, "FREQ       1.000 kHz\nVpp         2.48 V",
                                          0xbfd0d8, &lv_font_montserrat_14);
    lv_obj_set_pos(scene->measurement_label, 18, 18);

    lv_obj_t *acquisition_title = make_label(right_panel, "ACQUISITION", 0xdbe8ed,
                                              &lv_font_montserrat_14);
    lv_obj_set_pos(acquisition_title, 18, 684);
    scene->acquisition_bar = lv_bar_create(right_panel);
    lv_obj_set_pos(scene->acquisition_bar, 18, 714);
    lv_obj_set_size(scene->acquisition_bar, 460, 20);
    lv_bar_set_range(scene->acquisition_bar, 0, 100);
    lv_bar_set_value(scene->acquisition_bar, 78, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(scene->acquisition_bar, color(0x21323e), LV_PART_MAIN);
    lv_obj_set_style_bg_color(scene->acquisition_bar, color(0x37e4be), LV_PART_INDICATOR);
    scene->status_label = make_label(right_panel, "NORMAL   1.00 GS/s", 0x8da6b1,
                                     &lv_font_montserrat_14);
    lv_obj_set_pos(scene->status_label, 18, 757);

    lv_obj_t *footer = lv_obj_create(screen);
    lv_obj_set_pos(footer, 42, 998);
    lv_obj_set_size(footer, 2076, 58);
    style_panel(footer, 0x101a22, 0x2a4352);
    lv_obj_t *footer_text = make_label(footer, "ACQ  RUNNING     TRIGGER  AUTO     20 MHz BW LIMIT",
                                       0xa8bac3, &lv_font_montserrat_14);
    lv_obj_set_pos(footer_text, 18, 14);
    lv_obj_t *link = lv_obj_create(footer);
    lv_obj_set_pos(link, 1860, 7);
    lv_obj_set_size(link, 180, 40);
    lv_obj_set_style_bg_color(link, color(0x174d40), 0);
    lv_obj_set_style_bg_opa(link, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(link, 0, 0);
    lv_obj_set_style_radius(link, 6, 0);
    lv_obj_t *link_text = make_label(link, "[LINK READY]", 0x6ff0bd, &lv_font_montserrat_14);
    lv_obj_center(link_text);

    scene->overlay_panel = lv_obj_create(screen);
    lv_obj_set_pos(scene->overlay_panel, 1050, 185);
    lv_obj_set_size(scene->overlay_panel, 900, 690);
    style_panel(scene->overlay_panel, 0x14212c, 0x52a5b3);
    lv_obj_set_style_border_width(scene->overlay_panel, 2, 0);
    lv_obj_t *menu_title = make_label(scene->overlay_panel, "CHANNEL SETUP  /  CH1",
                                      0x54e6c2, &lv_font_montserrat_28);
    lv_obj_set_pos(menu_title, 24, 24);
    lv_obj_t *menu_caption = make_label(scene->overlay_panel, "VERTICAL SCALE", 0xb8cbd3,
                                        &lv_font_montserrat_14);
    lv_obj_set_pos(menu_caption, 30, 105);
    scene->channel_slider = lv_slider_create(scene->overlay_panel);
    lv_obj_set_pos(scene->channel_slider, 30, 143);
    lv_obj_set_size(scene->channel_slider, 800, 28);
    lv_slider_set_range(scene->channel_slider, 0, 100);
    lv_slider_set_value(scene->channel_slider, 50, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(scene->channel_slider, color(0x253a47), LV_PART_MAIN);
    lv_obj_set_style_bg_color(scene->channel_slider, color(0x37e4be), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(scene->channel_slider, color(0xf4cf68), LV_PART_KNOB);
    scene->channel_value_label = make_label(scene->overlay_panel, "500 mV/div", 0xf3d27d,
                                            &lv_font_montserrat_20);
    lv_obj_set_pos(scene->channel_value_label, 30, 195);
    make_button(scene->overlay_panel, "COUPLING", 30, 276, 0x1b3542);
    make_button(scene->overlay_panel, "INVERT", 196, 276, 0x1b3542);
    make_button(scene->overlay_panel, "BW LIMIT", 362, 276, 0x1b3542);
    make_button(scene->overlay_panel, "PROBE  10:1", 528, 276, 0x1b3542);
    lv_obj_t *measurement_card = lv_obj_create(scene->overlay_panel);
    lv_obj_set_pos(measurement_card, 30, 370);
    lv_obj_set_size(measurement_card, 800, 135);
    style_panel(measurement_card, 0x0e1a23, 0x355363);
    lv_obj_t *overlay_measure = make_label(measurement_card,
        "FREQUENCY     1.000 kHz          PERIOD     1.000 ms          Vpp     2.48 V",
        0xd9e7ed, &lv_font_montserrat_14);
    lv_obj_set_pos(overlay_measure, 18, 42);
    lv_obj_t *menu_status = make_label(scene->overlay_panel, "INPUT IMPEDANCE  1 MOhm     OFFSET  0.00 V",
                                       0x9fb5bf, &lv_font_montserrat_14);
    lv_obj_set_pos(menu_status, 30, 545);
    lv_obj_add_flag(scene->overlay_panel, LV_OBJ_FLAG_HIDDEN);

    scene->tick_ms = 0u;
    scene->selected_channel = 0u;
}

void freescope_scope_scene_prime(FreescopeScopeScene *scene)
{
    refresh_waveform_canvas(scene, 0u);
    lv_refr_now(NULL);
    lv_timer_resume(lv_display_get_refr_timer(lv_display_get_default()));
}

void freescope_scope_scene_step(FreescopeScopeScene *scene, FreescopeScopePhase phase,
                                uint32_t frame)
{
    scene->tick_ms += 16u;
    lv_tick_inc(16u);
    if (phase == FREESCOPE_SCOPE_LIVE_WAVEFORM || phase == FREESCOPE_SCOPE_MENU_INTERACT) {
        refresh_waveform_canvas(scene, frame + (uint32_t)phase * FREESCOPE_SCOPE_FRAMES_PER_PHASE);
    }

    if (phase == FREESCOPE_SCOPE_MENU_INTERACT) {
        if (frame == 0u) {
            lv_obj_clear_flag(scene->overlay_panel, LV_OBJ_FLAG_HIDDEN);
        }
        scene->selected_channel = (frame / 4u) % 3u;
        lv_slider_set_value(scene->channel_slider, 35 + (int32_t)(frame * 5u), LV_ANIM_OFF);
        lv_tabview_set_active(scene->tabview, scene->selected_channel, LV_ANIM_OFF);
        lv_label_set_text(scene->channel_value_label,
                          frame % 2u == 0u ? "500 mV/div" : "1.00 V/div");
        lv_label_set_text(scene->measurement_label, measurement_values[frame]);
        lv_label_set_text(scene->status_label,
                          frame % 2u == 0u ? "NORMAL   1.00 GS/s" : "PEAK DETECT   1.00 GS/s");
        lv_bar_set_value(scene->acquisition_bar, 60 + (int32_t)((frame * 7u) % 35u), LV_ANIM_OFF);
    }
    else if (phase == FREESCOPE_SCOPE_IDLE_CLOCK && frame == 11u) {
        lv_label_set_text(scene->clock_label, time_labels[11]);
        lv_obj_invalidate(scene->clock_label);
        lv_timer_t *refresh_timer = lv_display_get_refr_timer(lv_display_get_default());
        lv_timer_resume(refresh_timer);
        lv_timer_ready(refresh_timer);
    }
}

void freescope_scope_scene_prepare_idle(FreescopeScopeScene *scene)
{
    lv_obj_add_flag(scene->overlay_panel, LV_OBJ_FLAG_HIDDEN);
    lv_refr_now(NULL);
    lv_timer_resume(lv_display_get_refr_timer(lv_display_get_default()));
}

uint32_t freescope_scope_crc32(const void *data, uint32_t size)
{
    const uint8_t *bytes = (const uint8_t *)data;
    uint32_t crc = 0xffffffffu;
    for (uint32_t index = 0u; index < size; ++index) {
        crc ^= bytes[index];
        for (uint32_t bit = 0u; bit < 8u; ++bit) {
            uint32_t mask = 0u - (crc & 1u);
            crc = (crc >> 1) ^ (0xedb88320u & mask);
        }
    }
    return ~crc;
}
