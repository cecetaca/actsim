#!/bin/sh
#
# Build actsim in a folder of its own, without installing anything: for
# trying this checkout next to an ACT installation that must stay as it is
# (a shared one, say). The checkout is only read: its files are copied to
# the build folder and built there against the ACT installation in $ACT_HOME.
#
#   vpi/cocotb/build_local.sh <build folder>
#
# Files with uncommitted changes are built as they are.
#
set -e

if [ $# -ne 1 ]; then
  echo "usage: $0 <build folder>" >&2
  exit 2
fi
if [ -z "$ACT_HOME" ]; then
  echo "ACT_HOME is not set" >&2
  exit 2
fi

SRC=$(cd "$(dirname "$0")/../.." && pwd)
mkdir -p "$1"
OUT=$(cd "$1" && pwd)

# tracked files and new files that are not ignored
(cd "$SRC" && git ls-files -co --exclude-standard -z | tar --null -T - -cf -) \
  | tar -x -C "$OUT"
cd "$OUT"

./configure

# Xyce (analog co-simulation) needs xyce.in, which grab_xyce.sh makes from a
# Xyce build folder. Without one, Xyce support is left out of this binary.
if [ -n "$XYCE_BUILD" ]; then
  ./grab_xyce.sh "$XYCE_BUILD"
elif [ ! -f xyce.in ]; then
  echo "note: XYCE_BUILD is not set: building without Xyce support"
  : > config.mk
  grep -v FOUND_N_CIR_XyceCInterface config_pkg.h > config_pkg.h.tmp
  mv config_pkg.h.tmp config_pkg.h
fi

# Only the simulator itself. The simlib sub-folder is skipped on purpose: its
# Makefile copies libactsimext_sh.so into $ACT_HOME/lib as part of a plain
# "make", and this script must not write into the ACT installation.
make SUBDIRS= depend
make SUBDIRS=

echo
echo "built: $OUT/actsim.$("$ACT_HOME"/scripts/getarch)_$("$ACT_HOME"/scripts/getos)"
