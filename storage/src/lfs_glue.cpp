#include "lfs_glue.hpp"

#include <cstring>

namespace freescope::storage {

bool LfsPartitionGlue::configure(FlashHal* hal, const PartitionEntry& part)
{
    configured_ = false;
    /* Hard guard: littlefs MUST ONLY bind to runtime-writable FS partitions (SYSFS / MEDIAFS),
       NEVER to BOOT0, BOOTCTL, SLOT_A, SLOT_B, FACTORY, or FONTS! */
    if(hal == nullptr || part.size == 0U ||
       part.readOnlyRuntime || part.bootCritical ||
       (part.id != PartitionId::SysFs && part.id != PartitionId::MediaFs) ||
       (part.eraseBlockSize != kFlashSector4k && part.eraseBlockSize != kFlashBlock64k) ||
       (part.size % part.eraseBlockSize) != 0U) {
        return false;
    }
    const std::uint64_t end = static_cast<std::uint64_t>(part.offset) + static_cast<std::uint64_t>(part.size);
    if(end > hal->sizeBytes() || end > 0xFFFFFFFFULL) {
        return false;
    }

    hal_ = hal;
    part_ = part;
    std::memset(&lfs_, 0, sizeof(lfs_));
    std::memset(&cfg_, 0, sizeof(cfg_));

    const lfs_size_t cacheSize = (part.eraseBlockSize >= kFlashBlock64k) ? 4096U : 512U;
    cfg_.context = this;
    cfg_.read = &LfsPartitionGlue::bdRead;
    cfg_.prog = &LfsPartitionGlue::bdProg;
    cfg_.erase = &LfsPartitionGlue::bdErase;
    cfg_.sync = &LfsPartitionGlue::bdSync;
    cfg_.read_size = 16U;
    cfg_.prog_size = kFlashPageSize;
    cfg_.block_size = part.eraseBlockSize;
    cfg_.block_count = part.size / part.eraseBlockSize;
    cfg_.block_cycles = 500;
    cfg_.cache_size = cacheSize;
    cfg_.lookahead_size = kLfsLookaheadBytes;
    cfg_.name_max = 255U;
    cfg_.read_buffer = readBuf_.data();
    cfg_.prog_buffer = progBuf_.data();
    cfg_.lookahead_buffer = lookaheadBuf_.data();
    configured_ = true;
    return true;
}

int LfsPartitionGlue::bdRead(const lfs_config* c, lfs_block_t block, lfs_off_t off, void* buffer, lfs_size_t size)
{
    const auto* self = static_cast<const LfsPartitionGlue*>(c->context);
    if(self == nullptr || self->hal_ == nullptr || block >= c->block_count ||
       static_cast<std::uint64_t>(off) + static_cast<std::uint64_t>(size) > c->block_size) {
        return LFS_ERR_INVAL;
    }
    const std::uint64_t addr64 = static_cast<std::uint64_t>(self->part_.offset) +
                                 static_cast<std::uint64_t>(block) * c->block_size + off;
    const std::uint64_t partEnd = static_cast<std::uint64_t>(self->part_.offset) + self->part_.size;
    if(addr64 + size > partEnd || addr64 + size > 0xFFFFFFFFULL) {
        return LFS_ERR_INVAL;
    }
    const FlashStatus st = self->hal_->read(static_cast<std::uint32_t>(addr64),
                                            static_cast<std::uint8_t*>(buffer), size);
    return (st == FlashStatus::Ok) ? LFS_ERR_OK : LFS_ERR_IO;
}

int LfsPartitionGlue::bdProg(const lfs_config* c, lfs_block_t block, lfs_off_t off, const void* buffer, lfs_size_t size)
{
    auto* self = static_cast<LfsPartitionGlue*>(c->context);
    if(self == nullptr || self->hal_ == nullptr || block >= c->block_count ||
       static_cast<std::uint64_t>(off) + static_cast<std::uint64_t>(size) > c->block_size) {
        return LFS_ERR_INVAL;
    }
    const std::uint64_t addr64 = static_cast<std::uint64_t>(self->part_.offset) +
                                 static_cast<std::uint64_t>(block) * c->block_size + off;
    const std::uint64_t partEnd = static_cast<std::uint64_t>(self->part_.offset) + self->part_.size;
    if(addr64 + size > partEnd || addr64 + size > 0xFFFFFFFFULL) {
        return LFS_ERR_INVAL;
    }
    const FlashStatus st = self->hal_->program(static_cast<std::uint32_t>(addr64),
                                               static_cast<const std::uint8_t*>(buffer), size);
    return (st == FlashStatus::Ok) ? LFS_ERR_OK : LFS_ERR_IO;
}

int LfsPartitionGlue::bdErase(const lfs_config* c, lfs_block_t block)
{
    auto* self = static_cast<LfsPartitionGlue*>(c->context);
    if(self == nullptr || self->hal_ == nullptr || block >= c->block_count) {
        return LFS_ERR_INVAL;
    }
    const std::uint64_t addr64 = static_cast<std::uint64_t>(self->part_.offset) +
                                 static_cast<std::uint64_t>(block) * c->block_size;
    const std::uint64_t partEnd = static_cast<std::uint64_t>(self->part_.offset) + self->part_.size;
    if(addr64 + c->block_size > partEnd || addr64 + c->block_size > 0xFFFFFFFFULL) {
        return LFS_ERR_INVAL;
    }
    const FlashStatus st = (c->block_size == kFlashBlock64k)
        ? self->hal_->erase64k(static_cast<std::uint32_t>(addr64))
        : self->hal_->erase4k(static_cast<std::uint32_t>(addr64));
    return (st == FlashStatus::Ok) ? LFS_ERR_OK : LFS_ERR_IO;
}

int LfsPartitionGlue::bdSync(const lfs_config* c)
{
    auto* self = static_cast<LfsPartitionGlue*>(c->context);
    if(self == nullptr || self->hal_ == nullptr) {
        return LFS_ERR_INVAL;
    }
    return (self->hal_->sync() == FlashStatus::Ok) ? LFS_ERR_OK : LFS_ERR_IO;
}

} // namespace freescope::storage
