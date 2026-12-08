#!/bin/zsh
# Shell v4 block ops + tl_save_mirror, and the mirror's byte size and fill (iverilog).
set -e
HERE=${0:A:h}; FAB=${HERE:h:h}
mkdir -p $HERE/build && cd $HERE/build
iverilog -g2012 -o tb.vvp $HERE/tb_save.v $FAB/shell/tl_shell.v $FAB/save/tl_save_mirror.v
vvp -n tb.vvp | tee out.txt
grep -q '^PASS' out.txt
# the byte size and fill value (an arcade EAROM's 64 bytes)
iverilog -g2012 -o tb2.vvp $HERE/tb_mirror_bytes.v $FAB/save/tl_save_mirror.v
vvp -n tb2.vvp | tee out2.txt
grep -q '^PASS' out2.txt
