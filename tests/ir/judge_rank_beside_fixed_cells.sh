#!/usr/bin/env bash
# judge_rank_beside_fixed_cells.sh — fd_rank's pass 2 searches a quantity beside everything fixed
# in the loop: the values fixed at the header AND the versions no path moves (f89). termination-nla's
# dijkstra5 tests `P + c <= k` in its second loop, P a checked cubic over h, n, p, q, r and k a cell
# the loop only reads: k - c + 2^31 ranks it (P >= -2^31, being checked). The whole loop's search,
# 24 paths over 22 pairs, stops at its pivots, and pass 2 searched c beside the fixed values only,
# without k, two rounds out, where P's bound is four: no ranking was proposed. This runs the judge's
# driver on the port as it is (about 165 s: the loop's own search spends most of its account first).
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT
gcc -std=c99 -O2 -w -o "$T/jvc" "$ROOT/src/tools/judge_vc_driver.c" -I "$ROOT/src" || { echo "judge_vc_driver does not build"; exit 1; }
cat > "$T/dijkstra5.ln" <<'LN'
extern func nondet() i32 effects io

func task(nd0 i32) i32 effects io, raises {
    var n i32
    var p i32
    var q i32
    var r i32
    var h i32
    n = nd0
    if n >= 1073741824 {
        return 1
    }
    p = 0
    q = 1
    r = n
    h = 0
    var c i32 = 0
    var k i32 = nondet()
    while q <= n {
        q = 4 *? q else panic("overflow")
    }
    while ((((((((h *? h else panic("overflow")) *? p else panic("overflow")) -? (((4 *? h else panic("overflow")) *? n else panic("overflow")) *? q else panic("overflow")) else panic("overflow")) +? (((4 *? n else panic("overflow")) *? p else panic("overflow")) *? q else panic("overflow")) else panic("overflow")) -? ((p *? q else panic("overflow")) *? q else panic("overflow")) else panic("overflow")) +? (((4 *? h else panic("overflow")) *? q else panic("overflow")) *? r else panic("overflow")) else panic("overflow")) -? (((4 *? p else panic("overflow")) *? q else panic("overflow")) *? r else panic("overflow")) else panic("overflow")) +? c else panic("overflow")) <= k {
        q = q / 4
        h = p +? q else panic("overflow")
        p = p / 2
        if r >= h {
            p = p +? q else panic("overflow")
            r = r -? h else panic("overflow")
        }
        c = c +? 1 else panic("overflow")
    }
    return 0
}
LN
out=$(cd "$T" && timeout 900 ./jvc dijkstra5.ln --judge --rank-stages 2>&1)
n=$(echo "$out" | grep -c ' rank\.fall .* proved')
bad=$(echo "$out" | grep '^v1 ' | grep -v ' proved')
if [ "$n" -lt 2 ] || [ -n "$bad" ] || ! echo "$out" | grep -q '^# rank-stage dijkstra5_task bb[0-9]* pass2 linear$'; then
    echo "dijkstra5: want both loops ranked, the second by pass 2, and every VC proved"
    echo "$bad"; echo "$out" | grep '^# rank-stage\|^# judge'
    exit 1
fi
echo "ok: a quantity ranked beside a cell its loop only reads (k - c + 2^31)"
