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
#  Build actsim in the top-level directory first: the library holds the
#  objects of that build. This directory is not built by the top-level
#  Makefile, and nothing here is installed.
#
#-------------------------------------------------------------------------
TARGET=libactsimvpi.a
SHLIB=libactsimvpi.so
TOP=../..

EXTRA=$(TARGET)

# the simulator: SIMOBJS of the top-level Makefile, that is, everything
# but main() and the VPI provider (here the Verilog simulator provides
# VPI)
SIM=actsim core main constraints chpsim chpgraph prssim state channel xycesim \
	ext_ctl

OBJS=vpi_actsim_plugin.o

SRCS=vpi_actsim_plugin.cc vpi_actsim_startup.cc

DEPEND_FLAGS=-I.. -I$(TOP)

CLEAN=$(TARGET) $(SHLIB)

include $(TOP)/config.mk

ifdef N_CIR_XyceCInterface_INCLUDE
include $(TOP)/xyce.in
endif

include $(ACT_HOME)/scripts/Makefile.std

DFLAGS+=-I.. -I$(TOP)

# what the Verilog simulator has to link after the library
LIBS=-L$(INSTALLLIB) -lactannotate $(LIBACTPASS) $(LIBASIM) $(LIBACTSCMCLI) -ltracelib -lstdc++ -lm -ldl -ledit $(LIBXYCE) -lz

# the objects of the top-level build, where its Makefile leaves them
SIMOBJS=$(SIM:%=$(TOP)/$(EXT)/%.o)

$(TARGET): $(OBJS) $(SIMOBJS)
	rm -f $(TARGET)
	ar ruv $(TARGET) $(OBJS) $(SIMOBJS)
	$(RANLIB) $(TARGET)

$(SIMOBJS):
	@echo "$@ not found: build actsim in $(TOP) first"; exit 1

.PHONY: shared libs

libs:
	@echo $(LIBS)

# The shared library needs position-independent objects, so it compiles
# the simulator again.
SHOBJS=$(SIM:%=%.os) vpi_actsim_plugin.os vpi_actsim_startup.os

shared: $(SHLIB)

%.os: $(TOP)/%.cc
	$(CXX) -c $(CFLAGS) $(DFLAGS) $(shell echo $(SH_BUILD_OPTIONS)) -std=$(CPPSTD) $< -o $@

%.os: ../%.cc
	$(CXX) -c $(CFLAGS) $(DFLAGS) $(shell echo $(SH_BUILD_OPTIONS)) -std=$(CPPSTD) $< -o $@

# -Bsymbolic: the library uses its own functions, whatever the Verilog
# simulator that loads it happens to export under the same names
$(SHLIB): $(SHOBJS)
	$(CXX) $(shell echo $(SH_LINK_OPTIONS)) -Wl,-Bsymbolic -o $(SHLIB) $(SHOBJS) \
		-L$(INSTALLLIB) -lactannotate_sh -lactpass_sh -lact_sh \
		-lasim -lactscmcli -lactscm -ltracelib -lvlsilib_sh \
		-lm -ldl -ledit $(LIBXYCE) -lz

-include Makefile.deps
