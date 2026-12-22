// tl_audio_out: tangLoader master volume + I2S to the external MAX98357A.
// Shared by every core (docs/AUDIO.md). The core hands signed 16-bit samples
// to this module in the clk48 domain (it requests a new one with frame_start);
// this module scales them by the master volume and sends I2S.
//
// BCLK = 48 MHz / 16 = 3 MHz, 64 BCLK per frame -> 46.875 kHz (same as the
// board-proven nes_audio_i2s / DOSPGA path). gw_i2s_tx: from JSJ-DOSPGA-1.0.
//
// level (any clock domain, quasi-static): 0 mute, 1..31 = (level - 24) * 2 dB,
// so 24 is unity, 31 is +14 dB (clipped), 1 is -46 dB. The applied level moves
// one step per 1 ms towards the requested one, so changes do not click.
//
// Copyright (C) 2026 JSJ Designs LLC. GPLv3.

module tl_audio_out #(parameter ROUTE_SPEAKER = 0) (
	input             clk48,
	input             reset,          // clk48 domain
	input       [4:0] level,          // requested master volume
	input             mute,           // power-up / core mute (clk48 domain)
	input      [15:0] left,           // signed, clk48 domain
	input      [15:0] right,
	output            bclk,
	output            lrclk,
	output            data,
	output            frame_start,
	output [15:0]     pcm_left, pcm_right,
	input speaker_enable
);
	// level into clk48: take it once two samples agree
	reg [4:0] l1 = 0, l2 = 0, want = 5'd18;
	always @(posedge clk48) begin
		l1 <= level; l2 <= l1;
		if (l1 == l2) want <= l2;
	end
	// ramp: one step per 48 frames (1 ms)
	reg [4:0] cur = 0;
	reg [5:0] fr = 0;
	always @(posedge clk48)
		if (reset) begin cur <= 0; fr <= 0; end
		else if (frame_start) begin
			fr <= fr == 6'd47 ? 6'd0 : fr + 1'd1;
			if (fr == 0 && cur != want) cur <= cur < want ? cur + 1'd1 : cur - 1'd1;
		end
	function [11:0] gain(input [4:0] lv);
		case (lv)
		5'd0: gain = 12'd0;
		5'd1: gain = 12'd1;
		5'd2: gain = 12'd2;
		5'd3: gain = 12'd2;
		5'd4: gain = 12'd3;
		5'd5: gain = 12'd3;
		5'd6: gain = 12'd4;
		5'd7: gain = 12'd5;
		5'd8: gain = 12'd6;
		5'd9: gain = 12'd8;
		5'd10: gain = 12'd10;
		5'd11: gain = 12'd13;
		5'd12: gain = 12'd16;
		5'd13: gain = 12'd20;
		5'd14: gain = 12'd26;
		5'd15: gain = 12'd32;
		5'd16: gain = 12'd41;
		5'd17: gain = 12'd51;
		5'd18: gain = 12'd64;
		5'd19: gain = 12'd81;
		5'd20: gain = 12'd102;
		5'd21: gain = 12'd128;
		5'd22: gain = 12'd162;
		5'd23: gain = 12'd203;
		5'd24: gain = 12'd256;
		5'd25: gain = 12'd322;
		5'd26: gain = 12'd406;
		5'd27: gain = 12'd511;
		5'd28: gain = 12'd643;
		5'd29: gain = 12'd810;
		5'd30: gain = 12'd1019;
		5'd31: gain = 12'd1283;
		endcase
	endfunction
	// scale + clip (Q8 gain)
	reg  [11:0] g = 0;
	reg  [15:0] ol = 0, orr = 0;
	wire signed [28:0] pl = $signed(left) * $signed({1'b0, g});
	wire signed [28:0] pr = $signed(right) * $signed({1'b0, g});
	function [15:0] clip(input signed [28:0] p);
		clip = (p >>> 8) > 29'sd32767 ? 16'h7FFF : (p >>> 8) < -29'sd32768 ? 16'h8000 : p[23:8];
	endfunction
	always @(posedge clk48) begin
		g <= gain(cur);
		ol <= clip(pl);
		orr <= clip(pr);
	end
	assign pcm_left = reset || mute ? 16'd0 : ol;
	assign pcm_right = reset || mute ? 16'd0 : orr;
	reg [2:0] div = 0;
	always @(posedge clk48) div <= reset ? 3'd0 : div + 1'd1;
	gw_i2s_tx tx (.clk(clk48), .reset(reset), .half_tick(div == 3'd7), .mute(mute || (ROUTE_SPEAKER && !speaker_enable)),
		.left(ol), .right(orr), .bclk(bclk), .lrclk(lrclk), .data(data), .frame_start(frame_start));
endmodule
