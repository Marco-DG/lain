#!/usr/bin/env bash
# `lain --trust-report` (src/frontends/lain/trust_report.h, contracts plan 5.5): an accepted
# program's report lists exactly what is believed (the externs it calls, its `assume`s) and what
# `unsafe` waives, block by block: since uw1 its operations through a raw pointer, its pointer casts
# and its direct variant reads, and nothing else (a block with only an `assume` and proved
# arithmetic waives nothing); a program with none says so; a refused program gets no report.
cd "$(dirname "$0")/../.." || exit 2
LAIN=./lain
[ -x "$LAIN" ] || { echo "no ./lain"; exit 2; }
D=$(mktemp -d); trap 'rm -rf "$D"' EXIT
bad=0
want() { grep -qF -- "$2" "$1" || { echo "missing in $(basename "$1"): $2"; bad=1; }; }
lack() { grep -qF -- "$2" "$1" && { echo "unexpected in $(basename "$1"): $2"; bad=1; }; }

cat > "$D/t.ln" <<'LN'
extern func now_ms() i64 effects io
extern func anything() i32

func pick(a u8[], i usize) u8 {
    var r u8 = 0
    unsafe {
        assume i < a.len
        r = a[i] +% 200
    }
    return r
}

func poke(p *var i32) {
    unsafe { *p = 5 }
}

func nested(p *var u8) u8 {
    var r u8 = 0
    unsafe {
        r = *p
        unsafe { *p = 3 }
    }
    return r
}

type Shape {
    Circle { r i32 }
    Empty
}

func radius(s Shape) i32 {
    unsafe { return s.Circle.r }
}

func addr(p *u8) usize {
    unsafe { return p as usize }
}

func lanes(p *u8) u8x16 {
    var v u8x16 = @splat(u8x16, 0)
    unsafe { v = @load(u8x16, p, 0) }
    return v
}

func main() i32 effects io, diverge, raises, alloc {
    b u8[3] = [1, 2, 3]
    t = now_ms()
    k = anything()
    var x i32 = 1
    poke(&x)
    var y u8 = 4
    var s = Shape.Circle(7)
    if addr(&y) == 0 { return 1 }
    return (pick(b[0..3], 1) as i32) +% (nested(&y) as i32) +% radius(s) +% x
}
LN
"$LAIN" "$D/t.ln" -o "$D/t.c" --trust-report > "$D/t.out" 2> "$D/t.err" || { echo "t.ln refused"; cat "$D/t.err"; bad=1; }
want "$D/t.out" 'proved    '
want "$D/t.out" 'extern now_ms ('
want "$D/t.out" 'Ln 1): its C body, and that it ends, raises nothing, allocates nothing (its declared row)'
want "$D/t.out" 'extern anything ('
want "$D/t.out" 'Ln 2): its C body, and no effect beyond all of them'
want "$D/t.out" 'Ln 7, Col 9 in pick: assume i < a.len'
lack "$D/t.out" 'unsafe at Ln 6 in pick'
want "$D/t.out" 'unsafe at Ln 14 in poke: 1 dereference; each pointer is believed valid'
want "$D/t.out" 'unsafe at Ln 19 in nested: 1 dereference; each pointer is believed valid'
want "$D/t.out" 'unsafe at Ln 21 in nested: 1 dereference; each pointer is believed valid'
want "$D/t.out" 'unsafe at Ln 32 in radius: 1 direct variant read; each variant read is believed to be the one the value holds'
want "$D/t.out" 'unsafe at Ln 36 in addr: 1 pointer cast; each pointer is believed valid'
want "$D/t.out" 'unsafe at Ln 41 in lanes: 1 dereference, 1 index into a raw pointer; each pointer is believed valid'
lack "$D/t.out" 'arithmetic'
want "$D/t.out" 'trusted code: the front end, the lowering, the analyses (linearity, borrow, definite initialisation, effects, footprint, and VRA for the disjointness of two borrows), the obligation generator, the checker, the layout and the C emitter, and the C compiler'
lack "$D/t.out" 'believed  nothing'
[ -s "$D/t.c" ] || { echo "no C emitted with --trust-report"; bad=1; }

cat > "$D/u.ln" <<'LN'
extern func c_set(x var i32) effects io
func put(p *var i32) {
    unsafe { *p = 5 }
}
func main() i32 effects io {
    var a i32
    var b i32
    var c i32
    unsafe {
        c_set(var a)
        put(&b)
        p = &c
    }
    return 0
}
LN
"$LAIN" "$D/u.ln" -o "$D/u.c" --trust-report > "$D/u.out" 2> "$D/u.err" || { echo "u.ln refused"; cat "$D/u.err"; bad=1; }
want "$D/u.out" "Ln 10, Col 9 in main: 'a' is written by c_set"
want "$D/u.out" "Ln 11, Col 9 in main: 'b' is written by put"
want "$D/u.out" "Ln 12, Col 9 in main: the address of 'c' is taken before it is written"

cat > "$D/a.ln" <<'LN'
func f(a i32[], i usize) i32 {
    unsafe {
        assume i < a.len and a[i] >= 0
    }
    return a[i]
}
func main() i32 { return 0 }
LN
"$LAIN" "$D/a.ln" -o "$D/a.c" --trust-report > "$D/a.out" 2> "$D/a.err" || { echo "a.ln refused"; cat "$D/a.err"; bad=1; }
[ "$(grep -c 'in f: assume i < a.len and a\[i\] >= 0' "$D/a.out")" = 1 ] || { echo "an assume of two facts is not listed once"; bad=1; }

printf 'func main() i32 { return 0 }\n' > "$D/p.ln"
"$LAIN" "$D/p.ln" -o "$D/p.c" --trust-report > "$D/p.out" 2>&1
want "$D/p.out" 'believed  nothing'
want "$D/p.out" 'waived    nothing'

printf 'func main() i32 {\n    a = [1, 2, 3]\n    var i = 5\n    return a[i]\n}\n' > "$D/r.ln"
"$LAIN" "$D/r.ln" -o "$D/r.c" --trust-report > "$D/r.out" 2> /dev/null
[ $? -eq 1 ] || { echo "r.ln not refused"; bad=1; }
lack "$D/r.out" 'trust report'
exit $bad
