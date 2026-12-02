#pragma once

#include "flash_hal.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace freescope::storage {

constexpr std::uint32_t kFlashPageSize = 256U;
constexpr std::uint32_t kFlashSector4k = 4096U;
constexpr std::uint32_t kFlashBlock64k = 65536U;
constexpr std::uint32_t kBootRomLimitBytes = 16U * 1024U * 1024U;
constexpr std::uint32_t kMultiBootAlignBytes = 32768U;
constexpr std::uint32_t kMinFlashSizeBytes = 32U * 1024U * 1024U;
constexpr std::uint32_t kLayoutVersion = 1U;
constexpr std::uint32_t kBootCtlMagic = 0x46534243U; /* "FSBC" */

enum class PartitionId : std::uint8_t {
    Boot0 = 0,
    BootCtl = 1,
    SlotA = 2,
    SlotB = 3,
    Factory = 4,
    SysFs = 5,
    Fonts = 6,
    MediaFs = 7,
    Count = 8,
};

struct PartitionEntry {
    PartitionId id = PartitionId::Boot0;
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
    std::uint32_t eraseBlockSize = kFlashBlock64k;
    bool readOnlyRuntime = false;
    bool bootCritical = false;
    const char* name = "";
};

struct FlashLayout {
    std::uint32_t layoutVersion = kLayoutVersion;
    std::uint64_t flashSizeBytes = 0;
    std::array<PartitionEntry, static_cast<std::size_t>(PartitionId::Count)> partitions{};
    std::uint32_t crc32 = 0;

    const PartitionEntry& get(PartitionId id) const
    {
        return partitions[static_cast<std::size_t>(id)];
    }
};

/* Pure function: derive canonical partition layout from probed flash capacity (>= 32 MiB, 64 KiB multiple). */
bool deriveFlashLayout(std::uint64_t flashSizeBytes, FlashLayout& outLayout);

/* Strictly validate layout against canonical fixed offsets, flags, BootROM <16 MiB, alignment, and CRC32. */
bool validateFlashLayout(const FlashLayout& layout);

enum class BootSlot : std::uint8_t {
    SlotA = 0,
    SlotB = 1,
};

enum class BootCtlStatus : std::uint8_t {
    Ok = 0,
    InvalidArg,
    NotFound,
    LayoutMismatchReadOnly, /* Valid BOOTCTL exists, but flashSize/layoutVersion/layoutCrc disagrees -> read-only alarm! */
    IoError,
};

/* Dual-sector alternating BOOTCTL record (stored in 0x0080000 sector 0 and 0x0090000 sector 1). */
struct BootCtlRecord {
    std::uint32_t magic = kBootCtlMagic;
    std::uint32_t seq = 0;
    std::uint32_t layoutVersion = kLayoutVersion;
    std::uint64_t flashSizeBytes = 0;
    std::uint32_t layoutCrc32 = 0;
    std::uint8_t activeSlot = 0;      /* 0 = SlotA, 1 = SlotB */
    std::uint8_t confirmed = 1;       /* 0 = pending verification, 1 = healthy */
    std::uint8_t bootAttempts = 0;    /* incremented by BOOT0 until confirmed */
    std::uint8_t maxAttempts = 3;
    std::uint32_t slotACrc32 = 0;
    std::uint32_t slotBCrc32 = 0;
    std::uint32_t slotAVersion = 0;
    std::uint32_t slotBVersion = 0;
    std::uint32_t recordCrc32 = 0;
};

constexpr std::size_t kBootCtlWireBytes = 52U;
bool encodeBootCtl(const BootCtlRecord& rec, std::uint8_t out[kBootCtlWireBytes]);
bool decodeBootCtl(const std::uint8_t in[kBootCtlWireBytes], BootCtlRecord& out);

/* Select newest valid BOOTCTL record from two alternating sectors (power-loss safe). */
bool selectActiveBootCtl(const std::uint8_t* sec0, std::size_t len0,
                         const std::uint8_t* sec1, std::size_t len1,
                         BootCtlRecord& outActive, std::uint8_t& outSectorIndex);

/* Apply BOOT0 boot-attempt logic: increments attempts if unconfirmed; rolls back when attempts >= maxAttempts. */
BootSlot stepBootSelection(BootCtlRecord& rec, bool& outRolledBack);

/* Production dual-sector BOOTCTL store: reads & validates against probed layout, commits atomically to inactive sector. */
class BootCtlStore {
public:
    static BootCtlStatus loadActive(const FlashHal& hal, const FlashLayout& probedLayout,
                                    BootCtlRecord& outActive, std::uint8_t& outSectorIndex);
    static BootCtlStatus commitNext(FlashHal& hal, const FlashLayout& layout,
                                    const BootCtlRecord& nextRec, std::uint8_t currentSectorIndex,
                                    std::uint8_t& outNewSectorIndex);
};

} // namespace freescope::storage
