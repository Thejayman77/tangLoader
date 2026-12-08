// tl_sdram: controller for the Tang Nano 20K's in-package SDRAM (32-bit,
// 4 banks x 2048 rows x 256 columns = 8 MB), run on the core's own clock so
// the core needs no clock crossing to reach it (first user: the Atari 2600
// core's frame buffers, tangLoaderAtari2600 docs/VIDEO.md).
//
// Clocking: the SDRAM clock pin is the controller clock inverted (an ODDR
// driving 0 then 1), so commands launched on a rising edge k are sampled half
// a clock later, at the SDRAM's edge k+0.5. With CL 2 the read data is valid
// at the SDRAM's second edge after that, k+2.5: the part drives it tAC after
// k+1.5 and holds it until tOH after k+2.5. It is captured on the falling
// edge at k+2.5 (RD_NEG = 1, the Tang Nano 20K: measured 2026-11-27, the
// board's round-trip delay puts that edge inside the data) or on the rising
// edge at k+2 (RD_NEG = 0). CL 2, burst length 1, every access
// auto-precharged.
//
// Ports (all in clk):
//   write: wr_req with wr_addr (word), wr_data, wr_be held until wr_ack; the
//          ack comes on the clock the WRITE command goes out, so once a write
//          is acked it has reached the SDRAM.
//   read:  rd_req with rd_row (the 13-bit {row, bank} index) held until
//          rd_ack; then RD_WORDS words (VAR_LEN = 1: rd_len words, 1-256,
//          taken with the request) from column 0 of that row come out as
//          rd_valid / rd_col / rd_data, in column order, then rd_done.
//   Writes win over reads; refresh wins over both. Nothing is taken before
//   init_done.
//
// Single-access mode (SINGLE = 1; first user: the CoCo 2 core's SAM,
// tangLoaderCoCo2 docs/SAM_TIMING.md). The wr_*/rd_* ports and the internal
// refresh are unused; one port takes one word per request:
//   sa_req is a one-clock request, sampled with sa_we / sa_ref, sa_addr
//   ({row, bank, col}), sa_wdata and sa_be at the rising edge k where it is
//   high (all latched there). Edge k is the acceptance edge; times below
//   count from it.
//   - read:    ACTIVATE at k, READ (auto precharge) at k+2; the word comes
//              out as rd_valid / rd_data registered at edge k+3+RD_LAT
//              (k+6 with RD_NEG = 1, k+5 with RD_NEG = 0), for one clock.
//              The next request may be sampled at k+7.
//   - write:   ACTIVATE at k, WRITE (auto precharge) at k+2; next at k+8.
//   - refresh: REFRESH at k; next at k+5. The controller makes no refresh
//              of its own after initialization, so the user owns the 7.8 us
//              rule.
//   No queuing: a request sampled before the next one may be is ignored and
//   pulses sa_err (for tests). Requests while init_done is low are ignored
//   without sa_err. In this mode init_done is also low on every clock rst is
//   high, so a user that sends nothing while init_done is low never has a
//   request ignored. On rst a read in flight is dropped: any rd_valid after
//   it comes with init_done low.
//
// Column reads (COL_RD = 1, with VAR_LEN = 1; first user: tangCade's
// Arkanoid graphics, docs/SDRAM_COLUMN_READS.md): a read starts at column
// rd_col0 (taken with rd_req) instead of 0 and gives rd_len words, columns
// rd_col0 up; rd_col is the absolute column. rd_col0 + rd_len must not
// exceed 256 and rd_len must be 1-256: a read never crosses its row (a
// caller's contract; simulation stops on a request that breaks it). With
// COL_RD = 0, rd_col0 is ignored and the controller is as before.
//
// Copyright (C) 2026 JSJ Designs LLC. GPLv3.

module tl_sdram #(
	parameter integer CLK_HZ   = 57_600_000,
	parameter integer RD_WORDS = 40,         // words per read burst (one picture row)
	parameter         RD_NEG   = 1,
	parameter         SINGLE   = 0,          // 1: single-access port (sa_*)
	parameter         VAR_LEN  = 0,          // 1: each read's length from rd_len (1-256 words), not RD_WORDS
	parameter         COL_RD   = 0           // 1 (with VAR_LEN): each read starts at column rd_col0, not 0
) (
	input             clk,
	input             rst,
	output            init_done,
	// write
	input             wr_req,
	input      [20:0] wr_addr,               // {row[10:0], bank[1:0], col[7:0]}
	input      [31:0] wr_data,
	input      [3:0]  wr_be,
	output reg        wr_ack = 0,
	// read
	input             rd_req,
	input      [12:0] rd_row,                // {row, bank}
	input      [8:0]  rd_len,                // VAR_LEN: words to read (1-256), taken with rd_req
	input      [7:0]  rd_col0,               // COL_RD: the first column, taken with rd_req (rd_col0 + rd_len <= 256)
	output reg        rd_ack = 0,
	output reg        rd_valid = 0,
	output reg [7:0]  rd_col = 0,
	output reg [31:0] rd_data = 0,
	output reg        rd_done = 0,
	// single-access port (SINGLE = 1); the read word comes out on rd_valid / rd_data
	input             sa_req,
	input             sa_we,
	input             sa_ref,
	input      [20:0] sa_addr,               // {row[10:0], bank[1:0], col[7:0]}
	input      [31:0] sa_wdata,
	input      [3:0]  sa_be,
	output reg        sa_err = 0,
	// SDRAM pins
	output            sdram_clk,
	output            sdram_cke,
	output            sdram_cs_n,
	output            sdram_ras_n,
	output            sdram_cas_n,
	output            sdram_we_n,
	output reg [10:0] sdram_addr = 0,
	output reg [1:0]  sdram_ba = 0,
	output reg [3:0]  sdram_dqm = 4'hF,
	inout      [31:0] sdram_dq
);
	// init_done: in SINGLE mode it is also low on any clock rst is high, so it
	// is low on every clock a request would be ignored (rst takes effect on
	// its first clock; the register falls a clock later)
	reg init_r = 0;
	assign init_done = init_r & ~(SINGLE & rst);

`ifdef SIM
	initial if (COL_RD && !VAR_LEN) $fatal(1, "tl_sdram: COL_RD NEEDS VAR_LEN");
`endif
	localparam CL = 2;
	localparam [10:0] MODE = {4'b0000, 3'd2, 1'b0, 3'b000};   // CL 2, sequential, burst 1
	localparam integer T_RP = 2, T_RC = 4, T_RCD = 2, T_DAL = 4;   // clocks at <= 66 MHz
	localparam integer WAIT_INIT = CLK_HZ / 5000;                  // 200 us
	localparam integer REF_EVERY = CLK_HZ / 128205;                // 7.8 us

	localparam [3:0] C_NOP = 4'b1111, C_ACT = 4'b0011, C_RD = 4'b0101, C_WR = 4'b0100,
	                 C_PRE = 4'b0010, C_REF = 4'b0001, C_MRS = 4'b0000;
	reg [3:0] cmd = C_NOP;
	assign {sdram_cs_n, sdram_ras_n, sdram_cas_n, sdram_we_n} = cmd;
	assign sdram_cke = 1'b1;

	// clock out: inverted controller clock
`ifdef SIM
	assign sdram_clk = ~clk;
`else
	ODDR oclk (.D0(1'b0), .D1(1'b1), .TX(1'b0), .CLK(clk), .Q0(sdram_clk), .Q1());
`endif

	// data bus
	reg        dq_oe = 0;
	reg [31:0] dq_out = 0;
	assign sdram_dq = dq_oe ? dq_out : 32'bz;
	reg [31:0] dq_neg = 0, dq_cap = 0;
	always @(negedge clk) dq_neg <= sdram_dq;
	always @(posedge clk) dq_cap <= RD_NEG ? dq_neg : sdram_dq;
	// capture pipeline: a READ issued at edge k is sampled at k+CL+0.5 (falling
	// edge, into dq_neg) and lands in dq_cap at k+CL+1 (RD_NEG = 1); with
	// RD_NEG = 0 it is sampled at k+CL into dq_cap. RD_LAT is when dq_cap holds
	// it, in clocks after the command.
	localparam integer RD_LAT = RD_NEG ? CL + 1 : CL;
	reg [7:0]      col = 0;                     // next column of a read burst
	reg [RD_LAT:0] rd_pipe = 0;                 // bit i: a read issued i clocks ago
	reg [7:0]      col_pipe [0:RD_LAT];
	reg [RD_LAT:0] last_pipe = 0;
	integer i;
	always @(posedge clk) begin
		rd_valid <= rd_pipe[RD_LAT];
		rd_col   <= col_pipe[RD_LAT];
		rd_data  <= dq_cap;
		rd_done  <= rd_pipe[RD_LAT] & last_pipe[RD_LAT];
		col_pipe[0] <= col;
		for (i = RD_LAT; i > 0; i = i - 1) col_pipe[i] <= col_pipe[i-1];
	end

	// state machine
	localparam S_INIT = 0, S_IDLE = 1, S_WAIT = 2, S_READ = 3, S_WRITE = 4;
	reg [2:0]  st = S_INIT;
	reg [14:0] cnt = 0;                         // init wait / generic delay
	reg [3:0]  ist = 0;                         // init step
	reg [9:0]  ref_cnt = 0;
	reg        ref_due = 0;
	reg [12:0] row_l = 0;
	reg        is_rd = 0;
	reg [3:0]  be_l = 0;                        // SINGLE: latched byte enables
	reg [7:0]  last_col = RD_WORDS - 1;         // VAR_LEN: this read's last column
	wire       rd_last = SINGLE ? 1'b1 : VAR_LEN ? (col == last_col) : (col == RD_WORDS - 1);

	always @(posedge clk) begin
		cmd <= C_NOP; dq_oe <= 0; sdram_dqm <= 4'hF;
		wr_ack <= 0; rd_ack <= 0; sa_err <= 0;
		rd_pipe <= {rd_pipe[RD_LAT-1:0], 1'b0};
		last_pipe <= {last_pipe[RD_LAT-1:0], 1'b0};
		if (ref_cnt == REF_EVERY[9:0]) ref_due <= 1; else ref_cnt <= ref_cnt + 1'd1;
		if (cnt != 0) cnt <= cnt - 1'd1;

		if (rst) begin
			st <= S_INIT; cnt <= WAIT_INIT[14:0]; ist <= 0; init_r <= 0;
			ref_cnt <= 0; ref_due <= 0; rd_pipe <= 0; last_pipe <= 0;
		end else case (st)
		S_INIT: if (cnt == 0) begin
			ist <= ist + 1'd1;
			case (ist)
			0: begin cmd <= C_PRE; sdram_addr[10] <= 1'b1; cnt <= T_RP - 1; end
			1, 2, 3, 4, 5, 6, 7, 8: begin cmd <= C_REF; cnt <= T_RC - 1; end
			9: begin cmd <= C_MRS; sdram_ba <= 0; sdram_addr <= MODE; cnt <= 2; end
			default: begin st <= S_IDLE; init_r <= 1; ref_cnt <= 0; end
			endcase
		end
		S_IDLE: if (SINGLE) begin
			if (sa_req) begin
				if (sa_ref) begin
					cmd <= C_REF; cnt <= T_RC - 1; st <= S_WAIT;
				end else begin
					cmd <= C_ACT; {sdram_addr, sdram_ba} <= sa_addr[20:8]; col <= sa_addr[7:0];
					dq_out <= sa_wdata; be_l <= sa_be;
					cnt <= T_RCD - 1; st <= sa_we ? S_WRITE : S_READ;
				end
			end
		end else if (ref_due) begin
			cmd <= C_REF; ref_due <= 0; ref_cnt <= 0; cnt <= T_RC - 1; st <= S_WAIT;
		end else if (wr_req) begin
			cmd <= C_ACT; {sdram_addr, sdram_ba} <= wr_addr[20:8]; is_rd <= 0;
			cnt <= T_RCD - 1; st <= S_WRITE;
		end else if (rd_req) begin
			cmd <= C_ACT; {sdram_addr, sdram_ba} <= rd_row; row_l <= rd_row; rd_ack <= 1;
			col <= COL_RD ? rd_col0 : 8'd0; cnt <= T_RCD - 1; st <= S_READ;
			if (VAR_LEN) last_col <= (COL_RD ? rd_col0 : 8'd0) + rd_len[7:0] - 1'd1;   // length 256 from 0 -> 255
		end
		S_WRITE: if (cnt == 0) begin
			cmd <= C_WR; sdram_addr <= {3'b100, SINGLE ? col : wr_addr[7:0]};   // A10 = auto precharge
			if (!SINGLE) dq_out <= wr_data;
			dq_oe <= 1; sdram_dqm <= ~(SINGLE ? be_l : wr_be); wr_ack <= !SINGLE;
			cnt <= T_DAL; st <= S_WAIT;
		end
		S_READ: if (cnt == 0) begin
			cmd <= C_RD; sdram_dqm <= 4'h0;
			sdram_addr <= {rd_last, 2'b00, col};   // A10 on the last
			rd_pipe[0] <= 1'b1; last_pipe[0] <= rd_last;
			if (rd_last) begin cnt <= T_RP + 1; st <= S_WAIT; end
			col <= col + 1'd1;
		end
		S_WAIT: if (cnt == 0) st <= S_IDLE;
		default: st <= S_IDLE;
		endcase
`ifdef SIM
		// COL_RD: a read being accepted (the idle branch above takes it) must have 1 <= rd_len <= 256 and stay
		// in its row, rd_col0 + rd_len <= 256 (summed in 10 bits: no wrap); otherwise the simulation stops
		if (COL_RD && !SINGLE && st == S_IDLE && !rst && !ref_due && !wr_req && rd_req &&
		    (rd_len == 9'd0 || rd_len > 9'd256 || {2'b00, rd_col0} + {1'b0, rd_len} > 10'd256))
			$fatal(1, "tl_sdram: COLUMN READ OUT OF ROW (col %0d, len %0d)", rd_col0, rd_len);
`endif
		// SINGLE: a request while the controller isn't idle (after init) is
		// not taken
		if (SINGLE && sa_req && !rst && init_r && st != S_IDLE) sa_err <= 1;
	end
endmodule
