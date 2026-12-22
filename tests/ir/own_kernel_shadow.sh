#!/usr/bin/env bash
# The ownership kernel ENFORCES beside linearity.h (ok2): a function either refuses is refused,
# under linearity.h's code for the class of error. `--own-kernel=shadow` turns that off for one
# compile: the kernel then only reports where the two disagree (ok1).
#   1. a call's `mov` result dropped (dr1): linearity.h accepts, the kernel refuses (R-LEAK). A plain
#      compile is refused with ONE E003 at the call; under shadow it compiles (exit 0) and prints
#      a `kernel-only` line;
#   2. a resource never closed: both refuse. linearity.h's E003 is printed once, never a second time
#      for the kernel, and shadow changes no diagnostic;
#   3. a correct program: the same C with and without shadow, and no line;
#   4. a mode this compiler does not have is refused, never read as shadow.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
D="$(mktemp -d)"; trap 'rm -rf "${D:?}"' EXIT
cat > "$D/drop.ln" <<'LN'
extern func acquire() mov *u8 effects io, alloc
func main() i32 effects io, alloc {
    acquire()
    return 0
}
LN
cat > "$D/leak.ln" <<'LN'
extern func acquire() mov *u8 effects io, alloc
extern func release(p mov *u8) effects io
func main() i32 effects io, alloc {
    var p = acquire()
    return 0
}
LN
cat > "$D/ok.ln" <<'LN'
extern func acquire() mov *u8 effects io, alloc
extern func release(p mov *u8) effects io
func main() i32 effects io, alloc {
    var p = acquire()
    release(mov p)
    return 0
}
LN
cd "$D" || exit 1
plain=$("$ROOT/lain" drop.ln -o a.c 2>&1); rp=$?
shadow=$("$ROOT/lain" drop.ln --own-kernel=shadow -o b.c 2>&1); rs=$?
[ $rp -eq 1 ] && [ $rs -eq 0 ] || { echo "1: exit $rp / $rs"; exit 1; }
echo "$plain" | grep -q '^\[E003\] Error Ln 3, Col 5: ' || { echo "1: no E003 at the call: $plain"; exit 1; }
[ "$(echo "$plain" | grep -c '^\[E[0-9]*\]')" -eq 1 ] || { echo "1: not one diagnostic: $plain"; exit 1; }
echo "$plain" | grep -q 'R-LEAK\|own-kernel' && { echo "1: a rule name in a diagnostic: $plain"; exit 1; }
echo "$shadow" | grep -q '^own-kernel: kernel-only main Ln 4: R-LEAK (11.3 E003): a resource may still be held at the return' \
    || { echo "1: no kernel-only line: $shadow"; exit 1; }
echo "$shadow" | grep -qE '^own-kernel: 1 function: 0 both accept, 0 both refuse, 1 only the kernel refuses' \
    || { echo "1: no summary: $shadow"; exit 1; }
plain=$("$ROOT/lain" leak.ln -o c.c 2>&1); rp=$?
shadow=$("$ROOT/lain" leak.ln --own-kernel=shadow -o d.c 2>&1); rs=$?
[ $rp -eq 1 ] && [ $rs -eq 1 ] || { echo "2: exit $rp / $rs"; exit 1; }
[ "$(echo "$plain" | grep -c '^\[E003\]')" -eq 1 ] || { echo "2: E003 not printed once: $plain"; exit 1; }
[ "$(echo "$shadow" | grep -v '^own-kernel: ')" = "$plain" ] || { echo "2: the diagnostics changed under shadow: $shadow"; exit 1; }
echo "$shadow" | grep -qE '^own-kernel: 1 function: 0 both accept, 1 both refuse, 0 only the kernel refuses, 0 only the analyses refuse' \
    || { echo "2: not both refused: $shadow"; exit 1; }
echo "$shadow" | grep -qE '^own-kernel: (kernel-only|analysis-only|incomplete)' && { echo "2: a disagreement line: $shadow"; exit 1; }
"$ROOT/lain" ok.ln -o e.c > /dev/null 2>&1; rp=$?
shadow=$("$ROOT/lain" ok.ln --own-kernel=shadow -o f.c 2>&1); rs=$?
[ $rp -eq 0 ] && [ $rs -eq 0 ] || { echo "3: exit $rp / $rs"; exit 1; }
cmp -s e.c f.c || { echo "3: the emitted C differs under shadow"; exit 1; }
echo "$shadow" | grep -qE '^own-kernel: (kernel-only|analysis-only|incomplete)' && { echo "3: a disagreement line: $shadow"; exit 1; }
out=$("$ROOT/lain" drop.ln --own-kernel=authority -o g.c 2>&1); rc=$?
[ $rc -ne 0 ] && echo "$out" | grep -q "unknown --own-kernel mode 'authority'" \
    || { echo "4: an unknown mode was not refused (exit $rc): $out"; exit 1; }
echo "own_kernel_shadow: ok"
