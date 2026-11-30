#include "../app/scene_engine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void emit_header(const char *path, const uint32_t crc[2][FREESCOPE_SCENE_COUNT])
{
    FILE *stream = fopen(path, "w");
    if (stream == NULL) {
        return;
    }
    fputs("#ifndef FREESCOPE_EXPECTED_CRC_H\n#define FREESCOPE_EXPECTED_CRC_H\n\n#include <stdint.h>\n#include \"scene_engine.h\"\n\n", stream);
    fprintf(stream, "static const uint32_t freescope_expected_crc[2][FREESCOPE_SCENE_COUNT] = {\n");
    for (unsigned int format = 0; format < 2u; ++format) {
        fprintf(stream, "    {");
        for (unsigned int scene = 0; scene < FREESCOPE_SCENE_COUNT; ++scene) {
            fprintf(stream, "%s0x%08xu", scene == 0u ? "" : ", ", crc[format][scene]);
        }
        fprintf(stream, "}%s\n", format == 0u ? "," : "");
    }
    fprintf(stream, "};\n\n#endif\n");
    fclose(stream);
}

int main(int argc, char **argv)
{
    const unsigned int frames = 12u;
    uint32_t crc[2][FREESCOPE_SCENE_COUNT] = {{0u}};
    for (unsigned int format = 0; format < 2u; ++format) {
        FreescopePixelFormat pixel_format = (FreescopePixelFormat)format;
        size_t bytes = freescope_framebuffer_bytes(pixel_format);
        uint8_t *framebuffer = (uint8_t *)malloc(bytes);
        if (framebuffer == NULL) {
            fprintf(stderr, "allocation failed for %zu bytes\n", bytes);
            return 2;
        }
        uint32_t stride = FREESCOPE_WIDTH * (uint32_t)freescope_pixel_bytes(pixel_format);
        for (unsigned int scene = 0; scene < FREESCOPE_SCENE_COUNT; ++scene) {
            for (unsigned int frame = 0; frame < frames; ++frame) {
                freescope_render_scene((FreescopeScene)scene, frame, frames, pixel_format,
                                       framebuffer, stride);
            }
            crc[format][scene] = freescope_crc32(framebuffer, bytes);
            printf("format=%s scene=%s frames=%u crc32=0x%08x\n",
                   format == FREESCOPE_PIXEL_RGB565 ? "RGB565" : "XRGB8888",
                   freescope_scene_name((FreescopeScene)scene), frames, crc[format][scene]);
        }
        free(framebuffer);
    }
    if (argc == 3 && strcmp(argv[1], "--emit-header") == 0) {
        emit_header(argv[2], crc);
    }
    return 0;
}
