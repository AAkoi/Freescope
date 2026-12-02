#pragma once

#include "flash_hal.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace freescope::storage::sim {

/* Strict NOR Flash simulator:
   - Erased state is 0xFF
   - Program can ONLY clear bits (1 -> 0); attempting 0 -> 1 returns FlashStatus::NotErased
   - Supports optional backing image file + deterministic power-loss cut injection (after N write/erase ops). */
class FlashHalSim final : public FlashHal {
public:
    explicit FlashHalSim(std::uint64_t sizeBytes,
                         JedecId jedec = {0xEFU, 0x40U, 0x19U},
                         std::string backingFile = {});

    /* Build authentic JESD216 SFDP table matching the simulated capacity (32 MiB or 64 MiB). */
    void configureDefaultSfdp();
    void setCustomSfdp(const std::vector<std::uint8_t>& sfdp);

    /* Power-loss fault injection: fail with FlashStatus::PowerLoss on the Nth write/erase op (0 = disabled).
       When triggered during program/erase, partially corrupts the target range to simulate mid-op power cut! */
    void armPowerLossAfterOps(std::uint64_t opsUntilCut, std::uint32_t seed = 1U);
    void clearPowerLoss();
    bool powerCutTriggered() const { return powerCutTriggered_; }
    std::uint64_t opCount() const { return opCount_; }
    std::uint64_t eraseCount4k() const { return erase4kCount_; }
    std::uint64_t eraseCount64k() const { return erase64kCount_; }
    std::uint64_t programByteCount() const { return programBytes_; }

    /* Snapshot / restore RAM image (fast fuzzing without disk I/O). */
    const std::vector<std::uint8_t>& rawData() const { return data_; }
    void loadRawData(const std::vector<std::uint8_t>& raw) { data_ = raw; }

    FlashStatus readJedecId(JedecId& out) const override;
    FlashStatus readSfdp(std::uint32_t offset, std::uint8_t* dst, std::size_t len) const override;
    std::uint64_t sizeBytes() const override { return data_.size(); }
    FlashStatus read(std::uint32_t offset, std::uint8_t* dst, std::size_t len) const override;
    FlashStatus program(std::uint32_t offset, const std::uint8_t* src, std::size_t len) override;
    FlashStatus erase4k(std::uint32_t offset) override;
    FlashStatus erase64k(std::uint32_t offset) override;
    FlashStatus sync() override;

private:
    bool checkPowerCut(std::uint32_t offset, std::size_t len, bool isErase);

    JedecId jedec_{};
    std::string backingFile_;
    std::vector<std::uint8_t> data_;
    std::vector<std::uint8_t> sfdp_;
    std::uint64_t opCount_ = 0;
    std::uint64_t cutAtOp_ = 0;
    std::uint32_t cutSeed_ = 1U;
    bool powerCutTriggered_ = false;
    std::uint64_t erase4kCount_ = 0;
    std::uint64_t erase64kCount_ = 0;
    std::uint64_t programBytes_ = 0;
};

} // namespace freescope::storage::sim
