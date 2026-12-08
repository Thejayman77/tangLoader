// tl_audio_gain: the master-volume scale of tl_audio_out as a module, for
// cores that apply the volume in their own mixer instead of through
// tl_audio_out (DOSPGA: its mix is wider than 16 bits, so the core's trim and
// the master volume are applied together and clipped once). Q8 gain: 256 is
// unity (level 24), 2 dB per level, 0 = mute, 31 = +14 dB. The table is the
// same as tl_audio_out's; fabric/audio/sim/check_gain.sh compares the two.
//
// Copyright (C) 2026 JSJ Designs LLC. GPLv3.

module tl_audio_gain (   // q8 = gain for level
	input      [4:0]  level,
	output     [11:0] q8
);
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
	assign q8 = gain(level);
endmodule
