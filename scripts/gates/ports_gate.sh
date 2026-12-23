#!/usr/bin/env bash
# ports_gate.sh — the ported suites (local/research/suites/ports: about 1,450 programs ported from the
# Rust, Miri, SPARK, ACSL, Austral, Hylo and Swift test suites, and growing) compiled with this tree's
# compiler and compared with a recorded baseline.
#
# WHY (2026-12-22): ok2 landed green on every gate and still refused 25 correct programs: an unsafe
# `n as mov *i32` adoption (E100, "the ownership check cannot follow this function here"), which no
# file in tests/ or std/ uses and the ports do. A run over the ports found it only after the landing. The ports are the largest body of programs written by
# someone else's rules, with a verdict from the original language for each.
#
#   bash scripts/gates/ports_gate.sh                   compile every port, compare with the baseline
#   bash scripts/gates/ports_gate.sh --record OUT      compile every port, write the records to OUT
#   bash scripts/gates/ports_gate.sh --compare RESULTS compare a records file with the baseline
#   bash scripts/gates/ports_gate.sh --accept RESULTS  make RESULTS the baseline, if it has no failure
#
# Run from the tree root, with ./lain built. A port compiles from the tree root by a relative path (an
# absolute one makes lain change directory), under 4 GB and a 120 s limit; an accepted port then runs
# on the interpreter (`--interpret`). Its RECORD is: path (under the ports directory), verdict, the
# first diagnostic code, the interpreter's exit, and the first diagnostic line (shown, not compared):
#   ACC  accepted (code -)                   REF  refused with an [E###] code
#   CRASH  an internal error, a signal, or a refusal without a code (code internal, sigN or rcN)
#   TMO  the 120 s limit (compiling, or in the interpreter's exit: TMO)
#
# The verdict that matters is the ORIGINAL language's, per file, from ports_expect.tsv
# (path, must = accept | refuse | none). Without that file every port counts as `accept`. FAIL (exit 1):
#   - a port the original accepts, accepted in the baseline, now refused;
#   - an accepted port whose interpreter exit changed (unless the original refuses it: a UB program);
#   - a port the original refuses, refused in the baseline (or crashing), now accepted: a new hole, or
#     a wrong expectation;
#   - a crash or a timeout the baseline does not have.
# IMPROVED: a port the original refuses (a hole) now refused; a port the original accepts now accepted;
# a crash gone. INFO: a code changed between two refusals, a new or removed port, changes on `none`
# ports. --accept takes a results file into the baseline only if it has no FAIL, so the baseline
# moves at a landing and never past a regression.
#
# env: PORTS_ROOT (the checkout holding local/; default .), PORTS_DIR, PORTS_EXPECT, PORTS_BASELINE
# (defaults under PORTS_ROOT/local, below), LAIN_GATE_JOBS (default 4), PORTS_OUT (the run's
# directory; default a new one under ${TMPDIR:-/tmp}, printed).
set -u
export LC_ALL=C
ROOT="${PORTS_ROOT:-.}"
PD="${PORTS_DIR:-$ROOT/local/research/suites/ports}"
EXPECT="${PORTS_EXPECT:-$ROOT/local/research/suites/ports_expect.tsv}"
BASE="${PORTS_BASELINE:-$ROOT/local/internal/validation/ports_gate/baseline.tsv}"
J="${LAIN_GATE_JOBS:-4}"

compare() {   # compare BASELINE RESULTS -> prints the classes, exit 1 on a FAIL
  python3 -I - "$1" "$2" "$EXPECT" <<'PY'
import os, sys
base_p, cur_p, exp_p = sys.argv[1:4]
def load(p):
    rows = {}
    for i, l in enumerate(open(p)):
        f = l.rstrip("\n").split("\t")
        if i == 0 and f[0] == "path": continue
        f += [""] * (5 - len(f))
        rows[f[0]] = f
    return rows
b, c = load(base_p), load(cur_p)
must, note = {}, ""
if os.path.exists(exp_p):
    for l in open(exp_p):
        f = l.rstrip("\n").split("\t")
        if len(f) >= 2 and f[0] != "path": must[f[0]] = f[1]
    nomiss = sum(1 for k in c if k not in must)
    if nomiss: note = "%d ports without an expectation count as `accept`" % nomiss
else:
    note = "no %s: every port counts as `accept`" % exp_p
out = {"FAIL": [], "IMPROVED": [], "INFO": []}
known = 0
BAD = ("CRASH", "TMO")
def rec(r): return "%s %s%s" % (r[1], r[2], (" exit " + r[3]) if r[1] == "ACC" else "")
for k in sorted(set(b) | set(c)):
    m = must.get(k, "accept")
    if k not in c: out["INFO"].append(("port removed", k, rec(b[k]), "-")); continue
    cr = c[k]
    if k not in b: out["INFO"].append(("new port", k, "-", rec(cr))); continue
    br = b[k]; bv, cv = br[1], cr[1]
    def put(cls, why): out[cls].append((why, k, rec(br), rec(cr) + ("  | " + cr[4] if cr[4] else "")))
    if cv in BAD:
        if bv == cv and br[2] == cr[2]: known += 1
        else: put("FAIL", "a crash or timeout the baseline does not have")
    elif cv == "ACC":
        if bv == "ACC":
            if br[3] != cr[3]:
                put("INFO" if m == "refuse" else "FAIL",
                    "exit changed" + (" (the original refuses it)" if m == "refuse" else ""))
        elif m == "refuse": put("FAIL", "now accepted, the original refuses it: a new hole, or a wrong expectation")
        elif m == "accept": put("IMPROVED", "now accepted" + (" (was a crash)" if bv in BAD else ""))
        else: put("INFO", "now accepted (no claim)")
    else:   # REF
        if bv == "ACC":
            if m == "accept": put("FAIL", "now refused, the original accepts it")
            elif m == "refuse": put("IMPROVED", "a hole port now refused")
            else: put("INFO", "now refused (no claim)")
        elif bv in BAD: put("IMPROVED", "refused, was a crash")
        elif br[2] != cr[2]: put("INFO", "code changed")
for cls in ("FAIL", "IMPROVED", "INFO"):
    for why, k, was, now in out[cls]:
        print("%s\t%s\t%s\twas %s\tnow %s" % (cls, why, k, was, now))
if note: print("note: " + note)
print("ports_gate: %d ports, %d FAIL, %d improved, %d info, %d known crashes/timeouts (baseline %s)"
      % (len(c), len(out["FAIL"]), len(out["IMPROVED"]), len(out["INFO"]), known, base_p))
sys.exit(1 if out["FAIL"] else 0)
PY
}

case "${1:-}" in
  --compare) [ -f "${2:-}" ] && [ -f "$BASE" ] || { echo "ports_gate: --compare RESULTS, with a baseline at $BASE"; exit 2; }
             compare "$BASE" "$2"; exit $? ;;
  --accept)  [ -f "${2:-}" ] || { echo "ports_gate: --accept RESULTS"; exit 2; }
             if [ -f "$BASE" ]; then compare "$BASE" "$2" > /dev/null || { echo "ports_gate: $2 has a FAIL against $BASE: not taken (--compare shows it)"; exit 1; }; fi
             mkdir -p "$(dirname "$BASE")" && cp "$2" "$BASE.tmp.$$" && mv "$BASE.tmp.$$" "$BASE" && echo "ports_gate: baseline $BASE <- $2"; exit $? ;;
esac

[ -x ./lain ] && [ -d src ] || { echo "ports_gate: run from the tree root with ./lain built"; exit 2; }
[ -d "$PD" ] || { echo "ports_gate: no ports at $PD (set PORTS_ROOT or PORTS_DIR): NOT RUN"; exit 2; }
if [ "${1:-}" != --record ] && [ ! -f "$BASE" ]; then echo "ports_gate: no baseline at $BASE (make one with --record): NOT RUN"; exit 2; fi
OUTD="${PORTS_OUT:-$(mktemp -d "${TMPDIR:-/tmp}/ports_gate.XXXXXX")}"; mkdir -p "$OUTD/r" "$OUTD/c"
RES="${2:-$OUTD/results.tsv}"; [ "${1:-}" = --record ] || RES="$OUTD/results.tsv"
export PD OUTD

one() {   # one "N<TAB>FILE": write the record to $OUTD/r/N
  local n f key rel out rc code v ir msg
  IFS=$'\t' read -r n f <<< "$1"
  key="${f#"$PD"/}"; rel=$(realpath --relative-to=. "$f")
  out=$(timeout -s KILL 120 prlimit --as=4000000000 ./lain "$rel" -o "$OUTD/c/$n.c" 2>&1); rc=$?
  code=$(printf '%s\n' "$out" | grep -m1 -oE '\[E[0-9]+\]' | tr -d '[]')
  msg=$(printf '%s\n' "$out" | grep -m1 -E '\[E[0-9]+\]|internal error' | tr -s '\t ' '  ' | cut -c1-160)
  ir=-
  if printf '%s\n' "$out" | grep -q 'internal error'; then v=CRASH; code=internal
  elif [ $rc -eq 137 ]; then v=TMO; code=-
  elif [ $rc -ge 128 ]; then v=CRASH; code=sig$((rc - 128))
  elif [ $rc -ne 0 ]; then if [ -n "$code" ]; then v=REF; else v=CRASH; code=rc$rc; fi
  elif [ ! -s "$OUTD/c/$n.c" ]; then v=CRASH; code=no-c
  else
    v=ACC; code=-
    timeout -s KILL 120 prlimit --as=4000000000 ./lain "$rel" --interpret > /dev/null 2> "$OUTD/c/$n.err"; ir=$?
    if grep -q 'internal error' "$OUTD/c/$n.err"; then v=CRASH; code=internal-interp
    elif [ $ir -eq 137 ]; then ir=TMO; fi
  fi
  rm -f "$OUTD/c/$n.c" "$OUTD/c/$n.err"
  printf '%s\t%s\t%s\t%s\t%s\n' "$key" "$v" "${code:--}" "$ir" "$msg" > "$OUTD/r/$n"
}
export -f one

t0=$(date +%s)
find "$PD" -name '*.ln' -type f | sort | awk '{ printf "%d\t%s\n", NR, $0 }' > "$OUTD/files.txt"
n=$(wc -l < "$OUTD/files.txt")
xargs -P "$J" -d '\n' -n 1 bash -c 'one "$1"' _ < "$OUTD/files.txt"
{ printf 'path\tverdict\tcode\tinterp\tfirst diagnostic\n'; cat "$OUTD"/r/* | sort; } > "$RES"
got=$(( $(wc -l < "$RES") - 1 ))
echo "ports_gate: $got of $n ports compiled in $(( $(date +%s) - t0 )) s with $J jobs: $(awk -F'\t' 'NR > 1 {print $2}' "$RES" | sort | uniq -c | tr -s ' ' | tr '\n' ' ')-> $RES"
[ "$got" -eq "$n" ] || { echo "ports_gate: $((n - got)) records missing: NOT COMPLETE"; exit 2; }
[ "${1:-}" = --record ] && exit 0
compare "$BASE" "$RES"; rc=$?
[ $rc -eq 0 ] && echo "ports_gate: OK. After the landing: bash scripts/gates/ports_gate.sh --accept $RES"
exit $rc
