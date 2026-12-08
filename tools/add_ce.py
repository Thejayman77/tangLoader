#!/usr/bin/env python3
"""Add a clock enable (ce_i) to ultraembedded's generated Verilog.

Every sequential block has the form
    always @ (posedge clk_i or posedge rst_i) [begin] if (rst_i) <stmt> else ...
After the reset statement this inserts
    else if (!ce_i) ;          // hold: no clock enable
so the block only advances when ce_i is high. With ce_i = 1 the logic is
unchanged. Running the PHY + SIE with ce every 8th cycle of 48 MHz gives
low-speed USB (1.5 Mbps) with every bit timing and timeout scaled by 8.
Refuses to write if any sequential block does not match.
"""
import re, sys

def stmt_end(s, i):
    """Index just past the statement starting at s[i] (begin..end or up to ';')."""
    while s[i].isspace(): i += 1
    if re.match(r"begin\b", s[i:]):
        depth, j = 0, i
        for m in re.finditer(r"\b(begin|end)\b|//[^\n]*|/\*.*?\*/", s[i:], re.S):
            t = m.group(0)
            if t.startswith("/"): continue
            depth += 1 if t == "begin" else -1
            if depth == 0: return i + m.end()
        raise ValueError("unbalanced begin/end")
    j = s.index(";", i)
    return j + 1

src, dst = sys.argv[1], sys.argv[2]
s = open(src).read()
hdr = re.compile(r"always\s*@\s*\(\s*(posedge clk_i\s+or\s+posedge rst_i|posedge rst_i\s+or\s+posedge clk_i)\s*\)")
out, pos, n = [], 0, 0
for m in hdr.finditer(s):
    k = m.end()
    mm = re.match(r"\s*(begin\s*)?(//[^\n]*\s*)*if\s*\(\s*rst_i\s*\)", s[k:])
    if not mm:
        sys.exit(f"{src}: unexpected block at offset {m.start()}: {s[m.start():m.start()+120]!r}")
    e = stmt_end(s, k + mm.end())
    out.append(s[pos:e]); out.append("\nelse if (!ce_i)\n    ;  // tangLoader: hold without clock enable")
    pos, n = e, n + 1
out.append(s[pos:])
r = "".join(out)
total = len(re.findall(r"always\s*@\s*\(\s*posedge", s))
if n != total:
    sys.exit(f"{src}: changed {n} of {total} clocked blocks")
r, k = re.subn(r"(\n\s*,input\s+rst_i)", r"\1\n    ,input           ce_i    // tangLoader: clock enable (1 = every clock)", r, count=1)
if k != 1: sys.exit(f"{src}: rst_i port not found")
r = ("// Modified for tangLoader (JSJ Designs LLC, 2026): ce_i clock enable added by\n"
     "// tools/add_ce.py (one hold branch after each reset clause); otherwise unchanged.\n"
     "// Source: JSJ-DOSPGA-1.0 gowin/usb/vendor (ultraembedded, with DOSPGA's fixes).\n") + r
open(dst, "w").write(r)
print(f"{dst}: {n} clocked blocks gated")
