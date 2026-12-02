#pragma once

#include <cstddef>
#include <cstdint>

namespace freescope::storage {

constexpr std::size_t kMaxNameBytes = 255U;
constexpr std::size_t kMaxPathBytes = 256U;

/* Cross-volume (littlefs + FAT32/exFAT) strict filename validation:
   - Non-empty valid UTF-8, <= 255 bytes
   - No FAT illegal chars: \ / : * ? " < > | or control chars (0x00..0x1F, 0x7F)
   - No trailing dot or space; not "." or ".."
   - Not Windows/FAT reserved device names (CON, PRN, AUX, NUL, COM1..9, LPT1..9, with or without extension) */
bool isValidFileName(const char* name);

/* Validate normalized relative or rooted path ("/shots/foo.png"): no "..", no empty segments, <= 256 bytes. */
bool isValidVolumePath(const char* path);

/* ASCII case-insensitive comparison (FAT collision semantics). */
bool equalsCaseInsensitiveAscii(const char* a, const char* b);

/* Pure deterministic sanitizer: replaces illegal chars with '_', trims trailing dots/spaces,
   prefixes reserved names with '_', truncates on UTF-8 codepoint boundary <= maxOutBytes-1. */
bool sanitizeFileName(const char* input, char* out, std::size_t maxOutBytes);

} // namespace freescope::storage

/* Pure-C entry points so STM32 C firmware reuses the exact same validation/sanitization logic. */
extern "C" {
int fs_is_valid_name(const char* name);
int fs_is_valid_volume_path(const char* path);
int fs_sanitize_name(const char* input, char* out, std::size_t max_out_bytes);
}
