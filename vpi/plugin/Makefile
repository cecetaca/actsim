#-------------------------------------------------------------------------
#
#  actsim as a plug-in of a Verilog simulator (see README.md).
#
#     make depend && make      libactsimvpi.a: the simulator and
#                              vpi_actsim_plugin.cc, to be linked into
#                              the Verilog simulator (VCS)
#     make shared              libactsimvpi.so, for simulators that load
#                              a library; needs ACT libraries built as
#                              position-independent code
#
#  Run ./configure in the top-level directory first. This directory is
#  not built by the top-level Makefile, and nothing here is installed.
#
#-------------------------------------------------------------------------
TARGET=libactsimvpi.a
SHLIB=libactsimvpi.so
TOP=../..

EXTRA=$(TARGET)

# the simulator itself, without the VPI provider (vpi/vpi_actsim.cc):
# here the Verilog simulator provides VPI
SIMSRC=actsim core main constraints chpsim chpgraph prssim state channel xycesim

OBJS=$(SIMSRC:%=%.os) vpi_actsim_plugin.os

SRCS=vpi_actsim_plugin.cc vpi_actsim_startup.cc $(SIMSRC:%=$(TOP)/%.cc)

DEPEND_FLAGS=-I. -I.. -I$(TOP) -DACTSIM_PLUGIN

CLEAN=$(TARGET) $(SHLIB)

include $(TOP)/config.mk

ifdef N_CIR_XyceCInterface_INCLUDE
include $(TOP)/xyce.in
endif

include $(ACT_HOME)/scripts/Makefile.std

DFLAGS+=-DACTSIM_PLUGIN -I.. -I$(TOP)

%.os: $(TOP)/%.cc
	$(CXX) -c $(CFLAGS) $(DFLAGS) $(shell echo $(SH_BUILD_OPTIONS)) -std=$(CPPSTD) $< -o $@

# what the Verilog simulator has to link after the library
LIBS=-L$(INSTALLLIB) -lactannotate $(LIBACTPASS) $(LIBASIM) $(LIBACTSCMCLI) -ltracelib -lstdc++ -lm -ldl -ledit $(LIBXYCE) -lz

$(TARGET): $(OBJS)
	ar ruv $(TARGET) $(OBJS)
	$(RANLIB) $(TARGET)

.PHONY: shared libs

shared: $(SHLIB)

libs:
	@echo $(LIBS)

# -Bsymbolic: the library uses its own functions, whatever the Verilog
# simulator that loads it happens to export under the same names
$(SHLIB): $(OBJS) vpi_actsim_startup.os
	$(CXX) $(shell echo $(SH_LINK_OPTIONS)) -Wl,-Bsymbolic -o $(SHLIB) $(OBJS) vpi_actsim_startup.os \
		-L$(INSTALLLIB) -lactannotate_sh -lactpass_sh -lact_sh \
		-lasim -lactscmcli -lactscm -ltracelib -lvlsilib_sh \
		-lm -ldl -ledit $(LIBXYCE) -lz

-include Makefile.deps
