#!/usr/bin/env bash
# judge_houdini_region_degrades.sh — where the generator's region runs out building a function's
# claim VCs, Houdini sets aside only the new claims of the block that brought most, and tries the
# rest again (f90). termination-nla's dijkstra4 proposed 172 claims in round 0, 121 of them at its
# second loop's header over a cubic in five versions; their VCs filled the region ("out of memory
# building a VC"), Houdini dropped all 172, and the first loop, `while q <= n { q = 4 *? q }`, which
# ranks under q >= 1, had no claim at all. Now the second loop's 121 go, the first loop keeps its
# 33, and both loops are ranked (the second by k - c + 2^31, f89). This runs the judge's driver on
# the port as it is (about 250 s).
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT
gcc -std=c99 -O2 -w -o "$T/jvc" "$ROOT/src/tools/judge_vc_driver.c" -I "$ROOT/src" || { echo "judge_vc_driver does not build"; exit 1; }
cat > "$T/dijkstra4.ln" <<'LN'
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
    while (((((((((((h *? h else panic("overflow")) *? n else panic("overflow")) -? (((4 *? h else panic("overflow")) *? n else panic("overflow")) *? p else panic("overflow")) else panic("overflow")) +? ((4 *? (n *? n else panic("overflow")) else panic("overflow")) *? q else panic("overflow")) else panic("overflow")) -? ((n *? q else panic("overflow")) *? q else panic("overflow")) else panic("overflow")) -? ((h *? h else panic("overflow")) *? r else panic("overflow")) else panic("overflow")) +? (((4 *? h else panic("overflow")) *? p else panic("overflow")) *? r else panic("overflow")) else panic("overflow")) -? (((8 *? n else panic("overflow")) *? q else panic("overflow")) *? r else panic("overflow")) else panic("overflow")) +? ((q *? q else panic("overflow")) *? r else panic("overflow")) else panic("overflow")) +? (((4 *? q else panic("overflow")) *? r else panic("overflow")) *? r else panic("overflow")) else panic("overflow")) +? c else panic("overflow")) <= k {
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
out=$(cd "$T" && timeout 1200 ./jvc dijkstra4.ln --judge --rank-stages 2>&1)
n=$(echo "$out" | grep -c ' rank\.fall .* proved')
bad=$(echo "$out" | grep '^v1 ' | grep -v ' proved')
if [ "$n" -lt 2 ] || [ -n "$bad" ]; then
    echo "dijkstra4: want both loops ranked and every VC proved, got $n rank.fall proved"
    echo "$bad" | head -5; echo "$out" | grep '^# rank-stage\|^# judge'
    exit 1
fi
echo "ok: a region's overflow costs one header's new claims, not the function's ($n loops ranked)"
