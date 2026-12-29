#!/usr/bin/env bash
# A raw pointer stored in a struct is written through (a stored slice is read-only): the address is LOADED
# from memory, and the write footprint
# does not say whose memory that is. Such a function was given `restrict` on every parameter and, when
# a callee did the write, `pure`: safe programs answered 19 at -O0 and 11 at -O2 (x * 10 + y, the byte
# read twice around the write), or lost the call. Each program must answer the same at -O0 and -O2,
# and the named function's prototype must not claim the attribute. The exit alone is not enough: gcc
# may answer right with the wrong attribute still there. The controls must keep theirs.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
D="$(mktemp -d)"; trap 'rm -rf "${D:?}"' EXIT
LX='type Lx { src *var u8, pos usize }'
MAIN='func main() i32 {
    var text u8[4] = [1, 2, 3, 4]
    var l = Lx(&text[0], 0)
    return f(var l, text)
}'
READ='    x = s[0]'
BACK='    y = s[0]
    return (x as i32) * 10 + (y as i32)
}'
WR2='func wr2(b *var u8, s u8[4]) i32 {
    x = s[0]
    unsafe { *b = 9 }
    y = s[0]
    return (x as i32) * 10 + (y as i32)
}'
# a run fed by a pipe is a subshell: its failure is kept in a file
bad() { touch "$D/failed"; }
# run NAME EXIT FUNCTION ATTRIBUTE no|yes   (the program on stdin)
run() {
    cat > "$D/$1.ln"
    ( cd "$D" && "$ROOT/lain" "$1.ln" -o "$1.c" > "$1.err" 2>&1 ) || { echo "$1: refused: $(grep -m1 '^\[E' "$D/$1.err")"; bad; return; }
    local o rc proto
    for o in -O0 -O2; do
        gcc $o -w -o "$D/$1.x" "$D/$1.c" || { echo "$1: gcc $o failed"; bad; return; }
        "$D/$1.x"; rc=$?
        [ $rc -eq "$2" ] || { echo "$1 at $o: expected exit $2, got $rc"; bad; }
    done
    proto=$(grep -E "[ *]lain_f_$3\(.*\);\$" "$D/$1.c" | head -1)
    [ -n "$proto" ] || { echo "$1: no prototype of $3 found"; bad; return; }
    if grep -qw "$4" <<< "$proto"; then
        [ "$5" = yes ] || { echo "$1: $3 claims $4: $proto"; bad; }
    else
        [ "$5" = no ] || { echo "$1: $3 lost $4: $proto"; bad; }
    fi
}
# refused NAME CODE   (the program on stdin): one array lent twice, which the slice in the struct used to hide
refused() {
    cat > "$D/$1.ln"
    ( cd "$D" && "$ROOT/lain" "$1.ln" -o "$1.c" > "$1.err" 2>&1 ) && { echo "$1: accepted, expected $2"; bad; return; }
    grep -q "^\\[$2\\]" "$D/$1.err" || { echo "$1: expected $2, got: $(grep -m1 '^\[E' "$D/$1.err")"; bad; }
}
# the write in the function itself
printf '%s\n' "$LX" 'func f(l var Lx, s u8[4]) i32 {' "$READ" '    unsafe { *l.src = 9 }' "$BACK" "$MAIN" | run direct 19 f restrict no
# through a `var` binding of the field, a copy of the slice, a copy of the struct, a returned slice
printf '%s\n' "$LX" 'func f(l var Lx, s u8[4]) i32 {' "$READ" '    w = l.src
    unsafe { *w = 9 }' "$BACK" "$MAIN" | run binding 19 f restrict no
printf '%s\n' "$LX" 'func get(l var Lx) *var u8 { return l.src }' 'func f(l var Lx, s u8[4]) i32 {' "$READ" '    w = get(var l)
    unsafe { *w = 9 }' "$BACK" "$MAIN" | run returned 19 f restrict no
# a struct in a struct, written by a callee
run nested 19 f restrict no <<'LN'
type In { src *var u8 }
type Out { inner In, n i32 }
func g(o var Out) { unsafe { *o.inner.src = 9 } }
func f(o var Out, s u8[4]) i32 {
    x = s[0]
    g(var o)
    y = s[0]
    return (x as i32) * 10 + (y as i32)
}
func main() i32 {
    var text u8[4] = [1, 2, 3, 4]
    var o = Out(In(&text[0]), 0)
    return f(var o, text)
}
LN
# the struct's pointer points into the struct's own array: one parameter is enough
run itself 19 f restrict no <<'LN'
type B { buf u8[4], src *var u8 }
func f(b var B) i32 {
    x = b.buf[0]
    unsafe { *b.src = 9 }
    y = b.buf[0]
    return (x as i32) * 10 + (y as i32)
}
func main() i32 {
    var t u8[4] = [5, 6, 7, 8]
    var b = B([1, 2, 3, 4], &t[0])
    b.src = &b.buf[0]
    return f(var b)
}
LN
# the struct is a local of the function, built from one parameter
printf '%s\n' "$LX" 'func set(l var Lx) { unsafe { *l.src = 9 } }
func f(t var u8[], s u8[]) i32 {
    if s.len == 0 or t.len == 0 { return 0 }' "$READ" '    var l = Lx(&t[0], 0)
    set(var l)' "$BACK" 'func main() i32 {
    var text u8[4] = [1, 2, 3, 4]
    return f(var text[0..4], text[0..4])
}' | run local 19 f restrict no
# the callee writes only through its own parameter; the caller hands it a stored pointer beside its array
printf '%s\n' "$LX" "$WR2" 'func f(l var Lx, s u8[4]) i32 { return wr2(l.src, s) }' "$MAIN" | run handed 19 wr2 restrict no
printf '%s\n' "$LX" "$WR2" 'func mid(b *var u8, s u8[4]) i32 { return wr2(b, s) }
func f(l var Lx, s u8[4]) i32 { return mid(l.src, s) }' "$MAIN" | run handed_on 19 wr2 restrict no
printf '%s\n' 'type V { src u8[] }
func wrv(b var u8[], s u8[]) {
    if b.len > 0 and s.len > 0 { b[0] = s[0] +% 1 }
}
func main() i32 {
    var text u8[4] = [1, 2, 3, 4]
    l = V(text[0..4])
    wrv(var text[0..4], l.src)
    return 0
}' | refused handed_local E139
# `pure`: the callee writes what the function read out of the struct, and gcc deleted the call
run deleted 9 f pure no <<'LN'
type H { src *var u8 }
func wr(b *var u8, v u8) { unsafe { *b = v } }
func f(var l H, n i32 >= 0) i32 decreasing n {
    wr(l.src, 9)
    if n > 0 { return f(var l, n - 1) +% f(var l, n / 2) }
    return 1
}
func main() i32 {
    var text u8[4] = [1, 2, 3, 4]
    var l = H(&text[0])
    k = f(var l, 7)
    if k == 0 { return 100 }
    return text[0] as i32
}
LN
# controls: a write through the parameter itself keeps `restrict`, and a read keeps `pure`
run keeps_restrict 10 f restrict yes <<'LN'
func f(a var i32[], b i32[]) i32 {
    if a.len > 0 and b.len > 0 { a[0] = b[0] +% 5 }
    return 0
}
func main() i32 {
    var a i32[2] = [1, 2]
    var b i32[2] = [5, 6]
    r = f(var a[0..2], b[0..2])
    return a[0] +% r
}
LN
printf '%s\n' "$LX" 'func f(l Lx) i32 { return l.pos as| i32 +% 4 }
func main() i32 {
    var text u8[4] = [1, 2, 3, 4]
    l = Lx(&text[0], 0)
    return f(l)
}' | run keeps_pure 4 f pure yes
[ ! -e "$D/failed" ]
