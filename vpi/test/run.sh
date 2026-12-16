#!/bin/sh
#
# Tests of actsim as a VPI host (../vpi_*.cc).
#
#   ./run.sh [<output folder>]            (default: runs/ next to this file)
#
# 1. vtest.c, a VPI application written in C. It prints the order of events
#    within a time step (value changes, write phases, timers, removal of
#    callbacks, finish); the output must equal vtest.expect.
# 2. If Python has cocotb: cocotb tests, run through ../cocotb.
#      test_samp.py   plain bool and int signals (samp.act)
#      test_rinit.py  reset of a design with its own clk and rst (rinit.act);
#                     run a second time without the reset command, where
#                     both tests must fail
#      test_chan.py   channel ports shown as valid/ready pins (chan.act),
#                     also with a port depth of 1 and with random delays
#      test_mix.py    a design with its own clock next to channel ports,
#                     active-low reset made by actsim (mix.act)
#      test_wire.py   channel ports that the design implements in circuits:
#                     a design in production rules (wire.act with its
#                     reset, also with a port depth of 1), the same gates
#                     as the refinement of a CHP process, the form that
#                     synthesis writes (wire_ref.act), and the design
#                     without the reset of its circuits, where all tests
#                     but one must fail
#
# The simulator is $ACTSIM if set, else the one built in ../.., else the
# installed one. bench.act is not a test: it is a workload for timing actsim
# with VPI not loaded (step 40000000 on `test' and on `osc').

HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:-$HERE/runs}
mkdir -p "$OUT" || exit 1
OUT=$(cd "$OUT" && pwd)

ARCH=`$ACT_HOME/scripts/getarch`
OS=`$ACT_HOME/scripts/getos`
EXT=${ARCH}_${OS}
if [ -n "$ACTSIM" ]; then
  ACTTOOL=$ACTSIM
elif [ -f "$HERE/../../actsim.$EXT" ]; then
  ACTTOOL=$HERE/../../actsim.$EXT
else
  ACTTOOL=$ACT_HOME/bin/actsim
fi
echo "testing $ACTTOOL"

LIMIT=
if command -v timeout >/dev/null 2>&1; then
  LIMIT="timeout 600"
fi

fail=0

#
# 1. C application
#
${CC:-cc} -shared -fPIC -I"$HERE/.." "$HERE/vtest.c" -o "$OUT/vtest.so" || exit 1
( cd "$OUT" &&
  { echo vpi_run | $LIMIT "$ACTTOOL" -l "$OUT/vtest.so" -cnf="$HERE/z.conf" "$HERE/samp.act" samp
    echo vpi_run | VTEST_HIER=1 $LIMIT "$ACTTOOL" -l "$OUT/vtest.so" "$HERE/hier2.act" top
  } ) > "$OUT/vtest.out" 2>&1
if cmp -s "$HERE/vtest.expect" "$OUT/vtest.out"; then
  echo "  vtest                ok"
else
  echo "  vtest                ** FAILED: diff $HERE/vtest.expect $OUT/vtest.out"
  fail=1
fi

#
# 2. cocotb
#
PY=${PYTHON:-python3}
if ! $PY -c 'import cocotb' >/dev/null 2>&1; then
  echo "  (no cocotb for $PY: the cocotb tests are skipped)"
  exit $fail
fi

# ct <name> <test module> <expected totals> <launcher options...>
ct()
{
  name=$1
  mod=$2
  want=$3
  shift 3
  mkdir -p "$OUT/$name"
  ( cd "$OUT/$name" &&
    PYTHONPATH="$HERE/../cocotb:$HERE${PYTHONPATH:+:$PYTHONPATH}" \
    COCOTB_TEST_MODULES=$mod COCOTB_RESULTS_FILE="$OUT/$name/results.xml" \
    $LIMIT $PY -m cocotb_actsim.launch --actsim "$ACTTOOL" "$@" ) > "$OUT/$name.out" 2>&1
  got=`grep -o 'TESTS=[0-9]* PASS=[0-9]* FAIL=[0-9]*' "$OUT/$name.out" | tail -1`
  if [ "$got" = "$want" ]; then
    printf '  %-20s ok (%s)\n' "$name" "$got"
  else
    printf '  %-20s ** FAILED: %s, expected %s: see %s\n' "$name" "${got:-no result}" "$want" "$OUT/$name.out"
    fail=1
  fi
}

ct samp test_samp "TESTS=6 PASS=6 FAIL=0" \
   --top samp --source "$HERE/samp.act" --conf "$HERE/z.conf"

ct rinit test_rinit "TESTS=2 PASS=2 FAIL=0" \
   --top rinit --source "$HERE/rinit.act" --prelude 'set clk 0; set rst 0' --reset rst
ct rinit_noreset test_rinit "TESTS=2 PASS=0 FAIL=2" \
   --top rinit --source "$HERE/rinit.act" --prelude 'set clk 0; set rst 0'

ct chan test_chan "TESTS=13 PASS=13 FAIL=0" \
   --dut chantest --source "$HERE/chan.act" --clock clk --reset rst
CHAN_DEPTH=1 ct chan_depth1 test_chan "TESTS=13 PASS=13 FAIL=0" \
   --dut chantest --source "$HERE/chan.act" --clock clk --reset rst --chan-depth 1
ct chan_random test_chan "TESTS=13 PASS=13 FAIL=0" \
   --dut chantest --source "$HERE/chan.act" --clock clk --reset rst --random --seed 1

ct mix test_mix "TESTS=1 PASS=1 FAIL=0" \
   --dut mix --source "$HERE/mix.act" --clock clk --reset rst_n=0 --prelude 'set clk 0'

ct wire test_wire "TESTS=5 PASS=5 FAIL=0" \
   --dut wfifo --source "$HERE/wire_reset.act" --clock clk --reset rst
CHAN_DEPTH=1 ct wire_depth1 test_wire "TESTS=5 PASS=5 FAIL=0" \
   --dut wfifo --source "$HERE/wire_reset.act" --clock clk --reset rst --chan-depth 1
ct wire_ref test_wire "TESTS=5 PASS=5 FAIL=0" \
   --dut pipe_impl --source "$HERE/wire_ref.act" --clock clk --reset rst --sim-arg=-ref=1
ct wire_random test_wire "TESTS=5 PASS=5 FAIL=0" \
   --dut wfifo --source "$HERE/wire_reset.act" --clock clk --reset rst --random --seed 1
ct wire_noreset test_wire "TESTS=5 PASS=1 FAIL=4" \
   --dut wfifo --source "$HERE/wire.act" --clock clk --reset rst

exit $fail
