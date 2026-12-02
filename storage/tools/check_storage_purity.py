#!/usr/bin/env python3
"""Check all storage/src/ core files for freestanding purity (no OS/hardware/heap dependencies)."""

import argparse
from pathlib import Path
import re


INCLUDE = re.compile(r'^\s*#\s*include\s*[<"]([\w./-]+)[>"]')
DIRECTIVE = re.compile(r'^\s*#\s*include\b')
HEADERS = {
    "algorithm", "array", "cmath", "cstddef", "cstdint", "cstring", "limits", "type_traits",
    "stdint.h", "stddef.h", "stdbool.h", "string.h", "lfs.h",
}
TOKEN = re.compile(
    r'\b(?:new|delete|throw|try|catch|dynamic_cast|typeid|malloc|calloc|realloc|free|'
    r'aligned_alloc|alloca|strdup|strndup|printf|fprintf|puts|putchar|stdout|stderr|'
    r'fopen|fclose|fread|fwrite)\b'
    r'|\bstd\s*::\s*(?:string|vector|map|list|deque|forward_list|set|unordered_map|'
    r'unordered_set|unique_ptr|shared_ptr|function|fstream|ifstream|ofstream)\b'
)
NON_CODE = re.compile(
    r'//[^\n]*|/\*.*?\*/|R"(?P<raw>[^ ()\\\t\r\n]{0,16})\(.*?\)(?P=raw)"'
    r'|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'', re.DOTALL
)
COMMENT = re.compile(r'//[^\n]*|/\*.*?\*/', re.DOTALL)


def blank(match):
    return re.sub(r'[^\n]', ' ', match[0])


def violations(source, local_headers):
    code = NON_CODE.sub(blank, source)
    directives = NON_CODE.sub(
        lambda match: blank(match) if COMMENT.match(match[0]) or '\n' in match[0] else match[0],
        source,
    )
    for line, (live, directive) in enumerate(zip(code.splitlines(), directives.splitlines()), 1):
        if DIRECTIVE.match(live):
            match = re.match(r'^\s*#\s*include\s*"([^"]+)"', directive)
            if match and (match[1] in local_headers or match[1] in HEADERS):
                continue
            match = INCLUDE.match(directive)
            if not match or match[1] not in HEADERS:
                yield line, f'disallowed include {directive.strip()}'
        else:
            for match in TOKEN.finditer(live):
                # Allow FlashHal/Volume member calls like hal.read(...), vol.open(...)
                prefix = live[:match.start()]
                if re.search(r'(?:\.|->)\s*$', prefix):
                    continue
                yield line, f'banned token {match[0]}'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--strict', action='store_true', help='fail the check on violations')
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    files = sorted(
        path for sub in ('src', 'fsrpc')
        if (root / sub).exists()
        for path in (root / sub).rglob('*')
        if path.suffix in {'.hpp', '.cpp', '.h', '.c'}
    )
    local_headers = {path.name for path in files if path.suffix in {'.hpp', '.h'}}
    count = 0
    for path in files:
        for line, message in violations(path.read_text(encoding='utf-8-sig'), local_headers):
            print(f'{path.relative_to(root).as_posix()}:{line}: {message}')
            count += 1
    print(f'Storage purity: {count} violations across {len(files)} source files')
    return int(args.strict and (count != 0 or not files))


if __name__ == '__main__':
    raise SystemExit(main())
