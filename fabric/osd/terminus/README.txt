tangLoader Console — generated font assets

font8x16.hex and font12x24.hex in the parent directory are modified-format
derivatives of Terminus Font 4.49.1, normal weight, by Dimitar Toshkov Zhekov.
The derivative's name is tangLoader Console. "Terminus Font" is the upstream
Reserved Font Name; it is used here only to identify and credit the source.
The font data remains under SIL Open Font License 1.1, not the code's GPL.
Retain OFL.TXT and its copyright notice with source and binary distributions.

Unmodified upstream sources retained here:
  ter-u16n.bdf — 8x16, Unicode character map
  ter-u24n.bdf — 12x24, Unicode character map
  OFL.TXT     — original copyright and license

Source: https://terminus-font.sourceforge.net/
Archive: terminus-font-4.49.1.tar.gz
SHA-256: d961c1b781627bf417f9b340693d64fc219e0113ad3a3af1a3424c7aa373ef79

Rebuild: python3 tools/build_fonts.py
Verify:  python3 tools/build_fonts.py --check

Changes: convert BDF pixels to FPGA memory words; map the small font to
CP437; keep ASCII for the larger font; blank unused control cells; substitute
the existing menu divider at code 1; pad 12x24 glyphs to 32 memory rows.
All required CP437 glyphs exist in the source. No VGA pixel fallback is used.
These OSD assets are separate from DOSPGA's text-ROM and BIOS 8x8 tables.
