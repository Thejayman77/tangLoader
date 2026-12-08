// Clock startup helpers. Gowin UG286 requires >=2 ms continuously valid LOCK.
// QUALIFY_CYCLES=54000 uses the board's independent 27 MHz reference clock.
// A low LOCK asynchronously clears ALL qualification state, including pulses
// between reference edges. Assertion is synchronized before counting begins.
module tl_pll_qualify #(
    parameter integer QUALIFY_CYCLES = 54000
) (
    input ref_clk,
    input pll_lock,
    output ready
);
    localparam integer W = QUALIFY_CYCLES < 2 ? 1 : $clog2(QUALIFY_CYCLES);
    reg [2:0] lock_sync = 0;
    reg [W-1:0] count = 0;
    reg qualified = 0;
    assign ready = qualified;
    always @(posedge ref_clk or negedge pll_lock) begin
        if (!pll_lock) begin
            lock_sync <= 0; count <= 0; qualified <= 0;
        end else begin
            lock_sync <= {lock_sync[1:0], 1'b1};
            if (!lock_sync[2]) begin count <= 0; qualified <= 0; end
            else if (!qualified) begin
                if (count == QUALIFY_CYCLES - 1) qualified <= 1;
                else count <= count + 1'b1;
            end
        end
    end
endmodule

// Assert with a stopped destination clock; release only on destination edges.
// HOLD_CYCLES optionally retains a core's existing post-clock settling period.
module tl_domain_reset #(
    parameter integer HOLD_CYCLES = 1
) (
    input clk,
    input async_reset,
    output reset
);
    localparam integer W = HOLD_CYCLES < 2 ? 1 : $clog2(HOLD_CYCLES);
    reg [2:0] release_sync = 3'b111;
    reg [W-1:0] count = 0;
    reg held = 1;
    assign reset = held | release_sync[2];
    always @(posedge clk or posedge async_reset) begin
        if (async_reset) release_sync <= 3'b111;
        else release_sync <= {release_sync[1:0], 1'b0};
    end
    always @(posedge clk or posedge release_sync[2]) begin
        if (release_sync[2]) begin count <= 0; held <= 1; end
        else if (held) begin
            if (count == HOLD_CYCLES - 1) held <= 0;
            else count <= count + 1'b1;
        end
    end
endmodule
