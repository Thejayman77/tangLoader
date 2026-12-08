// tl_stream_cdc: the shell's byte stream (rom_wr/rom_addr/rom_data/rom_ready,
// shell clock) as one-clock strobes in the core's clock. Toggle handshake:
// one byte in flight, so the core sees each byte exactly once. The SD card
// delivers about one byte per 0.5 us; a round trip here is a few clocks of
// each domain.
//
// Copyright (C) 2026 JSJ Designs LLC. GPLv3.

module tl_stream_cdc (
	// shell side
	input             sclk,
	input             rom_wr,
	input      [23:0] rom_addr,
	input      [7:0]  rom_data,
	output            rom_ready,
	// core side
	input             cclk,
	output reg        stb = 0,         // one cclk per byte
	output reg [23:0] addr = 0,
	output reg [7:0]  data = 0
);
	reg        pend = 0, req_t = 0;
	reg [23:0] h_addr = 0;
	reg [7:0]  h_data = 0;
	reg [2:0]  ack_s = 0;
	reg        ack_t = 0;
	assign rom_ready = !pend;
	always @(posedge sclk) begin
		ack_s <= {ack_s[1:0], ack_t};
		if (rom_wr && !pend) begin h_addr <= rom_addr; h_data <= rom_data; pend <= 1; req_t <= !req_t; end
		else if (pend && ack_s[2] != ack_s[1]) pend <= 0;
	end
	reg [2:0] req_s = 0;
	always @(posedge cclk) begin
		req_s <= {req_s[1:0], req_t};
		stb <= 0;
		if (req_s[2] != req_s[1]) begin stb <= 1; addr <= h_addr; data <= h_data; ack_t <= !ack_t; end
	end
endmodule
