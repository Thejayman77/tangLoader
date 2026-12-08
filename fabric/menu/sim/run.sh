#!/bin/zsh
# Whole-frame text and graphics checks, compiled for practical turnaround.
set -e -o pipefail
HERE=${0:A:h}; cd "$HERE"
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
verilator --binary --timing -Wno-fatal --top-module tb -DSIM \
 -DMENU_FONT_HEX='"../../osd/font8x16.hex"' -DMENU_FONT12_HEX='"../../osd/font12x24.hex"' \
 --Mdir "$TMP/text" -o test tb_text.v ../tl_text.v > "$TMP/text.log" 2>&1 || { tail -30 "$TMP/text.log"; exit 1; }
"$TMP/text/test"
verilator --binary --timing -Wno-fatal --top-module tb -DSIM \
 --Mdir "$TMP/gfx" -o test tb_gfx.v ../tl_gfx.v ../../sdram/tl_sdram.v ../../sdram/sim/sdram_model.v \
 > "$TMP/gfx.log" 2>&1 || { tail -30 "$TMP/gfx.log"; exit 1; }
"$TMP/gfx/test"
