#include "pc_storage_host.hpp"
#include "fs_backend_c.h"
#include "fs_scpi.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#define CHECK(cond)                                                                           \
    do {                                                                                      \
        if(!(cond)) {                                                                         \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            std::abort();                                                                     \
        }                                                                                     \
    } while(0)

using namespace freescope::storage;
using namespace freescope::storage::sim;

namespace {

std::vector<std::uint16_t> makeTestRgb565(std::uint32_t w, std::uint32_t h)
{
    std::vector<std::uint16_t> px(static_cast<std::size_t>(w) * h);
    for(std::uint32_t y = 0; y < h; ++y) {
        for(std::uint32_t x = 0; x < w; ++x) {
            const std::uint16_t r = static_cast<std::uint16_t>((x * 31U) / (w > 1 ? w - 1 : 1));
            const std::uint16_t g = static_cast<std::uint16_t>((y * 63U) / (h > 1 ? h - 1 : 1));
            const std::uint16_t b = static_cast<std::uint16_t>(((x + y) & 31U));
            px[static_cast<std::size_t>(y) * w + x] = static_cast<std::uint16_t>((r << 11) | (g << 5) | b);
        }
    }
    return px;
}

void testService32And64MiB(const std::filesystem::path& tmpDir, const std::filesystem::path& fontPath)
{
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);
    std::filesystem::create_directories(tmpDir, ec);

    const auto img32 = tmpDir / "flash32.img";
    const auto sdDir = tmpDir / "sd";
    const auto px = makeTestRgb565(320, 180);

    {
        PcStorageHost host;
        PcStorageConfig cfg;
        cfg.flashSizeBytes = 32ULL * 1024ULL * 1024ULL;
        cfg.flashImagePath = img32;
        cfg.sdRootDir = sdDir;
        cfg.fontPath = fontPath;
        cfg.enableSd = true;
        CHECK(host.open(cfg));

        /* 1. Settings atomic roundtrip on SYSFS */
        const std::uint8_t payload[] = {0x46, 0x53, 0x05, 0xAA, 0x55, 0x12, 0x34, 0x56};
        CHECK(host.service().saveSettings(payload, sizeof(payload)));
        std::uint8_t readBack[32]{};
        CHECK(host.service().loadSettings(readBack, sizeof(readBack)) == sizeof(payload));
        CHECK(std::memcmp(payload, readBack, sizeof(payload)) == 0);

        /* 2. Auto policy -> saves to SD when online */
        std::string savedSdPng;
        std::uint64_t pngBytes = 0;
        CHECK(host.saveScreenshotRgb565(320, 180, px.data(), nullptr, &savedSdPng, &pngBytes) == VfsStatus::Ok);
        CHECK(savedSdPng == "sd:/Freescope/Freescope_0001.png");
        CHECK(pngBytes > 256U);

        /* 3. InternalOnly + Chinese UTF-8 filename -> saves to /int */
        host.service().setSavePolicy(SavePolicy::InternalOnly);
        std::string savedIntPng;
        CHECK(host.saveScreenshotRgb565(320, 180, px.data(), "\xE6\xB3\xA2\xE5\xBD\xA2\xE6\x88\xAA\xE5\x9B\xBE",
                                         &savedIntPng, &pngBytes) == VfsStatus::Ok);
        CHECK(savedIntPng == "int:/\xE6\xB3\xA2\xE5\xBD\xA2\xE6\x88\xAA\xE5\x9B\xBE.png");

        /* 4. Chinese PDF report on /int */
        PdfMeasurementRow row{"\xE5\xB3\xB0\xE5\xB3\xB0\xE5\x80\xBC Vpp", "CH1", "1.02 V", "1.01 V", "0.99 / 1.03 V"};
        PdfReportSpec pdfSpec;
        pdfSpec.titleUtf8 = "Freescope \xE7\xA4\xBA\xE6\xB3\xA2\xE5\x99\xA8\xE6\xB5\x8B\xE8\xAF\x95\xE6\x8A\xA5\xE5\x91\x8A";
        pdfSpec.subtitleUtf8 = "\xE9\x80\x9A\xE9\x81\x93 1 \xE6\xB5\x8B\xE9\x87\x8F\xE7\xBB\x93\xE6\x9E\x9C";
        pdfSpec.timestampUtf8 = "2026-12-03 13:10:00";
        pdfSpec.summaryUtf8 = "Phase 4 VFS PDF \xE9\xAA\x8C\xE8\xAF\x81";
        pdfSpec.rows = &row;
        pdfSpec.rowCount = 1U;
        std::string savedPdf;
        std::uint64_t pdfBytes = 0;
        CHECK(host.saveReportPdfRgb565(320, 180, px.data(), pdfSpec, nullptr, &savedPdf, &pdfBytes) == VfsStatus::Ok);
        CHECK(savedPdf == "int:/Freescope_0002.pdf");
        CHECK(pdfBytes > 1000U);

        /* Verify PNG & PDF headers via streaming readRange */
        std::uint8_t hdr[8]{};
        std::size_t got = 0;
        CHECK(host.service().readRange(savedIntPng.c_str(), 0, hdr, sizeof(hdr), got) == VfsStatus::Ok && got == 8U);
        const std::uint8_t kPngSig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
        CHECK(std::memcmp(hdr, kPngSig, 8U) == 0);
        CHECK(host.service().readRange(savedPdf.c_str(), 0, hdr, 5, got) == VfsStatus::Ok && got == 5U);
        CHECK(std::memcmp(hdr, "%PDF-", 5U) == 0);

        /* 5. Unified listing across int: and sd: */
        VfsDirEntry entries[16]{};
        std::size_t count = 0;
        std::uint32_t nextCur = 0;
        bool eof = false;
        CHECK(host.service().listUnified("", 0, entries, 16, count, nextCur, eof) == VfsStatus::Ok);
        CHECK(eof && count == 3U);
        bool sawIntPng = false, sawIntPdf = false, sawSdPng = false;
        for(std::size_t i = 0; i < count; ++i) {
            if(std::strcmp(entries[i].name, savedIntPng.c_str()) == 0) sawIntPng = true;
            if(std::strcmp(entries[i].name, savedPdf.c_str()) == 0) sawIntPdf = true;
            if(std::strcmp(entries[i].name, savedSdPng.c_str()) == 0) sawSdPng = true;
        }
        CHECK(sawIntPng && sawIntPdf && sawSdPng);

        /* 6. Cross-volume copy int: -> sd: and conflict-safe move via C FsBackend + fs_scpi */
        std::vector<std::uint8_t> scratch(512U * 1024U);
        char finalDst[256]{};
        CHECK(host.service().copyFile(savedIntPng.c_str(),
                                       "sd:/Freescope/\xE6\xB3\xA2\xE5\xBD\xA2\xE6\x88\xAA\xE5\x9B\xBE.png",
                                       scratch.data(), scratch.size(), true, finalDst, sizeof(finalDst)) == VfsStatus::Ok);
        VfsFileStat st{};
        CHECK(host.service().stat(finalDst, st) == VfsStatus::Ok && st.size > 256U);

        /* Cross-volume move onto an existing destination MUST return AlreadyExists and preserve both files! */
        CHECK(host.service().moveFile(savedIntPng.c_str(), finalDst,
                                      scratch.data(), scratch.size(), false) == VfsStatus::AlreadyExists);
        CHECK(host.service().stat(savedIntPng.c_str(), st) == VfsStatus::Ok && st.size > 256U);
        CHECK(host.service().stat(finalDst, st) == VfsStatus::Ok && st.size > 256U);

        /* End-to-end C FsBackend -> fs_scpi (JSON list + SCPI MMEM:CAT? / MMEM:DATA? / MMEM:MOVE conflict) */
        FsBackendAdapterState adapter{};
        adapter.service = &host.service();
        adapter.moveScratch = scratch.data();
        adapter.moveScratchCap = scratch.size();
        FreescopeFsBackend cBackend = makeStorageFsBackend(&adapter);
        char jsonBuf[2048]{};
        CHECK(freescope_fs_format_list_json(&cBackend, "", 0U, jsonBuf, sizeof(jsonBuf)) > 0U &&
              std::strstr(jsonBuf, savedIntPng.c_str()) != nullptr &&
              std::strstr(jsonBuf, savedSdPng.c_str()) != nullptr);
        char scpiOut[512]{};
        const std::string dataCmd = std::string("MMEM:DATA? \"") + savedIntPng + "\",0,8";
        const std::size_t scpiLen = freescope_fs_handle_scpi(&cBackend, dataCmd.c_str(), scpiOut, sizeof(scpiOut));
        CHECK(scpiLen == 12U && std::memcmp(scpiOut, "#18", 3U) == 0 &&
              std::memcmp(scpiOut + 3U, kPngSig, 8U) == 0 && scpiOut[11] == '\n');
        const std::string conflictMove = std::string("MMEM:MOVE \"") + savedIntPng + "\",\"" + finalDst + "\"";
        CHECK(freescope_fs_handle_scpi(&cBackend, conflictMove.c_str(), scpiOut, sizeof(scpiOut)) > 0U &&
              std::strncmp(scpiOut, "ERR EXISTS", 10U) == 0);

        /* 7. SD offline -> Auto falls back to /int; unified listing still lists /int cleanly */
        host.setSdPresent(false);
        host.service().setSavePolicy(SavePolicy::AutoPreferSd);
        std::string fallbackPng;
        CHECK(host.saveScreenshotRgb565(320, 180, px.data(), nullptr, &fallbackPng, &pngBytes) == VfsStatus::Ok);
        CHECK(fallbackPng == "int:/Freescope_0003.png");
        CHECK(host.service().listUnified("", 0, entries, 16, count, nextCur, eof) == VfsStatus::Ok);
        CHECK(eof && count == 3U); /* 3 files on /int, SD skipped cleanly */

        /* 8. SdOnly fails cleanly with Offline when SD absent; move int->sd propagates Offline from dst stat */
        CHECK(host.service().moveFile(savedIntPng.c_str(), "sd:/Freescope/should_fail.png",
                                      scratch.data(), scratch.size(), false) == VfsStatus::Offline);
        host.service().setSavePolicy(SavePolicy::SdOnly);
        CHECK(host.saveScreenshotRgb565(320, 180, px.data(), nullptr) == VfsStatus::Offline);

        host.close();
    }

    /* 9. Remount 32 MiB image -> settings & sequence counter persisted! */
    {
        PcStorageHost host;
        PcStorageConfig cfg;
        cfg.flashSizeBytes = 32ULL * 1024ULL * 1024ULL;
        cfg.flashImagePath = img32;
        cfg.sdRootDir = sdDir;
        cfg.enableSd = false;
        CHECK(host.open(cfg));
        std::uint8_t readBack[32]{};
        CHECK(host.service().loadSettings(readBack, sizeof(readBack)) == 8U);
        CHECK(host.service().nextSequence() == 4U);
        VfsStatFs fs32{};
        CHECK(host.service().statFs(false, fs32) == VfsStatus::Ok);
        CHECK(fs32.totalBytes == 12ULL * 1024ULL * 1024ULL);
        host.close();
    }

    /* 10. Switch to 64 MiB Flash image -> MEDIAFS jumps from 12 MiB to 44 MiB cleanly */
    {
        PcStorageHost host;
        PcStorageConfig cfg;
        cfg.flashSizeBytes = 64ULL * 1024ULL * 1024ULL;
        cfg.flashImagePath = tmpDir / "flash64.img";
        cfg.sdRootDir = sdDir;
        cfg.enableSd = false;
        CHECK(host.open(cfg));
        VfsStatFs fs64{};
        CHECK(host.service().statFs(false, fs64) == VfsStatus::Ok);
        CHECK(fs64.totalBytes == 44ULL * 1024ULL * 1024ULL);
        host.close();
    }

    std::filesystem::remove_all(tmpDir, ec);
}

} // namespace

int main(int argc, char** argv)
{
    std::filesystem::path fontPath;
    if(argc > 1 && argv[1][0] != '\0') {
        fontPath = argv[1];
    } else {
        std::error_code ec;
        const char* candidates[] = {
            "storage/build-phase4/gb2312.fsfn",
            "C:/Windows/Fonts/simhei.ttf",
            "simulator/assets/fonts/BarlowSemiCondensed-Regular.ttf",
            "../simulator/assets/fonts/BarlowSemiCondensed-Regular.ttf",
            "../../simulator/assets/fonts/BarlowSemiCondensed-Regular.ttf",
        };
        for(const char* c : candidates) {
            if(std::filesystem::is_regular_file(c, ec)) {
                fontPath = c;
                break;
            }
        }
    }
    const auto tmp = std::filesystem::temp_directory_path() / "freescope_storage_phase4_test";
    testService32And64MiB(tmp, fontPath);
    std::printf("storage_phase4_tests PASSED (32/64 MiB StorageService, PNG, Chinese PDF, VFS unified list, offline fallback)\n");
    return 0;
}
