#!/bin/zsh
# tl_sdram simulation: both read-capture settings, burst and single-access modes.
# SIM_DEFS=-DFORCE_FAIL makes the test fail: the runner must then exit nonzero.
set -e -o pipefail
cd ${0:A:h}
for neg in 1 0; do
	iverilog -g2012 -DSIM ${=SIM_DEFS} -DRD_NEG=$neg -o tb_$neg.vvp tb_sdram.v sdram_model.v ../tl_sdram.v
	echo "RD_NEG=$neg"
	out=$(vvp -n tb_$neg.vvp) || { print -r -- "$out" | tail -3; echo "RD_NEG=$neg: simulator FAILED"; exit 1 }
	print -r -- "$out" | tail -3
	print -r -- "$out" | grep -qx PASS || { echo "RD_NEG=$neg: no PASS line"; exit 1 }
done
echo "both capture settings passed"
# single-access mode (SINGLE = 1)
for neg in 1 0; do
	iverilog -g2012 -DSIM ${=SIM_DEFS} -DRD_NEG=$neg -o ts_$neg.vvp tb_single.v sdram_model.v ../tl_sdram.v
	out=$(vvp -n ts_$neg.vvp) || { print -r -- "$out" | tail -3; echo "SINGLE RD_NEG=$neg: simulator FAILED"; exit 1 }
	print -r -- "$out" | tail -3 | grep -v finish
	print -r -- "$out" | grep -qx PASS || { echo "SINGLE RD_NEG=$neg: no PASS line"; exit 1 }
done
echo "single-access mode passed"
# column reads (COL_RD = 1, VAR_LEN = 1)
for neg in 1 0; do
	iverilog -g2012 -DSIM ${=SIM_DEFS} -DRD_NEG=$neg -o tc_$neg.vvp tb_colrd.v sdram_model.v ../tl_sdram.v
	out=$(vvp -n tc_$neg.vvp) || { print -r -- "$out" | tail -3; echo "COL_RD RD_NEG=$neg: simulator FAILED"; exit 1 }
	print -r -- "$out" | tail -3 | grep -v finish
	print -r -- "$out" | grep -qx PASS || { echo "COL_RD RD_NEG=$neg: no PASS line"; exit 1 }
	if print -r -- "$out" | grep -q 'OUT OF ROW'; then echo "COL_RD RD_NEG=$neg: a legal read was reported out of its row"; exit 1; fi
done
# invalid requests must stop the simulation ($fatal: the message and a nonzero exit): crossing the row,
# length 0, length 257, length 511 at column 255 (a 9-bit sum would wrap to 254)
for bad in "8'd250, 9'd10" "8'd0, 9'd0" "8'd0, 9'd257" "8'd255, 9'd511"; do
	iverilog -g2012 -DSIM -DRD_NEG=1 "-DBAD=$bad" -o tx.vvp tb_colrd.v sdram_model.v ../tl_sdram.v
	st=0; out=$(vvp -n tx.vvp 2>&1) || st=$?
	[[ $st -ne 0 ]] && print -r -- "$out" | grep -q 'COLUMN READ OUT OF ROW' \
		|| { echo "COL_RD: invalid read ($bad) not stopped (exit $st)"; exit 1 }
	echo "COL_RD: invalid read ($bad) stopped the simulation (exit $st)"
done
# COL_RD without VAR_LEN must stop it too
print -r -- 'module t; tl_sdram #(.COL_RD(1)) u (); endmodule' > tv.v
iverilog -g2012 -DSIM -o tv.vvp tv.v ../tl_sdram.v 2>/dev/null
st=0; out=$(vvp -n tv.vvp 2>&1) || st=$?; rm -f tv.v
[[ $st -ne 0 ]] && print -r -- "$out" | grep -q 'COL_RD NEEDS VAR_LEN' || { echo "COL_RD without VAR_LEN not stopped (exit $st)"; exit 1 }
echo "column reads passed; invalid requests and COL_RD without VAR_LEN stop the simulation"
# COL_RD off changes nothing: every bench that builds against both, the pinned baseline and this one,
# clock for clock (commands, address, bank, DQM, driven data, acks, read words)
# The baseline is pinned: tl_sdram.v as of 6314710 (the menu core's image slots), the last version
# before COL_RD.
BASE=631471068e8a25b99fcbf99131d1b164ff1d4862
old=$(mktemp -d); git show "${BASE}:fabric/sdram/tl_sdram.v" > $old/tl_sdram.v || { echo "baseline $BASE not found"; exit 1 }
for t in tb_sdram.v tb_single.v tb_colrd.v; do
	defs=(); [[ $t == tb_colrd.v ]] && defs=(-DVARLEN_ONLY)   # COL_RD off, reads from column 0
	for neg in 1 0; do
		for v in $old/tl_sdram.v ../tl_sdram.v; do
			iverilog -g2012 -DSIM -DRD_NEG=$neg $defs -o tt.vvp $t trace_pins.v sdram_model.v $v
			vvp -n tt.vvp > /dev/null; mv trace.txt $old/trace_$([[ $v == ../* ]] && echo new || echo old).txt
		done
		cmp -s $old/trace_old.txt $old/trace_new.txt || { echo "COL_RD off: $t $defs RD_NEG=$neg differs from the baseline ($BASE[1,7])"; exit 1 }
		echo "COL_RD off: $t $defs RD_NEG=$neg: identical to the baseline ($BASE[1,7]), $(wc -l < $old/trace_new.txt) clocks"
	done
done
rm -rf $old
