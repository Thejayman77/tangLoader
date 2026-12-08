// tl_usb test bench: host engine against a behavioural USB device on a
// second usb_fs_phy, at full speed (LS=0) or low speed (LS=1).
// The "MCU" part (register port) does what main/usbhost.c does: descriptor
// reads through single SETUP/IN/OUT transactions, SET_ADDRESS, then the poller
// and mapper. Run: fabric/usb/sim/run.sh
`timescale 1ns/1ps
module tb;
	parameter LS = 0;
	reg clk = 0;
	always #10.4167 clk = !clk;           // 48 MHz
	reg rst = 1;

	// ------------------------------------------------------------ bus
	wire dp, dn;
	assign (highz1, weak0) dp = 1'b0;      // host 22k pulldowns
	assign (highz1, weak0) dn = 1'b0;
	reg attached = 0;
	assign (pull1, highz0) dp = attached && !LS;   // device 1.5k pullup: D+ = full speed
	assign (pull1, highz0) dn = attached && LS;    //                     D- = low speed

	// ------------------------------------------------------------ host
	reg        rq = 0, rwe = 0;
	reg [10:0] ra = 0;
	reg  [7:0] rwd = 0;
	wire       rack;
	wire [7:0] rrd;
	wire [15:0] pad, pad2;
	wire       pad_stb;
	wire [63:0] kbd;
	wire       kbd_stb;
	wire [15:0] jpad1, jpad2;
	wire [37:0] jaxis1, jaxis2;
	wire [15:0] mouse1, mouse2; wire [7:0] mgen1, mgen2; wire mok1, mok2;
	tl_usb host (.clk(clk), .rst(rst), .usb_dp(dp), .usb_dn(dn),
		.reg_req(rq), .reg_we(rwe), .reg_addr(ra), .reg_wdata(rwd), .reg_ack(rack), .reg_rdata(rrd),
		.pad1(pad), .pad2(pad2), .pad_stb(pad_stb), .kbd(kbd), .kbd_stb(kbd_stb),
		.jpad1(jpad1), .jpad2(jpad2), .jaxis1(jaxis1), .jaxis2(jaxis2),
		.mouse1(mouse1), .mouse2(mouse2), .mgen1(mgen1), .mgen2(mgen2), .mok1(mok1), .mok2(mok2));
	integer    kbd_n = 0;                  // kbd_stb pulses
	integer    c2, c3;
	reg [7:0]  g1, g2; reg [15:0] m0;
	always @(posedge clk) if (kbd_stb) kbd_n = kbd_n + 1;

	// ------------------------------------------------------------ device PHY
	reg [2:0] dcediv = 0;
	always @(posedge clk) dcediv <= dcediv + 1'd1;
	wire dce = !LS || dcediv == 3'd5;      // own phase, not aligned with the host's
	wire d_txdp, d_txdn, d_oen;
	// cut: the device's packet is replaced by idle (J) part-way, so the host
	// never sees its end of packet (engine watchdog test)
	reg cut = 0, cut_arm = 0;
	assign dp = d_oen ? 1'bz : cut ? !LS : (LS ? d_txdn : d_txdp);
	assign dn = d_oen ? 1'bz : cut ? LS : (LS ? d_txdp : d_txdn);
	wire d_rxdp = LS ? dn : dp, d_rxdn = LS ? dp : dn;
	reg  [7:0] d_txdata = 0;
	reg        d_txvalid = 0;
	wire [7:0] d_rxdata;
	wire d_txready, d_rxvalid, d_rxactive, d_rxerror;
	usb_fs_phy dphy (.clk_i(clk), .rst_i(rst), .ce_i(dce),
		.utmi_data_out_i(d_txdata), .utmi_txvalid_i(d_txvalid),
		.utmi_op_mode_i(2'b00), .utmi_xcvrselect_i(2'b01), .utmi_termselect_i(1'b1),
		.utmi_dppulldown_i(1'b0), .utmi_dmpulldown_i(1'b0),
		.usb_rx_rcv_i(d_rxdp & ~d_rxdn), .usb_rx_dp_i(d_rxdp), .usb_rx_dn_i(d_rxdn),
		.usb_reset_assert_i(1'b0),
		.utmi_data_in_o(d_rxdata), .utmi_txready_o(d_txready), .utmi_rxvalid_o(d_rxvalid),
		.utmi_rxactive_o(d_rxactive), .utmi_rxerror_o(d_rxerror), .utmi_linestate_o(),
		.usb_tx_dp_o(d_txdp), .usb_tx_dn_o(d_txdn), .usb_tx_oen_o(d_oen),
		.usb_reset_detect_o(), .usb_en_o());

	// ------------------------------------------------------------ CRCs
	function [4:0] crc5(input [10:0] d);
		integer i; reg [4:0] c; reg b;
		begin c = 5'h1F;
			for (i = 0; i < 11; i = i + 1) begin b = d[i] ^ c[4]; c = {c[3:0], 1'b0}; if (b) c = c ^ 5'h05; end
			crc5 = ~{c[0], c[1], c[2], c[3], c[4]};
		end
	endfunction
	reg [15:0] crc;
	task crc16_byte(input [7:0] d);
		integer i; reg b;
		for (i = 0; i < 8; i = i + 1) begin b = d[i] ^ crc[0]; crc = crc >> 1; if (b) crc = crc ^ 16'hA001; end
	endtask

	// ------------------------------------------------------------ device model
	reg [7:0] dev_desc [0:17];
	reg [7:0] cfg_desc [0:33];
	initial begin : descs
		integer i;
		{dev_desc[0], dev_desc[1], dev_desc[2], dev_desc[3], dev_desc[4], dev_desc[5], dev_desc[6], dev_desc[7]}
			= {8'd18, 8'd1, 8'h10, 8'h01, 8'd0, 8'd0, 8'd0, 8'd8};
		{dev_desc[8], dev_desc[9], dev_desc[10], dev_desc[11], dev_desc[12], dev_desc[13]}
			= {8'h34, 8'h12, 8'h78, 8'h56, 8'h00, 8'h01};
		{dev_desc[14], dev_desc[15], dev_desc[16], dev_desc[17]} = {8'd1, 8'd2, 8'd0, 8'd1};
		for (i = 0; i < 34; i = i + 1) cfg_desc[i] = i + 8'h40;   // recognisable bytes
		{cfg_desc[0], cfg_desc[1], cfg_desc[2], cfg_desc[3]} = {8'd9, 8'd2, 8'd34, 8'd0};
	end

	reg [7:0] rx [0:80];
	integer   rxn = 0;
	reg [6:0] my_addr = 0, new_addr = 0;
	reg       addr_pending = 0;
	reg [7:0] last_tok = 0;
	reg [3:0] last_ep = 0;
	reg       for_me = 0;
	reg [7:0] setup [0:7];
	// EP0 IN data stage
	reg [7:0] ep0 [0:63];
	integer   ep0_len = 0, ep0_pos = 0, ep0_chunk = 0;
	reg       ep0_tog = 1;
	reg       in_sent_ep0 = 0, in_sent_ep1 = 0;
	// EP1 interrupt reports
	reg [7:0] report [0:7];
	reg       report_new = 0;
	integer   report_len = 8;             // bytes the device sends (a short mouse report: fewer than 3)
	reg       ep1_tog = 0;
	integer   crc_errors = 0, reports_sent = 0, nak_ep1 = 0;
	// transmit queue
	reg [7:0] tx [0:80];
	integer   txn = 0, txi = 0;
	reg       sending = 0;
	reg       prev_rxactive = 0;

	task send_data(input tog, input integer n, input integer from_ep0);
		integer i;
		begin
			tx[0] = tog ? 8'h4B : 8'hC3; crc = 16'hFFFF;
			for (i = 0; i < n; i = i + 1) begin
				tx[i + 1] = from_ep0 ? ep0[ep0_pos + i] : report[i];
				crc16_byte(tx[i + 1]);
			end
			crc = ~crc; tx[n + 1] = crc[7:0]; tx[n + 2] = crc[15:8];
			txn = n + 3; txi = 0; sending = 1;
		end
	endtask
	task send_hs(input [7:0] pid); begin tx[0] = pid; txn = 1; txi = 0; sending = 1; end endtask

	task handle_setup;
		integer i, len;
		begin
			len = {setup[7], setup[6]};
			ep0_pos = 0; ep0_len = 0; ep0_tog = 1;
			if (setup[1] == 8'd6 && setup[3] == 8'd1) begin       // GET_DESCRIPTOR device
				for (i = 0; i < 18; i = i + 1) ep0[i] = dev_desc[i];
				ep0_len = len < 18 ? len : 18;
			end else if (setup[1] == 8'd6 && setup[3] == 8'd2) begin  // configuration
				for (i = 0; i < 34; i = i + 1) ep0[i] = cfg_desc[i];
				ep0_len = len < 34 ? len : 34;
			end else if (setup[1] == 8'd5) begin                  // SET_ADDRESS
				new_addr = setup[2][6:0]; addr_pending = 1;
			end
		end
	endtask

	always @(posedge clk) if (dce) begin
		prev_rxactive <= d_rxactive;
		if (d_rxactive && d_rxvalid) begin rx[rxn] = d_rxdata; rxn = rxn + 1; end
		if (!d_rxactive && prev_rxactive && rxn > 0) begin : packet
			integer i;
			case (rx[0])
			8'h2D, 8'h69, 8'hE1: begin
				last_tok = rx[0];
				last_ep = {rx[2][2:0], rx[1][7]};
				if (crc5({rx[2], rx[1]} & 11'h7FF) != rx[2][7:3]) begin crc_errors = crc_errors + 1; $display("DEV: token CRC5 error"); end
				for_me = rx[1][6:0] == my_addr;
				if (for_me && rx[0] == 8'h69) begin
					if (last_ep == 0) begin
						ep0_chunk = ep0_len - ep0_pos > 8 ? 8 : ep0_len - ep0_pos;
						send_data(ep0_tog, ep0_chunk, 1); in_sent_ep0 = 1;
					end else if (report_new) begin
						send_data(ep1_tog, report_len, 0); in_sent_ep1 = 1;
					end else begin send_hs(8'h5A); nak_ep1 = nak_ep1 + 1; end
				end
			end
			8'hC3, 8'h4B: if (for_me) begin
				crc = 16'hFFFF;
				for (i = 1; i < rxn; i = i + 1) crc16_byte(rx[i]);
				if (crc != 16'hB001) begin crc_errors = crc_errors + 1; $display("DEV: DATA CRC16 error (%0d bytes)", rxn); end
				else begin
					if (last_tok == 8'h2D) begin
						for (i = 0; i < 8; i = i + 1) setup[i] = rx[i + 1];
						handle_setup;
					end else if (last_tok == 8'hE1 && addr_pending) begin   // status OUT (not used)
						my_addr = new_addr; addr_pending = 0;
					end
					send_hs(8'hD2);
				end
			end
			8'hD2: begin                                           // host ACKed our data
				if (in_sent_ep0) begin
					in_sent_ep0 = 0; ep0_pos = ep0_pos + ep0_chunk; ep0_tog = !ep0_tog;
					if (ep0_chunk == 0 && addr_pending) begin my_addr = new_addr; addr_pending = 0; end
				end
				if (in_sent_ep1) begin in_sent_ep1 = 0; ep1_tog = !ep1_tog; report_new = 0; reports_sent = reports_sent + 1; end
			end
			default: ;
			endcase
			rxn = 0;
		end
		// transmit
		if (sending && cut_arm && txi == 3) cut <= 1;
		if (!sending && d_oen && cut) begin cut <= 0; cut_arm <= 0; end
		if (sending) begin
			if (!d_txvalid) begin d_txvalid <= 1; d_txdata <= tx[txi]; end
			else if (d_txready) begin
				if (txi + 1 == txn) begin d_txvalid <= 0; sending <= 0; end
				else begin txi = txi + 1; d_txdata <= tx[txi]; end
			end
		end
	end

	// ------------------------------------------------------------ "MCU"
	task rw(input [10:0] a, input [7:0] d);
		begin @(posedge clk); rq <= 1; rwe <= 1; ra <= a; rwd <= d; @(posedge clk); rq <= 0;
		      while (!rack) @(posedge clk); end
	endtask
	task rr(input [10:0] a, output [7:0] d);
		begin @(posedge clk); rq <= 1; rwe <= 0; ra <= a; @(posedge clk); rq <= 0;
		      while (!rack) @(posedge clk); d = rrd; end
	endtask
	integer errors = 0;
	task chk(input [255:0] what, input [63:0] got, input [63:0] want);   // 64 bits: jaxis is 38
		if (got !== want) begin errors = errors + 1; $display("FAIL %0s: got %0h want %0h", what, got, want); end
	endtask
	// one transaction, retried on NAK; returns result code and received bytes
	reg [7:0] res, rxl;
	task xfer(input [1:0] kind, input tog, input [6:0] dev, input [3:0] ep);
		integer tries;
		begin
			rw(11'h005, dev); rw(11'h006, ep);
			tries = 0;
			do begin
				rw(11'h008, {tog, 5'd0, kind});
				res = 0;
				while (!res[7]) rr(11'h003, res);
				tries = tries + 1;
			end while (res[3:0] == 2 && tries < 50);
			rr(11'h004, rxl);
		end
	endtask
	task setup_pkt(input [7:0] b0, b1, b2, b3, b4, b5, b6, b7);
		begin rw(11'h040, b0); rw(11'h041, b1); rw(11'h042, b2); rw(11'h043, b3);
		      rw(11'h044, b4); rw(11'h045, b5); rw(11'h046, b6); rw(11'h047, b7); rw(11'h007, 8); end
	endtask
	// control read: SETUP, IN data (toggle from 1), OUT ZLP status
	reg [7:0] got [0:63];
	integer got_n;
	task ctrl_read(input [6:0] dev, input [7:0] b0, b1, b2, b3, b4, b5, input [15:0] len);
		integer i; reg tog; reg [7:0] v;
		begin
			setup_pkt(b0, b1, b2, b3, b4, b5, len[7:0], len[15:8]);
			xfer(0, 0, dev, 0); chk("SETUP result", res[3:0], 1);
			got_n = 0; tog = 1;
			do begin
				xfer(2, tog, dev, 0); chk("IN result", res[3:0], 1);
				for (i = 0; i < rxl; i = i + 1) begin rr(11'h080 + i, v); got[got_n + i] = v; end
				got_n = got_n + rxl; tog = !tog;
			end while (rxl == 8 && got_n < len);
			rw(11'h007, 0); xfer(1, 1, dev, 0); chk("status OUT", res[3:0], 1);
		end
	endtask
	task ctrl_nodata(input [6:0] dev, input [7:0] b0, b1, b2, b3);
		begin
			setup_pkt(b0, b1, b2, b3, 0, 0, 0, 0);
			xfer(0, 0, dev, 0); chk("SETUP (no data)", res[3:0], 1);
			xfer(2, 1, dev, 0); chk("status IN", res[3:0], 1); chk("status IN length", rxl, 0);
		end
	endtask
	task wait_ms(input integer ms); repeat (ms * 48000) @(posedge clk); endtask

	reg [7:0] v, st;
	integer i;
	initial begin
		$display("=== tl_usb test, %s speed", LS ? "low" : "full");
		repeat (20) @(posedge clk); rst <= 0;
		repeat (20) @(posedge clk);
		rr(11'h000, st); chk("no device: line", st[2:0], 3'b000);
		attached = 1;
		repeat (500) @(posedge clk);
		rr(11'h000, st); chk("attach: D+ (FS) / D- (LS)", st[1:0], LS ? 2'b10 : 2'b01);
		rw(11'h003, 0);                                    // clear detached
		rw(11'h002, 8'b0000_0001 | (LS << 2));             // bus reset
		wait_ms(2);
		rw(11'h002, 8'b0000_0010 | (LS << 2));             // SOF / keep-alive on
		wait_ms(2);
		// GET_DESCRIPTOR(device, 8) at address 0
		ctrl_read(0, 8'h80, 8'h06, 8'h00, 8'h01, 8'h00, 8'h00, 8);
		chk("dev desc len", got_n, 8);
		for (i = 0; i < 8; i = i + 1) chk("dev desc byte", got[i], dev_desc[i]);
		// SET_ADDRESS 5
		ctrl_nodata(0, 8'h00, 8'h05, 8'h05, 8'h00);
		repeat (2000) @(posedge clk);                    // device applies it after the final ACK
		chk("device took address 5", my_addr, 5);
		// full device + configuration descriptors at address 5
		ctrl_read(5, 8'h80, 8'h06, 8'h00, 8'h01, 8'h00, 8'h00, 18);
		chk("dev desc 18", got_n, 18);
		for (i = 0; i < 18; i = i + 1) chk("dev desc18 byte", got[i], dev_desc[i]);
		ctrl_read(5, 8'h80, 8'h06, 8'h00, 8'h02, 8'h00, 8'h00, 34);
		chk("cfg desc len", got_n, 34);
		for (i = 0; i < 34; i = i + 1) chk("cfg byte", got[i], cfg_desc[i]);
		// poller + mapper: up = byte 1 < 0x40, A = byte 0 bit 0, select = hat mode
		// (byte 2 low nibble 0 or 1 or 7 -> up-ish), start = keycode 0x28 in bytes 3..5
		// slot 2 (0x600): map at +0x40, report at +0x80
		for (i = 0; i < 64; i = i + 1) rw(11'h640 + i, 0); // the MCU always writes the whole table
		rw(11'h640, 8'h81); rw(11'h641, 8'h01); rw(11'h642, 8'h40); rw(11'h643, 8'h00);  // e0 up: below
		rw(11'h650, 8'h80); rw(11'h651, 8'h00); rw(11'h652, 8'h00); rw(11'h653, 8'h00);  // e4 A: bit 0
		rw(11'h668, 8'h82); rw(11'h669, 8'h03); rw(11'h66A, 8'h00); rw(11'h66B, 8'h83);  // e10 select: hat in {0,1,7}
		rw(11'h66C, 8'h83); rw(11'h66D, 8'h06); rw(11'h66E, 8'h28); rw(11'h66F, 8'h03);  // e11 start: key 0x28 in 3..5
		rw(11'h601, 5); rw(11'h602, 1); rw(11'h603, 2); rw(11'h604, 0);
		rw(11'h600, 8'h01);                                   // enable, player 1
		{report[0], report[1], report[2], report[3], report[4], report[5], report[6], report[7]}
			= {8'h01, 8'h80, 8'h08, 8'h00, 8'h00, 8'h28, 8'h00, 8'h00};
		report_new = 1;
		rw(11'h002, 8'b0000_1010 | (LS << 2));             // poll on
		wait_ms(8);
		chk("pad after report 1 (A, start)", pad, 16'h0810);
		{report[0], report[1], report[2]} = {8'h00, 8'h10, 8'h07};
		report[5] = 8'h00;
		report_new = 1;
		wait_ms(8);
		chk("pad after report 2 (up, select)", pad, 16'h0401);
		chk("player 2 untouched", pad2, 0);
		chk("not a keyboard slot: no keyboard report", kbd, 0);
		chk("not a keyboard slot: joystick pad = pad", jpad1, pad);
		rr(11'h606, v); chk("reports accepted", v, 2);
		rr(11'h681, v); chk("report byte 1 readable", v, 8'h10);
		rr(11'h60C, v); chk("slot pad low byte", v, 8'h01);
		// move the slot to player 2, then disable it: the pads follow
		rw(11'h600, 8'h03); repeat (20) @(posedge clk);
		chk("slot on player 2: pad1", pad, 0); chk("slot on player 2: pad2", pad2, 16'h0401);
		rw(11'h600, 8'h00); repeat (20) @(posedge clk);
		chk("slot disabled: pad2 cleared", pad2, 0);
		rw(11'h600, 8'h01); rw(11'h60A, 1); repeat (200) @(posedge clk);
		chk("slot re-enabled + remap: pad1", pad, 16'h0401);
		// ---- analog sticks (docs/USB.md, "Analog sticks"): jaxis = {dpad[3:0], lv, rv, LX, LY, RX, RY}
		chk("sticks: none before entries", jaxis1, {6'd0, 32'h80808080});
		// LX byte 6 unsigned, LY byte 7 signed, RX byte 6 inverted, RY byte 7 signed and inverted
		rw(11'h610, 8'h86); rw(11'h611, 8'h00); rw(11'h612, 8'h87); rw(11'h613, 8'h01);
		rw(11'h614, 8'h86); rw(11'h615, 8'h02); rw(11'h616, 8'h87); rw(11'h617, 8'h03);
		rr(11'h613, v); chk("axis entry readable", v, 1);
		repeat (20) @(posedge clk);
		chk("sticks: not valid before a report", jaxis1, {6'd0, 32'h80808080});
		rw(11'h60A, 1); repeat (400) @(posedge clk);            // a remap without a new report: still not
		chk("sticks: not valid on a remap with no new report", jaxis1, {6'd0, 32'h80808080});
		{report[6], report[7]} = {8'h00, 8'h80}; report_new = 1; wait_ms(4);
		chk("sticks: low ends (RX, RY inverted: high)", jaxis1, {4'd0, 2'b11, 8'h00, 8'h00, 8'hFF, 8'hFF});
		{report[6], report[7]} = {8'hFF, 8'h7F}; report_new = 1; wait_ms(4);
		chk("sticks: high ends (inverted: 1)", jaxis1, {4'd0, 2'b11, 8'hFF, 8'hFF, 8'h01, 8'h01});
		{report[6], report[7]} = {8'h80, 8'h00}; report_new = 1; wait_ms(4);
		chk("sticks: centre, also inverted", jaxis1, {4'd0, 2'b11, 32'h80808080});
		{report[6], report[7]} = {8'h40, 8'hC0}; report_new = 1; wait_ms(4);
		chk("sticks: a quarter (signed -64 is 0x40)", jaxis1, {4'd0, 2'b11, 8'h40, 8'h40, 8'hC0, 8'hC0});
		// RY unsupported (entry not valid): the right stick goes, the left stays, after the next report too
		rw(11'h616, 8'h07); repeat (20) @(posedge clk);
		report_new = 1; wait_ms(4);
		chk("right stick unsupported: centred, left valid", jaxis1, {4'd0, 2'b10, 8'h40, 8'h40, 16'h8080});
		// LX past the report's end (byte 9 of 8): the left stick isn't valid
		rw(11'h610, 8'h89); report_new = 1; wait_ms(4);
		chk("left stick: report too short", jaxis1, {4'd0, 2'b00, 32'h80808080});
		rw(11'h610, 8'h86); rw(11'h616, 8'h87); report_new = 1; wait_ms(4);
		chk("sticks back", jaxis1, {4'd0, 2'b11, 8'h40, 8'h40, 8'hC0, 8'hC0});
		// dpad: e1 down from a button (byte 0 bit 1, mode 0) counts; e0 up from an
		// axis compare (byte 1 < 0x40, mode 1) is in the pad but not in dpad
		rw(11'h644, 8'h80); rw(11'h645, 8'h00); rw(11'h646, 8'h01); rw(11'h647, 8'h00);
		report[0] = 8'h02; report[1] = 8'h80; report_new = 1; wait_ms(4);
		chk("button down: pad", pad[1:0], 2'b10); chk("button down: dpad", jaxis1[37:34], 4'b0010);
		report[0] = 8'h00; report[1] = 8'h10; report_new = 1; wait_ms(4);
		chk("axis up: pad", pad[1:0], 2'b01); chk("axis up: not in dpad", jaxis1[37:34], 4'b0000);
		// to player 2: player 1 clears at once; player 2 waits for a report under the new config
		rw(11'h600, 8'h03); repeat (20) @(posedge clk);
		chk("moved: player 1 cleared", jaxis1, {6'd0, 32'h80808080});
		chk("moved: player 2 not valid yet", jaxis2[33:32], 2'b00);
		report_new = 1; wait_ms(4);
		chk("moved: player 2 after a report", jaxis2, {4'd0, 2'b11, 8'h40, 8'h40, 8'hC0, 8'hC0});
		rw(11'h600, 8'h00); repeat (20) @(posedge clk);
		chk("disabled: player 2 cleared", jaxis2, {6'd0, 32'h80808080});
		// back to the slot as it was for the tests below: no entries, report bytes, e1
		for (i = 0; i < 8; i = i + 1) rw(11'h610 + i, 0);
		rw(11'h644, 0); rw(11'h645, 0); rw(11'h646, 0); rw(11'h647, 0);
		{report[0], report[1], report[6], report[7]} = {8'h00, 8'h10, 8'h00, 8'h00};
		rw(11'h600, 8'h01); rw(11'h60A, 1); report_new = 1; wait_ms(4);
		chk("sticks: entries cleared", jaxis1, {6'd0, 32'h80808080});
		chk("pad as before the stick tests", pad, 16'h0401);
		// mode 7, whole-byte hat (SHIELD: 0-7, null 0x80): e3 = byte 6 in {7,0,1}
		// (an "up" set: the null's low bits are 0, so it must not count)
		rr(11'h00D, v); chk("features: mode 7, watchdog, last error, keyboard report, sticks, mice", v, 8'h3F);
		rw(11'h64C, 8'h86); rw(11'h64D, 8'h07); rw(11'h64E, 8'h00); rw(11'h64F, 8'h83); rw(11'h60A, 1);
		report[6] = 8'h80; report_new = 1; wait_ms(4);
		chk("mode 7: null 0x80 is not a direction", pad, 16'h0401);
		report[6] = 8'h07; report_new = 1; wait_ms(4);
		chk("mode 7: up-left holds up", pad, 16'h0409);
		report[6] = 8'h01; report_new = 1; wait_ms(4);
		chk("mode 7: up-right holds up", pad, 16'h0409);
		report[6] = 8'h02; report_new = 1; wait_ms(4);
		chk("mode 7: right is not up", pad, 16'h0401);
		report[6] = 8'h00; rw(11'h64C, 8'h00); rw(11'h60A, 1); report_new = 1; wait_ms(4);
		// engine watchdog: a report cut off before its end of packet leaves the
		// PHY waiting; the watchdog resets the engine and the next poll gets it
		rr(11'h00E, v); chk("watchdog count before", v, 0);
		rw(11'h607, 0);
		cut_arm = 1; report[1] = 8'h80; report_new = 1;
		wait_ms(10);
		rr(11'h00E, v); chk("watchdog fired once", v, 1);
		chk("report after the watchdog (select only)", pad, 16'h0400);
		chk("cut was used", cut_arm, 0);
		report[1] = 8'h10; report_new = 1; wait_ms(4);
		chk("polling goes on after the watchdog", pad, 16'h0401);
		rr(11'h607, v); chk("the cut counted as a poll error", v, 1);
		rr(11'h60B, v); chk("last error: timeout (watchdog)", v, 4);
		rr(11'h608, v); chk("last result after recovery: not an error", v < 3, 1);
		rw(11'h607, 0); rr(11'h607, v); chk("poll errors cleared by a write", v, 0);
		// press latch and counts (0x024-0x029): taps between two MCU reads
		{report[1], report[2]} = {8'h80, 8'h08}; report_new = 1; wait_ms(4);   // all released
		rr(11'h024, v);                                                         // clear
		for (i = 0; i < 2; i = i + 1) begin
			report[1] = 8'h10; report_new = 1; wait_ms(4);                      // up
			report[1] = 8'h80; report_new = 1; wait_ms(4);                      // released
		end
		rr(11'h024, v); chk("up latched", v[0], 1);
		rr(11'h026, v); chk("up tapped twice: count 2", v[1:0], 2);
		rr(11'h027, v); chk("select (bit 10) count 0", v[5:4], 0);
		for (i = 0; i < 4; i = i + 1) begin
			report[1] = 8'h10; report_new = 1; wait_ms(4);
			report[1] = 8'h80; report_new = 1; wait_ms(4);
		end
		rr(11'h024, v); rr(11'h026, v); chk("4 taps saturate at 3", v[1:0], 3);
		rr(11'h024, v); chk("latch cleared by the read", v[0], 0);
		rr(11'h026, v); chk("count cleared by the read", v[1:0], 0);
		{report[1], report[2]} = {8'h10, 8'h07}; report_new = 1; wait_ms(4);  // back to up + select
		// the raw keyboard report: slot +0x00 bit 2 makes the slot a keyboard
		rw(11'h600, 8'h05); rr(11'h600, v); chk("slot config reads back the keyboard bit", v, 8'h05);
		chk("keyboard bit alone doesn't make a report", kbd, 0);
		i = kbd_n;
		{report[0], report[1], report[2], report[3], report[4], report[5], report[6], report[7]}
			= {8'h02, 8'h00, 8'h04, 8'h1E, 8'h00, 8'h00, 8'h00, 8'h00};   // left Shift, A, 1
		report_new = 1; wait_ms(4);
		chk("keyboard report", kbd[31:0], 32'h1E04_0002); chk("keyboard report, upper bytes", kbd[63:32], 0);
		chk("keyboard report: one strobe", kbd_n - i, 1);
		for (i = 2; i < 8; i = i + 1) report[i] = 8'h01;                // too many keys
		report[0] = 8'h00; report_new = 1; wait_ms(4);
		chk("too-many-keys report: the last good one stays", kbd[31:0], 32'h1E04_0002);
		for (i = 0; i < 8; i = i + 1) report[i] = 8'h00;
		report_new = 1; wait_ms(4);
		chk("all keys up", kbd, 0);
		report[2] = 8'h05; report_new = 1; wait_ms(4);
		chk("B down", kbd[23:16], 8'h05);
		rw(11'h600, 8'h01); repeat (20) @(posedge clk);
		chk("keyboard bit cleared: no keys", kbd, 0);
		report[2] = 8'h06; report_new = 1; wait_ms(4);
		chk("not a keyboard now: report ignored", kbd, 0);
		rw(11'h600, 8'h05);
		report[2] = 8'h07; report_new = 1; wait_ms(4);
		chk("keyboard again: D down", kbd[23:16], 8'h07);
		// pads without keyboards: slot 2 is a keyboard now
		chk("keyboard slot: in pad1", pad, 16'h0401); chk("keyboard slot: not in jpad1", jpad1, 0);
		// slot 2 a gamepad again, polled only every 255 ms so the next report goes to slot 3
		rw(11'h603, 255); rw(11'h600, 8'h01); repeat (20) @(posedge clk);
		chk("gamepad slot: jpad1 = pad1", jpad1, 16'h0401);
		// slot 3: a keyboard on player 1, same device, its map gives A from byte 0 bit 0
		for (i = 0; i < 64; i = i + 1) rw(11'h740 + i, 0);
		rw(11'h750, 8'h80);
		rr(11'h604, v); rw(11'h704, v);                       // the device's data toggle, from slot 2
		rw(11'h701, 5); rw(11'h702, 1); rw(11'h703, 2); rw(11'h700, 8'h05);
		report[0] = 8'h01; report_new = 1; wait_ms(8);
		rr(11'h706, v); chk("slot 3 took the report", v, 1);
		chk("mixed: pad1 has both slots", pad, 16'h0411);
		chk("mixed: jpad1 has the gamepad only", jpad1, 16'h0401);
		rw(11'h600, 8'h00); repeat (20) @(posedge clk);
		chk("gamepad disabled: jpad1", jpad1, 0); chk("gamepad disabled: pad1 keeps the keyboard", pad, 16'h0010);
		rw(11'h700, 8'h03); repeat (20) @(posedge clk);       // slot 3: player 2, not a keyboard
		chk("slot 3 a pad on player 2: jpad2", jpad2, 16'h0010); chk("slot 3 on player 2: jpad1", jpad1, 0);
		chk("slot 3 on player 2: pad2", pad2, 16'h0010);
		// two pads on player 2: slot 2 (LX byte 6) and slot 3 (LX byte 6 inverted); the first slot's
		// stick. (Both poll one endpoint here, so they take turns: slot 3 first, then slot 2 with the
		// device's data toggle.)
		for (i = 0; i < 8; i = i + 1) begin rw(11'h610 + i, 0); rw(11'h710 + i, 0); end
		rw(11'h710, 8'h86); rw(11'h711, 8'h02); rw(11'h712, 8'h86); rw(11'h713, 8'h02);   // slot 3: inverted
		report[6] = 8'h30;
		rr(11'h706, st); c3 = st;
		for (i = 0; i < 20 && st == c3; i = i + 1) begin report_new = 1; wait_ms(3); rr(11'h706, st); end
		chk("slot 3 took a report", st != c3, 1);
		chk("slot 3 alone: its stick", jaxis2[31:16], 16'hD0D0);
		rw(11'h703, 255);                                        // slot 3 polled rarely from here
		rw(11'h610, 8'h86); rw(11'h612, 8'h86);                 // slot 2: LX, LY byte 6
		rr(11'h704, v); rw(11'h604, v);
		rw(11'h603, 2); rw(11'h600, 8'h03);                      // slot 2: player 2 again, every 2 ms
		rr(11'h606, v); c2 = v;
		for (i = 0; i < 20 && v == c2; i = i + 1) begin report_new = 1; wait_ms(3); rr(11'h606, v); end
		chk("slot 2 took a report", v != c2, 1);
		chk("both slots: left stick from slot 2", jaxis2[31:16], 16'h3030);
		rw(11'h600, 8'h00); repeat (20) @(posedge clk);
		chk("slot 2 off: from slot 3 (inverted)", jaxis2[31:16], 16'hD0D0);
		// ---- mice (docs/MOUSE.md): slot 2 a mouse on player 1, slot 3 off
		rw(11'h700, 8'h00); rw(11'h703, 255);
		for (i = 0; i < 8; i = i + 1) report[i] = 8'h00;
		g1 = mgen1; g2 = mgen2;
		rw(11'h603, 2); rw(11'h600, 8'h09); repeat (20) @(posedge clk);      // enable, player 1, mouse
		rr(11'h600, v); chk("slot config reads back the mouse bit", v, 8'h09);
		chk("mouse set up: player 1's generation changes", mgen1 != g1, 1);
		chk("mouse set up: player 2's generation does not", mgen2, g2);
		chk("mouse: not ok before a report", mok1, 0);
		m0 = mouse1;
		report[1] = 8'h7F; report_new = 1; wait_ms(4);
		chk("mouse: +127", mouse1, 16'(m0 + 16'd127)); chk("mouse: ok after a report", mok1, 1);
		report[1] = 8'h80; report_new = 1; wait_ms(4);
		chk("mouse: then -128", mouse1, 16'(m0 - 16'd1));
		report[1] = 8'h80; report_new = 1; wait_ms(4);
		chk("mouse: -128 again (wraps below its start)", mouse1, 16'(m0 - 16'd129));
		// every accepted report adds its X exactly once: many reports, the counter against the count
		m0 = mouse1; rr(11'h606, v); c2 = v;
		for (i = 0; i < 12; i = i + 1) begin report[1] = i[0] ? 8'hFB : 8'h09; report_new = 1; wait_ms(3); end
		rr(11'h606, v);
		chk("mouse: +9 / -5 alternating, each accepted report once", mouse1, 16'(m0 + (16'(v - c2) / 2) * 16'd4 + (16'(v - c2) % 2) * 16'd9));
		chk("mouse: that many reports accepted", v - c2, 12);
		// the buttons through the slot's map (e4: A from byte 0 bit 0)
		report[0] = 8'h01; report[1] = 8'h00; report_new = 1; wait_ms(4);
		chk("mouse: left button is A", pad[4], 1);
		report[0] = 8'h00; report_new = 1; wait_ms(4);
		// a report too short to hold X: nothing added, counted
		rr(11'h00F, v); c3 = v; m0 = mouse1;
		report_len = 2; report[1] = 8'h33; report_new = 1; wait_ms(4); report_len = 8;
		chk("mouse: a 2-byte report adds nothing", mouse1, m0);
		rr(11'h00F, v); chk("mouse: the short report counted", v - c3, 1);
		// moved to player 2: both generations change; player 1 not ok; player 2 ok only after a report
		g1 = mgen1; g2 = mgen2;
		rw(11'h600, 8'h0B); repeat (20) @(posedge clk);
		chk("moved: player 1's generation", mgen1 != g1, 1); chk("moved: player 2's generation", mgen2 != g2, 1);
		chk("moved: player 1 not ok", mok1, 0); chk("moved: player 2 not ok yet", mok2, 0);
		m0 = mouse2; report[1] = 8'h20; report_new = 1; wait_ms(4);
		chk("moved: player 2 ok", mok2, 1); chk("moved: player 2 counts", mouse2, 16'(m0 + 16'h20));
		// disabled: a new generation, not ok
		g2 = mgen2; rw(11'h600, 8'h0A); repeat (20) @(posedge clk);
		chk("mouse disabled: generation", mgen2 != g2, 1); chk("mouse disabled: not ok", mok2, 0);
		m0 = mouse2; report[1] = 8'h10; report_new = 1; wait_ms(4);
		chk("mouse disabled: reports add nothing", mouse2, m0);
		rw(11'h600, 8'h0B); report[1] = 8'h00; report_new = 1; wait_ms(4);   // on again, for the detach below
		chk("mouse on again: ok", mok2, 1);
		g1 = mgen1; g2 = mgen2;
		chk("device CRC errors", crc_errors, 0);
		$display("device saw %0d NAKed polls, %0d reports", nak_ep1, reports_sent);
		// unplug: pad must clear
		attached = 0;
		wait_ms(1);
		rr(11'h000, st); chk("detached flag", st[3], 1);
		chk("pad cleared on detach", pad, 0);
		chk("keyboard report cleared on detach", kbd, 0);
		chk("pad2 cleared on detach", pad2, 0); chk("jpad2 cleared on detach", jpad2, 0);
		chk("sticks cleared on detach", jaxis2, {6'd0, 32'h80808080});
		chk("mouse: not ok after detach", mok2, 0);
		chk("mouse: generations change on detach", mgen1 != g1 && mgen2 != g2, 1);
		if (errors == 0) $display("PASS (%s speed)", LS ? "low" : "full");
		else $display("FAILED: %0d errors", errors);
		$finish;
	end
	initial begin #(400_000_000); $display("TIMEOUT"); $finish; end
endmodule
