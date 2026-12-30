#!/usr/bin/env bash
# judge_finder_return_pair_window.sh — a return candidate pairing the result with a parameter is
# bounded inside the window its terms' own bounds leave (finder.h's bound_candidates, lia.h's
# lia_maximize_seed), and not tried where the result's own bound ran out of budget. Four `if`
# tests each adding a bit to a flag word over a u64 `a`: `ret + a` and `-ret + a` have their
# maximum near 2^64, reached by doubling from the first model, 20e6 operations each, and one
# ran out: 100e6 of the finder's work, 8 tests 400e6. Here the cap is 30e6 (judge_vc_driver
# --finder-work): the function stays under it (13.4e6), every obligation proved.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT
gcc -std=c99 -O2 -w -o "$T/jvc" "$ROOT/src/tools/judge_vc_driver.c" -I "$ROOT/src" || { echo "judge_vc_driver does not build"; exit 1; }
cat > "$T/flags.ln" <<'LN'
func f(a u64) i32 {
    var bad i32 = 0
    if a >> 1 != 5 { bad = bad +% 1 }
    if a / 3 != 3 { bad = bad +% 2 }
    if a % 4 != 2 { bad = bad +% 4 }
    if a >> 2 != 2 { bad = bad +% 8 }
    return bad
}
func main() i32 {
    return f(10)
}
LN
out=$(cd "$T" && timeout 120 ./jvc flags.ln --judge --finder-work=30000000 2>&1); rc=$?
[ $rc -ne 124 ] || { echo "four flag tests ran past 120 s"; exit 1; }
echo "$out" | grep -q '^# finder work=[0-9]* out=0$' || { echo "four flag tests ran out of a 30e6 cap:"; echo "$out" | grep '^#'; exit 1; }
echo "$out" | grep -q 'not-implied=0 outside=0 budget=0 capacity=0 solver-bug=0 uncertified=0 refused=0' \
    || { echo "four flag tests: an obligation is not proved:"; echo "$out" | grep '^#'; exit 1; }
echo "ok"
