// Shell v4 + tl_save_mirror: restore/game writes into the mirror, CREG_BLKRD
// of mirror bytes and the counter, SD_WRBLK of the buffer to an SD model.
`timescale 1ns/1ps
module GW_JTAG(input tck_pad_i, tms_pad_i, tdi_pad_i, output tdo_pad_o,
	output tck_o, tdi_o, test_logic_reset_o, run_test_idle_er1_o, run_test_idle_er2_o,
	shift_dr_capture_dr_o, update_dr_o, pause_dr_o, enable_er1_o, enable_er2_o,
	input tdo_er1_i, tdo_er2_i);
	assign {tdo_pad_o, tck_o, tdi_o, test_logic_reset_o, run_test_idle_er1_o, run_test_idle_er2_o,
	        shift_dr_capture_dr_o, update_dr_o, pause_dr_o, enable_er1_o, enable_er2_o} = 0;
endmodule

module tb;
	reg fclk = 0, clk = 0;
	always #7.7 fclk = ~fclk;      // 64.8 MHz
	always #23.1 clk = ~clk;       // 21.6 MHz
	wire sd_clk, sd_mosi, sd_cs_n;
	reg  sd_miso = 1;
	wire creg_req, creg_we, creg_ack; wire [15:0] creg_addr; wire [7:0] creg_wdata, creg_rdata;
	tl_shell #(.CLK_KHZ(64800)) sh (
		.clk(fclk), .tck_pad_i(1'b0), .tms_pad_i(1'b0), .tdi_pad_i(1'b0), .tdo_pad_o(),
		.sd_clk(sd_clk), .sd_mosi(sd_mosi), .sd_cs_n(sd_cs_n), .sd_miso(sd_miso),
		.rom_wr(), .rom_addr(), .rom_data(), .rom_ready(1'b1),
		.core_ctrl(), .core_status(16'h0), .core_info(32'h0), .menu_req(1'b0),
		.creg_req(creg_req), .creg_we(creg_we), .creg_addr(creg_addr), .creg_wdata(creg_wdata),
		.creg_ack(creg_ack), .creg_rdata(creg_rdata));
	reg we = 0, cnt = 0; reg [12:0] wa = 0; reg [7:0] wd = 0;
	tl_save_mirror m (.clk(clk), .we(we), .count(cnt), .wa(wa), .wd(wd),
		.rclk(fclk), .creg_req(creg_req), .creg_addr(creg_addr), .creg_ack(creg_ack), .creg_rdata(creg_rdata));

	// SD model: after 0xFE, collect 512 data + 2 CRC, answer 0xE5, then busy 3 bytes
	reg [7:0] rx = 0, tx = 8'hFF; reg [2:0] bp = 0;
	integer state = 0, n = 0; reg [7:0] got [0:511];
	always @(posedge sd_clk) if (!sd_cs_n) begin
		rx = {rx[6:0], sd_mosi};
		bp = bp + 1;
		if (bp == 0) begin
			tx = 8'hFF;
			case (state)
			0: if (rx == 8'hFE) begin state = 1; n = 0; end
			1: begin if (n < 512) got[n] = rx; n = n + 1; if (n == 514) begin state = 2; tx = 8'hE5; end end
			2: begin state = 3; n = 0; tx = 8'h00; end
			3: begin n = n + 1; tx = n < 3 ? 8'h00 : 8'hFF; if (n == 3) state = 0; end
			endcase
		end
	end
	always @(negedge sd_clk) sd_miso <= tx[7 - bp];
	initial sd_miso = 1;

	task cmd(input [31:0] c);
		begin
			@(posedge fclk); #1 force sh.cmd = c; force sh.cmd_stb = 1;
			@(posedge fclk); #1 force sh.cmd_stb = 0;
			@(posedge fclk); #1 release sh.cmd; release sh.cmd_stb;
			@(posedge fclk);
			while (sh.busy) @(posedge fclk);
			repeat (3) @(posedge fclk);
		end
	endtask
	task gw(input [12:0] a, input [7:0] d, input c);
		begin @(posedge clk); #1 we = 1; cnt = c; wa = a; wd = d; @(posedge clk); #1 we = 0; end
	endtask
	integer i, bad = 0;
	initial begin
		// restore pattern (not counted), then two game writes
		for (i = 0; i < 8192; i = i + 1) gw(i, (i * 7 + 3) & 8'hFF, 0);
		gw(13'h10, 8'hAA, 1); gw(13'h1FFF, 8'h55, 1);
		repeat (10) @(posedge fclk);
		// counter: 2 game writes -> Gray 3
		cmd(32'h2200_0A00); cmd(32'h1500_0003);
		if (sh.buf_mem[0] != 8 || sh.buf_mem[1] != 3 || sh.buf_mem[2] != 0) begin
			bad = bad + 1; $display("regs: %h %h %h", sh.buf_mem[0], sh.buf_mem[1], sh.buf_mem[2]);
		end
		// last 512 bytes of the mirror
		cmd(32'h2200_9E00); cmd(32'h1500_0000);
		if (sh.err) begin bad = bad + 1; $display("BLKRD err cnt=%0d addr=%h", sh.cnt, sh.creg_addr); end
		for (i = 0; i < 512; i = i + 1)
			if (sh.buf_mem[i] !== (i == 511 ? 8'h55 : ((7680 + i) * 7 + 3) & 8'hFF)) begin
				bad = bad + 1; if (bad < 5) $display("buf[%0d] = %h", i, sh.buf_mem[i]);
			end
		// buffer -> card
		cmd(32'h1000_0100);               // cs low, fast
		cmd(32'h1600_0000);
		if (sh.err || sh.rdata[7:0] != 8'hE5) begin bad = bad + 1; $display("WRBLK err=%0d resp=%h", sh.err, sh.rdata[7:0]); end
		for (i = 0; i < 512; i = i + 1)
			if (got[i] !== sh.buf_mem[i]) begin bad = bad + 1; if (bad < 8) $display("card[%0d] = %h want %h", i, got[i], sh.buf_mem[i]); end
		// a register nobody answers -> error, not a hang
		cmd(32'h2200_5000); cmd(32'h1500_0002);
		if (!sh.err) begin bad = bad + 1; $display("no error for an unmapped register"); end
		if (bad) $display("FAIL (%0d)", bad); else $display("PASS");
		$finish;
	end
	initial #200_000_000 begin $display("FAIL: timeout"); $finish; end
endmodule
