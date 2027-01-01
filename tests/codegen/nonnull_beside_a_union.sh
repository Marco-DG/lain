#!/usr/bin/env bash
# `__attribute__((nonnull))` without positions speaks of every pointer parameter of the C. `*P | none` is one, null for `none`, and so is
# an enum with one pointer and one empty case: beside a `var` parameter or an array gcc deleted the test of it (1 for 7, hole 155). Each
# function below has a reference and beside it one kind of parameter; each answers 7, put into its caller or not, at every level.
set -u
cd "$(dirname "$0")/../.." || exit 1
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
cat > "$W/m.ln" <<'LN'
type P { x i32 }
type W { n i32 }
type Node { v i32 }
type Opt {
    Some { p *P }
    Nope
}
type Kind { A, B }
type Pair { p *P, k i32 }
type Cell { mov q *var Node, k i32 }
func peek(o *P) i32 { unsafe { return o.x } }
func twice(k i32) i32 { return k +% k }
func none_of(k i32) *P | none { return none }
func optional(var w W, o *P | none) i32 {
    w.n = 3
    if o { return 1 }
    return 7
}
func optional_case(var w W, o *P | none) i32 {
    w.n = 3
    case o {
        none: return 7
        else: return 1
    }
}
func optional_read(var w W, o *P | none) i32 {
    w.n = 3
    if o { return peek(o) }
    return 7
}
func two_markers(var w W, o *P | Gone | Never) i32 {
    w.n = 3
    case o {
        Gone: return 7
        Never: return 2
        else: return 1
    }
}
func one_pointer(var w W, o Opt) i32 {
    w.n = 3
    case o {
        Some(p): return 1
        Nope: return 7
    }
}
func beside_an_array(a i32[4], o *P | none) i32 {
    if o { return 1 }
    return 7 +% a[0]
}
func owned(var w W, mov o *var Node | none) i32 {
    w.n = 3
    if o {
        unsafe { _ = mov o as *Node }
        return 1
    }
    return 7
}
func two_of_them(var w W, o *P | none, q *P | none) i32 {
    w.n = 3
    if o { return 1 }
    if q { return 7 }
    return 2
}
func tagged(var w W, o *P | Bad(code i32)) i32 {
    w.n = 3
    case o {
        Bad(c): return c
        else: return 1
    }
}
func names(var w W, k Kind) i32 {
    w.n = 3
    case k {
        A: return 7
        B: return 1
    }
}
func by_value(var w W, mov c Cell) i32 {
    w.n = c.k
    unsafe { _ = mov c.q as *Node }
    return w.n
}
func lent_struct(var w W, p Pair) i32 {
    w.n = p.k
    return w.n
}
func vector(var w W, v Vec(4, i32)) i32 {
    w.n = v[1]
    return w.n
}
func value(var w W, g *func(i32) i32, k i32) i32 {
    w.n = g(k)
    return w.n +% 1
}
func numbers(var w W, k i32, b bool, f f64) i32 {
    w.n = k
    if b and f > 1.0 { return w.n }
    return 1
}
func raw(var w W, p *P) i32 {
    w.n = 3
    unsafe { if p == 0 as *P { return 7 } }
    return 1
}
func only_given(var w W, o *P | none) { w.n = 3 }              // the test stands in the caller, after the call
func tested_after(o *P | none) i32 {
    var w = W(1)
    only_given(var w, o)
    if o { return 1 }
    return w.n +% 4
}
func generic(T type, var w T, o *T | none, k T) i32 {
    w = k
    if o { return 1 }
    return 7
}
func main() i32 {
    var w = W(1)
    a i32[4] = [0, 0, 0, 0]
    x = P(5)
    if optional(var w, none) != 7 { return 1 }
    if optional_case(var w, none_of(w.n)) != 7 { return 2 }
    if optional_read(var w, none) != 7 { return 3 }
    if two_markers(var w, Gone) != 7 { return 4 }
    if one_pointer(var w, Opt.Nope) != 7 { return 5 }
    if beside_an_array(a, none) != 7 { return 6 }
    if owned(var w, none) != 7 { return 8 }
    if two_of_them(var w, none, &x) != 7 { return 9 }
    if tagged(var w, Bad(7)) != 7 { return 10 }
    if names(var w, Kind.A) != 7 { return 11 }
    var n = Node(4)
    unsafe { if by_value(var w, Cell(&n as mov *var Node, 7)) != 7 { return 12 } }
    if lent_struct(var w, Pair(&x, 7)) != 7 { return 13 }
    v Vec(4, i32) = [6, 7, 8, 9]
    if vector(var w, v) != 7 { return 14 }
    if value(var w, twice, 3) != 7 { return 15 }
    if numbers(var w, 7, true, 2.0) != 7 { return 16 }
    unsafe { if raw(var w, 0 as *P) != 7 { return 17 } }
    if optional(var w, &x) != 1 or optional_read(var w, &x) != 5 or one_pointer(var w, Opt.Some(&x)) != 1 { return 18 }
    if tested_after(none_of(w.n)) != 7 or tested_after(&x) != 1 { return 19 }
    var g i32 = 1
    if generic(var g, none, 3) != 7 or generic(var w, none, W(3)) != 7 { return 20 }
    return 0
}
LN
./lain "$W/m.ln" -o "$W/m.c" > "$W/msg" 2>&1 || { echo "FAIL: refused"; cat "$W/msg"; exit 1; }
sed 's/^static //' "$W/m.c" > "$W/own.c"                # each function by itself too, as in a program too large to put it into its caller
ran=0
for cc in gcc clang; do
    command -v "$cc" > /dev/null || continue
    for o in -O0 -O1 -O2 -O3 -Os; do
        "$cc" -std=c99 -w "$o" -o "$W/m" "$W/m.c" && "$cc" -std=c99 -w "$o" -fno-inline -o "$W/own" "$W/own.c" || { echo "FAIL: $cc $o does not build it"; exit 1; }
        for b in m own; do "$W/$b"; r=$?; [ "$r" -eq 0 ] || { echo "FAIL: $cc $o ($b): value $r is wrong"; exit 1; }; ran=$((ran + 1)); done
    done
done
[ "$ran" -gt 0 ] || { echo "FAIL: no C compiler"; exit 1; }
# the short form stays where nothing else can be a pointer, and nowhere else
short() { grep -E "lain_f_$1\(.*\{\$" "$W/m.c" | grep -qF '__attribute__((nonnull)) '; }
short numbers || { echo "FAIL: beside numbers the short form is right, and gone"; exit 1; }
for f in optional one_pointer owned tagged names by_value vector value raw; do short $f && { echo "FAIL: $f says nonnull of every pointer"; exit 1; }; done
echo "PASS: only references are never null, $ran runs"
