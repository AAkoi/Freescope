#include "name_rules.hpp"

extern "C" {
#include "fsrpc_proto.h"
}

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>

namespace {

using namespace freescope::storage;

#define CHECK(cond)                                                                             \
    do {                                                                                        \
        if(!(cond)) {                                                                           \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << ": " #cond << "\n";         \
            std::exit(1);                                                                       \
        }                                                                                       \
    } while(0)

void testNameRules()
{
    /* Valid ASCII + UTF-8 Chinese names */
    CHECK(isValidFileName("S_0001_20261203.png"));
    CHECK(isValidFileName("示波器截图_通道1.png"));
    CHECK(isValidFileName("电源纹波测试报告_V1.2.pdf"));
    CHECK(isValidVolumePath("/"));
    CHECK(isValidVolumePath("/shots/示波器截图_通道1.png"));

    /* Invalid FAT chars, trailing dot/space, traversal, reserved Windows names, invalid UTF-8 */
    CHECK(!isValidFileName(""));
    CHECK(!isValidFileName("."));
    CHECK(!isValidFileName(".."));
    CHECK(!isValidFileName("bad:name.png"));
    CHECK(!isValidFileName("bad*name.png"));
    CHECK(!isValidFileName("bad?name.png"));
    CHECK(!isValidFileName("bad|name.png"));
    CHECK(!isValidFileName("trailing."));
    CHECK(!isValidFileName("trailing "));
    CHECK(!isValidFileName("CON"));
    CHECK(!isValidFileName("con.png"));
    CHECK(!isValidFileName("NUL.pdf"));
    CHECK(!isValidFileName("COM1"));
    CHECK(!isValidFileName("lpt9.txt"));
    CHECK(!isValidFileName("CONIN$"));
    CHECK(!isValidFileName("conout$.png"));
    /* Pure-C entry points (shared with STM32 firmware) */
    CHECK(fs_is_valid_name("示波器截图_通道1.png") == 1);
    CHECK(fs_is_valid_name("CONIN$") == 0);
    char cOut[32]{};
    CHECK(fs_sanitize_name("CONOUT$.bin", cOut, sizeof(cOut)) == 1 && std::string(cOut) == "_CONOUT$.bin");
    CHECK(!isValidVolumePath("relative/path.png"));
    CHECK(!isValidVolumePath("/shots/../secret.bin"));
    CHECK(!isValidVolumePath("/shots//double.png"));
    CHECK(!isValidVolumePath("/shots/"));
    const char badUtf8[] = {'\xC0', '\xAF', '\0'}; /* overlong '/' */
    CHECK(!isValidFileName(badUtf8));

    /* Case-insensitive ASCII matching */
    CHECK(equalsCaseInsensitiveAscii("Shot_01.PNG", "shot_01.png"));
    CHECK(!equalsCaseInsensitiveAscii("Shot_01.PNG", "shot_02.png"));

    /* Sanitizer produces strictly valid output & preserves UTF-8 codepoint boundaries */
    char out[32]{};
    CHECK(sanitizeFileName("CON.png", out, sizeof(out)) && std::string(out) == "_CON.png");
    CHECK(sanitizeFileName("a:b*c?.png ", out, sizeof(out)) && std::string(out) == "a_b_c_.png");
    CHECK(sanitizeFileName("示波器通道一测试报告名称超长截断.png", out, 16U));
    CHECK(isValidFileName(out) && std::strlen(out) <= 15U);
}

void testFsrpcProto()
{
    FreescopeLinkHeader tx{};
    tx.channel = FREESCOPE_CH_FSRPC;
    tx.seq = 42u;
    tx.cmd = FSRPC_CMD_READ;
    tx.flags = 0u;
    tx.session_id = 0x12345678u;

    const std::uint8_t payload[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    std::array<std::uint8_t, 128> wire{};
    const std::size_t n = fsrpc_encode_frame(&tx, payload, sizeof(payload), wire.data(), wire.size());
    CHECK(n == FREESCOPE_LINK_HDR_BYTES + sizeof(payload));

    FreescopeLinkHeader rx{};
    const std::uint8_t* rxPayload = nullptr;
    CHECK(fsrpc_decode_frame(wire.data(), n, &rx, &rxPayload) == FSRPC_OK);
    CHECK(rx.magic == FREESCOPE_LINK_MAGIC && rx.version == FREESCOPE_LINK_VERSION);
    CHECK(rx.channel == FREESCOPE_CH_FSRPC && rx.seq == 42u && rx.cmd == FSRPC_CMD_READ);
    CHECK(rx.session_id == 0x12345678u && rx.payload_len == sizeof(payload));
    CHECK(rxPayload != nullptr && std::memcmp(rxPayload, payload, sizeof(payload)) == 0);

    /* Corrupt payload bit -> must return FSRPC_ERR_CRC */
    auto badPayload = wire;
    badPayload[FREESCOPE_LINK_HDR_BYTES + 3U] ^= 0x80U;
    CHECK(fsrpc_decode_frame(badPayload.data(), n, &rx, &rxPayload) == FSRPC_ERR_CRC);

    /* Corrupt header bit -> must return FSRPC_ERR_CRC */
    auto badHdr = wire;
    badHdr[6] ^= 0x01U;
    CHECK(fsrpc_decode_frame(badHdr.data(), n, &rx, &rxPayload) == FSRPC_ERR_CRC);

    /* Truncated frame -> must return FSRPC_ERR_IO */
    CHECK(fsrpc_decode_frame(wire.data(), n - 1U, &rx, &rxPayload) == FSRPC_ERR_IO);

    /* Independent Python-generated wire vector (ch=2, seq=0x002A, cmd=0x0006, sid=0x12345678, payload={1,2,3,4}) */
    const std::uint8_t goldenWire[32] = {
        0x4Bu, 0x4Cu, 0x53u, 0x46u, 0x01u, 0x02u, 0x2Au, 0x00u,
        0x06u, 0x00u, 0x00u, 0x00u, 0x78u, 0x56u, 0x34u, 0x12u,
        0x04u, 0x00u, 0x00u, 0x00u, 0x4Fu, 0x18u, 0xDDu, 0xE2u,
        0xCDu, 0xFBu, 0x3Cu, 0xB6u, 0x01u, 0x02u, 0x03u, 0x04u,
    };
    FreescopeLinkHeader gvHdr{};
    const std::uint8_t* gvPl = nullptr;
    CHECK(fsrpc_decode_frame(goldenWire, sizeof(goldenWire), &gvHdr, &gvPl) == FSRPC_OK);
    CHECK(gvHdr.seq == 42u && gvHdr.cmd == FSRPC_CMD_READ && gvHdr.session_id == 0x12345678u && gvHdr.payload_len == 4u);
    std::array<std::uint8_t, 64> reEnc{};
    CHECK(fsrpc_encode_frame(&gvHdr, gvPl, 4u, reEnc.data(), reEnc.size()) == sizeof(goldenWire));
    CHECK(std::memcmp(reEnc.data(), goldenWire, sizeof(goldenWire)) == 0);

    /* Full 32 KiB data chunk + 16B WRITE header (32784 B) MUST fit inside FREESCOPE_FSRPC_MAX_PAYLOAD! */
    static std::uint8_t bigPl[FREESCOPE_FSRPC_MAX_CHUNK + 16u]{};
    static std::uint8_t bigWire[FREESCOPE_LINK_HDR_BYTES + sizeof(bigPl)]{};
    CHECK(fsrpc_encode_frame(&tx, bigPl, sizeof(bigPl), bigWire, sizeof(bigWire)) == sizeof(bigWire));
    CHECK(fsrpc_decode_frame(bigWire, sizeof(bigWire), &rx, &rxPayload) == FSRPC_OK);

    /* Error payload round-trip (BUSY with 250 ms backpressure) */
    std::uint8_t errBuf[8]{};
    CHECK(fsrpc_encode_error_payload(FSRPC_ERR_BUSY, 250u, errBuf) == 8u);
    std::int32_t errCode = 0;
    std::uint32_t retryMs = 0;
    CHECK(fsrpc_decode_error_payload(errBuf, sizeof(errBuf), &errCode, &retryMs) == FSRPC_OK);
    CHECK(errCode == FSRPC_ERR_BUSY && retryMs == 250u);
}

} // namespace

int main()
{
    testNameRules();
    testFsrpcProto();
    std::cout << "All storage_phase3_tests PASSED (UTF-8 name_rules + pure-C FSRPC framing/CRC).\n";
    return 0;
}
