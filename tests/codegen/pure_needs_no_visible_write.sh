#!/usr/bin/env bash
# gcc's `pure` promises that a call writes no memory, so gcc may keep a value it loaded before the
# call. The emitter gave it to every function with a result, an empty effect row and an empty write
# footprint, and the footprint missed four ways to write the caller's memory: through a reference
# binding (`var a = var p.x; a = 30`), through a binding handed on to a callee, through a raw
# pointer kept in a local struct, and through a raw pointer handed in inside a value. Built with
# -O2 -fno-inline (a call too big to inline), the program printed `4 0 0 0 5` and `3 0`. Now
# none of the four is `pure`, and the program prints what it writes.
cd "$(dirname "$0")/../.." || exit 2
LAIN=./lain
[ -x "$LAIN" ] || { echo "no ./lain"; exit 2; }
D="$(mktemp -d)"; trap 'rm -rf "$D"' EXIT
bad=0
cat > "$D/pw.ln" <<'LN'
extern func libc_printf(fmt *u8, ...) i32 effects io
type P { x i32, y i32 }
type Box(T type) { p T }
type Holder { r *var i32 }

func setx(p var P) i32 {
    var a = var p.x
    a = 30
    return 1
}

func pokei(b Box(*var i32)) i32 {
    unsafe { *b.p = 5 }
    return 1
}

func bump(x var i32) {
    x = x +% 1
}

func via_call(p var P) i32 {
    var a = var p.y
    bump(var a)
    return 2
}

func held(p var P) i32 {
    var h = Holder(&p.x)
    unsafe { *h.r = 7 }
    return 3
}

func twice(n i32) i32 {
    return n +% n
}

func main() i32 effects io {
    var s P = P(0, 0)
    var x i32 = 0
    k1 = setx(var s)
    k2 = pokei(Box(&x))
    k3 = via_call(var s)
    libc_printf("%d %d %d %d %d\n", k1 +% k2 +% k3, s.x, s.y, x, twice(2))
    k4 = held(var s)
    libc_printf("%d %d\n", k4, s.x)
    return 0
}
LN
"$LAIN" "$D/pw.ln" -o "$D/pw.c" > "$D/out" 2>&1 || { echo "lain refused it:"; head -3 "$D/out"; exit 1; }
for g in setx pokei via_call held; do
    grep -qE "(pure|const)\)\).*_$g\(" "$D/pw.c" && { echo "$g is emitted pure or const, and writes its caller's memory"; bad=1; }
done
grep -qE "(pure|const)\)\).*_twice\(" "$D/pw.c" || { echo "twice, which writes nothing, lost pure and const"; bad=1; }
gcc -O2 -fno-inline -w -o "$D/pw" "$D/pw.c" -Dlibc_printf=printf && out=$("$D/pw"); rc=$?
want=$'4 30 1 5 4\n3 7'
[ "$out" = "$want" ] && [ $rc = 0 ] || { echo "printed '$out' (exit $rc), not '$want'"; bad=1; }
exit $bad
