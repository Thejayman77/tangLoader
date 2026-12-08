#!/bin/zsh
# tl_hotkeys + tl_audio_ctl + tl_audio_out simulation (Icarus Verilog).
set -e
D=${0:A:h}; F=$D/../..
iverilog -g2012 -o $D/tb.vvp $D/tb_audio.v $F/audio/tl_audio_out.v $F/audio/gw_i2s_tx.v $F/audio/tl_audio_ctl.v $F/hotkeys/tl_hotkeys.v
vvp -n $D/tb.vvp | grep -v '^VCD'
