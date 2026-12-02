#pragma once

#include <cstddef>
#include <cstdint>

namespace freescope::storage {

enum class FlashStatus : std::uint8_t {
    Ok = 0,
    InvalidArg,
    OutOfRange,
    AlignmentError,
    NotErased,
    IoError,
    PowerLoss,
    ReadOnly,
    Unsupported,
};

struct JedecId {
    std::uint8_t manufacturer = 0;
    std::uint8_t memoryType = 0;
    std::uint8_t capacityCode = 0;
};

/* Freestanding NOR Flash hardware abstraction (implemented by PC simulator or Zynq CPU1 QSPI driver). */
class FlashHal {
public:
    virtual ~FlashHal() = default;

    virtual FlashStatus readJedecId(JedecId& out) const = 0;
    virtual FlashStatus readSfdp(std::uint32_t offset, std::uint8_t* dst, std::size_t len) const = 0;
    virtual std::uint64_t sizeBytes() const = 0;
    virtual FlashStatus read(std::uint32_t offset, std::uint8_t* dst, std::size_t len) const = 0;
    virtual FlashStatus program(std::uint32_t offset, const std::uint8_t* src, std::size_t len) = 0;
    virtual FlashStatus erase4k(std::uint32_t offset) = 0;
    virtual FlashStatus erase64k(std::uint32_t offset) = 0;
    virtual FlashStatus sync() = 0;
};

} // namespace freescope::storage
