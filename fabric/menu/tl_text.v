// The menu core's text: a grid of cells in one of two sizes, and up to NR
// text regions over it, each in its own size (docs/THEMES.md "Text sizes").
//
// Cell memory: 64 rows x 128 cells, a character and an attribute each
// (shell stream 0x0000-0x3FFF: addr = (row * 128 + col) * 2 + {0 char, 1 attr}).
// Grid: 8x16 tangLoader Console font, fine = 1: 1x, 128 x 37 cells from y 4; fine = 0: 2x,
// 64 x 18 cells from y 12. Rows the grid leaves unused hold the regions' text.
//
// Regions (shell stream 0x200100 + 16k + f, k 0-7):
//   f 0-1 x0 [7:0], [10:8]; 2-3 x1; 4-5 y0 [7:0], [9:8]; 6-7 y1: the pixels
//   x0..x1-1, y0..y1-1; 8 size: 0 8x16, 1 12x24, 2 16x32
//   (8x16 at 2x), 3 24x48 (12x24 at 2x); 9 its first cell row (0-63); 10 its first
//   cell column (0-127); 11 {on}.
// The lowest-numbered region wins where regions overlap; outside them, the
// grid. Settings take effect at once (the S3 writes them with the cells).
// The 12x24 font has codes 0-127 (code & 127 above).
//
// Timing: hc/vc the pixel; in2/bit2/at2 two clocks later (as the grid has
// always been). Each region counts its cell and the pixel within it two
// pixels ahead (hc2, aligned with hc by rst), so the front region is
// registered by the pixel's own clock: no division, and the grid's address
// path only gains a 2:1 choice. Packed vectors and per-region write logic,
// not register arrays: Gowin synthesized tl_gfx's arrays wrong (2026-12-04).
//
// Copyright (C) 2026 JSJ Designs LLC. GPLv3. Fonts: tangLoader Console,
// derived from Terminus 4.49.1 under OFL-1.1; see fabric/osd/terminus/.

module tl_text #(
	parameter H_TOT = 1536,
	parameter V_TOT = 640,
	parameter H_ACT = 1024
) (
	input             clk,
	input             rst,
	input      [10:0] hc,
	input      [9:0]  vc,
	input             fine,
	input             wr,
	input      [23:0] addr,
	input      [7:0]  data,
	output reg        in2 = 0,     // a text pixel (grid area or a region)
	output            bit2,        // its font bit
	output reg [7:0]  at2 = 0      // its cell's attribute
);
	localparam NR = 8;

	// ---------------------------------------------------------------- memories
	reg [7:0]  chr_mem [0:8191];
	reg [7:0]  att_mem [0:8191];
	reg [7:0]  font    [0:4095];
	reg [11:0] font12  [0:4095];   // codes 0-127, 32 lines each (24 used)
	// No controller or card is required for the first frame.
`ifdef MENU_CHARS_HEX
	initial $readmemh(`MENU_CHARS_HEX, chr_mem);
	initial $readmemh(`MENU_ATTRS_HEX, att_mem);
`endif
	initial $readmemh(`MENU_FONT_HEX, font);
	initial $readmemh(`MENU_FONT12_HEX, font12);
	always @(posedge clk)
		if (wr && addr[23:14] == 0) begin
			if (addr[0]) att_mem[addr[13:1]] <= data;
			else         chr_mem[addr[13:1]] <= data;
		end

	// ---------------------------------------------------------------- regions
	reg [10:0] hc2 = 2;
	reg [9:0]  vc2 = 0;
	always @(posedge clk)
		if (rst) begin hc2 <= 2; vc2 <= 0; end
		else if (hc2 == H_TOT - 1) begin
			hc2 <= 0;
			vc2 <= vc2 == V_TOT - 1 ? 10'd0 : vc2 + 1'd1;
		end else hc2 <= hc2 + 1'd1;
	reg [11*NR-1:0] r_x0 = 0, r_x1 = 0;
	reg [10*NR-1:0] r_y0 = 0, r_y1 = 0;
	reg [2*NR-1:0]  r_size = 0;
	reg [6*NR-1:0]  r_row = 0;
	reg [7*NR-1:0]  r_col = 0;
	reg [NR-1:0]    r_on = 0;
	reg [5*NR-1:0]  q_px = 0;    // the pixel across its cell
	reg [7*NR-1:0]  q_col = 0;
	reg [6*NR-1:0]  q_py = 0;    // the line down its cell
	reg [6*NR-1:0]  q_row = 0;
	reg [NR-1:0]    q_in = 0;
	wire rg_wr = wr && addr[23:7] == 17'h04002;   // 0x200100..0x20017F
	genvar g;
	generate for (g = 0; g < NR; g = g + 1) begin: rg
		always @(posedge clk)
			if (rst) r_on[g] <= 0;
			else if (rg_wr && addr[6:4] == g) case (addr[3:0])
				4'd0:  r_x0[g*11 +: 8]   <= data;
				4'd1:  r_x0[g*11+8 +: 3] <= data[2:0];
				4'd2:  r_x1[g*11 +: 8]   <= data;
				4'd3:  r_x1[g*11+8 +: 3] <= data[2:0];
				4'd4:  r_y0[g*10 +: 8]   <= data;
				4'd5:  r_y0[g*10+8 +: 2] <= data[1:0];
				4'd6:  r_y1[g*10 +: 8]   <= data;
				4'd7:  r_y1[g*10+8 +: 2] <= data[1:0];
				4'd8:  r_size[g*2 +: 2]  <= data[1:0];
				4'd9:  r_row[g*6 +: 6]   <= data[5:0];
				4'd10: r_col[g*7 +: 7]   <= data[6:0];
				4'd11: r_on[g]           <= data[0];
				default: ;
			endcase
		// the cell's width and height - 1, in pixels
		wire [4:0] cwm1 = r_size[g*2+1] ? (r_size[g*2] ? 5'd23 : 5'd15) : (r_size[g*2] ? 5'd11 : 5'd7);
		wire [5:0] chm1 = r_size[g*2+1] ? (r_size[g*2] ? 6'd47 : 6'd31) : (r_size[g*2] ? 6'd23 : 6'd15);
		always @(posedge clk) begin
			if (hc2 == r_x0[g*11 +: 11]) begin q_px[g*5 +: 5] <= 0; q_col[g*7 +: 7] <= r_col[g*7 +: 7]; end
			else if (q_px[g*5 +: 5] == cwm1) begin q_px[g*5 +: 5] <= 0; q_col[g*7 +: 7] <= q_col[g*7 +: 7] + 1'd1; end
			else q_px[g*5 +: 5] <= q_px[g*5 +: 5] + 1'd1;
			if (hc2 == 0) begin
				if (vc2 == r_y0[g*10 +: 10]) begin q_py[g*6 +: 6] <= 0; q_row[g*6 +: 6] <= r_row[g*6 +: 6]; end
				else if (q_py[g*6 +: 6] == chm1) begin q_py[g*6 +: 6] <= 0; q_row[g*6 +: 6] <= q_row[g*6 +: 6] + 1'd1; end
				else q_py[g*6 +: 6] <= q_py[g*6 +: 6] + 1'd1;
			end
			q_in[g] <= r_on[g] && hc2 >= r_x0[g*11 +: 11] && hc2 < r_x1[g*11 +: 11] &&
			           vc2 >= r_y0[g*10 +: 10] && vc2 < r_y1[g*10 +: 10];
		end
	end endgenerate
	// the front region at pixel hc (2x: font line and column halved)
	reg       rs_on = 0, rs_f12 = 0;
	reg [5:0] rs_row = 0;
	reg [6:0] rs_col = 0;
	reg [4:0] rs_fy = 0;
	reg [3:0] rs_fx = 0;
	integer ri;
	always @(posedge clk) begin
		rs_on <= |q_in;
		for (ri = NR - 1; ri >= 0; ri = ri - 1)   // the last match (the lowest number) wins
			if (q_in[ri]) begin
				rs_row <= q_row[ri*6 +: 6];
				rs_col <= q_col[ri*7 +: 7];
				rs_fy  <= r_size[ri*2+1] ? q_py[ri*6+1 +: 5] : q_py[ri*6 +: 5];
				rs_fx  <= r_size[ri*2+1] ? q_px[ri*5+1 +: 4] : q_px[ri*5 +: 4];
				rs_f12 <= r_size[ri*2];
			end
	end

	// ---------------------------------------------------------------- pipeline
	// stage 0: cell address; 1: char/attr; 2: font line (out: in2, bit2, at2)
	wire [9:0] y0   = fine ? 10'd4 : 10'd12;
	wire [9:0] ty   = vc - y0;
	wire       t_in = rs_on || (hc < H_ACT && vc >= y0 && ty < (fine ? 10'd592 : 10'd576));
	wire [6:0] col  = rs_on ? rs_col : fine ? hc[9:3] : {1'b0, hc[9:4]};
	wire [5:0] row  = rs_on ? rs_row : fine ? ty[9:4] : {1'b0, ty[9:5]};
	wire [4:0] fy   = rs_on ? rs_fy : {1'b0, fine ? ty[3:0] : ty[4:1]};
	wire [3:0] fx   = rs_on ? rs_fx : {1'b0, fine ? hc[2:0] : hc[3:1]};

	reg [7:0]  ch1 = 0, at1 = 0, fb2 = 0;
	reg [11:0] fc2 = 0;
	reg [4:0]  fy1 = 0;
	reg [3:0]  fx1 = 0, fx2 = 0;
	reg        f12_1 = 0, f12_2 = 0, in1 = 0;
	always @(posedge clk) begin
		ch1 <= chr_mem[{row, col}];
		at1 <= att_mem[{row, col}];
		fy1 <= fy; fx1 <= fx; f12_1 <= rs_on && rs_f12; in1 <= t_in;
		fb2 <= font[{ch1, fy1[3:0]}];
		fc2 <= font12[{ch1[6:0], fy1}];
		at2 <= at1; fx2 <= fx1; f12_2 <= f12_1; in2 <= in1;
	end
	assign bit2 = f12_2 ? fc2[4'd11 - fx2] : fb2[3'd7 - fx2[2:0]];
endmodule
