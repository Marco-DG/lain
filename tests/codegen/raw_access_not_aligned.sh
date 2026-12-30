#!/usr/bin/env bash
# raw_access_not_aligned.sh: an access through a raw pointer is a copy of bytes, wherever the address points (spec 18).
#
# The C copies with __builtin_memcpy. clang takes the alignment of the copy from the TYPE of the pointer it is given: with a
# `Vec_16_u8 *` it wrote an aligned load, and one byte off the program crashed at -O2. gcc does not look. Six ways to such an
# address: a vector, a vector that is a field, @load and @store, a [packed] struct, an array of vectors copied into a struct, one stored whole.
# Each program is run by the interpreter and built by gcc and, where it is installed, by clang.
set -u; cd "$(dirname "$0")/../.."
T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT; bad=0
command -v clang > /dev/null || echo "no clang here: only gcc is tested"
HEAD='extern func libc_toupper(c i32) i32 effects io
func off() usize <= 15 effects io {
    k = libc_toupper(1)
    if k < 0 or k > 15 { return 0 }
    return k as usize
}
'
try() {      # NAME: the program is on stdin; it must exit 0 everywhere
    { printf '%s' "$HEAD"; cat; } > "$T/$1.ln"
    ./lain "$T/$1.ln" -o "$T/$1.c" > "$T/$1.txt" 2>&1 || { echo "$1: refused"; grep -m2 '^\[E' "$T/$1.txt"; bad=1; return; }
    ./lain "$T/$1.ln" --interpret > /dev/null 2>&1; rc=$?       # 98: bytes read as another type, which it does not do
    [ $rc -eq 0 ] || [ $rc -eq 98 ] || { echo "$1: the interpreter says $rc"; bad=1; }
    for cc in "gcc -O0" "gcc -O2" "gcc -O3" "clang -O0" "clang -O2" "clang -O3"; do
        command -v "${cc%% *}" > /dev/null || continue
        $cc -w -Dlibc_toupper=toupper -o "$T/x" "$T/$1.c" 2> "$T/cc" || { echo "$1: $cc does not build it: $(grep -m1 error "$T/cc")"; bad=1; continue; }
        ( ulimit -c 0; timeout 10 "$T/x" ) > /dev/null 2>&1; rc=$?
        [ $rc -eq 0 ] || { echo "$1: $cc: exit $rc"; bad=1; }
    done
}
try vector <<'P'
func main() i32 effects io {
    var buf u8[64] = [3 for i in 0..64]
    k = off()
    unsafe {
        p = ((&buf[0] as *var u8) + k) as *var u8x16
        *p = *p +% *p
    }
    if buf[0] != 3 or buf[1] != 6 or buf[16] != 6 or buf[17] != 3 { return 1 }
    return 0
}
P
try vector_field <<'P'
[ordered]
type S { v u8x16, w u8x16 }
func add(p *var S) { unsafe { p.w = p.v +% p.w } }
func main() i32 effects io {
    var buf u8[64] = [3 for i in 0..64]
    k = off()
    unsafe { add(((&buf[0] as *var u8) + k) as *var S) }
    if buf[16] != 3 or buf[17] != 6 or buf[32] != 6 or buf[33] != 3 { return 1 }
    return 0
}
P
try packed <<'P'
[packed]
type Bits { lo u12, hi u20 }
func bump(p *var Bits) i32 {
    unsafe {
        if p.lo != 5 { return 1 }
        p.hi = 7
        return p.hi as i32
    }
}
func main() i32 effects io {
    var buf u8[16] = [0 for i in 0..16]
    buf[1] = 5
    k = off()
    var r = 0
    unsafe { r = bump(((&buf[0] as *var u8) + k) as *var Bits) }
    if r != 7 or buf[1] != 5 or buf[2] != 112 { return 1 }
    return 0
}
P
try array_into_struct <<'P'
type V { v u8x16 }
type H { a V[2] }
type W { a V[2], k i32 }
func take(p *H) u8 {
    unsafe {
        w = W(p.a, 1)
        v = w.a[1].v
        return v[15]
    }
}
func main() i32 effects io {
    var buf u8[64] = [3 for i in 0..64]
    buf[32] = 9
    k = off()
    var r u8 = 0
    unsafe { r = take(((&buf[0] as *var u8) + k) as *H) }
    if r != 9 { return 1 }
    return 0
}
P
try whole_array_2 <<'P'
type V { v u8x16 }
type H { a V[2] }
func put(p *var H, b V[2]) { unsafe { p.a = b } }
func main() i32 effects io {
    var buf u8[48] = [3 for i in 0..48]
    b V[2] = [V(@splat(u8x16, 9)) for i in 0..2]
    k = off()
    unsafe { put(((&buf[0] as *var u8) + k) as *var H, b) }
    if buf[0] != 3 or buf[1] != 9 or buf[32] != 9 or buf[33] != 3 { return 1 }
    return 0
}
P
try whole_array_20 <<'P'
type V { v u8x16 }
type H { a V[20] }
func put(p *var H, b V[20]) { unsafe { p.a = b } }
func main() i32 effects io {
    var buf u8[336] = [3 for i in 0..336]
    b V[20] = [V(@splat(u8x16, 9)) for i in 0..20]
    k = off()
    unsafe { put(((&buf[0] as *var u8) + k) as *var H, b) }
    if buf[0] != 3 or buf[1] != 9 or buf[320] != 9 or buf[321] != 3 { return 1 }
    return 0
}
P
try load_and_store <<'P'
func main() i32 effects io {
    var buf u8[64] = [3 for i in 0..64]
    k = off()
    unsafe {
        q = ((&buf[0] as *var u8) + k) as *var i32
        v = @load(Vec(4, i32), q, 0)
        @store(q, 4, v +% v)
    }
    if buf[16] != 3 or buf[17] != 6 or buf[32] != 6 or buf[33] != 3 { return 1 }
    return 0
}
P
[ $bad -eq 0 ] && echo "raw_access_not_aligned: ok"
exit $bad
