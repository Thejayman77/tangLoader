// tl_sdram column reads (COL_RD = 1, VAR_LEN = 1): reads of rd_len words
// from column rd_col0, against a shadow copy, with the model checking SDRAM
// command timing. Directed: column 255 for 1 word, column 0 for 256 words,
// k for 256 - k, single words at every column of a row. Then random
// (start, length) pairs within the row, interleaved with random masked
// writes. Each read must give exactly rd_len words, rd_col the absolute
// column, from rd_col0 up, the data the shadow holds, and rd_done on the
// last. -DBAD='col, len': one invalid read, which the controller's
// simulation check must stop with $fatal (run.sh expects the message and a
// nonzero exit).
// -DVARLEN_ONLY: COL_RD = 0 and no rd_col0 connection, every read from
// column 0 (so it builds against the controller before COL_RD too; run.sh
// compares the two clock for clock).
`timescale 1ns/1ps
module tb;
	reg clk = 0; always #8.6806 clk = ~clk;   // 57.6 MHz
	reg rst = 1;
	wire init_done, wr_ack, rd_ack, rd_valid, rd_done;
	reg wr_req = 0, rd_req = 0; reg [20:0] wr_addr = 0; reg [31:0] wr_data = 0; reg [3:0] wr_be = 0;
	reg [12:0] rd_row = 0; reg [8:0] rd_len = 0; reg [7:0] rd_col0 = 0; wire [7:0] rd_col; wire [31:0] rd_data;
	wire sclk, cke, cs_n, ras_n, cas_n, we_n; wire [10:0] a; wire [1:0] ba; wire [3:0] dqm; wire [31:0] dq;
`ifdef VARLEN_ONLY
	tl_sdram #(.RD_NEG(`RD_NEG), .VAR_LEN(1)) dut (.clk(clk), .rst(rst), .init_done(init_done),
		.wr_req(wr_req), .wr_addr(wr_addr), .wr_data(wr_data), .wr_be(wr_be), .wr_ack(wr_ack),
		.rd_req(rd_req), .rd_row(rd_row), .rd_len(rd_len), .rd_ack(rd_ack), .rd_valid(rd_valid),
`else
	tl_sdram #(.RD_NEG(`RD_NEG), .VAR_LEN(1), .COL_RD(1)) dut (.clk(clk), .rst(rst), .init_done(init_done),
		.wr_req(wr_req), .wr_addr(wr_addr), .wr_data(wr_data), .wr_be(wr_be), .wr_ack(wr_ack),
		.rd_req(rd_req), .rd_row(rd_row), .rd_len(rd_len), .rd_col0(rd_col0), .rd_ack(rd_ack), .rd_valid(rd_valid),
`endif
		.rd_col(rd_col), .rd_data(rd_data), .rd_done(rd_done),
		.sa_req(1'b0), .sa_we(1'b0), .sa_ref(1'b0), .sa_addr(21'd0), .sa_wdata(32'd0), .sa_be(4'd0), .sa_err(),
		.sdram_clk(sclk), .sdram_cke(cke), .sdram_cs_n(cs_n), .sdram_ras_n(ras_n), .sdram_cas_n(cas_n), .sdram_we_n(we_n),
		.sdram_addr(a), .sdram_ba(ba), .sdram_dqm(dqm), .sdram_dq(dq));
	sdram_model mem (.clk(sclk), .cke(cke), .cs_n(cs_n), .ras_n(ras_n), .cas_n(cas_n), .we_n(we_n), .a(a), .ba(ba), .dqm(dqm), .dq(dq));

	reg [31:0] shadow [0:(1<<18)-1];
	integer i, n, errs = 0, reads = 0, writes = 0, words = 0, expect_col, got;
	initial for (i = 0; i < (1<<18); i = i + 1) begin shadow[i] = 0; mem.mem[i] = 0; end
	function [17:0] idx(input [20:0] w); idx = {w[20:8] & 13'h3FF, w[7:0]}; endfunction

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
	task do_read(input [12:0] r, input [7:0] c0, input [8:0] len); begin
		@(posedge clk); rd_req <= 1; rd_row <= r; rd_col0 <= c0; rd_len <= len;
		@(posedge clk); while (!rd_ack) @(posedge clk);
		rd_req <= 0; expect_col = c0; got = 0;
		while (!rd_done) begin
			@(posedge clk);
			if (rd_valid) begin
				if (rd_col != expect_col[7:0]) begin $display("row %0d from %0d: col %0d expected %0d", r, c0, rd_col, expect_col); errs = errs + 1; end
				if (rd_data !== shadow[{r[9:0], rd_col}]) begin
					$display("row %0d col %0d: got %h want %h", r, rd_col, rd_data, shadow[{r[9:0], rd_col}]); errs = errs + 1; end
				if (rd_done && got != len - 1) begin $display("row %0d from %0d: rd_done on word %0d of %0d", r, c0, got + 1, len); errs = errs + 1; end
				expect_col = expect_col + 1; got = got + 1;
			end
		end
		if (got != len) begin $display("row %0d from %0d: %0d words, asked %0d", r, c0, got, len); errs = errs + 1; end
		reads = reads + 1; words = words + got;
	end endtask

	integer c, l;
	initial begin
		repeat (5) @(posedge clk); rst <= 0;
		wait (init_done);
		// rows 0-7 filled at every column
		for (n = 0; n < 8; n = n + 1) for (i = 0; i < 256; i = i + 1) do_write({n[10:0] >> 2, n[1:0], i[7:0]}, $random, 4'hF);
`ifdef BAD
		do_read(13'd3, `BAD);                      // an invalid request: the controller must stop the simulation
`endif
`ifdef VARLEN_ONLY
		do_read(13'd2, 8'd0, 9'd256); do_read(13'd1, 8'd0, 9'd1);
`else
		do_read(13'd1, 8'd255, 9'd1);              // the last column alone
		do_read(13'd2, 8'd0, 9'd256);              // a whole row
		for (i = 1; i < 256; i = i + 37) do_read(13'd5, i[7:0], 9'd256 - i[8:0]);   // to the row's end
		for (i = 0; i < 256; i = i + 1) do_read(13'd6, i[7:0], 9'd1);                // every column, one word
`endif
		for (n = 0; n < 3000; n = n + 1) begin
			if ($random & 1) do_write({($random & 13'h3FF) >> 2, $random & 2'b11, 8'($random)}, $random, $random);
			else begin
`ifdef VARLEN_ONLY
				c = 0; l = 1 + $unsigned($random) % 256;
`else
				c = $unsigned($random) % 256; l = 1 + $unsigned($random) % (256 - c);
`endif
				do_read($unsigned($random) % 1024, c[7:0], l[8:0]);
			end
		end
		$display("%0d writes, %0d reads, %0d words, %0d errors", writes, reads, words, errs);
		if (errs == 0) $display("PASS"); else $display("FAIL");
		$finish;
	end
endmodule
