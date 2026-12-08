# gw_sh script for the menu core. Arguments: repository root, build dir.
set root [lindex $argv 0]
set build [lindex $argv 1]
set_device GW2AR-LV18QN88C8/I7 -name GW2AR-18 -device_version C
add_file -type verilog $build/defines.v
add_file -type verilog $root/fabric/reset/tl_reset.v
add_file -type verilog $root/fabric/shell/tl_shell.v
add_file -type verilog $root/fabric/video/gw_dvi_tx.v
add_file -type verilog $root/fabric/usb/vendor/usbh_crc5.v
add_file -type verilog $root/fabric/usb/vendor/usbh_crc16.v
add_file -type verilog $root/fabric/usb/vendor/usbh_sie.v
add_file -type verilog $root/fabric/usb/vendor/usb_fs_phy.v
add_file -type verilog $root/fabric/usb/tl_usb.v
add_file -type verilog $root/fabric/usb/tl_usb_port.v
add_file -type verilog $root/fabric/sdram/tl_sdram.v
add_file -type verilog $root/fabric/menu/tl_gfx.v
add_file -type verilog $root/fabric/menu/tl_text.v
add_file -type verilog $root/fabric/menu/menu_top.v
add_file -type cst     $root/fabric/menu/menu.cst
add_file -type sdc     $build/menu.sdc
set_option -top_module menu_top
set_option -verilog_std v2001
set_option -output_base_name menu
if {[info exists ::env(PLACE)]} {
    if {![string is integer -strict $::env(PLACE)] || $::env(PLACE) < 0 || $::env(PLACE) > 4} {
        error "PLACE must be an integer from 0 to 4"
    }
    set_option -place_option $::env(PLACE)
}
run all
