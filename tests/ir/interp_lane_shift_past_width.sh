#!/usr/bin/env bash
# I.202: a vector shift's amount is owed as a scalar's (spec 07: a scalar in [0, w-1], E086), and
# the C shifts lane by lane, undefined past the width. The interpreter read a lane shifted past its
# width as 0 and ran on, so the oracle found nothing where the native program is undefined, and the
# judge's generator, which takes its rows from the interpreter, owed nothing. It must stop, worded
# as a scalar's shift is. Until uw1 `unsafe` waived the amount and the interpreter stopped there as
# undefined behaviour (exit 96); the program is refused now (E086), so it runs under
# --check-contracts, which runs a refused program and stops at the proof it lacks (exit 99).
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
D="$(mktemp -d)"; trap 'rm -rf "${D:?}"' EXIT
cat > "$D/lane.ln" <<'LN'
func f(a u32x4, s u32) u32x4 {
    var r u32x4 = a
    r = a << s
    return r
}
func main() i32 {
    var a u32x4 = [1, 2, 3, 4]
    r = f(a, 40)
    return (r[0] & 1) as i32
}
LN
out=$(cd "$D" && "$ROOT/lain" --check-contracts lane.ln 2>&1); rc=$?
[ $rc -eq 99 ] || { echo "expected exit 99 (a failed proof), got $rc: $out"; exit 1; }
echo "$out" | grep -q "shift by 40, outside \[0, 32)" || { echo "wrong message: $out"; exit 1; }
exit 0
