#!/bin/zsh
set -eu
D=${0:A:h}; F=$D/../..
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT
iverilog -g2012 -s tb -o $OUT/tb.vvp $D/tb_startup.v $F/reset/tl_reset.v $F/usb/tl_usb_port.v $F/usb/tl_usb.v $F/usb/vendor/*.v $F/hotkeys/tl_hotkeys.v $F/shell/tl_shell.v
vvp -n $OUT/tb.vvp
