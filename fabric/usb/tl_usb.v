// tangLoader USB input block: one USB port, full or low speed.
//
// The fabric does the timing-critical work; the MCU does everything else
// through the register port (docs/USB.md):
//   - MCU: attach handling, bus reset, enumeration (control transfers built
//     from single SETUP/IN/OUT transactions), HID report descriptor parsing,
//     and a mapping table for the pad.
//   - fabric: SOF (full speed) or keep-alive (low speed) every 1 ms, the
//     transactions the MCU asks for, and once configured, polling up to four
//     interrupt IN endpoints (devices directly attached or behind a hub) by
//     itself, turning each new report into a 16-bit pad word per slot, and
//     combining the slots into two player pad words the core reads directly;
//     and per player, analog stick axes from the slots' axis entries
//     (docs/USB.md, "Analog sticks"); and per player, a mouse's X movement
//     accumulated report by report (docs/MOUSE.md).
//
// Engine: ultraembedded usbh_sie + usb_fs_phy (as used and fixed in
// JSJ-DOSPGA-1.0) with a clock enable: every clock for full speed (48 MHz =
// 4x 12 Mbps), every 8th clock for low speed (4x 1.5 Mbps), D+/D- swapped for
// low speed. Bit timing and the SIE's timeouts scale with the enable.
//
// Register port: 11-bit address, byte data, req pulse -> ack pulse a few
// clocks later (rdata valid with ack). Map: docs/USB.md.
//
// Copyright (C) 2026 JSJ Designs LLC. GPLv3.

module tl_usb #(
	parameter CLK_HZ = 48000000
) (
	input            clk,        // 48 MHz
	input            rst,
	inout            usb_dp,
	inout            usb_dn,
	// register port
	input            reg_req,
	input            reg_we,
	input     [10:0] reg_addr,
	input      [7:0] reg_wdata,
	output reg       reg_ack = 0,
	output reg [7:0] reg_rdata = 0,
	// player pads (OR of the enabled slots assigned to each player)
	output reg [15:0] pad1 = 0,
	output reg [15:0] pad2 = 0,
	output reg       pad_stb = 0,    // pulse when a pad was recomputed
	// the raw keyboard report: the newest boot report from a keyboard slot
	// (slot +0x00 bit 2): [7:0] modifiers, [15:8] reserved, [63:16] key codes
	output reg [63:0] kbd = 0,
	output reg       kbd_stb = 0,    // pulse when kbd changed
	// the player pads without keyboard slots (+0x00 bit 2), for machines whose
	// joysticks must not move with the keyboard; changes with pad_stb
	output reg [15:0] jpad1 = 0,
	output reg [15:0] jpad2 = 0,
	// analog sticks per player (docs/USB.md, "Analog sticks"), changes with
	// pad_stb: {dpad[3:0], lv, rv, LX, LY, RX, RY}; axes 0 left/up, 128 centre,
	// 255 right/down; a stick that isn't valid reads 128, 128. dpad: the
	// directions ([0] up [1] down [2] left [3] right) held by a map entry that
	// isn't an axis compare (hat, buttons, keys)
	output reg [37:0] jaxis1 = {4'd0, 2'd0, 32'h80808080},
	output reg [37:0] jaxis2 = {4'd0, 2'd0, 32'h80808080},
	// mice (docs/MOUSE.md): per player, the X movement of every mouse slot on it added up, 16 bits,
	// wrapping (each accepted report of 3 bytes or more adds its byte 1, signed, once); a generation that
	// changes whenever that player's set of mouse slots changes (set up, detached, enabled, disabled,
	// moved); mouse_ok: a mouse slot on it has had a report accepted since its generation began
	output reg [15:0] mouse1 = 0,
	output reg [15:0] mouse2 = 0,
	output reg [7:0]  mgen1 = 0,
	output reg [7:0]  mgen2 = 0,
	output            mok1,
	output            mok2
);
	localparam FRAME = CLK_HZ / 1000;          // clocks per 1 ms frame
	localparam GUARD = 7000;                   // no new transaction this close to the frame end
	localparam KA_LEN = 64;                    // low-speed keep-alive SE0: 2 bit times
	localparam WD_MAX = CLK_HZ / 500;          // a transaction running 2 ms: the engine is stuck

	// ------------------------------------------------------------ registers
	reg        ls = 0;              // CTRL[2] low speed
	reg        bus_reset = 0;       // CTRL[0]
	reg        sof_en = 0;          // CTRL[1] SOF / keep-alive
	reg        poll_en = 0;         // CTRL[3] master poll enable
	reg [6:0]  x_dev = 0;
	reg [3:0]  x_ep = 0;
	reg [6:0]  x_len = 0;           // OUT/SETUP data length 0..64
	reg [1:0]  x_kind = 0;          // 0 SETUP, 1 OUT, 2 IN
	reg        x_tog = 0;
	reg        x_pending = 0, x_done = 0;
	reg [3:0]  x_code = 0;          // result
	reg [7:0]  x_pid = 0;
	reg [6:0]  x_rxlen = 0;
	reg        detached = 0;
	// poll slots
	reg [3:0]  sl_en = 0, sl_pl = 0, sl_tog = 0, sl_due = 0, sl_req = 0;
	reg [3:0]  sl_kb = 0;           // the slot is a keyboard: its reports also go to kbd
	reg [3:0]  sl_ms = 0;           // the slot is a mouse (+0x00 bit 3): its reports' X goes to its player's counter
	reg [3:0]  sl_mseen = 0;        // a mouse slot has had a report accepted since its config was written
	reg [7:0]  m_short = 0;         // mouse reports too short to hold X (global 0x00F, saturating)
	reg [63:0] kb_new = 0;          // the report being copied, for kbd
	reg [1:0]  kb_src = 0;          // the slot kbd came from
	reg [6:0]  sl_dev [0:3];
	reg [3:0]  sl_ep  [0:3];
	reg [7:0]  sl_ivl [0:3];
	reg [7:0]  sl_frm [0:3];
	reg [7:0]  sl_rid [0:3];
	reg [7:0]  sl_cnt [0:3];
	reg [7:0]  sl_err [0:3];
	reg [3:0]  sl_code[0:3];
	reg [3:0]  sl_lerr[0:3];          // the last error's result code (never NAK/OK)
	reg [6:0]  sl_len [0:3];
	reg [15:0] sl_pad [0:3];
	// analog: axis entries per {slot, axis} (LX LY RX RY), slot +0x10-0x17:
	// byte 0: bit 7 valid, bits 5-0 the top byte's index; byte 1: bit 0 signed, bit 1 invert
	reg [7:0]  ax_b0 [0:15];
	reg [1:0]  ax_b1 [0:15];
	reg [7:0]  sl_axv [0:15];         // each axis, normalized (128 when not ok)
	reg [15:0] sl_axok = 0;           // each axis ok: entry valid, data since it was written, in the report
	reg [3:0]  sl_axd = 0;            // a report accepted on the slot since its axis entries or config were written
	reg [3:0]  sl_dp [0:3];           // directions from map entries that aren't axis compares
	assign mok1 = |(sl_en & sl_ms & sl_mseen & ~sl_pl), mok2 = |(sl_en & sl_ms & sl_mseen & sl_pl);
	integer    k;
	initial for (k = 0; k < 4; k = k + 1) begin
		sl_dev[k] = 0; sl_ep[k] = 0; sl_ivl[k] = 10; sl_frm[k] = 0; sl_rid[k] = 0;
		sl_cnt[k] = 0; sl_err[k] = 0; sl_code[k] = 0; sl_lerr[k] = 0; sl_len[k] = 0; sl_pad[k] = 0;
		sl_dp[k] = 0;
	end
	initial for (k = 0; k < 16; k = k + 1) begin ax_b0[k] = 0; ax_b1[k] = 0; sl_axv[k] = 8'h80; end

	// ------------------------------------------------------------ clock enable
	reg [2:0] cediv = 0;
	always @(posedge clk) cediv <= cediv + 1'd1;
	wire ce = !ls || cediv == 3'd7;

	// ------------------------------------------------------------ pads + PHY
	wire tx_dp, tx_dn, tx_oen;
	wire pad_dp_o = ls ? tx_dn : tx_dp;
	wire pad_dn_o = ls ? tx_dp : tx_dn;
	assign usb_dp = tx_oen ? 1'bz : pad_dp_o;
	assign usb_dn = tx_oen ? 1'bz : pad_dn_o;
	wire raw_dp = usb_dp, raw_dn = usb_dn;
	wire rx_dp = ls ? raw_dn : raw_dp;
	wire rx_dn = ls ? raw_dp : raw_dn;
	wire rx_rcv = rx_dp & ~rx_dn;

	wire [7:0] u_rxdata, u_txdata;
	wire u_txvalid, u_txready, u_rxvalid, u_rxactive, u_rxerror;
	wire [1:0] u_line;
	reg  ka = 0;                        // keep-alive SE0
	// Engine watchdog: the PHY waits for an end of packet, and the SIE for the
	// PHY, with no time limit, so a damaged packet (no EOP) would stop every
	// transaction until the FPGA restarts. A transaction still running after
	// 2 ms resets both (16 clocks) and ends as a timeout; 0x00E counts these.
	reg        eng_rst = 0;
	reg  [3:0] er_n = 0;
	reg [16:0] wd = 0;
	reg  [7:0] wd_cnt = 0;
	wire       e_rst = rst | eng_rst;
	usb_fs_phy phy (
		.clk_i(clk), .rst_i(e_rst), .ce_i(ce),
		.utmi_data_out_i(u_txdata), .utmi_txvalid_i(u_txvalid),
		.utmi_op_mode_i(2'b00), .utmi_xcvrselect_i(2'b01), .utmi_termselect_i(1'b1),
		.utmi_dppulldown_i(1'b1), .utmi_dmpulldown_i(1'b1),
		.usb_rx_rcv_i(rx_rcv), .usb_rx_dp_i(rx_dp), .usb_rx_dn_i(rx_dn),
		.usb_reset_assert_i(bus_reset | ka),
		.utmi_data_in_o(u_rxdata), .utmi_txready_o(u_txready), .utmi_rxvalid_o(u_rxvalid),
		.utmi_rxactive_o(u_rxactive), .utmi_rxerror_o(u_rxerror), .utmi_linestate_o(u_line),
		.usb_tx_dp_o(tx_dp), .usb_tx_dn_o(tx_dn), .usb_tx_oen_o(tx_oen),
		.usb_reset_detect_o(), .usb_en_o()
	);

	// ------------------------------------------------------------ SIE
	reg        s_start = 0, s_in = 0, s_sof = 0;
	reg  [7:0] s_pid = 0;
	reg  [6:0] s_dev = 0;
	reg  [3:0] s_ep = 0;
	reg  [6:0] s_len = 0;
	reg        s_tog = 0;
	wire [7:0] s_txdata;
	wire       s_ack, s_txpop, s_rxpush, s_idle, s_crcerr, s_timeout;
	wire [7:0] s_rxdata, s_resp;
	wire [15:0] s_rxcount;
	function [6:0] rev7(input [6:0] v); integer i; for (i = 0; i < 7; i = i + 1) rev7[i] = v[6 - i]; endfunction
	function [3:0] rev4(input [3:0] v); integer i; for (i = 0; i < 4; i = i + 1) rev4[i] = v[3 - i]; endfunction
	usbh_sie #(.USB_CLK_FREQ(48000000)) sie (
		.clk_i(clk), .rst_i(e_rst), .ce_i(ce),
		.start_i(s_start), .in_transfer_i(s_in), .sof_transfer_i(s_sof), .resp_expected_i(!s_sof),
		.token_pid_i(s_pid), .token_dev_i(rev7(s_dev)), .token_ep_i(rev4(s_ep)),
		.data_len_i({9'd0, s_len}), .data_idx_i(s_tog),
		.tx_data_i(s_txdata), .utmi_txready_i(u_txready),
		.utmi_data_i(u_rxdata), .utmi_rxvalid_i(u_rxvalid), .utmi_rxactive_i(u_rxactive),
		.utmi_linestate_i(u_line), .utmi_rxerror_i(u_rxerror),
		.ack_o(s_ack), .debug_tx_crc_o(), .debug_transaction_o(), .debug_response_o(),
		.tx_pop_o(s_txpop), .rx_data_o(s_rxdata), .rx_push_o(s_rxpush),
		.tx_done_o(), .rx_done_o(), .crc_err_o(s_crcerr), .timeout_o(s_timeout),
		.response_o(s_resp), .rx_count_o(s_rxcount), .idle_o(s_idle),
		.utmi_data_o(u_txdata), .utmi_txvalid_o(u_txvalid)
	);
	// SIE strobes stay high for a whole enable period: count them once.
	wire txpop  = s_txpop & ce;
	wire rxpush = s_rxpush & ce;

	// ------------------------------------------------------------ buffers
	// txbuf: MCU -> OUT/SETUP data. rxbuf: manual IN data. stage: poll IN data.
	// rep/map: per slot, address {slot, byte}.
	reg [7:0] txbuf [0:63];
	reg [7:0] rxbuf [0:63];
	reg [7:0] stage [0:63];
	reg [7:0] rep   [0:255];
	reg [7:0] map   [0:255];

	reg [5:0] tx_idx = 0;
	reg [6:0] rx_idx = 0;            // bytes received (0..64)
	reg [7:0] rx_first = 0;          // first byte of a poll report (report ID)
	reg       owner_poll = 0;        // current transaction belongs to the poller
	reg [1:0] ps = 0;                // slot of the current poll
	reg [7:0] txq = 0;
	always @(posedge clk) txq <= txbuf[tx_idx];
	assign s_txdata = txq;

	reg [5:0] rd_a = 0, st_a = 0;
	reg [7:0] rep_a = 0, map_a = 0;
	reg [7:0] rx_q = 0, stage_q = 0, rep_q = 0, map_q = 0;
	always @(posedge clk) begin
		rx_q <= rxbuf[rd_a];
		stage_q <= stage[st_a];
		rep_q <= rep[rep_a];
		map_q <= map[map_a];
	end

	// ------------------------------------------------------------ frame timer
	reg [15:0] ftime = 0;
	reg [10:0] fnum = 0;
	reg        tick = 0;             // frame start pending (SOF / keep-alive)
	always @(posedge clk)
		if (rst) begin ftime <= 0; fnum <= 0; end
		else if (ftime == FRAME - 1) begin ftime <= 0; fnum <= fnum + 1'd1; end
		else ftime <= ftime + 1'd1;
	wire frame_end = ftime == FRAME - 1;
	wire can_start = s_idle && !eng_rst && !s_start && !tick && !bus_reset && !ka && ftime < FRAME - GUARD;

	// ------------------------------------------------------------ detach detect
	// SE0 while we are not driving, longer than any EOP (LS EOP = 1.3 us).
	reg [1:0] lsync0 = 0, lsync = 0;
	reg [8:0] se0_n = 0;
	always @(posedge clk) begin
		lsync0 <= {raw_dn, raw_dp}; lsync <= lsync0;
	end

	// ------------------------------------------------------------ engine
	localparam E_IDLE = 3'd0, E_RUN = 3'd1, E_KA = 3'd2, E_COPY = 3'd3;
	reg [2:0]  es = E_IDLE;
	reg        acked = 0;
	reg [6:0]  ka_n = 0;
	reg [7:0]  cp_i = 0;
	reg        cp_v1 = 0, cp_w = 0;
	reg [5:0]  cp_a1 = 0, cp_wa = 0;
	reg [1:0]  rr = 0;               // round-robin start for due slots

	// mapper state
	reg [1:0]  ms = 0;               // slot being mapped
	reg [3:0]  m_e = 0;
	reg [2:0]  m_st = 0;
	reg [7:0]  m_b0 = 0, m_b1 = 0, m_b2 = 0;
	reg [3:0]  m_k = 0;
	reg        m_hit = 0;
	reg [15:0] m_pad = 0;
	reg [3:0]  m_dp = 0;             // directions hit by an entry that isn't an axis compare
	reg        m_ax = 0;             // the axis phase, after the 16 entries
	reg [1:0]  m_ai = 0;             // axis being read
	reg        m_busy = 0;
	reg        players = 0;          // recompute pad1/pad2 from the slot pads
	reg [15:0] prev_or = 0, presses = 0;   // buttons pressed since the MCU last read 0x024
	reg [7:0]  press_hi = 0;
	reg [31:0] pcnt = 0, pcnt_q = 0;   // presses per button since the last 0x024 read, 2 bits each, saturating at 3
	function automatic [31:0] pcnt_add(input [31:0] c, input [15:0] rise);
		integer b;
		for (b = 0; b < 16; b = b + 1)
			pcnt_add[2*b +: 2] = (rise[b] && c[2*b +: 2] != 2'd3) ? c[2*b +: 2] + 2'd1 : c[2*b +: 2];
	endfunction

	// register-port state
	reg        rq_pend = 0, rq_we = 0;
	reg [10:0] rq_a = 0;
	reg [7:0]  rq_d = 0;
	reg [1:0]  rq_wait = 0;
	wire       rq_slot = rq_a[10];             // 0x400-0x7FF
	wire [1:0] rq_s = rq_a[9:8];
	wire [7:0] rq_o = rq_a[7:0];

	// result decode
	localparam R_NONE = 0, R_OK = 1, R_NAK = 2, R_STALL = 3, R_TIMEOUT = 4, R_CRC = 5, R_PID = 6;
	wire is_data = s_resp == 8'hC3 || s_resp == 8'h4B;
	wire [3:0] code_now = s_timeout ? R_TIMEOUT :
	                      s_in ? (is_data ? (s_crcerr ? R_CRC : R_OK) : s_resp == 8'h5A ? R_NAK :
	                              s_resp == 8'h1E ? R_STALL : R_PID) :
	                      s_resp == 8'hD2 ? R_OK : s_resp == 8'h5A ? R_NAK : s_resp == 8'h1E ? R_STALL : R_PID;

	// ---- analog helpers
	wire       axis_mode = m_b1[3:0] == 4'd1 || m_b1[3:0] == 4'd2 || m_b1[3:0] == 4'd4 || m_b1[3:0] == 4'd5;
	wire [3:0] ax_i   = {ms, m_ai};
	wire [7:0] ax_e0  = ax_b0[ax_i];
	wire [1:0] ax_e1  = ax_b1[ax_i];
	wire [7:0] ax_s   = ax_e1[0] ? rep_q ^ 8'h80 : rep_q;                      // signed: flip the sign bit
	wire [7:0] ax_norm = !ax_e1[1] ? ax_s : ax_s == 8'd0 ? 8'd255 : 8'd0 - ax_s;   // invert: 256 - v, centre stays 128
	wire       ax_ok  = ax_e0[7] && sl_axd[ms] && sl_en[ms] && {1'b0, ax_e0[5:0]} < sl_len[ms];
	// per player: each stick from the first enabled non-keyboard slot whose stick is ok
	// ({valid, X, Y}; an always block, so it follows the slot state)
	reg [16:0] st1l, st1r, st2l, st2r;
	reg        f1l, f1r, f2l, f2r;
	integer    jj;
	always @* begin
		st1l = {1'b0, 16'h8080}; st1r = {1'b0, 16'h8080}; st2l = {1'b0, 16'h8080}; st2r = {1'b0, 16'h8080};
		f1l = 0; f1r = 0; f2l = 0; f2r = 0;
		for (jj = 0; jj < 4; jj = jj + 1)
			if (sl_en[jj] && !sl_kb[jj]) begin
				if (sl_axok[jj * 4] && sl_axok[jj * 4 + 1]) begin            // left stick
					if (!sl_pl[jj] && !f1l) begin f1l = 1; st1l = {1'b1, sl_axv[jj * 4], sl_axv[jj * 4 + 1]}; end
					if ( sl_pl[jj] && !f2l) begin f2l = 1; st2l = {1'b1, sl_axv[jj * 4], sl_axv[jj * 4 + 1]}; end
				end
				if (sl_axok[jj * 4 + 2] && sl_axok[jj * 4 + 3]) begin        // right stick
					if (!sl_pl[jj] && !f1r) begin f1r = 1; st1r = {1'b1, sl_axv[jj * 4 + 2], sl_axv[jj * 4 + 3]}; end
					if ( sl_pl[jj] && !f2r) begin f2r = 1; st2r = {1'b1, sl_axv[jj * 4 + 2], sl_axv[jj * 4 + 3]}; end
				end
			end
	end
	wire [3:0] dp1 = ((sl_en[0] && !sl_kb[0] && !sl_pl[0]) ? sl_dp[0] : 4'h0) | ((sl_en[1] && !sl_kb[1] && !sl_pl[1]) ? sl_dp[1] : 4'h0) |
	                 ((sl_en[2] && !sl_kb[2] && !sl_pl[2]) ? sl_dp[2] : 4'h0) | ((sl_en[3] && !sl_kb[3] && !sl_pl[3]) ? sl_dp[3] : 4'h0);
	wire [3:0] dp2 = ((sl_en[0] && !sl_kb[0] &&  sl_pl[0]) ? sl_dp[0] : 4'h0) | ((sl_en[1] && !sl_kb[1] &&  sl_pl[1]) ? sl_dp[1] : 4'h0) |
	                 ((sl_en[2] && !sl_kb[2] &&  sl_pl[2]) ? sl_dp[2] : 4'h0) | ((sl_en[3] && !sl_kb[3] &&  sl_pl[3]) ? sl_dp[3] : 4'h0);

	// next due slot, starting at rr
	wire [3:0] due = sl_due & sl_en;
	wire [1:0] r1 = rr + 2'd1, r2 = rr + 2'd2, r3 = rr + 2'd3;
	wire       any_due = |due;
	wire [1:0] pick = due[rr] ? rr : due[r1] ? r1 : due[r2] ? r2 : r3;
	// next slot wanting a remap
	wire [1:0] mpick = sl_req[0] ? 2'd0 : sl_req[1] ? 2'd1 : sl_req[2] ? 2'd2 : 2'd3;

	always @(posedge clk or posedge rst) begin
		if (rst) begin
			pad1 <= 0; pad2 <= 0; jpad1 <= 0; jpad2 <= 0; pad_stb <= 0;
			jaxis1 <= {6'd0, 32'h80808080}; jaxis2 <= {6'd0, 32'h80808080};
		end else begin
			pad_stb <= 0;
			if (players && !(m_busy && (m_ax || (m_st == 3'd7 && m_e == 4'd15)))) begin
				pad1 <= ((sl_en[0] && !sl_pl[0]) ? sl_pad[0] : 16'h0) | ((sl_en[1] && !sl_pl[1]) ? sl_pad[1] : 16'h0) |
				        ((sl_en[2] && !sl_pl[2]) ? sl_pad[2] : 16'h0) | ((sl_en[3] && !sl_pl[3]) ? sl_pad[3] : 16'h0);
				pad2 <= ((sl_en[0] && sl_pl[0]) ? sl_pad[0] : 16'h0) | ((sl_en[1] && sl_pl[1]) ? sl_pad[1] : 16'h0) |
				        ((sl_en[2] && sl_pl[2]) ? sl_pad[2] : 16'h0) | ((sl_en[3] && sl_pl[3]) ? sl_pad[3] : 16'h0);
				jpad1 <= ((sl_en[0] && !sl_kb[0] && !sl_pl[0]) ? sl_pad[0] : 16'h0) | ((sl_en[1] && !sl_kb[1] && !sl_pl[1]) ? sl_pad[1] : 16'h0) |
				         ((sl_en[2] && !sl_kb[2] && !sl_pl[2]) ? sl_pad[2] : 16'h0) | ((sl_en[3] && !sl_kb[3] && !sl_pl[3]) ? sl_pad[3] : 16'h0);
				jpad2 <= ((sl_en[0] && !sl_kb[0] && sl_pl[0]) ? sl_pad[0] : 16'h0) | ((sl_en[1] && !sl_kb[1] && sl_pl[1]) ? sl_pad[1] : 16'h0) |
				         ((sl_en[2] && !sl_kb[2] && sl_pl[2]) ? sl_pad[2] : 16'h0) | ((sl_en[3] && !sl_kb[3] && sl_pl[3]) ? sl_pad[3] : 16'h0);
				jaxis1 <= {dp1, st1l[16], st1r[16], st1l[15:0], st1r[15:0]};
				jaxis2 <= {dp2, st2l[16], st2r[16], st2l[15:0], st2r[15:0]};
				pad_stb <= 1;
			end
		end
	end

	always @(posedge clk) begin
		reg_ack <= 0;
		kbd_stb <= 0;
		if (rst) begin
			es <= E_IDLE; s_start <= 0; tick <= 0; ka <= 0; x_pending <= 0; x_done <= 0;
			poll_en <= 0; sof_en <= 0; bus_reset <= 0; ls <= 0; detached <= 0; m_busy <= 0;
			rq_pend <= 0; se0_n <= 0; sl_en <= 0; sl_due <= 0; sl_req <= 0; players <= 0;
			sl_kb <= 0; kbd <= 0; kbd_stb <= 1; m_ax <= 0; sl_axok <= 0; sl_axd <= 0;
			sl_ms <= 0; sl_mseen <= 0; m_short <= 0; mgen1 <= mgen1 + 1'd1; mgen2 <= mgen2 + 1'd1;
			for (k = 0; k < 4; k = k + 1) begin sl_dp[k] <= 0; sl_pad[k] <= 0; sl_len[k] <= 0; end
			prev_or <= 0; presses <= 0; press_hi <= 0; pcnt <= 0; pcnt_q <= 0;
			eng_rst <= 0; er_n <= 0; wd <= 0; wd_cnt <= 0;
		end else begin
			// frame start: SOF / keep-alive, per-slot poll intervals
			if (frame_end) begin
				if (sof_en) tick <= 1;
				for (k = 0; k < 4; k = k + 1)
					if (poll_en && sl_en[k]) begin
						if (sl_frm[k] + 1'd1 >= sl_ivl[k]) begin sl_frm[k] <= 0; sl_due[k] <= 1; end
						else sl_frm[k] <= sl_frm[k] + 1'd1;
					end
			end
			// detach: SE0 while not driving for > 4 us
			if (tx_oen && lsync == 2'b00 && !bus_reset) begin
				if (se0_n != 9'd200) se0_n <= se0_n + 1'd1;
				else if (!detached) begin
					detached <= 1;
					for (k = 0; k < 4; k = k + 1) begin sl_pad[k] <= 0; sl_dp[k] <= 0; end
					sl_axok <= 0; sl_axd <= 0;          // sticks: not valid, centred
					players <= 1;
					kbd <= 0; kbd_stb <= 1;
					sl_mseen <= 0; mgen1 <= mgen1 + 1'd1; mgen2 <= mgen2 + 1'd1;   // mice: a new generation
				end
			end else se0_n <= 0;

			// SIE handshake: hold start until the SIE takes it
			if (s_start && s_ack) begin s_start <= 0; acked <= 1; end
			if (txpop) tx_idx <= tx_idx + 1'd1;
			if (rxpush && !rx_idx[6]) rx_idx <= rx_idx + 1'd1;
			if (rxpush && owner_poll && rx_idx == 0) rx_first <= s_rxdata;

			case (es)
			E_IDLE:
				if (tick && s_idle && !eng_rst && !s_start && !bus_reset) begin
					tick <= 0;
					if (!ls) begin
						s_sof <= 1; s_in <= 0; s_pid <= 8'hA5;
						s_dev <= fnum[6:0]; s_ep <= fnum[10:7];
						s_start <= 1; acked <= 0; es <= E_RUN;
					end else begin
						ka <= 1; ka_n <= 0; es <= E_KA;
					end
				end else if (x_pending && can_start) begin
					x_pending <= 0; owner_poll <= 0;
					s_sof <= 0; s_in <= x_kind == 2'd2;
					s_pid <= x_kind == 2'd0 ? 8'h2D : x_kind == 2'd1 ? 8'hE1 : 8'h69;
					s_dev <= x_dev; s_ep <= x_ep; s_len <= x_kind == 2'd2 ? 7'd0 : x_len; s_tog <= x_tog;
					tx_idx <= 0; rx_idx <= 0;
					s_start <= 1; acked <= 0; es <= E_RUN;
				end else if (any_due && poll_en && can_start && !m_busy) begin
					sl_due[pick] <= 0; ps <= pick; rr <= pick + 2'd1; owner_poll <= 1;
					s_sof <= 0; s_in <= 1; s_pid <= 8'h69;
					s_dev <= sl_dev[pick]; s_ep <= sl_ep[pick]; s_len <= 0; s_tog <= 0;
					rx_idx <= 0;
					s_start <= 1; acked <= 0; es <= E_RUN;
				end
			E_KA: begin
				ka_n <= ka_n + 1'd1;
				if (ka_n == KA_LEN - 1) begin ka <= 0; es <= E_IDLE; end
			end
			E_RUN:
				if ((acked || (s_start && s_ack)) && !s_start && s_idle) begin
					es <= E_IDLE;
					if (s_sof) s_sof <= 0;
					else if (!owner_poll) begin
						x_code <= code_now; x_pid <= s_resp; x_rxlen <= rx_idx; x_done <= 1;
					end else begin
						sl_code[ps] <= code_now;
						if (code_now == R_OK) begin
							if ((s_resp == 8'h4B) == sl_tog[ps]) begin   // new data (not a repeat)
								sl_tog[ps] <= !sl_tog[ps];
								if (sl_en[ps] && (sl_rid[ps] == 0 || rx_first == sl_rid[ps])) begin
									cp_i <= 0; sl_len[ps] <= rx_idx > 7'd64 ? 7'd64 : rx_idx; es <= E_COPY;
									kb_new <= 0;
								end
							end
						end else if (code_now != R_NAK) begin
							sl_lerr[ps] <= code_now;
							if (sl_err[ps] != 8'hFF) sl_err[ps] <= sl_err[ps] + 1'd1;
						end
					end
				end
			E_COPY: begin
				// stage -> rep[ps]: address at k, stage_q valid at k+1, rep written at k+2
				st_a <= cp_i[5:0];
				cp_a1 <= cp_i[5:0]; cp_v1 <= cp_i < {1'b0, sl_len[ps]};
				cp_wa <= cp_a1; cp_w <= cp_v1;
				cp_i <= cp_i + 1'd1;
				if (cp_w && cp_wa[5:3] == 3'd0) kb_new[{cp_wa[2:0], 3'd0} +: 8] <= stage_q;   // bytes 0-7, for kbd
				if (cp_i == {1'b0, sl_len[ps]} + 8'd2) begin
					es <= E_IDLE; sl_cnt[ps] <= sl_cnt[ps] + 1'd1; sl_req[ps] <= 1; sl_axd[ps] <= 1;
					// a keyboard's report (its last byte was written on the clock before)
					// becomes kbd, unless it is the too-many-keys report (key codes 0x01):
					// then the last good report stays
					if (sl_kb[ps] && kb_new[23:16] != 8'h01) begin kbd <= kb_new; kb_src <= ps; kbd_stb <= 1; end
					// a mouse's report: its X (byte 1, signed) added once to its player's counter
					if (sl_ms[ps] && sl_en[ps]) begin
						if (sl_len[ps] >= 7'd3) begin
							if (sl_pl[ps]) mouse2 <= mouse2 + {{8{kb_new[15]}}, kb_new[15:8]};
							else           mouse1 <= mouse1 + {{8{kb_new[15]}}, kb_new[15:8]};
							sl_mseen[ps] <= 1;
						end else if (m_short != 8'hFF) m_short <= m_short + 1'd1;
					end
				end
			end
			default: es <= E_IDLE;
			endcase
			// engine watchdog (overrides the state machine above)
			if (eng_rst) begin
				er_n <= er_n + 1'd1;
				if (er_n == 4'd15) eng_rst <= 0;
			end
			wd <= es == E_RUN ? wd + 1'd1 : 17'd0;
			if (es == E_RUN && wd == WD_MAX) begin
				eng_rst <= 1; er_n <= 0; es <= E_IDLE; s_start <= 0; s_sof <= 0;
				if (wd_cnt != 8'hFF) wd_cnt <= wd_cnt + 1'd1;
				if (!s_sof) begin
					if (!owner_poll) begin x_code <= R_TIMEOUT; x_pid <= 0; x_rxlen <= 0; x_done <= 1; end
					else begin
						sl_code[ps] <= R_TIMEOUT; sl_lerr[ps] <= R_TIMEOUT;
						if (sl_err[ps] != 8'hFF) sl_err[ps] <= sl_err[ps] + 1'd1;
					end
				end
			end

			// -------------------------------------------------------- mapper
			// entry: [0] {valid, -, byte[5:0]}  [1] mode {invert, -, -, -, mode[3:0]}
			//        [2] bit / threshold / hat shift  [3] hat mask / keycode span
			// modes: 0 bit, 1 below, 2 above, 3 hat, 4 signed below, 5 signed above,
			//        6 keycode = [2] present in bytes byte..byte+[3]-1,
			//        7 whole-byte hat: byte < 8 and bit 'byte' of [3] (SHIELD: null 0x80)
			if (!m_busy && |sl_req && es != E_COPY && !rq_pend) begin
				ms <= mpick; sl_req[mpick] <= 0;
				m_busy <= 1; m_e <= 0; m_st <= 0; m_pad <= 0; m_dp <= 0; m_ax <= 0;
			end else if (m_busy && m_ax) begin
				// axis phase: rep[slot][top byte] for each of LX LY RX RY
				case (m_st)
				3'd0: begin rep_a <= {ms, ax_b0[{ms, m_ai}][5:0]}; m_st <= 3'd1; end
				3'd1: m_st <= 3'd2;
				default: begin
					sl_axok[{ms, m_ai}] <= ax_ok;
					sl_axv[{ms, m_ai}]  <= ax_ok ? ax_norm : 8'h80;
					if (m_ai == 2'd3) begin m_busy <= 0; m_ax <= 0; players <= 1; end
					else begin m_ai <= m_ai + 1'd1; m_st <= 3'd0; end
				end
				endcase
			end else if (m_busy) begin
				case (m_st)
				3'd0: begin map_a <= {ms, m_e, 2'd0}; m_st <= 3'd1; end
				3'd1: begin map_a <= {ms, m_e, 2'd1}; m_st <= 3'd2; end
				3'd2: begin m_b0 <= map_q; map_a <= {ms, m_e, 2'd2}; m_st <= 3'd3; end
				3'd3: begin m_b1 <= map_q; map_a <= {ms, m_e, 2'd3}; rep_a <= {ms, m_b0[5:0]}; m_st <= 3'd4; end
				3'd4: begin m_b2 <= map_q; m_k <= 0; m_hit <= 0; m_st <= 3'd5; end
				3'd5: begin
					// rep_q = rep[slot][byte + m_k]; map_q = entry byte 3 (map_a stays on it)
					case (m_b1[3:0])
					4'd0: m_hit <= rep_q[m_b2[2:0]];
					4'd1: m_hit <= rep_q < m_b2;
					4'd2: m_hit <= rep_q > m_b2;
					4'd3: m_hit <= ((rep_q >> m_b2[2:0]) & 4'hF) < 8 ? map_q[(rep_q >> m_b2[2:0]) & 3'h7] : 1'b0;
					4'd4: m_hit <= $signed(rep_q) < $signed(m_b2);
					4'd5: m_hit <= $signed(rep_q) > $signed(m_b2);
					4'd6: if (rep_q == m_b2 && m_b2 != 0) m_hit <= 1;
					4'd7: m_hit <= rep_q < 8 ? map_q[rep_q[2:0]] : 1'b0;
					default: m_hit <= 0;
					endcase
					if (m_b1[3:0] == 4'd6 && m_k + 1'd1 < map_q[3:0]) begin
						m_k <= m_k + 1'd1; rep_a <= {ms, m_b0[5:0] + m_k + 1'd1}; m_st <= 3'd6;
					end else m_st <= 3'd7;
				end
				3'd6: m_st <= 3'd5;      // wait for the next keycode byte
				3'd7: begin
					m_pad[m_e] <= m_b0[7] && (m_hit ^ m_b1[7]);
					// the four directions again, without axis compares (modes 1, 2, 4, 5)
					if (m_e < 4'd4) m_dp[m_e[1:0]] <= m_b0[7] && (m_hit ^ m_b1[7]) && !axis_mode;
					if (m_e == 4'd15) begin
						sl_pad[ms] <= sl_en[ms] ? {m_b0[7] && (m_hit ^ m_b1[7]), m_pad[14:0]} : 16'h0;
						sl_dp[ms]  <= sl_en[ms] ? m_dp : 4'h0;
						m_ax <= 1; m_ai <= 0; m_st <= 3'd0;   // then the axes
					end else begin m_e <= m_e + 1'd1; m_st <= 3'd0; end
				end
				endcase
			end
			// latch presses (rising edges of either player's pad) so short taps are never
			// lost between MCU polls; reading 0x024 returns and clears them (0x025 = high byte).
			// Counted too (0x026-0x029), so two quick taps between polls stay two.
			if (pad_stb) begin
				presses <= presses | ((pad1 | pad2) & ~prev_or);
				pcnt <= pcnt_add(pcnt, (pad1 | pad2) & ~prev_or);
				prev_or <= pad1 | pad2;
			end
			if (players && !(m_busy && (m_ax || (m_st == 3'd7 && m_e == 4'd15)))) players <= 0;

			// -------------------------------------------------------- register port
			if (reg_req) begin rq_pend <= 1; rq_we <= reg_we; rq_a <= reg_addr; rq_d <= reg_wdata; rq_wait <= 0; end
			// slot map/report reads wait for the mapper; staging reads wait for the copy
			if (rq_pend && !(m_busy && rq_slot && (rq_o[7:6] == 2'b01 || rq_o[7:6] == 2'b10)) &&
			    !(es == E_COPY && !rq_slot && rq_a[9:6] == 4'b0011)) begin
				rd_a <= rq_a[5:0];
				if (!m_busy) begin rep_a <= {rq_s, rq_a[5:0]}; map_a <= {rq_s, rq_a[5:0]}; end
				if (es != E_COPY) st_a <= rq_a[5:0];
				rq_wait <= rq_wait + 1'd1;
				if (rq_we) begin
					rq_pend <= 0; reg_ack <= 1;
					if (rq_slot) case (rq_o)
						8'h00: begin
							sl_en[rq_s] <= rq_d[0]; sl_pl[rq_s] <= rq_d[1]; sl_kb[rq_s] <= rq_d[2];
							// mice: a write to a slot that is or becomes a mouse starts a new generation of its
							// player, old and new (docs/MOUSE.md)
							sl_ms[rq_s] <= rq_d[3]; sl_mseen[rq_s] <= 0;
							if ((sl_ms[rq_s] && !sl_pl[rq_s]) || (rq_d[3] && !rq_d[1])) mgen1 <= mgen1 + 1'd1;
							if ((sl_ms[rq_s] && sl_pl[rq_s]) || (rq_d[3] && rq_d[1])) mgen2 <= mgen2 + 1'd1;
							sl_frm[rq_s] <= 0; sl_due[rq_s] <= 0;
							if (!rq_d[0]) begin sl_pad[rq_s] <= 0; sl_dp[rq_s] <= 0; end
							// sticks: not valid until the next report under this config
							sl_axd[rq_s] <= 0; sl_axok[{rq_s, 2'd0} +: 4] <= 4'h0;
							// kbd's slot turned off or no longer a keyboard: no keys
							if (rq_s == kb_src && (!rq_d[0] || !rq_d[2]) && kbd != 64'd0) begin kbd <= 0; kbd_stb <= 1; end
							players <= 1;
						end
						8'h01: sl_dev[rq_s] <= rq_d[6:0];
						8'h02: sl_ep[rq_s] <= rq_d[3:0];
						8'h03: sl_ivl[rq_s] <= rq_d == 0 ? 8'd1 : rq_d;
						8'h04: sl_tog[rq_s] <= rq_d[0];
						8'h05: sl_rid[rq_s] <= rq_d;
						8'h07: sl_err[rq_s] <= 0;            // write: clear the error count
						8'h0A: sl_req[rq_s] <= 1;
						8'h10, 8'h12, 8'h14, 8'h16: begin
							ax_b0[{rq_s, rq_o[2:1]}] <= rq_d;
							sl_axd[rq_s] <= 0; sl_axok[{rq_s, 2'd0} +: 4] <= 4'h0; players <= 1;
						end
						8'h11, 8'h13, 8'h15, 8'h17: begin
							ax_b1[{rq_s, rq_o[2:1]}] <= rq_d[1:0];
							sl_axd[rq_s] <= 0; sl_axok[{rq_s, 2'd0} +: 4] <= 4'h0; players <= 1;
						end
						default: ;
					endcase
					else case (rq_a[9:0])
						10'h002: begin bus_reset <= rq_d[0]; sof_en <= rq_d[1]; ls <= rq_d[2]; poll_en <= rq_d[3]; end
						10'h003: detached <= 0;
						10'h005: x_dev <= rq_d[6:0];
						10'h006: x_ep <= rq_d[3:0];
						10'h007: x_len <= rq_d[6:0] > 7'd64 ? 7'd64 : rq_d[6:0];
						10'h008: begin x_kind <= rq_d[1:0]; x_tog <= rq_d[7]; x_pending <= 1; x_done <= 0; end
						default: ;
					endcase
				end else if (rq_wait == 2'd2) begin
					rq_pend <= 0; reg_ack <= 1;
					if (rq_slot) casez (rq_o)
						8'h00: reg_rdata <= {4'd0, sl_ms[rq_s], sl_kb[rq_s], sl_pl[rq_s], sl_en[rq_s]};
						8'h01: reg_rdata <= {1'b0, sl_dev[rq_s]};
						8'h02: reg_rdata <= {4'd0, sl_ep[rq_s]};
						8'h03: reg_rdata <= sl_ivl[rq_s];
						8'h04: reg_rdata <= {7'd0, sl_tog[rq_s]};
						8'h05: reg_rdata <= sl_rid[rq_s];
						8'h06: reg_rdata <= sl_cnt[rq_s];
						8'h07: reg_rdata <= sl_err[rq_s];
						8'h08: reg_rdata <= {4'd0, sl_code[rq_s]};
						8'h09: reg_rdata <= {1'b0, sl_len[rq_s]};
						8'h0C: reg_rdata <= sl_pad[rq_s][7:0];
						8'h0D: reg_rdata <= sl_pad[rq_s][15:8];
						8'h0B: reg_rdata <= {4'd0, sl_lerr[rq_s]};
						8'h10, 8'h12, 8'h14, 8'h16: reg_rdata <= ax_b0[{rq_s, rq_o[2:1]}];
						8'h11, 8'h13, 8'h15, 8'h17: reg_rdata <= {6'd0, ax_b1[{rq_s, rq_o[2:1]}]};
						8'b01??????: reg_rdata <= map_q;       // +0x40 map
						8'b10??????: reg_rdata <= rep_q;       // +0x80 last report
						default: reg_rdata <= 8'h00;
					endcase
					else casez (rq_a[9:0])
						10'h000: reg_rdata <= {1'b0, es != E_IDLE || x_pending, ls, poll_en, detached,
						                       lsync != 2'b00, lsync[1], lsync[0]};
						10'h001: reg_rdata <= {6'd0, u_line};
						10'h002: reg_rdata <= {4'd0, poll_en, ls, sof_en, bus_reset};
						10'h003: reg_rdata <= {x_done, 3'd0, x_code};
						10'h004: reg_rdata <= {1'b0, x_rxlen};
						10'h009: reg_rdata <= fnum[7:0];
						10'h00A: reg_rdata <= {5'd0, fnum[10:8]};
						10'h00B: reg_rdata <= x_pid;
						10'h00C: reg_rdata <= rx_first;
						10'h00D: reg_rdata <= 8'h3F;           // features: [0] mapper mode 7, [1] engine watchdog, [2] slot +0x0B last error, [3] raw keyboard report, [4] analog sticks, [5] mice (older blocks read 0)
						10'h00F: reg_rdata <= m_short;         // mouse reports too short to hold X (saturating)
						10'h00E: reg_rdata <= wd_cnt;          // engine watchdog resets (saturating)
						10'h020: reg_rdata <= pad1[7:0];
						10'h021: reg_rdata <= pad1[15:8];
						10'h022: reg_rdata <= pad2[7:0];
						10'h023: reg_rdata <= pad2[15:8];
						10'h024: begin
							reg_rdata <= presses[7:0]; press_hi <= presses[15:8];
							presses <= pad_stb ? (pad1 | pad2) & ~prev_or : 16'h0;
							pcnt_q <= pcnt;
							pcnt <= pad_stb ? pcnt_add(32'd0, (pad1 | pad2) & ~prev_or) : 32'd0;
						end
						10'h025: reg_rdata <= press_hi;
						10'h026: reg_rdata <= pcnt_q[7:0];     // counts taken at the 0x024 read
						10'h027: reg_rdata <= pcnt_q[15:8];
						10'h028: reg_rdata <= pcnt_q[23:16];
						10'h029: reg_rdata <= pcnt_q[31:24];
						10'b0010??????: reg_rdata <= rx_q;     // 0x080-0x0BF manual IN data
						10'b0011??????: reg_rdata <= stage_q;  // 0x0C0-0x0FF poll staging (debug)
						default: reg_rdata <= 8'h00;
					endcase
				end
			end
		end
	end

	// buffer writes
	always @(posedge clk) begin
		if (rq_pend && rq_we && !rq_slot && rq_a[9:6] == 4'b0001) txbuf[rq_a[5:0]] <= rq_d;   // 0x040-0x07F
		if (rq_pend && rq_we && rq_slot && rq_o[7:6] == 2'b01) map[{rq_s, rq_a[5:0]}] <= rq_d; // slot +0x40
		if (rxpush && !owner_poll && !rx_idx[6]) rxbuf[rx_idx[5:0]] <= s_rxdata;
		if (rxpush && owner_poll && !rx_idx[6]) stage[rx_idx[5:0]] <= s_rxdata;
		if (cp_w) rep[{ps, cp_wa}] <= stage_q;
	end
endmodule
