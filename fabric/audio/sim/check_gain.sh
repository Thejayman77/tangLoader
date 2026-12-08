#!/bin/zsh
# tl_audio_gain must give tl_audio_out's gain for every level (a copy of its table).
set -e
D=${0:A:h}; A=${D:h}
a=$(sed -n '/function \[11:0\] gain/,/endfunction/p' $A/tl_audio_out.v)
b=$(sed -n '/function \[11:0\] gain/,/endfunction/p' $A/tl_audio_gain.v)
[[ "$a" == "$b" ]] && [[ -n "$a" ]] && echo "PASS tl_audio_gain table == tl_audio_out table" || { echo "FAIL: tables differ"; exit 1; }
