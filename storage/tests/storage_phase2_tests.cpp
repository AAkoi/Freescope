#include "pdf_writer.hpp"
#include "png_writer.hpp"
#include "ttf_subset.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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

namespace {

std::uint16_t packRgb565(std::uint8_t r, std::uint8_t g, std::uint8_t b)
{
    return static_cast<std::uint16_t>(((r >> 3U) << 11U) | ((g >> 2U) << 5U) | (b >> 3U));
}

struct ScopeImageGen {
    std::uint32_t width = 2160U;
    std::uint32_t height = 1080U;
    bool noisy = false;

    static bool readRowCb(void* ctx, std::uint32_t y, std::uint16_t* dst)
    {
        auto* self = static_cast<ScopeImageGen*>(ctx);
        const std::uint16_t bg = packRgb565(12, 16, 22);
        const std::uint16_t grid = packRgb565(38, 44, 56);
        const std::uint16_t ch1 = packRgb565(255, 235, 0);   /* Yellow */
        const std::uint16_t ch2 = packRgb565(48, 240, 48);   /* Green */
        const std::uint16_t ch3 = packRgb565(255, 106, 0);   /* Orange */
        const std::uint16_t ch4 = packRgb565(138, 148, 255); /* Blue */

        const bool hGrid = (y % (self->height / 8U) == 0U);
        for(std::uint32_t x = 0; x < self->width; ++x) {
            std::uint16_t px = (hGrid || (x % (self->width / 10U) == 0U)) ? grid : bg;
            /* Draw 4 realistic scope traces across 2160x1080 */
            const double t = static_cast<double>(x) / static_cast<double>(self->width);
            const auto y1 = static_cast<std::uint32_t>(self->height * (0.20 + 0.08 * std::sin(t * 25.1327)));
            const auto y2 = static_cast<std::uint32_t>(self->height * (0.42 + ((static_cast<int>(t * 16.0) & 1) ? 0.07 : -0.07)));
            const auto y3 = static_cast<std::uint32_t>(self->height * (0.64 + 0.06 * std::cos(t * 50.2655)));
            const auto y4 = static_cast<std::uint32_t>(self->height * (0.84 + 0.05 * std::sin(t * 12.5664)));
            if(y >= (y1 > 1U ? y1 - 1U : 0U) && y <= y1 + 1U) px = ch1;
            else if(y >= (y2 > 1U ? y2 - 1U : 0U) && y <= y2 + 1U) px = ch2;
            else if(y >= (y3 > 1U ? y3 - 1U : 0U) && y <= y3 + 1U) px = ch3;
            else if(y >= (y4 > 1U ? y4 - 1U : 0U) && y <= y4 + 1U) px = ch4;
            if(self->noisy && ((x * 2654435761U ^ y * 2246822519U) & 7U) == 0U) {
                const std::uint8_t n = static_cast<std::uint8_t>((x * 17U + y * 31U) & 0x3FU);
                px = packRgb565(static_cast<std::uint8_t>(16U + n), static_cast<std::uint8_t>(20U + n), static_cast<std::uint8_t>(30U + n));
            }
            dst[x] = px;
        }
        return true;
    }
};

struct VecSink {
    std::vector<std::uint8_t> data;
    static bool writeCb(void* ctx, const std::uint8_t* p, std::size_t n)
    {
        auto* v = static_cast<VecSink*>(ctx);
        v->data.insert(v->data.end(), p, p + n);
        return true;
    }
};

bool writeFile(const std::string& path, const std::vector<std::uint8_t>& buf)
{
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if(!ofs.is_open()) return false;
    ofs.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    return ofs.good();
}

} // namespace

int main(int argc, char** argv)
{
    const std::string fontPath = (argc > 1) ? argv[1] : "";
    const std::string outDir = (argc > 2) ? argv[2] : ".";

    static PngEncoderWorkspace ws{};

    /* 1. Encode clean 2160x1080 oscilloscope UI screenshot + capture raw zlib stream for PDF */
    ScopeImageGen cleanGen{2160U, 1080U, false};
    VecSink cleanPng, cleanZlib;
    ByteSink cleanZlibSink{&cleanZlib, &VecSink::writeCb};
    const auto t0 = std::chrono::steady_clock::now();
    const PngEncodeResult cleanRes = encodeRgb565ToPng(
        2160U, 1080U,
        Rgb565RowSource{&cleanGen, &ScopeImageGen::readRowCb},
        ByteSink{&cleanPng, &VecSink::writeCb},
        ws, &cleanZlibSink);
    const auto t1 = std::chrono::steady_clock::now();
    const double cleanMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    CHECK(cleanRes.ok && cleanRes.pngBytes == cleanPng.data.size() && cleanRes.zlibBytes == cleanZlib.data.size());
    CHECK(writeFile(outDir + "/phase2_clean_2160x1080.png", cleanPng.data));

    /* 2. Encode noisy / phosphor-heavy 2160x1080 screenshot for worst-case size measurement */
    ScopeImageGen noisyGen{2160U, 1080U, true};
    VecSink noisyPng;
    const auto t2 = std::chrono::steady_clock::now();
    const PngEncodeResult noisyRes = encodeRgb565ToPng(
        2160U, 1080U,
        Rgb565RowSource{&noisyGen, &ScopeImageGen::readRowCb},
        ByteSink{&noisyPng, &VecSink::writeCb},
        ws, nullptr);
    const auto t3 = std::chrono::steady_clock::now();
    const double noisyMs = std::chrono::duration<double, std::milli>(t3 - t2).count();
    CHECK(noisyRes.ok && noisyRes.pngBytes == noisyPng.data.size());
    CHECK(writeFile(outDir + "/phase2_noisy_2160x1080.png", noisyPng.data));

    /* 3. Small 64x32 deterministic RGB565 test pattern for exact Pillow pixel-by-pixel check */
    ScopeImageGen smallGen{64U, 32U, false};
    VecSink smallPng;
    const PngEncodeResult smallRes = encodeRgb565ToPng(
        64U, 32U,
        Rgb565RowSource{&smallGen, &ScopeImageGen::readRowCb},
        ByteSink{&smallPng, &VecSink::writeCb},
        ws, nullptr);
    CHECK(smallRes.ok);
    CHECK(writeFile(outDir + "/phase2_small_64x32.png", smallPng.data));

    std::printf("PNG clean 2160x1080: %llu B (%.1f KiB) in %.1f ms | noisy: %llu B (%.1f KiB) in %.1f ms\n",
                static_cast<unsigned long long>(cleanRes.pngBytes), cleanRes.pngBytes / 1024.0, cleanMs,
                static_cast<unsigned long long>(noisyRes.pngBytes), noisyRes.pngBytes / 1024.0, noisyMs);

    /* 4. If static TrueType Chinese font (or 32-byte FSFT FONTS partition image) provided,
     *    test TTF subsetter + 1-page & 2-page Chinese PDF */
    if(!fontPath.empty()) {
        std::ifstream ffs(fontPath, std::ios::binary);
        CHECK(ffs.is_open());
        std::vector<std::uint8_t> fontBytes((std::istreambuf_iterator<char>(ffs)), {});
        CHECK(fontBytes.size() > 10000U);
        const std::uint8_t* ttfPtr = fontBytes.data();
        std::size_t ttfLen = fontBytes.size();
        /* Unwrap 32-byte FONTS partition header ("FSFN") if build_font_subset.py output was passed directly */
        if(ttfLen > 32U && std::memcmp(ttfPtr, "FSFN", 4U) == 0) {
            ttfPtr += 32U;
            ttfLen -= 32U;
        }

        static std::uint8_t subsetScratch[256U * 1024U];
        const PdfMeasurementRow rows[3] = {
            {"频率", "CH1", "500.00 kHz", "500.00 kHz", "499.98 / 500.02 kHz"},
            {"峰峰值", "CH1", "800.4 mV", "800.1 mV", "798.2 / 802.0 mV"},
            {"上升时间", "CH2", "18.4 ns", "18.5 ns", "18.1 / 18.9 ns"},
        };
        const char* p2Lines[3] = {
            "仪器型号: Freescope Zynq-7020 双核示波器",
            "触发模式: 边沿触发 (CH1 上升沿 0.0 mV)，深存储 10 Mpts",
            "中文复制验证: 电源纹波与信号完整性自动分析报告 2026",
        };

        /* 1-page Chinese PDF with embedded 2160x1080 waveform image (zero re-encode!) */
        PdfReportSpec spec1{};
        spec1.titleUtf8 = "Freescope 示波器测试报告";
        spec1.subtitleUtf8 = "通道1 500kHz 正弦波 + 通道2 方波测量汇总";
        spec1.timestampUtf8 = "2026-12-03 01:50:00";
        spec1.summaryUtf8 = "时基 1 us/div | 采样率 250 MSa/s | 采集模式 高分辨率";
        spec1.rows = rows;
        spec1.rowCount = 3U;
        spec1.imageZlib = cleanZlib.data.data();
        spec1.imageZlibLen = cleanZlib.data.size();
        spec1.imageWidth = 2160U;
        spec1.imageHeight = 1080U;

        VecSink pdf1;
        const auto tp0 = std::chrono::steady_clock::now();
        const PdfWriteResult pr1 = writeChinesePdfReport(
            spec1, ttfPtr, ttfLen,
            subsetScratch, sizeof(subsetScratch),
            ByteSink{&pdf1, &VecSink::writeCb});
        const auto tp1 = std::chrono::steady_clock::now();
        CHECK(pr1.ok && pr1.pageCount == 1U && pr1.pdfBytes == pdf1.data.size());
        CHECK(writeFile(outDir + "/phase2_report_1page.pdf", pdf1.data));

        /* 2-page Chinese PDF */
        PdfReportSpec spec2 = spec1;
        spec2.page2TitleUtf8 = "附页: 仪器配置与详细说明";
        spec2.page2LinesUtf8 = p2Lines;
        spec2.page2LineCount = 3U;

        VecSink pdf2;
        const PdfWriteResult pr2 = writeChinesePdfReport(
            spec2, ttfPtr, ttfLen,
            subsetScratch, sizeof(subsetScratch),
            ByteSink{&pdf2, &VecSink::writeCb});
        CHECK(pr2.ok && pr2.pageCount == 2U && pr2.pdfBytes == pdf2.data.size());
        CHECK(writeFile(outDir + "/phase2_report_2page.pdf", pdf2.data));

        const double pdfMs = std::chrono::duration<double, std::milli>(tp1 - tp0).count();
        std::printf("Chinese PDF 1-page: %llu B (%.1f KiB, font subset=%zu B) in %.1f ms | 2-page: %llu B (%.1f KiB)\n",
                    static_cast<unsigned long long>(pr1.pdfBytes), pr1.pdfBytes / 1024.0,
                    pr1.fontSubsetBytes, pdfMs,
                    static_cast<unsigned long long>(pr2.pdfBytes), pr2.pdfBytes / 1024.0);
    }

    std::puts("All storage_phase2_tests PASSED.");
    return 0;
}
