// Every kind of connection between Verilog and actsim, on pins.act:
// bools and integers in both directions (8 and 70 bits), arrays through
// the _vec tasks (one of them reversed), a variable set by an actsim
// command, the handle argument, and a design loaded after time 0.
`timescale 1ps / 1ps
module TOP;

reg clk, d;
reg [7:0] din;
reg [69:0] win;
reg q;
reg [7:0] qd;
reg [69:0] wout;
reg [3:0] bus;
reg [3:0] obus;
reg enq;
reg nb0;
integer h, i, errors, checks;
reg exp_q;
reg [7:0] exp_qd;
reg [69:0] exp_w;
time t_set;

task check (input ok, input [255:0] what);
  begin
     checks = checks + 1;
     if (!ok) begin
	errors = errors + 1;
	$display ("FAIL at %0t: %0s", $time, what);
     end
  end
endtask

initial
  begin
    errors = 0; checks = 0;
    clk = 0; d = 0; din = 0; win = 0; bus = 0;
    h = -1;

    // not at time 0, and not at a multiple of actsim's 10 ps unit
    #1237;
    $actsim("pins.act pins", h);
    check (h == 0, "handle");
    $to_actsim ("TOP.clk", "clk", h);
    $to_actsim (".d", "d");
    $to_actsim (".din", "din");
    $to_actsim (".win", "win");
    $from_actsim ("q", ".q");
    $from_actsim ("qd", "TOP.qd", h);
    $from_actsim ("wout", ".wout");
    // bus[3] -> b[0] ... bus[0] -> b[3], and o[k] -> obus[k]
    $to_actsim_vec (".bus", 3, 0, "b", 0, 3);
    $from_actsim_vec ("o", 0, 3, ".obus", 0, 3);
    $from_actsim ("enq", ".enq");
    // the inverse of b[0], tied by itself: it shows which element of bus
    // the _vec task gave to b[0]
    $from_actsim ("nb0", ".nb0");

    // the sampler: 20 clock cycles of 10 ns
    #763;
    for (i = 0; i < 20; i = i + 1) begin
       d = (i * 7 + 3) % 3 == 0;
       din = i * 37 + 5;
       win = {6'h2a, 32'hdeadbeef, 32'h0} + i * 64'h100000001;
       exp_q = d; exp_qd = din; exp_w = win + 1;
       #1000 clk = 1;
       #5000 clk = 0;
       check (q === exp_q, "q");
       check (qd === exp_qd, "qd");
       check (wout === exp_w, "wout");
       #4000;
    end

    // the buffers: bus[3-k] drives b[k], and o[k] drives obus[k]
    for (i = 0; i < 16; i = i + 1) begin
       bus = i;
       #1000;
       check (obus === {bus[0], bus[1], bus[2], bus[3]}, "obus");
       check (nb0 === ~bus[3], "nb0: bus[3] drives b[0]");
    end
    // an unknown value crosses in both directions (through the production
    // rules: a CHP assignment does not pass it on)
    bus = 4'b1x0x;
    #1000;
    check (obus === 4'bx0x1, "obus with x");
    bus = 4'b0110;
    #1000;
    check (obus === 4'b0110, "obus after x");

    // a variable that only actsim sets: enq follows after one gate delay
    $actsim_cmd ("set en 0");
    #1000;
    check (enq === 1'b1, "enq after set en 0");
    t_set = $time;
    $actsim_cmd ("set en 1", h);
    @(enq);
    check (enq === 1'b0, "enq after set en 1");
    check ($time - t_set == 100, "enq delay");

    if (errors == 0) $display ("PASS pins: %0d checks", checks);
    else $display ("FAIL pins: %0d of %0d checks", errors, checks);
    $finish;
  end

endmodule
