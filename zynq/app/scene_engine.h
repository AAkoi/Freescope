#ifndef FREESCOPE_SCENE_ENGINE_H
#define FREESCOPE_SCENE_ENGINE_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    FREESCOPE_PIXEL_XRGB8888 = 0,
    FREESCOPE_PIXEL_RGB565 = 1
} FreescopePixelFormat;

typedef enum {
    FREESCOPE_SCENE_FULL_SCREEN_FILL = 0,
    FREESCOPE_SCENE_RECTANGLES,
    FREESCOPE_SCENE_IMAGE_BLIT,
    FREESCOPE_SCENE_TEXT,
    FREESCOPE_SCENE_ALPHA_BLEND,
    FREESCOPE_SCENE_MOVING_IMAGE,
    FREESCOPE_SCENE_PARTIAL_REFRESH,
    FREESCOPE_SCENE_FULL_REFRESH,
    FREESCOPE_SCENE_ANIMATED_MULTI_WIDGET,
    FREESCOPE_SCENE_SCOPE,
    FREESCOPE_SCENE_COUNT
} FreescopeScene;

typedef struct {
    uint32_t left;
    uint32_t top;
    uint32_t width;
    uint32_t height;
} FreescopeDirtyRect;

#define FREESCOPE_WIDTH 2160u
#define FREESCOPE_HEIGHT 1080u
#define FREESCOPE_SCENE_NAME_MAX 32u
#define FREESCOPE_PARTIAL_RECT_COUNT 12u
#define FREESCOPE_PARTIAL_RECT_HEIGHT 56u

const char *freescope_scene_name(FreescopeScene scene);
size_t freescope_pixel_bytes(FreescopePixelFormat format);
size_t freescope_framebuffer_bytes(FreescopePixelFormat format);

/* Draw one complete scene frame into the caller-owned framebuffer. */
void freescope_render_scene(FreescopeScene scene,
                            uint32_t frame_index,
                            uint32_t frame_count,
                            FreescopePixelFormat format,
                            uint8_t *framebuffer,
                            uint32_t stride_bytes);

size_t freescope_scene_dirty_rectangles(FreescopeScene scene,
                                        uint32_t frame_index,
                                        uint32_t frame_count,
                                        FreescopeDirtyRect *rectangles,
                                        size_t capacity);

uint32_t freescope_crc32(const uint8_t *data, size_t size);

#endif
