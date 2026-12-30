#!/usr/bin/env bash
# judge_no_goal_reached.sh: a proof that never names its goal is one from hypotheses that contradict each
# other: code that never runs, or a false hypothesis. --judge marks it `no-goal`, --check-hyps --reached
# names the obligations a run comes to, and one in both lists is a false hypothesis. In a tree with a
# constant stated 300 too high both lists must share one; in the tree's own, none, though dead code has some.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT
cat > "$T/p.ln" <<'LN'
func f(x i32) i32 {
    a i32[4] = [1, 2, 3, 4]
    if x > 5 {
        if x < 3 { return a[x] }
    }
    return 0
}
func g(x i64 >= 0) i64 {
    if x == 0 { return 0 }
    return x % -1
}
func main() i32 {
    a i32[4] = [1, 2, 3, 4]
    i u8 = 2
    if g(7) != 0 { return 1 }
    return f(4) + a[i] - 3
}
LN
line='            jb_defk(B, x, NULL, 0, jg_const(d), jb_str(B, "def %%v%lld const", id, 0, 0));'
[ "$(grep -cxF "$line" "$ROOT/src/judge/gen.h")" = 1 ] || { echo "gen.h's constant is not stated in one line any more: update this test"; exit 1; }
mkdir -p "$T/m" && cp -r "$ROOT/src" "$T/m/src"
sed -i 's/^            jb_defk(B, x, NULL, 0, jg_const(d), jb_str/            jb_defk(B, x, NULL, 0, jg_const(d) + 300, jb_str/' "$T/m/src/judge/gen.h"
gcc -std=c99 -O1 -w -o "$T/good" "$ROOT/src/tools/judge_vc_driver.c" -I "$ROOT/src" || { echo "judge_vc_driver does not build"; exit 1; }
gcc -std=c99 -O1 -w -o "$T/bad" "$T/m/src/tools/judge_vc_driver.c" -I "$T/m/src" || { echo "the mutant does not build"; exit 1; }
both() {
    (cd "$T" && timeout 120 "./$1" p.ln --judge > "$1.j" 2>/dev/null; timeout 120 "./$1" p.ln --check-hyps --reached > /dev/null 2> "$1.e")
    awk '/^v1 / && $7 == "proved" && / no-goal$/ { print $2, $3, $4, $5, $6 }' "$T/$1.j" | sort -u > "$T/$1.n"
    awk '/^REACHED / { print $2, $3, $4, $5, $6 }' "$T/$1.e" | sort -u > "$T/$1.r"
    comm -12 "$T/$1.n" "$T/$1.r" | wc -l
}
b=$(both bad); g=$(both good)
[ "$b" -ge 1 ] || { echo "a constant stated 300 too high gives no proof from contradictory hypotheses at a point the run comes to"; cat "$T/bad.j"; exit 1; }
[ "$g" = 0 ] || { echo "the generator's own facts contradict each other where the run comes:"; comm -12 "$T/good.n" "$T/good.r"; exit 1; }
grep -q ' bounds\.hi ' "$T/good.n" || { echo "a[x] under x > 5 and x < 3 is not marked no-goal:"; cat "$T/good.j"; exit 1; }
# x = MIN is the remainder's premise, and x >= 0 refutes it: no goal needed, though the run divides there
grep -q ' divovf ' "$T/good.n" || { echo "x % -1 under x >= 0 is not marked no-goal:"; cat "$T/good.j"; exit 1; }
[ -s "$T/good.r" ] || { echo "the run comes to no obligation"; exit 1; }
echo "ok"
