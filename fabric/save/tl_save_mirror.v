// tl_save_mirror: a copy of a game's battery-backed save RAM that the MCU can
// read at any time without stopping the core (docs/SAVES.md).
//
// The core feeds every write to its save RAM (clk, its own clock) here as well
// as to wherever the RAM really lives (NES: SDRAM). Restores from the card
// (the MCU's stream at load time) go through the same port with count = 0, so
// they do not look like the game writing.
//
// Registers (shell core register port, shell clock):
//   0x8000 + n   save RAM byte n (read-only), n < 2^AW
//   0xA00        size in KB (2^AW / 1024; 0 for a save under 1 KB)
//   0xA03/0xA04  size in bytes (2^AW), low/high byte: an arcade core's
//                64-byte EAROM reads 0 at 0xA00, 64 here (tangCade
//                digdug/docs/DESIGN.md "EAROM"). Firmware that knows only
//                0xA00 sees no save for it.
//   0xA01/0xA02  game-write counter, low/high byte (Gray code; the MCU only
//                compares it for change). Read 0xA01 first: it latches 0xA02.
//
// Copyright (C) 2026 JSJ Designs LLC. GPLv3.

module tl_save_mirror #(
	parameter AW = 13,                 // 8 KB
	parameter [7:0] FILL = 8'h00       // the contents before any write (a blank EAROM is 0xFF)
) (
	// core side
	input              clk,
	input              we,
	input              count,          // a game write (not a restore)
	input  [AW-1:0]    wa,
	input  [7:0]       wd,
	// register side
	input              rclk,
	input              creg_req,
	input  [15:0]      creg_addr,
	output reg         creg_ack = 0,
	output reg [7:0]   creg_rdata = 0
);
	reg [7:0] mem [0:(1 << AW) - 1];
	generate if (FILL != 8'h00) begin : fill
		integer i;
		initial for (i = 0; i < (1 << AW); i = i + 1) mem[i] = FILL;
	end endgenerate
	always @(posedge clk) if (we) mem[wa] <= wd;

	reg [15:0] wcnt = 0, wgray = 0;
	always @(posedge clk) begin
		if (we && count) wcnt <= wcnt + 1'd1;
		wgray <= wcnt ^ (wcnt >> 1);
	end
	reg [15:0] g_s0 = 0, g_s1 = 0;
	reg [7:0]  g_hi = 0;
	always @(posedge rclk) begin g_s0 <= wgray; g_s1 <= g_s0; end

	wire in_mem = creg_addr[15] && creg_addr[14:0] < (1 << AW);
	wire in_reg = creg_addr[15:8] == 8'h0A;
	reg  [7:0] rd = 0;
	reg        r1 = 0, m1 = 0;
	reg  [7:0] reg_q = 0;
	always @(posedge rclk) begin
		rd <= mem[creg_addr[AW-1:0]];
		creg_ack <= 0;
		r1 <= creg_req && (in_mem || in_reg);
		m1 <= in_mem;
		if (creg_req && in_reg)
			case (creg_addr[7:0])
			8'h00: reg_q <= (1 << AW) / 1024;
			8'h01: begin reg_q <= g_s1[7:0]; g_hi <= g_s1[15:8]; end
			8'h02: reg_q <= g_hi;
			8'h03: reg_q <= (1 << AW) & 8'hFF;
			8'h04: reg_q <= ((1 << AW) >> 8) & 8'hFF;
			default: reg_q <= 8'h00;
			endcase
		if (r1) begin creg_ack <= 1; creg_rdata <= m1 ? rd : reg_q; end
	end
endmodule
