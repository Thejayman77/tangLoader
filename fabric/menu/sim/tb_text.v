// tl_text test (iverilog): every pixel of whole frames against a model.
// The cells get a pattern; five regions are set up, one in each size, with
// an overlap (the lower number must win), one cut off by the screen's
// bottom, one whose column numbers wrap past 127, and one off. Checked:
// in2 everywhere, and bit2/at2 for every text pixel, two clocks after its
// coordinate: a frame of the 2x grid, then (fine = 1) a frame of the 1x grid.
//   cd fabric/menu/sim && iverilog -g2012 -DMENU_FONT_HEX='"../../osd/font8x16.hex"' \
//      -DMENU_FONT12_HEX='"../../osd/font12x24.hex"' -o tb_text.vvp tb_text.v ../tl_text.v && vvp -n tb_text.vvp
// The synthesized netlist instead: synthesize tl_text alone (gw_sh, top
// tl_text), then -DNETLIST with its tl_text.vg and Gowin's simlib/gw2a/prim_sim.v.
`timescale 1ns/1ps
module tb;
	reg clk = 0; always #8.6806 clk = ~clk;
	reg rst = 1;
	localparam H_TOT = 1536, V_TOT = 640;
	reg [10:0] hc = 0; reg [9:0] vc = 0; integer frame = 0;
	always @(posedge clk)
		if (rst) begin hc <= 0; vc <= 0; end
		else if (hc == H_TOT - 1) begin hc <= 0; if (vc == V_TOT - 1) begin vc <= 0; frame <= frame + 1; end else vc <= vc + 1'd1; end
		else hc <= hc + 1'd1;

	reg fine = 0, wr = 0; reg [23:0] addr = 0; reg [7:0] data = 0;
	wire in2, bit2; wire [7:0] at2;
	tl_text #(.V_TOT(V_TOT)) dut (.clk(clk), .rst(rst), .hc(hc), .vc(vc), .fine(fine), .wr(wr), .addr(addr), .data(data),
		.in2(in2), .bit2(bit2), .at2(at2));

`ifdef NETLIST
	GSR GSR (.GSRI(1'b1));
`endif
	reg [7:0] f8 [0:4095]; reg [11:0] f12 [0:4095];
	initial begin $readmemh(`MENU_FONT_HEX, f8); $readmemh(`MENU_FONT12_HEX, f12); end
	function [7:0] cch(input integer r, input integer c); cch = (r * 37 + c * 11 + 3) & 255; endfunction
	function [7:0] cat(input integer r, input integer c); cat = (r * 5 + c * 3 + 1) & 255; endfunction

	task w(input [23:0] a, input [7:0] d); begin @(posedge clk); wr <= 1; addr <= a; data <= d; @(posedge clk); wr <= 0; end endtask
	// regions: x0, x1, y0, y1, size, row, col, on
	localparam N = 5;
	integer X0 [0:N-1], X1 [0:N-1], Y0 [0:N-1], Y1 [0:N-1], SZ [0:N-1], RW [0:N-1], CL [0:N-1], ON [0:N-1];
	initial begin
		X0[0] = 300; X1[0] = 300 + 5 * 24; Y0[0] = 17;  Y1[0] = 17 + 48;  SZ[0] = 3; RW[0] = 40; CL[0] = 0;   ON[0] = 1;
		X0[1] = 736; X1[1] = 1000;         Y0[1] = 428; Y1[1] = 524;      SZ[1] = 1; RW[1] = 45; CL[1] = 3;   ON[1] = 1;
		X0[2] = 5;   X1[2] = 229;          Y0[2] = 590; Y1[2] = 700;      SZ[2] = 0; RW[2] = 50; CL[2] = 110; ON[2] = 1;
		X0[3] = 700; X1[3] = 800;          Y0[3] = 400; Y1[3] = 480;      SZ[3] = 2; RW[3] = 63; CL[3] = 10;  ON[3] = 1;
		X0[4] = 0;   X1[4] = 1024;         Y0[4] = 0;   Y1[4] = 600;      SZ[4] = 3; RW[4] = 0;  CL[4] = 0;   ON[4] = 0;
	end
	task region(input integer k); begin
		w(24'h200100 + k * 16 + 0, X0[k]); w(24'h200100 + k * 16 + 1, X0[k] >> 8);
		w(24'h200100 + k * 16 + 2, X1[k]); w(24'h200100 + k * 16 + 3, X1[k] >> 8);
		w(24'h200100 + k * 16 + 4, Y0[k]); w(24'h200100 + k * 16 + 5, Y0[k] >> 8);
		w(24'h200100 + k * 16 + 6, Y1[k]); w(24'h200100 + k * 16 + 7, Y1[k] >> 8);
		w(24'h200100 + k * 16 + 8, SZ[k]); w(24'h200100 + k * 16 + 9, RW[k]);
		w(24'h200100 + k * 16 + 10, CL[k]); w(24'h200100 + k * 16 + 11, ON[k]);
	end endtask

	// the model
	reg m_in, m_bit; reg [7:0] m_at;
	task model(input integer x, input integer y); integer k, f, cw, chh, s2, r, c, fx, fy; reg [7:0] code; begin
		f = -1;
		for (k = N - 1; k >= 0; k = k - 1)
			if (ON[k] && x >= X0[k] && x < X1[k] && y >= Y0[k] && y < Y1[k]) f = k;   // (below the screen too: blanked by de)
		if (f >= 0) begin
			s2 = SZ[f] >> 1; cw = (SZ[f] & 1 ? 12 : 8) << s2; chh = (SZ[f] & 1 ? 24 : 16) << s2;
			c = (CL[f] + (x - X0[f]) / cw) & 127; r = (RW[f] + (y - Y0[f]) / chh) & 63;
			fx = ((x - X0[f]) % cw) >> s2; fy = ((y - Y0[f]) % chh) >> s2;
			code = cch(r, c); m_at = cat(r, c); m_in = 1;
			m_bit = SZ[f] & 1 ? (f12[(code & 127) * 32 + fy] >> (11 - fx)) & 1 : (f8[code * 16 + fy] >> (7 - fx)) & 1;
		end else if (x < 1024 && (fine ? (y >= 4 && y < 596) : (y >= 12 && y < 588))) begin
			if (fine) begin c = x >> 3; r = (y - 4) >> 4; fx = x & 7; fy = (y - 4) & 15; end
			else begin c = x >> 4; r = (y - 12) >> 5; fx = (x >> 1) & 7; fy = ((y - 12) >> 1) & 15; end
			code = cch(r, c); m_at = cat(r, c); m_in = 1;
			m_bit = (f8[code * 16 + fy] >> (7 - fx)) & 1;
		end else m_in = 0;
	end endtask

	integer i, r, c, errs = 0, checked = 0, reg_px = 0, chk_frame = -1;
	initial begin
`ifdef MENU_CHARS_HEX
		@(negedge clk);
		if (dut.chr_mem[6*128+27] !== "t" || dut.att_mem[6*128+27] !== 11 ||
		    dut.chr_mem[8*128+17] !== "W" || dut.att_mem[8*128+17] !== 15 ||
		    dut.chr_mem[10*128+13] !== "C" || dut.att_mem[10*128+13] !== 7)
			$fatal(1, "startup cells");
		w((8*128+17)*2, 32); w((8*128+17)*2+1, 0);
		@(negedge clk);
		if (dut.chr_mem[8*128+17] !== 32 || dut.att_mem[8*128+17] !== 0)
			$fatal(1, "controller takeover");
`endif
`ifdef NETLIST   // the synthesized netlist (Gowin prim_sim.v): every cell through the stream
		for (r = 0; r < 64; r = r + 1) for (c = 0; c < 128; c = c + 1) begin
			w((r * 128 + c) * 2, cch(r, c)); w((r * 128 + c) * 2 + 1, cat(r, c));
		end
`else
		for (r = 0; r < 64; r = r + 1) for (c = 0; c < 128; c = c + 1) begin
			dut.chr_mem[r * 128 + c] = cch(r, c); dut.att_mem[r * 128 + c] = cat(r, c);
		end
`endif
		repeat (10) @(posedge clk); rst <= 0;
		// a few cells and every region through the stream (the rest preloaded)
		w(24'h0000 + (40 * 128 + 2) * 2, cch(40, 2)); w(24'h0000 + (40 * 128 + 2) * 2 + 1, cat(40, 2));
		for (i = 0; i < N; i = i + 1) region(i);
		chk_frame = frame + 1;
		wait (frame == chk_frame + 1);
		fine <= 1;   // takes effect within the blank (the next frame is checked)
		wait (frame == chk_frame + 2);
		wait (frame == chk_frame + 3);
		$display("%0d text pixels checked (%0d in regions), %0d wrong", checked, reg_px, errs);
		if (errs == 0 && checked > 1000000 && reg_px > 40000) $display("PASS"); else $display("FAIL");
		$finish;
	end

	reg [10:0] hq [0:1]; reg [9:0] vq [0:1]; integer fq [0:1]; integer k2;
	always @(posedge clk) begin
		hq[0] <= hc; vq[0] <= vc; fq[0] <= frame; hq[1] <= hq[0]; vq[1] <= vq[0]; fq[1] <= fq[0];
		if (!rst && chk_frame >= 0 && (fq[1] == chk_frame || fq[1] == chk_frame + 2)) begin
			model(hq[1], vq[1]);
			if (in2 !== m_in || (m_in && (bit2 !== m_bit || at2 !== m_at))) begin
				if (errs < 12) $display("frame %0d x %0d y %0d: in %b bit %b at %02h, expected %b %b %02h",
					fq[1], hq[1], vq[1], in2, bit2, at2, m_in, m_bit, m_at);
				errs = errs + 1;
			end else if (m_in) begin
				checked = checked + 1;
				for (k2 = 0; k2 < N; k2 = k2 + 1)
					if (ON[k2] && hq[1] >= X0[k2] && hq[1] < X1[k2] && vq[1] >= Y0[k2] && vq[1] < Y1[k2]) begin reg_px = reg_px + 1; k2 = N; end
			end
		end
	end
endmodule
