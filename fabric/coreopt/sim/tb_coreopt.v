// iverilog test for tl_coreopt: descriptor bytes, values, defaults, writes.
`timescale 1ns/1ps
module tb;
	reg clk = 0; always #5 clk = ~clk;
	reg req = 0, we = 0; reg [15:0] addr = 0; reg [7:0] wd = 0;
	wire ack; wire [7:0] rd; wire [63:0] opt;
	localparam D = "TO1\nLeft difficulty=B,A\nRight difficulty=B,A\nTV type=Color,B&W\n";
	tl_coreopt #(.NOPT(3), .DESC(D), .DEFAULTS(64'h010)) dut (
		.clk(clk), .creg_req(req), .creg_we(we), .creg_addr(addr), .creg_wdata(wd),
		.creg_ack(ack), .creg_rdata(rd), .opt(opt));
	integer i, errs = 0, nul = 0;
	reg [7:0] got [0:191];
	task rw(input w, input [15:0] ad, input [7:0] d, output [7:0] q);
		begin
			@(negedge clk); req = 1; we = w; addr = ad; wd = d;
			@(negedge clk); req = 0; we = 0;
			if (!ack) begin $display("no ack at %h", ad); errs = errs + 1; end
			q = rd;
		end
	endtask
	reg [7:0] q;
	initial begin
		for (i = 0; i < 192; i = i + 1) begin rw(0, 16'hE00 + i, 0, q); got[i] = q; end
		while (got[nul] == 0) nul = nul + 1;
		$write("descriptor after %0d NULs: \"", nul);
		for (i = nul; i < 192; i = i + 1) $write("%s", got[i] == 8'h0A ? "|" : got[i]);
		$display("\"");
		if (got[nul] != "T" || got[nul+1] != "O" || got[nul+2] != "1" || got[191] != 8'h0A) begin $display("FAIL descriptor"); errs = errs + 1; end
		rw(0, 16'hEC0, 0, q); if (q != 0) begin $display("FAIL default 0: %h", q); errs = errs + 1; end
		rw(0, 16'hEC1, 0, q); if (q != 1) begin $display("FAIL default 1: %h", q); errs = errs + 1; end
		rw(1, 16'hEC2, 8'hF1, q); rw(0, 16'hEC2, 0, q); if (q != 1 || opt[11:8] != 1) begin $display("FAIL write 2: %h opt %h", q, opt); errs = errs + 1; end
		rw(1, 16'hEC3, 8'h05, q); rw(0, 16'hEC3, 0, q); if (q != 0 || opt[15:12] != 0) begin $display("FAIL option 3 should not exist"); errs = errs + 1; end
		rw(0, 16'hEFF, 0, q); if (q != 0) begin $display("FAIL EFF"); errs = errs + 1; end
		@(negedge clk); req = 1; addr = 16'h0E00 - 1; @(negedge clk); req = 0; if (ack) begin $display("FAIL acked 0xDFF"); errs = errs + 1; end
		$display("opt = %h", opt);
		if (errs) $fatal(1, "FAIL (%0d)", errs); else $display("PASS");
		$finish;
	end
endmodule
