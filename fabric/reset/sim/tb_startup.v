`timescale 1ns/1ps
module tb;
reg refclk=0; always #18.518519 refclk=~refclk;
reg rawlock=0, run_core=1,run_usb=1;
reg c0=0,c48=0;
always #8.680556 if(run_core)c0=~c0;
always #10.416667 if(run_usb)c48=~c48;
wire ready,cr,ur;wire clk=c0 & ready;
tl_pll_qualify q(.ref_clk(refclk),.pll_lock(rawlock),.ready(ready));
tl_domain_reset #(.HOLD_CYCLES(8)) dr(.clk(clk),.async_reset(!ready),.reset(cr));
tl_domain_reset du(.clk(c48),.async_reset(!ready||cr),.reset(ur));
wire[15:0]p1,p2;wire mreq;tri dp,dn;
assign (pull1,highz0)dp=1;assign (highz1,pull0)dn=0;
tl_usb_port #(.RESETTABLE(1)) usb(.rst(cr),.clk(clk),.clk48(c48),.rst48(ur),.usb_dp(dp),.usb_dn(dn),
.creg_req(1'b0),.creg_we(1'b0),.creg_addr(16'b0),.creg_wdata(8'b0),.pad1(p1),.pad2(p2));
tl_hotkeys #(.RESETTABLE(1),.CLK_HZ(32)) hk(.rst(cr),.clk(clk),.pad1(p1),.pad2(p2),.menu_req(mreq));
tl_shell #(.RESETTABLE(1),.SD(0)) sh(.rst(cr),.clk(clk),.menu_req(mreq),.tck_pad_i(1'b0),.tms_pad_i(1'b0),.tdi_pad_i(1'b0),
.sd_miso(1'b1),.rom_ready(1'b1),.core_status(16'b0),.core_info({p2,p1}),.creg_ack(1'b0),.creg_rdata(8'b0));
integer requests=0;always @(posedge clk)if(mreq)requests=requests+1;
real lock_since;
always @(posedge ready) if($realtime-lock_since < 2000000.0)$fatal(1,"lock qualified in under 2 ms");
task lock_on;begin @(negedge refclk);rawlock=1;lock_since=$realtime;end endtask
task publish(input[15:0]v);
begin @(negedge c48);usb.usb.sl_en=1;usb.usb.sl_pad[0]=v;usb.usb.players=1;repeat(20)@(negedge clk);if(p1!==v)$fatal(1,"handoff lost input %h got %h",v,p1);end endtask
task wait_ready;begin wait(ready);wait(!cr && !ur);repeat(20)@(negedge clk);if(p1!==0||p2!==0||mreq!==0||sh.menu_flag!==0)$fatal(1,"phantom startup input");end endtask
initial begin
#100;lock_on();repeat(200)@(negedge refclk);rawlock=0;#2;
if(ready!==0||cr!==1||ur!==1)$fatal(1,"reset not held for short lock window");
lock_on();repeat(54000)@(negedge refclk);if(ready!==0)$fatal(1,"synchronization skipped");wait_ready();
publish(16'h4000);if(requests!=1||!sh.menu_flag)$fatal(1,"Home didn't reach menu latch");
// Source toggle is now odd; reset both sides with both destination clocks stopped.
run_core=0;run_usb=0;@(negedge refclk);#3;rawlock=0;#1;
if(ready!==0||cr!==1||ur!==1||p1!==0||usb.usb.pad1!==0||mreq!==0||sh.menu_flag!==0)$fatal(1,"stopped-clock async reset failed");
// Low pulse is entirely between reference edges; it must restart qualification.
#1;rawlock=1;lock_since=$realtime;#100;run_core=1;run_usb=1;
wait_ready();if(requests!=1)$fatal(1,"reset generated a fake hotkey");
publish(16'h8000);if(requests!=2)$fatal(1,"F12 failed after reset");publish(0);
publish(16'h0c00);repeat(40)@(negedge clk);if(requests!=3)$fatal(1,"Select+Start failed");
repeat(70)@(negedge clk);if(requests!=3)$fatal(1,"held combo retriggered");publish(0);
$display("PASS: 2 ms qualification, interrupted lock, sub-cycle loss, stopped clocks, odd-toggle reset, Home/F12/combo and menu latch");$finish;
end
initial begin #10000000;$fatal(1,"timeout");end
endmodule
// No user JTAG traffic; exercise the real shell's menu latch.
module GW_JTAG(input tck_pad_i,tms_pad_i,tdi_pad_i,tdo_er1_i,tdo_er2_i,output tdo_pad_o,tck_o,tdi_o,test_logic_reset_o,run_test_idle_er1_o,run_test_idle_er2_o,shift_dr_capture_dr_o,update_dr_o,pause_dr_o,enable_er1_o,enable_er2_o);
assign {tdo_pad_o,tck_o,tdi_o,test_logic_reset_o,run_test_idle_er1_o,run_test_idle_er2_o,shift_dr_capture_dr_o,update_dr_o,pause_dr_o,enable_er1_o,enable_er2_o}=0;
endmodule
