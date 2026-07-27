#!/bin/sh
#
# The whole test suite.  Run from the repository root as `make check` or
# `tests/run.sh`.  Prints a pass/fail line per check and a summary.
#
#   tests/run.sh              the standard run, about eight minutes
#   tests/run.sh --full       adds the 256x256 operand sweep, about 20 minutes
#   tests/run.sh --functest   adds the complete Klaus Dormann suite, hours
#
set -u

cd "$(dirname "$0")/.." || exit 1

FULL=0
FUNCTEST=0
for a in "$@"; do
	case "$a" in
	--full) FULL=1 ;;
	--functest) FUNCTEST=1 ;;
	*) echo "usage: $0 [--full] [--functest]" >&2; exit 2 ;;
	esac
done

PASS=0
FAIL=0
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

ok()   { PASS=$((PASS+1)); echo "PASS  $1"; }
bad()  { FAIL=$((FAIL+1)); echo "FAIL  $1"; }
skip() { echo "SKIP  $1"; }

HAVE_FUNCTEST_BIN=0
[ -f tests/6502_functional_test.bin ] && HAVE_FUNCTEST_BIN=1

GOLDEN_TRACE=$(cat tests/golden/functest-trace-200000.md5)
GOLDEN_CBM_TRACE=$(cat tests/golden/cbmbasic-trace-33155.md5)
GOLDEN_CBM='halfcyc:33155 phi0:0 AB:FFCF D:FF RnW:1 PC:FFCF A:00 X:00 Y:0A SP:F5 P:16 IR:20'

# md5 of the architectural state of half-cycles 177..200000 of the functional
# test.  The first 176 are skipped because they run before the test program has
# set the stack pointer and the flags, so they still show whatever the
# flip-flops happened to power up as, which no two engines need agree on.
trace_md5() {
	./tests/functest tests/6502_functional_test.bin --max 200000 --trace 200000 \
		2>/dev/null | grep '^halfcyc' | tail -n +177 | md5sum | awk '{print $1}'
}

cbm_final() {
	./cbmbasic/cbmbasic --benchmark 2>&1 | grep '^halfcyc'
}

# md5 of the architectural state of cbmbasic's whole boot, from half-cycle 43,
# which is where --trace's prologue has finished putting the CPU into a known
# state.  Before that the CPU is still running its own reset sequence with
# whatever the flip-flops powered up as.
cbm_trace_md5() {
	./cbmbasic/cbmbasic --trace 33155 </dev/null 2>/dev/null |
		grep -a '^halfcyc' | tail -n +43 | md5sum | awk '{print $1}'
}

echo "=================================================================="
echo " 1. the undocumented ALU opcodes against documented NMOS behaviour"
echo "=================================================================="
if [ "$FULL" = 1 ]; then
	./tests/illegal --full --quiet > "$TMP/illegal.txt" 2>&1
else
	./tests/illegal --quiet > "$TMP/illegal.txt" 2>&1
fi
RC=$?
cat "$TMP/illegal.txt"
[ "$RC" = 0 ] && ok "operand sweep" || bad "operand sweep"

echo
echo "=================================================================="
echo " 2. the pull-up delay is not a knob that was tuned"
echo "=================================================================="
echo "    for each t_pullup: the operand sweep, cbmbasic's final state, and"
echo "    199824 half-cycles of architectural state against perfect6502"
PLATEAU_OK=1
for P in 2 3 5 10 20 50 100 200 500 1000 5000 10000; do
	R=$(TIMED6502_T_PULLUP=$P ./tests/illegal --quiet 2>&1 | tail -1 | sed 's/.*sweep: //')
	C=$(TIMED6502_T_PULLUP=$P cbm_final)
	if [ "$HAVE_FUNCTEST_BIN" = 1 ]; then
		M=$(TIMED6502_T_PULLUP=$P trace_md5)
		[ "$M" = "$GOLDEN_TRACE" ] && T=same || T="DIFFERS"
	else
		T=skipped
	fi
	[ "$C" = "$GOLDEN_CBM" ] && CS=same || CS="DIFFERS"
	printf '  t_pullup=%-5s sweep %-18s cbmbasic %-8s half-cycle state %s\n' \
	       "$P" "$R" "$CS" "$T"
	case "$R$CS$T" in
	"1600/1600 cases match documented hardware"same*) ;;
	*) PLATEAU_OK=0 ;;
	esac
	[ "$T" = "DIFFERS" ] && PLATEAU_OK=0
done
[ "$PLATEAU_OK" = 1 ] && ok "plateau, t_pullup 2..10000" || bad "plateau, t_pullup 2..10000"

echo "    the two ends of the plateau, which fail loudly rather than quietly:"
if [ "$HAVE_FUNCTEST_BIN" = 1 ]; then
	if TIMED6502_T_PULLUP=1 ./tests/functest tests/6502_functional_test.bin --max 200000 \
	       >/dev/null 2>"$TMP/osc.txt"; then :; fi
	if grep -q "did not settle" "$TMP/osc.txt"; then
		echo "      t_pullup=1      the network rings, and the detector says so"
		ok "t_pullup=1 is reported as an oscillation, not silently truncated"
	else
		bad "t_pullup=1 should trip the oscillation detector"
	fi
else
	skip "t_pullup=1 oscillation check, tests/6502_functional_test.bin is missing"
fi
TIMED6502_T_PULLUP=50000 ./cbmbasic/cbmbasic --benchmark >/dev/null 2>"$TMP/osc2.txt"
if grep -q "did not settle" "$TMP/osc2.txt"; then
	echo "      t_pullup=50000  exceeds the default settle budget, and says so"
	R=$(TIMED6502_T_PULLUP=50000 TIMED6502_MAX_SETTLE=10000000 ./tests/illegal --quiet 2>&1 |
		tail -1 | sed 's/.*sweep: //')
	C=$(TIMED6502_T_PULLUP=50000 TIMED6502_MAX_SETTLE=10000000 cbm_final)
	echo "      t_pullup=50000  with TIMED6502_MAX_SETTLE=10000000: $R"
	if [ "${R%% *}" = "1600/1600" ] && [ "$C" = "$GOLDEN_CBM" ]; then
		ok "t_pullup=50000 works once the settle budget allows it"
	else
		bad "t_pullup=50000 with a raised settle budget"
	fi
else
	bad "t_pullup=50000 should exceed the default settle budget"
fi

echo
echo "=================================================================="
echo " 3. the load dependence is what does the work"
echo "=================================================================="
echo "    a flat pull-up delay must fail at every value, the group size alone"
echo "    must already be enough"
MODEL_OK=1
for M in flat count layout; do
	for P in 1 10 1000; do
		R=$(TIMED6502_PULLUP_MODEL=$M TIMED6502_T_PULLUP=$P ./tests/illegal --quiet 2>&1 |
			tail -1 | sed 's/.*sweep: //')
		printf '  %-7s t_pullup=%-5s %s\n' "$M" "$P" "$R"
		case "$M:$R" in
		flat:1100/1600*) ;;
		count:1600/1600*) ;;
		layout:1600/1600*) ;;
		*) MODEL_OK=0 ;;
		esac
	done
done
[ "$MODEL_OK" = 1 ] && ok "flat fails, count and layout work" || bad "delay model comparison"

echo
echo "=================================================================="
echo " 4. no regression: cbmbasic"
echo "=================================================================="
./cbmbasic/cbmbasic --benchmark > "$TMP/cbm.txt" 2>&1
if grep -q "COMMODORE 64 BASIC V2" "$TMP/cbm.txt" &&
   grep -q "38911 BASIC BYTES FREE" "$TMP/cbm.txt"; then
	ok "cbmbasic boots to its banner"
else
	bad "cbmbasic banner"
	cat "$TMP/cbm.txt"
fi
if grep -q "Half-cycles: 33155" "$TMP/cbm.txt"; then
	ok "cbmbasic takes 33155 half-cycles, same as perfect6502"
else
	bad "cbmbasic half-cycle count"
	grep "Half-cycles" "$TMP/cbm.txt"
fi
if grep -qF "$GOLDEN_CBM" "$TMP/cbm.txt"; then
	ok "cbmbasic final CPU state, same as perfect6502"
else
	bad "cbmbasic final CPU state"
	grep '^halfcyc' "$TMP/cbm.txt"
fi
M=$(cbm_trace_md5)
if [ "$M" = "$GOLDEN_CBM_TRACE" ]; then
	ok "33032 half-cycles of cbmbasic's boot identical to perfect6502"
else
	bad "cbmbasic per-half-cycle state diverges from perfect6502"
	echo "  got      $M"
	echo "  expected $GOLDEN_CBM_TRACE"
fi

echo
echo "=================================================================="
echo " 5. no regression: opcode characterisation for all 256 opcodes"
echo "=================================================================="
./measure > "$TMP/measure.txt" 2>&1
if diff tests/golden/measure-perfect6502.txt "$TMP/measure.txt" > "$TMP/measure.diff" 2>&1; then
	echo "  identical to perfect6502 for all 256 opcodes"
	ok "measure characterisation"
else
	CHANGED=$(grep '^<' "$TMP/measure.diff" | sed 's/^< \(\$..\).*/\1/' | tr '\n' ' ')
	EXPECTED='$0B $2B $BB '
	echo "  differs from perfect6502 for: $CHANGED"
	echo "  expected exactly the undocumented: $EXPECTED"
	sed -n '/^[<>]/p' "$TMP/measure.diff" | sed 's/^/    /'
	if [ "$CHANGED" = "$EXPECTED" ]; then
		ok "only the 3 known undocumented opcodes characterise differently"
	else
		bad "characterisation changed for unexpected opcodes"
	fi
fi

echo
echo "=================================================================="
echo " 6. no regression: per-half-cycle architectural state"
echo "=================================================================="
if [ "$HAVE_FUNCTEST_BIN" = 1 ]; then
	M=$(trace_md5)
	if [ "$M" = "$GOLDEN_TRACE" ]; then
		ok "199824 half-cycles of PC/A/X/Y/S/P/AB/D/RW identical to perfect6502"
	else
		bad "per-half-cycle state diverges from perfect6502"
		echo "  got      $M"
		echo "  expected $GOLDEN_TRACE"
	fi
else
	skip "per-half-cycle comparison, tests/6502_functional_test.bin is missing"
fi

echo
echo "=================================================================="
echo " 7. Klaus Dormann 6502 functional test suite"
echo "=================================================================="
if [ "$HAVE_FUNCTEST_BIN" != 1 ]; then
	skip "functional test, tests/6502_functional_test.bin is missing"
elif [ "$FUNCTEST" = 1 ]; then
	if ./tests/functest tests/6502_functional_test.bin; then
		ok "Klaus Dormann functional test"
	else
		bad "Klaus Dormann functional test"
	fi
else
	./tests/functest tests/6502_functional_test.bin --max 2000000 | sed 's/^/  /'
	echo "  a partial run; pass --functest to run it to completion, which takes hours"
	skip "full functional test not requested"
fi

echo
echo "=================================================================="
printf 'total: %d passed, %d failed\n' "$PASS" "$FAIL"
[ "$FAIL" = 0 ] || exit 1
