#!/usr/bin/env python3
"""Create deterministic gzip assets embedded in the bare-metal web server."""

from __future__ import annotations

import gzip
import hashlib
from pathlib import Path

root = Path(__file__).resolve().parent
source = root / "index.html"
header = root.parent / "web_assets.h"
implementation = root.parent / "web_assets.c"
raw = source.read_bytes()
compressed = gzip.compress(raw, compresslevel=9, mtime=0)
digest = hashlib.sha256(raw).hexdigest()
values = ",\n".join(", ".join(f"0x{b:02x}u" for b in compressed[i : i + 12]) for i in range(0, len(compressed), 12))
header.write_text(
    "#ifndef FREESCOPE_WEB_ASSETS_H\n#define FREESCOPE_WEB_ASSETS_H\n\n"
    "#include <stddef.h>\n#include <stdint.h>\n\n"
    "extern const uint8_t g_web_index_gz[];\nextern const size_t g_web_index_gz_len;\n"
    "extern const size_t g_web_index_raw_len;\n\n#endif\n",
    encoding="ascii",
)
implementation.write_text(
    f"/* Source SHA-256 {digest} */\n#include \"web_assets.h\"\n\n"
    f"const uint8_t g_web_index_gz[] = {{\n{values}\n}};\n"
    f"const size_t g_web_index_gz_len = sizeof(g_web_index_gz);\n"
    f"const size_t g_web_index_raw_len = {len(raw)}u;\n",
    encoding="ascii",
)
if len(compressed) >= 32 * 1024:
    raise SystemExit(f"gzip asset exceeds 32 KiB: {len(compressed)} bytes")
print(f"Embedded web asset {len(raw)} -> {len(compressed)} bytes, SHA-256 {digest}")
