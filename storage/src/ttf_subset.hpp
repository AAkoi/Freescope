#pragma once

#include <cstddef>
#include <cstdint>

namespace freescope::storage {

struct SubsetGlyphEntry {
    std::uint32_t codepoint = 0;
    std::uint16_t origGid = 0;
    std::uint16_t subsetGid = 0;
    std::uint16_t advanceWidthPdf = 1000; /* Scaled to 1000 units/em for PDF /W array */
};

struct TtfSubsetResult {
    static constexpr std::size_t kMaxGlyphs = 512U;

    bool ok = false;
    std::size_t outBytes = 0;
    std::uint16_t unitsPerEm = 1000;
    std::int16_t ascender = 880;
    std::int16_t descender = -120;
    std::int16_t bboxMinX = 0;
    std::int16_t bboxMinY = -200;
    std::int16_t bboxMaxX = 1000;
    std::int16_t bboxMaxY = 900;
    std::size_t glyphCount = 0; /* Includes subsetGid 0 (.notdef) */
    std::size_t mappedCount = 0;
    SubsetGlyphEntry mapped[kMaxGlyphs]{};

    std::uint16_t findSubsetGid(std::uint32_t codepoint) const;
    std::uint16_t findAdvancePdf(std::uint32_t codepoint) const;
};

/* Freestanding TrueType (.ttf) glyph subsetter (zero heap allocation).
 * Parses cmap (format 4 & 12), glyf (simple + composite), loca (short & long), hmtx, head, hhea, maxp, OS/2, name.
 * Emits a compact, checksum-valid TrueType subset into `outBuf[0..outCap-1]` containing only `.notdef`
 * and the requested Unicode codepoints (plus any composite component glyphs). */
bool buildTtfSubset(const std::uint8_t* ttfData, std::size_t ttfLen,
                    const std::uint32_t* codepoints, std::size_t cpCount,
                    std::uint8_t* outBuf, std::size_t outCap,
                    TtfSubsetResult& outResult);

/* Helper: decode UTF-8 string and collect unique Unicode codepoints into `outCps[0..maxCps-1]`. */
std::size_t collectUniqueUtf8Codepoints(const char* utf8, std::uint32_t* outCps,
                                        std::size_t curCount, std::size_t maxCps);

/* Decode one UTF-8 codepoint from `p`, advancing `p`. Returns 0xFFFD on malformed byte. */
std::uint32_t nextUtf8Codepoint(const char*& p);

} // namespace freescope::storage
