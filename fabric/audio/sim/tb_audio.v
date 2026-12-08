// tl_hotkeys + tl_audio_ctl + tl_audio_out check. Run: fabric/audio/sim/run.sh
`timescale 1ns/1ps
module tb;
	reg clk = 0; always #5 clk = !clk;            // hotkey/ctl clock (CLK_HZ 1000 in sim)
	reg c48 = 0; always #10.4167 c48 = !c48;
	reg [15:0] pad = 0;
	wire mreq;
	integer menu_n = 0, errors = 0;
	tl_hotkeys #(.CLK_HZ(1000)) hk (.clk(clk), .pad1(pad), .pad2(16'h0), .menu_req(mreq));
	always @(posedge clk) menu_n <= menu_n + mreq;
	reg vup = 0, vdn = 0;
	wire [4:0] level; wire mute;
	tl_audio_ctl ctl (.clk(clk), .creg_req(1'b0), .creg_we(1'b0), .creg_addr(16'h0), .creg_wdata(8'h0),
		.creg_ack(), .creg_rdata(), .vol_up(vup), .vol_down(vdn), .level(level), .mute(mute));
	task chk(input [255:0] what, input integer got, input integer want);
		if (got !== want) begin errors = errors + 1; $display("FAIL %0s: got %0d want %0d", what, got, want); end
	endtask
	// audio path with a forced level
	reg [4:0] alevel = 24; reg rst48 = 1;
	reg [15:0] smp = 16'd10000;
	wire bclk, lrclk, data, fs;
	tl_audio_out ao (.clk48(c48), .reset(rst48), .level(alevel), .mute(1'b0), .left(smp), .right(-smp),
		.bclk(bclk), .lrclk(lrclk), .data(data), .frame_start(fs));
	initial begin
		repeat (10) @(posedge clk);
		// Home press -> menu (on press), F12 (bit 15) too
		pad = 16'h4000; repeat (20) @(posedge clk); pad = 0; repeat (5) @(posedge clk);
		chk("home -> menu", menu_n, 1);
		pad = 16'h8000; repeat (20) @(posedge clk); pad = 0; repeat (5) @(posedge clk);
		chk("F12 -> menu", menu_n, 2);
		// Select+Start: 1 s = 1000 clocks
		pad = 16'h0C00; repeat (900) @(posedge clk); chk("combo early", menu_n, 2);
		repeat (200) @(posedge clk); pad = 0; chk("combo 1 s", menu_n, 3);
		// volume register steps (inputs tied 0 in cores; still works if used)
		@(posedge clk) vup <= 1; @(posedge clk) vup <= 0; repeat (2) @(posedge clk);
		chk("vol_up step", level, 19);
		// audio: unity after the ramp (starts at 0, one step per 48 frames)
		repeat (10) @(posedge c48); rst48 = 0;
		wait (ao.cur == 24); repeat (10) @(posedge c48);
		chk("unity gain out", $signed(ao.ol), 10000); chk("unity right", $signed(ao.orr), -10000);
		alevel = 31; smp = 16'd30000; wait (ao.cur == 31); repeat (10) @(posedge c48);
		chk("+14 dB clips", $signed(ao.ol), 32767); chk("clips negative", $signed(ao.orr), -32768);
		alevel = 12; smp = 16'd10000; wait (ao.cur == 12); repeat (10) @(posedge c48);
		chk("-24 dB", $signed(ao.ol), 625);     // 10000 * 16 / 256 (Q8 gain 16 = -24.1 dB)
		if (errors == 0) $display("PASS"); else $display("FAILED: %0d", errors);
		$finish;
	end
	initial begin #100_000_000; $display("TIMEOUT"); $finish; end
endmodule
