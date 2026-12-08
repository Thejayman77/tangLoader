// tl_osd: the in-game menu window, shared by every core (docs/OSD.md).
//
// A COLS x ROWS text window (8x16 font drawn 2x: 16x32 pixel cells),
// centred at X0/Y0 on the core's video output. The MCU writes the text through
// the shell's byte stream at core stream addresses 0x800000 + (row * COLS +
// col) * 2 + {0: char, 1: attr}; the core routes stream bytes with addr[23]
// set here (wr/waddr/wdata, shell clock). attr = {bg[3:0], fg[3:0]}, VGA palette.
//
// Video side (pclk): x/y are the core's output pixel counters at stage 0;
// color is valid two pclk later (stage 2) as BGR5 with [15] = opaque, which
// is the contract of tangLoaderNES nes_video's overlay input. Outside the
// window color[15] is 0 (the core shows its own picture, e.g. dimmed).
//
// Registers (shell core register port): 0x900 = OSD version (3), read-only, so
// the MCU knows this core has an in-game menu. 0x901 (v2, read/write): [3:0]
// strip: when not 0, only the first N text rows are shown, as a strip ending
// at line YB (the save-state slot screen, so the preview above shows);
// [6] (v3) blank: opaque black outside the window, hiding the core's picture
// (an empty save-state slot); [7] the core's picture is not dimmed (output nodim).
//
// Copyright (C) 2026 JSJ Designs LLC. GPLv3. Font data: tangLoader Console,
// derived from Terminus under OFL-1.1; see fabric/osd/terminus/README.txt.

module tl_osd #(
	parameter COLS = 32,               // power of two
	parameter ROWS = 14,
	parameter X0 = 256,                // window top-left on the core's screen
	parameter Y0 = 76,
	parameter YB = 584,                // strip mode: the strip ends here
	parameter YS = 2,                  // vertical scale: 2 = 32-line cells (default),
	                                   // 1 = 16-line cells (window 224 lines: DOSPGA's 400-line modes)
	parameter XS = 2                   // horizontal scale: 2 = 16-pixel cells (default),
	                                   // 1 = 8-pixel cells (window 256 wide: DOSPGA's 640-wide modes)
) (
	// write side (shell clock)
	input             wclk,
	input             wr,
	input      [9:0]  waddr,           // (row * COLS + col) * 2 + byte
	input      [7:0]  wdata,
	input             creg_req,
	input             creg_we,
	input      [15:0] creg_addr,
	input      [7:0]  creg_wdata,
	output reg        creg_ack = 0,
	output reg [7:0]  creg_rdata = 0,
	// video side
	input             pclk,
	input      [10:0] x,
	input      [9:0]  y,
	output     [15:0] color,
	output reg        nodim = 0        // pclk: register 0x901 [7]
);
	localparam CB = $clog2(COLS);
	// cell memory: char and attr in separate RAMs (one dual-clock port each)
	reg [7:0] chr_mem [0:511];
	reg [7:0] att_mem [0:511];
	reg [7:0] font    [0:4095];
	initial $readmemh(`TL_FONT_HEX, font);
	always @(posedge wclk)
		if (wr) begin
			if (waddr[0]) att_mem[waddr[9:1]] <= wdata;
			else          chr_mem[waddr[9:1]] <= wdata;
		end
	reg [7:0] mode = 0;                // 0x901
	always @(posedge wclk) begin
		creg_ack <= 0;
		if (creg_req && creg_addr[15:8] == 8'h09) begin
			creg_ack <= 1;
			if (creg_we && creg_addr[7:0] == 8'h01) mode <= creg_wdata;
			creg_rdata <= creg_addr[7:0] == 8'h00 ? 8'h03 : creg_addr[7:0] == 8'h01 ? mode : 8'h00;
		end
	end
	// pclk copies (they change rarely; a torn frame is harmless)
	reg [7:0] mode_s0 = 0, mode_p = 0;
	always @(posedge pclk) begin mode_s0 <= mode; mode_p <= mode_s0; nodim <= mode_p[7]; end
	wire [3:0]  strip = mode_p[3:0];
	localparam CH = 16 * YS;           // cell height in lines
	wire [9:0]  ytop = strip == 0 ? Y0[9:0] : YB[9:0] - strip * CH;
	wire [9:0]  ybot = strip == 0 ? Y0[9:0] + ROWS * CH : YB[9:0];

	// stage 0: window position
	wire [10:0] rx = x - X0;
	wire [9:0]  ry = y - ytop;
	wire        in0 = x >= X0 && x < X0 + COLS * 8 * XS && y >= ytop && y < ybot;
	wire [3:0]  crow = YS == 2 ? ry[8:5] : ry[7:4];
	wire [3:0]  fy0  = YS == 2 ? ry[4:1] : ry[3:0];  // font line
	wire [CB-1:0] ccol = XS == 2 ? rx[CB+3:4] : rx[CB+2:3];
	wire [2:0]  fx0  = XS == 2 ? rx[3:1] : rx[2:0];   // font column
	wire [8:0]  cidx = {crow, ccol};                  // row * COLS + col (COLS = 32: 4 + 5 bits)
	// stage 1: char/attr; stage 2: font byte
	reg  [7:0]  ch1, at1, at2, fb2;
	reg  [3:0]  fy1;
	reg  [2:0]  fx1, fx2;
	reg         in1, in2;
	always @(posedge pclk) begin
		ch1 <= chr_mem[cidx];
		at1 <= att_mem[cidx];
		fy1 <= fy0; fx1 <= fx0; in1 <= in0;
		fb2 <= font[{ch1, fy1}];
		at2 <= at1; fx2 <= fx1; in2 <= in1;
	end
	function [14:0] pal(input [3:0] i);     // VGA palette as BGR5
		case (i)
		4'h0: pal = 15'h0000; 4'h1: pal = 15'h5400; 4'h2: pal = 15'h02A0; 4'h3: pal = 15'h56A0;
		4'h4: pal = 15'h0015; 4'h5: pal = 15'h5415; 4'h6: pal = 15'h0155; 4'h7: pal = 15'h56B5;
		4'h8: pal = 15'h294A; 4'h9: pal = 15'h7D4A; 4'hA: pal = 15'h2BEA; 4'hB: pal = 15'h7FEA;
		4'hC: pal = 15'h295F; 4'hD: pal = 15'h7D5F; 4'hE: pal = 15'h2BFF; default: pal = 15'h7FFF;
		endcase
	endfunction
	wire bit_on = fb2[3'd7 - fx2];
	assign color = in2 ? {1'b1, pal(bit_on ? at2[3:0] : at2[7:4])} : {mode_p[6], 15'h0000};
endmodule
