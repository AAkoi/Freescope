#pragma once

#include "flash_hal.hpp"

#include <cstddef>
#include <cstdint>

namespace freescope::storage {

enum class FlashProbeStatus : std::uint8_t {
    Ok = 0,
    HalError,
    UnsupportedDevice,
    CapacityTooSmall,
    CapacityMismatch,
    InvalidSfdp,
};

struct FlashDeviceInfo {
    JedecId jedec{};
    std::uint64_t capacityBytes = 0;
    std::uint32_t pageSize = 256;
    std::uint32_t sectorSize4k = 4096;
    std::uint32_t blockSize64k = 65536;
    bool sfdpValid = false;
    bool supports4ByteOpcodes = false;
    bool dualDie = false;
    bool verifiedHardware = false; /* false for 512Mbit parts awaiting datasheet confirmation */
    const char* partName = "UNKNOWN";
};

/* Parse JESD216 SFDP buffer (header + Basic Flash Parameter Table) to extract exact density in bytes. */
bool parseSfdpCapacity(const std::uint8_t* sfdp, std::size_t len,
                       std::uint64_t& outCapacityBytes, bool& outSupports4Byte);

/* Lookup known NOR flash part from JEDEC ID table (never uses naive 1 << capacityCode). */
bool lookupJedecTable(const JedecId& id, FlashDeviceInfo& outInfo);

/* Probe FlashHal via SFDP (primary) + JEDEC table (fallback & cross-check). Rejects < 32 MiB or mismatches. */
FlashProbeStatus probeFlash(const FlashHal& hal, FlashDeviceInfo& outInfo);

} // namespace freescope::storage
