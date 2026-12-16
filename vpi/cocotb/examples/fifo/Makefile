# A 3-place CHP FIFO, tested through clocked valid/ready pins that actsim
# makes from its two channel ports. There is no ACT wrapper: the process
# simulated is the FIFO itself.
#
#     make ACTSIM=/path/to/vpi-enabled/actsim
#     make ACTSIM=... ACTSIM_RANDOM=1 ACTSIM_SEED=3      # random delays
#     make ACTSIM=... WAVES=1                            # sim_build/fifo.vcd
#
# The same test on the FIFO synthesized to circuits (needs ACT's synth2):
#
#     make ACTSIM=... PRS=1          # ring synthesis, two-phase bundled data

SIM ?= actsim

COCOTB_TOPLEVEL     = fifo
COCOTB_TEST_MODULES = test_fifo

export PARAM_W := 8

ifeq ($(SIM), actsim)
	ACTSIM_CLOCK ?= clk
	ACTSIM_RESET ?= rst

ifeq ($(PRS), 1)
	# synth2 writes fifo_syn.act from fifo.act; fifo_prs.act imports it
	# and adds the reset of the circuits. -ref=1 makes actsim simulate
	# the circuits (the refinement) of the process that synth2 wrote.
	PRS_DIR          = $(abspath $(SIM_BUILD))/prs
	ACT_SOURCES      = fifo_prs.act
	ACT_TOPLEVEL     = ring_fifo_3$(PARAM_W)_4
	ACT_INCLUDE_DIRS = $(PRS_DIR)
	SIM_ARGS        += -ref=1
	CUSTOM_SIM_DEPS  = $(PRS_DIR)/fifo_syn.act
else
	ACT_SOURCES = fifo.act
endif

	include ../../cocotb_actsim/makefiles/Makefile.actsim

$(PRS_DIR)/fifo_syn.act: fifo.act
	mkdir -p $(PRS_DIR)
	cd $(PRS_DIR) && synth2 -F ring -C bd2 -p 'fifo<$(PARAM_W)>' \
	    -e fifo_syn_expr.act -o fifo_syn.act $(CURDIR)/fifo.act
else
	$(error this example has no Verilog DUT: use SIM=actsim)
endif
