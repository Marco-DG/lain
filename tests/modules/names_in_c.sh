#!/usr/bin/env bash
# What the C calls a name that two modules have, and that each call reaches the right one there:
#   1. `area` of the program and of module `geom`: lain_f_area and lain_f_geom__area, a generic one's
#      instance included. A type of a module `Vec` does not become a name the compiler gives (`Vec_...`);
#   2. `b_c` of module `a` and `c` of module `a_b`, their constant tables, and an extern `a_b_c`;
#   3. what is computed at compile time.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
LAIN="$ROOT/lain"
D="$(mktemp -d)"; trap 'rm -rf "${D:?}"' EXIT
cd "$D" || exit 1
run() {                                      # run NAME WANT: the C and the interpreter both exit WANT
    "$LAIN" "$1.ln" -o "$1.c" > o.txt 2>&1 || { echo "$1: not compiled"; cat o.txt; exit 1; }
    ${CC:-gcc} -std=gnu11 -w "$1.c" $3 -o "$1.bin" > o.txt 2>&1 || { echo "$1: the C does not build"; head -5 o.txt; exit 1; }
    ./"$1.bin"; local r=$?; [ $r = "$2" ] || { echo "$1: exit $r, not $2"; exit 1; }
    [ -n "$3" ] && return                    # calls C the interpreter does not have
    "$LAIN" "$1.ln" --interpret > o.txt 2>&1; r=$?; [ $r = "$2" ] || { echo "$1: --interpret exits $r, not $2"; exit 1; }
}
cat > geom.ln <<'LN'
func area(x i32) i32 { return x +% 1 }
func same(T type, x T) T { return x }
func twice(x i32) i32 { return area(same(x)) }
LN
cat > one.ln <<'LN'
import geom
func area(x i32) i32 { return x +% 20 }
func same(x i32) i32 { return x }
func main() i32 { return area(same(1)) +% geom.area(geom.twice(2)) +% geom.same(3) }
LN
run one 28 ""
for n in lain_f_area lain_f_geom__area lain_f_geom__same_i32; do
    grep -q " $n(" one.c || { echo "1: no function $n in the C"; exit 1; }
done
printf 'type File { n i32 }\nfunc open(n i32) File { return File(n) }\nfunc size(f File) i32 { return f.n }\n' > Vec.ln
cat > vec.ln <<'LN'
import Vec
type File { a i32, b i32 }
func main() i32 {
    f = File(1, 2)
    return f.a +% f.b +% Vec.size(Vec.open(4))
}
LN
run vec 7 ""
cat > a.ln <<'LN'
b_x i32[4] = [1, 1, 1, 1]
func b_c() i32 { return 1 }
func b_t(k usize in 0..4) i32 { return b_x[k] }
LN
cat > a_b.ln <<'LN'
x i32[4] = [2, 2, 2, 2]
func c() i32 { return 2 }
func t(k usize in 0..4) i32 { return x[k] }
LN
cat > two.ln <<'LN'
import a
import a_b
K = a.b_c() * 10 + a_b.c()
func pick(k usize in 0..4) i32 { return a.b_t(k) *% 10 +% a_b.t(k) }
func main() i32 {
    if K != 12 { return 1 }
    if a.b_c() *% 10 +% a_b.c() != 12 { return 2 }
    return pick(1)
}
LN
run two 12 ""
cat > ext.ln <<'LN'
import a
extern func a_b_c() i32 effects io
func main() i32 effects io { return a.b_c() *% 10 +% a_b_c() }
LN
printf 'int a_b_c(void) { return 7; }\n' > their.c
run ext 17 their.c
exit 0
