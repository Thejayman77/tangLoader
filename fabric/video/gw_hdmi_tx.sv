// HDMI data islands for a core with its own raster timing. x/y and all video
// inputs describe the same pixel. One packet per line leaves room for 48 kHz
// stereo (four samples per packet) and the clock and information packets.
module gw_hdmi_tx #(
    parameter H_ACTIVE=1024, H_TOTAL=1498, V_ACTIVE=600, V_TOTAL=640,
    parameter real PIXEL_HZ=57600000.0
) (
    input pclk, sclk, rst, de, hs, vs,
    input [10:0] x, y,
    input [23:0] rgb,
    input hdmi_enable, speaker_dvi, sample_tick,
    input [15:0] pcm_left, pcm_right,
    output tmds_clk_p, tmds_clk_n,
    output [2:0] tmds_d_p, tmds_d_n
);
    // Keep the HDMI carrier, packet timing and InfoFrames active in every
    // route. Only the PCM words sampled by the packet picker are muted.
    reg [1:0] audio_enable_sync = 0;
    always @(posedge pclk)
        audio_enable_sync <= {audio_enable_sync[0], hdmi_enable};
    // Compatibility mode uses DVI only for the speaker-only route.
    reg [1:0] dvi_sync = 0;
    reg dvi = 0;
    always @(posedge pclk) begin
        dvi_sync <= {dvi_sync[0], speaker_dvi};
        if (x == 0 && y == V_ACTIVE) dvi <= dvi_sync[1] && !audio_enable_sync[1];
    end
    wire dp = x >= H_ACTIVE+4 && x < H_ACTIVE+12;
    wire payload = x >= H_ACTIVE+14 && x < H_ACTIVE+46;
    wire dg = (x >= H_ACTIVE+12 && x < H_ACTIVE+14) ||
              (x >= H_ACTIVE+46 && x < H_ACTIVE+48);
    wire next_active = y < V_ACTIVE-1 || y == V_TOTAL-1;
    wire vp = next_active && x >= H_TOTAL-10 && x < H_TOTAL-2;
    wire vg = next_active && x >= H_TOTAL-2;
    wire [15:0] samples [1:0];
    assign samples[0] = audio_enable_sync[1] ? pcm_left : 16'd0;
    assign samples[1] = audio_enable_sync[1] ? pcm_right : 16'd0;
    wire [23:0] header;
    wire [55:0] sub [3:0];
    wire [4:0] count;
    wire [8:0] bits_out;
    packet_picker #(.VIDEO_ID_CODE(0), .VIDEO_RATE(PIXEL_HZ),
        .AUDIO_RATE(48000), .AUDIO_BIT_WIDTH(16)) packets (
        .clk_pixel(pclk), .clk_audio(sample_tick), .reset(rst),
        .video_field_end(x == H_ACTIVE-1 && y == V_ACTIVE-1),
        .packet_enable(x == H_ACTIVE+13), .packet_pixel_counter(count),
        .audio_sample_word(samples), .header(header), .sub(sub));
    packet_assembler assemble (.clk_pixel(pclk), .reset(rst),
        .data_island_period(payload), .header(header), .sub(sub),
        .packet_data(bits_out), .counter(count));

    reg [2:0] mode;
    reg [5:0] ctrl;
    reg [11:0] island;
    reg [23:0] pixel;
    always @(posedge pclk) begin
        mode <= rst ? 0 : dvi ? (de ? 1 : 0) : dg ? 4 : payload ? 3 : vg ? 2 : de ? 1 : 0;
        ctrl <= {1'b0, dp && !dvi, 1'b0, (dp || vp) && !dvi, vs, hs};
        island <= {bits_out[8:1], 1'b1, bits_out[0], vs, hs};
        pixel <= rgb;
    end
    wire [9:0] sym [0:3];
    for (genvar i=0; i<3; i++) begin : enc
        tmds_channel #(.CN(i)) encoder (.clk_pixel(pclk),
            .video_data(pixel[8*i+:8]), .data_island_data(island[4*i+:4]),
            .control_data(ctrl[2*i+:2]), .mode(mode), .tmds(sym[i]));
    end
	assign sym[3] = 10'b0000011111;	// TMDS clock: one pixel period per symbol

	wire [3:0] ser;
	genvar c;
	generate for (c = 0; c < 4; c = c + 1) begin : ch
		// D0 goes out first; TMDS sends LSB first.
		OSER10 #(.GSREN("false"), .LSREN("true")) ser10 (
			.Q(ser[c]),
			.D0(sym[c][0]), .D1(sym[c][1]), .D2(sym[c][2]), .D3(sym[c][3]), .D4(sym[c][4]),
			.D5(sym[c][5]), .D6(sym[c][6]), .D7(sym[c][7]), .D8(sym[c][8]), .D9(sym[c][9]),
			.PCLK(pclk), .FCLK(sclk), .RESET(rst)
		);
	end endgenerate

	TLVDS_OBUF obuf_b   (.I(ser[0]), .O(tmds_d_p[0]), .OB(tmds_d_n[0]));
	TLVDS_OBUF obuf_g   (.I(ser[1]), .O(tmds_d_p[1]), .OB(tmds_d_n[1]));
	TLVDS_OBUF obuf_r   (.I(ser[2]), .O(tmds_d_p[2]), .OB(tmds_d_n[2]));
	TLVDS_OBUF obuf_clk (.I(ser[3]), .O(tmds_clk_p),  .OB(tmds_clk_n));
endmodule
