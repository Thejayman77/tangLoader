#!/bin/zsh
# tl_usb simulation at full and low speed (Icarus Verilog). Exits 1 unless
# both speeds' simulations exit 0 and print PASS with no FAIL.
set -e
D=${0:A:h}; U=$D/..
rc=0
for ls in 0 1; do
	iverilog -g2012 -P tb.LS=$ls -o $D/tb_$ls.vvp $D/tb_tl_usb.v $U/tl_usb.v \
		$U/vendor/usb_fs_phy.v $U/vendor/usbh_sie.v $U/vendor/usbh_crc5.v $U/vendor/usbh_crc16.v
	st=0
	out=$(vvp -n $D/tb_$ls.vvp) || st=$?
	print -r -- "$out" | grep -v '^VCD' || true
	(( st == 0 )) || { echo "simulator exited $st"; rc=1; }
	[[ $out == *PASS* && $out != *FAIL* ]] || rc=1
done
# the mice's snapshot crossing (tl_snap, docs/MOUSE.md), and a torn copy that must fail
iverilog -g2012 -o $D/snap.vvp $D/tb_snap.v $U/tl_usb_port.v $U/tl_usb.v $U/vendor/*.v
out=$(vvp -n $D/snap.vvp); print -r -- "$out" | grep -v finish
[[ $out == *PASS* && $out != *FAIL* ]] || rc=1
iverilog -g2012 -DFAULT_LIVE -o $D/snapf.vvp $D/tb_snap.v $U/tl_usb_port.v $U/tl_usb.v $U/vendor/*.v
out=$(vvp -n $D/snapf.vvp)
if [[ $out == *FAIL* ]]; then echo "snapshot: a torn copy is caught"; else echo "snapshot: a torn copy was NOT caught"; rc=1; fi
(( rc == 0 )) && echo "all USB tests passed" || echo "USB TESTS FAILED"
exit $rc
