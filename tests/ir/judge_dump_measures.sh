#!/usr/bin/env bash
# judge_dump_measures.sh — `--dump-measures` under --judge=authority prints the ranking the JUDGE
# certified, in the source's names, not the range analysis' search (which decides nothing in that
# mode, and printed "no measure found" for loops the judge had proved: Documentation, 2026-10-20).
# Dijkstra's gcd falls in x + y; the default mode still prints VRA's own line. A loop neither proves
# gets the same "no measure found" line in both modes, under the function's name as VRA gives it, and
# a term is named as the default mode names it (`l.src.len - l.pos`, `a.len`).
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT
cat > "$T/gcd.ln" <<'LN'
func gcd(x0 u32, y0 u32) u32 {
    var x = x0
    var y = y0
    if x == 0 or y == 0 {
        return 0
    }
    while x != y {
        if x > y {
            x = x - y
        } else {
            y = y - x
        }
    }
    return x
}
func main() i32 {
    if gcd(12, 18) == 6 {
        return 0
    }
    return 1
}
LN
out=$(cd "$T" && "$ROOT/lain" --judge=authority --dump-measures gcd.ln -o gcd.c 2>&1) \
    || { echo "gcd is refused under --judge=authority:"; echo "$out" | head -6; exit 1; }
echo "$out" | grep -qF ': loop at line 7: `x + y` decreases (the judge'"'"'s)' \
    || { echo "the judge's ranking is not printed:"; echo "$out" | grep measure; exit 1; }
echo "$out" | grep -q 'no measure found' && { echo "VRA's search is printed under authority:"; echo "$out" | grep measure; exit 1; }
out=$(cd "$T" && "$ROOT/lain" --judge=vra --dump-measures gcd.ln -o gcd.c 2>&1)
echo "$out" | grep -qE '^\[measure\] [a-z_.]+: loop at line 7' || { echo "--judge=vra no longer prints VRA's measure:"; echo "$out" | head -4; exit 1; }
echo "$out" | grep -q "(the judge's)" && { echo "--judge=vra prints the judge's ranking"; exit 1; }
cat > "$T/n.ln" <<'LN'
func f(n u32) u32 {
    var i u32 = 0
    while i < n {
        if n > 5 { i = i + 1 }
    }
    return i
}
func main() i32 {
    return 0
}
LN
for m in "--judge=vra" "--judge=authority"; do
    out=$(cd "$T" && "$ROOT/lain" $m --dump-measures n.ln -o n.c 2>&1)
    echo "$out" | grep -qxF '[measure] n.f: loop at line 3: no measure found' \
        || { echo "${m:-default}: no 'no measure found' line:"; echo "$out" | head -4; exit 1; }
done
# a field and a slice's length by their names, never an IR number (%N), and a length as `.len`
cat > "$T/s.ln" <<'LN'
type Lx { src u8[], pos usize }
func scan(l var Lx) {
    while l.pos < l.src.len {
        l.pos = l.pos + 1
    }
}
func pairs(a u8[]) usize {
    var i usize = 0
    while i + 1 < a.len {
        i = i + 1
    }
    return i
}
func main() i32 {
    return 0
}
LN
out=$(cd "$T" && "$ROOT/lain" --judge=authority --dump-measures s.ln -o s.c 2>&1)
lines=$(echo "$out" | grep '^\[measure\]')
[ "$(echo "$lines" | grep -c "(the judge's)")" -eq 2 ] || { echo "not a judge's measure for each of the two loops:"; echo "$out" | head -6; exit 1; }
echo "$lines" | grep -q '%[0-9]' && { echo "an IR number in a measure:"; echo "$lines"; exit 1; }
echo "$lines" | grep -q 'len(' && { echo "a length spelled len(...):"; echo "$lines"; exit 1; }
echo "$lines" | grep -q 'l\.src\.len' || { echo "the field path is not named:"; echo "$lines"; exit 1; }
exit 0
