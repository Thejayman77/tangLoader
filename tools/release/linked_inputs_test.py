#!/usr/bin/env python3
"""Ensure discarded/debug/LOAD references cannot masquerade as retained code."""
import struct
import unittest
from linked_inputs import allocated_ranges, contributions


class InventoryTests(unittest.TestCase):
    def test_map_boundaries(self):
        text = '''Discarded input sections
 .text.bad 0x1000 0x10 bad.a(bad.o)
Linker script and memory map
LOAD unused.a
 .text.good 0x1000 0x10 good.a(good.o)
 .text.wrapped
                0x1010 0x10 good.a(wrapped.o)
 .bss 0x2000 0x20 main.c.obj
 .debug_info 0x0 0x20 debug.a(debug.o)
 .empty 0x1020 0x0 empty.a(empty.o)
 .outside 0x1020 0x11 outside.a(outside.o)
Cross Reference Table
 .text.fake 0x1000 0x10 fake.a(fake.o)
'''
        result = contributions(text, [(0x1000, 0x1030), (0x2000, 0x2020)])
        self.assertEqual(set(result), {'good.a(good.o)', 'good.a(wrapped.o)', 'main.c.obj'})

    def test_elf_sections(self):
        for bits, endian, encoding in [(32, '<', 1), (64, '>', 2)]:
            header_fmt = endian + ('HHIQQQIHHHHHH' if bits == 64 else 'HHIIIIIHHHHHH')
            section_fmt = endian + ('IIQQQQIIQQ' if bits == 64 else 'IIIIIIIIII')
            offset = 16 + struct.calcsize(header_fmt)
            stride = struct.calcsize(section_fmt)
            data = b'\x7fELF' + bytes([2 if bits == 64 else 1, encoding]) + bytes(10)
            data += struct.pack(header_fmt, 2, 0, 1, 0, 0, offset, 0, offset, 0, 0, stride, 3, 0)
            for flags, address, size in [(2, 0x1000, 16), (0, 0, 20), (3, 0x2000, 32)]:
                data += struct.pack(section_fmt, 0, 8, flags, address, 0, size, 0, 0, 1, 0)
            self.assertEqual(allocated_ranges(data), [(0x1000, 0x1010), (0x2000, 0x2020)])

    def test_refuse_missing_map(self):
        with self.assertRaises(ValueError):
            contributions('LOAD foo.a', [(0, 10)])

    def test_refuse_empty_evidence(self):
        with self.assertRaises(ValueError):
            contributions('Linker script and memory map\nLOAD foo.a', [(0, 10)])

    def test_refuse_invalid_elf(self):
        with self.assertRaises(ValueError):
            allocated_ranges(b'not ELF')


if __name__ == '__main__':
    unittest.main()
