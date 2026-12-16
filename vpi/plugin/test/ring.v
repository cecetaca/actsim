// The demo of vcsprsim (demo.v), for actsim: actsim holds two inverters
// a -> b -> c, and this testbench closes the ring with a delay of its own.
// With actsim's default gate delay (10 units of 10 ps) a changes every
// 300 ps: 100 ps here, 200 ps in actsim.
//
// The same ring checks the conversion between the time units of the two
// simulators (actsim's unit is 10 ps):
//   default   precision 1 ps: 10 Verilog ticks per actsim unit
//   +define+SAME    10 ps: the same unit
//   +define+FINE    1 fs: 10000 ticks per actsim unit
//   +define+COARSE  1 ns: 100 actsim units per tick. actsim's 200 ps are
//                   rounded up to the next tick, so a changes every 2 ns
//   +define+LATE    as the default, with the design loaded at 1234 ps
`ifdef COARSE
 `timescale 1ns / 1ns
 `define DELAY 1
 `define PERIOD 2
`elsif FINE
 `timescale 1ps / 1fs
 `define DELAY 100
 `define PERIOD 300
`elsif SAME
 `timescale 10ps / 10ps
 `define DELAY 10
 `define PERIOD 30
`else
 `timescale 1ps / 1ps
 `define DELAY 100
 `define PERIOD 300
`endif
`ifndef EXPECT
 `define EXPECT `PERIOD
`endif
// length of the run, in delays of the testbench
`ifndef STEPS
 `define STEPS 60
`endif

module TOP;

reg a, c;
integer n, errors;
time last;

initial
  begin
    n = 0;
    errors = 0;
    last = 0;
`ifdef LATE
    #1234;
`endif
    $actsim("ring.act ring");
    $to_actsim ("TOP.a", "a");
    $from_actsim ("c", ".c");
`ifndef QUIET
    $actsim_cmd ("watch b");
`endif

    a <= #(`DELAY / 2) 0;
    #(`STEPS * `DELAY);
    if (n < 15) begin
       errors = errors + 1;
       $display ("FAIL: only %0d changes of a", n);
    end
    if (errors == 0) $display ("PASS ring: %0d changes of a, %0d apart", n, `EXPECT);
    else $display ("FAIL ring: %0d errors", errors);
    $finish;
  end

always @(c)
  begin
     a <= #(`DELAY) ~c;
  end

always @(a)
  begin
     // every interval counts, the first included: a constant lateness of
     // the plug-in would not show in the later ones. (Loaded off actsim's
     // 10 ps grid, the first interval is 296 ps: the time of a change is
     // rounded down to actsim's unit.)
`ifdef LATE
     if (n > 1 && $time - last != `EXPECT) begin
`else
     if (n > 0 && $time - last != `EXPECT) begin
`endif
	errors = errors + 1;
	$display ("FAIL: a changed after %0t, expected %0d", $time - last, `EXPECT);
     end
     n = n + 1;
     last = $time;
  end

endmodule
