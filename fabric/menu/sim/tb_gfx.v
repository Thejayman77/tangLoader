// tl_gfx test (iverilog, with the tl_sdram model). Streamed the shell's way
// (each byte held until ready):
//   - a background (palette + some lines, raw SDRAM writes), as tb_bg did;
//   - slot 0: a 64 x 20 image, color 0 see-through (key0), one to one;
//   - slot 1: a 160 x 30 image through the image window (stride 160),
//     shown over 256 pixels (step 160);
//   - slot 2: a 32 x 8 image (raw writes) whose 4-pixel groups slot 0
//     never touches, on the same lines.
// The checked frame: every slot pixel and every written background pixel
// against a model, three clocks after its coordinate, while another stream
// writes elsewhere; nothing shows before the frame the settings were
// committed for.
//   cd fabric/menu/sim && iverilog -g2012 -DSIM -o tb_gfx.vvp tb_gfx.v ../tl_gfx.v ../../sdram/tl_sdram.v \
//      ../../sdram/sim/sdram_model.v && vvp -n tb_gfx.vvp
`timescale 1ns/1ps
module tb;
	reg clk = 0; always #8.6806 clk = ~clk;   // 57.6 MHz
	reg rst = 1;
	localparam H_TOT = 1536, V_TOT = 640;
	localparam BG = 16, I0 = 700, I1 = 760, I2 = 820;   // image rows

	reg [10:0] hc = 0; reg [9:0] vc = 0; integer frame = 0;
	always @(posedge clk)
		if (hc == H_TOT - 1) begin hc <= 0; if (vc == V_TOT - 1) begin vc <= 0; frame <= frame + 1; end else vc <= vc + 1'd1; end
		else hc <= hc + 1'd1;

	reg wr = 0; reg [23:0] addr = 0; reg [7:0] data = 0;
	wire ready, bg_on2, ov_on2; wire [23:0] bg_rgb2, ov_rgb2; wire [1:0] dim;
	wire sclk, cke, cs_n, ras_n, cas_n, we_n; wire [10:0] a; wire [1:0] ba; wire [3:0] dqm; wire [31:0] dq;
	tl_gfx #(.V_TOT(V_TOT)) dut (.clk(clk), .rst(rst), .hc(hc), .vc(vc), .wr(wr), .addr(addr), .data(data), .ready(ready),
		.bg_on2(bg_on2), .bg_rgb2(bg_rgb2), .dim(dim), .ov_on2(ov_on2), .ov_rgb2(ov_rgb2),
		.sdram_clk(sclk), .sdram_cke(cke), .sdram_cs_n(cs_n), .sdram_ras_n(ras_n), .sdram_cas_n(cas_n),
		.sdram_we_n(we_n), .sdram_addr(a), .sdram_ba(ba), .sdram_dqm(dqm), .sdram_dq(dq));
	sdram_model mem (.clk(sclk), .cke(cke), .cs_n(cs_n), .ras_n(ras_n), .cas_n(cas_n), .we_n(we_n), .a(a), .ba(ba), .dqm(dqm), .dq(dq));

	// pictures
	function [7:0] bpx(input integer x, input integer y); bpx = (x * 7 + y * 13) & 255; endfunction
	function [23:0] bpc(input [7:0] i); bpc = {i, ~i, i ^ 8'h5A}; endfunction
	function bwritten(input integer y); bwritten = y == 0 || y == 1 || y == 50 || y == 51 || y == 299 || y == 599; endfunction
	function [7:0] p0(input integer x, input integer y); p0 = ((x + y) % 5 == 0) ? 8'd0 : 8'd1 + ((x * 3 + y) % 200); endfunction
	function [7:0] p1(input integer x, input integer y); p1 = (x * 5 + y * 3) & 255; endfunction
	function [7:0] p2(input integer x, input integer y); p2 = 8'd10 + x + y; endfunction
	function [23:0] pal(input integer s, input [7:0] i); pal = {i ^ s[7:0], i + 8'd17 * s[7:0], ~i}; endfunction
	// slots: x, y, dw, h, step, image width
	localparam X0 = 100, Y0 = 50, W0 = 64, H0 = 20;
	localparam X1 = 400, Y1 = 60, DW1 = 256, H1 = 30, SRC1 = 160;
	localparam X2 = 200, Y2 = 52, W2 = 32, H2 = 8;

	integer bytes = 0;
	task w(input [23:0] ad, input [7:0] d); begin
		@(posedge clk); wr <= 1; addr <= ad; data <= d;
		@(posedge clk); while (!(ready || !(ad[23] || ad[23:20] == 4'h7))) @(posedge clk);
		wr <= 0;
		if (ad[23] || ad[23:20] == 4'h7) bytes = bytes + 1;
	end endtask
	task wpal(input integer row, input integer s); integer i; begin
		for (i = 0; i < 256; i = i + 1) begin
			w(24'h800000 + row * 1024 + i * 4 + 0, s < 0 ? bpc(i) >> 16 : pal(s, i) >> 16);
			w(24'h800000 + row * 1024 + i * 4 + 1, s < 0 ? bpc(i) >> 8 : pal(s, i) >> 8);
			w(24'h800000 + row * 1024 + i * 4 + 2, s < 0 ? bpc(i) : pal(s, i));
		end
	end endtask
	task slot(input integer k, input integer row, input integer x, input integer y, input integer words,
	          input integer dw, input integer h, input integer step, input key); begin
		w(24'h200200 + k * 16 + 0, row); w(24'h200200 + k * 16 + 1, row >> 8);
		w(24'h200200 + k * 16 + 2, x); w(24'h200200 + k * 16 + 3, x >> 8);
		w(24'h200200 + k * 16 + 4, y); w(24'h200200 + k * 16 + 5, y >> 8);
		w(24'h200200 + k * 16 + 6, words - 1);
		w(24'h200200 + k * 16 + 7, dw); w(24'h200200 + k * 16 + 8, dw >> 8);
		w(24'h200200 + k * 16 + 9, h); w(24'h200200 + k * 16 + 10, h >> 8);
		w(24'h200200 + k * 16 + 11, step); w(24'h200200 + k * 16 + 12, step >> 8);
		w(24'h200200 + k * 16 + 13, {key, 1'b1});
	end endtask

	// the model: what a pixel shows
	reg [23:0] want; reg want_on;
	task model(input integer x, input integer y); integer sx; reg [7:0] ix; begin
		want_on = 0; want = 0;
		if (x >= X0 && x < X0 + W0 && y >= Y0 && y < Y0 + H0) begin
			ix = p0(x - X0, y - Y0);
			if (ix != 0) begin want_on = 1; want = pal(0, ix); end
		end else if (x >= X1 && x < X1 + DW1 && y >= Y1 && y < Y1 + H1) begin
			sx = ((x - X1) * SRC1) >> 8;
			want_on = 1; want = pal(1, p1(sx, y - Y1));
		end else if (x >= X2 && x < X2 + W2 && y >= Y2 && y < Y2 + H2) begin
			want_on = 1; want = pal(2, p2(x - X2, y - Y2));
		end
	end endtask

	integer x, y, i, errs = 0, checked = 0, bchecked = 0, on_frame = -1, busy = 1;
	initial begin
		for (i = 0; i < (1 << 18); i = i + 1) mem.mem[i] = 0;
		repeat (20) @(posedge clk); rst <= 0;
		wait (dut.init_done);
		// background
		wpal(BG, -1);
		for (y = 0; y < 600; y = y + 1) if (bwritten(y))
			for (x = 0; x < 1024; x = x + 1) w(24'h800000 + (BG + 1 + y) * 1024 + x, bpx(x, y));
		// image 0, raw
		wpal(I0, 0);
		for (y = 0; y < H0; y = y + 1) for (x = 0; x < W0; x = x + 1) w(24'h800000 + (I0 + 1 + y) * 1024 + x, p0(x, y));
		// image 1, through the window (stride 160), k = 0 first
		wpal(I1, 1);
		w(24'h200300, I1); w(24'h200301, I1 >> 8); w(24'h200302, SRC1); w(24'h200303, SRC1 >> 8);
		for (i = 0; i < SRC1 * H1; i = i + 1) w(24'h700000 + i, p1(i % SRC1, i / SRC1));
		// image 2, raw
		wpal(I2, 2);
		for (y = 0; y < H2; y = y + 1) for (x = 0; x < W2; x = x + 1) w(24'h800000 + (I2 + 1 + y) * 1024 + x, p2(x, y));
		$display("setup: %0d bytes by frame %0d", bytes, frame);
		// settings: committed now, shown from the next frame start
		w(24'h200080, BG); w(24'h200081, 0); w(24'h200082, 8'b011);
		slot(0, I0, X0, Y0, W0 / 4, W0, H0, 256, 1);
		slot(1, I1, X1, Y1, SRC1 / 4, DW1, H1, SRC1, 0);
		slot(2, I2, X2, Y2, W2 / 4, W2, H2, 256, 0);
		on_frame = frame + 1;
		wait (frame == on_frame);
		while (frame == on_frame) w(24'h800000 + 900 * 1024 + (bytes & 16'hFFFF), bytes);
		w(24'h200082, 8'h08); // load backdrop after the normal picture
		wait (frame == on_frame + 2);
		w(24'h200082, 8'h01); // real artwork replaces the gradient
		wait (frame == on_frame + 3);
		w(24'h200082, 8'h08);
		wait (frame == on_frame + 4);
		w(24'h200082, 8'h09); // real artwork must win if both bits are set
		wait (frame == on_frame + 5);
		w(24'h200082, 8'h08);
		wait (frame == on_frame + 6);
		w(24'h200082, 8'h00);
		wait (frame == on_frame + 7);
		wait (vc == 601);
		busy = 0;
	end

	reg [10:0] hq [0:2]; reg [9:0] vq [0:2]; integer fq [0:2];
	always @(posedge clk) begin
		hq[0] <= hc; vq[0] <= vc; fq[0] <= frame;
		hq[1] <= hq[0]; vq[1] <= vq[0]; fq[1] <= fq[0];
		hq[2] <= hq[1]; vq[2] <= vq[1]; fq[2] <= fq[1];
		if (!rst && vq[2] !== 10'bx) begin
			if (on_frame >= 0 && fq[2] == on_frame && hq[2] < 1024 && vq[2] < 600) begin
				model(hq[2], vq[2]);
				if (ov_on2 !== want_on || (want_on && ov_rgb2 !== want)) begin
					if (errs < 12) $display("slot x %0d y %0d: on %0d %06h, expected %0d %06h", hq[2], vq[2], ov_on2, ov_rgb2, want_on, want);
					errs = errs + 1;
				end else if (want_on) checked = checked + 1;
				if (bwritten(vq[2])) begin
					if (!bg_on2 || bg_rgb2 !== bpc(bpx(hq[2], vq[2]))) begin
						if (errs < 12) $display("bg x %0d y %0d: %06h", hq[2], vq[2], bg_rgb2);
						errs = errs + 1;
					end else bchecked = bchecked + 1;
				end
			end
			if ((ov_on2 || bg_on2) && (on_frame < 0 || fq[2] < on_frame)) begin
				if (errs < 12) $display("x %0d y %0d frame %0d: on before its frame", hq[2], vq[2], fq[2]);
				errs = errs + 1;
			end
		end
	end

	integer gradient_pixels = 0, off_pixels = 0, swapped = 0, both = 0;
	reg [4:0] shade;
	always @(posedge clk) if (on_frame >= 0 && hq[2] < 1024 && vq[2] < 600) begin
		if (fq[2] == on_frame + 2 || fq[2] == on_frame + 4 || fq[2] == on_frame + 6) begin
			shade = ~vq[2][9:5];
			if (!bg_on2 || bg_rgb2 !== {5'd0, shade[4:2], 4'd1, shade[4:1], 3'd1, shade})
				$fatal(1, "backdrop pixel");
			gradient_pixels = gradient_pixels + 1;
		end
		if ((fq[2] == on_frame + 3 || fq[2] == on_frame + 5) && bwritten(vq[2])) begin
			if (bg_on2 !== 1'b1 || bg_rgb2 !== bpc(bpx(hq[2], vq[2])))
				$fatal(1, "artwork transition frame %d x %d y %d", fq[2], hq[2], vq[2]);
			if (fq[2] == on_frame + 3) swapped = swapped + 1;
			else both = both + 1;
		end
		if (fq[2] == on_frame + 7) begin
			if (bg_on2) $fatal(1, "background stayed on");
			off_pixels = off_pixels + 1;
		end
	end
	integer nexp;
	initial begin
		wait (!busy);
		nexp = 0;
		for (y = 0; y < 600; y = y + 1) for (x = 0; x < 1024; x = x + 1) begin model(x, y); nexp = nexp + want_on; end
		if (gradient_pixels != 3*1024*600 || off_pixels != 1024*600) $fatal(1, "backdrop coverage");
		if (swapped != 6*1024 || both != 6*1024) $fatal(1, "artwork transition coverage");
		$display("gradient to artwork: %0d pixels, both flags: %0d pixels", swapped, both);
		if (mem.errors) $display("SDRAM model: %0d errors", mem.errors);
		$display("%0d slot pixels checked (of %0d), %0d background pixels, %0d wrong", checked, nexp, bchecked, errs);
		if (errs == 0 && mem.errors == 0 && checked == nexp && bchecked == 6 * 1024) $display("PASS"); else $display("FAIL");
		$finish;
	end
endmodule
