// tl_usb_port: the USB input block as a core uses it. Puts tl_usb on its own
// 48 MHz clock and bridges the shell's core register port and the two player
// pad words and the raw keyboard report into the core's clock domain (toggle
// handshakes; register traffic is slow).
//
// Core register addresses 0x0000-0x07FF go to the USB block (docs/USB.md).
// Other addresses are left to other blocks (e.g. tl_audio_ctl at 0x0800); the
// core ORs the acks. An address nobody answers times out in the shell.
//
// Copyright (C) 2026 JSJ Designs LLC. GPLv3.

module tl_usb_port #(parameter RESETTABLE = 0) (
	input             rst,         // core-domain reset when RESETTABLE=1
	input             clk,         // core clock (shell clock)
	input             clk48,       // 48 MHz
	input             rst48,       // reset, clk48 domain
	inout             usb_dp,
	inout             usb_dn,
	input             creg_req,
	input             creg_we,
	input      [15:0] creg_addr,
	input      [7:0]  creg_wdata,
	output reg        creg_ack = 0,
	output reg [7:0]  creg_rdata = 0,
	output reg [15:0] pad1 = 0,    // clk domain
	output reg [15:0] pad2 = 0,
	output reg [15:0] jpad1 = 0,   // clk domain: the pads without keyboards (docs/USB.md)
	output reg [15:0] jpad2 = 0,
	output reg [37:0] jaxis1 = {6'd0, 32'h80808080},   // clk domain: analog sticks (docs/USB.md), with the pads
	output reg [37:0] jaxis2 = {6'd0, 32'h80808080},
	output reg [63:0] kbd = 0,     // clk domain: the raw keyboard report (docs/USB.md)
	output reg        kbd_stb = 0, // pulse when kbd changed
	// clk domain: the mice (docs/MOUSE.md), a coherent snapshot of {generation, mouse_ok, X counter} per
	// player. The core side keeps one request always outstanding: the clk48 side copies all six values
	// into a holding register when a request arrives, then acknowledges; the core copies the holding
	// register (unchanging until the next request) and requests again at once. mouse_stb pulses with
	// each new snapshot. Values in between may be skipped (movement is cumulative); the latest always
	// arrives, also after movement stops. One request is in flight at any time, so a core that must not
	// use a snapshot requested before some moment skips the next mouse_stb and takes the one after.
	output reg [15:0] mouse1 = 0,
	output reg [15:0] mouse2 = 0,
	output reg [7:0]  mgen1 = 0,
	output reg [7:0]  mgen2 = 0,
	output reg        mok1 = 0,
	output reg        mok2 = 0,
	output reg        mouse_stb = 0
);
	wire core_reset = RESETTABLE ? rst : 1'b0;
	wire usb_reset = RESETTABLE ? rst48 : 1'b0;
	// ---- core side: request
	reg        req_t = 0;
	reg        h_we = 0;
	reg [10:0] h_a = 0;
	reg [7:0]  h_d = 0;
	reg [2:0]  ack_s = 0;
	reg [7:0]  ack_d48 = 0;      // written in clk48, stable before ack toggles
	reg        ack_t48 = 0;
	wire       mine = creg_addr[15:11] == 0;
	always @(posedge clk or posedge core_reset) begin
		if (core_reset) begin req_t <= 0; h_we <= 0; h_a <= 0; h_d <= 0; ack_s <= 0; creg_ack <= 0; creg_rdata <= 0; end
		else begin
		creg_ack <= 0;
		ack_s <= {ack_s[1:0], ack_t48};
		if (creg_req && mine) begin h_we <= creg_we; h_a <= creg_addr[10:0]; h_d <= creg_wdata; req_t <= !req_t; end
		if (ack_s[2] != ack_s[1]) begin creg_ack <= 1; creg_rdata <= ack_d48; end
		end
	end

	// ---- clk48 side
	reg [2:0] req_s = 0;
	reg       u_req = 0;
	wire      u_ack;
	wire [7:0] u_rd;
	wire [15:0] u_pad1, u_pad2, u_jpad1, u_jpad2;
	wire [37:0] u_jaxis1, u_jaxis2;
	wire      u_stb;
	reg       pad_t48 = 0;
	wire [63:0] u_kbd;
	wire      u_kstb;
	reg       kbd_t48 = 0;
	always @(posedge clk48 or posedge usb_reset) begin
		if (usb_reset) begin req_s <= 0; u_req <= 0; ack_d48 <= 0; ack_t48 <= 0; pad_t48 <= 0; kbd_t48 <= 0; end
		else begin
		req_s <= {req_s[1:0], req_t};
		u_req <= req_s[2] != req_s[1];
		if (u_ack) begin ack_d48 <= u_rd; ack_t48 <= !ack_t48; end
		if (u_stb) pad_t48 <= !pad_t48;
		if (u_kstb) kbd_t48 <= !kbd_t48;
		end
	end
	wire [15:0] u_m1, u_m2; wire [7:0] u_g1, u_g2; wire u_o1, u_o2;   // the mice, clk48
	tl_usb usb (.clk(clk48), .rst(rst48), .usb_dp(usb_dp), .usb_dn(usb_dn),
		.reg_req(u_req), .reg_we(h_we), .reg_addr(h_a), .reg_wdata(h_d),
		.reg_ack(u_ack), .reg_rdata(u_rd), .pad1(u_pad1), .pad2(u_pad2), .pad_stb(u_stb),
		.kbd(u_kbd), .kbd_stb(u_kstb), .jpad1(u_jpad1), .jpad2(u_jpad2),
		.jaxis1(u_jaxis1), .jaxis2(u_jaxis2),
		.mouse1(u_m1), .mouse2(u_m2), .mgen1(u_g1), .mgen2(u_g2), .mok1(u_o1), .mok2(u_o2));

	// ---- mice: the snapshot handshake (above; tl_snap below)
	wire [49:0] m_snap; wire m_stb;
	tl_snap #(.W(50), .RESETTABLE(RESETTABLE)) msnap (.rst_s(usb_reset), .rst_d(core_reset), .clk_s(clk48), .src({u_g1, u_o1, u_m1, u_g2, u_o2, u_m2}), .clk_d(clk), .dst(m_snap), .stb(m_stb));
	always @(posedge clk or posedge core_reset) begin
		if (core_reset) begin mouse_stb <= 0; mgen1 <= 0; mok1 <= 0; mouse1 <= 0; mgen2 <= 0; mok2 <= 0; mouse2 <= 0; end
		else begin
		mouse_stb <= m_stb;
		if (m_stb) {mgen1, mok1, mouse1, mgen2, mok2, mouse2} <= m_snap;
		end
	end

	// ---- pad into the core domain (changes at most once per ms)
	reg [2:0] pad_s = 0;
	always @(posedge clk or posedge core_reset) begin
		if (core_reset) begin pad_s <= 0; pad1 <= 0; pad2 <= 0; jpad1 <= 0; jpad2 <= 0; jaxis1 <= {6'd0, 32'h80808080}; jaxis2 <= {6'd0, 32'h80808080}; end
		else begin
		pad_s <= {pad_s[1:0], pad_t48};
		if (pad_s[2] != pad_s[1]) begin pad1 <= u_pad1; pad2 <= u_pad2; jpad1 <= u_jpad1; jpad2 <= u_jpad2;
			jaxis1 <= u_jaxis1; jaxis2 <= u_jaxis2; end   // axes and validity cross together
		end
	end
	// ---- keyboard report into the core domain (changes at most once per ms)
	reg [2:0] kbd_s = 0;
	always @(posedge clk or posedge core_reset) begin
		if (core_reset) begin kbd_stb <= 0; kbd_s <= 0; kbd <= 0; end
		else begin
		kbd_stb <= 0;
		kbd_s <= {kbd_s[1:0], kbd_t48};
		if (kbd_s[2] != kbd_s[1]) begin kbd <= u_kbd; kbd_stb <= 1; end
		end
	end
endmodule

// tl_snap: a coherent snapshot of a value that may change on every clk_s clock, into clk_d
// (docs/MOUSE.md). The clk_d side keeps one request always outstanding (a toggle): the clk_s side,
// seeing it through two flip-flops, copies src into a holding register and toggles its acknowledge; the
// clk_d side, seeing that through two flip-flops, copies the holding register (which does not change
// until the next request) into dst, pulses stb and requests again. Every dst is a value src really had
// (at the copy); values in between may be skipped; requests never stop, so the latest value always
// arrives, also once src stops changing. Exactly one request is in flight at any time.
module tl_snap #(
	parameter integer W = 8,
	parameter RESETTABLE = 0
) (
	input              rst_s, rst_d,
	input              clk_s,
	input      [W-1:0] src,
	input              clk_d,
	output reg [W-1:0] dst = 0,
	output reg         stb = 0
);
	wire reset_s = RESETTABLE ? rst_s : 1'b0;
	wire reset_d = RESETTABLE ? rst_d : 1'b0;
	reg [W-1:0] hold = 0;
	reg [2:0]   req_s = 0;
	reg         ack_t = 0;
	reg         req_t = 1;       // clk_d: starts with a request outstanding
	reg [2:0]   ack_s = 0;
	always @(posedge clk_s or posedge reset_s) begin
		if (reset_s) begin req_s <= 0; hold <= 0; ack_t <= 0; end
		else begin
		req_s <= {req_s[1:0], req_t};
		if (req_s[2] != req_s[1]) begin hold <= src; ack_t <= !ack_t; end
		end
	end
	always @(posedge clk_d or posedge reset_d) begin
		if (reset_d) begin stb <= 0; ack_s <= 0; dst <= 0; req_t <= 1; end
		else begin
		stb <= 0;
		ack_s <= {ack_s[1:0], ack_t};
		if (ack_s[2] != ack_s[1]) begin dst <= hold; stb <= 1; req_t <= !req_t; end
		end
	end
endmodule
