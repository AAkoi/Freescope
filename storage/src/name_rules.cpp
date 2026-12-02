#include "name_rules.hpp"

#include <cstring>

namespace freescope::storage {
namespace {

inline char toUpperAscii(char c)
{
    return (c >= 'a' && c <= 'z') ? static_cast<char>(c - ('a' - 'A')) : c;
}

inline bool isFatIllegalChar(unsigned char c)
{
    if(c < 0x20U || c == 0x7FU) return true;
    switch(c) {
        case '\\': case '/': case ':': case '*':
        case '?':  case '"': case '<': case '>': case '|':
            return true;
        default:
            return false;
    }
}

bool isValidUtf8(const char* s, std::size_t len)
{
    std::size_t i = 0U;
    while(i < len) {
        const unsigned char b0 = static_cast<unsigned char>(s[i]);
        if(b0 <= 0x7FU) {
            ++i;
        } else if((b0 & 0xE0U) == 0xC0U) {
            if(i + 1U >= len) return false;
            const unsigned char b1 = static_cast<unsigned char>(s[i + 1U]);
            if((b1 & 0xC0U) != 0x80U) return false;
            const std::uint32_t cp = ((b0 & 0x1FU) << 6U) | (b1 & 0x3FU);
            if(cp < 0x80U) return false; /* overlong */
            i += 2U;
        } else if((b0 & 0xF0U) == 0xE0U) {
            if(i + 2U >= len) return false;
            const unsigned char b1 = static_cast<unsigned char>(s[i + 1U]);
            const unsigned char b2 = static_cast<unsigned char>(s[i + 2U]);
            if((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U) return false;
            const std::uint32_t cp = ((b0 & 0x0FU) << 12U) | ((b1 & 0x3FU) << 6U) | (b2 & 0x3FU);
            if(cp < 0x800U || (cp >= 0xD800U && cp <= 0xDFFFU)) return false; /* overlong or surrogate */
            i += 3U;
        } else if((b0 & 0xF8U) == 0xF0U) {
            if(i + 3U >= len) return false;
            const unsigned char b1 = static_cast<unsigned char>(s[i + 1U]);
            const unsigned char b2 = static_cast<unsigned char>(s[i + 2U]);
            const unsigned char b3 = static_cast<unsigned char>(s[i + 3U]);
            if((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U || (b3 & 0xC0U) != 0x80U) return false;
            const std::uint32_t cp = ((b0 & 0x07U) << 18U) | ((b1 & 0x3FU) << 12U) |
                                     ((b2 & 0x3FU) << 6U) | (b3 & 0x3FU);
            if(cp < 0x10000U || cp > 0x10FFFFU) return false;
            i += 4U;
        } else {
            return false;
        }
    }
    return true;
}

bool isReservedWindowsName(const char* name, std::size_t len)
{
    /* Stem before first '.' (Windows reserves CON.txt as well as CON) */
    std::size_t stemLen = 0U;
    while(stemLen < len && name[stemLen] != '.') {
        ++stemLen;
    }
    if(stemLen == 3U) {
        const char u0 = toUpperAscii(name[0]);
        const char u1 = toUpperAscii(name[1]);
        const char u2 = toUpperAscii(name[2]);
        if((u0 == 'C' && u1 == 'O' && u2 == 'N') ||
           (u0 == 'P' && u1 == 'R' && u2 == 'N') ||
           (u0 == 'A' && u1 == 'U' && u2 == 'X') ||
           (u0 == 'N' && u1 == 'U' && u2 == 'L')) {
            return true;
        }
    } else if(stemLen == 4U) {
        const char u0 = toUpperAscii(name[0]);
        const char u1 = toUpperAscii(name[1]);
        const char u2 = toUpperAscii(name[2]);
        const char u3 = name[3];
        if(u3 >= '1' && u3 <= '9') {
            if((u0 == 'C' && u1 == 'O' && u2 == 'M') ||
               (u0 == 'L' && u1 == 'P' && u2 == 'T')) {
                return true;
            }
        }
    } else if(stemLen == 6U) {
        const char u0 = toUpperAscii(name[0]);
        const char u1 = toUpperAscii(name[1]);
        const char u2 = toUpperAscii(name[2]);
        const char u3 = toUpperAscii(name[3]);
        const char u4 = toUpperAscii(name[4]);
        const char u5 = name[5];
        if(u0 == 'C' && u1 == 'O' && u2 == 'N' && u3 == 'I' && u4 == 'N' && u5 == '$') {
            return true;
        }
    } else if(stemLen == 7U) {
        const char u0 = toUpperAscii(name[0]);
        const char u1 = toUpperAscii(name[1]);
        const char u2 = toUpperAscii(name[2]);
        const char u3 = toUpperAscii(name[3]);
        const char u4 = toUpperAscii(name[4]);
        const char u5 = toUpperAscii(name[5]);
        const char u6 = name[6];
        if(u0 == 'C' && u1 == 'O' && u2 == 'N' && u3 == 'O' && u4 == 'U' && u5 == 'T' && u6 == '$') {
            return true;
        }
    }
    return false;
}

} // namespace

bool isValidFileName(const char* name)
{
    if(name == nullptr) return false;
    const std::size_t len = std::strlen(name);
    if(len == 0U || len > kMaxNameBytes) return false;
    if((len == 1U && name[0] == '.') || (len == 2U && name[0] == '.' && name[1] == '.')) return false;
    if(name[len - 1U] == '.' || name[len - 1U] == ' ') return false;
    for(std::size_t i = 0; i < len; ++i) {
        if(isFatIllegalChar(static_cast<unsigned char>(name[i]))) {
            return false;
        }
    }
    if(!isValidUtf8(name, len)) return false;
    if(isReservedWindowsName(name, len)) return false;
    return true;
}

bool isValidVolumePath(const char* path)
{
    if(path == nullptr) return false;
    const std::size_t len = std::strlen(path);
    if(len == 0U || len > kMaxPathBytes || path[0] != '/') return false;
    if(len == 1U) return true; /* root "/" */
    if(path[len - 1U] == '/') return false;

    std::size_t pos = 1U;
    char seg[kMaxNameBytes + 1U]{};
    while(pos < len) {
        std::size_t segLen = 0U;
        while(pos + segLen < len && path[pos + segLen] != '/') {
            if(segLen >= kMaxNameBytes) return false;
            seg[segLen] = path[pos + segLen];
            ++segLen;
        }
        if(segLen == 0U) return false; /* double slash "//" */
        seg[segLen] = '\0';
        if(!isValidFileName(seg)) return false;
        pos += segLen;
        if(pos < len && path[pos] == '/') ++pos;
    }
    return true;
}

bool equalsCaseInsensitiveAscii(const char* a, const char* b)
{
    if(a == nullptr || b == nullptr) return false;
    while(*a != '\0' && *b != '\0') {
        if(toUpperAscii(*a) != toUpperAscii(*b)) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

bool sanitizeFileName(const char* input, char* out, std::size_t maxOutBytes)
{
    if(out == nullptr || maxOutBytes < 2U) return false;
    out[0] = '\0';
    if(input == nullptr) {
        out[0] = '_';
        out[1] = '\0';
        return true;
    }
    const std::size_t inLen = std::strlen(input);
    const std::size_t limit = (maxOutBytes - 1U < kMaxNameBytes) ? (maxOutBytes - 1U) : kMaxNameBytes;
    std::size_t w = 0U;
    std::size_t i = 0U;
    while(i < inLen && w < limit) {
        const unsigned char b0 = static_cast<unsigned char>(input[i]);
        if(b0 <= 0x7FU) {
            out[w++] = isFatIllegalChar(b0) ? '_' : static_cast<char>(b0);
            ++i;
        } else {
            /* Validate UTF-8 multibyte sequence; replace invalid bytes with '_' */
            std::size_t seqLen = 1U;
            if((b0 & 0xE0U) == 0xC0U) seqLen = 2U;
            else if((b0 & 0xF0U) == 0xE0U) seqLen = 3U;
            else if((b0 & 0xF8U) == 0xF0U) seqLen = 4U;
            if(seqLen > 1U && i + seqLen <= inLen && isValidUtf8(input + i, seqLen)) {
                if(w + seqLen > limit) break; /* truncate cleanly on UTF-8 codepoint boundary */
                for(std::size_t k = 0; k < seqLen; ++k) out[w++] = input[i + k];
                i += seqLen;
            } else {
                out[w++] = '_';
                ++i;
            }
        }
    }
    while(w > 0U && (out[w - 1U] == '.' || out[w - 1U] == ' ')) {
        --w;
    }
    out[w] = '\0';
    if(w == 0U || (w == 1U && out[0] == '.') || (w == 2U && out[0] == '.' && out[1] == '.')) {
        out[0] = '_';
        out[1] = '\0';
        return true;
    }
    if(isReservedWindowsName(out, w)) {
        if(w + 1U > limit) {
            w = limit - 1U;
            while(w > 0U && (static_cast<unsigned char>(out[w]) & 0xC0U) == 0x80U) --w;
        }
        std::memmove(out + 1U, out, w);
        out[0] = '_';
        out[w + 1U] = '\0';
    }
    return isValidFileName(out);
}

} // namespace freescope::storage

extern "C" {

int fs_is_valid_name(const char* name)
{
    return freescope::storage::isValidFileName(name) ? 1 : 0;
}

int fs_is_valid_volume_path(const char* path)
{
    return freescope::storage::isValidVolumePath(path) ? 1 : 0;
}

int fs_sanitize_name(const char* input, char* out, std::size_t max_out_bytes)
{
    return freescope::storage::sanitizeFileName(input, out, max_out_bytes) ? 1 : 0;
}

}
