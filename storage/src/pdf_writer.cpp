#include "pdf_writer.hpp"

#include <cstring>

namespace freescope::storage {
namespace {

class PdfStream {
public:
    explicit PdfStream(ByteSink sink) : sink_(sink) {}

    bool writeRaw(const void* data, std::size_t len)
    {
        if(!ok_ || len == 0U) return ok_;
        if(!sink_.write(sink_.ctx, static_cast<const std::uint8_t*>(data), len)) {
            ok_ = false;
            return false;
        }
        pos_ += len;
        return true;
    }

    bool writeStr(const char* s)
    {
        return writeRaw(s, std::strlen(s));
    }

    bool writeUint(std::uint64_t v)
    {
        char tmp[24]{};
        std::size_t n = 0U;
        do {
            tmp[n++] = static_cast<char>('0' + (v % 10ULL));
            v /= 10ULL;
        } while(v != 0ULL && n < sizeof(tmp));
        char rev[24]{};
        for(std::size_t i = 0; i < n; ++i) rev[i] = tmp[n - 1U - i];
        return writeRaw(rev, n);
    }

    bool writeInt(std::int64_t v)
    {
        if(v < 0) {
            if(!writeRaw("-", 1U)) return false;
            return writeUint(static_cast<std::uint64_t>(-(v + 1)) + 1ULL);
        }
        return writeUint(static_cast<std::uint64_t>(v));
    }

    bool writeUintPadded10(std::uint64_t v)
    {
        char buf[10]{};
        for(int i = 9; i >= 0; --i) {
            buf[i] = static_cast<char>('0' + (v % 10ULL));
            v /= 10ULL;
        }
        return writeRaw(buf, 10U);
    }

    std::uint64_t pos() const { return pos_; }
    bool ok() const { return ok_; }

private:
    ByteSink sink_{};
    std::uint64_t pos_ = 0U;
    bool ok_ = true;
};

class StrBuilder {
public:
    StrBuilder(char* buf, std::size_t cap) : buf_(buf), cap_(cap) {
        if(cap_ > 0U) buf_[0] = '\0';
    }
    bool append(const char* s)
    {
        if(overflowed_ || s == nullptr) return false;
        const std::size_t n = std::strlen(s);
        if(len_ + n + 1U > cap_) {
            overflowed_ = true;
            return false;
        }
        std::memcpy(buf_ + len_, s, n);
        len_ += n;
        buf_[len_] = '\0';
        return true;
    }
    bool appendHex16(std::uint16_t v)
    {
        static const char kHex[17] = "0123456789ABCDEF";
        char tmp[5]{
            kHex[(v >> 12U) & 0xFU],
            kHex[(v >> 8U) & 0xFU],
            kHex[(v >> 4U) & 0xFU],
            kHex[v & 0xFU],
            '\0'
        };
        return append(tmp);
    }
    bool appendInt(int v)
    {
        char tmp[20]{};
        std::size_t n = 0U;
        std::uint32_t uv = 0U;
        if(v < 0) {
            if(!append("-")) return false;
            uv = static_cast<std::uint32_t>(-(v + 1)) + 1U;
        }
        else {
            uv = static_cast<std::uint32_t>(v);
        }
        do {
            tmp[n++] = static_cast<char>('0' + (uv % 10U));
            uv /= 10U;
        } while(uv != 0U && n < sizeof(tmp));
        char rev[20]{};
        for(std::size_t i = 0; i < n; ++i) rev[i] = tmp[n - 1U - i];
        rev[n] = '\0';
        return append(rev);
    }
    bool appendTextLine(const char* utf8, int x, int y, int fontSize, const TtfSubsetResult& sub)
    {
        if(utf8 == nullptr || utf8[0] == '\0') return true;
        if(!append("BT /F1 ") || !appendInt(fontSize) || !append(" Tf 1 0 0 1 ") ||
           !appendInt(x) || !append(" ") || !appendInt(y) || !append(" Tm <")) {
            return false;
        }
        const char* p = utf8;
        while(*p != '\0') {
            const std::uint32_t cp = nextUtf8Codepoint(p);
            if(cp == 0U) break;
            if(!appendHex16(sub.findSubsetGid(cp))) return false;
        }
        return append("> Tj ET\n");
    }
    const char* data() const { return buf_; }
    std::size_t size() const { return len_; }
    bool overflowed() const { return overflowed_; }

private:
    char* buf_ = nullptr;
    std::size_t cap_ = 0U;
    std::size_t len_ = 0U;
    bool overflowed_ = false;
};

} // namespace

PdfWriteResult writeChinesePdfReport(const PdfReportSpec& spec,
                                     const std::uint8_t* ttfFontData, std::size_t ttfFontLen,
                                     std::uint8_t* subsetScratch, std::size_t subsetScratchCap,
                                     ByteSink pdfSink)
{
    PdfWriteResult res{};
    if(ttfFontData == nullptr || ttfFontLen == 0U || subsetScratch == nullptr || pdfSink.write == nullptr) {
        return res;
    }

    std::uint32_t cps[TtfSubsetResult::kMaxGlyphs]{};
    std::size_t cpCount = 0U;
    cpCount = collectUniqueUtf8Codepoints(" 0123456789.-/:", cps, cpCount, TtfSubsetResult::kMaxGlyphs);
    cpCount = collectUniqueUtf8Codepoints(spec.titleUtf8, cps, cpCount, TtfSubsetResult::kMaxGlyphs);
    cpCount = collectUniqueUtf8Codepoints(spec.subtitleUtf8, cps, cpCount, TtfSubsetResult::kMaxGlyphs);
    cpCount = collectUniqueUtf8Codepoints(spec.timestampUtf8, cps, cpCount, TtfSubsetResult::kMaxGlyphs);
    cpCount = collectUniqueUtf8Codepoints(spec.summaryUtf8, cps, cpCount, TtfSubsetResult::kMaxGlyphs);
    cpCount = collectUniqueUtf8Codepoints("测量项通道当前值平均值最小/最大", cps, cpCount, TtfSubsetResult::kMaxGlyphs);
    for(std::size_t i = 0; i < spec.rowCount && spec.rows != nullptr; ++i) {
        cpCount = collectUniqueUtf8Codepoints(spec.rows[i].nameUtf8, cps, cpCount, TtfSubsetResult::kMaxGlyphs);
        cpCount = collectUniqueUtf8Codepoints(spec.rows[i].channelUtf8, cps, cpCount, TtfSubsetResult::kMaxGlyphs);
        cpCount = collectUniqueUtf8Codepoints(spec.rows[i].currentUtf8, cps, cpCount, TtfSubsetResult::kMaxGlyphs);
        cpCount = collectUniqueUtf8Codepoints(spec.rows[i].meanUtf8, cps, cpCount, TtfSubsetResult::kMaxGlyphs);
        cpCount = collectUniqueUtf8Codepoints(spec.rows[i].minMaxUtf8, cps, cpCount, TtfSubsetResult::kMaxGlyphs);
    }
    const bool hasPage2 = (spec.page2TitleUtf8 != nullptr && spec.page2TitleUtf8[0] != '\0');
    if(hasPage2) {
        cpCount = collectUniqueUtf8Codepoints(spec.page2TitleUtf8, cps, cpCount, TtfSubsetResult::kMaxGlyphs);
        for(std::size_t i = 0; i < spec.page2LineCount && spec.page2LinesUtf8 != nullptr; ++i) {
            cpCount = collectUniqueUtf8Codepoints(spec.page2LinesUtf8[i], cps, cpCount, TtfSubsetResult::kMaxGlyphs);
        }
    }

    TtfSubsetResult sub{};
    if(!buildTtfSubset(ttfFontData, ttfFontLen, cps, cpCount, subsetScratch, subsetScratchCap, sub)) {
        return res;
    }

    const bool hasImg = (spec.imageZlib != nullptr && spec.imageZlibLen > 0U &&
                         spec.imageWidth > 0U && spec.imageHeight > 0U);
    const int objImg = hasImg ? 10 : 0;
    const int objPage2 = hasPage2 ? (hasImg ? 11 : 10) : 0;
    const int objPage2Content = hasPage2 ? (objPage2 + 1) : 0;
    const int maxObj = hasPage2 ? objPage2Content : (hasImg ? objImg : 9);

    std::uint64_t xref[16]{};
    PdfStream out(pdfSink);

    out.writeStr("%PDF-1.4\n%\xE2\xE3\xCF\xD3\n");

    auto beginObj = [&](int num) {
        xref[num] = out.pos();
        out.writeInt(num);
        out.writeStr(" 0 obj\n");
    };
    auto endObj = [&]() {
        out.writeStr("endobj\n");
    };

    /* 1: Catalog */
    beginObj(1);
    out.writeStr("<< /Type /Catalog /Pages 2 0 R >>\n");
    endObj();

    /* 2: Pages */
    beginObj(2);
    if(hasPage2) {
        out.writeStr("<< /Type /Pages /Kids [8 0 R ");
        out.writeInt(objPage2);
        out.writeStr(" 0 R] /Count 2 >>\n");
    }
    else {
        out.writeStr("<< /Type /Pages /Kids [8 0 R] /Count 1 >>\n");
    }
    endObj();

    /* 3: Type0 Font */
    beginObj(3);
    out.writeStr("<< /Type /Font /Subtype /Type0 /BaseFont /FreescopeCJK /Encoding /Identity-H "
                 "/DescendantFonts [4 0 R] /ToUnicode 7 0 R >>\n");
    endObj();

    /* 4: CIDFontType2 */
    beginObj(4);
    out.writeStr("<< /Type /Font /Subtype /CIDFontType2 /BaseFont /FreescopeCJK "
                 "/CIDSystemInfo << /Registry (Adobe) /Ordering (Identity) /Supplement 0 >> "
                 "/FontDescriptor 5 0 R /CIDToGIDMap /Identity /DW 1000 /W [");
    for(std::size_t i = 0; i < sub.mappedCount; ++i) {
        out.writeStr(" ");
        out.writeUint(sub.mapped[i].subsetGid);
        out.writeStr(" [");
        out.writeUint(sub.mapped[i].advanceWidthPdf);
        out.writeStr("]");
    }
    out.writeStr(" ] >>\n");
    endObj();

    /* 5: FontDescriptor */
    beginObj(5);
    out.writeStr("<< /Type /FontDescriptor /FontName /FreescopeCJK /Flags 32 /FontBBox [");
    out.writeInt(sub.bboxMinX); out.writeStr(" ");
    out.writeInt(sub.bboxMinY); out.writeStr(" ");
    out.writeInt(sub.bboxMaxX); out.writeStr(" ");
    out.writeInt(sub.bboxMaxY); out.writeStr("] /ItalicAngle 0 /Ascent ");
    out.writeInt(sub.ascender); out.writeStr(" /Descent ");
    out.writeInt(sub.descender); out.writeStr(" /CapHeight ");
    out.writeInt(sub.ascender); out.writeStr(" /StemV 80 /FontFile2 6 0 R >>\n");
    endObj();

    /* 6: FontFile2 */
    beginObj(6);
    out.writeStr("<< /Length "); out.writeUint(sub.outBytes);
    out.writeStr(" /Length1 "); out.writeUint(sub.outBytes);
    out.writeStr(" >>\nstream\n");
    out.writeRaw(subsetScratch, sub.outBytes);
    out.writeStr("\nendstream\n");
    endObj();

    /* 7: ToUnicode CMap */
    {
        static char cmapBuf[16384];
        StrBuilder cm(cmapBuf, sizeof(cmapBuf));
        cm.append("/CIDInit /ProcSet findresource begin\n"
                  "12 dict begin\n"
                  "begincmap\n"
                  "/CIDSystemInfo << /Registry (Adobe) /Ordering (UCS) /Supplement 0 >> def\n"
                  "/CMapName /Freescope-UCS def\n"
                  "/CMapType 2 def\n"
                  "1 begincodespacerange\n<0000> <FFFF>\nendcodespacerange\n");
        std::size_t idx = 0U;
        while(idx < sub.mappedCount) {
            const std::size_t chunk = ((sub.mappedCount - idx) > 100U) ? 100U : (sub.mappedCount - idx);
            cm.appendInt(static_cast<int>(chunk));
            cm.append(" beginbfchar\n");
            for(std::size_t k = 0; k < chunk; ++k) {
                const auto& m = sub.mapped[idx + k];
                cm.append("<");
                cm.appendHex16(m.subsetGid);
                cm.append("> <");
                if(m.codepoint <= 0xFFFFU) {
                    cm.appendHex16(static_cast<std::uint16_t>(m.codepoint));
                }
                else {
                    const std::uint32_t u = m.codepoint - 0x10000U;
                    cm.appendHex16(static_cast<std::uint16_t>(0xD800U + (u >> 10U)));
                    cm.appendHex16(static_cast<std::uint16_t>(0xDC00U + (u & 0x3FFU)));
                }
                cm.append(">\n");
            }
            cm.append("endbfchar\n");
            idx += chunk;
        }
        cm.append("endcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n");
        if(cm.overflowed()) return res;

        beginObj(7);
        out.writeStr("<< /Length "); out.writeUint(cm.size()); out.writeStr(" >>\nstream\n");
        out.writeRaw(cm.data(), cm.size());
        out.writeStr("\nendstream\n");
        endObj();
    }

    /* 8: Page 1 */
    beginObj(8);
    if(hasImg) {
        out.writeStr("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] "
                     "/Resources << /Font << /F1 3 0 R >> /XObject << /Im1 ");
        out.writeInt(objImg);
        out.writeStr(" 0 R >> >> /Contents 9 0 R >>\n");
    }
    else {
        out.writeStr("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] "
                     "/Resources << /Font << /F1 3 0 R >> >> /Contents 9 0 R >>\n");
    }
    endObj();

    /* 9: Page 1 Content */
    {
        static char p1Buf[16384];
        StrBuilder p1(p1Buf, sizeof(p1Buf));
        p1.append("0.08 0.10 0.14 rg 36 770 523 42 re f\n");
        p1.append("1 1 1 rg\n");
        p1.appendTextLine(spec.titleUtf8, 46, 788, 16, sub);
        p1.append("0.75 0.82 0.90 rg\n");
        p1.appendTextLine(spec.timestampUtf8, 410, 790, 9, sub);
        p1.append("0.1 0.1 0.1 rg\n");
        p1.appendTextLine(spec.subtitleUtf8, 36, 750, 10, sub);
        p1.appendTextLine(spec.summaryUtf8, 36, 734, 9, sub);

        int yCur = 716;
        if(hasImg) {
            p1.append("q 523 0 0 261 36 446 cm /Im1 Do Q\n");
            yCur = 424;
        }
        if(spec.rowCount > 0U && spec.rows != nullptr) {
            p1.append("0.92 0.94 0.96 rg 36 ");
            p1.appendInt(yCur - 4);
            p1.append(" 523 18 re f\n0 0 0 rg\n");
            p1.appendTextLine("测量项", 42, yCur, 9, sub);
            p1.appendTextLine("通道", 150, yCur, 9, sub);
            p1.appendTextLine("当前值", 210, yCur, 9, sub);
            p1.appendTextLine("平均值", 310, yCur, 9, sub);
            p1.appendTextLine("最小/最大", 410, yCur, 9, sub);
            yCur -= 20;
            for(std::size_t i = 0; i < spec.rowCount && yCur > 48; ++i) {
                p1.appendTextLine(spec.rows[i].nameUtf8, 42, yCur, 9, sub);
                p1.appendTextLine(spec.rows[i].channelUtf8, 150, yCur, 9, sub);
                p1.appendTextLine(spec.rows[i].currentUtf8, 210, yCur, 9, sub);
                p1.appendTextLine(spec.rows[i].meanUtf8, 310, yCur, 9, sub);
                p1.appendTextLine(spec.rows[i].minMaxUtf8, 410, yCur, 9, sub);
                yCur -= 16;
            }
        }

        if(p1.overflowed()) return res;

        beginObj(9);
        out.writeStr("<< /Length "); out.writeUint(p1.size()); out.writeStr(" >>\nstream\n");
        out.writeRaw(p1.data(), p1.size());
        out.writeStr("\nendstream\n");
        endObj();
    }

    /* Optional Image XObject */
    if(hasImg) {
        beginObj(objImg);
        out.writeStr("<< /Type /XObject /Subtype /Image /Width ");
        out.writeUint(spec.imageWidth);
        out.writeStr(" /Height ");
        out.writeUint(spec.imageHeight);
        out.writeStr(" /ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /FlateDecode "
                     "/DecodeParms << /Predictor 11 /Colors 3 /BitsPerComponent 8 /Columns ");
        out.writeUint(spec.imageWidth);
        out.writeStr(" >> /Length ");
        out.writeUint(spec.imageZlibLen);
        out.writeStr(" >>\nstream\n");
        out.writeRaw(spec.imageZlib, spec.imageZlibLen);
        out.writeStr("\nendstream\n");
        endObj();
    }

    /* Optional Page 2 */
    if(hasPage2) {
        beginObj(objPage2);
        out.writeStr("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] "
                     "/Resources << /Font << /F1 3 0 R >> >> /Contents ");
        out.writeInt(objPage2Content);
        out.writeStr(" 0 R >>\n");
        endObj();

        static char p2Buf[16384];
        StrBuilder p2(p2Buf, sizeof(p2Buf));
        p2.append("0 0 0 rg\n");
        p2.appendTextLine(spec.page2TitleUtf8, 36, 790, 14, sub);
        int y = 762;
        for(std::size_t i = 0; i < spec.page2LineCount && spec.page2LinesUtf8 != nullptr && y > 48; ++i) {
            p2.appendTextLine(spec.page2LinesUtf8[i], 36, y, 10, sub);
            y -= 18;
        }

        if(p2.overflowed()) return res;

        beginObj(objPage2Content);
        out.writeStr("<< /Length "); out.writeUint(p2.size()); out.writeStr(" >>\nstream\n");
        out.writeRaw(p2.data(), p2.size());
        out.writeStr("\nendstream\n");
        endObj();
    }

    /* Xref + Trailer */
    const std::uint64_t xrefPos = out.pos();
    out.writeStr("xref\n0 ");
    out.writeInt(maxObj + 1);
    out.writeStr("\n0000000000 65535 f \n");
    for(int i = 1; i <= maxObj; ++i) {
        out.writeUintPadded10(xref[i]);
        out.writeStr(" 00000 n \n");
    }
    out.writeStr("trailer\n<< /Size ");
    out.writeInt(maxObj + 1);
    out.writeStr(" /Root 1 0 R >>\nstartxref\n");
    out.writeUint(xrefPos);
    out.writeStr("\n%%EOF\n");

    res.ok = out.ok();
    res.pdfBytes = out.pos();
    res.fontSubsetBytes = sub.outBytes;
    res.pageCount = hasPage2 ? 2U : 1U;
    return res;
}

} // namespace freescope::storage
