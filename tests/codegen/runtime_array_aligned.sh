#!/usr/bin/env bash
# runtime_array_aligned.sh: the elements of `var a S[n]`, n known at run time, are aligned as S needs, with clang as with gcc.
#
# The array is a __builtin_alloca. clang aligns that to 16 whatever is put there; a u8x32 needs 32, and an aligned move of 32
# bytes at an odd multiple of 16 is a crash. The stack begins at a random place, so it was about every second run: the program
# runs 24 times for each build. Safe code only.
set -u; cd "$(dirname "$0")/../.."
T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT; bad=0
command -v clang > /dev/null || echo "no clang here: only gcc is tested"
AVX=; grep -qw avx2 /proc/cpuinfo && AVX=-mavx2 || echo "no AVX2 here: two moves of 16 bytes are used, and nothing can go wrong"
cat > "$T/p.ln" <<'P'
extern func libc_toupper(c i32) i32 effects io
type S { v u8x32 }
type Two {
    One { s S }
    None
}
func fill(var a S[], c u8) { for i in 0..a.len { a[i] = S(@splat(u8x32, c)) } }
func add(var a S[], b S[]) {
    for i in 0..a.len {
        if i < b.len { a[i].v = a[i].v +% b[i].v }
    }
}
func go(n usize >= 1 and <= 9, c u8) i32 {
    var pad u8[n]
    for i in 0..n { pad[i] = c }
    var a S[n]
    var b S[n]
    var t Two[n]
    fill(var a, c)
    fill(var b, c)
    add(var a, b)
    for i in 0..n { t[i] = Two.One(a[i]) }
    k = n - 1
    v = case t[k] {
        One(s): s.v
        None: @splat(u8x32, 0)
    }
    if v[31] != c +% c or pad[0] != c { return 1 }
    return 0
}
func main() i32 effects io {
    for j in 1..10 {
        k = libc_toupper(j)
        if k < 1 or k > 9 { return 9 }
        if go(k as usize, k as u8) != 0 { return 1 }
    }
    return 0
}
P
./lain "$T/p.ln" -o "$T/p.c" > "$T/txt" 2>&1 || { grep -m3 '^\[E' "$T/txt"; exit 1; }
for cc in "gcc -O0" "gcc -O2" "clang -O0" "clang -O2" "clang -O3"; do
    command -v "${cc%% *}" > /dev/null || continue
    $cc -w $AVX -Dlibc_toupper=toupper -o "$T/x" "$T/p.c" || { echo "$cc does not build it"; bad=1; continue; }
    c=0; for r in $(seq 24); do ( ulimit -c 0; timeout 10 "$T/x" ) > /dev/null 2>&1 || c=$((c+1)); done
    [ $c -eq 0 ] || { echo "$cc $AVX: $c of 24 runs fail"; bad=1; }
done
# elements that 16 bytes suffice for keep the plain call
printf 'func f(n usize >= 1 and <= 9) u8 {\n    var a u8x16[n]\n    a[0] = @splat(u8x16, 3)\n    v = a[0]\n    return v[0]\n}\nfunc main() i32 { return f(2) as i32 }\n' > "$T/q.ln"
./lain "$T/q.ln" -o "$T/q.c" > "$T/txt" 2>&1 && { grep -q '_with_align' "$T/q.c" && { echo "an alignment is said where 16 bytes suffice"; bad=1; }; }
[ $bad -eq 0 ] && echo "runtime_array_aligned: ok"
exit $bad
