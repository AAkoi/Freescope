#include "scene_engine.h"

#include "barlow_font_generated.h"

#include <stddef.h>

#ifndef FREESCOPE_USE_NEON
#define FREESCOPE_USE_NEON 0
#endif

#if FREESCOPE_USE_NEON
#include <arm_neon.h>
#endif

static uint32_t clamp_u32(uint32_t value, uint32_t limit)
{
    return value < limit ? value : limit;
}

static uint32_t color_xrgb(uint8_t red, uint8_t green, uint8_t blue)
{
    return ((uint32_t)red << 16) | ((uint32_t)green << 8) | blue;
}

static uint16_t color_rgb565(uint8_t red, uint8_t green, uint8_t blue)
{
    return (uint16_t)(((uint16_t)(red >> 3) << 11) |
                      ((uint16_t)(green >> 2) << 5) |
                      (uint16_t)(blue >> 3));
}

#if !FREESCOPE_USE_NEON
static void put_pixel(uint8_t *framebuffer,
                      uint32_t stride,
                      FreescopePixelFormat format,
                      uint32_t x,
                      uint32_t y,
                      uint32_t color)
{
    if (x >= FREESCOPE_WIDTH || y >= FREESCOPE_HEIGHT) {
        return;
    }
    uint8_t *address = framebuffer + (size_t)y * stride + (size_t)x * freescope_pixel_bytes(format);
    if (format == FREESCOPE_PIXEL_RGB565) {
        *(uint16_t *)address = color_rgb565((uint8_t)(color >> 16),
                                             (uint8_t)(color >> 8),
                                             (uint8_t)color);
    } else {
        *(uint32_t *)address = color;
    }
}
#endif

static void fill_rect(uint8_t *framebuffer,
                      uint32_t stride,
                      FreescopePixelFormat format,
                      uint32_t left,
                      uint32_t top,
                      uint32_t width,
                      uint32_t height,
                      uint32_t color)
{
    uint32_t right = clamp_u32(left + width, FREESCOPE_WIDTH);
    uint32_t bottom = clamp_u32(top + height, FREESCOPE_HEIGHT);
    left = left < FREESCOPE_WIDTH ? left : FREESCOPE_WIDTH;
    top = top < FREESCOPE_HEIGHT ? top : FREESCOPE_HEIGHT;
#if !FREESCOPE_USE_NEON
    const size_t pixel_bytes = freescope_pixel_bytes(format);
#endif
    for (uint32_t y = top; y < bottom; ++y) {
        uint8_t *row = framebuffer + (size_t)y * stride +
                       (size_t)left * freescope_pixel_bytes(format);
#if FREESCOPE_USE_NEON
        if (format == FREESCOPE_PIXEL_RGB565) {
            uint16_t pixel = color_rgb565((uint8_t)(color >> 16),
                                          (uint8_t)(color >> 8),
                                          (uint8_t)color);
            uint16x8_t pixels = vdupq_n_u16(pixel);
            uint32_t x = left;
            for (; x + 8u <= right; x += 8u) {
                vst1q_u16((uint16_t *)row, pixels);
                row += 16u;
            }
            for (; x < right; ++x) {
                *(uint16_t *)row = pixel;
                row += 2u;
            }
        } else {
            uint32x4_t pixels = vdupq_n_u32(color);
            uint32_t x = left;
            for (; x + 4u <= right; x += 4u) {
                vst1q_u32((uint32_t *)row, pixels);
                row += 16u;
            }
            for (; x < right; ++x) {
                *(uint32_t *)row = color;
                row += 4u;
            }
        }
#else
        for (uint32_t x = left; x < right; ++x) {
            if (format == FREESCOPE_PIXEL_RGB565) {
                *(uint16_t *)row = color_rgb565((uint8_t)(color >> 16),
                                                 (uint8_t)(color >> 8),
                                                 (uint8_t)color);
            } else {
                *(uint32_t *)row = color;
            }
            row += pixel_bytes;
        }
#endif
    }
}

static void clear(uint8_t *framebuffer,
                  uint32_t stride,
                  FreescopePixelFormat format,
                  uint32_t color)
{
    fill_rect(framebuffer, stride, format, 0, 0, FREESCOPE_WIDTH, FREESCOPE_HEIGHT, color);
}

static void draw_border(uint8_t *framebuffer,
                        uint32_t stride,
                        FreescopePixelFormat format,
                        uint32_t left,
                        uint32_t top,
                        uint32_t width,
                        uint32_t height,
                        uint32_t thickness,
                        uint32_t color)
{
    fill_rect(framebuffer, stride, format, left, top, width, thickness, color);
    fill_rect(framebuffer, stride, format, left, top + height - thickness, width, thickness, color);
    fill_rect(framebuffer, stride, format, left, top, thickness, height, color);
    fill_rect(framebuffer, stride, format, left + width - thickness, top, thickness, height, color);
}

static uint32_t blend_channel(uint32_t background, uint32_t foreground, uint32_t alpha)
{
    return (background * (255u - alpha) + foreground * alpha + 127u) / 255u;
}

static uint32_t blend(uint32_t background, uint32_t foreground, uint32_t alpha)
{
    return color_xrgb((uint8_t)blend_channel(background >> 16, foreground >> 16, alpha),
                      (uint8_t)blend_channel((background >> 8) & 255u, (foreground >> 8) & 255u, alpha),
                      (uint8_t)blend_channel(background & 255u, foreground & 255u, alpha));
}

#if FREESCOPE_USE_NEON
static uint32x4_t blend_channel_neon(uint32_t background, uint32_t foreground, uint32_t alpha)
{
    uint32x4_t numerator = vmulq_n_u32(vdupq_n_u32(background), 255u - alpha);
    numerator = vaddq_u32(numerator, vmulq_n_u32(vdupq_n_u32(foreground), alpha));
    numerator = vaddq_u32(numerator, vdupq_n_u32(127u));
    numerator = vaddq_u32(numerator, vdupq_n_u32(1u));
    numerator = vaddq_u32(numerator, vshrq_n_u32(numerator, 8));
    return vshrq_n_u32(numerator, 8);
}
#endif

#if FREESCOPE_USE_NEON
static void fill_blended_rect(uint8_t *framebuffer,
                              uint32_t stride,
                              FreescopePixelFormat format,
                              uint32_t left,
                              uint32_t top,
                              uint32_t width,
                              uint32_t height,
                              uint32_t background,
                              uint32_t foreground,
                              uint32_t alpha)
{
    uint32_t right = clamp_u32(left + width, FREESCOPE_WIDTH);
    uint32_t bottom = clamp_u32(top + height, FREESCOPE_HEIGHT);
    left = left < FREESCOPE_WIDTH ? left : FREESCOPE_WIDTH;
    top = top < FREESCOPE_HEIGHT ? top : FREESCOPE_HEIGHT;
    const uint32_t blended = blend(background, foreground, alpha);
    for (uint32_t y = top; y < bottom; ++y) {
        uint8_t *row = framebuffer + (size_t)y * stride +
                       (size_t)left * freescope_pixel_bytes(format);
        uint32_t x = left;
        uint32x4_t red = blend_channel_neon((background >> 16) & 255u,
                                            (foreground >> 16) & 255u, alpha);
        uint32x4_t green = blend_channel_neon((background >> 8) & 255u,
                                              (foreground >> 8) & 255u, alpha);
        uint32x4_t blue = blend_channel_neon(background & 255u, foreground & 255u, alpha);
        if (format == FREESCOPE_PIXEL_RGB565) {
            uint32x4_t rgb565 = vorrq_u32(vorrq_u32(vshlq_n_u32(vshrq_n_u32(red, 3), 11),
                                                     vshlq_n_u32(vshrq_n_u32(green, 2), 5)),
                                          vshrq_n_u32(blue, 3));
            uint16x4_t pixels = vmovn_u32(rgb565);
            for (; x + 4u <= right; x += 4u) {
                vst1_u16((uint16_t *)row, pixels);
                row += 8u;
            }
            for (; x < right; ++x) {
                *(uint16_t *)row = color_rgb565((uint8_t)(blended >> 16),
                                                 (uint8_t)(blended >> 8),
                                                 (uint8_t)blended);
                row += 2u;
            }
        } else {
            uint32x4_t pixels = vorrq_u32(vorrq_u32(vshlq_n_u32(red, 16), vshlq_n_u32(green, 8)), blue);
            for (; x + 4u <= right; x += 4u) {
                vst1q_u32((uint32_t *)row, pixels);
                row += 16u;
            }
            for (; x < right; ++x) {
                *(uint32_t *)row = blended;
                row += 4u;
            }
        }
    }
}
#endif

static void image_pixel(uint32_t x, uint32_t y, uint32_t *color)
{
    uint32_t red = (x * 3u + y + 17u) & 255u;
    uint32_t green = (x + y * 2u + 61u) & 255u;
    uint32_t blue = ((x ^ y) + 113u) & 255u;
    if ((((x >> 4) ^ (y >> 4)) & 1u) != 0u) {
        red = 255u - red;
        blue = 255u - blue;
    }
    *color = color_xrgb((uint8_t)red, (uint8_t)green, (uint8_t)blue);
}

static void blit_image(uint8_t *framebuffer,
                       uint32_t stride,
                       FreescopePixelFormat format,
                       uint32_t left,
                       uint32_t top,
                       uint32_t image_width,
                       uint32_t image_height)
{
#if FREESCOPE_USE_NEON
    union {
        uint16_t rgb565[384u];
        uint32_t xrgb8888[384u];
    } source_pixels;
    const uint8_t *source_row = (const uint8_t *)&source_pixels;
    for (uint32_t y = 0; y < image_height; ++y) {
        for (uint32_t x = 0; x < image_width; ++x) {
            uint32_t color;
            image_pixel(x, y, &color);
            if (format == FREESCOPE_PIXEL_RGB565) {
                source_pixels.rgb565[x] = color_rgb565((uint8_t)(color >> 16),
                                                         (uint8_t)(color >> 8),
                                                         (uint8_t)color);
            } else {
                source_pixels.xrgb8888[x] = color;
            }
        }
        uint8_t *destination = framebuffer + (size_t)(top + y) * stride +
                               (size_t)left * freescope_pixel_bytes(format);
        size_t bytes = (size_t)image_width * freescope_pixel_bytes(format);
        size_t offset = 0u;
        for (; offset + 16u <= bytes; offset += 16u) {
            uint8x16_t pixels = vld1q_u8(source_row + offset);
            vst1q_u8(destination + offset, pixels);
        }
        for (; offset < bytes; ++offset) {
            destination[offset] = source_row[offset];
        }
    }
#else
    for (uint32_t y = 0; y < image_height; ++y) {
        for (uint32_t x = 0; x < image_width; ++x) {
            uint32_t color;
            image_pixel(x, y, &color);
            put_pixel(framebuffer, stride, format, left + x, top + y, color);
        }
    }
#endif
}

static void draw_text(uint8_t *framebuffer,
                      uint32_t stride,
                      FreescopePixelFormat format,
                      uint32_t left,
                      uint32_t top,
                      const char *text,
                      uint32_t scale,
                      uint32_t color)
{
    uint32_t cursor = left;
    while (*text != '\0') {
        uint8_t codepoint = (uint8_t)*text++;
        if (codepoint < FREESCOPE_FONT_FIRST || codepoint >= FREESCOPE_FONT_FIRST + FREESCOPE_FONT_COUNT) {
            cursor += 8u * scale;
            continue;
        }
        const uint16_t *glyph = freescope_barlow_glyphs[codepoint - FREESCOPE_FONT_FIRST];
        for (uint32_t y = 0; y < FREESCOPE_FONT_HEIGHT; ++y) {
            for (uint32_t x = 0; x < FREESCOPE_FONT_WIDTH; ++x) {
                if ((glyph[y] & (uint16_t)(1u << (15u - x))) != 0u) {
                    fill_rect(framebuffer, stride, format, cursor + x * scale, top + y * scale,
                              scale, scale, color);
                }
            }
        }
        cursor += 17u * scale;
    }
}

static void draw_scope(uint8_t *framebuffer,
                       uint32_t stride,
                       FreescopePixelFormat format,
                       uint32_t frame_index)
{
    clear(framebuffer, stride, format, color_xrgb(7, 12, 18));
    const uint32_t grid = color_xrgb(27, 53, 67);
    for (uint32_t x = 0; x < FREESCOPE_WIDTH; x += 120u) {
        fill_rect(framebuffer, stride, format, x, 80, 2, 900, grid);
    }
    for (uint32_t y = 80; y < 980; y += 90u) {
        fill_rect(framebuffer, stride, format, 0, y, FREESCOPE_WIDTH, 2, grid);
    }
    for (uint32_t x = 0; x + 1u < FREESCOPE_WIDTH; ++x) {
        uint32_t phase = (x + frame_index * 13u) % 720u;
        uint32_t wave = 530u + (phase < 360u ? phase : 720u - phase) / 3u;
        fill_rect(framebuffer, stride, format, x, wave, 3, 5, color_xrgb(73, 226, 178));
    }
    draw_border(framebuffer, stride, format, 0, 80, FREESCOPE_WIDTH, 900, 3, color_xrgb(89, 116, 128));
    draw_text(framebuffer, stride, format, 36, 24, "FREESCOPE SCOPE", 2, color_xrgb(223, 238, 242));
}

const char *freescope_scene_name(FreescopeScene scene)
{
    static const char *const names[FREESCOPE_SCENE_COUNT] = {
        "full_screen_fill", "rectangles", "image_blit", "text", "alpha_blend",
        "moving_image", "partial_refresh", "full_refresh", "animated_multi_widget", "scope"
    };
    return scene < FREESCOPE_SCENE_COUNT ? names[scene] : "unknown";
}

size_t freescope_pixel_bytes(FreescopePixelFormat format)
{
    return format == FREESCOPE_PIXEL_RGB565 ? 2u : 4u;
}

size_t freescope_framebuffer_bytes(FreescopePixelFormat format)
{
    return (size_t)FREESCOPE_WIDTH * FREESCOPE_HEIGHT * freescope_pixel_bytes(format);
}

static FreescopeDirtyRect partial_rectangle(uint32_t index, uint32_t frame)
{
    return (FreescopeDirtyRect){
        40u + ((index * 181u + frame * 37u) % 1920u),
        100u + ((index * 83u + frame * 19u) % 760u),
        160u,
        FREESCOPE_PARTIAL_RECT_HEIGHT
    };
}

size_t freescope_scene_dirty_rectangles(FreescopeScene scene,
                                        uint32_t frame_index,
                                        uint32_t frame_count,
                                        FreescopeDirtyRect *rectangles,
                                        size_t capacity)
{
    if (scene != FREESCOPE_SCENE_PARTIAL_REFRESH || frame_index == 0u ||
        capacity < 2u * FREESCOPE_PARTIAL_RECT_COUNT) {
        return 0u;
    }

    const uint32_t t = frame_count == 0u ? 0u : frame_index % frame_count;
    const uint32_t previous_t = frame_count == 0u ? 0u : (t + frame_count - 1u) % frame_count;
    for (uint32_t index = 0u; index < FREESCOPE_PARTIAL_RECT_COUNT; ++index) {
        rectangles[index] = partial_rectangle(index, previous_t);
        rectangles[index + FREESCOPE_PARTIAL_RECT_COUNT] = partial_rectangle(index, t);
    }
    return 2u * FREESCOPE_PARTIAL_RECT_COUNT;
}

void freescope_render_scene(FreescopeScene scene,
                            uint32_t frame_index,
                            uint32_t frame_count,
                            FreescopePixelFormat format,
                            uint8_t *framebuffer,
                            uint32_t stride_bytes)
{
    const uint32_t t = frame_count == 0u ? 0u : frame_index % frame_count;
    switch (scene) {
    case FREESCOPE_SCENE_FULL_SCREEN_FILL:
        clear(framebuffer, stride_bytes, format, color_xrgb((uint8_t)(20u + t * 7u), 42, 78));
        break;
    case FREESCOPE_SCENE_RECTANGLES:
        clear(framebuffer, stride_bytes, format, color_xrgb(12, 18, 27));
        for (uint32_t index = 0; index < 64u; ++index) {
            uint32_t x = (index * 137u + t * 11u) % 2000u;
            uint32_t y = (index * 71u + t * 5u) % 960u;
            uint32_t width = 70u + (index * 29u) % 280u;
            uint32_t height = 30u + (index * 17u) % 170u;
            fill_rect(framebuffer, stride_bytes, format, x, y, width, height,
                      color_xrgb((uint8_t)(30u + index * 3u), (uint8_t)(90u + index * 2u), (uint8_t)(140u + index)));
        }
        break;
    case FREESCOPE_SCENE_IMAGE_BLIT:
        clear(framebuffer, stride_bytes, format, color_xrgb(9, 15, 22));
        blit_image(framebuffer, stride_bytes, format, 952u, 412u, 256u, 256u);
        break;
    case FREESCOPE_SCENE_TEXT:
        clear(framebuffer, stride_bytes, format, color_xrgb(7, 11, 15));
        for (uint32_t line = 0; line < 18u; ++line) {
            draw_text(framebuffer, stride_bytes, format, 40u, 30u + line * 56u,
                      "Freescope Barlow benchmark 0123456789", 1u,
                      color_xrgb((uint8_t)(180u + line * 3u), 220u, 224u));
        }
        break;
    case FREESCOPE_SCENE_ALPHA_BLEND:
        clear(framebuffer, stride_bytes, format, color_xrgb(24, 30, 40));
        for (uint32_t row = 0; row < 9u; ++row) {
            for (uint32_t column = 0; column < 18u; ++column) {
                uint32_t background = color_xrgb((uint8_t)(22u + column * 4u),
                                                  (uint8_t)(32u + row * 5u), 52u);
                uint32_t foreground = color_xrgb(230u, (uint8_t)(80u + row * 11u),
                                                  (uint8_t)(70u + column * 7u));
                uint32_t alpha = 40u + ((row + column) * 17u) % 200u;
#if FREESCOPE_USE_NEON
                fill_blended_rect(framebuffer, stride_bytes, format,
                                  column * 120u, 90u + row * 100u, 108u, 78u,
                                  background, foreground, alpha);
#else
                fill_rect(framebuffer, stride_bytes, format, column * 120u, 90u + row * 100u,
                          108u, 78u, blend(background, foreground, alpha));
#endif
            }
        }
        break;
    case FREESCOPE_SCENE_MOVING_IMAGE:
        clear(framebuffer, stride_bytes, format, color_xrgb(10, 18, 24));
        blit_image(framebuffer, stride_bytes, format, 120u + (t * 67u) % 1500u, 390u, 384u, 256u);
        break;
    case FREESCOPE_SCENE_PARTIAL_REFRESH:
        if (frame_index == 0u) {
            clear(framebuffer, stride_bytes, format, color_xrgb(10, 15, 20));
            draw_border(framebuffer, stride_bytes, format, 0, 0, FREESCOPE_WIDTH, FREESCOPE_HEIGHT, 3, color_xrgb(90, 110, 120));
        }
        for (uint32_t index = 0; index < FREESCOPE_PARTIAL_RECT_COUNT; ++index) {
            FreescopeDirtyRect rectangle = partial_rectangle(index, t);
            fill_rect(framebuffer, stride_bytes, format, rectangle.left, rectangle.top,
                      rectangle.width, rectangle.height,
                      color_xrgb((uint8_t)(20u + index * 12u), 170u, 220u));
        }
        break;
    case FREESCOPE_SCENE_FULL_REFRESH:
        clear(framebuffer, stride_bytes, format, color_xrgb(4, 7, 10));
        draw_border(framebuffer, stride_bytes, format, 12, 12, FREESCOPE_WIDTH - 24u, FREESCOPE_HEIGHT - 24u,
                    12u, color_xrgb(110u, 186u, 218u));
        break;
    case FREESCOPE_SCENE_ANIMATED_MULTI_WIDGET:
        clear(framebuffer, stride_bytes, format, color_xrgb(13, 18, 24));
        for (uint32_t index = 0; index < 10u; ++index) {
            uint32_t x = 50u + (index % 5u) * 420u;
            uint32_t y = 60u + (index / 5u) * 460u;
            fill_rect(framebuffer, stride_bytes, format, x, y, 370u, 390u, color_xrgb(24, 34, 44));
            draw_border(framebuffer, stride_bytes, format, x, y, 370u, 390u, 4u, color_xrgb(65, 94, 105));
            uint32_t bar = 30u + ((t * (index + 3u) * 13u) % 270u);
            fill_rect(framebuffer, stride_bytes, format, x + 40u, y + 300u, bar, 24u, color_xrgb(80, 210, 168));
            draw_text(framebuffer, stride_bytes, format, x + 30u, y + 36u, "WIDGET", 1u, color_xrgb(220, 232, 235));
        }
        break;
    case FREESCOPE_SCENE_SCOPE:
        draw_scope(framebuffer, stride_bytes, format, t);
        break;
    default:
        clear(framebuffer, stride_bytes, format, 0);
        break;
    }
}

uint32_t freescope_crc32(const uint8_t *data, size_t size)
{
    uint32_t crc = 0xffffffffu;
    for (size_t index = 0; index < size; ++index) {
        crc ^= data[index];
        for (uint32_t bit = 0; bit < 8u; ++bit) {
            uint32_t mask = 0u - (crc & 1u);
            crc = (crc >> 1) ^ (0xedb88320u & mask);
        }
    }
    return ~crc;
}
