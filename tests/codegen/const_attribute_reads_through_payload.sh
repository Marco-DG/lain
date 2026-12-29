#!/usr/bin/env bash
# `const` tells gcc a function reads no memory. A union passed by value can hold a slice, and an integer can be an address: two
# equal calls with a write between them became one at -O2 (wo1). The slice is made from an address: it borrows nothing (sb1). A function of plain values keeps the attribute.
cd "$(dirname "$0")/../.." || exit 2
[ -x ./lain ] || { echo "no ./lain"; exit 2; }
D="$(mktemp -d)"; trap 'rm -rf "$D"' EXIT
cat > "$D/c.ln" <<'LN'
type O {
    A { s u8[] }
    B
}
func first(o O) i32 {
    case o {
        A(s): if s.len > 0 { return s[0] as i32 }
        B: return 0
    }
    return 0
}
func at(n usize) i32 {
    unsafe {
        p = n as *i32
        return *p
    }
}
type Four { d u8[4] }
func bytes(n usize) u8[] {
    unsafe {
        p = n as *Four
        return p.d[0..4]
    }
}
func plain(a i32, b i32) i32 {
    var c i32 = a
    c = c +% b
    return c
}
func main() i32 {
    var t u8[4] = [1, 2, 3, 4]
    var x i32 = 1
    p = &x
    q = &t[0]
    unsafe {
        o = O.A(bytes(q as usize))
        a = first(o)
        t[0] = 9
        b = first(o)
        if a != 1 or b != 9 { return 2 }
        c = at(p as usize)
        x = 9
        d = at(p as usize)
        if c == d { return 1 }
    }
    return plain(3, 4) -% 7
}
LN
./lain "$D/c.ln" -o "$D/c.c" > "$D/out" 2>&1 || { echo "refused:"; head -3 "$D/out"; exit 1; }
bad=0
for o in -O0 "-O2 -fno-inline" -O2; do
    gcc -w $o -o "$D/c" "$D/c.c" && "$D/c"; rc=$?
    [ $rc = 0 ] || { echo "$o: exit $rc, not 0"; bad=1; }
done
grep -q "attribute__((const)).*_plain(" "$D/c.c" || { echo "plain lost its const"; bad=1; }
grep -qE "attribute__\(\(const\)\).*_(first|at)\(" "$D/c.c" && { echo "a function that reads memory is const"; bad=1; }
exit $bad
