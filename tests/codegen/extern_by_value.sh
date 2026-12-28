#!/usr/bin/env bash
# An aggregate crosses into C and back as C passes it: the values are checked by real C, at -O0 and -O2.
# A struct lent to a Lain function travels as its address, and that address went to externs too: gcc
# refused a direct call, and a call through a function value read garbage. Each check returns its own number.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
LAIN="$ROOT/lain"
D="$(mktemp -d)"; trap 'rm -rf "$D"' EXIT
cat > "$D/peer.c" <<'EOF'
#include <stdint.h>
#include <stdlib.h>
#include <stdarg.h>
typedef struct { int32_t a, b; } P;
typedef struct { int64_t v[4]; int32_t n; } Arr;
typedef struct { double x; float y; uint8_t t; } Mix;
typedef struct { void *h; int32_t n; } Own;
typedef float V4 __attribute__((vector_size(16)));
typedef struct { V4 v; int32_t n; } VS;
typedef struct { int32_t tag; union { struct { int32_t r; } c; struct { int32_t w, h; } q; } d; } Sh;
typedef struct { Sh s; int32_t n; } Q;
int32_t x_p(P p) { p.a += 100; return p.a * 10 + p.b; }
int32_t x_two(P p, int32_t k, P q) { return p.a * 1000 + k * 100 + q.b; }
int32_t x_arr(Arr a) { a.v[0] = 77; return (int32_t)(a.v[1] * 10 + a.v[3] + a.n); }
int32_t x_mix(Mix m) { return (int32_t)(m.x * 2 + m.y * 4 + m.t); }
int32_t x_vs(VS s) { return (int32_t)(s.v[0] * 1000 + s.v[3]) + s.n; }
int32_t x_sum(Sh s) { return s.tag == 1 ? s.d.q.w * 10 + s.d.q.h : s.d.c.r; }
int32_t x_ss(Q q) { return q.s.d.c.r * 10 + q.n; }
P x_ret(int32_t k) { P p = { k, k + 1 }; return p; }
Arr x_retarr(int32_t k) { Arr a = { { k, k + 1, k + 2, k + 3 }, 9 }; return a; }
Own x_open(int32_t n) { Own o = { malloc(8), n }; return o; }
int32_t x_peek(Own o) { return o.h ? o.n : -1; }
int32_t x_close(Own o) { free(o.h); return o.n; }
int32_t x_ptr(P *p) { return p->a * 10 + p->b; }
int32_t x_varp(int32_t n, ...) { va_list l; va_start(l, n); int32_t s = 0; for (int i = 0; i < n; i++) { P p = va_arg(l, P); s = s * 100 + p.a * 10 + p.b; } va_end(l); return s; }
int32_t x_each(int32_t (*f)(int32_t, P, P)) { P p = { 3, 4 }, q = { 5, 6 }; return f(2, p, q); }
int32_t x_each1(int32_t (*f)(P)) { P p = { 3, 4 }; return f(p); }
EOF
cat > "$D/shapes.ln" <<'EOF'
type P { a i32, b i32 }
type Arr { v i64[4], n i32 }
type Mix { x f64, y f32, t u8 }
type Own { mov h *void, n i32 }
type VS { v f32x4, n i32 }
type Sh { Circle { r i32 }, Rect { w i32, h i32 } }
type Q { s Sh, n i32 }
type Two { p P, arr P[2] }
type Table { f *func(P) i32 effects io }
extern func x_p(p P) i32 effects io
extern func x_two(p P, k i32, q P) i32 effects io
extern func x_arr(a Arr) i32 effects io
extern func x_mix(m Mix) i32 effects io
extern func x_vs(s VS) i32 effects io
extern func x_sum(s Sh) i32 effects io
extern func x_ss(q Q) i32 effects io
extern func x_ret(k i32) P effects io
extern func x_retarr(k i32) Arr effects io
extern func x_open(n i32) mov Own effects io, alloc
extern func x_peek(o Own) i32 effects io
extern func x_close(o mov Own) i32 effects io
extern func x_ptr(p *P) i32 effects io
extern func x_varp(n i32, ...) i32 effects io
extern func x_each(f *func(i32, P, P) i32) i32 effects io
extern func x_each1(f *func(P) i32 effects io) i32 effects io
func id(T type, x T) T { return x }
func mk() P { return P(3, 4) }
func shared(p P) i32 effects io { unsafe { return x_p(p) } }
func lent(var p P) i32 effects io { unsafe { return x_p(p) } }
func inside(t Two, i usize < 2) i32 effects io { unsafe { return x_p(t.p) +% x_p(t.arr[i]) } }
func inside_var(var t Two, i usize < 2) i32 effects io { unsafe { return x_p(t.p) +% x_p(t.arr[i]) } }
func element_var(var s P[], i usize < s.len) i32 effects io { unsafe { return x_p(s[i]) } }
func element(s P[], i usize < s.len) i32 effects io { unsafe { return x_p(s[i]) } }
func through(f *func(P) i32 effects io, p P) i32 effects io { return f(p) }
func back(k i32, p P, q P) i32 { return k *% 100 +% p.a *% 10 +% q.b }
func plain(p P) i32 effects io { return p.a *% 10 +% p.b }
func main() i32 effects io, alloc {
    d = P(3, 4)                                   // immutable
    var m = P(3, 4)
    t = Two(P(3, 4), [P(5, 6), P(3, 4)])
    a P[2] = [P(1, 1), P(3, 4)]
    v f32x4 = [1.0, 2.0, 3.0, 4.0]
    arr = Arr([1, 2, 3, 4], 5)
    unsafe {
        if x_p(d) != 1034 or d.a != 3 { return 1 }
        if x_p(m) != 1034 or m.a != 3 { return 2 }
        if x_p(P(3, 4)) != 1034 { return 3 }
        if x_p(mk()) != 1034 { return 4 }
        if x_p(t.p) != 1034 or x_p(t.arr[1]) != 1034 { return 5 }
        if x_p(id(P, d)) != 1034 { return 6 }
        if x_p(x_ret(3)) != 1034 { return 7 }
        if x_two(d, 7, P(1, 9)) != 3709 { return 8 }
        if x_arr(arr) != 29 or arr.v[0] != 1 { return 9 }
        if x_mix(Mix(1.5, 2.5, 7)) != 20 { return 10 }
        if x_vs(VS(v, 5)) != 1009 { return 11 }
        if x_sum(Sh.Rect(3, 4)) != 34 or x_ss(Q(Sh.Circle(1), 2)) != 12 { return 12 }
        r = x_retarr(5)
        if r.v[0] != 5 or r.v[3] != 8 or r.n != 9 { return 13 }
        if x_ptr(&m) != 34 { return 14 }
        if x_varp(2, d, P(5, 6)) != 3456 { return 15 }
        o = x_open(6)
        k = x_peek(o)
        if x_close(mov o) != k or k != 6 { return 16 }
        if x_each(back) != 236 { return 17 }        // C calls a Lain function
        if x_each1(plain) != 34 { return 18 }
        if x_each1(x_p) != 1034 { return 19 }       // ...and one of its own
    }
    if shared(d) != 1034 or lent(var m) != 1034 { return 20 }
    if element(a[0..2], 1) != 1034 { return 21 }
    var tv = t
    if inside(t, 1) != 2068 or inside_var(var tv, 1) != 2068 { return 25 }
    var av P[2] = [P(1, 1), P(3, 4)]
    if element_var(var av, 1) != 1034 or av[1].a != 3 { return 26 }
    f = x_p                                         // an extern as a value: a local, a parameter, a field
    if f(d) != 1034 { return 22 }
    if through(x_p, d) != 1034 or through(plain, d) != 34 { return 23 }
    tb = Table(x_p)
    if tb.f(d) != 1034 { return 24 }
    return 0
}
EOF
"$LAIN" "$D/shapes.ln" -o "$D/p.c" >"$D/out" 2>&1 || { echo "lain refused it"; grep -m3 -E '^\[E|internal' "$D/out"; exit 1; }
for o in 0 2; do
    gcc -O$o -Wall -Wno-unused -Werror=incompatible-pointer-types "$D/p.c" "$D/peer.c" -o "$D/a" 2>"$D/err" || { echo "-O$o: gcc refused it"; head -3 "$D/err"; exit 1; }
    timeout 30 "$D/a"; r=$?
    [ $r = 0 ] || { echo "-O$o: check $r failed"; exit 1; }
done
