#!/usr/bin/env python3
"""Read the fixed result block through the existing native D2XX JTAG flow."""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

FREESDR_SCRIPTS = Path(r"G:\freesdr\freesdr-fw\scripts")
sys.path.insert(0, str(FREESDR_SCRIPTS))
from freesdr_native_jtag import Jtag  # type: ignore


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("output", type=Path)
    parser.add_argument("--address", type=lambda value: int(value, 0), default=0x00020000)
    parser.add_argument("--size", type=lambda value: int(value, 0), default=4096)
    args = parser.parse_args()
    link = Jtag()
    try:
        link.power_up_debug()
        raw = link.read_block(args.address, args.size)
    finally:
        link.close()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(raw)
    print(f"read {len(raw)} bytes from {args.address:#010x} to {args.output}")


if __name__ == "__main__":
    main()
