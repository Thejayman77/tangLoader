// Behavioural SDRAM for tl_sdram's testbench: CL 2, burst 1, 4 banks.
// Checks the command rules tl_sdram relies on. Read data, as on the real
// part: CL 2 means valid at the second edge after the READ, so it is driven
// tAC after the first edge and held until tOH after the second. Memory covers rows
// 0-255 only (enough for the tests).
`timescale 1ns/1ps
module sdram_model #(parameter real T_AC = 6.0, parameter real T_OH = 2.5) (
	input clk, input cke, input cs_n, ras_n, cas_n, we_n,
	input [10:0] a, input [1:0] ba, input [3:0] dqm, inout [31:0] dq
);
	reg [31:0] mem [0:(1<<18)-1];
	reg [10:0] open_row [0:3];
	reg        open [0:3];
	time       t_act [0:3], t_pre_ok [0:3];
	reg        ap [0:3];
	reg        moded = 0;
	integer    refs = 0, errors = 0;
	reg [31:0] dout; reg drive = 0;
	assign dq = drive ? dout : 32'bz;
	integer b;
	initial for (b = 0; b < 4; b = b + 1) begin open[b] = 0; t_pre_ok[b] = 0; end
	wire [3:0] cmd = {cs_n, ras_n, cas_n, we_n};
	// read pipeline (CL 2)
	reg [31:0] q1; reg v1 = 0;
	task fail(input [8*64-1:0] m); begin $display("SDRAM MODEL ERROR @%0t: %0s", $time, m); errors = errors + 1; end endtask
	reg [31:0] qn; reg vn;
	always @(posedge clk) begin
		// data out for the read one edge ago (shown tAC later, valid at the next
		// edge: the CL edge)
		qn = q1; vn = v1;
		if (vn) begin #(T_AC) dout = qn; drive = 1; end
		else begin #(T_OH) drive = 0; end
	end
	always @(posedge clk) begin
		v1 <= 0;
		case (cmd)
		4'b0011: begin // ACT
			if (!moded) fail("ACT before mode set");
			if (open[ba]) fail("ACT on open bank");
			if ($time < t_pre_ok[ba]) fail("ACT before tRP/tRC");
			open[ba] <= 1; open_row[ba] <= a; t_act[ba] <= $time; ap[ba] <= 0;
		end
		4'b0101, 4'b0100: begin // RD / WR
			if (!open[ba]) fail("RD/WR on closed bank");
			if ($time - t_act[ba] < 15) fail("tRCD");
			if (cmd == 4'b0101) begin
				v1 <= 1; q1 <= mem[{open_row[ba][7:0], ba, a[7:0]}];
			end else begin
				if (!dqm[0]) mem[{open_row[ba][7:0], ba, a[7:0]}][7:0]   = dq[7:0];
				if (!dqm[1]) mem[{open_row[ba][7:0], ba, a[7:0]}][15:8]  = dq[15:8];
				if (!dqm[2]) mem[{open_row[ba][7:0], ba, a[7:0]}][23:16] = dq[23:16];
				if (!dqm[3]) mem[{open_row[ba][7:0], ba, a[7:0]}][31:24] = dq[31:24];
			end
			if (open_row[ba] > 255) fail("row outside model");
			if (a[10]) begin   // auto precharge: closed after tWR/burst, then tRP
				open[ba] <= 0;
				t_pre_ok[ba] <= $time + (cmd == 4'b0100 ? 30 : 15) + 15;
				if ($time - t_act[ba] < 42 - 30) fail("tRAS");
			end
		end
		4'b0010: begin // PRE
			for (b = 0; b < 4; b = b + 1) if (a[10] || ba == b) begin open[b] <= 0; t_pre_ok[b] <= $time + 15; end
		end
		4'b0001: begin // REF
			for (b = 0; b < 4; b = b + 1) begin
				if (open[b]) fail("REF with a bank open");
				if ($time < t_pre_ok[b]) fail("REF before tRP");
				t_pre_ok[b] <= $time + 60;
			end
			refs = refs + 1;
		end
		4'b0000: begin moded <= 1; if (a[6:4] != 3'd2 || a[2:0] != 0) fail("mode not CL2/BL1"); end
		default: ;
		endcase
	end
endmodule
