// tangLoader shell v4: MCU <-> core link over GW_JTAG, SD byte/block engine,
// byte stream into the core (ROMs, screen data), core register port.
// Contract: docs/SHELL.md. v2 added CLKINFO (0x05) and BUF_STREAM (0x14);
// v3 adds the core register port (CREG_ADDR/WR/RD 0x22-0x24); v4 adds
// CREG_BLKRD (0x15, core registers -> buffer) and SD_WRBLK (0x16, buffer ->
// card).
//
// Instantiate once per core. Connect the four tck/tms/tdi/tdo pad ports to
// top-level ports with exactly those names (no .cst entries). clk must be
// fast enough to oversample TCK (see FILT in docs/SHELL.md).
//
// Copyright (C) 2026 JSJ Designs LLC. GPLv3.

module tl_shell #(
	parameter       RESETTABLE = 0,
	parameter [7:0] CORE_ID = 8'h00,
	parameter       FILT    = 4,     // equal samples before a TCK level counts
	parameter       CLK_KHZ = 108000,// clk frequency, reported by CLKINFO
	parameter       SD      = 1      // 0: no SD engine (a core whose own logic owns the card,
	                                 // e.g. DOSPGA): SPI_CFG/SPI_XFER/SD_RDBLK/SD_WRBLK
	                                 // answer error, the SPI byte engine is not built,
	                                 // the SD pins stay idle (clk 0, mosi 1, cs_n 1)
) (
	input             clk,
	input             rst, // optional menu-latch reset (RESETTABLE=1)
	// GW_JTAG pads (top-level ports of the same names)
	input             tck_pad_i,
	input             tms_pad_i,
	input             tdi_pad_i,
	output            tdo_pad_o,
	// SD card, SPI mode
	output            sd_clk,
	output            sd_mosi,
	output            sd_cs_n,
	input             sd_miso,
	// ROM byte stream into the core (valid/ready)
	output reg        rom_wr = 0,
	output reg [23:0] rom_addr = 0,
	output reg [7:0]  rom_data = 0,
	input             rom_ready,
	// core control / status
	output reg [23:0] core_ctrl = 0,
	input      [15:0] core_status,
	input      [31:0] core_info,
	input             menu_req,
	// core register port (USB block, core registers): req pulse -> ack pulse
	output reg        creg_req = 0,
	output reg        creg_we = 0,
	output reg [15:0] creg_addr = 0,
	output reg [7:0]  creg_wdata = 0,
	input             creg_ack,
	input      [7:0]  creg_rdata
);
	// SD pins: internal registers so the power-up values hold in every HDL mode
	// (Gowin ignores initialisers on output ports in SystemVerilog mode)
	reg r_sd_clk = 0, r_sd_mosi = 1, r_sd_cs_n = 1;
	assign sd_clk = r_sd_clk;
	assign sd_mosi = r_sd_mosi;
	assign sd_cs_n = r_sd_cs_n;

	// ---------------------------------------------------------------- GW_JTAG
	wire j_tck, j_tdi, j_rst, j_rti1, j_rti2, j_sc, j_upd, j_pause, j_en1, j_en2;
	wire tdo1, tdo2;
	GW_JTAG jtag (
		.tck_pad_i(tck_pad_i), .tms_pad_i(tms_pad_i), .tdi_pad_i(tdi_pad_i), .tdo_pad_o(tdo_pad_o),
		.tck_o(j_tck), .tdi_o(j_tdi), .test_logic_reset_o(j_rst),
		.run_test_idle_er1_o(j_rti1), .run_test_idle_er2_o(j_rti2),
		.shift_dr_capture_dr_o(j_sc), .update_dr_o(j_upd), .pause_dr_o(j_pause),
		.enable_er1_o(j_en1), .enable_er2_o(j_en2),
		.tdo_er1_i(tdo1), .tdo_er2_i(tdo2)
	);

	reg [5:0] s1 = 0, s2 = 0;
	always @(posedge clk) begin
		s1 <= {j_tck, j_tdi, j_sc, j_upd, j_en1, j_en2};
		s2 <= s1;
	end
	wire tck_raw = s2[5];
	wire tdi = s2[4], sc = s2[3], upd = s2[2], en1 = s2[1], en2 = s2[0];

	reg [3:0] tcnt = 0;
	reg       tck = 0, rise = 0, fall = 0;
	always @(posedge clk) begin
		rise <= 0; fall <= 0;
		if (tck_raw == tck) tcnt <= 0;
		else if (tcnt == FILT - 1) begin
			tck <= tck_raw; tcnt <= 0;
			rise <= tck_raw; fall <= !tck_raw;
		end else tcnt <= tcnt + 1'd1;
	end

	// TAP state outputs change at TCK rise; latch them at the fall.
	reg sc_q = 0, upd_q = 0;
	always @(posedge clk) if (fall) begin sc_q <= sc; upd_q <= upd; end

	// ---------------------------------------------------------------- buffer
	reg  [7:0] buf_mem [0:511];
	reg  [8:0] buf_ra = 0;
	reg  [7:0] buf_q = 0;
	reg        buf_we = 0;
	reg  [8:0] buf_wa = 0;
	reg  [7:0] buf_wd = 0;
	always @(posedge clk) begin
		if (buf_we) buf_mem[buf_wa] <= buf_wd;
		buf_q <= buf_mem[buf_ra];
	end

	// ---------------------------------------------------------------- state
	reg        busy = 0, err = 0, menu_flag = 0;
	reg [23:0] rdata = 0;
	reg [7:0]  last_op = 0;
	reg        bs_run = 0;           // BUF_STREAM: buffer -> core stream
	reg [8:0]  bs_idx = 0;
	reg [9:0]  bs_left = 0;
	reg [1:0]  bs_wait = 0;
	wire [31:0] resp = {rdata, last_op[3:0], 1'b0, menu_flag, err, busy};

	// ---------------------------------------------------------------- ER1
	reg [31:0] dr1 = 0;
	reg        busy1 = 0;
	reg        cmd_stb = 0;
	reg [31:0] cmd = 0;
	always @(posedge clk) begin
		cmd_stb <= 0;
		if (!busy1) dr1 <= resp;
		if (rise && sc_q && en1) begin dr1 <= {tdi, dr1[31:1]}; busy1 <= 1; end
		if (fall) begin
			if (upd && !upd_q && en1) begin cmd <= dr1; cmd_stb <= 1; end
			if ((upd && !upd_q) || !en1) busy1 <= 0;
		end
	end
	assign tdo1 = dr1[0];

	// ---------------------------------------------------------------- ER2
	reg [7:0] sr2 = 0;
	reg [2:0] bc2 = 0;
	reg       busy2 = 0;
	reg [8:0] ptr = 0;
	reg       wmode = 0;
	reg       er2_we = 0;
	reg [8:0] er2_wa = 0;
	reg [7:0] er2_wd = 0;
	reg       set_ptr = 0;
	reg [8:0] new_ptr = 0;
	always @(posedge clk) begin
		er2_we <= 0;
		buf_ra <= bs_run ? bs_idx : busy2 ? ptr + 1'd1 : ptr;
		if (!busy2) begin sr2 <= buf_q; bc2 <= 0; end
		if (rise && sc_q && en2) begin
			busy2 <= 1;
			if (bc2 == 3'd7) begin
				if (wmode) begin er2_we <= 1; er2_wa <= ptr; er2_wd <= {tdi, sr2[7:1]}; end
				ptr <= ptr + 1'd1;
				sr2 <= buf_q;           // prefetched buf[ptr+1]
				bc2 <= 0;
			end else begin
				sr2 <= {tdi, sr2[7:1]};
				bc2 <= bc2 + 1'd1;
			end
		end
		if (fall && ((upd && !upd_q) || !en2)) busy2 <= 0;
		if (set_ptr) ptr <= new_ptr;
	end
	assign tdo2 = sr2[0];

	// ---------------------------------------------------------------- SPI byte engine
	reg [7:0] div = CLK_KHZ / 800 - 1;   // 400 kHz until the MCU sets it
	reg [7:0] dcnt = 0;
	reg [7:0] sp_tx = 8'hFF, sp_rx = 0;
	reg [2:0] sp_bit = 0;
	reg       sp_run = 0, sp_done = 0, sp_start = 0;
	reg [7:0] sp_out = 8'hFF;
	always @(posedge clk) begin
		sp_done <= 0;
		if (SD && sp_start && !sp_run) begin
			sp_run <= 1; sp_tx <= sp_out; r_sd_mosi <= sp_out[7]; sp_bit <= 0; dcnt <= 0; r_sd_clk <= 0;
		end else if (sp_run) begin
			if (dcnt == div) begin
				dcnt <= 0;
				if (!r_sd_clk) begin
					r_sd_clk <= 1;
					sp_rx <= {sp_rx[6:0], sd_miso};
				end else begin
					r_sd_clk <= 0;
					if (sp_bit == 3'd7) begin sp_run <= 0; sp_done <= 1; r_sd_mosi <= 1; end
					else begin
						sp_bit <= sp_bit + 1'd1;
						sp_tx <= {sp_tx[6:0], 1'b1};
						r_sd_mosi <= sp_tx[6];
					end
				end
			end else dcnt <= dcnt + 1'd1;
		end
	end

	// ---------------------------------------------------------------- command / block FSM
	localparam S_IDLE = 4'd0, S_XFER = 4'd1, S_TOKEN = 4'd2, S_DATA = 4'd3,
	           S_ROM = 4'd4, S_CRC = 4'd5, S_BS = 4'd6, S_BSW = 4'd7, S_CREG = 4'd8,
	           S_BR = 4'd9, S_W1 = 4'd10, S_W2 = 4'd11, S_W3 = 4'd12;
	reg [3:0]  st = S_IDLE;
	reg [15:0] ctmo = 0;
	reg        dest = 0;
	reg [9:0]  cnt = 0;
	reg [19:0] tmo = 0;

	wire menu_reset = RESETTABLE ? rst : 1'b0;
	always @(posedge clk or posedge menu_reset) begin
		if (menu_reset) menu_flag <= 0;
		else begin
			if (menu_req) menu_flag <= 1;
			if (cmd_stb && !busy && cmd[31:24] == 8'h08 && cmd[0]) menu_flag <= 0;
		end
	end

	always @(posedge clk) begin
		sp_start <= 0;
		creg_req <= 0;
		buf_we <= 0;
		set_ptr <= 0;

		// ER2 writes go through the same buffer write port (never during a block read)
		if (er2_we) begin buf_we <= 1; buf_wa <= er2_wa; buf_wd <= er2_wd; end
		if (rom_wr && rom_ready) begin rom_wr <= 0; rom_addr <= rom_addr + 1'd1; end

		if (cmd_stb) begin
			if (cmd[31:24] != 8'h00) last_op <= cmd[31:24];
			case (cmd[31:24])
			8'h00: ;
			8'h01: begin rdata <= 24'h544C04; err <= 0; end
			8'h05: begin rdata <= CLK_KHZ; err <= 0; end
			8'h02: begin rdata <= {CORE_ID, core_status}; err <= 0; end
			8'h03: begin rdata <= {8'h00, core_info[15:0]}; err <= 0; end
			8'h04: begin rdata <= {8'h00, core_info[31:16]}; err <= 0; end
			default:
				if (busy) err <= 1;
				else begin
					err <= 0;
					rdata <= 0;
					case (cmd[31:24])
					8'h08: ; // menu flag is handled in its resettable process
					8'h10: if (!SD) err <= 1; else begin r_sd_cs_n <= cmd[0]; div <= cmd[15:8]; end
					8'h11: if (!SD) err <= 1; else begin sp_out <= cmd[7:0]; sp_start <= 1; busy <= 1; st <= S_XFER; end
					8'h12: if (!SD) err <= 1; else begin
						dest <= cmd[0]; cnt <= 0; tmo <= 0;
						sp_out <= 8'hFF; sp_start <= 1; busy <= 1; st <= S_TOKEN;
					end
					8'h13: begin set_ptr <= 1; new_ptr <= cmd[8:0]; wmode <= cmd[16]; end
					8'h14: begin
						bs_run <= 1; bs_idx <= 0; bs_wait <= 2'd2;
						bs_left <= cmd[9:0] == 0 ? 10'd512 : cmd[9:0];
						busy <= 1; st <= S_BS;
					end
					8'h15: begin   // CREG_BLKRD: n core registers from creg_addr -> buf[0..n-1]
						cnt <= 0; bs_left <= cmd[9:0] == 0 ? 10'd512 : cmd[9:0];
						creg_we <= 0; creg_req <= 1; ctmo <= 0; busy <= 1; st <= S_BR;
					end
					8'h16: if (!SD) err <= 1; else begin   // SD_WRBLK: token, buf[0..511], CRC, data response
						bs_run <= 1; bs_idx <= 0; cnt <= 0;
						sp_out <= 8'hFE; sp_start <= 1; busy <= 1; st <= S_W1;
					end
					8'h20: rom_addr <= cmd[23:0];
					8'h22: creg_addr <= cmd[15:0];
					8'h23: begin creg_wdata <= cmd[7:0]; creg_we <= 1; creg_req <= 1; ctmo <= 0; busy <= 1; st <= S_CREG; end
					8'h24: begin creg_we <= 0; creg_req <= 1; ctmo <= 0; busy <= 1; st <= S_CREG; end
					8'h21: core_ctrl <= cmd[23:0];
					default: err <= 1;
					endcase
				end
			endcase
		end

		case (st)
		S_XFER: if (sp_done) begin rdata <= {16'h0, sp_rx}; busy <= 0; st <= S_IDLE; end
		S_TOKEN: if (sp_done) begin
			if (sp_rx == 8'hFE) begin
				rdata <= {8'h0, sp_rx, 8'h0};
				sp_start <= 1; st <= S_DATA;
			end else if (sp_rx != 8'hFF || &tmo) begin
				rdata <= {8'h0, sp_rx, 8'h0}; err <= 1; busy <= 0; st <= S_IDLE;
			end else begin
				tmo <= tmo + 1'd1; sp_start <= 1;
			end
		end
		S_DATA: if (sp_done) begin
			if (!dest) begin
				buf_we <= 1; buf_wa <= cnt[8:0]; buf_wd <= sp_rx;
				cnt <= cnt + 1'd1;
				sp_start <= 1;
				if (cnt == 10'd511) begin cnt <= 0; st <= S_CRC; end
			end else begin
				rom_wr <= 1; rom_data <= sp_rx;
				st <= S_ROM;
			end
		end
		S_ROM: if (!rom_wr) begin   // the core took the byte
			sp_start <= 1;
			if (cnt == 10'd511) begin cnt <= 0; st <= S_CRC; end
			else begin cnt <= cnt + 1'd1; st <= S_DATA; end
		end
		S_CRC: if (sp_done) begin
			if (cnt == 10'd1) begin busy <= 0; st <= S_IDLE; cnt <= 0; end
			else begin cnt <= cnt + 1'd1; sp_start <= 1; end
		end
		S_BS: if (bs_wait != 0) bs_wait <= bs_wait - 1'd1;
			else begin rom_wr <= 1; rom_data <= buf_q; st <= S_BSW; end
		S_BSW: if (!rom_wr) begin
			if (bs_left == 10'd1) begin bs_run <= 0; busy <= 0; st <= S_IDLE; end
			else begin bs_left <= bs_left - 1'd1; bs_idx <= bs_idx + 1'd1; bs_wait <= 2'd2; st <= S_BS; end
		end
		S_CREG: begin
			ctmo <= ctmo + 1'd1;
			if (creg_ack) begin
				rdata <= {16'h0, creg_rdata}; creg_addr <= creg_addr + 1'd1; busy <= 0; st <= S_IDLE;
			end else if (&ctmo) begin err <= 1; busy <= 0; st <= S_IDLE; end   // nothing answered
		end
		S_BR: begin
			ctmo <= ctmo + 1'd1;
			if (creg_ack) begin
				buf_we <= 1; buf_wa <= cnt[8:0]; buf_wd <= creg_rdata;
				creg_addr <= creg_addr + 1'd1;
				if (cnt == bs_left - 1'd1) begin busy <= 0; st <= S_IDLE; end
				else begin cnt <= cnt + 1'd1; creg_req <= 1; ctmo <= 0; end
			end else if (&ctmo) begin err <= 1; busy <= 0; st <= S_IDLE; end
		end
		S_W1: if (sp_done) begin      // the previous byte is out; buf_q = buf[bs_idx]
			if (cnt == 10'd512) begin
				sp_out <= 8'hFF; sp_start <= 1; cnt <= 0; st <= S_W2;
			end else begin
				sp_out <= buf_q; sp_start <= 1;
				bs_idx <= bs_idx + 1'd1; cnt <= cnt + 1'd1;
			end
		end
		S_W2: if (sp_done) begin      // second CRC byte, then the data response
			sp_out <= 8'hFF; sp_start <= 1;
			if (cnt == 10'd1) begin tmo <= 0; st <= S_W3; end
			else cnt <= cnt + 1'd1;
		end
		S_W3: if (sp_done) begin
			if (sp_rx != 8'hFF || tmo == 20'd16) begin
				rdata <= {16'h0, sp_rx};
				err <= sp_rx[4:0] != 5'b00101;   // accepted
				bs_run <= 0; busy <= 0; st <= S_IDLE;
			end else begin tmo <= tmo + 1'd1; sp_start <= 1; end
		end
		default: ;
		endcase
	end
endmodule
