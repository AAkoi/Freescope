#pragma once

#include <cstddef>
#include <cstdint>

namespace freescope::storage {

inline std::uint32_t crc32Update(std::uint32_t state, const std::uint8_t* data, std::size_t len)
{
    if(data == nullptr) {
        return state;
    }
    std::uint32_t crc = ~state;
    for(std::size_t i = 0; i < len; ++i) {
        crc ^= static_cast<std::uint32_t>(data[i]);
        for(unsigned bit = 0; bit < 8U; ++bit) {
            const std::uint32_t mask = 0U - (crc & 1U);
            crc = (crc >> 1U) ^ (0xEDB88320U & mask);
        }
    }
    return ~crc;
}

inline std::uint32_t crc32Compute(const void* data, std::size_t len)
{
    return crc32Update(0U, static_cast<const std::uint8_t*>(data), len);
}

} // namespace freescope::storage
