// Shell v1 test core for the Tang Nano 20K (GW2AR-18C).
//
// tl_shell on a 108 MHz clock with the SD card on DOSPGA's SPI pins. The ROM
// stream goes into a sink that counts bytes and sums them, reported through
// core_info = {count[15:0], sum[15:0]}; core_ctrl[0] holds the sink in reset.
// S1 raises the menu request. core_status = {S2, 15'h0}.
//
// LEDs (active low): 0 heartbeat, 1 SD chip select active, 2 menu request
// (S1), 3 sink busy (count != 0), 4-5 off.
//
// Copyright (C) 2026 JSJ Designs LLC. GPLv3.

module shelltest_top (
	input        clk_27,
	input        key_s1,     // pressed = high
	input        key_s2,
	output [5:0] led,
	output       sd_clk,
	output       sd_cmd,     // MOSI
	input        sd_dat0,    // MISO
	output       sd_dat3,    // CS_n
	input        tck_pad_i,
	input        tms_pad_i,
	input        tdi_pad_i,
	output       tdo_pad_o
);
	wire clk, lock;
	// 27 * 4 = 108 MHz (VCO 864)
	rPLL #(
		.FCLKIN("27"),
		.DYN_IDIV_SEL("false"), .IDIV_SEL(0),
		.DYN_FBDIV_SEL("false"), .FBDIV_SEL(3),
		.DYN_ODIV_SEL("false"), .ODIV_SEL(8),
		.PSDA_SEL("0000"), .DYN_DA_EN("false"), .DUTYDA_SEL("1000"),
		.CLKOUT_FT_DIR(1'b1), .CLKOUTP_FT_DIR(1'b1),
		.CLKOUT_DLY_STEP(0), .CLKOUTP_DLY_STEP(0),
		.CLKFB_SEL("internal"),
		.CLKOUT_BYPASS("false"), .CLKOUTP_BYPASS("false"), .CLKOUTD_BYPASS("false"),
		.DYN_SDIV_SEL(2), .CLKOUTD_SRC("CLKOUT"), .CLKOUTD3_SRC("CLKOUT"),
		.DEVICE("GW2AR-18C")
	) pll (
		.CLKIN(clk_27), .CLKFB(1'b0), .RESET(1'b0), .RESET_P(1'b0),
		.FBDSEL(6'd0), .IDSEL(6'd0), .ODSEL(6'd0),
		.PSDA(4'd0), .DUTYDA(4'd0), .FDLY(4'd0),
		.CLKOUT(clk), .LOCK(lock), .CLKOUTP(), .CLKOUTD(), .CLKOUTD3()
	);

	reg [2:0] k1 = 0, k2 = 0;
	always @(posedge clk) begin k1 <= {k1[1:0], key_s1}; k2 <= {k2[1:0], key_s2}; end

	wire        rom_wr;
	wire [23:0] rom_addr, core_ctrl;
	wire [7:0]  rom_data;
	wire        creg_req;
	reg  [15:0] cnt = 0, sum = 0;
	always @(posedge clk)
		if (core_ctrl[0]) begin cnt <= 0; sum <= 0; end
		else if (rom_wr) begin cnt <= cnt + 1'd1; sum <= sum + rom_data; end

	tl_shell #(.CORE_ID(8'hF0), .FILT(4), .CLK_KHZ(108000)) shell (
		.clk(clk),
		.tck_pad_i(tck_pad_i), .tms_pad_i(tms_pad_i), .tdi_pad_i(tdi_pad_i), .tdo_pad_o(tdo_pad_o),
		.sd_clk(sd_clk), .sd_mosi(sd_cmd), .sd_cs_n(sd_dat3), .sd_miso(sd_dat0),
		.rom_wr(rom_wr), .rom_addr(rom_addr), .rom_data(rom_data), .rom_ready(1'b1),
		.core_ctrl(core_ctrl), .core_status({k2[2], 15'h0}), .core_info({cnt, sum}),
		.menu_req(k1[2]),
		.creg_req(creg_req), .creg_we(), .creg_addr(), .creg_wdata(), .creg_ack(creg_req), .creg_rdata(8'h00)
	);

	reg [25:0] hb = 0;
	always @(posedge clk) hb <= hb + 1'd1;
	assign led = ~{2'b00, cnt != 0, k1[2], !sd_dat3, hb[25] & lock};
endmodule
