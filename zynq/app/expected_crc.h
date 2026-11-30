#ifndef FREESCOPE_EXPECTED_CRC_H
#define FREESCOPE_EXPECTED_CRC_H

#include <stdint.h>
#include "scene_engine.h"

static const uint32_t freescope_expected_crc[2][FREESCOPE_SCENE_COUNT] = {
    {0x75b92390u, 0xda462236u, 0xf8b886feu, 0xf81c515fu, 0x70543150u, 0x52466c7cu, 0xc6135cb9u, 0x043f8acfu, 0xcd1a06b4u, 0x9da9a1f1u},
    {0x17e1a18fu, 0x3e8e925fu, 0x343ec260u, 0x2bac3134u, 0x96df0e11u, 0xce50f57eu, 0x6c6e4c7cu, 0xf6a1653cu, 0xd4a1d9a0u, 0x5cca1ffbu}
};

#endif
