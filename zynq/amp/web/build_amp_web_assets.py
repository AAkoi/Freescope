#!/usr/bin/env python3
"""Embed and report the AMP browser UI asset."""

from __future__ import annotations

import gzip
import pathlib
import sys


def main() -> int:
    source = pathlib.Path(__file__).with_name("index.html")
    output_dir = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else source.parents[1]
    output_dir.mkdir(parents=True, exist_ok=True)
    data = source.read_bytes()
    compressed = gzip.compress(data, compresslevel=9, mtime=0)
    if len(compressed) >= 24 * 1024:
        raise SystemExit(f"AMP gzip asset exceeds 24 KiB: {len(compressed)} bytes")
    escaped = ",\n".join(
        ", ".join(f"0x{byte:02x}u" for byte in compressed[index:index + 12])
        for index in range(0, len(compressed), 12)
    )
    (output_dir / "web_assets.h").write_text(
        "#ifndef FREESCOPE_AMP_WEB_ASSETS_H\n#define FREESCOPE_AMP_WEB_ASSETS_H\n"
        "#include <stddef.h>\n#include <stdint.h>\n"
        "extern const uint8_t g_web_index_gz[];\n"
        "extern const size_t g_web_index_gz_len;\n"
        "extern const size_t g_web_index_raw_len;\n#endif\n",
        encoding="ascii",
    )
    (output_dir / "web_assets.c").write_text(
        '#include "web_assets.h"\n'
        f"const uint8_t g_web_index_gz[] = {{\n{escaped}\n}};\n"
        "const size_t g_web_index_gz_len = sizeof(g_web_index_gz);\n"
        f"const size_t g_web_index_raw_len = {len(data)}u;\n",
        encoding="ascii",
    )
    print(f"AMP web asset: {len(data)} bytes, {len(compressed)} bytes gzipped")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
