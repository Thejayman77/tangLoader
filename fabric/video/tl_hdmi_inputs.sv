// Align raster coordinates to the core's registered RGB/sync pipeline and
// transfer post-volume mono samples from the 48 MHz I2S domain to video.
module tl_hdmi_inputs #(parameter PIX_LAT = 8) (
    input pclk, clk48, speaker_enable, frame_start, i2s_data,
    input [10:0] hx, input [9:0] vy, input [15:0] pcm,
    output [10:0] x, y, output reg [15:0] sample = 0,
    output reg sample_tick = 0, output speaker_data
);
    reg [20:0] coords [0:PIX_LAT-1];
    always @(posedge pclk) begin
        coords[0] <= {vy,hx};
        for (integer i=1; i<PIX_LAT; i=i+1) coords[i] <= coords[i-1];
    end
    assign {y,x} = {1'b0,coords[PIX_LAT-1]};
    reg [1:0] speaker_sync = 3;
    reg speaker_on = 1;
    reg [9:0] divider = 0;
    reg toggle = 0;
    reg [15:0] held = 0;
    always @(posedge clk48) begin
        speaker_sync <= {speaker_sync[0],speaker_enable};
        if (frame_start) speaker_on <= speaker_sync[1];
        if (divider == 999) begin
            divider <= 0;
            held <= pcm;
            toggle <= !toggle;
        end else divider <= divider + 1'b1;
    end
    assign speaker_data = speaker_on && i2s_data;
    reg [2:0] sync = 0;
    always @(posedge pclk) begin
        sync <= {sync[1:0],toggle};
        sample_tick <= sync[2] ^ sync[1];
        if (sync[2] != sync[1]) sample <= held;
    end
endmodule
