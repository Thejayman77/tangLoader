#!/bin/zsh
# tl_coreopt simulation (iverilog): descriptor, defaults, writes.
set -e
cd ${0:A:h}
mkdir -p build
iverilog -g2012 -o build/tb.vvp tb_coreopt.v ../tl_coreopt.v
vvp -n build/tb.vvp
