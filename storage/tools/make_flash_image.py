#!/usr/bin/env python3
"""Generate a full 32 MiB or 64 MiB FreeScope NOR Flash image matching storage/src/flash_layout.cpp."""
import argparse
import hashlib
import struct
import zlib
from pathlib import Path

MIB = 1024 * 1024
BLOCK_64K = 65536
BOOTCTL_MAGIC = 0x46534243  # "FSBC"
LAYOUT_VERSION = 1


def derive_partitions(size_mib: int):
    if size_mib not in (32, 64):
        raise ValueError("Flash size must be 32 or 64 MiB")
    total = size_mib * MIB
    media_size = total - 20 * MIB
    parts = [
        (0, "BOOT0",   0x0000000, 512 * 1024,          BLOCK_64K, True,  True),
        (1, "BOOTCTL", 0x0080000, 512 * 1024,          BLOCK_64K, False, True),
        (2, "SLOT_A",  0x0100000, 7 * MIB + 256 * 1024, BLOCK_64K, False, True),
        (3, "SLOT_B",  0x0840000, 7 * MIB + 256 * 1024, BLOCK_64K, False, True),
        (4, "FACTORY", 0x0F80000, 512 * 1024,          BLOCK_64K, True,  True),
        (5, "SYSFS",   0x1000000, 2 * MIB,             4096,      False, False),
        (6, "FONTS",   0x1200000, 2 * MIB,             BLOCK_64K, True,  False),
        (7, "MEDIAFS", 0x1400000, media_size,          BLOCK_64K, False, False),
    ]
    buf = bytearray(struct.pack("<IQ", LAYOUT_VERSION, total))
    for pid, _name, off, sz, eb, ro, boot in parts:
        assert off % BLOCK_64K == 0 and sz % BLOCK_64K == 0
        if boot:
            assert off + sz <= 16 * MIB and off % 32768 == 0
        buf += struct.pack("<BBBBIII", pid, 1 if ro else 0, 1 if boot else 0, 0, off, sz, eb)
    layout_crc = zlib.crc32(buf) & 0xFFFFFFFF
    return parts, total, layout_crc


def encode_bootctl(total: int, layout_crc: int, active_slot: int = 0) -> bytes:
    body = struct.pack(
        "<IIIQIBBBBIIII",
        BOOTCTL_MAGIC, 1, LAYOUT_VERSION, total, layout_crc,
        active_slot, 1, 0, 3, 0, 0, 1, 0,
    )
    crc = zlib.crc32(body) & 0xFFFFFFFF
    return body + struct.pack("<II", crc, (~crc) & 0xFFFFFFFF)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--size", type=int, choices=[32, 64], required=True)
    p.add_argument("--out", type=Path, required=True)
    p.add_argument("--fonts", type=Path, default=None, help="Optional FONTS partition binary")
    args = p.parse_args()

    parts, total, layout_crc = derive_partitions(args.size)
    img = bytearray(b"\xFF" * total)

    bc_off = parts[1][2]
    bc_bytes = encode_bootctl(total, layout_crc, active_slot=0)
    img[bc_off:bc_off + len(bc_bytes)] = bc_bytes

    if args.fonts is not None:
        fdata = args.fonts.read_bytes()
        f_off, f_sz = parts[6][2], parts[6][3]
        if len(fdata) > f_sz:
            raise ValueError(f"FONTS binary ({len(fdata)} B) exceeds {f_sz} B")
        img[f_off:f_off + len(fdata)] = fdata

    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(img)
    print(f"Flash image generated: {args.out} ({args.size} MiB, layout_crc=0x{layout_crc:08X}, sha256={hashlib.sha256(img).hexdigest()[:16]})")


if __name__ == "__main__":
    main()
