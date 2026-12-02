#include "ttf_subset.hpp"

#include <cstring>

namespace freescope::storage {
namespace {

std::uint16_t rdBe16(const std::uint8_t* p)
{
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8U) | p[1]);
}

std::int16_t rdBeS16(const std::uint8_t* p)
{
    return static_cast<std::int16_t>(rdBe16(p));
}

std::uint32_t rdBe32(const std::uint8_t* p)
{
    return (static_cast<std::uint32_t>(p[0]) << 24U) |
           (static_cast<std::uint32_t>(p[1]) << 16U) |
           (static_cast<std::uint32_t>(p[2]) << 8U) |
           static_cast<std::uint32_t>(p[3]);
}

void wrBe16(std::uint8_t* p, std::uint16_t v)
{
    p[0] = static_cast<std::uint8_t>((v >> 8U) & 0xFFU);
    p[1] = static_cast<std::uint8_t>(v & 0xFFU);
}

void wrBe32(std::uint8_t* p, std::uint32_t v)
{
    p[0] = static_cast<std::uint8_t>((v >> 24U) & 0xFFU);
    p[1] = static_cast<std::uint8_t>((v >> 16U) & 0xFFU);
    p[2] = static_cast<std::uint8_t>((v >> 8U) & 0xFFU);
    p[3] = static_cast<std::uint8_t>(v & 0xFFU);
}

struct TableSlice {
    std::uint32_t offset = 0;
    std::uint32_t length = 0;
    bool found = false;
};

constexpr std::uint32_t makeTag(char a, char b, char c, char d)
{
    return (static_cast<std::uint32_t>(static_cast<std::uint8_t>(a)) << 24U) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(b)) << 16U) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(c)) << 8U) |
           static_cast<std::uint32_t>(static_cast<std::uint8_t>(d));
}

TableSlice findTable(const std::uint8_t* ttf, std::size_t len, std::uint32_t wantTag)
{
    TableSlice s{};
    if(len < 12U) return s;
    const std::uint16_t numTables = rdBe16(ttf + 4U);
    if(12U + static_cast<std::size_t>(numTables) * 16U > len) return s;
    for(std::uint16_t i = 0; i < numTables; ++i) {
        const std::uint8_t* rec = ttf + 12U + static_cast<std::size_t>(i) * 16U;
        if(rdBe32(rec) == wantTag) {
            const std::uint32_t off = rdBe32(rec + 8U);
            const std::uint32_t tlen = rdBe32(rec + 12U);
            if(static_cast<std::uint64_t>(off) + tlen <= len) {
                s.offset = off;
                s.length = tlen;
                s.found = true;
            }
            return s;
        }
    }
    return s;
}

std::uint16_t lookupCmap(const std::uint8_t* cmap, std::size_t cmapLen, std::uint32_t cp)
{
    if(cmapLen < 4U) return 0U;
    const std::uint16_t numSub = rdBe16(cmap + 2U);
    if(4U + static_cast<std::size_t>(numSub) * 8U > cmapLen) return 0U;

    std::uint32_t fmt12Off = 0U;
    std::uint32_t fmt4Off = 0U;
    for(std::uint16_t i = 0; i < numSub; ++i) {
        const std::uint8_t* rec = cmap + 4U + static_cast<std::size_t>(i) * 8U;
        const std::uint16_t pid = rdBe16(rec);
        const std::uint16_t eid = rdBe16(rec + 2U);
        const std::uint32_t off = rdBe32(rec + 4U);
        if(static_cast<std::uint64_t>(off) + 2ULL > cmapLen) continue;
        const std::uint16_t fmt = rdBe16(cmap + off);
        if((pid == 3U && eid == 10U) || (pid == 0U && fmt == 12U)) {
            if(fmt == 12U) fmt12Off = off;
        }
        if((pid == 3U && eid == 1U) || (pid == 0U && fmt == 4U)) {
            if(fmt == 4U && fmt4Off == 0U) fmt4Off = off;
        }
    }

    if(fmt12Off != 0U && static_cast<std::uint64_t>(fmt12Off) + 16ULL <= cmapLen) {
        const std::uint32_t nGroups = rdBe32(cmap + fmt12Off + 12U);
        if(static_cast<std::uint64_t>(fmt12Off) + 16ULL + static_cast<std::uint64_t>(nGroups) * 12ULL <= cmapLen) {
            std::uint32_t lo = 0U, hi = nGroups;
            while(lo < hi) {
                const std::uint32_t mid = lo + (hi - lo) / 2U;
                const std::uint8_t* g = cmap + fmt12Off + 16U + static_cast<std::size_t>(mid) * 12U;
                const std::uint32_t startCp = rdBe32(g);
                const std::uint32_t endCp = rdBe32(g + 4U);
                if(cp < startCp) hi = mid;
                else if(cp > endCp) lo = mid + 1U;
                else {
                    const std::uint32_t startGid = rdBe32(g + 8U);
                    const std::uint32_t gid = startGid + (cp - startCp);
                    return (gid <= 0xFFFFU) ? static_cast<std::uint16_t>(gid) : 0U;
                }
            }
        }
    }

    if(fmt4Off != 0U && cp <= 0xFFFFU && static_cast<std::uint64_t>(fmt4Off) + 14ULL <= cmapLen) {
        const std::uint16_t segCountX2 = rdBe16(cmap + fmt4Off + 6U);
        const std::uint16_t segCount = static_cast<std::uint16_t>(segCountX2 / 2U);
        const std::uint64_t endOff = static_cast<std::uint64_t>(fmt4Off) + 14ULL;
        const std::uint64_t startOff = endOff + segCountX2 + 2ULL;
        const std::uint64_t deltaOff = startOff + segCountX2;
        const std::uint64_t rangeOff = deltaOff + segCountX2;
        if(rangeOff + segCountX2 <= cmapLen) {
            for(std::uint16_t s = 0; s < segCount; ++s) {
                const std::uint16_t endCode = rdBe16(cmap + static_cast<std::size_t>(endOff) + static_cast<std::size_t>(s) * 2U);
                if(cp > endCode) continue;
                const std::uint16_t startCode = rdBe16(cmap + static_cast<std::size_t>(startOff) + static_cast<std::size_t>(s) * 2U);
                if(cp < startCode) return 0U;
                const std::uint16_t idDelta = rdBe16(cmap + static_cast<std::size_t>(deltaOff) + static_cast<std::size_t>(s) * 2U);
                const std::uint64_t roPos = rangeOff + static_cast<std::uint64_t>(s) * 2ULL;
                const std::uint16_t idRangeOffset = rdBe16(cmap + static_cast<std::size_t>(roPos));
                if(idRangeOffset == 0U) {
                    return static_cast<std::uint16_t>((cp + idDelta) & 0xFFFFU);
                }
                const std::uint64_t gidPos = roPos + idRangeOffset + static_cast<std::uint64_t>(cp - startCode) * 2ULL;
                if(gidPos + 2ULL <= cmapLen) {
                    const std::uint16_t raw = rdBe16(cmap + static_cast<std::size_t>(gidPos));
                    return (raw == 0U) ? 0U : static_cast<std::uint16_t>((raw + idDelta) & 0xFFFFU);
                }
                return 0U;
            }
        }
    }
    return 0U;
}

bool getGlyphSpan(const std::uint8_t* loca, std::size_t locaLen, std::int16_t indexToLocFormat,
                  std::uint16_t gid, std::uint16_t numGlyphs, std::uint32_t glyfLen,
                  std::uint32_t& outOff, std::uint32_t& outLen)
{
    if(gid >= numGlyphs) return false;
    if(indexToLocFormat == 0) {
        if((static_cast<std::size_t>(gid) + 2U) * 2U > locaLen) return false;
        outOff = static_cast<std::uint32_t>(rdBe16(loca + static_cast<std::size_t>(gid) * 2U)) * 2U;
        const std::uint32_t nextOff = static_cast<std::uint32_t>(rdBe16(loca + (static_cast<std::size_t>(gid) + 1U) * 2U)) * 2U;
        if(nextOff < outOff || nextOff > glyfLen) return false;
        outLen = nextOff - outOff;
        return true;
    }
    if(indexToLocFormat == 1) {
        if((static_cast<std::size_t>(gid) + 2U) * 4U > locaLen) return false;
        outOff = rdBe32(loca + static_cast<std::size_t>(gid) * 4U);
        const std::uint32_t nextOff = rdBe32(loca + (static_cast<std::size_t>(gid) + 1U) * 4U);
        if(nextOff < outOff || nextOff > glyfLen) return false;
        outLen = nextOff - outOff;
        return true;
    }
    return false;
}

std::uint32_t calcTtfChecksum(const std::uint8_t* data, std::size_t len)
{
    std::uint32_t sum = 0U;
    std::size_t i = 0U;
    while(i + 4U <= len) {
        sum += rdBe32(data + i);
        i += 4U;
    }
    if(i < len) {
        std::uint8_t tail[4]{};
        std::memcpy(tail, data + i, len - i);
        sum += rdBe32(tail);
    }
    return sum;
}

} // namespace

std::uint32_t nextUtf8Codepoint(const char*& p)
{
    const auto b0 = static_cast<std::uint8_t>(*p);
    if(b0 == 0U) return 0U;
    if(b0 < 0x80U) {
        ++p;
        return b0;
    }
    if((b0 & 0xE0U) == 0xC0U) {
        const auto b1 = static_cast<std::uint8_t>(p[1]);
        if((b1 & 0xC0U) == 0x80U) {
            p += 2;
            return ((static_cast<std::uint32_t>(b0 & 0x1FU)) << 6U) | (b1 & 0x3FU);
        }
    }
    else if((b0 & 0xF0U) == 0xE0U) {
        const auto b1 = static_cast<std::uint8_t>(p[1]);
        const auto b2 = static_cast<std::uint8_t>(p[2]);
        if((b1 & 0xC0U) == 0x80U && (b2 & 0xC0U) == 0x80U) {
            p += 3;
            return ((static_cast<std::uint32_t>(b0 & 0x0FU)) << 12U) |
                   ((static_cast<std::uint32_t>(b1 & 0x3FU)) << 6U) |
                   (b2 & 0x3FU);
        }
    }
    else if((b0 & 0xF8U) == 0xF0U) {
        const auto b1 = static_cast<std::uint8_t>(p[1]);
        const auto b2 = static_cast<std::uint8_t>(p[2]);
        const auto b3 = static_cast<std::uint8_t>(p[3]);
        if((b1 & 0xC0U) == 0x80U && (b2 & 0xC0U) == 0x80U && (b3 & 0xC0U) == 0x80U) {
            p += 4;
            return ((static_cast<std::uint32_t>(b0 & 0x07U)) << 18U) |
                   ((static_cast<std::uint32_t>(b1 & 0x3FU)) << 12U) |
                   ((static_cast<std::uint32_t>(b2 & 0x3FU)) << 6U) |
                   (b3 & 0x3FU);
        }
    }
    ++p;
    return 0xFFFDU;
}

std::size_t collectUniqueUtf8Codepoints(const char* utf8, std::uint32_t* outCps,
                                        std::size_t curCount, std::size_t maxCps)
{
    if(utf8 == nullptr || outCps == nullptr) return curCount;
    const char* p = utf8;
    while(*p != '\0') {
        const std::uint32_t cp = nextUtf8Codepoint(p);
        if(cp == 0U) break;
        bool exists = false;
        for(std::size_t i = 0; i < curCount; ++i) {
            if(outCps[i] == cp) {
                exists = true;
                break;
            }
        }
        if(!exists && curCount < maxCps) {
            outCps[curCount++] = cp;
        }
    }
    return curCount;
}

std::uint16_t TtfSubsetResult::findSubsetGid(std::uint32_t codepoint) const
{
    for(std::size_t i = 0; i < mappedCount; ++i) {
        if(mapped[i].codepoint == codepoint) return mapped[i].subsetGid;
    }
    return 0U;
}

std::uint16_t TtfSubsetResult::findAdvancePdf(std::uint32_t codepoint) const
{
    for(std::size_t i = 0; i < mappedCount; ++i) {
        if(mapped[i].codepoint == codepoint) return mapped[i].advanceWidthPdf;
    }
    return 500U;
}

bool buildTtfSubset(const std::uint8_t* ttfData, std::size_t ttfLen,
                    const std::uint32_t* codepoints, std::size_t cpCount,
                    std::uint8_t* outBuf, std::size_t outCap,
                    TtfSubsetResult& outResult)
{
    outResult = {};
    if(ttfData == nullptr || ttfLen < 128U || outBuf == nullptr || outCap < 1024U) return false;
    if(cpCount > 0U && codepoints == nullptr) return false;

    const TableSlice tHead = findTable(ttfData, ttfLen, makeTag('h', 'e', 'a', 'd'));
    const TableSlice tHhea = findTable(ttfData, ttfLen, makeTag('h', 'h', 'e', 'a'));
    const TableSlice tMaxp = findTable(ttfData, ttfLen, makeTag('m', 'a', 'x', 'p'));
    const TableSlice tHmtx = findTable(ttfData, ttfLen, makeTag('h', 'm', 't', 'x'));
    const TableSlice tLoca = findTable(ttfData, ttfLen, makeTag('l', 'o', 'c', 'a'));
    const TableSlice tGlyf = findTable(ttfData, ttfLen, makeTag('g', 'l', 'y', 'f'));
    const TableSlice tCmap = findTable(ttfData, ttfLen, makeTag('c', 'm', 'a', 'p'));
    const TableSlice tOs2  = findTable(ttfData, ttfLen, makeTag('O', 'S', '/', '2'));
    const TableSlice tName = findTable(ttfData, ttfLen, makeTag('n', 'a', 'm', 'e'));
    if(!tHead.found || !tHhea.found || !tMaxp.found || !tHmtx.found || !tLoca.found || !tGlyf.found || !tCmap.found) {
        return false;
    }
    if(tHead.length < 54U || tHhea.length < 36U || tMaxp.length < 6U) return false;

    const std::uint16_t unitsPerEm = rdBe16(ttfData + tHead.offset + 18U);
    const std::int16_t indexToLocFormat = rdBeS16(ttfData + tHead.offset + 50U);
    const std::uint16_t origNumGlyphs = rdBe16(ttfData + tMaxp.offset + 4U);
    const std::uint16_t origNumHMetrics = rdBe16(ttfData + tHhea.offset + 34U);
    if(unitsPerEm == 0U || origNumGlyphs == 0U || origNumHMetrics == 0U) return false;

    outResult.unitsPerEm = unitsPerEm;
    outResult.ascender = static_cast<std::int16_t>((static_cast<std::int32_t>(rdBeS16(ttfData + tHhea.offset + 4U)) * 1000) / unitsPerEm);
    outResult.descender = static_cast<std::int16_t>((static_cast<std::int32_t>(rdBeS16(ttfData + tHhea.offset + 6U)) * 1000) / unitsPerEm);
    outResult.bboxMinX = static_cast<std::int16_t>((static_cast<std::int32_t>(rdBeS16(ttfData + tHead.offset + 36U)) * 1000) / unitsPerEm);
    outResult.bboxMinY = static_cast<std::int16_t>((static_cast<std::int32_t>(rdBeS16(ttfData + tHead.offset + 38U)) * 1000) / unitsPerEm);
    outResult.bboxMaxX = static_cast<std::int16_t>((static_cast<std::int32_t>(rdBeS16(ttfData + tHead.offset + 40U)) * 1000) / unitsPerEm);
    outResult.bboxMaxY = static_cast<std::int16_t>((static_cast<std::int32_t>(rdBeS16(ttfData + tHead.offset + 42U)) * 1000) / unitsPerEm);

    /* Collect subset original GIDs (always starting with GID 0 = .notdef). */
    std::uint16_t subsetOrigGids[TtfSubsetResult::kMaxGlyphs]{};
    std::size_t numSubsetGlyphs = 1U;
    subsetOrigGids[0] = 0U;

    auto addOrigGid = [&](std::uint16_t ogid) -> std::uint16_t {
        for(std::size_t i = 0; i < numSubsetGlyphs; ++i) {
            if(subsetOrigGids[i] == ogid) return static_cast<std::uint16_t>(i);
        }
        if(numSubsetGlyphs >= TtfSubsetResult::kMaxGlyphs) return 0U;
        const std::uint16_t sgid = static_cast<std::uint16_t>(numSubsetGlyphs);
        subsetOrigGids[numSubsetGlyphs++] = ogid;
        return sgid;
    };

    auto lookupAdvance = [&](std::uint16_t ogid, std::uint16_t& rawAdv, std::int16_t& rawLsb) {
        if(ogid < origNumHMetrics && static_cast<std::size_t>(ogid) * 4U + 4U <= tHmtx.length) {
            const std::uint8_t* p = ttfData + tHmtx.offset + static_cast<std::size_t>(ogid) * 4U;
            rawAdv = rdBe16(p);
            rawLsb = rdBeS16(p + 2U);
        }
        else {
            const std::size_t lastPos = static_cast<std::size_t>(origNumHMetrics - 1U) * 4U;
            rawAdv = (lastPos + 2U <= tHmtx.length) ? rdBe16(ttfData + tHmtx.offset + lastPos) : unitsPerEm;
            const std::size_t lsbPos = static_cast<std::size_t>(origNumHMetrics) * 4U +
                                       static_cast<std::size_t>(ogid - origNumHMetrics) * 2U;
            rawLsb = (lsbPos + 2U <= tHmtx.length) ? rdBeS16(ttfData + tHmtx.offset + lsbPos) : 0;
        }
    };

    for(std::size_t i = 0; i < cpCount && outResult.mappedCount < TtfSubsetResult::kMaxGlyphs; ++i) {
        const std::uint32_t cp = codepoints[i];
        const std::uint16_t ogid = lookupCmap(ttfData + tCmap.offset, tCmap.length, cp);
        const std::uint16_t sgid = addOrigGid(ogid);
        std::uint16_t rawAdv = unitsPerEm;
        std::int16_t rawLsb = 0;
        lookupAdvance(ogid, rawAdv, rawLsb);
        auto& ent = outResult.mapped[outResult.mappedCount++];
        ent.codepoint = cp;
        ent.origGid = ogid;
        ent.subsetGid = sgid;
        ent.advanceWidthPdf = static_cast<std::uint16_t>((static_cast<std::uint32_t>(rawAdv) * 1000U + unitsPerEm / 2U) / unitsPerEm);
    }

    /* Expand composite glyph component GIDs iteratively until closure! */
    for(std::size_t idx = 0; idx < numSubsetGlyphs; ++idx) {
        std::uint32_t goff = 0U, glen = 0U;
        if(!getGlyphSpan(ttfData + tLoca.offset, tLoca.length, indexToLocFormat,
                         subsetOrigGids[idx], origNumGlyphs, tGlyf.length, goff, glen)) {
            return false;
        }
        if(glen >= 10U && rdBeS16(ttfData + tGlyf.offset + goff) < 0) {
            std::size_t p = 10U;
            while(true) {
                if(p + 4U > glen) return false;
                const std::uint16_t flags = rdBe16(ttfData + tGlyf.offset + goff + p);
                const std::uint16_t compGid = rdBe16(ttfData + tGlyf.offset + goff + p + 2U);
                std::size_t recLen = 4U + ((flags & 0x0001U) ? 4U : 2U);
                if(flags & 0x0008U) recLen += 2U;      /* WE_HAVE_A_SCALE */
                else if(flags & 0x0040U) recLen += 4U; /* WE_HAVE_AN_X_AND_Y_SCALE */
                else if(flags & 0x0080U) recLen += 8U; /* WE_HAVE_A_TWO_BY_TWO */
                if(p + recLen > glen) return false;    /* Reject truncated/malformed composite component! */
                (void)addOrigGid(compGid);
                p += recLen;
                if((flags & 0x0020U) == 0U) break;     /* MORE_COMPONENTS */
            }
        }
    }

    outResult.glyphCount = numSubsetGlyphs;

    /* Assemble output TrueType tables in alphabetical tag order:
     * OS/2 (optional), glyf, head, hhea, hmtx, loca, maxp, name (optional), post */
    struct OutTable {
        std::uint32_t tag = 0;
        std::uint32_t offset = 0;
        std::uint32_t length = 0;
        std::uint32_t checksum = 0;
    };
    OutTable tables[10]{};
    std::size_t numOutTables = 0U;
    if(tOs2.found) tables[numOutTables++].tag = makeTag('O', 'S', '/', '2');
    tables[numOutTables++].tag = makeTag('g', 'l', 'y', 'f');
    tables[numOutTables++].tag = makeTag('h', 'e', 'a', 'd');
    tables[numOutTables++].tag = makeTag('h', 'h', 'e', 'a');
    tables[numOutTables++].tag = makeTag('h', 'm', 't', 'x');
    tables[numOutTables++].tag = makeTag('l', 'o', 'c', 'a');
    tables[numOutTables++].tag = makeTag('m', 'a', 'x', 'p');
    if(tName.found) tables[numOutTables++].tag = makeTag('n', 'a', 'm', 'e');
    tables[numOutTables++].tag = makeTag('p', 'o', 's', 't');

    const std::size_t dirBytes = 12U + numOutTables * 16U;
    if(dirBytes > outCap) return false;
    std::memset(outBuf, 0, dirBytes);

    /* sfnt offset table header */
    wrBe32(outBuf + 0U, 0x00010000U);
    wrBe16(outBuf + 4U, static_cast<std::uint16_t>(numOutTables));
    std::uint16_t searchRange = 16U, entrySel = 0U;
    while(searchRange * 2U <= numOutTables * 16U) {
        searchRange = static_cast<std::uint16_t>(searchRange * 2U);
        ++entrySel;
    }
    wrBe16(outBuf + 6U, searchRange);
    wrBe16(outBuf + 8U, entrySel);
    wrBe16(outBuf + 10U, static_cast<std::uint16_t>(numOutTables * 16U - searchRange));

    std::size_t cursor = (dirBytes + 3U) & ~std::size_t(3U);
    std::uint32_t newLoca[TtfSubsetResult::kMaxGlyphs + 1U]{};
    std::size_t headOutOff = 0U;

    auto finishTable = [&](OutTable& tb, std::size_t startOff, std::size_t rawLen) -> bool {
        const std::size_t padded = (rawLen + 3U) & ~std::size_t(3U);
        if(startOff + padded > outCap) return false;
        for(std::size_t k = rawLen; k < padded; ++k) outBuf[startOff + k] = 0U;
        tb.offset = static_cast<std::uint32_t>(startOff);
        tb.length = static_cast<std::uint32_t>(rawLen);
        tb.checksum = calcTtfChecksum(outBuf + startOff, rawLen);
        cursor = startOff + padded;
        return true;
    };

    for(std::size_t ti = 0; ti < numOutTables; ++ti) {
        auto& tb = tables[ti];
        const std::size_t start = cursor;
        if(tb.tag == makeTag('O', 'S', '/', '2')) {
            if(start + tOs2.length > outCap) return false;
            std::memcpy(outBuf + start, ttfData + tOs2.offset, tOs2.length);
            if(!finishTable(tb, start, tOs2.length)) return false;
        }
        else if(tb.tag == makeTag('g', 'l', 'y', 'f')) {
            std::size_t gpos = 0U;
            for(std::size_t g = 0; g < numSubsetGlyphs; ++g) {
                newLoca[g] = static_cast<std::uint32_t>(gpos);
                std::uint32_t goff = 0U, glen = 0U;
                if(!getGlyphSpan(ttfData + tLoca.offset, tLoca.length, indexToLocFormat,
                                 subsetOrigGids[g], origNumGlyphs, tGlyf.length, goff, glen)) {
                    return false;
                }
                const std::size_t gpadded = (glen + 3U) & ~std::size_t(3U);
                if(start + gpos + gpadded > outCap) return false;
                if(glen > 0U) {
                    std::uint8_t* dst = outBuf + start + gpos;
                    std::memcpy(dst, ttfData + tGlyf.offset + goff, glen);
                    for(std::size_t k = glen; k < gpadded; ++k) dst[k] = 0U;
                    /* Rewrite composite component GIDs to new subset GIDs with strict bounds validation! */
                    if(glen >= 10U && rdBeS16(dst) < 0) {
                        std::size_t p = 10U;
                        while(true) {
                            if(p + 4U > glen) return false;
                            const std::uint16_t flags = rdBe16(dst + p);
                            const std::uint16_t oldComp = rdBe16(dst + p + 2U);
                            std::size_t recLen = 4U + ((flags & 0x0001U) ? 4U : 2U);
                            if(flags & 0x0008U) recLen += 2U;
                            else if(flags & 0x0040U) recLen += 4U;
                            else if(flags & 0x0080U) recLen += 8U;
                            if(p + recLen > glen) return false;
                            const std::uint16_t newComp = addOrigGid(oldComp);
                            wrBe16(dst + p + 2U, newComp);
                            p += recLen;
                            if((flags & 0x0020U) == 0U) break;
                        }
                    }
                    gpos += gpadded;
                }
            }
            newLoca[numSubsetGlyphs] = static_cast<std::uint32_t>(gpos);
            if(gpos == 0U) {
                /* Ensure non-empty glyf table (4 zero bytes) */
                if(start + 4U > outCap) return false;
                std::memset(outBuf + start, 0, 4U);
                gpos = 4U;
            }
            if(!finishTable(tb, start, gpos)) return false;
        }
        else if(tb.tag == makeTag('h', 'e', 'a', 'd')) {
            if(start + 54U > outCap) return false;
            std::memcpy(outBuf + start, ttfData + tHead.offset, 54U);
            wrBe32(outBuf + start + 8U, 0U);  /* checkSumAdjustment = 0 before final patch */
            wrBe16(outBuf + start + 50U, 1U); /* indexToLocFormat = 1 (32-bit loca) */
            headOutOff = start;
            if(!finishTable(tb, start, 54U)) return false;
        }
        else if(tb.tag == makeTag('h', 'h', 'e', 'a')) {
            if(start + 36U > outCap) return false;
            std::memcpy(outBuf + start, ttfData + tHhea.offset, 36U);
            wrBe16(outBuf + start + 34U, static_cast<std::uint16_t>(numSubsetGlyphs));
            if(!finishTable(tb, start, 36U)) return false;
        }
        else if(tb.tag == makeTag('h', 'm', 't', 'x')) {
            const std::size_t hlen = numSubsetGlyphs * 4U;
            if(start + hlen > outCap) return false;
            for(std::size_t g = 0; g < numSubsetGlyphs; ++g) {
                std::uint16_t adv = unitsPerEm;
                std::int16_t lsb = 0;
                lookupAdvance(subsetOrigGids[g], adv, lsb);
                wrBe16(outBuf + start + g * 4U, adv);
                wrBe16(outBuf + start + g * 4U + 2U, static_cast<std::uint16_t>(lsb));
            }
            if(!finishTable(tb, start, hlen)) return false;
        }
        else if(tb.tag == makeTag('l', 'o', 'c', 'a')) {
            const std::size_t llen = (numSubsetGlyphs + 1U) * 4U;
            if(start + llen > outCap) return false;
            for(std::size_t g = 0; g <= numSubsetGlyphs; ++g) {
                wrBe32(outBuf + start + g * 4U, newLoca[g]);
            }
            if(!finishTable(tb, start, llen)) return false;
        }
        else if(tb.tag == makeTag('m', 'a', 'x', 'p')) {
            const std::size_t mlen = (tMaxp.length >= 32U) ? 32U : 6U;
            if(start + mlen > outCap) return false;
            std::memcpy(outBuf + start, ttfData + tMaxp.offset, mlen);
            wrBe16(outBuf + start + 4U, static_cast<std::uint16_t>(numSubsetGlyphs));
            if(!finishTable(tb, start, mlen)) return false;
        }
        else if(tb.tag == makeTag('n', 'a', 'm', 'e')) {
            if(start + tName.length > outCap) return false;
            std::memcpy(outBuf + start, ttfData + tName.offset, tName.length);
            if(!finishTable(tb, start, tName.length)) return false;
        }
        else if(tb.tag == makeTag('p', 'o', 's', 't')) {
            /* Format 3.0 minimal post table (32 bytes, no glyph names needed for PDF CIDFontType2) */
            if(start + 32U > outCap) return false;
            std::memset(outBuf + start, 0, 32U);
            wrBe32(outBuf + start + 0U, 0x00030000U);
            if(!finishTable(tb, start, 32U)) return false;
        }
    }

    /* Write directory records */
    for(std::size_t ti = 0; ti < numOutTables; ++ti) {
        std::uint8_t* rec = outBuf + 12U + ti * 16U;
        wrBe32(rec + 0U, tables[ti].tag);
        wrBe32(rec + 4U, tables[ti].checksum);
        wrBe32(rec + 8U, tables[ti].offset);
        wrBe32(rec + 12U, tables[ti].length);
    }

    /* Finalize whole-font checkSumAdjustment in head[8..11] */
    const std::uint32_t totalSum = calcTtfChecksum(outBuf, cursor);
    wrBe32(outBuf + headOutOff + 8U, 0xB1B0AFBAU - totalSum);

    outResult.ok = true;
    outResult.outBytes = cursor;
    return true;
}

} // namespace freescope::storage
