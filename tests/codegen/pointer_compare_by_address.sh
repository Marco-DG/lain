#!/usr/bin/env bash
# pointer_compare_by_address.sh: two pointers compare by their addresses, in safe code whatever they were made from.
#
# One past the end of an array may be the address of the next one. C leaves open whether the two pointers are equal, and gcc
# said "no" from -O1 on where it sees both arrays, although the addresses are the same number. `<` between two objects is
# undefined in C, and safe code may write it. The program compares each answer with that of the numbers, for two arrays in both
# orders, one past the end, and null, so it is right wherever the arrays lie.
set -u; cd "$(dirname "$0")/../.."
T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT; bad=0
command -v clang > /dev/null || echo "no clang here: only gcc is tested"
cat > "$T/p.ln" <<'P'
type R { p *i32 }
func bit(b bool) i32 {
    if b { return 1 }
    return 0
}
func bits(p *i32, q *i32) i32 {                 // safe code: the six comparisons
    return bit(p == q) + 2 * bit(p != q) + 4 * bit(p < q) + 8 * bit(p <= q) + 16 * bit(p > q) + 32 * bit(p >= q)
}
func nums(p *i32, q *i32) i32 {
    var a usize = 0
    var b usize = 0
    unsafe {
        a = p as usize
        b = q as usize
    }
    return bit(a == b) + 2 * bit(a != b) + 4 * bit(a < b) + 8 * bit(a <= b) + 16 * bit(a > b) + 32 * bit(a >= b)
}
func one(p *i32, end *i32) i32 {                // inside `unsafe`, in one array
    var n = 0
    unsafe {
        if p < end { n = n + 1 }
        if p <= end { n = n + 2 }
        if end > p { n = n + 4 }
        if end >= p { n = n + 8 }
        if p == end { n = n + 16 }
    }
    return n
}
func main() i32 {
    a i32[4] = [1, 2, 3, 4]
    b i32[4] = [5, 6, 7, 8]
    var null *i32 = &a[0]
    unsafe { null = 0 as usize as *i32 }
    v R[5] = [R(&a[0]), R(&a[0] + 4), R(&b[0]), R(&b[0] + 4), R(null)]
    for i in 0..5 {
        for j in 0..5 {
            if bits(v[i].p, v[j].p) != nums(v[i].p, v[j].p) { return 1 }
        }
    }
    if one(&a[0], &a[0] + 4) != 15 or one(&a[0] + 4, &a[0] + 4) != 26 { return 2 }
    // the arrays seen by the compiler, without a call
    p = &a[0] + 4
    q = &b[0]
    r = &b[0] + 4
    s = &a[0]
    unsafe {
        if (p == q) != ((p as usize) == (q as usize)) or (r == s) != ((r as usize) == (s as usize)) { return 3 }
    }
    x = p < q
    y = r <= s
    unsafe {
        if x != ((p as usize) < (q as usize)) or y != ((r as usize) <= (s as usize)) { return 4 }
    }
    return 0
}
P
./lain "$T/p.ln" -o "$T/p.c" > "$T/txt" 2>&1 || { grep -m3 -A3 '^\[E' "$T/txt"; exit 1; }
for cc in "gcc -O0" "gcc -O1" "gcc -O2" "gcc -O3" "clang -O0" "clang -O2" "clang -O3"; do
    command -v "${cc%% *}" > /dev/null || continue
    $cc -w -o "$T/x" "$T/p.c" || { echo "$cc does not build it"; bad=1; continue; }
    "$T/x"; rc=$?; [ $rc -eq 0 ] || { echo "$cc: exit $rc, a comparison says something else than the addresses"; bad=1; }
done
# inside `unsafe` the order keeps C's form, and a loop up to an end its assembly
cat > "$T/l.ln" <<'P'
func sum(p *i32, end *i32) i32 effects diverge {
    var s i32 = 0
    var q = p
    unsafe {
        while q < end {
            s = s +% *q
            q = q + 1
        }
    }
    return s
}
func outside(p *i32, end *i32) bool { return p < end }
func main() i32 effects diverge {
    a i32[4] = [1, 2, 3, 4]
    if !outside(&a[0], &a[0] + 4) { return 1 }
    return sum(&a[0], &a[0] + 4)
}
P
./lain "$T/l.ln" -o "$T/l.c" > "$T/txt" 2>&1 || { grep -m3 -A3 '^\[E' "$T/txt"; exit 1; }
body() { sed -n "/^[^#].*lain_f_$1(.*{/,/^}/p" "$T/l.c"; }
body sum | grep -qE '= \(v[0-9]+ < v[0-9]+\);' || { echo "inside unsafe: the comparison is not C's own"; bad=1; }
body outside | grep -qE '= \(\(uintptr_t\)v[0-9]+ < \(uintptr_t\)v[0-9]+\);' || { echo "in safe code: the comparison is not one of numbers"; bad=1; }
[ $bad -eq 0 ] && echo "pointer_compare_by_address: ok"
exit $bad
