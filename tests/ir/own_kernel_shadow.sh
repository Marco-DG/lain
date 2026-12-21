#!/usr/bin/env bash
# ok1: `--own-kernel=shadow` runs the ownership kernel beside linearity.h, reports where they
# disagree, and decides nothing: the exit status and the emitted C are what they are without it.
#   1. a call's `mov` result dropped (dr1): linearity.h accepts and the C drops the pointer; the
#      kernel refuses (R-LEAK). Exit 0 and the same C byte for byte, and a `kernel-only` line;
#   2. a resource never closed: linearity.h's E003 and exit 1 unchanged, both refuse, no line;
#   3. a mode this compiler does not have is refused, never read as shadow.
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
cd "$D" || exit 1
"$ROOT/lain" drop.ln -o a.c > /dev/null 2>&1; rp=$?
shadow=$("$ROOT/lain" drop.ln --own-kernel=shadow -o b.c 2>&1); rs=$?
[ $rp -eq 0 ] && [ $rs -eq 0 ] || { echo "1: exit $rp / $rs"; exit 1; }
cmp -s a.c b.c || { echo "1: the emitted C differs under shadow"; exit 1; }
echo "$shadow" | grep -q '^own-kernel: kernel-only main Ln 4: R-LEAK (11.3 E003): a resource may still be held at the return' \
    || { echo "1: no kernel-only line: $shadow"; exit 1; }
echo "$shadow" | grep -qE '^own-kernel: 1 function: 0 both accept, 0 both refuse, 1 only the kernel refuses' \
    || { echo "1: no summary: $shadow"; exit 1; }
plain=$("$ROOT/lain" leak.ln -o c.c 2>&1); rp=$?
shadow=$("$ROOT/lain" leak.ln --own-kernel=shadow -o d.c 2>&1); rs=$?
[ $rp -eq 1 ] && [ $rs -eq 1 ] || { echo "2: exit $rp / $rs"; exit 1; }
[ "$(echo "$shadow" | grep -v '^own-kernel: ')" = "$plain" ] || { echo "2: the diagnostics changed under shadow: $shadow"; exit 1; }
echo "$shadow" | grep -q '\[E003\]' || { echo "2: E003 lost: $shadow"; exit 1; }
echo "$shadow" | grep -qE '^own-kernel: 1 function: 0 both accept, 1 both refuse, 0 only the kernel refuses, 0 only the analyses refuse' \
    || { echo "2: not both refused: $shadow"; exit 1; }
echo "$shadow" | grep -qE '^own-kernel: (kernel-only|analysis-only|incomplete)' && { echo "2: a disagreement line: $shadow"; exit 1; }
out=$("$ROOT/lain" drop.ln --own-kernel=authority -o e.c 2>&1); rc=$?
[ $rc -ne 0 ] && echo "$out" | grep -q "unknown --own-kernel mode 'authority'" \
    || { echo "3: an unknown mode was not refused (exit $rc): $out"; exit 1; }
echo "own_kernel_shadow: ok"
