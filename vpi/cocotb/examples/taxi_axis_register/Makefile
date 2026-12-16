# taxi's taxi_axis_register testbench, unchanged, on either the SystemVerilog
# module (SIM=verilator, icarus, xcelium...) or the ACT port (SIM=actsim).
#
#     make TAXI=/path/to/taxi SIM=verilator
#     make TAXI=/path/to/taxi SIM=actsim ACTSIM=/path/to/vpi-enabled/actsim
#
# The Python test is taxi's own file; only the DUT differs.

TOPLEVEL_LANG = verilog

SIM ?= verilator
WAVES ?= 0

COCOTB_HDL_TIMEUNIT = 1ns
COCOTB_HDL_TIMEPRECISION = 1ps

# a checkout of taxi that has the ACT ports (src/cndm/act)
ifeq ($(strip $(TAXI)),)
    $(error set TAXI to a taxi checkout)
endif
TB_DIR   = $(TAXI)/src/axis/tb/taxi_axis_register
RTL_DIR  = $(TAXI)/src/axis/rtl

DUT      = taxi_axis_register
COCOTB_TEST_MODULES = test_$(DUT)
COCOTB_TOPLEVEL     = test_$(DUT)

# the test file stays in taxi
export PYTHONPATH := $(TB_DIR)$(if $(PYTHONPATH),:$(PYTHONPATH))

# module parameters (as in taxi's Makefile)
export PARAM_DATA_W := 8
export PARAM_KEEP_EN := $(shell echo $$(( $(PARAM_DATA_W) > 8 )))
export PARAM_KEEP_W := $(shell echo $$(( ( $(PARAM_DATA_W) + 7 ) / 8 )))
export PARAM_STRB_EN := 0
export PARAM_LAST_EN := 1
export PARAM_ID_EN := 1
export PARAM_ID_W := 8
export PARAM_DEST_EN := 1
export PARAM_DEST_W := 8
export PARAM_USER_EN := 1
export PARAM_USER_W := 1
export PARAM_REG_TYPE := 2

ifeq ($(SIM), actsim)
	# The ACT port of the module itself: test_taxi_axis_register.sv needs no
	# ACT counterpart. actsim makes clk, rst and the AXI-Stream pins of
	# s_axis and m_axis from the channel ports of the process.
	ACT_DIR           = $(TAXI)/src/cndm/act
	ACT_TOPLEVEL     ?= taxi::axis::axis_register
	ACT_SOURCES      ?= $(ACT_DIR)/lib/taxi/src/axis/rtl/taxi_axis_register.act
	ACT_INCLUDE_DIRS  = $(ACT_DIR)
	ACTSIM_CLOCK     ?= clk
	ACTSIM_RESET     ?= rst
	ACTSIM_CHAN_PINS ?= tvalid tready tdata

	include ../../cocotb_actsim/makefiles/Makefile.actsim
else
	VERILOG_SOURCES += $(TB_DIR)/$(COCOTB_TOPLEVEL).sv
	VERILOG_SOURCES += $(RTL_DIR)/$(DUT).sv
	VERILOG_SOURCES += $(RTL_DIR)/taxi_axis_if.sv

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
