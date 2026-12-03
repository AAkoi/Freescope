#!/usr/bin/env python3
"""Check the simulator core and rasterizer for desktop and heap dependencies."""

# Files scanned by the checker
# +--------+-------------------------------+
# | Layer  | Source file or glob           |
# +--------+-------------------------------+
# | core   | src/scope_model*.cpp          |
# | core   | src/scope_model*.hpp           |
# | core   | src/scope_dialog.cpp          |
# | core   | src/scope_format.cpp          |
# | core   | src/scope_format.hpp          |
# | core   | src/scope_ui_state.hpp        |
# | core   | src/scope_limits.hpp          |
# | core   | src/fixed.hpp                 |
# | core   | src/core_*.cpp, src/core_*.hpp |
# | render | src/waveform_*.cpp            |
# | render | src/waveform_*.hpp            |
# +--------+-------------------------------+

import argparse
from pathlib import Path
import re


# Layer        File path relative to simulator/ (globs cover optional modules).
FILES = (
    ("core",   "src/scope_model*.cpp"),
    ("core",   "src/scope_model*.hpp"),
    ("core",   "src/scope_dialog.cpp"),
    ("core",   "src/scope_format.cpp"),
    ("core",   "src/scope_format.hpp"),
    ("core",   "src/scope_ui_state.hpp"),
    ("core",   "src/scope_limits.hpp"),
    ("core",   "src/fixed.hpp"),
    ("core",   "src/core_*.cpp"),
    ("core",   "src/core_*.hpp"),
    ("render", "src/waveform_*.cpp"),
    ("render", "src/waveform_*.hpp"),
)

INCLUDE = re.compile(r'^\s*#\s*include\s*[<"](iostream|fstream|thread|mutex|regex|exception)[>"]')
TOKEN = re.compile(
    r'\b(?:new|delete|throw|try|catch|dynamic_cast|typeid|malloc|free)\b'
    r'|\bstd\s*::\s*(?:string|vector|map)\b'
    r'|\bprintf\s*(?=\()|\bfprintf\s*\(\s*stdout\b|\bstdout\b'
)
NON_CODE = re.compile(
    r'//[^\n]*|/\*.*?\*/|R"(?P<raw>[^ ()\\\t\r\n]{0,16})\(.*?\)(?P=raw)"'
    r'|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'', re.DOTALL
)
DIRECTIVE = re.compile(r'^\s*#\s*include\b')
COMMENT = re.compile(r'//[^\n]*|/\*.*?\*/', re.DOTALL)


def blank(match):
    return re.sub(r'[^\n]', ' ', match[0])


def violations(source):
    live_source = NON_CODE.sub(blank, source)
    # Keep include targets while masking comments and literals on other lines.
    include_source = NON_CODE.sub(
        lambda match: blank(match) if COMMENT.match(match[0]) or '\n' in match[0] else match[0], source
    )
    for line, (code, directive) in enumerate(zip(live_source.splitlines(), include_source.splitlines()), 1):
        if DIRECTIVE.match(code):
            match = INCLUDE.match(directive)
            if match:
                yield line, f'banned include <{match[1]}>'
        else:
            for match in TOKEN.finditer(code):
                yield line, f'banned token {match[0].strip()}'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--strict', action='store_true', help='return exit status 1 on violations')
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    severity = 'error' if args.strict else 'info'
    counts = {'core': 0, 'render': 0}
    for layer, pattern in FILES:
        for path in sorted(root.glob(pattern)):
            for line, message in violations(path.read_text(encoding='utf-8-sig')):
                print(f'{path.relative_to(root).as_posix()}:{line}: {severity}: {message}')
                counts[layer] += 1
    print(f"Core purity ({severity}): {counts['core']} core, {counts['render']} render violations")
    return int(args.strict and any(counts.values()))


if __name__ == '__main__':
    raise SystemExit(main())
