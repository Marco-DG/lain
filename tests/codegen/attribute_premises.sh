#!/usr/bin/env bash
# An attribute in the generated C is a promise the C compiler optimizes by, so it may be written only where what it
# says is known. Each program here answered one way at -O0 and another at -O2 because of one that was not: an address
# made of an integer (no parameter's type names what is read or written through it), an address C gives back, a raw
# pointer inside a sum or inside a slice's elements, a slice whose data pointer is null. Each must answer 0 at -O0, at
# -O2 and at -O2 without inlining, and the named function's prototype must not claim the attribute. The exit alone
# is not enough: gcc may answer right with the wrong attribute still there. The controls must keep theirs.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
D="$(mktemp -d)"; trap 'rm -rf "${D:?}"' EXIT
cat > "$D/ext.c" <<'C'
#include <stdint.h>
static int32_t *kept;
void keep(int32_t *p) { kept = p; }
int32_t *last(void) { return kept; }
C
bad() { touch "$D/failed"; }
# run NAME FUNCTION ATTRIBUTE no|yes [no-ext]   (the program on stdin; ATTRIBUTE is a word of the prototype)
run() {
    cat > "$D/$1.ln"
    ( cd "$D" && "$ROOT/lain" "$1.ln" -o "$1.c" > "$1.err" 2>&1 ) || { echo "$1: refused: $(grep -m1 '^\[E' "$D/$1.err")"; bad; return; }
    local o rc proto
    for o in "-O0" "-O2" "-O2 -fno-inline"; do
        gcc $o -w -o "$D/$1.x" "$D/$1.c" "$D/ext.c" || { echo "$1: gcc $o failed"; bad; return; }
        "$D/$1.x" > "$D/$1.out"; rc=$?
        [ $rc -eq 0 ] || { echo "$1 at $o: expected exit 0, got $rc"; bad; }
    done
    proto=$(grep -E "[ *](lain_f_|$1_)$2\(.*\);\$" "$D/$1.c" | grep -v ' = ' | head -1)
    [ -n "$proto" ] || { echo "$1: no prototype of $2 found"; bad; return; }
    if grep -qF -- "$3" <<< "$proto"; then
        [ "$4" = yes ] || { echo "$1: $2 claims $3: $proto"; bad; }
    else
        [ "$4" = no ] || { echo "$1: $2 lost $3: $proto"; bad; }
    fi
}
# an address made of an integer: read again after a write no argument shows
run int_read rd '((const))' no <<'LN'
func rd(at usize) u32 {
    unsafe {
        q = at as *u32
        return *q
    }
}
func main() i32 {
    var x u32 = 1
    var at usize = 0
    p = &x
    unsafe { at = p as usize }
    a = rd(at)
    x = 7
    b = rd(at)
    if a == 1 and b == 7 { return 0 }
    return 1
}
LN
# ...and in a function the named one calls
run int_read_deep rd 'pure' no <<'LN'
func at_int(at usize) u32 { unsafe { return *(at as *u32) } }
func rd(at usize) u32 { return at_int(at) }
func main() i32 {
    var x u32 = 1
    var at usize = 0
    p = &x
    unsafe { at = p as usize }
    a = rd(at)
    x = 7
    b = rd(at)
    if a == 1 and b == 7 { return 0 }
    return 1
}
LN
# ...written through: the parameter's own place
run int_write f ' restrict' no <<'LN'
func f(var i u32, at usize) u32 {
    i = 1
    unsafe {
        q = at as *var u32
        *q = 9
    }
    return i
}
func main() i32 {
    var x u32 = 1
    p = &x
    var r u32 = 0
    unsafe { r = f(var x, p as usize) }
    if r == 9 { return 0 }
    return 1
}
LN
# ...beside a slice
run int_write_slice f ' restrict' no <<'LN'
func f(a u8[], at usize) i32 {
    if a.len > 0 {
        k = a[0] as i32
        unsafe {
            q = at as *var u8
            *q = 9
        }
        return a[0] as i32 + k
    }
    return 0
}
func main() i32 {
    var v u8[4] = [1, 0, 0, 0]
    var r i32 = 0
    q = &v[0]
    unsafe { r = f(v[0..4], q as usize) }
    if r == 10 { return 0 }
    return 1
}
LN
# an address C kept and gives back
run c_address f ' restrict' no <<'LN'
extern func keep(p *var i32) effects io
extern func last() *var i32 effects
func f(var a i32) i32 {
    a = 1
    unsafe {
        p = last()
        *p = 2
    }
    return a
}
func main() i32 effects io {
    var x = 0
    unsafe { keep(&x) }
    if f(var x) == 2 { return 0 }
    return 1
}
LN
# a raw pointer inside a sum passed by value: the function reads memory
run in_sum rd '((const))' no <<'LN'
type O {
    None
    Some { p *i32 }
}
func rd(o O) i32 {
    case o {
        None: return 0
        Some(p): unsafe { return *p }
    }
    return 0
}
func main() i32 {
    var x i32 = 1
    var o = O.Some(&x)
    a = rd(o)
    x = 7
    b = rd(o)
    if a == 1 and b == 7 { return 0 }
    return 1
}
LN
# a raw pointer inside the elements of a slice, beside a `var` parameter
run in_elements f 'uint32_t* restrict,' no <<'LN'
type B { q *u32 }
func f(var i u32, ps B[]) u32 {
    if ps.len > 0 {
        unsafe {
            k = *ps[0].q
            i = 5
            return *ps[0].q +% k
        }
    }
    return 0
}
func main() i32 {
    var x u32 = 1
    var r u32 = 0
    unsafe {
        var bs B[1] = [B(&x)]
        r = f(var x, bs[0..1])
    }
    if r == 6 { return 0 }
    return 1
}
LN
# a slice's data pointer may be null
run null_slice isnull 'nonnull' no <<'LN'
[ordered]
type S {
    s u8[]
    n usize
}
extern func calloc(n usize, m usize) *var void effects alloc
func isnull(a u8[]) i32 {
    p = a.data
    unsafe { if (p as usize) == 0 { return 1 } }
    return 2
}
func main() i32 effects alloc {
    var r i32 = 0
    unsafe {
        q = calloc(1, 32) as *var S
        if (q as usize) != 0 { r = isnull((*q).s) }
    }
    if r == 1 { return 0 }
    return 1
}
LN
# controls. A reference beside a slice is named by its position: the slice is the C parameters 1 and 2
run by_position f 'nonnull(3)' yes <<'LN'
func f(s u8[], var n i32) i32 {
    if s.len > 0 { n = s[0] as i32 }
    return n
}
func main() i32 {
    t u8[2] = [5, 6]
    var n = 0
    if f(t[0..2], var n) == 5 { return 0 }
    return 1
}
LN
run all_references f '((nonnull))' yes <<'LN'
func f(var a i32, b i32[2]) i32 {
    a = b[1]
    return a
}
func main() i32 {
    var a = 0
    b = [5, 6]
    if f(var a, b) == 6 { return 0 }
    return 1
}
LN
run keeps_const sq '((const))' yes <<'LN'
func sq(x i32) i32 { return x *% x }
func main() i32 {
    if sq(3) == 9 { return 0 }
    return 1
}
LN
# an owned block fresh from C is nobody else's: `restrict` stays
run keeps_restrict f ' restrict' yes <<'LN'
extern func malloc(n usize) mov *void effects io, alloc
extern func free(p mov *void) effects io
func f(var a i32[8]) i32 effects io, alloc {
    unsafe {
        p = malloc(8)
        a[0] = 3
        free(mov p)
    }
    return a[0]
}
func main() i32 effects io, alloc {
    var x = [0, 0, 0, 0, 0, 0, 0, 0]
    if f(var x) == 3 { return 0 }
    return 1
}
LN
# a text has an address of its own: given to an extern, straight or through a local, it takes nothing from the parameters
run keeps_beside_text add ' restrict' yes <<'LN'
extern func printf(fmt *u8, ...) i32 effects io
func add(var out i32[], a i32[out.len], b i32[out.len]) i32 effects io {
    for i in 0..out.len { out[i] = a[i] +% b[i] }
    printf("")
    if out.len > 0 { return out[0] }
    return 0
}
func main() i32 effects io {
    var o = [0, 0]
    x = [1, 2]
    y = [3, 4]
    if add(var o[0..2], x[0..2], y[0..2]) == 4 { return 0 }
    return 1
}
LN
run keeps_beside_text_variable f ' restrict' yes <<'LN'
extern func puts(s *u8) i32 effects io
func f(var a i32[2], b i32[2], c bool) i32 effects io {
    var s = "one"
    if c { s = "two" }
    a[0] = b[1]
    puts(s.data)
    return a[0]
}
func main() i32 effects io {
    var o = [0, 0]
    x = [1, 2]
    if f(var o, x, true) == 2 { return 0 }
    return 1
}
LN
for want in ' restrict' read_only; do run keeps_beside_panic head "$want" yes <<'LN'
func head(s u8[]) u8 effects raises {
    if s.len == 0 { panic("empty slice") }
    return s[0]
}
func main() i32 effects raises {
    if head("abc") == 97 { return 0 }
    return 1
}
LN
done
run keeps_beside_vector f ' restrict' yes <<'LN'
func f(var a i32[2], b i32[2], x f32) i32 {
    v Vec(4, f32) = [1.0, 2.0, 3.0, x]
    a[0] = b[1]
    if v[3] != 4.0 { return 0 }
    return a[0]
}
func main() i32 {
    var o = [0, 0]
    x = [1, 2]
    if f(var o, x, 4.0) == 2 { return 0 }
    return 1
}
LN
run keeps_beside_text_table f ' restrict' yes <<'LN'
extern func puts(s *u8) i32 effects io
type Row { k i32, name u8[] }
ROWS Row[2] = [Row(1, "a"), Row(2, "b")]
func f(var a i32[2], b i32[2]) i32 effects io {
    a[0] = b[1]
    puts(ROWS[1].name.data)
    return a[0]
}
func main() i32 effects io {
    var o = [0, 0]
    x = [1, 2]
    if f(var o, x) == 2 { return 0 }
    return 1
}
LN
[ ! -e "$D/failed" ]
