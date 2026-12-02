#pragma once

#include "png_writer.hpp"
#include "ttf_subset.hpp"

#include <cstddef>
#include <cstdint>

namespace freescope::storage {

struct PdfMeasurementRow {
    const char* nameUtf8 = "";
    const char* channelUtf8 = "";
    const char* currentUtf8 = "";
    const char* meanUtf8 = "";
    const char* minMaxUtf8 = "";
};

struct PdfReportSpec {
    const char* titleUtf8 = "";
    const char* subtitleUtf8 = "";
    const char* timestampUtf8 = "";
    const char* summaryUtf8 = "";
    const PdfMeasurementRow* rows = nullptr;
    std::size_t rowCount = 0;
    /* Optional second page notes (if non-empty, generates a 2-page PDF report) */
    const char* page2TitleUtf8 = nullptr;
    const char* const* page2LinesUtf8 = nullptr;
    std::size_t page2LineCount = 0;
    /* Optional waveform image: raw RFC 1950 zlib stream produced by encodeRgb565ToPng (PNG Sub filter) */
    const std::uint8_t* imageZlib = nullptr;
    std::size_t imageZlibLen = 0;
    std::uint32_t imageWidth = 0;
    std::uint32_t imageHeight = 0;
};

struct PdfWriteResult {
    bool ok = false;
    std::uint64_t pdfBytes = 0;
    std::size_t fontSubsetBytes = 0;
    std::size_t pageCount = 0;
};

/* Freestanding PDF 1.4 writer with embedded TrueType CIDFont Type 2 (Identity-H + ToUnicode CMap)
 * for selectable/copyable Chinese UTF-8 text and zero-reencode /FlateDecode PNG-Sub waveform images.
 * Caller supplies scratch buffer `subsetScratch` (e.g. 96 KiB) for the embedded TTF subset. */
PdfWriteResult writeChinesePdfReport(const PdfReportSpec& spec,
                                     const std::uint8_t* ttfFontData, std::size_t ttfFontLen,
                                     std::uint8_t* subsetScratch, std::size_t subsetScratchCap,
                                     ByteSink pdfSink);

} // namespace freescope::storage
