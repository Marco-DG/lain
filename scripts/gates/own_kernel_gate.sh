#!/usr/bin/env bash
# own_kernel_gate.sh — the ownership kernel (src/judge/own_kernel.h) agrees with linearity.h on the
# whole corpus, except where own_kernel_exceptions.txt names the disagreement and says why (ok1).
#
# The kernel ENFORCES its linearity rules beside linearity.h (ok2): a program either refuses is
# refused. Its co-argument rule runs in shadow only. Four checks:
#   1. CORPUS. Every .ln under tests/, std/, bench/, handwritten/ and lain-website/showcase/ through
#      src/tools/own_kernel_driver.c, which lowers the file and runs analysis/own_shadow.h as the
#      compiler's flag does, without the proof search. Every `kernel-only`, `analysis-only` or
#      `incomplete` line must match an exception (file, class, function); an exception that matches
#      no line fails too, so a fixed disagreement leaves the list in the commit that fixes it. A
#      `kernel-only` refusal by any rule but R-COARG (the one not enforced), or an `incomplete`
#      line (refused as past a limit, E100), in any file but a `_fail` test fails whatever the
#      exceptions say: the compiler would refuse a correct program. In a `_fail` test, a refusal
#      whose code is the test's `// EXPECT:` code needs no exception: it is the refusal the test
#      pins (run_tests.sh checks the compiler prints it). A driver that crashes fails.
#      Fewer than 3,000 function verdicts fails: a run that read nothing cannot pass.
#   2. PROBES. own_kernel_probes/*.ln are programs the kernel must decide a given way whatever
#      linearity.h says (`// KERNEL: <fn> refuses <RULE>` or `// KERNEL: <fn> accepts`): the rs1
#      holes linearity.h accepts, dr1, and correct programs it refuses.
#   3. WITNESSES. On tests/ownership and tests/borrow, every one-step weakening of an accepted
#      function's witness (a state's bit cleared, a reference's provenance narrowed; up to 200 per
#      function) must be refused: the least witness has nothing to spare, and a kernel that accepts
#      a weakened one has stopped checking something.
#   4. THE FLAG. `lain --own-kernel=shadow` must print the driver's lines, on the probes and on
#      tests/{ownership,borrow,generics,match,memory}: the gate's fast path is the compiler's path.
#
#   bash scripts/gates/own_kernel_gate.sh          (after `make`: check 4 needs ./lain)
set -u
cd "$(dirname "$0")/../.."
EXC=scripts/gates/own_kernel_exceptions.txt
PROBES=scripts/gates/own_kernel_probes
LAIN="${LAIN:-$(pwd)/lain}"; [ -x "$LAIN" ] || { echo "build first: make"; exit 2; }
T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT
gcc -std=c99 -O1 -o "$T/okd" src/tools/own_kernel_driver.c -I src 2> "$T/build.err" \
    || { echo "BUILD FAILED: own_kernel_driver"; head -5 "$T/build.err"; exit 2; }
fail=0
# CPU seconds, not wall seconds, with a wall backstop at five times them (see judge_gate.sh's lim).
lim() { local n="$1"; shift; timeout -s KILL $((n * 5)) prlimit --cpu="$n" "$@"; }

# ── 1. the corpus ────────────────────────────────────────────────────────────────────────────
: > "$T/lines"; : > "$T/counts"; crashed=0
while IFS= read -r f; do
    lim 120 "$T/okd" "$f" > /dev/null 2> "$T/one"; rc=$?
    if [ $rc -ne 0 ] && [ $rc -ne 1 ]; then
        echo "  ★ the driver stopped with status $rc on $f"; crashed=$((crashed+1)); continue
    fi
    grep -E '^own-kernel: (kernel-only|analysis-only|incomplete) ' "$T/one" | sed "s|^own-kernel: |$f |" >> "$T/lines"
    grep -E '^own-kernel: [0-9]+ functions?:' "$T/one" | sed "s|^|$f |" >> "$T/counts"
done < <(find tests std bench handwritten lain-website/showcase -name '*.ln' 2> /dev/null | sort)
[ $crashed -eq 0 ] || fail=1
python3 - "$T/lines" "$T/counts" "$EXC" <<'PY' || fail=1
import re, sys
lines = [l.rstrip('\n') for l in open(sys.argv[1]) if l.strip()]
judged = 0                           # verdicts: an imported std function counts once per file
for l in open(sys.argv[2]):
    m = re.search(r'own-kernel: (\d+) functions?:', l)
    if m: judged += int(m.group(1))
exc = []
for l in open(sys.argv[3]):
    l = l.strip()
    if not l or l.startswith('#'): continue
    p = l.split(None, 3)
    if len(p) < 4: print('  ★ exception without a reason: ' + l); sys.exit(1)
    exc.append({'file': p[0], 'cls': p[1], 'fn': p[2], 'why': p[3], 'used': 0})
def matches(e, f, cls, fn):
    mod = f[:-3].replace('/', '_') if f.endswith('.ln') else f
    return e['file'] == f and e['cls'] == cls and fn in (e['fn'], mod + '.' + e['fn'])
def is_fail(f): return '_fail' in f.rsplit('/', 1)[-1]
def refuses(cls, l):                  # ok2: does the compiler refuse on this line's account?
    m = re.search(r' Ln -?\d+: (R-[A-Z-]+)', l)
    return cls == 'incomplete' or (cls == 'kernel-only' and not (m and m.group(1) == 'R-COARG'))
def pinned(f, cls, l):                # a kernel-only refusal a `_fail` test expects, by its code
    m = re.search(r' Ln -?\d+: (R-[A-Z-]+) \([0-9.]+ (E\d+)\)', l)
    if cls != 'kernel-only' or not m or m.group(1) == 'R-COARG' or not is_fail(f): return False
    e = re.search(r'^// EXPECT: \[(E\d+)\]', open(f).read(), re.M)
    return bool(e) and e.group(1) == m.group(2)
bad = 0; npin = 0
for l in lines:
    f, cls, fn = l.split(' ', 3)[:3]
    hit = [e for e in exc if matches(e, f, cls, fn)]
    for e in hit: e['used'] += 1
    if refuses(cls, l) and not is_fail(f):
        bad += 1; print('  ★ enforced, and refuses a correct program: ' + l)
    elif not hit and pinned(f, cls, l): npin += 1
    elif not hit: bad += 1; print('  ★ ' + l)
stale = [e for e in exc if not e['used']]
for e in stale: print('  ★ stale exception (no such disagreement now; fixed? remove its line): %s %s %s' % (e['file'], e['cls'], e['fn']))
print('own_kernel_gate corpus: %d function verdicts, %d disagreements: %d pinned by a _fail test, %d explained by %d exceptions, %d not'
      % (judged, len(lines), npin, len(lines) - npin - bad, len(exc), bad))
if judged < 3000: print('  ★ fewer than 3,000 function verdicts: the driver read nothing'); sys.exit(1)
sys.exit(1 if bad or stale else 0)
PY

# ── 2. the probes ────────────────────────────────────────────────────────────────────────────
np=0; pbad=0
for f in "$PROBES"/*.ln; do
    np=$((np+1))
    "$T/okd" "$f" --all > /dev/null 2> "$T/one"; rc=$?
    [ $rc -eq 0 ] || { echo "  ★ probe $f: the driver stopped with status $rc"; pbad=$((pbad+1)); continue; }
    mod=$(echo "${f%.ln}" | tr '/' '_')
    n=0
    while read -r _ _ fn verb rule; do
        n=$((n+1))
        line=$(grep -E "^own-kernel: [a-z-]+ (${mod}[.])?${fn}( |$)" "$T/one" | head -1)
        cls=$(echo "$line" | awk '{print $2}')
        case "$verb" in
            accepts) case "$cls" in both-accept|analysis-only) ;; *)
                         echo "  ★ probe $f: $fn must be accepted by the kernel: ${line:-no line}"; pbad=$((pbad+1)) ;; esac ;;
            refuses) case "$cls" in both-refuse|kernel-only)
                         echo "$line" | grep -qF ": $rule " || { echo "  ★ probe $f: $fn must be refused by $rule: $line"; pbad=$((pbad+1)); } ;;
                     *)  echo "  ★ probe $f: $fn must be refused by $rule: ${line:-no line}"; pbad=$((pbad+1)) ;; esac ;;
            *) echo "  ★ probe $f: unreadable expectation for $fn"; pbad=$((pbad+1)) ;;
        esac
    done < <(grep -E '^// KERNEL: ' "$f")
    [ $n -gt 0 ] || { echo "  ★ probe $f states no expectation"; pbad=$((pbad+1)); }
done
echo "own_kernel_gate probes: $np files, $pbad failures"
[ $np -gt 0 ] && [ $pbad -eq 0 ] || fail=1

# ── 3. the witnesses ─────────────────────────────────────────────────────────────────────────
: > "$T/mut"
for f in tests/ownership/*.ln tests/borrow/*.ln; do "$T/okd" "$f" --mutate 2> /dev/null >> "$T/mut"; done
read -r nf tried refused <<< "$(awk '/^MUTATE /{n++; t+=$4; r+=$6} END {print n+0, t+0, r+0}' "$T/mut")"
awk '/^MUTATE / && $4 != $6 {print "  ★ a weakened witness accepted: " $0}' "$T/mut"
echo "own_kernel_gate witnesses: $nf functions, $tried one-step weakenings, $refused refused"
[ "$tried" -gt 1000 ] && [ "$tried" -eq "$refused" ] || fail=1

# ── 4. the flag ──────────────────────────────────────────────────────────────────────────────
nc=0; cbad=0
for f in "$PROBES"/*.ln tests/ownership/*.ln tests/borrow/*.ln tests/generics/*.ln tests/match/*.ln tests/memory/*.ln; do
    [ -f "$f" ] || continue
    lim 120 "$LAIN" --own-kernel=shadow "$f" -o "$T/out.c" > /dev/null 2> "$T/c"
    grep -qE '^own-kernel: [0-9]+ functions?:' "$T/c" || continue      # stopped before the analyses
    nc=$((nc+1))
    "$T/okd" "$f" > /dev/null 2> "$T/d"
    if ! diff <(grep '^own-kernel: ' "$T/c") <(grep '^own-kernel: ' "$T/d") > "$T/diff"; then
        echo "  ★ $f: lain --own-kernel=shadow and the driver differ:"; bash scripts/gates/first_lines.sh 6 'lines of the diff' '      ' < "$T/diff"
        cbad=$((cbad+1))
    fi
done
echo "own_kernel_gate flag: $nc files compared, $cbad differ"
[ $nc -gt 100 ] && [ $cbad -eq 0 ] || fail=1

[ $fail -eq 0 ] && echo "own_kernel_gate: PASSED" || echo "own_kernel_gate: FAILED"
exit $fail
