// tl_audio_ctl: master volume registers on the shell's core register port
// (shell clock). 0x800 level (0 mute, 24 unity, 31 max; rw), 0x801 [0] mute
// (rw). vol_up/vol_down (optional, same clock; tie 0 if unused) step the
// level by one; the MCU reads 0x800 back to remember such changes. The
// platform sets the volume from the in-game menu (docs/OSD.md), so cores
// normally tie them 0. docs/AUDIO.md.
//
// Copyright (C) 2026 JSJ Designs LLC. GPLv3.

module tl_audio_ctl #(
	parameter [4:0] LEVEL0 = 5'd18,
	parameter ROUTABLE = 0,
	parameter DVI_SELECT = 0
) (
	input             clk,
	input             creg_req,
	input             creg_we,
	input      [15:0] creg_addr,
	input      [7:0]  creg_wdata,
	output reg        creg_ack = 0,
	output reg [7:0]  creg_rdata = 0,
	input             vol_up,
	input             vol_down,
	output     [4:0]  level,
	output            mute,
	output reg [1:0]  route = 1,
	output reg        speaker_dvi = 0
);
	reg [4:0] lv = LEVEL0;
	reg       mu = 0;
	assign level = lv;
	assign mute = mu;
	wire mine = creg_addr[15:8] == 8'h08;
	always @(posedge clk) begin
		creg_ack <= 0;
		if (creg_req && mine) begin
			creg_ack <= 1;
			case (creg_addr[7:0])
			8'h00: begin creg_rdata <= {3'd0, lv}; if (creg_we) lv <= creg_wdata[4:0]; end
			8'h01: begin creg_rdata <= {7'd0, mu}; if (creg_we) mu <= creg_wdata[0]; end
			8'h02: begin
                // Signature distinguishes routing support from old cores reading zero.
                creg_rdata <= ROUTABLE ? {6'b101010, route} : 0;
                if (ROUTABLE && creg_we && creg_wdata[1:0] != 0) route <= creg_wdata[1:0];
            end
            8'h03: begin
                creg_rdata <= DVI_SELECT ? {7'h68, speaker_dvi} : 0;
                if (DVI_SELECT && creg_we) speaker_dvi <= creg_wdata[0];
            end
            default: creg_rdata <= 8'h00;
			endcase
		end else begin
			if (vol_up && lv != 5'd31) lv <= lv + 1'd1;
			if (vol_down && lv != 5'd1) lv <= lv - 1'd1;   // hotkeys never mute
		end
	end
endmodule
