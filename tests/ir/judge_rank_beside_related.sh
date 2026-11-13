#!/usr/bin/env bash
# judge_rank_beside_related.sh — fd_rank's pass 4 searches a quantity beside the versions a path
# fact relates to it, reached through the path's own variables (f91). TPDB's
# PodelskiRybalchenko-VMCAI2004-Ex1 tests `i - j >= 1` (two loads and a difference) and lowers i by
# a nondet natural and raises j by a nondet positive: i - j ranks it. The whole loop's search (4
# paths, 12 pairs) stops on CAPACITY, its sampling fallback too, and no earlier subset holds i and
# j together: no ranking was proposed. This runs the judge's driver on the port as it is.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT
gcc -std=c99 -O2 -w -o "$T/jvc" "$ROOT/src/tools/judge_vc_driver.c" -I "$ROOT/src" || { echo "judge_vc_driver does not build"; exit 1; }
cat > "$T/pr_ex1.ln" <<'LN'
extern func nondet() i32 effects io

func task(nd0 i32, nd1 i32) i32 effects io, raises {
    var i i32
    var j i32
    var nondetNat i32
    var nondetPos i32
    i = nd0
    j = nd1
    while (i -? j else panic("overflow")) >= 1 {
        nondetNat = nondet()
        if nondetNat < 0 {
            nondetNat = 0 -? nondetNat else panic("overflow")
        }
        i = i -? nondetNat else panic("overflow")
        nondetPos = nondet()
        if nondetPos < 0 {
            nondetPos = 0 -? nondetPos else panic("overflow")
        }
        nondetPos = nondetPos +? 1 else panic("overflow")
        j = j +? nondetPos else panic("overflow")
    }
    return 0
}
LN
out=$(cd "$T" && timeout 300 ./jvc pr_ex1.ln --judge --rank-stages 2>&1)
n=$(echo "$out" | grep -c ' rank\.fall .* proved')
bad=$(echo "$out" | grep '^v1 ' | grep -v ' proved')
if [ "$n" -lt 1 ] || [ -n "$bad" ] || ! echo "$out" | grep -q '^# rank-stage pr_ex1_task bb[0-9]* pass4 linear$'; then
    echo "pr_ex1: want its loop ranked by pass 4 and every VC proved"
    echo "$bad"; echo "$out" | grep '^# rank-stage\|^# judge'
    exit 1
fi
echo "ok: a quantity ranked beside the version its guard relates it to (i - j)"
