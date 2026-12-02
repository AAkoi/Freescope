#include "png_writer.hpp"
#include "crc32.hpp"

#include <cstring>

namespace freescope::storage {
namespace {

void putBe32(std::uint8_t out[4], std::uint32_t v)
{
    out[0] = static_cast<std::uint8_t>((v >> 24U) & 0xFFU);
    out[1] = static_cast<std::uint8_t>((v >> 16U) & 0xFFU);
    out[2] = static_cast<std::uint8_t>((v >> 8U) & 0xFFU);
    out[3] = static_cast<std::uint8_t>(v & 0xFFU);
}

std::uint32_t hash3(std::uint8_t a, std::uint8_t b, std::uint8_t c)
{
    const std::uint32_t v = (static_cast<std::uint32_t>(a) << 16U) |
                            (static_cast<std::uint32_t>(b) << 8U) |
                            static_cast<std::uint32_t>(c);
    return ((v * 2654435761U) >> 20U) & (PngEncoderWorkspace::kHashSize - 1U);
}

bool writePngChunk(ByteSink sink, const char type[4], const std::uint8_t* data, std::uint32_t len,
                   std::uint64_t& totalOut)
{
    std::uint8_t hdr[8]{};
    putBe32(hdr, len);
    std::memcpy(hdr + 4U, type, 4U);
    if(!sink.write(sink.ctx, hdr, 8U)) return false;
    std::uint32_t crc = 0xFFFFFFFFU;
    for(std::size_t i = 0; i < 4U; ++i) {
        crc ^= static_cast<std::uint8_t>(type[i]);
        for(int b = 0; b < 8; ++b) {
            const std::uint32_t mask = 0U - (crc & 1U);
            crc = (crc >> 1U) ^ (0xEDB88320U & mask);
        }
    }
    if(len > 0U && data != nullptr) {
        if(!sink.write(sink.ctx, data, len)) return false;
        for(std::uint32_t i = 0; i < len; ++i) {
            crc ^= data[i];
            for(int b = 0; b < 8; ++b) {
                const std::uint32_t mask = 0U - (crc & 1U);
                crc = (crc >> 1U) ^ (0xEDB88320U & mask);
            }
        }
    }
    std::uint8_t crcBe[4]{};
    putBe32(crcBe, ~crc);
    if(!sink.write(sink.ctx, crcBe, 4U)) return false;
    totalOut += 12ULL + len;
    return true;
}

struct IdatChunkRouter {
    ByteSink pngSink{};
    ByteSink* rawZlibSink = nullptr;
    std::uint8_t* idatBuf = nullptr;
    std::size_t idatPos = 0U;
    std::uint64_t pngBytes = 0U;
    std::uint64_t zlibBytes = 0U;

    bool flushIdat()
    {
        if(idatPos == 0U) return true;
        const bool ok = writePngChunk(pngSink, "IDAT", idatBuf, static_cast<std::uint32_t>(idatPos), pngBytes);
        idatPos = 0U;
        return ok;
    }

    static bool writeCb(void* ctx, const std::uint8_t* data, std::size_t len)
    {
        auto* self = static_cast<IdatChunkRouter*>(ctx);
        if(self->rawZlibSink != nullptr && self->rawZlibSink->write != nullptr) {
            if(!self->rawZlibSink->write(self->rawZlibSink->ctx, data, len)) return false;
        }
        self->zlibBytes += len;
        std::size_t off = 0U;
        while(off < len) {
            const std::size_t avail = PngEncoderWorkspace::kIdatChunkBuf - self->idatPos;
            const std::size_t take = (len - off < avail) ? (len - off) : avail;
            std::memcpy(self->idatBuf + self->idatPos, data + off, take);
            self->idatPos += take;
            off += take;
            if(self->idatPos == PngEncoderWorkspace::kIdatChunkBuf) {
                if(!self->flushIdat()) return false;
            }
        }
        return true;
    }
};

} // namespace

bool ZlibStreamEncoder::begin(ByteSink sink, std::uint8_t* windowBuf, std::uint32_t* hashHead)
{
    if(sink.write == nullptr || windowBuf == nullptr || hashHead == nullptr) return false;
    sink_ = sink;
    window_ = windowBuf;
    hashHead_ = hashHead;
    outPos_ = 0U;
    bitBuf_ = 0U;
    bitCount_ = 0;
    adlerA_ = 1U;
    adlerB_ = 0U;
    totalIn_ = 0U;
    totalOut_ = 0U;
    active_ = true;
    std::memset(hashHead_, 0xFF, PngEncoderWorkspace::kHashSize * sizeof(std::uint32_t));

    /* RFC 1950 zlib header: CMF=0x78 (32K window, Deflate), FLG=0x01 (check bits) */
    if(!putByte(0x78U) || !putByte(0x01U)) return false;
    /* Single final Fixed-Huffman deflate block: BFINAL=1, BTYPE=01 (LSB first: 1, 1, 0 -> 0b011) */
    return putBits(0x3U, 3);
}

bool ZlibStreamEncoder::flushOut()
{
    if(outPos_ == 0U) return true;
    if(!sink_.write(sink_.ctx, outBuf_, outPos_)) return false;
    totalOut_ += outPos_;
    outPos_ = 0U;
    return true;
}

bool ZlibStreamEncoder::putByte(std::uint8_t b)
{
    outBuf_[outPos_++] = b;
    if(outPos_ == sizeof(outBuf_)) {
        return flushOut();
    }
    return true;
}

bool ZlibStreamEncoder::putBits(std::uint32_t bits, int count)
{
    bitBuf_ |= (bits << static_cast<unsigned>(bitCount_));
    bitCount_ += count;
    while(bitCount_ >= 8) {
        if(!putByte(static_cast<std::uint8_t>(bitBuf_ & 0xFFU))) return false;
        bitBuf_ >>= 8U;
        bitCount_ -= 8;
    }
    return true;
}

bool ZlibStreamEncoder::putBitsRev(std::uint32_t bits, int count)
{
    std::uint32_t rev = 0U;
    for(int i = 0; i < count; ++i) {
        rev = (rev << 1U) | ((bits >> static_cast<unsigned>(i)) & 1U);
    }
    return putBits(rev, count);
}

bool ZlibStreamEncoder::emitLitLen(std::uint32_t sym)
{
    /* RFC 1951 Section 3.2.6 Fixed Huffman codes */
    if(sym <= 143U) {
        return putBitsRev(0x30U + sym, 8);
    }
    if(sym <= 255U) {
        return putBitsRev(0x190U + (sym - 144U), 9);
    }
    if(sym <= 279U) {
        return putBitsRev(sym - 256U, 7);
    }
    return putBitsRev(0xC0U + (sym - 280U), 8);
}

bool ZlibStreamEncoder::emitMatch(std::uint32_t length, std::uint32_t dist)
{
    static const std::uint16_t kLenBase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static const std::uint8_t kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const std::uint16_t kDistBase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static const std::uint8_t kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };

    std::uint32_t li = 0U;
    while(li + 1U < 29U && length >= kLenBase[li + 1U]) ++li;
    if(!emitLitLen(257U + li)) return false;
    if(kLenExtra[li] > 0U) {
        if(!putBits(length - kLenBase[li], kLenExtra[li])) return false;
    }

    std::uint32_t di = 0U;
    while(di + 1U < 30U && dist >= kDistBase[di + 1U]) ++di;
    if(!putBitsRev(di, 5)) return false;
    if(kDistExtra[di] > 0U) {
        if(!putBits(dist - kDistBase[di], kDistExtra[di])) return false;
    }
    return true;
}

void ZlibStreamEncoder::updateAdler(const std::uint8_t* data, std::size_t len)
{
    constexpr std::uint32_t kMod = 65521U;
    std::size_t i = 0U;
    while(i < len) {
        std::size_t chunk = (len - i > 5552U) ? 5552U : (len - i);
        while(chunk-- > 0U) {
            adlerA_ += data[i++];
            adlerB_ += adlerA_;
        }
        adlerA_ %= kMod;
        adlerB_ %= kMod;
    }
}

bool ZlibStreamEncoder::feed(const std::uint8_t* data, std::size_t len)
{
    if(!active_ || (len > 0U && data == nullptr)) return false;
    if(len == 0U) return true;
    updateAdler(data, len);

    /* Fast greedy LZ77 with 16 KiB sliding window (kWindowSize) */
    constexpr std::uint32_t kMaxDist = static_cast<std::uint32_t>(PngEncoderWorkspace::kWindowSize - 262U);
    std::size_t i = 0U;
    while(i < len) {
        const std::uint64_t pos = totalIn_ + i;
        std::uint32_t bestLen = 0U;
        std::uint32_t bestDist = 0U;

        /* Check match if at least 3 bytes remain in current input slice */
        if(i + 3U <= len) {
            const std::uint32_t h = hash3(data[i], data[i + 1U], data[i + 2U]);
            const std::uint32_t prev = hashHead_[h];
            /* Store current absolute position (low 32 bits; valid while delta <= kMaxDist) */
            hashHead_[h] = static_cast<std::uint32_t>(pos);

            if(prev != 0xFFFFFFFFU) {
                const std::uint32_t dist = static_cast<std::uint32_t>(pos) - prev;
                if(dist >= 1U && dist <= kMaxDist && pos >= dist) {
                    const std::size_t maxLen = ((len - i) < 258U) ? (len - i) : 258U;
                    std::size_t mlen = 0U;
                    while(mlen < maxLen) {
                        const std::uint64_t refPos = pos - dist + mlen;
                        const std::uint8_t refByte = (refPos >= totalIn_)
                                                         ? data[static_cast<std::size_t>(refPos - totalIn_)]
                                                         : window_[static_cast<std::size_t>(refPos) & PngEncoderWorkspace::kWindowMask];
                        if(refByte != data[i + mlen]) break;
                        ++mlen;
                    }
                    if(mlen >= 3U) {
                        bestLen = static_cast<std::uint32_t>(mlen);
                        bestDist = dist;
                    }
                }
            }
        }

        if(bestLen >= 3U) {
            if(!emitMatch(bestLen, bestDist)) return false;
            for(std::uint32_t k = 0U; k < bestLen; ++k) {
                const std::uint64_t p = totalIn_ + i + k;
                window_[static_cast<std::size_t>(p) & PngEncoderWorkspace::kWindowMask] = data[i + k];
                if(k > 0U && i + k + 3U <= len) {
                    const std::uint32_t hk = hash3(data[i + k], data[i + k + 1U], data[i + k + 2U]);
                    hashHead_[hk] = static_cast<std::uint32_t>(p);
                }
            }
            i += bestLen;
        }
        else {
            if(!emitLitLen(data[i])) return false;
            window_[static_cast<std::size_t>(pos) & PngEncoderWorkspace::kWindowMask] = data[i];
            ++i;
        }
    }
    totalIn_ += len;
    return true;
}

bool ZlibStreamEncoder::finish()
{
    if(!active_) return false;
    active_ = false;
    /* End-of-block symbol 256 */
    if(!emitLitLen(256U)) return false;
    if(bitCount_ > 0) {
        if(!putByte(static_cast<std::uint8_t>(bitBuf_ & 0xFFU))) return false;
        bitBuf_ = 0U;
        bitCount_ = 0;
    }
    const std::uint32_t adler = (adlerB_ << 16U) | adlerA_;
    std::uint8_t adlerBe[4]{};
    putBe32(adlerBe, adler);
    for(int i = 0; i < 4; ++i) {
        if(!putByte(adlerBe[i])) return false;
    }
    return flushOut();
}

PngEncodeResult encodeRgb565ToPng(std::uint32_t width, std::uint32_t height,
                                  Rgb565RowSource source,
                                  ByteSink pngSink,
                                  PngEncoderWorkspace& ws,
                                  ByteSink* rawZlibSink)
{
    PngEncodeResult res{};
    res.width = width;
    res.height = height;
    if(width == 0U || height == 0U || width > PngEncoderWorkspace::kMaxWidth ||
       source.readRow == nullptr || pngSink.write == nullptr) {
        return res;
    }

    static const std::uint8_t kPngSig[8] = {0x89U, 0x50U, 0x4EU, 0x47U, 0x0DU, 0x0AU, 0x1AU, 0x0AU};
    if(!pngSink.write(pngSink.ctx, kPngSig, sizeof(kPngSig))) return res;

    IdatChunkRouter router{};
    router.pngSink = pngSink;
    router.rawZlibSink = rawZlibSink;
    router.idatBuf = ws.idatBuf;
    router.pngBytes = sizeof(kPngSig);

    /* IHDR: width(4), height(4), bitDepth=8, colorType=2 (RGB), compression=0, filter=0, interlace=0 */
    std::uint8_t ihdr[13]{};
    putBe32(ihdr + 0U, width);
    putBe32(ihdr + 4U, height);
    ihdr[8] = 8U;
    ihdr[9] = 2U;
    ihdr[10] = 0U;
    ihdr[11] = 0U;
    ihdr[12] = 0U;
    if(!writePngChunk(pngSink, "IHDR", ihdr, sizeof(ihdr), router.pngBytes)) return res;

    ZlibStreamEncoder zenc;
    ByteSink zsink{&router, &IdatChunkRouter::writeCb};
    if(!zenc.begin(zsink, ws.window, ws.hashHead)) return res;

    const std::size_t rowBytes = 1U + static_cast<std::size_t>(width) * 3U;
    for(std::uint32_t y = 0U; y < height; ++y) {
        if(!source.readRow(source.ctx, y, ws.rowRgb565)) return res;
        /* PNG Filter Type 1 (Sub): each RGB channel minus left pixel RGB channel (mod 256) */
        ws.rowFiltered[0] = 1U;
        std::uint8_t prevR = 0U, prevG = 0U, prevB = 0U;
        for(std::uint32_t x = 0U; x < width; ++x) {
            const std::uint16_t px = ws.rowRgb565[x];
            const std::uint8_t r5 = static_cast<std::uint8_t>((px >> 11U) & 0x1FU);
            const std::uint8_t g6 = static_cast<std::uint8_t>((px >> 5U) & 0x3FU);
            const std::uint8_t b5 = static_cast<std::uint8_t>(px & 0x1FU);
            const std::uint8_t r = static_cast<std::uint8_t>((r5 << 3U) | (r5 >> 2U));
            const std::uint8_t g = static_cast<std::uint8_t>((g6 << 2U) | (g6 >> 4U));
            const std::uint8_t b = static_cast<std::uint8_t>((b5 << 3U) | (b5 >> 2U));
            const std::size_t o = 1U + static_cast<std::size_t>(x) * 3U;
            ws.rowFiltered[o + 0U] = static_cast<std::uint8_t>(r - prevR);
            ws.rowFiltered[o + 1U] = static_cast<std::uint8_t>(g - prevG);
            ws.rowFiltered[o + 2U] = static_cast<std::uint8_t>(b - prevB);
            prevR = r;
            prevG = g;
            prevB = b;
        }
        if(!zenc.feed(ws.rowFiltered, rowBytes)) return res;
    }

    if(!zenc.finish()) return res;
    if(!router.flushIdat()) return res;
    if(!writePngChunk(pngSink, "IEND", nullptr, 0U, router.pngBytes)) return res;

    res.ok = true;
    res.pngBytes = router.pngBytes;
    res.zlibBytes = router.zlibBytes;
    return res;
}

} // namespace freescope::storage
