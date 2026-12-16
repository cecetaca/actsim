#-------------------------------------------------------------------------
#
#  Copyright (c) 2020 Rajit Manohar
#
#  This program is free software; you can redistribute it and/or
#  modify it under the terms of the GNU General Public License
#  as published by the Free Software Foundation; either version 2
#  of the License, or (at your option) any later version.
#
#  This program is distributed in the hope that it will be useful,
#  but WITHOUT ANY WARRANTY; without even the implied warranty of
#  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
#  GNU General Public License for more details.
#
#  You should have received a copy of the GNU General Public License
#  along with this program; if not, write to the Free Software
#  Foundation, Inc., 51 Franklin Street, Fifth Floor,
#  Boston, MA  02110-1301, USA.
#
#-------------------------------------------------------------------------
EXE=actsim.$(EXT)

SUBDIRS=simlib
TARGETS=$(EXE)
TARGETINCS=actsim_ext.h
TARGETINCSUBDIR=act

# the simulator; vpi/plugin puts the same objects in a library for
# Verilog simulators
SIMOBJS=actsim.o core.o main.o \
	constraints.o \
	chpsim.o chpgraph.o prssim.o state.o channel.o xycesim.o \
	ext_ctl.o

# the program: main() and the VPI provider
VPIOBJS=vpi_objects.o vpi_run.o vpi_chan.o vpi_api.o

OBJS=$(SIMOBJS) actsim_main.o $(VPIOBJS)

# sources that are in vpi/
VPISRC=vpi/ext_ctl.cc $(VPIOBJS:%.o=vpi/%.cc)

SRCS=$(filter-out $(notdir $(VPISRC)),$(OBJS:.o=.cc)) $(VPISRC)

include config.mk

ifdef N_CIR_XyceCInterface_INCLUDE
include xyce.in
endif

include $(ACT_HOME)/scripts/Makefile.std

$(EXE): $(OBJS) $(ACTPASSDEPEND) $(ACT_HOME)/lib/libtracelib.a
	$(CXX) $(SH_EXE_OPTIONS) -rdynamic $(CFLAGS) $(OBJS) -o $(EXE) -lactannotate $(LIBACTPASS) $(LIBASIM) $(LIBACTSCMCLI) -ltracelib -lm -ldl -ledit $(LIBXYCE) -lz

%.o: vpi/%.cc
	$(CXX) -c $(CFLAGS) $(DFLAGS) -I. -std=$(CPPSTD) $< -o $@

-include Makefile.deps
