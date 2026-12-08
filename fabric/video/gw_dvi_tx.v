// Open DVI (HDMI-compatible) transmitter for Gowin GW2A/GW2AR.
//
// Three TMDS-encoded colour channels plus the clock channel, each
// serialised 10:1 by an OSER10 (DDR, so the serial clock is 5x the pixel
// clock) and driven out through a true-LVDS buffer. Plain DVI: no HDMI
// data islands, so no audio over HDMI. Every HDMI sink accepts DVI.
//
// Written from the DVI 1.0 spec, section 3.2 (TMDS encoding algorithm).
//
// Copyright (C) 2026 JSJ Designs LLC. GPLv3.
// Copied unchanged from JSJ-DOSPGA-1.0 gowin/rtl/gw_dvi_tx.v (board-proven there,
// and in tangLoaderNES jsj/rtl).

// ---------------------------------------------------------------------------
// One TMDS channel encoder, 8b -> 10b, 1 pixel clock latency.
// ctrl = {C1, C0}; on channel 0 (blue) that's {vsync, hsync}.
// ---------------------------------------------------------------------------
module tmds_encoder (
	input            clk,
	input            rst,
	input            de,
	input      [1:0] ctrl,
	input      [7:0] d,
	output reg [9:0] q
);
	function [3:0] ones8(input [7:0] x);
		integer k;
		begin
			ones8 = 0;
			for (k = 0; k < 8; k = k + 1) ones8 = ones8 + x[k];
		end
	endfunction

	// stage 1: transition-minimise with XOR or XNOR
	wire [3:0] n1_d    = ones8(d);
	wire       use_xnor = (n1_d > 4'd4) || (n1_d == 4'd4 && !d[0]);
	wire [8:0] qm;
	assign qm[0] = d[0];
	genvar i;
	generate for (i = 1; i < 8; i = i + 1) begin : xm
		assign qm[i] = use_xnor ? ~(qm[i-1] ^ d[i]) : (qm[i-1] ^ d[i]);
	end endgenerate
	assign qm[8] = ~use_xnor;

	// stage 2: DC balance. disp = (#1s - #0s) of qm[7:0], range -8..+8.
	wire [3:0]        n1_qm = ones8(qm[7:0]);
	wire signed [5:0] disp  = $signed({1'b0, n1_qm, 1'b0}) - 6'sd8;
	reg  signed [5:0] cnt;	// running disparity

	always @(posedge clk)
		if (rst) begin
			cnt <= 0;
			q   <= 10'b1101010100;
		end else if (!de) begin
			cnt <= 0;
			case (ctrl)
				2'b00: q <= 10'b1101010100;
				2'b01: q <= 10'b0010101011;
				2'b10: q <= 10'b0101010100;
				2'b11: q <= 10'b1010101011;
			endcase
		end else if (cnt == 0 || disp == 0) begin
			q   <= {~qm[8], qm[8], qm[8] ? qm[7:0] : ~qm[7:0]};
			cnt <= qm[8] ? cnt + disp : cnt - disp;
		end else if ((cnt > 0 && disp > 0) || (cnt < 0 && disp < 0)) begin
			q   <= {1'b1, qm[8], ~qm[7:0]};
			cnt <= cnt - disp + (qm[8] ? 6'sd2 : 6'sd0);
		end else begin
			q   <= {1'b0, qm[8], qm[7:0]};
			cnt <= cnt + disp - (qm[8] ? 6'sd0 : 6'sd2);
		end
endmodule

// ---------------------------------------------------------------------------
// DVI transmitter. Inputs are sampled on pclk; sclk must be 5x pclk and
// phase-aligned with it (pclk = CLKDIV /5 of sclk).
// ---------------------------------------------------------------------------
module gw_dvi_tx (
	input        pclk,
	input        sclk,
	input        rst,		// synchronous to pclk, active high
	input        de,
	input        hs,
	input        vs,
	input  [7:0] r,
	input  [7:0] g,
	input  [7:0] b,
	output       tmds_clk_p,
	output       tmds_clk_n,
	output [2:0] tmds_d_p,	// {red, green, blue}
	output [2:0] tmds_d_n
);
	wire [9:0] sym [0:3];

	tmds_encoder enc_b (.clk(pclk), .rst(rst), .de(de), .ctrl({vs, hs}), .d(b), .q(sym[0]));
	tmds_encoder enc_g (.clk(pclk), .rst(rst), .de(de), .ctrl(2'b00),    .d(g), .q(sym[1]));
	tmds_encoder enc_r (.clk(pclk), .rst(rst), .de(de), .ctrl(2'b00),    .d(r), .q(sym[2]));
	assign sym[3] = 10'b0000011111;	// TMDS clock: one pixel period per symbol

	wire [3:0] ser;
	genvar c;
	generate for (c = 0; c < 4; c = c + 1) begin : ch
		// D0 goes out first; TMDS sends LSB first.
		OSER10 #(.GSREN("false"), .LSREN("true")) ser10 (
			.Q(ser[c]),
			.D0(sym[c][0]), .D1(sym[c][1]), .D2(sym[c][2]), .D3(sym[c][3]), .D4(sym[c][4]),
			.D5(sym[c][5]), .D6(sym[c][6]), .D7(sym[c][7]), .D8(sym[c][8]), .D9(sym[c][9]),
			.PCLK(pclk), .FCLK(sclk), .RESET(rst)
		);
	end endgenerate

	TLVDS_OBUF obuf_b   (.I(ser[0]), .O(tmds_d_p[0]), .OB(tmds_d_n[0]));
	TLVDS_OBUF obuf_g   (.I(ser[1]), .O(tmds_d_p[1]), .OB(tmds_d_n[1]));
	TLVDS_OBUF obuf_r   (.I(ser[2]), .O(tmds_d_p[2]), .OB(tmds_d_n[2]));
	TLVDS_OBUF obuf_clk (.I(ser[3]), .O(tmds_clk_p),  .OB(tmds_clk_n));
endmodule
