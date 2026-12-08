// tl_save_mirror's byte size (0xA03/0xA04) and fill value: a 64-byte
// mirror filled with 0xFF (an EAROM) and the NES's 8 KB one unchanged.
`timescale 1ns/1ps
module tb_mirror_bytes;
	reg clk = 0; always #5 clk = !clk;
	reg req = 0; reg [15:0] addr = 0;
	wire ack6, ack13; wire [7:0] q6, q13;
	reg we = 0; reg [5:0] wa = 0; reg [7:0] wdat = 0;
	tl_save_mirror #(.AW(6), .FILL(8'hFF)) m6 (.clk(clk), .we(we), .count(1'b1), .wa(wa), .wd(wdat),
		.rclk(clk), .creg_req(req), .creg_addr(addr), .creg_ack(ack6), .creg_rdata(q6));
	tl_save_mirror #(.AW(13)) m13 (.clk(clk), .we(1'b0), .count(1'b0), .wa(13'd0), .wd(8'd0),
		.rclk(clk), .creg_req(req), .creg_addr(addr), .creg_ack(ack13), .creg_rdata(q13));
	integer bad = 0;
	reg [7:0] r6, r13;
	task rd(input [15:0] a);
		begin
			@(negedge clk) begin addr = a; req = 1; end
			@(negedge clk) req = 0;
			while (!ack6) @(negedge clk);
			r6 = q6; r13 = q13;
		end
	endtask
	task check(input [15:0] a, input [7:0] w6, input [7:0] w13);
		begin
			rd(a);
			// the 8 KB mirror has no fill (its unwritten bytes are X here, 0 in the BSRAM): its registers only
			if (r6 !== w6 || (a[15:8] == 8'h0A && r13 !== w13)) begin bad = bad + 1; $display("FAIL %h: 64-byte %h (want %h), 8 KB %h (want %h)", a, r6, w6, r13, w13); end
			else $display("ok   %h: %h %h", a, r6, r13);
		end
	endtask
	initial begin
		check(16'h0A00, 8'h00, 8'h08);      // KB
		check(16'h0A03, 8'h40, 8'h00);      // bytes, low
		check(16'h0A04, 8'h00, 8'h20);      // bytes, high
		check(16'h8000, 8'hFF, 8'h00);      // fill
		check(16'h803F, 8'hFF, 8'h00);
		@(negedge clk) begin we = 1; wa = 6'd5; wdat = 8'h12; end
		@(negedge clk) we = 0;
		check(16'h8005, 8'h12, 8'h00);
		check(16'h8006, 8'hFF, 8'h00);
		if (bad == 0) $display("PASS"); else $display("FAIL: %0d", bad);
		$finish;
	end
endmodule
