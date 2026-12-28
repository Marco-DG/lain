#!/usr/bin/env bash
# What `lain --interpret` does with four kinds of `unsafe` access it ran through before. It is the
# reference leg of the differentials (interp_gate, the fuzzers, a port's `ub` class), so a run that
# goes on with a wrong value hides a difference instead of showing one.
#   - Undefined (spec 18), stopped with 96, UNDEFINED BEHAVIOUR IN UNSAFE CODE, and the reason:
#     a call through a function pointer whose type is not the function's own (before, the
#     arguments landed converted: an i32 42 became the f32 42.0); a bool whose byte is neither 0
#     nor 1 (it read as true); a volatile access at an address that is not a multiple of its
#     type's alignment (a volatile access stays one typed access, unlike a raw one).
#   - Defined, but not modelled yet, stopped with 98, NOT MODELLED: a raw access that reinterprets
#     memory (a u32 read over u8 cells, an i32 written into one). An access through a raw pointer
#     is a copy of its bytes, and the model holds one value per cell: it read one cell (2 where the
#     C reads 0x05040302). They are pinned at 98 until the model holds bytes, and then take the
#     exits the C gives, noted above them.
# The twins, the same shapes done right, run to their own exit: a pointer cast back to the
# function's own type, a bool written as 1 through a byte pointer, an aligned volatile access (98:
# no device stands behind the pointer), and a raw access of the cell's own type.
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
LAIN="$ROOT/lain"
[ -x "$LAIN" ] || { echo "no $LAIN"; exit 2; }
cd "$ROOT" || exit 2
D=$(mktemp -d); trap 'rm -rf "$D"' EXIT
bad=0

# check NAME EXIT [REASON]: compile $D/NAME.ln (it must be accepted), interpret it, and compare
check() {
    local n="$1" want="$2" why="${3:-}" rc
    "$LAIN" "$D/$n.ln" -o "$D/$n.c" > "$D/$n.err" 2>&1 || { echo "$n: refused: $(head -1 "$D/$n.err")"; bad=1; return; }
    "$LAIN" "$D/$n.ln" --interpret > /dev/null 2> "$D/$n.ierr"; rc=$?
    if [ "$rc" != "$want" ]; then echo "$n: the interpreter exited $rc, not $want: $(head -1 "$D/$n.ierr")"; bad=1; return; fi
    if [ -n "$why" ] && ! grep -qF "$why" "$D/$n.ierr"; then echo "$n: exit $rc but not \"$why\": $(head -1 "$D/$n.ierr")"; bad=1; fi
}
prog() { cat > "$D/$1.ln"; }

# ── a call through a function pointer of another type ──
prog call_param_type <<'EOF'
func f(x f32) i32 {
    if x > 1.0 { return 1 }
    return 2
}
func main() i32 {
    h *func(f32) i32 = f
    unsafe {
        g = (h as *void) as *func(i32) i32
        return g(42)
    }
}
EOF
prog call_result_type <<'EOF'
func f() i64 {
    return 4294967298
}
func main() i32 {
    h *func() i64 = f
    unsafe {
        g = (h as *void) as *func() i32
        return g()
    }
}
EOF
prog call_arity <<'EOF'
func one(a i32) i32 {
    return a
}
func main() i32 {
    unsafe {
        v = one as *void
        f = v as *func(i32, i32) i32
        return f(1, 2) -% 1
    }
}
EOF
# (scalar and raw-pointer parameters: a shared struct parameter through a function pointer is
# hole 27, the C passing it by value to a function that takes its address)
prog call_own_type <<'EOF'
func g(x i32, y i64, q *i32) i32 {
    unsafe { return x +% (y as% i32) +% *q }
}
func main() i32 {
    h *func(i32, i64, *i32) i32 = g
    var z i32 = 1
    unsafe {
        k = (h as *void) as *func(i32, i64, *i32) i32
        return k(2, 4, &z)
    }
}
EOF
# an argument keeps its own type at an indirect call (C converts it by the prototype): an i32
# passed where the pointer's own parameter is i64 is no mismatch
prog call_widened_argument <<'EOF'
func g(x i64) i64 {
    return x +% 1
}
func main() i32 {
    h *func(i64) i64 = g
    y i32 = 5
    return h(y) as% i32
}
EOF
# ── a bool's byte ──
prog bool_written_2 <<'EOF'
func main() i32 {
    var v bool = false
    unsafe {
        p = &v as *var u8
        *p = 2
    }
    if v { return 1 }
    return 0
}
EOF
prog bool_read_from_2 <<'EOF'
func main() i32 {
    var b u8 = 2
    q = &b
    var v bool = false
    unsafe {
        qb = q as *bool
        v = *qb
    }
    if v { return 1 }
    return 0
}
EOF
prog bool_written_1 <<'EOF'
func main() i32 {
    var v bool = false
    unsafe {
        p = &v as *var u8
        *p = 1
    }
    if v { return 3 }
    return 0
}
EOF
# ── a volatile access's alignment ──
prog volatile_misaligned <<'EOF'
[ordered]
type R { a u32, b u8, c u8, d u8, e u8 }
func main() i32 effects io {
    var r = R(1, 2, 3, 4, 5)
    var x u16 = 0
    unsafe {
        p = &r.c as *volatile u16
        x = *p
    }
    return x as% i32
}
EOF
sed 's/&r\.c as \*volatile u16/\&r.b as *volatile u16/' "$D/volatile_misaligned.ln" > "$D/volatile_aligned.ln"
# the fields before it keep their C sizes, a bool's too: `b` is at 3 and `c` at 4
prog volatile_after_bool <<'EOF'
type S { w u16, x bool, b u8, c u8 }
func main() i32 effects io {
    var s = S(1, true, 2, 3)
    var x u16 = 0
    unsafe {
        p = &s.b as *volatile u16
        x = *p
    }
    return x as% i32
}
EOF
sed 's/&s\.b as/\&s.c as/' "$D/volatile_after_bool.ln" > "$D/volatile_after_bool_aligned.ln"
# a u8 array's element: whether it is 4-aligned depends on where the C places the array
prog volatile_placement <<'EOF'
func main() i32 effects io {
    var buf u8[8] = [0, 0, 0, 0, 0, 0, 0, 0]
    var x u32 = 0
    unsafe {
        p = &buf[4] as *volatile u32
        x = *p
    }
    return x as% i32
}
EOF
# ── a raw access that reinterprets memory; the C exits 88, 81, 1 and 3 ──
prog pun_word_in_callee <<'EOF'
func word_at(p *u8) u32 {
    unsafe { return *(p as *u32) }
}
func main() i32 {
    b u8[8] = [0, 7, 7, 7, 7, 0, 0, 0]
    var w u32 = 0
    unsafe { w = word_at(&b[1]) }
    return (w % 251) as i32
}
EOF
prog pun_word <<'EOF'
func main() i32 {
    b u8[8] = [0, 7, 7, 7, 7, 0, 0, 0]
    var w u32 = 0
    unsafe { w = *((&b[0]) as *u32) }
    return (w % 251) as i32
}
EOF
prog pun_unaligned_i32 <<'EOF'
func main() i32 {
    var buf u8[8] = [1, 2, 3, 4, 5, 6, 7, 8]
    var x i32 = 0
    unsafe {
        p = &buf[1] as *i32
        x = *p
    }
    if x == 84148994 { return 1 }
    return 2
}
EOF
prog pun_i32_into_u8 <<'EOF'
func main() i32 {
    var buf u8[8] = [0, 0, 0, 0, 0, 0, 0, 0]
    unsafe { *(&buf[1] as *var i32) = 258 }
    return (buf[1] + buf[2]) as i32
}
EOF
# ...but two raw writes of an integer over a cell of another type are held as the C holds them,
# and still decided: an integer of the tag's width into an enumeration (none of the variants is
# undefined, spec 18), and a zero of pointer width into a pointer (the null pointer, whose
# dereference fails). A nonzero integer there is not modelled: it would compare equal to null.
prog enum_tag_none <<'EOF'
type K u8 { A, B, C }
func main() i32 {
    var e = K.A
    unsafe {
        p = &e as *var u8
        *p = 7
    }
    return case e {
        A: 1
        B: 2
        C: 3
    }
}
EOF
sed 's/\*p = 7/*p = 2/' "$D/enum_tag_none.ln" > "$D/enum_tag_valid.ln"
prog pointer_zeroed <<'EOF'
func main() i32 {
    var x i32 = 5
    var p = &x
    unsafe {
        pp = &p as *var usize
        *pp = 0
        return *p
    }
}
EOF
sed 's/\*pp = 0/*pp = 8/' "$D/pointer_zeroed.ln" > "$D/pointer_from_integer.ln"
# a field of a struct stored whole: its cell keeps the field's type, though the stored value's fields
# came from constants (the C writes 8 bytes over the 4-byte `a`, into `b`)
prog pun_field_of_whole_struct <<'EOF'
type P { a i32, b i32 }
func main() i32 {
    var s = P(1, 2)
    unsafe {
        p = &s.a as *var i64
        *p = 0
    }
    return s.b
}
EOF
sed 's/as \*var i64/as *var i32/' "$D/pun_field_of_whole_struct.ln" > "$D/field_of_whole_struct_own_type.ln"
prog raw_own_type <<'EOF'
func main() i32 {
    var a u32[2] = [5, 6]
    unsafe {
        p = &a[1] as *var u32
        *p = *p +% 1
    }
    return a[1] as% i32
}
EOF

check call_param_type 96 "a call through a function pointer whose type is not the function's own: parameter 1's type"
check call_result_type 96 "the result type is not the function's"
check call_arity 96 "the pointer's type has 2 parameters, the function 1"
check call_own_type 7
check call_widened_argument 6
check bool_written_2 96 "a bool holds 2"
check bool_read_from_2 96 "a bool holds 2"
check bool_written_1 3
check volatile_misaligned 96 "a volatile read of 2 bytes at byte offset 5"
check volatile_aligned 98 "no device stands behind the pointer"
check volatile_after_bool 96 "a volatile read of 2 bytes at byte offset 3"
check volatile_after_bool_aligned 98 "no device stands behind the pointer"
check volatile_placement 98 "no device stands behind the pointer"
check pun_word_in_callee 98 "a raw read of a u32 through a pointer to a u8 cell"
check pun_word 98 "a raw read of a u32 through a pointer to a u8 cell"
check pun_unaligned_i32 98 "a raw read of a i32 through a pointer to a u8 cell"
check pun_i32_into_u8 98 "a raw write of a i32 through a pointer to a u8 cell"
check raw_own_type 7
check pun_field_of_whole_struct 98 "a raw write of a i64 through a pointer to a i32 cell"
check field_of_whole_struct_own_type 2
check enum_tag_none 96 "an enumeration holds 7, which is none of its 3 variants"
check enum_tag_valid 3
check pointer_zeroed 99 "dereference of a null pointer"
check pointer_from_integer 98 "a raw write of a u64 through a pointer to a pointer cell"
exit $bad
