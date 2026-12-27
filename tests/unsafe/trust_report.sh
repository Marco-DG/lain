#!/usr/bin/env bash
# `lain --trust-report` (src/frontends/lain/trust_report.h, contracts plan 5.5): an accepted
# program's report lists exactly what is believed (the externs it calls, its `assume`s) and what
# `unsafe` waives, block by block; a program with none says so; a refused program gets no report.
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
        r = a[i] + 200
    }
    return r
}

func poke(p *var i32) {
    unsafe { *p = 5 }
}

func nested(x u8) u8 {
    var r u8 = 0
    unsafe {
        r = x + 1
        unsafe { r = r * 3 }
    }
    return r
}

func main() i32 effects io, diverge, raises, alloc {
    b u8[3] = [1, 2, 3]
    t = now_ms()
    k = anything()
    return pick(b[0..3], 1) as i32 + nested(4) as i32
}
LN
"$LAIN" "$D/t.ln" -o "$D/t.c" --trust-report > "$D/t.out" 2> "$D/t.err" || { echo "t.ln refused"; cat "$D/t.err"; bad=1; }
want "$D/t.out" 'proved    '
want "$D/t.out" 'extern now_ms ('
want "$D/t.out" 'Ln 1): its C body, and that it ends, raises nothing, allocates nothing (its declared row)'
want "$D/t.out" 'extern anything ('
want "$D/t.out" 'Ln 2): its C body, and no effect beyond all of them'
want "$D/t.out" 'Ln 7, Col 9 in pick: assume i < a.len'
want "$D/t.out" 'unsafe at Ln 6 in pick: 1 arithmetic, 1 indexing (arithmetic defined modulo 2^N); any pointer it dereferences is believed valid'
want "$D/t.out" 'unsafe at Ln 14 in poke: no checked operation; any pointer it dereferences is believed valid'
want "$D/t.out" 'unsafe at Ln 19 in nested: 1 arithmetic'
want "$D/t.out" 'unsafe at Ln 21 in nested: 1 arithmetic'
lack "$D/t.out" 'believed  nothing'
[ -s "$D/t.c" ] || { echo "no C emitted with --trust-report"; bad=1; }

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
