# taxi's taxi_axis_arb_mux testbench, unchanged, on either the SystemVerilog
# module (SIM=verilator, icarus, xcelium...) or the ACT port (SIM=actsim).
#
#     make TAXI=/path/to/taxi SIM=verilator
#     make TAXI=/path/to/taxi SIM=actsim ACTSIM=/path/to/vpi-enabled/actsim
#
# The Python test is taxi's own file; only the DUT differs. The ACT port
# arbitrates arbitrarily, so run_arb_test, which expects the RTL's
# fixed-priority order, can differ (it does under random delays).

TOPLEVEL_LANG = verilog

SIM ?= verilator
WAVES ?= 0

COCOTB_HDL_TIMEUNIT = 1ns
COCOTB_HDL_TIMEPRECISION = 1ps

# a checkout of taxi that has the ACT ports (src/cndm/act)
ifeq ($(strip $(TAXI)),)
    $(error set TAXI to a taxi checkout)
endif
TB_DIR   = $(TAXI)/src/axis/tb/taxi_axis_arb_mux
RTL_DIR  = $(TAXI)/src/axis/rtl

DUT      = taxi_axis_arb_mux
COCOTB_TEST_MODULES = test_$(DUT)
COCOTB_TOPLEVEL     = test_$(DUT)

# the test file stays in taxi
export PYTHONPATH := $(TB_DIR)$(if $(PYTHONPATH),:$(PYTHONPATH))

# module parameters (as in taxi's Makefile)
export PARAM_S_COUNT := 4
export PARAM_DATA_W := 8
export PARAM_KEEP_EN := $(shell expr $(PARAM_DATA_W) \> 8 )
export PARAM_KEEP_W := $(shell expr \( $(PARAM_DATA_W) + 7 \) / 8 )
export PARAM_STRB_EN := 0
export PARAM_LAST_EN := 1
export PARAM_ID_EN := 1
export PARAM_S_ID_W := 8
export PARAM_M_ID_W := $(shell python -c "print($(PARAM_S_ID_W) + ($(PARAM_S_COUNT)-1).bit_length())")
export PARAM_DEST_EN := 1
export PARAM_DEST_W := 8
export PARAM_USER_EN := 1
export PARAM_USER_W := 1
export PARAM_UPDATE_TID := 1
export PARAM_ARB_ROUND_ROBIN := 0
export PARAM_ARB_LSB_HIGH_PRIO := 1

ifeq ($(SIM), actsim)
	# The ACT port of the module itself: test_taxi_axis_arb_mux.sv needs no
	# ACT counterpart. actsim makes clk, rst and the AXI-Stream pins of
	# s_axis[] and m_axis from the channel ports of the process.
	ACT_DIR           = $(TAXI)/src/cndm/act
	ACT_TOPLEVEL     ?= taxi::axis::arb_mux
	ACT_SOURCES      ?= $(ACT_DIR)/lib/taxi/src/axis/rtl/taxi_axis_arb_mux.act
	ACT_INCLUDE_DIRS  = $(ACT_DIR)
	ACTSIM_CLOCK     ?= clk
	ACTSIM_RESET     ?= rst
	ACTSIM_CHAN_PINS ?= tvalid tready tdata

	include ../../cocotb_actsim/makefiles/Makefile.actsim
else
	# handle file list files
	process_f_file = $(call process_f_files,$(addprefix $(dir $1),$(shell cat $1)))
	process_f_files = $(foreach f,$1,$(if $(filter %.f,$f),$(call process_f_file,$f),$f))
	uniq_base = $(if $1,$(call uniq_base,$(foreach f,$1,$(if $(filter-out $(notdir $(lastword $1)),$(notdir $f)),$f,))) $(lastword $1))

	VERILOG_SOURCES += $(TB_DIR)/$(COCOTB_TOPLEVEL).sv
	VERILOG_SOURCES += $(RTL_DIR)/$(DUT).f
	VERILOG_SOURCES := $(call uniq_base,$(call process_f_files,$(VERILOG_SOURCES)))

	ifeq ($(SIM), icarus)
		COMPILE_ARGS += $(foreach v,$(filter PARAM_%,$(.VARIABLES)),-P $(COCOTB_TOPLEVEL).$(subst PARAM_,,$(v))=$($(v)))
	else ifeq ($(SIM), verilator)
		COMPILE_ARGS += $(foreach v,$(filter PARAM_%,$(.VARIABLES)),-G$(subst PARAM_,,$(v))=$($(v)))

		ifeq ($(WAVES), 1)
			COMPILE_ARGS += --trace-fst
			VERILATOR_TRACE = 1
		endif
	endif

	include $(shell cocotb-config --makefiles)/Makefile.sim
endif
