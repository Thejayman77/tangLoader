// tangLoader menu core for the Tang Nano 20K (GW2AR-18C).
//
// A text screen the MCU draws through the shell (docs/SHELL.md). The MCU owns
// all menu logic; this core only displays and reports buttons.
//
// Video: 1024x600@60 DVI, 57.6 MHz pixel clock (27 * 32 / 3 = 288 MHz serial,
// /5). The same PLL gives 48 MHz on CLKOUTD for the USB block (phase 3).
// Timing from tangLoaderNES jsj/video_test (board-checked there).
//
// Text: 8x16 tangLoader Console font (Terminus-derived). Two grid sizes, chosen by core_ctrl[1]:
//   0: 2x, 64 x 18 cells (1024 x 576, 12 lines top/bottom border)
//   1: 1x, 128 x 37 cells (1024 x 592, 4 lines border)
// Cell memory stride is 128 cells per row in both sizes. Over the grid, up to
// 8 text regions in their own sizes (8x16, 12x24, 16x32, 24x48;
// "text regions" below), their cells in rows the grid leaves unused.
// Shell stream address map (rom_addr):
//   0x0000-0x3FFF  cell bytes: addr = (row * 128 + col) * 2 + {0: char, 1: attr}
//   0x200080-0x2003FF, 0x700000-0xFFFFFF  pictures (tl_gfx.v): the background
//                      under the text, image slots over it (box art, previews,
//                      logos), the SDRAM and its image window
//   0x200100-0x20017F  text regions (below)
//   0x2000C0-0x2000FF  text palette: color i at +i*4 (R, G, B); VGA colors at configuration
// attr = {bg[3:0], fg[3:0]}, 16-colour VGA palette. core_ctrl[7:4] = border.
//
// core_status: [3:0] S1 press count, [7:4] S2 press count (debounced, wrap),
// [8] S1 held, [9] S2 held. core_info: {player 1 | player 2 pads, frame counter[15:0]}.
// USB input block (fabric/usb) on pins 27/28, registers at core reg 0x000-0x7FF.
//
// LEDs (active low): 0 heartbeat, 1 PLL lock, 2 S1, 3 S2, 4-5 off.
//
// Copyright (C) 2026 JSJ Designs LLC. GPLv3. Fonts: tangLoader Console,
// derived from Terminus 4.49.1 under OFL-1.1; see fabric/osd/terminus/.

module menu_top (
	input        clk_27,
	input        key_s1,     // pressed = high
	input        key_s2,
	output [5:0] led,
	output       tmds_clk_p,
	output       tmds_clk_n,
	output [2:0] tmds_d_p,
	output [2:0] tmds_d_n,
	output       sd_clk,
	output       sd_cmd,
	input        sd_dat0,
	output       sd_dat3,
	inout        usb_dp,
	inout        usb_dn,
	// in-package SDRAM (no pins: Gowin binds it by these port names)
	output        O_sdram_clk, O_sdram_cke, O_sdram_cs_n, O_sdram_cas_n, O_sdram_ras_n, O_sdram_wen_n,
	inout  [31:0] IO_sdram_dq,
	output [10:0] O_sdram_addr,
	output [1:0]  O_sdram_ba,
	output [3:0]  O_sdram_dqm,
	input        tck_pad_i,
	input        tms_pad_i,
	input        tdi_pad_i,
	output       tdo_pad_o
);
	// ---------------------------------------------------------------- clocks
	wire sclk, pclk, clk48, lock;
	rPLL #(
		.FCLKIN("27"),
		.DYN_IDIV_SEL("false"), .IDIV_SEL(2),
		.DYN_FBDIV_SEL("false"), .FBDIV_SEL(31),
		.DYN_ODIV_SEL("false"), .ODIV_SEL(2),
		.PSDA_SEL("0000"), .DYN_DA_EN("false"), .DUTYDA_SEL("1000"),
		.CLKOUT_FT_DIR(1'b1), .CLKOUTP_FT_DIR(1'b1),
		.CLKOUT_DLY_STEP(0), .CLKOUTP_DLY_STEP(0),
		.CLKFB_SEL("internal"),
		.CLKOUT_BYPASS("false"), .CLKOUTP_BYPASS("false"), .CLKOUTD_BYPASS("false"),
		.DYN_SDIV_SEL(6), .CLKOUTD_SRC("CLKOUT"), .CLKOUTD3_SRC("CLKOUT"),
		.DEVICE("GW2AR-18C")
	) pll (
		.CLKIN(clk_27), .CLKFB(1'b0), .RESET(1'b0), .RESET_P(1'b0),
		.FBDSEL(6'd0), .IDSEL(6'd0), .ODSEL(6'd0),
		.PSDA(4'd0), .DUTYDA(4'd0), .FDLY(4'd0),
		.CLKOUT(sclk), .LOCK(lock), .CLKOUTP(), .CLKOUTD(clk48), .CLKOUTD3()
	);
	CLKDIV #(.DIV_MODE("5"), .GSREN("false")) pdiv (
		.HCLKIN(sclk), .RESETN(clock_ready), .CALIB(1'b0), .CLKOUT(pclk)
	);
	wire clock_ready, rst, rst48;
	tl_pll_qualify qualify (.ref_clk(clk_27), .pll_lock(lock), .ready(clock_ready));
	tl_domain_reset #(.HOLD_CYCLES(256)) reset_pixel (.clk(pclk), .async_reset(!clock_ready), .reset(rst));
	tl_domain_reset reset_usb (.clk(clk48), .async_reset(!clock_ready || rst), .reset(rst48));

	// ---------------------------------------------------------------- buttons
	// 2-stage sync, ~10 ms debounce (2^19 / 57.6 MHz = 9.1 ms), press counters
	reg [1:0] k1s = 0, k2s = 0;
	reg       k1 = 0, k2 = 0;
	reg [18:0] d1 = 0, d2 = 0;
	reg [3:0] n1 = 0, n2 = 0;
	always @(posedge pclk or posedge rst) begin
	  if (rst) begin k1s <= 0; k2s <= 0; k1 <= 0; k2 <= 0; d1 <= 0; d2 <= 0; n1 <= 0; n2 <= 0; end
	  else begin
		k1s <= {k1s[0], key_s1}; k2s <= {k2s[0], key_s2};
		if (k1s[1] == k1) d1 <= 0;
		else if (&d1) begin k1 <= k1s[1]; d1 <= 0; if (k1s[1]) n1 <= n1 + 1'd1; end
		else d1 <= d1 + 1'd1;
		if (k2s[1] == k2) d2 <= 0;
		else if (&d2) begin k2 <= k2s[1]; d2 <= 0; if (k2s[1]) n2 <= n2 + 1'd1; end
		else d2 <= d2 + 1'd1;
	  end
	end

	// ---------------------------------------------------------------- shell
	wire        rom_wr, rom_ready;
	wire [23:0] rom_addr, core_ctrl;
	wire [7:0]  rom_data;
	reg  [31:0] frames = 0;
	wire        creg_req, creg_we, creg_ack;
	wire [15:0] creg_addr, usb_pad1, usb_pad2;
	wire [7:0]  creg_wdata, creg_rdata;
	tl_usb_port #(.RESETTABLE(1)) usb (
		.clk(pclk), .rst(rst), .clk48(clk48), .rst48(rst48), .usb_dp(usb_dp), .usb_dn(usb_dn),
		.creg_req(creg_req), .creg_we(creg_we), .creg_addr(creg_addr), .creg_wdata(creg_wdata),
		.creg_ack(creg_ack), .creg_rdata(creg_rdata), .pad1(usb_pad1), .pad2(usb_pad2)
	);
	tl_shell #(.CORE_ID(8'h01), .FILT(4), .CLK_KHZ(57600), .RESETTABLE(1)) shell (
		.clk(pclk), .rst(rst),
		.tck_pad_i(tck_pad_i), .tms_pad_i(tms_pad_i), .tdi_pad_i(tdi_pad_i), .tdo_pad_o(tdo_pad_o),
		.sd_clk(sd_clk), .sd_mosi(sd_cmd), .sd_cs_n(sd_dat3), .sd_miso(sd_dat0),
		.rom_wr(rom_wr), .rom_addr(rom_addr), .rom_data(rom_data), .rom_ready(rom_ready),
		.core_ctrl(core_ctrl), .core_status({6'h0, k2, k1, n2, n1}), .core_info({usb_pad1 | usb_pad2, frames[15:0]}),
		.menu_req(1'b0),
		.creg_req(creg_req), .creg_we(creg_we), .creg_addr(creg_addr), .creg_wdata(creg_wdata),
		.creg_ack(creg_ack), .creg_rdata(creg_rdata)
	);

	// ---------------------------------------------------------------- timing
	localparam H_ACT = 1024, H_FP = 160, H_SYNC = 136, H_TOT = 1536;
	// 640 lines (2026-12-07): picky scaler boards (UCTRONICS U6104 / RTD2660H) reject 625 (25 blank
	// lines) and accept 635+ (experiments/paneltest/FINDINGS.md). 58.59 Hz; the menu has no game timing.
	localparam V_ACT = 600,  V_FP = 3,   V_SYNC = 6,   V_TOT = 640;
	reg [10:0] hc = 0;
	reg [9:0]  vc = 0;
	always @(posedge pclk)
		if (rst) begin hc <= 0; vc <= 0; end
		else if (hc == H_TOT - 1) begin
			hc <= 0;
			if (vc == V_TOT - 1) begin vc <= 0; frames <= frames + 1'd1; end
			else vc <= vc + 1'd1;
		end else hc <= hc + 1'd1;
	// the same counters one pixel ahead, registered (tl_gfx takes three
	// clocks, the text two)
	reg [10:0] hc_n = 1;
	reg [9:0]  vc_n = 0;
	always @(posedge pclk)
		if (rst) begin hc_n <= 1; vc_n <= 0; end
		else if (hc_n == H_TOT - 1) begin
			hc_n <= 0;
			vc_n <= vc_n == V_TOT - 1 ? 10'd0 : vc_n + 1'd1;
		end else hc_n <= hc_n + 1'd1;

	// ---------------------------------------------------------------- text (tl_text.v)
	// the grid (core_ctrl[1]: 1x or 2x) and the text regions over it
	wire       t_in2, bit_on;
	wire [7:0] at2;
	tl_text #(.H_TOT(H_TOT), .V_TOT(V_TOT), .H_ACT(H_ACT)) text (
		.clk(pclk), .rst(rst), .hc(hc), .vc(vc), .fine(core_ctrl[1]),
		.wr(rom_wr), .addr(rom_addr), .data(rom_data), .in2(t_in2), .bit2(bit_on), .at2(at2)
	);
	reg [2:0] de_p, hs_p, vs_p;
	always @(posedge pclk) begin
		de_p <= {de_p[1:0], hc < H_ACT && vc < V_ACT};
		hs_p <= {hs_p[1:0], !(hc >= H_ACT + H_FP && hc < H_ACT + H_FP + H_SYNC)};   // negative
		// positive; CEA/VESA placement: starts and ends at the hsync leading edge, the first
		// edge in the last front-porch line (FINDINGS.md: one line later is rejected by some boards)
		vs_p <= {vs_p[1:0], (vc == V_ACT + V_FP - 1 && hc >= H_ACT + H_FP) || (vc >= V_ACT + V_FP && vc < V_ACT + V_FP + V_SYNC - 1) ||
		                    (vc == V_ACT + V_FP + V_SYNC - 1 && hc < H_ACT + H_FP)};
	end

	// the text palette: 16 colors the S3 sets (0x2000C0 + i*4 + {0 R, 1 G,
	// 2 B}); the 16 VGA colors until then
	(* syn_ramstyle = "registers" *) reg [7:0] tp_r [0:15];
	(* syn_ramstyle = "registers" *) reg [7:0] tp_g [0:15];
	(* syn_ramstyle = "registers" *) reg [7:0] tp_b [0:15];
	initial begin
		tp_r[0] = 8'h00; tp_g[0] = 8'h00; tp_b[0] = 8'h00;  tp_r[1] = 8'h00; tp_g[1] = 8'h00; tp_b[1] = 8'hAA;
		tp_r[2] = 8'h00; tp_g[2] = 8'hAA; tp_b[2] = 8'h00;  tp_r[3] = 8'h00; tp_g[3] = 8'hAA; tp_b[3] = 8'hAA;
		tp_r[4] = 8'hAA; tp_g[4] = 8'h00; tp_b[4] = 8'h00;  tp_r[5] = 8'hAA; tp_g[5] = 8'h00; tp_b[5] = 8'hAA;
		tp_r[6] = 8'hAA; tp_g[6] = 8'h55; tp_b[6] = 8'h00;  tp_r[7] = 8'hAA; tp_g[7] = 8'hAA; tp_b[7] = 8'hAA;
		tp_r[8] = 8'h55; tp_g[8] = 8'h55; tp_b[8] = 8'h55;  tp_r[9] = 8'h55; tp_g[9] = 8'h55; tp_b[9] = 8'hFF;
		tp_r[10] = 8'h55; tp_g[10] = 8'hFF; tp_b[10] = 8'h55; tp_r[11] = 8'h55; tp_g[11] = 8'hFF; tp_b[11] = 8'hFF;
		tp_r[12] = 8'hFF; tp_g[12] = 8'h55; tp_b[12] = 8'h55; tp_r[13] = 8'hFF; tp_g[13] = 8'h55; tp_b[13] = 8'hFF;
		tp_r[14] = 8'hFF; tp_g[14] = 8'hFF; tp_b[14] = 8'h55; tp_r[15] = 8'hFF; tp_g[15] = 8'hFF; tp_b[15] = 8'hFF;
	end
	always @(posedge pclk)
		if (rom_wr && rom_addr[23:6] == 18'h08003) case (rom_addr[1:0])   // 0x2000C0..0x2000FF
			2'd0: tp_r[rom_addr[5:2]] <= rom_data;
			2'd1: tp_g[rom_addr[5:2]] <= rom_data;
			2'd2: tp_b[rom_addr[5:2]] <= rom_data;
			default: ;
		endcase
	function [23:0] pal(input [3:0] i);
		pal = {tp_r[i], tp_g[i], tp_b[i]};
	endfunction

	// ---------------------------------------------------------------- pictures (tl_gfx.v)
	// the background under the text, eight image slots over it, both from the SDRAM
	wire        bg_on, ov_on;
	wire [23:0] bg_rgb, ov_rgb;
	wire [1:0]  bg_dim;
	tl_gfx #(.V_TOT(V_TOT)) gfx (
		.clk(pclk), .rst(rst), .hc(hc_n), .vc(vc_n),   // three clocks after the next pixel: stage 2, as the text
		.wr(rom_wr), .addr(rom_addr), .data(rom_data), .ready(rom_ready),
		.bg_on2(bg_on), .bg_rgb2(bg_rgb), .dim(bg_dim), .ov_on2(ov_on), .ov_rgb2(ov_rgb),
		.sdram_clk(O_sdram_clk), .sdram_cke(O_sdram_cke), .sdram_cs_n(O_sdram_cs_n), .sdram_ras_n(O_sdram_ras_n),
		.sdram_cas_n(O_sdram_cas_n), .sdram_we_n(O_sdram_wen_n), .sdram_addr(O_sdram_addr), .sdram_ba(O_sdram_ba),
		.sdram_dqm(O_sdram_dqm), .sdram_dq(IO_sdram_dq)
	);
	// color-8 cells: the picture darkened, black without one (the menu marks
	// its panels so whether or not a picture is on)
	function [7:0] dk(input [7:0] c, input [1:0] d);
		case (d)
		2'd0: dk = c >> 1;
		2'd1: dk = c - (c >> 2);
		2'd2: dk = c >> 2;
		default: dk = c >> 3;
		endcase
	endfunction
	wire [23:0] bg_dark = {dk(bg_rgb[23:16], bg_dim), dk(bg_rgb[15:8], bg_dim), dk(bg_rgb[7:0], bg_dim)};

	reg [23:0] rgb = 0;
	reg        de = 0, hs = 0, vs = 0;
	// bit_on/at2/t_in2 are two clocks behind hc, so use the stage-1 copies of
	// the flags (index 1 = two clocks behind). Index 2 put every line one pixel
	// late: the left column was lost and the wrapped cell 0 showed at the right.
	always @(posedge pclk) begin
		rgb <= !de_p[1] ? 24'h0 : ov_on ? ov_rgb : !t_in2 ? (bg_on ? bg_rgb : pal(core_ctrl[7:4])) :
		       bit_on ? pal(at2[3:0]) : bg_on && at2[7:4] == 4'h0 ? bg_rgb : at2[7:4] == 4'h8 ? (bg_on ? bg_dark : 24'h0) : pal(at2[7:4]);
		de <= de_p[1]; hs <= hs_p[1]; vs <= vs_p[1];
	end

	gw_dvi_tx dvi (
		.pclk(pclk), .sclk(sclk), .rst(rst),
		.de(de), .hs(hs), .vs(vs),
		.r(rgb[23:16]), .g(rgb[15:8]), .b(rgb[7:0]),
		.tmds_clk_p(tmds_clk_p), .tmds_clk_n(tmds_clk_n),
		.tmds_d_p(tmds_d_p), .tmds_d_n(tmds_d_n)
	);

	reg [25:0] hb = 0;
	always @(posedge pclk) hb <= hb + 1'd1;
	assign led = ~{2'b00, k2, k1, lock, hb[25]};
endmodule
