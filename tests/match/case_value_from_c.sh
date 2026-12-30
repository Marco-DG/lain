#!/usr/bin/env bash
# C can make a value of an enum that is none of its variants, and a `case` without an `else` gives it to the last arm. It
# went to `__builtin_unreachable`: "stack smashing detected" at -O0. One program for each way in which such a value, or the
# address of an enum, reaches C: the compiler has to see every one. Each runs at -O0, at -O2 and under UBSan.
set -u
ulimit -c 0
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
LAIN="$ROOT/lain"
D="$(mktemp -d)"; trap 'rm -rf "$D"' EXIT
fail=0
cat > "$D/c.c" <<'C'
#include <stdint.h>
typedef struct { int32_t n; uint8_t k; } S;
typedef struct { int32_t m; S s; } T;
typedef struct { int32_t tag, a, b; } O;
static S held = {1, 7};
uint8_t pick(void) { return 7; }
S give(void) { S s = {1, 7}; return s; }
T give2(void) { T t = {2, {1, 7}}; return t; }
S *where(void) { return &held; }
void fill(uint8_t *k) { *k = 7; }
void fill2(uint8_t *k) { k[0] = 7; k[1] = 7; }
void fill_s(S *s) { s->k = 7; }
void fill_v(void *p) { ((S *)p)->k = 7; }
void fill_n(uint64_t p) { *(uint8_t *)p = 7; }
int32_t call_with(int32_t (*f)(uint8_t)) { return f(7); }
void *getter(void) { return (void *)pick; }
O osum(void) { O o = {9, 1, 2}; return o; }
C
printf 'type K { A, B, C }\nextern func pick() K effects io\n' > "$D/lib.ln"
# run NAME WANT: the program on standard input exits WANT
run() {
    cat > "$D/$1.ln"
    "$LAIN" "$D/$1.ln" -o "$D/p.c" > "$D/out" 2>&1 || { echo "$1 is refused"; grep -m1 '^\[E' "$D/out"; fail=1; return; }
    for o in "-O0" "-O2" "-O1 -fsanitize=undefined -fno-sanitize-recover"; do
        gcc -w $o -o "$D/p" "$D/p.c" "$D/c.c" 2> "$D/gcc" || { echo "$1: gcc failed"; head -3 "$D/gcc"; fail=1; return; }
        timeout 20 "$D/p" > /dev/null 2>&1; rc=$?
        [ $rc = "$2" ] || { echo "$1 at $o: exit $rc, not $2"; fail=1; }
    done
}
K='type K { A, B, C }'
ARMS='{ A: 10
        B: 20
        C: 30 }'
run result 30 <<LN
$K
extern func pick() K effects io
func main() i32 effects io { return case pick() $ARMS }
LN
run field 30 <<LN
$K
type S { n i32, k K }
extern func give() S effects io
func main() i32 effects io {
    s = give()
    return case s.k $ARMS
}
LN
run field_of_field 30 <<LN
$K
type S { n i32, k K }
type T { m i32, s S }
extern func give2() T effects io
func main() i32 effects io {
    t = give2()
    return case t.s.k $ARMS
}
LN
run pointer_to_struct 30 <<LN
$K
type S { n i32, k K }
extern func where() *S effects io
func main() i32 effects io {
    p = where()
    unsafe { return case p.k $ARMS }
}
LN
run var_argument 30 <<LN
$K
extern func fill(k var K) effects io
func main() i32 effects io {
    var k = K.A
    fill(var k)
    return case k $ARMS
}
LN
run var_struct 30 <<LN
$K
type S { n i32, k K }
extern func fill_s(s var S) effects io
func main() i32 effects io {
    var s = S(1, K.A)
    fill_s(var s)
    return case s.k $ARMS
}
LN
run array 30 <<LN
$K
extern func fill2(k var K[2]) effects io
func main() i32 effects io {
    var k = [K.A, K.A]
    fill2(var k)
    return case k[1] $ARMS
}
LN
run callback 30 <<LN
$K
extern func call_with(f *func(K) i32 effects io) i32 effects io
func on(k K) i32 effects io { return case k $ARMS }
func main() i32 effects io { return call_with(on) }
LN
run void_pointer 30 <<LN
$K
[ordered] type S { n i32, k K }
extern func fill_v(p *void) effects io
func main() i32 effects io {
    var s = S(1, K.A)
    unsafe { fill_v(&s as *void) }
    return case s.k $ARMS
}
LN
run generic_through_void 30 <<LN
$K
[ordered] type Box(T type) { n i32, v T }
extern func fill_v(p *void) effects io
func main() i32 effects io {
    var b = Box(1, K.A)
    unsafe { fill_v(&b as *void) }
    return case b.v $ARMS
}
LN
run bytes 30 <<LN
$K
extern func fill(p *var u8) effects io
func main() i32 effects io {
    var k = K.A
    unsafe { fill(&k as *var u8) }
    return case k $ARMS
}
LN
run address_as_number 30 <<LN
$K
extern func fill_n(p usize) effects io
func main() i32 effects io {
    var k = K.A
    unsafe { fill_n(&k as usize) }
    return case k $ARMS
}
LN
run function_from_c 30 <<LN
$K
extern func getter() *void effects io
func main() i32 effects io {
    p = getter()
    unsafe {
        f = p as *func() K effects io
        return case f() $ARMS
    }
}
LN
run function_in_a_field 30 <<LN
$K
extern func pick() K effects io
type G { f *func() K effects io }
func main() i32 effects io {
    g = G(pick)
    return case g.f() $ARMS
}
LN
run another_module 30 <<LN
import lib
func main() i32 effects io { return case lib.pick() $ARMS }
LN
run sum 5 <<LN
type O {
    One { v i32 }
    Two { a i32, b i32 }
    Nil
}
extern func osum() O effects io
func main() i32 effects io {
    return case osum() { One(v): v
        Two(a, b): a
        Nil: 5 }
}
LN
run in_a_payload 30 <<LN
$K
type Q {
    Has { k K }
    Not
}
extern func pick() K effects io
func main() i32 effects io {
    q = Q.Has(pick())
    return case q { Not: 1
        Has(A): 10
        Has(B): 20
        Has(C): 30 }
}
LN
run every_arm_returns 30 <<LN
$K
extern func pick() K effects io
func f() i32 effects io {
    case pick() {
        A: return 10
        B: return 20
        C: return 30
    }
}
func main() i32 effects io { return f() }
LN
run statement 30 <<LN
$K
extern func pick() K effects io
func main() i32 effects io {
    var r = 5
    case pick() {
        A: r = 10
        B: r = 20
        C: r = 30
    }
    return r
}
LN
run index 3 <<LN
$K
extern func pick() K effects io
func main() i32 effects io {
    t = [1, 2, 3]
    i = case pick() { A: 0
        B: 1
        C: 2 }
    return t[i]
}
LN
run named_and_else 40 <<LN
$K
extern func pick() K effects io
func main() i32 effects io {
    return case pick() { A: 10
        B: 20
        C: 30
        else: 40 }
}
LN
# an enum that C cannot reach: the C compiler is told that nothing else is there
cat > "$D/own.ln" <<LN
$K
func f(k K) i32 {
    var r = 5
    case k {
        A: r = 10
        B: r = 20
        C: r = 30
    }
    return r
}
func main() i32 { return f(K.C) -% 30 }
LN
"$LAIN" "$D/own.ln" -o "$D/own.c" > "$D/out" 2>&1 && gcc -w -o "$D/own" "$D/own.c" && "$D/own" || { echo "own: refused, or not 0"; fail=1; }
grep -q '__builtin_unreachable' "$D/own.c" || { echo "own: an enum only Lain makes, and the C does not say that the arms cover it"; fail=1; }
exit $fail
