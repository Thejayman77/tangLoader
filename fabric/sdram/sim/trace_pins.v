// trace_pins: a second top module for the existing benches (tb_sdram.v,
// tb_single.v). It writes every clock's SDRAM command, address, bank, DQM,
// driven data and the user-side outputs to trace.txt, so that two
// controller versions can be compared clock for clock (run.sh: the
// committed controller against this one, with COL_RD off).
`timescale 1ns/1ps
module trace_pins;
	integer f; initial f = $fopen("trace.txt", "w");
	always @(posedge tb.clk)
		$fdisplay(f, "%b%b%b%b %h %h %h %h %b%b%b%b%b %h %h", tb.dut.sdram_cs_n, tb.dut.sdram_ras_n, tb.dut.sdram_cas_n,
			tb.dut.sdram_we_n, tb.dut.sdram_addr, tb.dut.sdram_ba, tb.dut.sdram_dqm, tb.dut.dq_oe ? tb.dut.dq_out : 32'h0,
			tb.dut.wr_ack, tb.dut.rd_ack, tb.dut.rd_valid, tb.dut.rd_done, tb.dut.init_done, tb.dut.rd_col, tb.dut.rd_data);
endmodule
