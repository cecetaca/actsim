#!/bin/sh
#
# Tests of actsim as a plug-in of a Verilog simulator, with VCS.
#
#   ./run.sh [<output folder>]            (default: runs/ next to this file)
#
# Needs: vcs on the PATH (with its licence), ACT_HOME, and the library
# built by "make" in the folder above (LIB=<path> to use another copy).
#
#   ring.v    the demo of vcsprsim: a ring that crosses the two simulators,
#             once per time-unit setting; and once with a wrong expected
#             period, which must be reported
#   pins.v    bools, integers, arrays, a variable set by an actsim command
#   cases.v   mistakes in the calls, an actsim option, CHP delays, a design
#             whose initialization takes time

HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:-$HERE/runs}
mkdir -p "$OUT" || exit 1
OUT=$(cd "$OUT" && pwd)

LIB=${LIB:-$HERE/../libactsimvpi.a}
if [ ! -f "$LIB" ]; then
  echo "$LIB not found: run make in $HERE/.. first"
  exit 1
fi
if ! command -v vcs >/dev/null 2>&1; then
  echo "vcs not found"
  exit 1
fi
LIBS="-L$ACT_HOME/lib -lactannotate -lactpass -lact -lasim -lactscmcli -lactscm -ltracelib -lvlsilib -lstdc++ -lm -ldl -ledit -lz"

fail=0

# the designs are named by relative paths in the testbenches
cp "$HERE"/*.act "$HERE"/*.conf "$OUT"/ || exit 1

# build <name> <verilog file> [vcs options...]: compile into $OUT/<name>
build()
{
  name=$1
  src=$2
  shift 2
  mkdir -p "$OUT/$name"
  ( cd "$OUT/$name" &&
    vcs -full64 -q +vpi -P "$HERE/../vpi_actsim.tab" "$HERE/$src" "$LIB" $LIBS "$@" \
        -o simv ) > "$OUT/$name.vcs.log" 2>&1
  if [ ! -x "$OUT/$name/simv" ]; then
    printf '  %-14s ** FAILED to compile: see %s\n' "$name" "$OUT/$name.vcs.log"
    fail=1
    return 1
  fi
  return 0
}

# expect <label> <log> <text that must be there> [<text that must not be>]
expect()
{
  if grep -q -e "$3" "$2" && { [ -z "$4" ] || ! grep -q -e "$4" "$2"; }; then
    printf '  %-14s ok (%s)\n' "$1" "`grep -e "$3" "$2" | head -1`"
  else
    printf '  %-14s ** FAILED: see %s\n' "$1" "$2"
    fail=1
  fi
}

# sim <name> <log name> [simv options...]: run in $OUT, where the designs are
sim()
{
  name=$1
  log=$2
  shift 2
  ( cd "$OUT" && "./$name/simv" -q "$@" ) > "$OUT/$log.log" 2>&1
}

for v in default SAME FINE COARSE LATE; do
  if [ $v = default ]; then def=""; else def="+define+$v"; fi
  build ring_$v ring.v $def && sim ring_$v ring_$v && \
    expect ring_$v "$OUT/ring_$v.log" "^PASS ring" "FAIL"
done
build ring_wrong ring.v +define+EXPECT=310 && sim ring_wrong ring_wrong && \
  expect ring_wrong "$OUT/ring_wrong.log" "^FAIL ring" "^PASS"

build pins pins.v && sim pins pins && expect pins "$OUT/pins.log" "^PASS pins: 98 checks" "FAIL"

if build cases cases.v; then
  c() { n=$1; shift; sim cases case$n +case=$n; expect case$n "$OUT/case$n.log" "$@"; }
  c 1 "case 1 went on"
  grep -q "invalid handle" "$OUT/case1.log" || { echo "  case1          ** FAILED: no message"; fail=1; }
  c 2 "net name .nosuch. not found" "went on"
  c 3 ".nosuch. not found in the ACT design" "went on"
  c 4 "already has an association" "went on"
  c 5 "a design is already loaded"
  c 6 "number of elements in VCS and ACTSIM vectors must match"
  c 7 "invalid handle"
  c 8 "case 8: q = 1, 100 ps after clk"
  c 9 "case 9: q = 1, 0 ps after clk"
  c 10 "case 10: q = 1, 200 ps after clk"
fi

exit $fail
