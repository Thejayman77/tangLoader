# gw_sh script for the shell test. Arguments: repository root, build dir.
set root [lindex $argv 0]
set build [lindex $argv 1]
set_device GW2AR-LV18QN88C8/I7 -name GW2AR-18 -device_version C
add_file -type verilog $root/fabric/shell/tl_shell.v
add_file -type verilog $root/fabric/shelltest/shelltest_top.v
add_file -type cst     $root/fabric/shelltest/shelltest.cst
add_file -type sdc     $build/shelltest.sdc
set_option -top_module shelltest_top
set_option -verilog_std v2001
set_option -output_base_name shelltest
run all
