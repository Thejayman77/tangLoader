// Run from the project root with iverilog -g2012 -o /tmp/tb_hdmi_inputs
// fabric/video/{tl_hdmi_inputs.sv,sim/tb_hdmi_inputs.sv}, then vvp /tmp/tb_hdmi_inputs.
`timescale 1ps/1ps
module tb_hdmi_inputs;
    reg pixel_clock = 0, audio_clock = 0;
    always #8681 pixel_clock = !pixel_clock;
    always #10417 audio_clock = !audio_clock;

    integer pixel = 0, audio_cycles = 0, received = 0;
    reg [10:0] x = 0;
    reg [9:0] y = 0, frame_div = 0;
    reg speaker = 1;
    reg [15:0] source_pcm = 16'h1200;
    wire frame_start = frame_div == 0;
    wire [10:0] x8, y8, x5, y5;
    wire [15:0] pcm;
    wire sample_tick, speaker_data;

    tl_hdmi_inputs #(.PIX_LAT(8)) arcade (
        .pclk(pixel_clock), .clk48(audio_clock), .speaker_enable(speaker),
        .frame_start(frame_start), .i2s_data(1'b1), .hx(x), .vy(y), .pcm(source_pcm),
        .x(x8), .y(y8), .sample(pcm), .sample_tick(sample_tick), .speaker_data(speaker_data));
    tl_hdmi_inputs #(.PIX_LAT(5)) coco (
        .pclk(pixel_clock), .clk48(audio_clock), .speaker_enable(speaker),
        .frame_start(frame_start), .i2s_data(1'b1), .hx(x), .vy(y), .pcm(source_pcm),
        .x(x5), .y(y5), .sample(), .sample_tick(), .speaker_data());

    always @(posedge pixel_clock) begin
        if (pixel >= 8 && (x8 != (pixel-8)%1502 || y8 != (pixel-8)/1502%640 ||
                           x5 != (pixel-5)%1502 || y5 != (pixel-5)/1502%640))
            $fatal(1,"raster delay at pixel %d", pixel);
        if (sample_tick) begin
            if (pcm !== 16'h1200 + received) $fatal(1,"PCM sample %d", received);
            received = received + 1;
        end
        x <= x == 1501 ? 0 : x + 1'b1;
        if (x == 1501) y <= y == 639 ? 0 : y + 1'b1;
        pixel = pixel + 1;
    end
    always @(posedge audio_clock) begin
        if (audio_cycles%1000 == 999) source_pcm <= source_pcm + 1'b1;
        frame_div <= frame_div + 1'b1;
        if (frame_div == 4 && audio_cycles > 1024 && speaker_data !== speaker)
            $fatal(1,"speaker gate missed the frame boundary");
        if (frame_div == 8) speaker <= !speaker;
        // Allow the last sample to cross to the pixel clock.
        if (audio_cycles == 820010) begin
            if (received != 820) $fatal(1,"received %d samples",received);
            $display("PASS HDMI input timing, sample transfer and speaker gate");
            $finish;
        end
        audio_cycles = audio_cycles + 1;
    end
endmodule
