// tl_hotkeys: the platform's one hotkey, from the USB pad words, any player.
//   Select + Start held 1 s     (every pad, including pads without Home)
//   Home (pad bit 14) or F12 (pad bit 15, keyboards)   pressed
// raises menu_req (one-clock pulse; the shell latches it). The MCU then opens
// the in-game menu (docs/OSD.md) or, for a core without one, the main menu.
// Pads: docs/USB.md.
//
// Copyright (C) 2026 JSJ Designs LLC. GPLv3.

module tl_hotkeys #(
	parameter CLK_HZ = 64800000,
	parameter RESETTABLE = 0
) (
	input             clk,
	input             rst, // used when RESETTABLE=1; async assert, sync release
	input      [15:0] pad1,
	input      [15:0] pad2,
	output reg        menu_req = 0
);
	localparam HOLD = CLK_HZ;              // 1 s
	wire [15:0] p = pad1 | pad2;
	wire home = p[14] | p[15];
	reg  home_q = 0;
	reg  [31:0] combo_n = 0;
	wire reset = RESETTABLE ? rst : 1'b0;
	always @(posedge clk or posedge reset) begin
		if (reset) begin menu_req <= 0; home_q <= 0; combo_n <= 0; end
		else begin
		menu_req <= 0;
		home_q <= home;
		if (home && !home_q) menu_req <= 1;
		if (p[10] & p[11]) begin
			if (combo_n == HOLD) menu_req <= 1;
			if (combo_n <= HOLD) combo_n <= combo_n + 1'd1;
		end else combo_n <= 0;
		end
	end
endmodule
