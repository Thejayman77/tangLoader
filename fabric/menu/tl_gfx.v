// Graphics for the menu core, all from the SDRAM (tl_sdram): a background
// picture under the text and eight image slots over it (docs/THEMES.md,
// "Pictures in the menu core").
//
// An image in the SDRAM: its palette in row R (entry i at bytes 4i..4i+3 =
// R, G, B, unused; 256 entries), its line j in row R + 1 + j (byte x = pixel
// x, one byte per pixel, up to 1024 wide). One SDRAM row is 1024 bytes.
//
// Background: a 1024 x 600 image under the text. A text cell whose
// background color is 0 shows it; 8 shows it darkened (menu_top.v).
//
// Slots (0-7, lower numbers in front): each shows an image at a screen
// position, over the text. Its image lines 0..h-1 show on screen lines
// y..y+h-1; on each, 'words' words (4 pixels each) of the line are fetched
// and shown from x (a multiple of 4) for dw screen pixels, screen pixel p
// showing image pixel (p * step) >> 8 (step 256: one to one; 160: a 160-wide
// image over 256 pixels). With key0, color 0 is see-through. Slots must not
// share a 4-pixel group on a line, x/4 + words <= 256, and the words of the
// slots on one line (plus 256 for the background) must fit in a line (about
// 1300); the S3 keeps to that.
//
// Shell stream writes (rom_addr):
//   0x800000 + a     SDRAM byte a (palettes, whole 1024-wide lines)
//   0x700000 + k     image window: byte k of a picture's lines in order,
//                    k = 0 starting at line 0; each line 'stride' bytes;
//                    line j, byte i goes to row (base + 1 + j), byte i
//   0x200300..03     window base row [7:0], [12:8]; stride [7:0], [10:8] (1-1024)
//   0x200080..82     background: row [7:0], row [12:8], {loading, dim[1:0], on}
//   0x200200 + 16k + f   slot k: f 0-1 row R, 2-3 x, 4-5 y, 6 words - 1,
//                    7-8 dw, 9-10 h, 11-12 step, 13 {key0, on}: writing 13
//                    commits the slot's new settings
// The stream waits for each SDRAM byte (rom_ready); line fetches go first.
// Settings (background and slots) take effect at the next frame start; the
// palettes are fetched in the vertical blank (the background's at line 601,
// slot k's at line 602 + k).
//
// Timing: hc/vc in (the next pixel), bg_on2/bg_rgb2 and ov_on2/ov_rgb2 out
// three clocks later. Each line's background row and slot rows are fetched
// at the start of the line before, into the other half of two-line buffers.
//
// Copyright (C) 2026 JSJ Designs LLC. GPLv3.

module tl_gfx #(
	parameter integer V_TOT = 640  // lines per frame (menu_top.v)
) (
	input             clk,
	input             rst,
	input      [10:0] hc,
	input      [9:0]  vc,
	input             wr,
	input      [23:0] addr,
	input      [7:0]  data,
	output            ready,        // rom_ready for the shell stream
	output reg        bg_on2 = 0,   // a background pixel (on, active area)
	output reg [23:0] bg_rgb2 = 0,
	output reg [1:0]  dim = 0,      // this frame's darkening for color-8 cells
	output reg        ov_on2 = 0,   // a slot pixel (not see-through)
	output reg [23:0] ov_rgb2 = 0,
	// SDRAM pins
	output            sdram_clk,
	output            sdram_cke,
	output            sdram_cs_n,
	output            sdram_ras_n,
	output            sdram_cas_n,
	output            sdram_we_n,
	output     [10:0] sdram_addr,
	output     [1:0]  sdram_ba,
	output     [3:0]  sdram_dqm,
	inout      [31:0] sdram_dq
);
	localparam H_ACT = 1024, H_TOT = 1536, V_ACT = 600;
	localparam N = 8;
	integer k;

	// ---------------------------------------------------------------- background registers
	reg [12:0] bg_row_s = 0, bg_row_p = 0, bg_row = 0;   // written, committed, this frame's
	reg        bg_on_p = 0, bg_on = 0;
	reg [1:0]  dim_p = 0;
	// Loading backdrop never requests SDRAM. Normal artwork has priority.
	reg loading_p = 0, loading = 0;
	reg [4:0] shade1 = 0, shade2 = 0;
	always @(posedge clk)
		if (rst) begin bg_on_p <= 0; loading_p <= 0; end
		else if (wr && addr[23:2] == 22'h080020) case (addr[1:0])   // 0x200080..83
			2'd0: bg_row_s[7:0] <= data;
			2'd1: bg_row_s[12:8] <= data[4:0];
			2'd2: begin bg_row_p <= bg_row_s; bg_on_p <= data[0]; dim_p <= data[2:1]; loading_p <= data[3] && !data[0]; end
			default: ;
		endcase

	// ---------------------------------------------------------------- slot registers
	// s_: written; p_: committed (write 13); the rest: this frame's.
	// Packed vectors with explicit slices and per-slot write logic, NOT arrays
	// of registers: Gowin synthesized the array version wrong (slot settings
	// mixed up on the board while the source simulation passed; found by
	// Codex in a post-synthesis simulation, 2026-12-04).
	reg [13*N-1:0] s_row, p_row, sl_row;
	reg [11*N-1:0] s_x, p_x, sl_x;
	reg [10*N-1:0] s_y, p_y, sl_y;
	reg [8*N-1:0] s_wm1, p_wm1, sl_wm1;   // words - 1
	reg [11*N-1:0] s_dw, p_dw, sl_dw;
	reg [10*N-1:0] s_h, p_h, sl_h;
	reg [10*N-1:0] s_st, p_st, sl_st;
	reg [N-1:0] p_on = 0, sl_on = 0, p_key = 0, sl_key = 0;
	initial for (k = 0; k < N; k = k + 1) begin
		s_row[(k)*13 +: 13] = 0; p_row[(k)*13 +: 13] = 0; sl_row[(k)*13 +: 13] = 0; s_x[(k)*11 +: 11] = 0; p_x[(k)*11 +: 11] = 0; sl_x[(k)*11 +: 11] = 0;
		s_y[(k)*10 +: 10] = 0; p_y[(k)*10 +: 10] = 0; sl_y[(k)*10 +: 10] = 0; s_wm1[(k)*8 +: 8] = 0; p_wm1[(k)*8 +: 8] = 0; sl_wm1[(k)*8 +: 8] = 0;
		s_dw[(k)*11 +: 11] = 0; p_dw[(k)*11 +: 11] = 0; sl_dw[(k)*11 +: 11] = 0; s_h[(k)*10 +: 10] = 0; p_h[(k)*10 +: 10] = 0; sl_h[(k)*10 +: 10] = 0;
		s_st[(k)*10 +: 10] = 256; p_st[(k)*10 +: 10] = 256; sl_st[(k)*10 +: 10] = 256;
	end
	wire       slot_wr = wr && addr[23:8] == 16'h2002 && !addr[7];
	wire [2:0] wk = addr[6:4];
	genvar g;
	generate for (g=0; g<N; g=g+1) begin: slot_regs
	always @(posedge clk)
		if (rst) p_on[g] <= 0;
		else if (slot_wr && wk == g) case (addr[3:0])
			4'd0:  s_row[(g)*13+0 +: 8] <= data;
			4'd1:  s_row[(g)*13+8 +: 5] <= data[4:0];
			4'd2:  s_x[(g)*11+0 +: 8] <= data;
			4'd3:  s_x[(g)*11+8 +: 3] <= data[2:0];
			4'd4:  s_y[(g)*10+0 +: 8] <= data;
			4'd5:  s_y[(g)*10+8 +: 2] <= data[1:0];
			4'd6:  s_wm1[(g)*8 +: 8] <= data;
			4'd7:  s_dw[(g)*11+0 +: 8] <= data;
			4'd8:  s_dw[(g)*11+8 +: 3] <= data[2:0];
			4'd9:  s_h[(g)*10+0 +: 8] <= data;
			4'd10: s_h[(g)*10+8 +: 2] <= data[1:0];
			4'd11: s_st[(g)*10+0 +: 8] <= data;
			4'd12: s_st[(g)*10+8 +: 2] <= data[1:0];
			4'd13: begin
				p_row[(g)*13 +: 13] <= s_row[(g)*13 +: 13]; p_x[(g)*11 +: 11] <= s_x[(g)*11 +: 11]; p_y[(g)*10 +: 10] <= s_y[(g)*10 +: 10]; p_wm1[(g)*8 +: 8] <= s_wm1[(g)*8 +: 8];
				p_dw[(g)*11 +: 11] <= s_dw[(g)*11 +: 11]; p_h[(g)*10 +: 10] <= s_h[(g)*10 +: 10]; p_st[(g)*10 +: 10] <= s_st[(g)*10 +: 10];
				p_on[g] <= data[0]; p_key[g] <= data[1];
			end
			default: ;
		endcase

	end endgenerate

	// ---------------------------------------------------------------- image window
	reg [12:0] w_base = 0;
	reg [10:0] w_stride = 11'd1024;
	reg [9:0]  w_col = 0, w_line = 0;             // the next byte's place
	wire       win = wr && addr[23:20] == 4'h7;
	wire       raw = wr && addr[23];
	wire [9:0] wc = addr[19:0] == 0 ? 10'd0 : w_col;
	wire [9:0] wl = addr[19:0] == 0 ? 10'd0 : w_line;
	wire [12:0] wrow = w_base + 13'd1 + {3'b0, wl};
	wire [22:0] wa = raw ? addr[22:0] : {wrow, wc};
	wire       sd_wr_ack;
	always @(posedge clk) begin
		if (wr && addr[23:2] == 22'h0800C0) case (addr[1:0])   // 0x200300..03
			2'd0: w_base[7:0] <= data;
			2'd1: w_base[12:8] <= data[4:0];
			2'd2: w_stride[7:0] <= data;
			2'd3: w_stride[10:8] <= data[2:0];
		endcase
		if (win && sd_wr_ack) begin
			if ({1'b0, wc} == w_stride - 11'd1) begin w_col <= 0; w_line <= wl + 10'd1; end
			else begin w_col <= wc + 10'd1; w_line <= wl; end
		end
	end

	// ---------------------------------------------------------------- SDRAM
	reg         rd_req = 0;
	reg  [12:0] rd_row = 0;
	reg  [8:0]  rd_len = 0;
	wire        sd_rd_ack, sd_rd_valid, sd_rd_done, init_done;
	wire [7:0]  rd_col;
	wire [31:0] rd_data;
	assign ready = !(raw || win) || sd_wr_ack;
	tl_sdram #(.CLK_HZ(57_600_000), .RD_WORDS(256), .RD_NEG(1), .VAR_LEN(1)) sdram (
		.clk(clk), .rst(rst), .init_done(init_done),
		.wr_req((raw || win) && !rd_req), .wr_addr(wa[22:2]), .wr_data({4{data}}), .wr_be(4'b0001 << wa[1:0]),
		.wr_ack(sd_wr_ack),
		.rd_req(rd_req), .rd_row(rd_row), .rd_len(rd_len), .rd_ack(sd_rd_ack), .rd_valid(sd_rd_valid), .rd_col(rd_col),
		.rd_data(rd_data), .rd_done(sd_rd_done),
		.sa_req(1'b0), .sa_we(1'b0), .sa_ref(1'b0), .sa_addr(21'd0), .sa_wdata(32'd0), .sa_be(4'd0), .sa_err(),
		.sdram_clk(sdram_clk), .sdram_cke(sdram_cke), .sdram_cs_n(sdram_cs_n), .sdram_ras_n(sdram_ras_n),
		.sdram_cas_n(sdram_cas_n), .sdram_we_n(sdram_we_n), .sdram_addr(sdram_addr), .sdram_ba(sdram_ba),
		.sdram_dqm(sdram_dqm), .sdram_dq(sdram_dq)
	);

	// ---------------------------------------------------------------- fetches
	// at the start of each line: the next line's background row, then each
	// slot's row on it, one after another; in the blank, the palettes
	localparam D_BG = 2'd0, D_SLOT = 2'd1, D_BGPAL = 2'd2, D_PAL = 2'd3;
	reg [1:0]  rd_dst = 0;                       // where the words go
	reg [2:0]  rd_k = 0;                         // the slot
	reg [7:0]  rd_off = 0;                       // its first word in the line buffer
	reg        rd_half = 0;
	reg        busy = 0;                         // a read asked for, not yet done
	reg [3:0]  fk = 4'd9;                        // next candidate: 0 background, 1-8 slot fk-1, 9 none
	reg [9:0]  fl = 0;                           // the line being fetched for
	wire [9:0] nl = vc == V_TOT - 1 ? 10'd0 : vc + 1'd1;
	wire [2:0] pk = vc[2:0] - 3'd2;
	wire [2:0] ck = fk[2:0] - 3'd1;               // fk 1-8 -> slot 0-7
	wire [9:0] cdy = fl - sl_y[(ck)*10 +: 10];
	always @(posedge clk) begin
		if (sd_rd_ack) rd_req <= 0;
		if (sd_rd_done) busy <= 0;
		if (rst) begin
			rd_req <= 0; busy <= 0; fk <= 4'd9; bg_on <= 0; loading <= 0; sl_on <= 0;
		end else if (hc == 0) begin
			if (vc == V_ACT) begin   // the frame's settings
				bg_row <= bg_row_p; bg_on <= bg_on_p; dim <= dim_p; loading <= loading_p;
				for (k = 0; k < N; k = k + 1) begin
					sl_row[(k)*13 +: 13] <= p_row[(k)*13 +: 13]; sl_x[(k)*11 +: 11] <= p_x[(k)*11 +: 11]; sl_y[(k)*10 +: 10] <= p_y[(k)*10 +: 10]; sl_wm1[(k)*8 +: 8] <= p_wm1[(k)*8 +: 8];
					sl_dw[(k)*11 +: 11] <= p_dw[(k)*11 +: 11]; sl_h[(k)*10 +: 10] <= p_h[(k)*10 +: 10]; sl_st[(k)*10 +: 10] <= p_st[(k)*10 +: 10];
				end
				sl_on <= p_on; sl_key <= p_key;
				fk <= 4'd9;
			end else if (vc == V_ACT + 1) begin
				if (bg_on && init_done) begin rd_req <= 1; busy <= 1; rd_row <= bg_row; rd_len <= 9'd256; rd_dst <= D_BGPAL; end
			end else if (vc >= V_ACT + 2 && vc < V_ACT + 2 + N) begin
				if (sl_on[vc[2:0] - 3'd2] && init_done) begin   // V_ACT + 2 = 602: slot (vc - 602) = vc[2:0] - 2
					rd_req <= 1; busy <= 1; rd_row <= sl_row[pk*13 +: 13]; rd_len <= 9'd256; rd_dst <= D_PAL;
					rd_k <= vc[2:0] - 3'd2;
				end
			end else if (nl < V_ACT && init_done) begin
				fk <= 0; fl <= nl;
			end
		end else if (fk != 4'd9 && !busy && !rd_req) begin
			fk <= fk + 1'd1;
			if (fk == 0) begin
				if (bg_on) begin
					rd_req <= 1; busy <= 1; rd_row <= bg_row + 13'd1 + {3'b0, fl}; rd_len <= 9'd256;
					rd_dst <= D_BG; rd_half <= fl[0];
				end
			end else if (sl_on[ck] && cdy < sl_h[(ck)*10 +: 10]) begin
				rd_req <= 1; busy <= 1; rd_row <= sl_row[(ck)*13 +: 13] + 13'd1 + {3'b0, cdy}; rd_len <= {1'b0, sl_wm1[(ck)*8 +: 8]} + 9'd1;
				rd_dst <= D_SLOT; rd_k <= ck; rd_off <= sl_x[(ck)*11+2 +: 8]; rd_half <= fl[0];
			end
		end
	end

	// line buffers (block RAM), palettes: the background's (distributed), the slots' (block RAM)
	reg [31:0] bbuf [0:511];
	reg [31:0] obuf [0:511];
	(* syn_ramstyle = "distributed_ram" *) reg [23:0] bpal [0:255];
	reg [23:0] opal [0:2047];
	wire [23:0] rd_rgb = {rd_data[7:0], rd_data[15:8], rd_data[23:16]};   // bytes R, G, B
	always @(posedge clk)
		if (sd_rd_valid) case (rd_dst)
			D_BG:    bbuf[{rd_half, rd_col}] <= rd_data;
			D_SLOT:  obuf[{rd_half, rd_off + rd_col}] <= rd_data;
			D_BGPAL: bpal[rd_col] <= rd_rgb;
			default: opal[{rd_k, rd_col}] <= rd_rgb;
		endcase

	// ---------------------------------------------------------------- background pixels
	reg [31:0] bw1 = 0;
	reg [1:0]  bb1 = 0;
	reg        bi1 = 0, bi2 = 0;
	reg [7:0]  bx2 = 0;
	always @(posedge clk) begin
		bw1 <= bbuf[{vc[0], hc[9:2]}];   // 1: the line buffer word
		bb1 <= hc[1:0];
		bi1 <= (bg_on || loading) && hc < H_ACT && vc < V_ACT;
		shade1 <= ~vc[9:5];
		shade2 <= shade1;
		bx2 <= bw1 >> {bb1, 3'b000};      // 2: the pixel's byte
		bi2 <= bi1;
		bg_rgb2 <= loading ? {5'd0, shade2[4:2], 4'd1, shade2[4:1], 3'd1, shade2} : bpal[bx2];             // 3: its color
		bg_on2  <= bi2;
	end

	// ---------------------------------------------------------------- slot pixels
	// six stages, so they start three pixels ahead of hc: 1 which slots and
	// their image columns, 2 line buffer addresses, 3 the front slot, 4 line
	// buffer, 5 byte (see-through?), 6 palette
	wire        wrap = hc >= H_TOT - 3;
	wire [10:0] ox = wrap ? hc + 11'd3 - H_TOT : hc + 11'd3;
	wire [9:0]  oy = wrap ? nl : vc;
	reg  [N-1:0] i1 = 0, i2 = 0;
	reg  [19:0] acc [0:N-1];
	reg  [10:0] la2 [0:N-1];
	reg         h1 = 0, h2 = 0, h3 = 0, o3 = 0, o4 = 0, o5 = 0;
	reg  [2:0]  s3 = 0, s4 = 0, s5 = 0;
	reg  [10:0] la3 = 0;
	reg  [31:0] q4 = 0;
	reg  [1:0]  b4 = 0;
	reg  [7:0]  x5 = 0;
	initial for (k = 0; k < N; k = k + 1) begin acc[k] = 0; la2[k] = 0; end
	reg [11:0] dx;
	reg [9:0]  dy;
	wire [7:0] px4 = q4 >> {b4, 3'b000};
	always @(posedge clk) begin
		for (k = 0; k < N; k = k + 1) begin
			// 1
			dx = {1'b0, ox} - {1'b0, sl_x[(k)*11 +: 11]};
			dy = oy - sl_y[(k)*10 +: 10];
			i1[k]  <= sl_on[k] && ox < H_ACT && oy < V_ACT && !dx[11] && dx[10:0] < sl_dw[(k)*11 +: 11] && dy < sl_h[(k)*10 +: 10];
			acc[k] <= ox == sl_x[(k)*11 +: 11] ? 20'd0 : acc[k] + {10'd0, sl_st[(k)*10 +: 10]};
			// 2
			la2[k] <= sl_x[(k)*11 +: 11] + {1'b0, acc[k][17:8]};
		end
		h1 <= oy[0];
		i2 <= i1; h2 <= h1;
		// 3: the front slot (the lowest number)
		o3 <= |i2; h3 <= h2;
		s3 <= i2[0] ? 3'd0 : i2[1] ? 3'd1 : i2[2] ? 3'd2 : i2[3] ? 3'd3 : i2[4] ? 3'd4 : i2[5] ? 3'd5 : i2[6] ? 3'd6 : 3'd7;
		la3 <= i2[0] ? la2[0] : i2[1] ? la2[1] : i2[2] ? la2[2] : i2[3] ? la2[3] :
		       i2[4] ? la2[4] : i2[5] ? la2[5] : i2[6] ? la2[6] : la2[7];
		// 4
		q4 <= obuf[{h3, la3[9:2]}];
		b4 <= la3[1:0]; s4 <= s3; o4 <= o3;
		// 5
		x5 <= px4;
		o5 <= o4 && !(sl_key[s4] && px4 == 8'd0);   // key0: color 0 is see-through
		s5 <= s4;
		// 6
		ov_rgb2 <= opal[{s5, x5}];
		ov_on2  <= o5;
	end
endmodule
