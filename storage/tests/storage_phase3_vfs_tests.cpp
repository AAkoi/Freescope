#include "fake_stm32_sd.hpp"
#include "flash_hal_sim.hpp"
#include "flash_layout.hpp"
#include "lfs_volume.hpp"
#include "remote_volume.hpp"
#include "vfs.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#define CHECK(cond)                                                                             \
    do {                                                                                        \
        if(!(cond)) {                                                                           \
            std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond);              \
            std::exit(1);                                                                       \
        }                                                                                       \
    } while(0)

using namespace freescope::storage;

int main()
{
    const std::filesystem::path sdRoot = std::filesystem::temp_directory_path() / "freescope_fake_sd_test";
    std::error_code ec;
    std::filesystem::remove_all(sdRoot, ec);
    std::filesystem::create_directories(sdRoot, ec);

    /* 1. Mount internal Flash MEDIAFS (32 MiB) + Fake STM32 SD via RemoteVolume */
    constexpr std::uint64_t kFlashSize = 32ULL * 1024ULL * 1024ULL;
    sim::FlashHalSim nor(kFlashSize, {0xEFU, 0x40U, 0x19U});
    FlashLayout layout{};
    CHECK(deriveFlashLayout(kFlashSize, layout));

    LfsVolume mediaLfs;
    CHECK(mediaLfs.mount(&nor, layout.get(PartitionId::MediaFs), true) == VolumeStatus::Ok);
    LfsVolumeAdapter intAdapter(&mediaLfs);

    FakeStm32SdServer sdServer(sdRoot, 0xABCD0001U, 4096U);
    static std::uint8_t rpcTx[FREESCOPE_LINK_HDR_BYTES + FREESCOPE_FSRPC_MAX_PAYLOAD];
    static std::uint8_t rpcRx[FREESCOPE_LINK_HDR_BYTES + FREESCOPE_FSRPC_MAX_PAYLOAD];
    RemoteVolume sdVol;
    sdVol.init(sdServer.makeTransport(), rpcTx, sizeof(rpcTx), rpcRx, sizeof(rpcRx));
    CHECK(sdVol.handshake() == VfsStatus::Ok);
    CHECK(sdVol.isOnline());
    CHECK(sdVol.setTime(1796225700ULL) == VfsStatus::Ok);
    CHECK(sdServer.lastSetTimeUnix() == 1796225700ULL);

    VfsRouter vfs;
    vfs.mountInternal(&intAdapter);
    vfs.mountSd(&sdVol);

    /* 2. SavePolicy routing & read-only outside /Freescope */
    char rootBuf[64]{};
    CHECK(vfs.selectSaveRoot(SavePolicy::AutoPreferSd, rootBuf) == VfsStatus::Ok);
    CHECK(std::strcmp(rootBuf, "/sd/Freescope") == 0);
    CHECK(vfs.selectSaveRoot(SavePolicy::InternalOnly, rootBuf) == VfsStatus::Ok);
    CHECK(std::strcmp(rootBuf, "/int") == 0);

    const std::uint8_t sample[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    /* Writing outside /Freescope on SD MUST fail with ReadOnly */
    CHECK(vfs.writeAtomic("/sd/outside.bin", sample, sizeof(sample)) == VfsStatus::ReadOnly);
    /* Path traversal & reserved Windows names rejected */
    CHECK(vfs.writeAtomic("/sd/Freescope/../escape.bin", sample, sizeof(sample)) == VfsStatus::InvalidPath);
    CHECK(vfs.writeAtomic("/sd/Freescope/CON.txt", sample, sizeof(sample)) == VfsStatus::InvalidPath);

    /* 3. Fault injections: timeout retry, CRC error retry, BUSY(retry_after_ms) retry */
    CHECK(vfs.mkdir("/sd/Freescope") == VfsStatus::Ok);
    sdServer.injectTimeoutOnce();
    sdServer.injectCrcCorruptOnce();
    sdServer.injectBusyOnce(15U);
    CHECK(vfs.writeAtomic("/sd/Freescope/示波器波形.bin", sample, sizeof(sample)) == VfsStatus::Ok);
    CHECK(sdVol.crcRetries() >= 1U && sdVol.busyRetries() >= 1U);

    /* 4. Cross-volume copy & move (int <-> sd) + Chinese UTF-8 + case-insensitive collision _1 */
    CHECK(vfs.mkdir("/int/shots") == VfsStatus::Ok);
    std::vector<std::uint8_t> bigPayload(16384U);
    for(std::size_t i = 0; i < bigPayload.size(); ++i) {
        bigPayload[i] = static_cast<std::uint8_t>((i * 53U + 7U) & 0xFFU);
    }
    CHECK(vfs.writeAtomic("int:/shots/波形截图_CH1.png", bigPayload.data(), bigPayload.size()) == VfsStatus::Ok);

    static std::uint8_t copyScratch[65536U];
    char finalDst[256]{};
    CHECK(vfs.copyFile("/int/shots/波形截图_CH1.png", "sd:/Freescope/波形截图_CH1.png",
                       copyScratch, sizeof(copyScratch), false, true, finalDst, sizeof(finalDst)) == VfsStatus::Ok);
    CHECK(std::strcmp(finalDst, "/sd/Freescope/波形截图_CH1.png") == 0);

    /* Second copy with same name (different ASCII case) -> auto-suffix _1! */
    CHECK(vfs.copyFile("/int/shots/波形截图_CH1.png", "/sd/Freescope/波形截图_ch1.png",
                       copyScratch, sizeof(copyScratch), false, true, finalDst, sizeof(finalDst)) == VfsStatus::Ok);
    CHECK(std::strcmp(finalDst, "/sd/Freescope/波形截图_ch1_1.png") == 0);

    /* Verify copied bytes match bit-for-bit across volumes + nonzero-offset range read on /int! */
    std::vector<std::uint8_t> readBack(bigPayload.size());
    std::size_t got = 0U;
    CHECK(vfs.readRange("/sd/Freescope/波形截图_CH1.png", 0U, readBack.data(), readBack.size(), got) == VfsStatus::Ok);
    CHECK(got == bigPayload.size() && readBack == bigPayload);
    {
        std::uint8_t slice[128]{};
        std::size_t sgot = 0U;
        CHECK(vfs.readRange("/int/shots/波形截图_CH1.png", 4096U, slice, sizeof(slice), sgot) == VfsStatus::Ok);
        CHECK(sgot == sizeof(slice) && std::memcmp(slice, bigPayload.data() + 4096U, sizeof(slice)) == 0);
    }

    /* Verify failed move (source on read-only SD path outside /Freescope) rolls back destination! */
    {
        const std::filesystem::path roFile = sdRoot / "readonly_doc.bin";
        std::ofstream rof(roFile, std::ios::binary);
        rof.write("RODATA1234", 10);
        rof.close();
        CHECK(vfs.copyFile("/sd/readonly_doc.bin", "/int/shots/should_rollback.bin",
                           copyScratch, sizeof(copyScratch), true, true) == VfsStatus::ReadOnly);
        VfsFileStat rbSt{};
        CHECK(vfs.stat("/int/shots/should_rollback.bin", rbSt) == VfsStatus::NotFound);
    }

    /* Move back sd -> int and confirm source removed */
    CHECK(vfs.copyFile("/sd/Freescope/波形截图_ch1_1.png", "/int/shots/moved_back.png",
                       copyScratch, sizeof(copyScratch), true, true) == VfsStatus::Ok);
    VfsFileStat fst{};
    CHECK(vfs.stat("/sd/Freescope/波形截图_ch1_1.png", fst) == VfsStatus::NotFound);
    CHECK(vfs.stat("/int/shots/moved_back.png", fst) == VfsStatus::Ok && fst.size == bigPayload.size());

    /* 5. Card removal -> /sd goes Offline, SavePolicy::Auto falls back to /int, /int stays 100% healthy! */
    sdServer.setCardPresent(false);
    VfsStatFs sfs{};
    CHECK(vfs.statFs(true, sfs) == VfsStatus::Offline);
    CHECK(!sdVol.isOnline());
    CHECK(vfs.selectSaveRoot(SavePolicy::AutoPreferSd, rootBuf) == VfsStatus::Ok);
    CHECK(std::strcmp(rootBuf, "/int") == 0);
    CHECK(vfs.selectSaveRoot(SavePolicy::SdOnly, rootBuf) == VfsStatus::Offline);
    CHECK(vfs.stat("/int/shots/波形截图_CH1.png", fst) == VfsStatus::Ok && fst.size == bigPayload.size());

    /* Re-insert card + re-handshake */
    sdServer.setCardPresent(true);
    CHECK(sdVol.handshake() == VfsStatus::Ok && sdVol.isOnline());

    /* 6. STM32 reboot -> session ID changes -> immediate SessionReset + re-handshake recovery */
    sdServer.simulateReboot(0xABCD0002U);
    CHECK(vfs.stat("/sd/Freescope/波形截图_CH1.png", fst) == VfsStatus::SessionReset);
    CHECK(!sdVol.isOnline() && sdVol.sessionResets() >= 1U);
    CHECK(sdVol.handshake() == VfsStatus::Ok && sdVol.sessionId() == 0xABCD0002U);
    CHECK(vfs.stat("/sd/Freescope/波形截图_CH1.png", fst) == VfsStatus::Ok);

    /* 7. 10,000-file directory pagination over FSRPC! */
    const std::filesystem::path bigDir = sdRoot / "Freescope" / "many10k";
    std::filesystem::create_directories(bigDir, ec);
    for(int i = 0; i < 10000; ++i) {
        char fname[32]{};
        std::snprintf(fname, sizeof(fname), "f_%05d.dat", i);
        std::ofstream ofs(bigDir / fname, std::ios::binary);
        CHECK(ofs.is_open());
    }
    VfsDirEntry page[64]{};
    std::uint32_t cursor = 0U;
    bool eof = false;
    std::size_t totalListed = 0U;
    std::size_t pages = 0U;
    while(!eof) {
        std::size_t count = 0U;
        std::uint32_t nextCur = 0U;
        CHECK(vfs.listDir("/sd/Freescope/many10k", cursor, page, 64U, count, nextCur, eof) == VfsStatus::Ok);
        totalListed += count;
        ++pages;
        cursor = nextCur;
        if(count == 0U && !eof) break;
    }
    CHECK(totalListed == 10000U && pages >= 157U && eof);

    std::filesystem::remove_all(sdRoot, ec);
    std::printf("All storage_phase3_vfs_tests PASSED (VFS + FSRPC + Faults + Cross-Vol Copy + 10,000-file pagination in %zu pages).\n", pages);
    return 0;
}
