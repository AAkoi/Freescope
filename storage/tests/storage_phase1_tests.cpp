#include "flash_hal_sim.hpp"
#include "flash_layout.hpp"
#include "flash_probe.hpp"
#include "lfs_volume.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace freescope::storage;
using namespace freescope::storage::sim;

#define CHECK(cond)                                                                             \
    do {                                                                                        \
        if(!(cond)) {                                                                           \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << ": " #cond << "\n";         \
            std::exit(1);                                                                       \
        }                                                                                       \
    } while(0)

void testLayout32And64()
{
    const std::uint64_t sizes[2] = {32ULL * 1024ULL * 1024ULL, 64ULL * 1024ULL * 1024ULL};
    const std::uint32_t expectedMedia[2] = {12U * 1024U * 1024U, 44U * 1024U * 1024U};
    for(int i = 0; i < 2; ++i) {
        FlashLayout layout{};
        CHECK(deriveFlashLayout(sizes[i], layout));
        CHECK(validateFlashLayout(layout));
        CHECK(layout.get(PartitionId::MediaFs).size == expectedMedia[i]);
        CHECK(layout.get(PartitionId::MediaFs).offset == 0x1400000U);
        CHECK(layout.get(PartitionId::Fonts).size == 2U * 1024U * 1024U);
        for(const auto& p : layout.partitions) {
            CHECK((p.offset % kFlashBlock64k) == 0U);
            CHECK((p.size % kFlashBlock64k) == 0U);
            if(p.bootCritical) {
                CHECK(static_cast<std::uint64_t>(p.offset) + p.size <= kBootRomLimitBytes);
                CHECK((p.offset % kMultiBootAlignBytes) == 0U);
            }
        }
        /* Tampered CRC or spoofed bootCritical flag MUST fail validation! */
        FlashLayout bad = layout;
        bad.crc32 ^= 1U;
        CHECK(!validateFlashLayout(bad));
        FlashLayout spoofed = layout;
        spoofed.partitions[static_cast<std::size_t>(PartitionId::SlotA)].bootCritical = false;
        CHECK(!validateFlashLayout(spoofed));
    }
    FlashLayout small{};
    CHECK(!deriveFlashLayout(16ULL * 1024ULL * 1024ULL, small));
}

void testSfdpAndJedecProbe()
{
    /* W25Q256JV (32 MiB): exact JESD216B SFDP bytes per Winbond W25Q256JV Rev.G §8.2.36 (Table 8.2.36):
       Header @ 0x00: 53 46 44 50 06 01 01 FF
       Param Hdr 0 (BFPT @ 0x80, 16 DWORDs): 00 06 01 10 80 00 00 FF
       BFPT @ 0x80 DWORD1=E5 20 F3 FF (0xFFF320E5), DWORD2=FF FF FF 0F (0x0FFFFFFF = 256Mbit - 1) */
    std::vector<std::uint8_t> w25q256Sfdp(256U, 0xFFU);
    const std::uint8_t w25Hdr[16] = {
        0x53U, 0x46U, 0x44U, 0x50U, 0x06U, 0x01U, 0x00U, 0xFFU,
        0x00U, 0x06U, 0x01U, 0x10U, 0x80U, 0x00U, 0x00U, 0xFFU,
    };
    const std::uint8_t w25Bfpt[8] = {
        0xE5U, 0x20U, 0xF3U, 0xFFU, /* DWORD1: 4K erase=0x20, 3B/4B addr */
        0xFFU, 0xFFU, 0xFFU, 0x0FU, /* DWORD2: 256 Mbit = 32 MiB */
    };
    std::memcpy(w25q256Sfdp.data(), w25Hdr, sizeof(w25Hdr));
    std::memcpy(w25q256Sfdp.data() + 0x80U, w25Bfpt, sizeof(w25Bfpt));

    FlashHalSim sim32(32ULL * 1024ULL * 1024ULL, {0xEFU, 0x40U, 0x19U});
    sim32.setCustomSfdp(w25q256Sfdp);
    FlashDeviceInfo info32{};
    CHECK(probeFlash(sim32, info32) == FlashProbeStatus::Ok);
    CHECK(info32.capacityBytes == 32ULL * 1024ULL * 1024ULL);
    CHECK(info32.sfdpValid && info32.supports4ByteOpcodes);

    /* W25Q512JV (64 MiB): JEDEC capacity byte is 0x20 (NOT 0x1A!) + SFDP cross-check */
    FlashHalSim sim64(64ULL * 1024ULL * 1024ULL, {0xEFU, 0x40U, 0x20U});
    FlashDeviceInfo info64{};
    CHECK(probeFlash(sim64, info64) == FlashProbeStatus::Ok);
    CHECK(info64.capacityBytes == 64ULL * 1024ULL * 1024ULL);
    CHECK(info64.sfdpValid && info64.supports4ByteOpcodes);

    /* Mismatch between JEDEC (32M) and SFDP (64M) must reject cleanly */
    FlashHalSim mismatch(64ULL * 1024ULL * 1024ULL, {0xEFU, 0x40U, 0x19U});
    FlashDeviceInfo infoBad{};
    CHECK(probeFlash(mismatch, infoBad) == FlashProbeStatus::CapacityMismatch);

    /* Unknown JEDEC MUST be rejected even with valid 32 MiB SFDP (never admit unverified part)! */
    FlashHalSim unverifiedPart(32ULL * 1024ULL * 1024ULL, {0x12U, 0x40U, 0x19U});
    unverifiedPart.setCustomSfdp(w25q256Sfdp);
    CHECK(probeFlash(unverifiedPart, infoBad) == FlashProbeStatus::UnsupportedDevice);

    /* Undersized 16 MiB chip must reject cleanly */
    FlashHalSim sim16(16ULL * 1024ULL * 1024ULL, {0xEFU, 0x40U, 0x18U});
    CHECK(probeFlash(sim16, infoBad) == FlashProbeStatus::CapacityTooSmall);

    /* Malformed SFDP (BFPT pointer overlapping header) must reject */
    auto badPtr = w25q256Sfdp;
    badPtr[12] = 0x04U; /* ptr = 4 < headersEnd (16) */
    std::uint64_t cap = 0;
    bool s4b = false;
    CHECK(!parseSfdpCapacity(badPtr.data(), badPtr.size(), cap, s4b));
}

void testStrictNorSafetyAndBootCtlStore()
{
    FlashHalSim sim(32ULL * 1024ULL * 1024ULL);
    const std::uint8_t a[4] = {0xAAU, 0x55U, 0x0FU, 0xF0U};
    const std::uint8_t b[4] = {0xFFU, 0x55U, 0x0FU, 0xF0U};
    CHECK(sim.program(0x1000000U, a, 4U) == FlashStatus::Ok);
    CHECK(sim.program(0x1000000U, b, 4U) == FlashStatus::NotErased);
    CHECK(sim.erase4k(0x1000000U) == FlashStatus::Ok);
    CHECK(sim.program(0x1000000U, b, 4U) == FlashStatus::Ok);

    FlashLayout layout32{}, layout64{};
    CHECK(deriveFlashLayout(32ULL * 1024ULL * 1024ULL, layout32));
    CHECK(deriveFlashLayout(64ULL * 1024ULL * 1024ULL, layout64));

    /* LfsPartitionGlue MUST refuse BOOT0, FACTORY, FONTS, SLOT_A (hard partition safety guard)! */
    LfsVolume badVol;
    CHECK(badVol.mount(&sim, layout32.get(PartitionId::Boot0), true) == VolumeStatus::InvalidArg);
    CHECK(badVol.mount(&sim, layout32.get(PartitionId::Factory), true) == VolumeStatus::InvalidArg);
    CHECK(badVol.mount(&sim, layout32.get(PartitionId::SlotA), true) == VolumeStatus::InvalidArg);
    CHECK(badVol.mount(&sim, layout32.get(PartitionId::Fonts), true) == VolumeStatus::InvalidArg);

    /* Production BootCtlStore: commit alternating sectors + detect layout mismatch as ReadOnly! */
    BootCtlRecord r0{};
    r0.seq = 1U;
    r0.flashSizeBytes = layout32.flashSizeBytes;
    r0.layoutCrc32 = layout32.crc32;
    r0.activeSlot = 0U;
    r0.confirmed = 1U;
    std::uint8_t sec = 0U;
    CHECK(BootCtlStore::commitNext(sim, layout32, r0, 1U, sec) == BootCtlStatus::Ok && sec == 0U);

    BootCtlRecord loaded{};
    std::uint8_t loadedSec = 99U;
    CHECK(BootCtlStore::loadActive(sim, layout32, loaded, loadedSec) == BootCtlStatus::Ok);
    CHECK(loadedSec == 0U && loaded.seq == 1U && loaded.activeSlot == 0U);

    /* Probed 64 MiB layout vs 32 MiB BOOTCTL record MUST return LayoutMismatchReadOnly! */
    CHECK(BootCtlStore::loadActive(sim, layout64, loaded, loadedSec) == BootCtlStatus::LayoutMismatchReadOnly);

    /* 3 failed boot attempts on unconfirmed SlotB -> rolls back to SlotA */
    BootCtlRecord r1 = r0;
    r1.seq = 2U;
    r1.activeSlot = 1U;
    r1.confirmed = 0U;
    r1.bootAttempts = 0U;
    r1.maxAttempts = 3U;
    bool rolledBack = false;
    CHECK(stepBootSelection(r1, rolledBack) == BootSlot::SlotB && !rolledBack && r1.bootAttempts == 1U);
    CHECK(stepBootSelection(r1, rolledBack) == BootSlot::SlotB && !rolledBack && r1.bootAttempts == 2U);
    CHECK(stepBootSelection(r1, rolledBack) == BootSlot::SlotB && !rolledBack && r1.bootAttempts == 3U);
    CHECK(stepBootSelection(r1, rolledBack) == BootSlot::SlotA && rolledBack && r1.confirmed == 1U);
}

void testLfsVolumeParameterized(std::uint64_t flashSize, JedecId jedec)
{
    FlashHalSim sim(flashSize, jedec);
    FlashLayout layout{};
    CHECK(deriveFlashLayout(flashSize, layout));

    LfsVolume sysfs, mediafs;
    bool sysFmt = false, medFmt = false;
    CHECK(sysfs.mount(&sim, layout.get(PartitionId::SysFs), true, &sysFmt) == VolumeStatus::Ok && sysFmt);
    CHECK(mediafs.mount(&sim, layout.get(PartitionId::MediaFs), true, &medFmt) == VolumeStatus::Ok && medFmt);

    /* Quota floor cannot be bypassed via setFreeReservePercent(0) */
    sysfs.setFreeReservePercent(0U);
    CHECK(sysfs.freeReservePercent() == 10U);

    /* User paths ending in ".tmp" MUST be rejected */
    const std::uint8_t tiny[4] = {1, 2, 3, 4};
    CHECK(mediafs.writeFileAtomic("/report.tmp", tiny, 4U) == VolumeStatus::InvalidArg);

    /* UTF-8 Chinese filename CRUD + subdirectories */
    CHECK(mediafs.mkdir("/shots") == VolumeStatus::Ok);
    CHECK(mediafs.mkdir("/pdf") == VolumeStatus::Ok);
    const char* cnShot = "/shots/示波器截图_通道1_2026.png";
    const char* cnPdf = "/pdf/电源纹波测试报告_中文.pdf";
    std::vector<std::uint8_t> payload(24576U);
    for(std::size_t i = 0; i < payload.size(); ++i) payload[i] = static_cast<std::uint8_t>((i * 37U + 13U) & 0xFFU);

    CHECK(mediafs.writeFileAtomic(cnShot, payload.data(), payload.size()) == VolumeStatus::Ok);
    CHECK(mediafs.writeFileAtomic(cnPdf, payload.data(), 4096U) == VolumeStatus::Ok);

    std::vector<std::uint8_t> readBack(payload.size());
    std::size_t got = 0U;
    CHECK(mediafs.readFile(cnShot, readBack.data(), readBack.size(), got) == VolumeStatus::Ok);
    CHECK(got == payload.size() && readBack == payload);

    DirEntryInfo entries[8]{};
    std::size_t count = 0U;
    std::uint32_t nextCur = 0U;
    bool eof = false;
    CHECK(mediafs.listDir("/shots", 0U, entries, 8U, count, nextCur, eof) == VolumeStatus::Ok);
    CHECK(count == 1U && eof && std::string(entries[0].name) == "示波器截图_通道1_2026.png");

    /* Quota check (>= 10% free reserve): request exceeding 90% of SYSFS (2 MiB) MUST reject */
    std::vector<std::uint8_t> huge(1900U * 1024U, 0x42U);
    CHECK(sysfs.writeFileAtomic("/too_big.bin", huge.data(), huge.size()) == VolumeStatus::QuotaExceeded);

    CHECK(sysfs.unmount() == VolumeStatus::Ok);
    CHECK(mediafs.unmount() == VolumeStatus::Ok);

    /* Blocker regression: corrupt superblock on a POPULATED partition MUST NOT auto-format! */
    const auto savedImg = sim.rawData();
    const std::uint32_t sysOff = layout.get(PartitionId::SysFs).offset;
    const std::uint8_t zero[16]{};
    CHECK(sim.program(sysOff, zero, sizeof(zero)) == FlashStatus::Ok);
    CHECK(sim.program(sysOff + kFlashSector4k, zero, sizeof(zero)) == FlashStatus::Ok);
    bool formattedOnCorrupt = false;
    CHECK(sysfs.mount(&sim, layout.get(PartitionId::SysFs), true, &formattedOnCorrupt) ==
          VolumeStatus::CorruptNeedsManualFormat);
    CHECK(!formattedOnCorrupt);
    sim.loadRawData(savedImg);

    /* Remount intact volume without format: data must persist */
    bool sysFmt2 = true;
    CHECK(sysfs.mount(&sim, layout.get(PartitionId::SysFs), false, &sysFmt2) == VolumeStatus::Ok && !sysFmt2);
    CHECK(mediafs.mount(&sim, layout.get(PartitionId::MediaFs), false, &medFmt) == VolumeStatus::Ok && !medFmt);
    CHECK(mediafs.readFile(cnShot, readBack.data(), readBack.size(), got) == VolumeStatus::Ok && got == payload.size());
    CHECK(sysfs.unmount() == VolumeStatus::Ok);
    CHECK(mediafs.unmount() == VolumeStatus::Ok);
}

void testPowerLossFuzz10000ActualCuts()
{
    constexpr std::uint64_t kSize = 32ULL * 1024ULL * 1024ULL;
    FlashLayout layout{};
    CHECK(deriveFlashLayout(kSize, layout));

    FlashHalSim baseSim(kSize);
    LfsVolume sysfs, mediafs;
    CHECK(sysfs.mount(&baseSim, layout.get(PartitionId::SysFs), true) == VolumeStatus::Ok);
    CHECK(mediafs.mount(&baseSim, layout.get(PartitionId::MediaFs), true) == VolumeStatus::Ok);
    CHECK(mediafs.mkdir("/shots") == VolumeStatus::Ok);

    std::vector<std::uint8_t> v0Sys(3072U, 0xA5U);
    std::vector<std::uint8_t> v1Sys(3072U, 0x5AU);
    std::vector<std::uint8_t> v0Med(70000U, 0x33U);
    std::vector<std::uint8_t> v1Med(70000U, 0xCCU);
    CHECK(sysfs.writeFileAtomic("/settings.bin", v0Sys.data(), v0Sys.size()) == VolumeStatus::Ok);
    CHECK(mediafs.writeFileAtomic("/shots/last.png", v0Med.data(), v0Med.size()) == VolumeStatus::Ok);
    CHECK(sysfs.unmount() == VolumeStatus::Ok);
    CHECK(mediafs.unmount() == VolumeStatus::Ok);

    const auto baselineImage = baseSim.rawData();
    FlashHalSim measureSim(kSize);
    measureSim.loadRawData(baselineImage);
    LfsVolume mSys, mMed;
    CHECK(mSys.mount(&measureSim, layout.get(PartitionId::SysFs), false) == VolumeStatus::Ok);
    const std::uint64_t op0 = measureSim.opCount();
    CHECK(mSys.writeFileAtomic("/settings.bin", v1Sys.data(), v1Sys.size()) == VolumeStatus::Ok);
    const std::uint64_t sysOps = measureSim.opCount() - op0;
    CHECK(mSys.unmount() == VolumeStatus::Ok);
    CHECK(mMed.mount(&measureSim, layout.get(PartitionId::MediaFs), false) == VolumeStatus::Ok);
    const std::uint64_t op1 = measureSim.opCount();
    CHECK(mMed.writeFileAtomic("/shots/last.png", v1Med.data(), v1Med.size()) == VolumeStatus::Ok);
    const std::uint64_t medOps = measureSim.opCount() - op1;
    CHECK(mMed.unmount() == VolumeStatus::Ok);
    CHECK(sysOps >= 4ULL && medOps >= 4ULL);

    std::uint32_t rng = 0xC0FFEE11U;
    auto nextRng = [&]() -> std::uint32_t {
        rng ^= rng << 13U;
        rng ^= rng >> 17U;
        rng ^= rng << 5U;
        return rng;
    };

    FlashHalSim fuzzSim(kSize);
    std::vector<std::uint8_t> readBuf(70000U);
    int actualSysCuts = 0;
    int actualMedCuts = 0;
    int actualBcCuts = 0;

    /* 6,000 ACTUAL triggered SYSFS power cuts (cutOp strictly in [1, sysOps]) */
    for(int it = 0; it < 6000; ++it) {
        fuzzSim.clearPowerLoss();
        fuzzSim.loadRawData(baselineImage);
        LfsVolume vol;
        CHECK(vol.mount(&fuzzSim, layout.get(PartitionId::SysFs), false) == VolumeStatus::Ok);
        const std::uint64_t cutOp = 1ULL + (nextRng() % sysOps);
        fuzzSim.armPowerLossAfterOps(cutOp, nextRng());
        (void)vol.writeFileAtomic("/settings.bin", v1Sys.data(), v1Sys.size());
        CHECK(fuzzSim.powerCutTriggered());
        ++actualSysCuts;
        (void)vol.unmount();

        fuzzSim.clearPowerLoss();
        LfsVolume recovered;
        CHECK(recovered.mount(&fuzzSim, layout.get(PartitionId::SysFs), false) == VolumeStatus::Ok);
        std::size_t got = 0U;
        CHECK(recovered.readFile("/settings.bin", readBuf.data(), v0Sys.size(), got) == VolumeStatus::Ok);
        CHECK(got == v0Sys.size());
        CHECK((std::memcmp(readBuf.data(), v0Sys.data(), v0Sys.size()) == 0) ||
              (std::memcmp(readBuf.data(), v1Sys.data(), v1Sys.size()) == 0));
        std::uint64_t tmpSz = 0;
        bool tmpDir = false;
        CHECK(recovered.statFile("/settings.bin.tmp", tmpSz, tmpDir) == VolumeStatus::NotFound);
        CHECK(recovered.unmount() == VolumeStatus::Ok);
    }

    /* 2,000 ACTUAL triggered MEDIAFS (64 KiB + nested /shots/last.png) power cuts + nested .tmp cleanup check! */
    for(int it = 0; it < 2000; ++it) {
        fuzzSim.clearPowerLoss();
        fuzzSim.loadRawData(baselineImage);
        LfsVolume vol;
        CHECK(vol.mount(&fuzzSim, layout.get(PartitionId::MediaFs), false) == VolumeStatus::Ok);
        const std::uint64_t cutOp = 1ULL + (nextRng() % medOps);
        fuzzSim.armPowerLossAfterOps(cutOp, nextRng());
        (void)vol.writeFileAtomic("/shots/last.png", v1Med.data(), v1Med.size());
        CHECK(fuzzSim.powerCutTriggered());
        ++actualMedCuts;
        (void)vol.unmount();

        fuzzSim.clearPowerLoss();
        LfsVolume recovered;
        CHECK(recovered.mount(&fuzzSim, layout.get(PartitionId::MediaFs), false) == VolumeStatus::Ok);
        std::size_t got = 0U;
        CHECK(recovered.readFile("/shots/last.png", readBuf.data(), v0Med.size(), got) == VolumeStatus::Ok);
        CHECK(got == v0Med.size());
        CHECK((std::memcmp(readBuf.data(), v0Med.data(), v0Med.size()) == 0) ||
              (std::memcmp(readBuf.data(), v1Med.data(), v1Med.size()) == 0));
        /* Verify recursive cleanup removed orphaned nested /shots/last.png.tmp! */
        std::uint64_t tmpSz = 0;
        bool tmpDir = false;
        CHECK(recovered.statFile("/shots/last.png.tmp", tmpSz, tmpDir) == VolumeStatus::NotFound);
        CHECK(recovered.unmount() == VolumeStatus::Ok);
    }

    /* 2,000 ACTUAL triggered BOOTCTL power cuts using production BootCtlStore::commitNext! */
    BootCtlRecord curRec{};
    curRec.seq = 1U;
    curRec.flashSizeBytes = kSize;
    curRec.layoutCrc32 = layout.crc32;
    curRec.activeSlot = 0U;
    curRec.confirmed = 1U;
    std::uint8_t activeSec = 0U;
    fuzzSim.clearPowerLoss();
    CHECK(BootCtlStore::commitNext(fuzzSim, layout, curRec, 1U, activeSec) == BootCtlStatus::Ok);

    for(int it = 0; it < 2000; ++it) {
        BootCtlRecord nextRec = curRec;
        nextRec.seq = curRec.seq + 1U;
        nextRec.activeSlot = (curRec.activeSlot == 0U) ? 1U : 0U;
        std::uint8_t dummySec = activeSec;
        /* Cut strictly on op 1 (erase) or op 2 (program) so every iteration is a real power cut! */
        const std::uint64_t cutOp = 1ULL + (nextRng() % 2ULL);
        fuzzSim.armPowerLossAfterOps(cutOp, nextRng());
        (void)BootCtlStore::commitNext(fuzzSim, layout, nextRec, activeSec, dummySec);
        CHECK(fuzzSim.powerCutTriggered());
        ++actualBcCuts;

        fuzzSim.clearPowerLoss();
        BootCtlRecord picked{};
        std::uint8_t pickedSec = 99U;
        CHECK(BootCtlStore::loadActive(fuzzSim, layout, picked, pickedSec) == BootCtlStatus::Ok);
        CHECK(picked.seq == curRec.seq && pickedSec == activeSec);
        /* Also commit cleanly every 4th iteration to rotate sectors */
        if((it & 3) == 0) {
            CHECK(BootCtlStore::commitNext(fuzzSim, layout, nextRec, activeSec, activeSec) == BootCtlStatus::Ok);
            curRec = nextRec;
        }
    }

    const int totalActualCuts = actualSysCuts + actualMedCuts + actualBcCuts;
    CHECK(totalActualCuts == 10000);
    std::cout << "Power-loss fuzzing PASSED: " << totalActualCuts
              << " ACTUAL triggered power cuts (6000 SYSFS + 2000 MEDIAFS + 2000 BOOTCTL), 0 corruptions, 0 orphan .tmp.\n";
}

void testWideSubdirTmpCleanup()
{
    /* Regression for R2 High: >32 sibling subdirectories (40 subdirs) each containing an orphan .tmp
     * must ALL be cleaned on mount by zero-malloc DFS cursor traversal with zero silent skipping. */
    constexpr std::uint64_t kSize = 32ULL * 1024ULL * 1024ULL;
    FlashHalSim sim(kSize, {0xEFU, 0x40U, 0x19U});
    FlashLayout layout{};
    CHECK(deriveFlashLayout(kSize, layout));

    LfsVolume vol;
    CHECK(vol.mount(&sim, layout.get(PartitionId::SysFs), true) == VolumeStatus::Ok);
    for(int i = 0; i < 40; ++i) {
        char dpath[32]{};
        std::snprintf(dpath, sizeof(dpath), "/d%02d", i);
        CHECK(vol.mkdir(dpath) == VolumeStatus::Ok);
    }
    CHECK(vol.unmount() == VolumeStatus::Ok);

    /* Plant orphan .tmp files in all 40 sibling directories using raw littlefs glue (simulating power-cut staging). */
    {
        LfsPartitionGlue rawGlue;
        CHECK(rawGlue.configure(&sim, layout.get(PartitionId::SysFs)));
        CHECK(lfs_mount(&rawGlue.lfs(), &rawGlue.config()) == LFS_ERR_OK);
        const std::uint8_t dummy[8] = {1, 2, 3, 4, 5, 6, 7, 8};
        for(int i = 0; i < 40; ++i) {
            char fpath[48]{};
            std::snprintf(fpath, sizeof(fpath), "/d%02d/orphan.tmp", i);
            lfs_file_t f{};
            lfs_file_config fcfg{};
            std::uint8_t fbuf[512]{};
            fcfg.buffer = fbuf;
            CHECK(lfs_file_opencfg(&rawGlue.lfs(), &f, fpath, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &fcfg) == LFS_ERR_OK);
            CHECK(lfs_file_write(&rawGlue.lfs(), &f, dummy, sizeof(dummy)) == static_cast<lfs_ssize_t>(sizeof(dummy)));
            CHECK(lfs_file_close(&rawGlue.lfs(), &f) == LFS_ERR_OK);
        }
        CHECK(lfs_unmount(&rawGlue.lfs()) == LFS_ERR_OK);
    }

    LfsVolume remount;
    CHECK(remount.mount(&sim, layout.get(PartitionId::SysFs), false) == VolumeStatus::Ok);
    for(int i = 0; i < 40; ++i) {
        char fpath[48]{};
        std::snprintf(fpath, sizeof(fpath), "/d%02d/orphan.tmp", i);
        std::uint64_t sz = 0;
        bool isDir = false;
        CHECK(remount.statFile(fpath, sz, isDir) == VolumeStatus::NotFound);
    }
    CHECK(remount.unmount() == VolumeStatus::Ok);

    /* Regression for R3 High: 20 nested single-char directories (/a/a/a/.../a) created via mkdir()
     * MUST remount cleanly and remove an orphan .tmp at depth 20 (single-buffer 128-level DFS). */
    FlashHalSim deepSim(kSize, {0xEFU, 0x40U, 0x19U});
    LfsVolume deepVol;
    CHECK(deepVol.mount(&deepSim, layout.get(PartitionId::SysFs), true) == VolumeStatus::Ok);
    std::string nestedPath;
    for(int d = 0; d < 20; ++d) {
        nestedPath += "/a";
        CHECK(deepVol.mkdir(nestedPath.c_str()) == VolumeStatus::Ok);
    }
    CHECK(deepVol.unmount() == VolumeStatus::Ok);
    {
        LfsPartitionGlue rawGlue;
        CHECK(rawGlue.configure(&deepSim, layout.get(PartitionId::SysFs)));
        CHECK(lfs_mount(&rawGlue.lfs(), &rawGlue.config()) == LFS_ERR_OK);
        const std::string deepTmp = nestedPath + "/deep.tmp";
        lfs_file_t f{};
        lfs_file_config fcfg{};
        std::uint8_t fbuf[512]{};
        fcfg.buffer = fbuf;
        const std::uint8_t b[4] = {9, 8, 7, 6};
        CHECK(lfs_file_opencfg(&rawGlue.lfs(), &f, deepTmp.c_str(), LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &fcfg) == LFS_ERR_OK);
        CHECK(lfs_file_write(&rawGlue.lfs(), &f, b, sizeof(b)) == 4);
        CHECK(lfs_file_close(&rawGlue.lfs(), &f) == LFS_ERR_OK);
        CHECK(lfs_unmount(&rawGlue.lfs()) == LFS_ERR_OK);
    }
    LfsVolume deepRemount;
    CHECK(deepRemount.mount(&deepSim, layout.get(PartitionId::SysFs), false) == VolumeStatus::Ok);
    {
        const std::string deepTmp = nestedPath + "/deep.tmp";
        std::uint64_t sz = 0;
        bool isDir = false;
        CHECK(deepRemount.statFile(deepTmp.c_str(), sz, isDir) == VolumeStatus::NotFound);
    }
    CHECK(deepRemount.unmount() == VolumeStatus::Ok);
}

} // namespace

int main()
{
    testLayout32And64();
    testSfdpAndJedecProbe();
    testStrictNorSafetyAndBootCtlStore();
    testLfsVolumeParameterized(32ULL * 1024ULL * 1024ULL, {0xEFU, 0x40U, 0x19U});
    testLfsVolumeParameterized(64ULL * 1024ULL * 1024ULL, {0xEFU, 0x40U, 0x20U});
    testWideSubdirTmpCleanup();
    testPowerLossFuzz10000ActualCuts();
    std::cout << "All storage_phase1_tests PASSED (32/64 MiB + Chinese UTF-8 + 10,000 actual power cuts).\n";
    return 0;
}
