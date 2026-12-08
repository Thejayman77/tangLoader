// tb_snap: tl_snap (tl_usb_port.v) between a 48 MHz source and a 57.6 MHz destination (docs/MOUSE.md).
// The source is a counter that changes on every source clock (random steps, both signs), then stops.
// Checked: every snapshot is a value the counter really had (a log of every source value, by time), in
// order (never older than the one before); snapshots keep coming; after the counter stops, the final
// value arrives. A fault (-DFAULT_LIVE: a direct copy across the clocks, torn as hardware can tear it)
// must fail.
`timescale 1ns/1ps
module tb;
	reg cs = 0, cd = 0;
	always #10.4167 cs = !cs;   // 48 MHz
	always #8.6806 cd = !cd;    // 57.6 MHz
	reg [15:0] cnt = 0; reg run = 1;
	integer n = 0, i, errs = 0, snaps = 0, last_idx = -1;
	reg [15:0] hist [0:200000];      // every value the counter had, in order
	always @(posedge cs) if (run) begin
		cnt <= cnt + 16'($urandom % 255) - 16'd127;
		hist[n] <= cnt; n <= n + 1;
	end
	wire [15:0] dst; wire stb;
`ifdef FAULT_LIVE
	tl_snap_fault #(.W(16)) dut (.clk_s(cs), .src(cnt), .clk_d(cd), .dst(dst), .stb(stb));
`else
	tl_snap #(.W(16)) dut (.clk_s(cs), .src(cnt), .clk_d(cd), .dst(dst), .stb(stb));
`endif
	always @(posedge cd) if (stb) begin : chk
		integer j; reg found; found = 0;
		snaps = snaps + 1;
		// the newest index of the log at or after last_idx holding this value
		for (j = (last_idx < 0 ? 0 : last_idx); j < n && !found; j = j + 1) if (hist[j] == dst) begin found = 1; last_idx = j; end
		if (!found && !(dst == cnt)) begin if (errs < 5) $display("FAIL: snapshot %h is not a value the counter had (in order)", dst); errs = errs + 1; end
	end
	initial begin
		#1500000;                         // about 72,000 source clocks of change
		run = 0; #20000;
		if (dst !== cnt) begin $display("FAIL: after the counter stopped, the last snapshot %h, the counter %h", dst, cnt); errs = errs + 1; end
		$display("%0d snapshots of a counter changing every clock; final value %s", snaps, dst === cnt ? "arrived" : "MISSING");
		if (errs == 0 && snaps > 1000) $display("PASS"); else $display("FAILED: %0d errors", errs);
		$finish;
	end
endmodule
`ifdef FAULT_LIVE
// a direct copy of the live source across the clocks, as hardware can tear it: its upper half from
// one source clock, its lower half from the one before (simulation itself never skews bits)
module tl_snap_fault #(parameter integer W = 8) (input clk_s, input [W-1:0] src, input clk_d, output reg [W-1:0] dst = 0, output reg stb = 0);
	reg [W-1:0] src_d = 0; reg [3:0] k = 0;
	always @(posedge clk_s) src_d <= src;
	always @(posedge clk_d) begin k <= k + 1; stb <= k == 0; if (k == 0) dst <= {src[W-1:W/2], src_d[W/2-1:0]}; end
endmodule
`endif
