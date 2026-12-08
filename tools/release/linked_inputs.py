#!/usr/bin/env python3
"""Inventory GNU ld input contributions within allocated ELF sections.

This is review evidence, not a license classifier. Discarded inputs, LOAD
directives and debug-only contributions do not establish firmware inclusion.
Supports ordinary ELF32/64 section tables and GNU ld's one/two-line entries.
"""
import argparse
import hashlib
import json
import re
import struct
from pathlib import Path


def allocated_ranges(data):
    if data[:4] != b'\x7fELF' or data[4] not in (1, 2) or data[5] not in (1, 2):
        raise ValueError('unsupported ELF')
    endian = '<' if data[5] == 1 else '>'
    is64 = data[4] == 2
    header = struct.unpack_from(endian + ('HHIQQQIHHHHHH' if is64 else 'HHIIIIIHHHHHH'), data, 16)
    offset, stride, count = header[5], header[10], header[11]
    fmt = endian + ('IIQQQQIIQQ' if is64 else 'IIIIIIIIII')
    if not count or stride < struct.calcsize(fmt):
        raise ValueError('missing/extended ELF section table is unsupported')
    ranges = []
    for i in range(count):
        section = struct.unpack_from(fmt, data, offset + i * stride)
        if section[2] & 2 and section[5]:  # SHF_ALLOC, including NOBITS
            ranges.append((section[3], section[3] + section[5]))
    return ranges


def contributions(text, ranges):
    marker = 'Linker script and memory map'
    if marker not in text:
        raise ValueError('GNU ld memory map marker missing')
    text = text.split(marker, 1)[1].split('Cross Reference Table', 1)[0]
    entries = {}
    pattern = re.compile(r'^\s+(?:\S+\s+)?0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)\s+(\S+(?:\.a\([^)]+\)|\.o(?:bj)?))\s*$')
    for line in text.splitlines():
        match = pattern.match(line)
        if not match:
            continue
        address, size = int(match[1], 16), int(match[2], 16)
        if size and any(start <= address and address + size <= end for start, end in ranges):
            entries.setdefault(match[3], []).append({'address': hex(address), 'bytes': size})
    if not entries:
        raise ValueError('no allocated input contributions found')
    return entries


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--elf', type=Path, required=True)
    parser.add_argument('--map', type=Path, required=True)
    parser.add_argument('--prefix', action='append', default=[], metavar='PATH=LABEL')
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    elf, map_data = args.elf.read_bytes(), args.map.read_bytes()
    prefixes = sorted((p.split('=', 1) for p in args.prefix), key=lambda p: -len(p[0]))
    def normalize(value):
        for source, label in prefixes:
            value = value.replace(source, label)
        return value
    entries = contributions(map_data.decode(), allocated_ranges(elf))
    report = {
        'scope': 'Nonzero GNU ld input contributions inside allocated ELF sections; not license clearance or source correspondence proof. Includes RAM/NOBITS; excludes debug-only and discarded contributions. Re-run on final artifacts.',
        'elf_sha256': hashlib.sha256(elf).hexdigest(),
        'map_sha256': hashlib.sha256(map_data).hexdigest(),
        'input_count': len(entries),
        'inputs': [{'input': normalize(k), 'matched_sections': len(v),
                    'matched_bytes': sum(c['bytes'] for c in v)} for k, v in sorted(entries.items())],
    }
    args.output.write_text(json.dumps(report, indent=2) + '\n')
    print(f'{len(entries)} retained inputs recorded in {args.output}')


if __name__ == '__main__':
    main()
