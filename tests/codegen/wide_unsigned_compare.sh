#!/usr/bin/env bash
# wide_unsigned_compare.sh: `w * h > 4096` compares the exact product in the C too, not its low 64 bits.
#
# A comparison's operands are exact, so a product of two u64 is a 128-bit value. Where the other side is signed (a literal is)
# the C compared both as uint64_t: at w = h = 2^32 the product was 0 there, the guard let the call through, and the index that
# the guard had proved was out of bounds. Each function is run where the low 64 bits give the other answer.
set -u; cd "$(dirname "$0")/../.."
T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT; bad=0
command -v clang > /dev/null || echo "no clang here: only gcc is tested"
cat > "$T/p.ln" <<'P'
N i32 = 4096
func guard(w usize, h usize, b var u8[4096]) i32 {      // the bounds check everybody writes
    if w * h > 4096 { return 7 }
    if w == 0 or h == 0 { return 7 }
    b[h - 1] = 1
    return 1
}
func offset(off u64, n u64) bool { return off + n + 8 > 4096 }
func upto(a u64, n u64) bool { return a + n + 16 <= 4096 }
func named(a u64, b u64) bool { return a * b < N }
func var_side(a u64, b u64, c u32) bool { return a * b < c + 1 }
func odd(a u33, b u33) bool { return a * b >= 4 }
func left(a u64, b u64) bool { return 4 > a * b }
func signed_var(a u64, b u64, c i32) bool { return a * b < c }
func both(a i64, b i64, c i32) bool { return a * b < c }
func main() i32 {
    big u64 = 4294967296                                // big * big is 2^64: its low 64 bits are 0
    top u64 = 0xffffffffffffffff
    var b u8[4096] = [0 for x in 0..4096]
    if guard(4294967296, 4294967296, var b) != 7 { return 1 }
    if guard(64, 64, var b) != 1 { return 2 }
    if !offset(top, 1) or offset(1, 1) { return 3 }
    if upto(top, 1) or !upto(1, 1) { return 4 }
    if named(big, big) or !named(2, 3) { return 5 }
    if var_side(big, big, 5) or !var_side(1, 5, 5) { return 6 }
    if !odd(4294967296, 4294967296) or odd(1, 3) { return 8 }
    if left(big, big) or !left(1, 3) { return 9 }
    if signed_var(big, big, 5) or signed_var(0, 0, -1) or !signed_var(1, 4, 5) { return 10 }
    if both(-1, 1, -1) or !both(-2, 1, -1) or both(4294967296, 4294967296, 5) { return 11 }
    return 0
}
P
./lain "$T/p.ln" -o "$T/p.c" > "$T/txt" 2>&1 || { grep -m3 -A3 '^\[E' "$T/txt"; exit 1; }
for cc in "gcc -O0" "gcc -O2" "clang -O0" "clang -O2"; do
    command -v "${cc%% *}" > /dev/null || continue
    $cc -w -o "$T/x" "$T/p.c" || { echo "$cc does not build it"; bad=1; continue; }
    "$T/x"; rc=$?; [ $rc -eq 0 ] || { echo "$cc: exit $rc, a comparison forgot the high half of a wide value"; bad=1; }
done
./lain "$T/p.ln" --interpret > "$T/txt" 2>&1; rc=$?; [ $rc -eq 0 ] || { echo "interpreter: exit $rc"; tail -2 "$T/txt"; bad=1; }
[ $bad -eq 0 ] && echo "wide_unsigned_compare: ok"
exit $bad
