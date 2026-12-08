#!/usr/bin/env python3
"""Convert a Quartus .mif (8-bit wide) to a $readmemh file, one byte per line.

Legacy format converter. Active menu fonts are generated from licensed BDF
sources by tools/build_fonts.py; do not overwrite them with inherited MIF data.
"""
import re
import sys

src, dst = sys.argv[1], sys.argv[2]
text = open(src).read()
depth = int(re.search(r"DEPTH\s*=\s*(\d+)", text).group(1))
mem = [0] * depth
body = text.split("CONTENT BEGIN", 1)[1].split("END;", 1)[0]
for line in body.splitlines():
    line = line.split("--")[0].strip().rstrip(";")
    if ":" not in line:
        continue
    a, v = (x.strip() for x in line.split(":", 1))
    v = int(v, 16)
    m = re.match(r"\[([0-9A-Fa-f]+)\.\.([0-9A-Fa-f]+)\]", a)
    lo, hi = (int(m.group(1), 16), int(m.group(2), 16)) if m else (int(a, 16), int(a, 16))
    for i in range(lo, hi + 1):
        mem[i] = v
with open(dst, "w") as f:
    f.write("".join(f"{b:02x}\n" for b in mem))
print(f"{depth} bytes -> {dst}")
