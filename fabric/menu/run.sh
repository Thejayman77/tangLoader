#!/bin/zsh
# tangLoader menu core. Output: fabric/menu/build/impl/pnr/menu.fs
set -e
ROOT=${0:A:h:h:h}
IDE=${GOWIN_EDA:-/Applications/GowinIDE.app/Contents/Resources/Gowin_EDA}/IDE
BUILD=${BUILD:-$ROOT/fabric/menu/build}
rm -rf $BUILD && mkdir -p $BUILD
cd $BUILD
{
	echo 'create_clock -name clk_27 -period 37.037 [get_ports {clk_27}]'
	echo '// serialiser RESET is released once after lock (see gw_dvi_tx.v)'
	echo 'set_false_path -to [get_pins {dvi/ch*.ser10/RESET}]'
	echo '// pixel 57.6 MHz (27*32/3/5) and USB 48 MHz (27*32/3/6) meet only through tl_usb_port handshakes'
	echo 'create_generated_clock -name pclk -source [get_ports {clk_27}] -master_clock clk_27 -multiply_by 32 -divide_by 15 [get_pins {pdiv/CLKOUT}]'
	echo 'create_generated_clock -name clk48 -source [get_ports {clk_27}] -master_clock clk_27 -multiply_by 16 -divide_by 9 [get_pins {pll/CLKOUTD}]'
	echo 'set_clock_groups -asynchronous -group [get_clocks {pclk}] -group [get_clocks {clk48}]'
} > menu.sdc
printf '`define MENU_FONT_HEX "%s"\n' "$ROOT/fabric/osd/font8x16.hex" > defines.v
printf '`define MENU_FONT12_HEX "%s"\n' "$ROOT/fabric/osd/font12x24.hex" >> defines.v
python3 "$ROOT/fabric/menu/startup.py" "$BUILD"
printf '`define MENU_CHARS_HEX "%s"\n' "$BUILD/startup_chars.hex" >> defines.v
printf '`define MENU_ATTRS_HEX "%s"\n' "$BUILD/startup_attrs.hex" >> defines.v
export DYLD_LIBRARY_PATH=$IDE/lib DYLD_FRAMEWORK_PATH=$IDE/lib
$IDE/bin/gw_sh $ROOT/fabric/menu/menu.tcl $ROOT $BUILD > gw_sh.log 2>&1 || true
grep -E '^(ERROR|WARN)' gw_sh.log || true
FS=$BUILD/impl/pnr/menu.fs
[[ -f $FS ]] || { echo "no bitstream: $FS"; exit 1; }
echo "built $FS"
