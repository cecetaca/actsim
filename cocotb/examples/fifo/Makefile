# A 3-place CHP FIFO, tested through clocked valid/ready pins that actsim
# makes from its two channel ports. There is no ACT wrapper: the process
# simulated is the FIFO itself.
#
#     make ACTSIM=/path/to/vpi-enabled/actsim
#     make ACTSIM=... ACTSIM_RANDOM=1 ACTSIM_SEED=3      # random delays
#     make ACTSIM=... WAVES=1                            # sim_build/fifo.vcd

SIM ?= actsim

COCOTB_TOPLEVEL     = fifo
COCOTB_TEST_MODULES = test_fifo

export PARAM_W := 8

ifeq ($(SIM), actsim)
	ACT_SOURCES = fifo.act
	ACTSIM_CLOCK ?= clk
	ACTSIM_RESET ?= rst

	include ../../cocotb_actsim/makefiles/Makefile.actsim
else
	$(error this example has no Verilog DUT: use SIM=actsim)
endif
