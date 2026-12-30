#!/usr/bin/env bash
# mixed_equality_hint.sh: `n u32 != a` with a negative i32 `a` is the exact inequality in the C too.
#
# A bound of a parameter becomes a hint for the C compiler: where it does not hold, the code is never reached. C converts -1 to
# 4294967295 before it compares, so for n = 4294967295 the hint was false in a program that keeps every bound, and gcc -O2 made
# a program of it that crashed. A pattern of a `case` is the same comparison: the arm `-1:` over a u32 is one the proof never
# enters, and the C entered it.
set -u; cd "$(dirname "$0")/../.."
T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT; bad=0
command -v clang > /dev/null || echo "no clang here: only gcc is tested"
cat > "$T/p.ln" <<'P'
func index(a i32, n u32 != a, t i32[4]) i32 {
    if n < 4 { return t[n] }
    return 7
}
func wide(a i64, n u64 != a) i32 {
    if n > 5 { return 7 }
    return 1
}
func left(n u32, a i32 != n) i32 {
    if a < 0 { return 7 }
    return 1
}
func pattern(n u32, t i32[4]) i32 {
    case n {
        -1: return t[n]
        3: return 3
        else: return 7
    }
}
func pattern_usize(n usize, t i32[4]) i32 {
    r = case n {
        3, -1: t[n]
        else: 7
    }
    return r
}
func same(n u32, a i32 == n) i32 {
    if a < 4 { return 7 }
    return 1
}
func main() i32 {
    if index(-1, 4294967295, [1, 2, 3, 4]) != 7 { return 1 }
    if index(-1, 2, [1, 2, 3, 4]) != 3 { return 2 }
    if wide(-1, 0xffffffffffffffff) != 7 { return 3 }
    if left(4294967295, -1) != 7 { return 4 }
    if same(3, 3) != 7 { return 5 }
    if pattern(4294967295, [1, 2, 3, 4]) != 7 or pattern(3, [1, 2, 3, 4]) != 3 { return 6 }
    if pattern_usize(0xffffffffffffffff, [1, 2, 3, 4]) != 7 or pattern_usize(3, [1, 2, 3, 4]) != 4 { return 8 }
    return 0
}
P
./lain "$T/p.ln" -o "$T/p.c" > "$T/txt" 2>&1 || { grep -m3 -A3 '^\[E' "$T/txt"; exit 1; }
for cc in "gcc -O0" "gcc -O2" "gcc -O3" "clang -O0" "clang -O2"; do
    command -v "${cc%% *}" > /dev/null || continue
    $cc -w -o "$T/x" "$T/p.c" || { echo "$cc does not build it"; bad=1; continue; }
    (ulimit -c 0; "$T/x") 2> /dev/null; rc=$?; [ $rc -eq 0 ] || { echo "$cc: exit $rc, an equality of a signed and an unsigned number is not exact"; bad=1; }
done
./lain "$T/p.ln" --interpret > "$T/txt" 2>&1; rc=$?; [ $rc -eq 0 ] || { echo "interpreter: exit $rc"; tail -2 "$T/txt"; bad=1; }
[ $bad -eq 0 ] && echo "mixed_equality_hint: ok"
exit $bad
