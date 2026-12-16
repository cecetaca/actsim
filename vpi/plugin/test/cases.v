// Mistakes in the calls, options of $actsim, and the delays of a CHP
// process: one case per run, picked with +case=<n>. run.sh looks for the
// text each case must print.
`timescale 1ps / 1ps
module TOP;

reg clk, d, q, x;
reg [7:0] din, qd;
integer n, h;
time t_clk;

initial
  begin
    clk = 0; d = 0; din = 0;
    if (!$value$plusargs ("case=%d", n)) n = 0;
    case (n)
      // a task before any design is loaded: refused, the run goes on
      1: begin
	 $to_actsim (".clk", "clk");
	 $display ("case 1 went on");
      end
      // a Verilog name that does not exist: the simulation is stopped
      2: begin
	 $actsim ("pins.act pins");
	 $to_actsim (".nosuch", "clk");
      end
      // an actsim name that does not exist
      3: begin
	 $actsim ("pins.act pins");
	 $to_actsim (".clk", "nosuch");
      end
      // the same actsim variable tied twice
      4: begin
	 $actsim ("pins.act pins");
	 $to_actsim (".clk", "clk");
	 $from_actsim ("clk", ".x");
      end
      // a second design
      5: begin
	 $actsim ("pins.act pins");
	 $actsim ("ring.act ring");
	 $display ("case 5 went on");
      end
      // vectors of different lengths
      6: begin
	 $actsim ("pins.act pins");
	 $to_actsim_vec (".din", 7, 0, "b", 0, 3);
	 $display ("case 6 went on");
      end
      // a handle that $actsim did not return
      7: begin
	 $actsim ("pins.act pins", h);
	 $to_actsim (".clk", "clk", 3);
	 $display ("case 7 went on");
      end
      // the delay of the CHP sampler: q follows clk after 10 actsim units
      // (100 ps), as it does in actsim run by itself with "set clk 1"
      8, 9: begin
	 if (n == 8) $actsim ("pins.act pins");
	 // an option of the actsim command line: no delay in CHP
	 else $actsim ("-cnf=zero.conf pins.act pins");
	 $to_actsim (".clk", "clk");
	 $to_actsim (".d", "d");
	 $from_actsim ("q", ".q");
	 #1000 d = 1;
	 #1000 clk = 1; t_clk = $time;
	 @(q);
	 $display ("case %0d: q = %b, %0d ps after clk", n, q, $time - t_clk);
      end
      // a design whose initialization takes time in actsim (init.act):
      // the counter must still answer 200 ps after the clock edge, as it
      // does in actsim run by itself
      10: begin
	 $actsim ("init.act init");
	 $to_actsim (".clk", "clk");
	 $to_actsim (".d", "rst");
	 $from_actsim ("q", ".qd");
	 #500 clk = 1; t_clk = $time;
	 @(qd);
	 $display ("case 10: q = %0d, %0d ps after clk", qd, $time - t_clk);
      end
      default: $display ("no such case");
    endcase
    #100 $finish;
  end

endmodule
