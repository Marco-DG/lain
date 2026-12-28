#!/usr/bin/env bash
# Contracts plan 4.3 (R5): a lemma call never reaches the C. A call to a Lain function with no result,
# an empty effect row and no parameter it writes through has no behaviour anyone can observe; it is
# there for its `requires` and `ensures`, which the analyses have read, and analysis/effects.h's
# ir_erase_lemma_calls removes it before the C is emitted. Teeth: a call whose callee does IO, one
# that writes through a `var` parameter, one that writes a parameter's field through a reference
# binding, one that writes through a raw pointer handed in inside a value, and one with a result
# stay in the C; --check-erasure holds.
cd "$(dirname "$0")/../.." || exit 2
LAIN=./lain
[ -x "$LAIN" ] || { echo "no ./lain"; exit 2; }
D="$(mktemp -d)"; trap 'rm -rf "$D"' EXIT
bad=0
cat > "$D/lem.ln" <<'LN'
extern func libc_printf(fmt *u8, ...) i32 effects io

func lemma_mid(lo usize, hi usize >= lo)
    ensures lo <= (lo + hi) / 2 and (lo + hi) / 2 <= hi
{
}

// a lemma by induction, and one whose body counts in a local through a callee: both go
func lemma_ind(n u32) decreasing n {
    if n > 0 { lemma_ind(n - 1) }
}
func tick(var c i32) { c = c +% 1 }
func lemma_count(n u32) {
    var c i32 = 0
    tick(var c)
}

func says(x i32) effects io {
    libc_printf("%d\n", x)
}

func bump(var c i32) {
    c = c +% 1
}

type P { x i32, y i32 }
type Box(T type) { p T }

func fill(var p P) {
    var a = var p.x
    a = 30
}

func poke(b Box(*var i32)) {
    unsafe { *b.p = 5 }
}

func twice(x i32) i32 {
    return x +% x
}

func main() i32 effects io {
    lemma_mid(1, 3)
    lemma_ind(3)
    lemma_count(2)
    says(7)
    var c i32 = 0
    bump(var c)
    var t = twice(c)
    var s P = P(0, 0)
    fill(var s)
    var k i32 = 0
    poke(Box(&k))
    if t == 2 and s.x == 30 and k == 5 { return 0 }
    return 1
}
LN
"$LAIN" "$D/lem.ln" -o "$D/lem.c" > "$D/out" 2>&1 || { echo "lain refused it:"; head -3 "$D/out"; exit 1; }
calls() { grep -cE "^ +([a-z0-9_]+ = )?[A-Za-z0-9_]*_$1\(" "$D/lem.c"; }
[ "$(calls lemma_mid)" = 0 ] || { echo "the lemma call reached the C"; bad=1; }
[ "$(calls lemma_count)" = 0 ] || { echo "the call of a lemma that counts in a local reached the C"; bad=1; }
[ "$(calls lemma_ind)" = 0 ] || { echo "the call of a lemma by induction reached the C"; bad=1; }
for g in says bump fill poke twice; do
    [ "$(calls $g)" = 1 ] || { echo "the call to $g was erased or doubled ($(calls $g))"; bad=1; }
done
gcc -w -o "$D/lem" "$D/lem.c" -Dlibc_printf=printf && out=$("$D/lem"); rc=$?
[ "$out" = 7 ] && [ $rc = 0 ] || { echo "the program printed '$out' and exited $rc, not 7 and 0"; bad=1; }
"$LAIN" "$D/lem.ln" -o "$D/lem2.c" --check-erasure > /dev/null 2>&1 || { echo "--check-erasure failed"; bad=1; }
exit $bad
