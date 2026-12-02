#pragma once

#include <cstddef>
#include <cstdint>

namespace freescope::storage {

/* Streaming output callback (returns true on success, false to abort encoding). */
struct ByteSink {
    void* ctx = nullptr;
    bool (*write)(void* ctx, const std::uint8_t* data, std::size_t len) = nullptr;
};

/* Row provider callback: fills `dstRgb565[0..width-1]` for scanline `y`. */
struct Rgb565RowSource {
    void* ctx = nullptr;
    bool (*readRow)(void* ctx, std::uint32_t y, std::uint16_t* dstRgb565) = nullptr;
};

/* Caller-owned fixed workspace (zero heap allocation inside png_writer).
 * Sized to support up to 2160 px wide rows and a 16 KiB LZ77 sliding window + 4096-entry hash table. */
struct PngEncoderWorkspace {
    static constexpr std::uint32_t kMaxWidth = 2160U;
    static constexpr std::size_t kWindowSize = 16384U;
    static constexpr std::size_t kWindowMask = kWindowSize - 1U;
    static constexpr std::size_t kHashSize = 4096U;
    static constexpr std::size_t kIdatChunkBuf = 4096U;

    std::uint16_t rowRgb565[kMaxWidth]{};
    std::uint8_t rowFiltered[1U + kMaxWidth * 3U]{};
    std::uint8_t window[kWindowSize]{};
    std::uint32_t hashHead[kHashSize]{};
    std::uint8_t idatBuf[kIdatChunkBuf]{};
};

struct PngEncodeResult {
    bool ok = false;
    std::uint64_t pngBytes = 0;
    std::uint64_t zlibBytes = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

/* Streaming RFC 1950/1951 Zlib + Fixed-Huffman LZ77 Deflate encoder (zero heap allocation).
 * Reused by both PNG IDAT encoding and PDF /FlateDecode image & font streams. */
class ZlibStreamEncoder {
public:
    bool begin(ByteSink sink, std::uint8_t* windowBuf, std::uint32_t* hashHead);
    bool feed(const std::uint8_t* data, std::size_t len);
    bool finish();
    std::uint64_t bytesOut() const { return totalOut_; }

private:
    bool putByte(std::uint8_t b);
    bool flushOut();
    bool putBits(std::uint32_t bits, int count);
    bool putBitsRev(std::uint32_t bits, int count);
    bool emitLitLen(std::uint32_t sym);
    bool emitMatch(std::uint32_t length, std::uint32_t dist);
    void updateAdler(const std::uint8_t* data, std::size_t len);

    ByteSink sink_{};
    std::uint8_t* window_ = nullptr;
    std::uint32_t* hashHead_ = nullptr;
    std::uint8_t outBuf_[1024]{};
    std::size_t outPos_ = 0U;
    std::uint32_t bitBuf_ = 0U;
    int bitCount_ = 0;
    std::uint32_t adlerA_ = 1U;
    std::uint32_t adlerB_ = 0U;
    std::uint64_t totalIn_ = 0U;
    std::uint64_t totalOut_ = 0U;
    bool active_ = false;
};

/* Encode an RGB565 image stream into a valid PNG (8-bit RGB, Sub filter, Fixed-Huffman LZ77 IDAT).
 * Optional `rawZlibSink` simultaneously receives the raw RFC 1950 zlib stream (filtered scanlines)
 * so pdf_writer can embed it directly as a /FlateDecode /Predictor 11 XObject with zero re-encoding. */
PngEncodeResult encodeRgb565ToPng(std::uint32_t width, std::uint32_t height,
                                  Rgb565RowSource source,
                                  ByteSink pngSink,
                                  PngEncoderWorkspace& ws,
                                  ByteSink* rawZlibSink = nullptr);

} // namespace freescope::storage
