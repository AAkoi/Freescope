#!/usr/bin/env python3
"""Build a verified FONTS partition image from an OFL-licensed TrueType CJK font (e.g. NotoSansSC-VF.ttf)."""
import argparse
import hashlib
import struct
import zlib
from pathlib import Path
from fontTools.ttLib import TTFont
from fontTools.varLib.instancer import instantiateVariableFont
from fontTools.subset import Options, Subsetter

FONTS_MAGIC = 0x4E465346  # "FSFN" LE
FONTS_VERSION = 1
FONTS_FLAG_DEFLATE = 1 << 0
FONTS_PART_BYTES = 2 * 1024 * 1024


def gb2312_codepoints(include_level2: bool) -> set[int]:
    cps = set(range(0x20, 0x7F))
    for ch in "Ωµμ°±×÷≤≥≠≈∞ΔΣ√π·—–…「」【】《》（），。、；：！？“”‘’℃％‰":
        cps.add(ord(ch))
    max_qu = 87 if include_level2 else 55
    for qu in range(16, max_qu + 1):
        max_wei = 89 if (qu == 55 and not include_level2) else 94
        for wei in range(1, max_wei + 1):
            try:
                ch = bytes([qu + 0xA0, wei + 0xA0]).decode("gb2312")
                if len(ch) == 1:
                    cps.add(ord(ch))
            except UnicodeDecodeError:
                pass
    return cps


def build_fonts_partition(font_path: Path, out_bin: Path, level2: bool, compress: bool) -> dict:
    cps = gb2312_codepoints(level2)
    font = TTFont(str(font_path))
    if "fvar" in font:
        instantiateVariableFont(font, {"wght": 400}, inplace=True)
    opts = Options()
    opts.hinting = False
    opts.layout_features = []
    opts.name_IDs = [0, 1, 2, 4, 5, 6, 13, 14]
    opts.drop_tables += ["DSIG", "GPOS", "GSUB", "GDEF", "hdmx", "VDMX", "LTSH"]
    sub = Subsetter(options=opts)
    sub.populate(unicodes=cps)
    sub.subset(font)

    tmp_ttf = out_bin.with_suffix(".subset.ttf")
    font.save(str(tmp_ttf))
    font.close()
    raw_ttf = tmp_ttf.read_bytes()
    tmp_ttf.unlink(missing_ok=True)

    payload = zlib.compress(raw_ttf, level=9) if compress else raw_ttf
    flags = FONTS_FLAG_DEFLATE if compress else 0
    if 32 + len(payload) > FONTS_PART_BYTES:
        raise ValueError(f"FONTS payload {32 + len(payload)} B exceeds 2 MiB partition!")

    payload_crc = zlib.crc32(payload) & 0xFFFFFFFF
    header_body = struct.pack("<IIIIII", FONTS_MAGIC, FONTS_VERSION, flags,
                              len(raw_ttf), len(payload), payload_crc)
    header_crc = zlib.crc32(header_body) & 0xFFFFFFFF
    header = header_body + struct.pack("<II", header_crc, (~header_crc) & 0xFFFFFFFF)
    out_bin.parent.mkdir(parents=True, exist_ok=True)
    out_bin.write_bytes(header + payload)
    return {
        "codepoints": len(cps),
        "raw_bytes": len(raw_ttf),
        "payload_bytes": len(payload),
        "image_bytes": len(header) + len(payload),
        "sha256": hashlib.sha256(header + payload).hexdigest(),
    }


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--font", required=True, type=Path)
    p.add_argument("--out", required=True, type=Path)
    p.add_argument("--level2", action="store_true", help="Include GB2312 Level 1 + Level 2 (6763 CJK)")
    p.add_argument("--no-compress", action="store_true", help="Store raw uncompressed TTF")
    args = p.parse_args()
    info = build_fonts_partition(args.font, args.out, args.level2, not args.no_compress)
    print(f"FONTS image built: {args.out} ({info['image_bytes']:,} B <= {FONTS_PART_BYTES:,} B)")
    print(f"  raw TTF={info['raw_bytes']:,} B, payload={info['payload_bytes']:,} B, sha256={info['sha256'][:16]}")


if __name__ == "__main__":
    main()
