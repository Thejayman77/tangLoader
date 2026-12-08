// Copied unchanged from JSJ-DOSPGA-1.0 gowin/rtl/gw_i2s_tx.v (board-proven there, and in tangLoaderNES).
// Stereo I2S transmitter: signed 16-bit PCM in 32-bit channel slots.
// All logic runs on clk. half_tick is a one-clk enable at twice BCLK;
// the clock generator and amplifier startup/shutdown belong to the caller.
// Inputs must be synchronous to clk. Both channels latch together at the
// left-channel boundary. mute takes effect on that same frame boundary.
module gw_i2s_tx (
    input wire clk, reset, half_tick, mute,
    input wire [15:0] left, right,
    output reg bclk, lrclk, data,
    output reg frame_start
);
    reg [5:0] slot;
    reg [15:0] left_q, right_q;
    always @(posedge clk) begin
        if (reset) begin
            bclk <= 1'b1;
            lrclk <= 1'b1;
            data <= 1'b0;
            slot <= 0;
            left_q <= 0;
            right_q <= 0;
            frame_start <= 0;
        end else begin
            frame_start <= 0;
            if (half_tick) begin
                bclk <= ~bclk;
                if (bclk) begin
                    // Change serial outputs only on the falling BCLK edge.
                    // Slot 0/32 changes LRCLK; MSB follows one bit later.
                    slot <= slot + 1'b1;
                    lrclk <= slot[5];
                    if (slot == 0) begin
                        left_q <= mute ? 16'b0 : left;
                        right_q <= mute ? 16'b0 : right;
                        frame_start <= 1;
                    end
                    if (slot >= 1 && slot <= 16)
                        data <= left_q[16-slot];
                    else if (slot >= 33 && slot <= 48)
                        data <= right_q[48-slot];
                    else
                        data <= 0;
                end
            end
        end
    end
endmodule
