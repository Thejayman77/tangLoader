// tl_sdram testbench: random masked writes and 40-word row reads against a
// shadow copy, with the model checking SDRAM command timing. $fatal on error.
`timescale 1ns/1ps
module tb;
	reg clk = 0; always #8.6806 clk = ~clk;   // 57.6 MHz
	reg rst = 1;
	wire init_done, wr_ack, rd_ack, rd_valid, rd_done;
	reg wr_req = 0, rd_req = 0; reg [20:0] wr_addr = 0; reg [31:0] wr_data = 0; reg [3:0] wr_be = 0;
	reg [12:0] rd_row = 0; wire [7:0] rd_col; wire [31:0] rd_data;
	wire sclk, cke, cs_n, ras_n, cas_n, we_n; wire [10:0] a; wire [1:0] ba; wire [3:0] dqm; wire [31:0] dq;
	tl_sdram #(.RD_NEG(`RD_NEG)) dut (.clk(clk), .rst(rst), .init_done(init_done),
		.wr_req(wr_req), .wr_addr(wr_addr), .wr_data(wr_data), .wr_be(wr_be), .wr_ack(wr_ack),
		.rd_req(rd_req), .rd_row(rd_row), .rd_ack(rd_ack), .rd_valid(rd_valid), .rd_col(rd_col), .rd_data(rd_data), .rd_done(rd_done),
		.sdram_clk(sclk), .sdram_cke(cke), .sdram_cs_n(cs_n), .sdram_ras_n(ras_n), .sdram_cas_n(cas_n), .sdram_we_n(we_n),
		.sdram_addr(a), .sdram_ba(ba), .sdram_dqm(dqm), .sdram_dq(dq));
	sdram_model mem (.clk(sclk), .cke(cke), .cs_n(cs_n), .ras_n(ras_n), .cas_n(cas_n), .we_n(we_n), .a(a), .ba(ba), .dqm(dqm), .dq(dq));

	reg [31:0] shadow [0:(1<<18)-1];
	integer i, n, errs = 0, reads = 0, writes = 0, expect_col;
	initial for (i = 0; i < (1<<18); i = i + 1) begin shadow[i] = 0; mem.mem[i] = 0; end
	function [17:0] idx(input [20:0] w); idx = {w[20:8] & 13'h3FF, w[7:0]}; endfunction  // {row[7:0], bank, col}

	task do_write(input [20:0] ad, input [31:0] d, input [3:0] be); begin
		@(posedge clk); wr_req <= 1; wr_addr <= ad; wr_data <= d; wr_be <= be;
		@(posedge clk); while (!wr_ack) @(posedge clk);
		wr_req <= 0;
		if (be[0]) shadow[idx(ad)][7:0] = d[7:0];
		if (be[1]) shadow[idx(ad)][15:8] = d[15:8];
		if (be[2]) shadow[idx(ad)][23:16] = d[23:16];
		if (be[3]) shadow[idx(ad)][31:24] = d[31:24];
		writes = writes + 1;
	end endtask
	task do_read(input [12:0] r); begin
		@(posedge clk); rd_req <= 1; rd_row <= r;
		@(posedge clk); while (!rd_ack) @(posedge clk);
		rd_req <= 0; expect_col = 0;
		while (!rd_done) begin
			@(posedge clk);
			if (rd_valid) begin
				if (rd_col != expect_col) begin $display("col %0d expected %0d", rd_col, expect_col); errs = errs + 1; end
				if (rd_data !== shadow[{r[9:0], rd_col}]) begin
					$display("row %0d col %0d: got %h want %h", r, rd_col, rd_data, shadow[{r[9:0], rd_col}]); errs = errs + 1; end
				expect_col = expect_col + 1;
			end
		end
		if (expect_col != 40) begin $display("row %0d: %0d words", r, expect_col); errs = errs + 1; end
		reads = reads + 1;
	end endtask

	initial begin
		repeat (5) @(posedge clk); rst <= 0;
		wait (init_done);
		// fill a few rows fully, then random masked writes interleaved with reads
		for (n = 0; n < 8; n = n + 1) for (i = 0; i < 40; i = i + 1) do_write({n[10:0] >> 2, n[1:0], i[7:0]}, $random, 4'hF);
		for (n = 0; n < 8; n = n + 1) do_read(n[12:0]);
		for (n = 0; n < 3000; n = n + 1) begin
			if ($random & 1) do_write({($random & 13'h3FF) >> 2, $random & 2'b11, 8'd0} | ($unsigned($random) % 40), $random, $random);
			else do_read($unsigned($random) % 1024);
		end
		// reads at the same moment as a pending write: the write must win
		fork do_read(13'd5); do_write({11'd1, 2'd1, 8'd3}, 32'hCAFEF00D, 4'hF); join
		do_read(13'd5);
		#1000;
		$display("writes %0d reads %0d refreshes %0d model errors %0d data errors %0d", writes, reads, mem.refs, mem.errors, errs);
`ifdef FORCE_FAIL
		errs = errs + 1;   // checks the runner reports a failure
`endif
		if (errs || mem.errors || mem.refs < 10) $fatal(1, "FAIL");
		$display("PASS");
		$finish;
	end
endmodule
