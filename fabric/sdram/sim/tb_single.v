// tl_sdram single-access mode (SINGLE = 1) testbench. Random reads, masked
// writes and refreshes, each sampled on its acceptance edge k, spaced at the
// documented minimum (read 7, write 8, refresh 5) or a little more, against
// a shadow copy, with the model checking SDRAM command timing. Checks:
//   - read data on rd_valid registered at exactly k+3+RD_LAT, for one clock,
//     and rd_valid at no other time
//   - a request one clock before the minimum spacing pulses sa_err and is
//     not taken (no command goes out)
//   - no refresh of the controller's own: the model sees exactly the 8 of
//     each initialization plus the ones requested
//   - requests before init_done are ignored, without sa_err
//   - rst mid-run: init_done is low on every clock rst is high; no rd_valid while init_done is high for
//     a read cut by the reset; the controller initializes again and works
// $fatal on error.
`timescale 1ns/1ps
module tb;
	reg clk = 0; always #8.6806 clk = ~clk;   // 57.6 MHz
	reg rst = 1;
	wire init_done, rd_valid, sa_err;
	wire [31:0] rd_data;
	reg        sa_req = 0, sa_we = 0, sa_ref = 0;
	reg [20:0] sa_addr = 0; reg [31:0] sa_wdata = 0; reg [3:0] sa_be = 0;
	wire sclk, cke, cs_n, ras_n, cas_n, we_n; wire [10:0] a; wire [1:0] ba; wire [3:0] dqm; wire [31:0] dq;
	tl_sdram #(.RD_NEG(`RD_NEG), .SINGLE(1)) dut (.clk(clk), .rst(rst), .init_done(init_done),
		.wr_req(1'b0), .wr_addr(21'd0), .wr_data(32'd0), .wr_be(4'd0), .wr_ack(),
		.rd_req(1'b0), .rd_row(13'd0), .rd_ack(), .rd_valid(rd_valid), .rd_col(), .rd_data(rd_data), .rd_done(),
		.sa_req(sa_req), .sa_we(sa_we), .sa_ref(sa_ref), .sa_addr(sa_addr), .sa_wdata(sa_wdata),
		.sa_be(sa_be), .sa_err(sa_err),
		.sdram_clk(sclk), .sdram_cke(cke), .sdram_cs_n(cs_n), .sdram_ras_n(ras_n), .sdram_cas_n(cas_n), .sdram_we_n(we_n),
		.sdram_addr(a), .sdram_ba(ba), .sdram_dqm(dqm), .sdram_dq(dq));
	sdram_model mem (.clk(sclk), .cke(cke), .cs_n(cs_n), .ras_n(ras_n), .cas_n(cas_n), .we_n(we_n), .a(a), .ba(ba), .dqm(dqm), .dq(dq));

	localparam integer LAT = 3 + (`RD_NEG ? 3 : 2);   // acceptance edge to rd_valid's edge

	reg [31:0] shadow [0:(1<<18)-1];
	integer i, n, errs = 0, reads = 0, writes = 0, refs = 0, inits = 0, early = 0, resets = 0;
	initial for (i = 0; i < (1<<18); i = i + 1) begin shadow[i] = $random; mem.mem[i] = shadow[i]; end
	task err(input [8*80-1:0] m); begin errs = errs + 1; if (errs < 10) $display("ERROR @%0t: %0s", $time, m); end endtask

	// edges: cyc counts rising edges; the monitor looks just after each
	integer cyc = 0;
	always @(posedge clk) cyc <= cyc + 1;

	integer    exp_at = -1;                 // edge whose registers carry the read word
	reg [31:0] exp_d;
	reg        exp_err = 0;
	integer    exp_err_at = -1;
	always @(negedge clk) begin
		if (rst && init_done) err("init_done high while rst is high");
		if (rd_valid && init_done) begin
			if (cyc != exp_at) err("rd_valid at an unexpected edge");
			else if (rd_data !== exp_d) begin
				$display("  got %h want %h", rd_data, exp_d); err("read data wrong");
			end
		end
		if (cyc == exp_at && init_done && !rd_valid) err("no rd_valid at k+3+RD_LAT");
		if (cyc == exp_at) exp_at = -1;
		if (sa_err && cyc != exp_err_at) err("sa_err without an early request");
		if (cyc == exp_err_at) begin
			if (!sa_err) err("early request without sa_err");
			if (dut.cmd != 4'b1111) err("early request was taken");
			exp_err_at = -1;
		end
	end

	// a request sampled at edge e
	integer k = 0;
	task request_at(input integer e, input we, input rf, input [20:0] ad, input [31:0] d, input [3:0] be); begin
		while (cyc < e - 1) begin @(posedge clk); #1; end
		if (cyc != e - 1) err("testbench: request scheduled in the past");
		sa_req = 1; sa_we = we; sa_ref = rf; sa_addr = ad; sa_wdata = d; sa_be = be;
		@(posedge clk); #1 sa_req = 0; sa_we = $random; sa_ref = $random; sa_addr = $random; sa_wdata = $random; sa_be = $random;
	end endtask

	function [17:0] idx(input [20:0] w); idx = w[17:0]; endfunction   // {row[7:0], bank, col}
	reg [20:0] ad; reg [31:0] d; reg [3:0] be; integer kind, busy, gap;
	reg        last_we = 0; reg [20:0] last_ad = 0;

	task one_op(input integer at); begin
		kind = $unsigned($random) % 20;
		ad = {3'd0, 8'($unsigned($random)), 2'($unsigned($random)), 8'($unsigned($random))};
		d = $random; be = $random;
		if (kind < 2) begin
			request_at(at, 0, 1, ad, d, be); refs = refs + 1; busy = 5;
		end else if (kind < 11) begin
			request_at(at, 1, 0, ad, d, be);
			for (i = 0; i < 4; i = i + 1) if (be[i]) shadow[idx(ad)][i*8 +: 8] = d[i*8 +: 8];
			writes = writes + 1; busy = 8;
		end else begin
			request_at(at, 0, 0, ad, d, be);
			exp_at = at + LAT; exp_d = shadow[idx(ad)];
			reads = reads + 1; busy = 7;
		end
		k = at; last_we = (kind >= 2 && kind < 11); last_ad = ad;
	end endtask

	task wait_init; begin
		// requests during initialization are ignored, without sa_err
		repeat (3) begin
			request_at(cyc + 1 + ($unsigned($random) % 2000), $random, $random, $random, $random, $random);
			if (init_done) err("init_done during the init wait");
			if (dut.st != 0) err("a request left S_INIT");
		end
		wait (init_done); inits = inits + 1;
		@(posedge clk); #1 k = cyc;
		busy = 1;
	end endtask

	initial begin
		repeat (5) @(posedge clk); #1 rst = 0;
		wait_init;
		for (n = 0; n < 40000; n = n + 1) begin
			gap = ($random & 1) ? 0 : ($unsigned($random) % 4);
			// now and then: a request one clock early (rejected), then the real one
			if (busy > 1 && ($unsigned($random) % 50) == 0) begin
				exp_err_at = k + busy - 1;
				request_at(k + busy - 1, $random, $random, $random, $random, $random);
				early = early + 1;
			end
			// now and then: a reset in the middle of an operation
			if (busy > 1 && ($unsigned($random) % 4000) == 0) begin
				while (cyc < k + ($unsigned($random) % busy)) begin @(posedge clk); #1; end
				rst = 1;
				if (exp_at > cyc) exp_at = -1;      // a read the reset cuts
				// a write the reset may have cut: either value is right
				if (last_we) shadow[idx(last_ad)] = mem.mem[idx(last_ad)];
				repeat (3) @(posedge clk); #1 rst = 0;
				resets = resets + 1;
				wait_init;
			end
			one_op(k + busy + gap);
		end
		repeat (20) @(posedge clk);
		$display("SINGLE RD_NEG=%0d: reads %0d writes %0d refreshes %0d (model %0d, init %0d x 8) early %0d resets %0d model errors %0d errors %0d",
			`RD_NEG, reads, writes, refs, mem.refs, inits, early, resets, mem.errors, errs);
		if (mem.refs != refs + 8 * inits) err("refresh count: the controller refreshed on its own");
		if (resets == 0 || early == 0) err("coverage: no reset or no early request");
`ifdef FORCE_FAIL
		errs = errs + 1;
`endif
		if (errs || mem.errors) $fatal(1, "FAIL");
		$display("PASS");
		$finish;
	end
endmodule
