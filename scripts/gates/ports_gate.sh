#!/usr/bin/env bash
# ports_gate.sh — the ported suites (local/research/suites/ports: about 1,450 programs ported from the
# Rust, Miri, SPARK, ACSL, Austral, Hylo and Swift test suites, and growing) compiled with this tree's
# compiler and compared with a recorded baseline.
#
# WHY (2026-12-22): ok2 landed green on every gate and still refused 25 correct programs: an unsafe
# `n as mov *i32` adoption (E100, "the ownership check cannot follow this function here"), which no
# file in tests/ or std/ uses and the ports do. A run over the ports found it only after the landing.
# The ports are the largest body of programs written by someone else's rules, with a verdict from the
# original language for each.
#
#   bash scripts/gates/ports_gate.sh                   compile every port, compare with the baseline
#   bash scripts/gates/ports_gate.sh --record OUT      compile every port, write the records to OUT
#   bash scripts/gates/ports_gate.sh --compare RESULTS compare a records file with the baseline
#   bash scripts/gates/ports_gate.sh --accept RESULTS  make RESULTS the baseline, if it has no failure
#   bash scripts/gates/ports_gate.sh --accept RESULTS --because "WHY"
#                                       make it the baseline although it has failures (each one
#                                       explained in WHY); logged with them in accept_log.txt
#
# Run from the tree root, with ./lain built. The run copies the ports into its own directory (a
# snapshot: the ports are edited as they are studied) and points every `std` link in the copy at
# THIS tree's std/. Each port compiles from its MODULE ROOT by a path that does not climb, so its
# imports resolve there (USAGE: a path that climbs makes lain change to the file's folder instead).
# The root is the nearest folder, from the port's own upward, where its first import (other than std
# if it has another) exists: vx/fe/rsvx/xm1.ln imports rsvx.wide, so it compiles from vx/fe. Limits:
# 4 GB and 120 s; an accepted port then runs on the interpreter (`--interpret`), the same way. Its RECORD is: path (under the ports directory), verdict, the
# first diagnostic code, the interpreter's exit, the first diagnostic line (shown, not compared), and
# the first 16 hex digits of the port's sha256 (a port whose source changed is reported as EDITED, not
# compared: the ports are edited as they are studied, and an edit is not the compiler's doing; the
# modules a port imports are not hashed):
#   ACC  accepted (code -)                   REF  refused with an [E###] code
#   CRASH  an internal error, a signal, or a refusal without a code (code internal, sigN or rcN)
#   TMO  the 120 s limit (compiling, or in the interpreter's exit: TMO)
#
# The verdict that matters is the ORIGINAL language's, per file, from ports_expect.tsv: path, must,
# and an optional exit (the value `main` returns where the original states one). `must` is
#   accept  a correct program: Lain must accept it, and its run must end normally (with `exit`, if set)
#   refuse  the original refuses it, statically or as a run-time error: a refusal is right
#   ub      undefined behaviour that sits in Lain `unsafe` code (a Miri detection): Lain accepts it by
#           design, and the interpreter must stop it: exit 96 (undefined behaviour inside `unsafe`) or
#           99 (a failed proof or a violated trusted assumption); a refusal is also right
#   none    no claim (a fragment, a module, a rule the original does not share)
# Without the file every port counts as `accept`. The interpreter's 97 (step budget) and 98 (not
# modelled) are UNDECIDED: no verdict on the run either way. FAIL (exit 1):
#   - an `accept` port accepted in the baseline and now refused;
#   - an accepted port whose exit changed, unless its must is `refuse`: on an `accept` port with an
#     `exit`, a change TO that exit is IMPROVED; a change to 97 or 98 fails only where the baseline's
#     run was right (a run that was wrong is no worse undecided: INFO);
#   - an `accept` port newly accepted whose run stops (96, 99) or ends with another value than `exit`;
#   - a `ub` port accepted whose run ends normally: the interpreter missed the undefined behaviour;
#   - a `refuse` port refused in the baseline (or crashing) and now accepted: a new hole, or a wrong
#     expectation;
#   - a crash or a timeout the baseline does not have.
# IMPROVED: a `refuse` port now refused; an `accept` port now accepted and right; an exit now the
# original's; the interpreter now catching a `ub` port's undefined behaviour, or a `ub` port whose run
# missed it now refused; a crash gone. INFO: a
# code changed between two refusals, a new or removed port, undecided runs, changes on `none` ports.
# EDITED: a port whose source changed since the baseline (its verdict is shown; only a new crash
# fails). KNOWN (printed, not failed): accepted ports whose run is wrong in the baseline too, with the
# same exit; on a `ub` port, any two runs that miss the undefined behaviour (their exit is arbitrary,
# so a new value is the same miss). --accept takes a
# results file into the baseline only if it has no FAIL, so the baseline moves at a landing and never
# past a regression; --because takes it anyway and logs the failures with the reason.
#
# env: PORTS_ROOT (the checkout holding local/; default .), PORTS_DIR, PORTS_EXPECT, PORTS_BASELINE
# (defaults under PORTS_ROOT/local, below), LAIN_GATE_JOBS (default 4), PORTS_OUT (the run's
# directory; default a new one under ${TMPDIR:-/tmp}, printed), PORTS_ONLY (a file of paths under
# the ports directory: run those only, e.g. a probe's failing ports; the comparison then covers them),
# PORTS_CPU (default 600: the CPU seconds of one compile, and of one interpreter run).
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
        f += [""] * (6 - len(f))
        rows[f[0]] = f
    return rows
b, c = load(base_p), load(cur_p)
must, want, note = {}, {}, ""
if os.path.exists(exp_p):
    for l in open(exp_p):
        f = l.rstrip("\n").split("\t")
        if len(f) >= 2 and f[0] != "path":
            must[f[0]] = f[1]
            if len(f) >= 3 and f[2].strip(): want[f[0]] = f[2].strip()
    nomiss = sum(1 for k in c if k not in must)
    if nomiss: note = "%d ports without an expectation count as `accept`" % nomiss
else:
    note = "no %s: every port counts as `accept`" % exp_p
CAUGHT, UNDECIDED, BAD = ("96", "99"), ("97", "98", "TMO"), ("CRASH", "TMO")
def run_ok(k, m, x):   # an accepted port's run: "ok", "undecided", or why it is wrong
    if x in UNDECIDED: return "undecided"
    if m == "ub": return "ok" if x in CAUGHT else "the interpreter missed the undefined behaviour (exit %s)" % x
    if m == "accept":
        if x in CAUGHT: return "the run stops (exit %s)" % x
        if k in want and x != want[k]: return "exit %s, the original's is %s" % (x, want[k])
    return "ok"
out = {"FAIL": [], "IMPROVED": [], "INFO": [], "EDITED": [], "KNOWN": []}
known = 0
def rec(r): return "%s %s%s" % (r[1], r[2], (" exit " + r[3]) if r[1] == "ACC" else "")
for k in sorted(set(b) | set(c)):
    m = must.get(k, "accept")
    if k not in c: out["INFO"].append(("port removed", k, rec(b[k]), "-")); continue
    cr = c[k]
    if k not in b:   # no baseline: say whether its first verdict is what the original's implies
        r = run_ok(k, m, cr[3]) if cr[1] == "ACC" else ("refused, the original accepts it" if m == "accept" and cr[1] == "REF"
            else "a crash or timeout" if cr[1] in BAD else "ok")
        out["INFO"].append(("new port" + ("" if r in ("ok", "undecided") else "; now: " + r), k, "-", rec(cr))); continue
    br = b[k]; bv, cv = br[1], cr[1]
    def put(cls, why): out[cls].append((why, k, rec(br), rec(cr) + ("  | " + cr[4] if cr[4] else "")))
    if cv in BAD:
        if bv == cv and br[2] == cr[2]: known += 1
        else: put("FAIL", "a crash or timeout the baseline does not have")
    elif br[5] and cr[5] and br[5] != cr[5]:   # the port's source changed: no baseline for it
        r = run_ok(k, m, cr[3]) if cv == "ACC" else ("refused, the original accepts it" if m == "accept" else "ok")
        put("EDITED", "the port's source changed" + ("" if r in ("ok", "undecided") else "; now: " + r))
    elif cv == "ACC":
        now = run_ok(k, m, cr[3])
        if bv == "ACC":
            was = run_ok(k, m, br[3])
            if br[3] == cr[3]:
                if now not in ("ok", "undecided"): put("KNOWN", now)
            elif m == "refuse": put("INFO", "exit changed (the original refuses it)")
            elif m == "none": put("FAIL", "exit changed")
            # undecided is a loss only where the run was right: a wrong run (a missed undefined
            # behaviour, an exit the original does not give) that becomes undecided is no worse
            elif now == "undecided": put("FAIL" if was == "ok" else "INFO", "the interpreter no longer decides the run (exit %s)" % cr[3] + ("" if was in ("ok", "undecided") else "; it was wrong: " + was))
            elif now == "ok" and (m == "ub" or k in want): put("IMPROVED" if was != "ok" else "INFO", "the run is now right (exit %s)" % cr[3])
            elif now == "ok": put("FAIL", "exit changed")
            # a run that misses undefined behaviour ends with an arbitrary value: missed twice, it is
            # the same known miss, whatever the exit (an accepted program's wrong exit is not arbitrary)
            elif m == "ub" and was not in ("ok", "undecided"): put("KNOWN", now + " (the baseline's run missed it too, exit %s)" % br[3])
            else: put("FAIL", now + ("" if was == "ok" else ", and it changed"))
        elif m == "refuse": put("FAIL", "now accepted, the original refuses it: a new hole, or a wrong expectation")
        elif m in ("accept", "ub"):
            if now == "ok": put("IMPROVED" if m == "accept" else "INFO", ("now accepted" if m == "accept" else "accepted, and the interpreter stops the undefined behaviour (exit %s)" % cr[3]) + (" (was a crash)" if bv in BAD else ""))
            elif now == "undecided": put("INFO", "now accepted, the interpreter cannot decide the run (exit %s)" % cr[3])
            else: put("FAIL", "now accepted, but " + now)
        else: put("INFO", "now accepted (no claim)")
    else:   # REF
        if bv == "ACC":
            if m == "accept": put("FAIL", "now refused, the original accepts it")
            elif m == "refuse": put("IMPROVED", "a hole port now refused")
            elif m == "ub":   # accepted by design, but a refusal is not wrong: a wrong run gone is a gain
                was = run_ok(k, m, br[3])
                put("IMPROVED" if was not in ("ok", "undecided") else "INFO", "now refused (undefined behaviour in `unsafe`: accepted by design, a refusal is not wrong)" + ("" if was in ("ok", "undecided") else "; the run was wrong: " + was))
            else: put("INFO", "now refused (no claim)")
        elif bv in BAD: put("IMPROVED", "refused, was a crash")
        elif br[2] != cr[2]: put("INFO", "code changed")
for cls in ("FAIL", "IMPROVED", "INFO", "EDITED", "KNOWN"):
    for why, k, was, now in out[cls]:
        print("%s\t%s\t%s\twas %s\tnow %s" % (cls, why, k, was, now))
if note: print("note: " + note)
print("ports_gate: %d ports, %d FAIL, %d improved, %d info, %d edited, %d known wrong runs, %d known crashes/timeouts (baseline %s)"
      % (len(c), len(out["FAIL"]), len(out["IMPROVED"]), len(out["INFO"]), len(out["EDITED"]), len(out["KNOWN"]), known, base_p))
sys.exit(1 if out["FAIL"] else 0)
PY
}

case "${1:-}" in
  --compare) [ -f "${2:-}" ] && [ -f "$BASE" ] || { echo "ports_gate: --compare RESULTS, with a baseline at $BASE"; exit 2; }
             compare "$BASE" "$2"; exit $? ;;
  --accept)  RES="${2:-}"; why=""
             [ "${3:-}" = --because ] && { why="${4:-}"; [ -n "$why" ] || { echo "ports_gate: --because needs the reason"; exit 2; }; }
             [ -f "$RES" ] || { echo "ports_gate: --accept RESULTS [--because WHY]"; exit 2; }
             LOG="$(dirname "$BASE")/accept_log.txt"; mkdir -p "$(dirname "$BASE")"
             fails=""
             if [ -f "$BASE" ]; then
               fails=$(compare "$BASE" "$RES" | grep '^FAIL')
               if [ -n "$fails" ] && [ -z "$why" ]; then echo "ports_gate: $RES has $(printf '%s\n' "$fails" | wc -l) FAIL against $BASE: not taken (--compare shows them; --because WHY takes them, logged)"; exit 1; fi
             fi
             cp "$RES" "$BASE.tmp.$$" && mv "$BASE.tmp.$$" "$BASE" || exit 2
             { printf '%s\taccepted %s%s\n' "$(date '+%F %T')" "$RES" "${why:+ despite $(printf '%s\n' "$fails" | grep -c .) FAIL, because: $why}"
               [ -n "$why" ] && printf '%s\n' "$fails" | sed 's/^/\t/'; } >> "$LOG"
             echo "ports_gate: baseline $BASE <- $RES${why:+ (failures taken, logged in $LOG)}"; exit 0 ;;
esac

[ -x ./lain ] && [ -d src ] || { echo "ports_gate: run from the tree root with ./lain built"; exit 2; }
[ -d "$PD" ] || { echo "ports_gate: no ports at $PD (set PORTS_ROOT or PORTS_DIR): NOT RUN"; exit 2; }
if [ "${1:-}" != --record ] && [ ! -f "$BASE" ]; then echo "ports_gate: no baseline at $BASE (make one with --record): NOT RUN"; exit 2; fi
OUTD="${PORTS_OUT:-$(mktemp -d "${TMPDIR:-/tmp}/ports_gate.XXXXXX")}"; mkdir -p "$OUTD/r" "$OUTD/c"
RES="${2:-$OUTD/results.tsv}"; [ "${1:-}" = --record ] || RES="$OUTD/results.tsv"
SNAP="$OUTD/ports"; rm -rf "$SNAP"; cp -a "$PD" "$SNAP" || { echo "ports_gate: cannot copy $PD"; exit 2; }
find "$SNAP" -type l -name std | while read -r l; do ln -sfn "$PWD/std" "$l"; done
nb=$(find "$SNAP" -xtype l | wc -l); [ "$nb" -eq 0 ] || echo "ports_gate: $nb broken links in the ports (find $SNAP -xtype l)"
LAINX="$PWD/lain"
CPU="${PORTS_CPU:-600}"
export SNAP OUTD LAINX CPU

# CPU seconds, not wall seconds, with a wall backstop at five times them (see judge_gate.sh's lim): a
# port of 27 CPU seconds took 112 s of wall time beside other jobs, and read as a timeout. The limit
# is far above what any port needs, because load inflates CPU time too: pk22_keccak_locals ends
# within 120 s alone and took 280 CPU seconds beside other jobs. Past the CPU limit the program dies
# by SIGXCPU (rc 152) or SIGKILL (137), past the backstop by SIGKILL.
lim() { local n="$1"; shift; timeout -s KILL $((n * 5)) prlimit --cpu="$n" --as=4000000000 "$@"; }
export -f lim

one() {   # one "N<TAB>FILE": write the record to $OUTD/r/N
  local n f key rel out rc code v ir msg sha
  IFS=$'\t' read -r n f <<< "$1"
  key="${f#"$SNAP"/}"; sha=$(sha256sum < "$f" | cut -c1-16)
  local dir m; dir=$(dirname "$f")
  m=$(grep -oE '^[[:space:]]*import[[:space:]]+[A-Za-z0-9_.]+' "$f" | awk '{print $2}' | sed 's/\.$//; s|\.|/|g' \
      | awk '!/^std\// {print; f = 1; exit} {s = s ? s : $0} END {if (!f && s) print s}')
  if [ -n "$m" ]; then
    local d="$dir"
    while :; do
      [ -f "$d/$m.ln" ] && { dir="$d"; break; }
      [ "$d" = "$SNAP" ] && break; d=$(dirname "$d")
    done
  fi
  local base="${f#"$dir"/}"
  out=$(cd "$dir" && lim "$CPU" "$LAINX" "$base" -o "$OUTD/c/$n.c" 2>&1); rc=$?
  code=$(printf '%s\n' "$out" | grep -m1 -oE '\[E[0-9]+\]' | tr -d '[]')
  msg=$(printf '%s\n' "$out" | grep -m1 -E '\[E[0-9]+\]|internal error' | tr -s '\t ' '  ' | cut -c1-160)
  ir=-
  if printf '%s\n' "$out" | grep -q 'internal error'; then v=CRASH; code=internal
  elif [ $rc -eq 137 ] || [ $rc -eq 152 ]; then v=TMO; code=-
  elif [ $rc -ge 128 ]; then v=CRASH; code=sig$((rc - 128))
  elif [ $rc -ne 0 ]; then if [ -n "$code" ]; then v=REF; else v=CRASH; code=rc$rc; fi
  elif [ ! -s "$OUTD/c/$n.c" ]; then v=CRASH; code=no-c
  else
    v=ACC; code=-
    ( cd "$dir" && lim "$CPU" "$LAINX" "$base" --interpret ) > /dev/null 2> "$OUTD/c/$n.err"; ir=$?
    if grep -q 'internal error' "$OUTD/c/$n.err"; then v=CRASH; code=internal-interp
    elif [ $ir -eq 137 ] || [ $ir -eq 152 ]; then ir=TMO; fi
  fi
  rm -f "$OUTD/c/$n.c" "$OUTD/c/$n.err"
  printf '%s\t%s\t%s\t%s\t%s\t%s\n' "$key" "$v" "${code:--}" "$ir" "$msg" "$sha" > "$OUTD/r/$n"
}
export -f one

t0=$(date +%s)
find "$SNAP" -name '*.ln' -type f | sort \
  | if [ -n "${PORTS_ONLY:-}" ]; then grep -Fxf <(sed "s|^|$SNAP/|" "$PORTS_ONLY"); else cat; fi \
  | awk '{ printf "%d\t%s\n", NR, $0 }' > "$OUTD/files.txt"
n=$(wc -l < "$OUTD/files.txt")
xargs -P "$J" -d '\n' -n 1 bash -c 'one "$1"' _ < "$OUTD/files.txt"
{ printf 'path\tverdict\tcode\tinterp\tfirst diagnostic\tsha256\n'; cat "$OUTD"/r/* | sort; } > "$RES"
got=$(( $(wc -l < "$RES") - 1 ))
echo "ports_gate: $got of $n ports compiled in $(( $(date +%s) - t0 )) s with $J jobs: $(awk -F'\t' 'NR > 1 {print $2}' "$RES" | sort | uniq -c | tr -s ' ' | tr '\n' ' ')-> $RES"
[ "$got" -eq "$n" ] || { echo "ports_gate: $((n - got)) records missing: NOT COMPLETE"; exit 2; }
[ "${1:-}" = --record ] && exit 0
CB="$BASE"
if [ -n "${PORTS_ONLY:-}" ]; then   # compare the listed ports only
  CB="$OUTD/baseline_only.tsv"; awk -F'\t' 'NR == FNR { want[$1] = 1; next } FNR == 1 || ($1 in want)' "$PORTS_ONLY" "$BASE" > "$CB"
fi
compare "$CB" "$RES"; rc=$?
[ $rc -eq 0 ] && echo "ports_gate: OK. After the landing: bash scripts/gates/ports_gate.sh --accept $RES"
exit $rc
