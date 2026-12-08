// tl_coreopt: a core's own in-game menu options (docs/CORE_PROTOCOL.md,
// "Core options"), on the shell's core register port (shell clock).
//
//   0xE00-0xEBF  descriptor, read-only text: "TO1\n" (or "TO2\n": up to 16
//                values, and "~Label=..." lines are per-game options) then
//                one line per option, "Label=Value0,Value1[,...]\n". DESC is a Verilog
//                string, right-justified in 192 bytes, so the unused bytes
//                come first as NULs; the S3 skips leading NULs.
//   0xEC0+i      option i: the index of its value (rw, 0..15). Power-up
//                value from DEFAULTS; a core reset does not change it.
//   other 0xECx-0xEFF read 0.
//
// opt[4*i +: 4] is option i's value, for the core (same clock: synchronise
// it if the machine runs on another).
//
// Copyright (C) 2026 JSJ Designs LLC. GPLv3.

module tl_coreopt #(
	parameter integer     NOPT = 0,                 // options in DESC (at most 16)
	parameter [8*192-1:0] DESC = "TO1\n",
	parameter [63:0]      DEFAULTS = 64'h0          // option i's power-up value in [4*i +: 4]
) (
	input             clk,
	input             creg_req,
	input             creg_we,
	input      [15:0] creg_addr,
	input      [7:0]  creg_wdata,
	output reg        creg_ack = 0,
	output reg [7:0]  creg_rdata = 0,
	output     [63:0] opt
);
	reg [63:0] val = DEFAULTS;
	assign opt = val;
	wire       mine = creg_addr[15:8] == 8'h0E;
	wire [7:0] a = creg_addr[7:0];
	always @(posedge clk) begin
		creg_ack <= 0;
		if (creg_req && mine) begin
			creg_ack <= 1;
			if (a < 8'hC0)
				creg_rdata <= DESC[(191 - a) * 8 +: 8];
			else if (a[7:4] == 4'hC && a[3:0] < NOPT) begin
				creg_rdata <= {4'd0, val[a[3:0] * 4 +: 4]};
				if (creg_we) val[a[3:0] * 4 +: 4] <= creg_wdata[3:0];
			end else
				creg_rdata <= 8'h00;
		end
	end
endmodule
