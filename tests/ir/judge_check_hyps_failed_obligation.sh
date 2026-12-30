#!/usr/bin/env bash
# judge_check_hyps_failed_obligation.sh — what --check-hyps does once an obligation is false in the
# run (judge_vc_driver.c's hk_owed). `x as Small`, Small a u8 <= 3, gives 70, and the interpreter stops
# there: the obligation is reported and nothing is called false. Whatever the interpreter does not stop
# at runs on, and the facts then named are false ones of a program the prover refuses already: those
# after an obligation the judge does not prove are set aside. To run on, two of the three drivers here
# have an interpreter without that stop (in a copy). Two things must still be called false, and a
# generator that states half of a type's maximum as a fact and owes the whole (a mutant) shows both:
#   - a wrong fact at or before the obligation that fails;
#   - an obligation the judge PROVES and the run breaks, in a program refused for something else.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT
cat > "$T/fact.ln" <<'LN'
type Small = u8 <= 3
func get(x u16) Small { return (x as% u8) as Small }
func main() i32 {
    t i32[4] = [1, 2, 3, 4]
    return t[get(40006)]
}
LN
cat > "$T/proof.ln" <<'LN'
type Small = u8 <= 3
type Big = u16 <= 40000
func big(x u16) Big { return x as Big }
func get(x u16) Small { return (x as% u8) as Small }
func main() i32 {
    t i32[4] = [1, 2, 3, 4]
    b = big(50000)
    return t[get(6)]
}
LN
line='    jb_range(B, x, &r, os);'
[ "$(grep -cxF "$line" "$ROOT/src/judge/gen.h")" = 1 ] || { echo "gen.h's type fact is not stated on one line any more: update this test"; exit 1; }
stop='    if (it_admits(rt, x, NULL)) return;'
[ "$(grep -cxF "$stop" "$ROOT/src/ir/interp.h")" = 1 ] || { echo "interp.h's stop at a refined result is not one line any more: update this test"; exit 1; }
mkdir -p "$T/g" "$T/m" && cp -r "$ROOT/src" "$T/g/src"
sed -i 's/^    if (it_admits(rt, x, NULL)) return;$/    return;/' "$T/g/src/ir/interp.h"
cmp -s "$ROOT/src/ir/interp.h" "$T/g/src/ir/interp.h" && { echo "the interpreter that goes on is the interpreter itself"; exit 1; }
cp -r "$T/g/src" "$T/m/src"
sed -i 's/^    jb_range(B, x, &r, os);$/    r.hi = r.hi > 1 ? r.hi \/ 2 : r.hi; jb_range(B, x, \&r, os);/' "$T/m/src/judge/gen.h"
cmp -s "$ROOT/src/judge/gen.h" "$T/m/src/judge/gen.h" && { echo "the mutant is the generator itself"; exit 1; }
gcc -std=c99 -O0 -w -o "$T/real" "$ROOT/src/tools/judge_vc_driver.c" -I "$ROOT/src" || { echo "judge_vc_driver does not build"; exit 1; }
gcc -std=c99 -O0 -w -o "$T/good" "$T/g/src/tools/judge_vc_driver.c" -I "$T/g/src" || { echo "the driver that goes on does not build"; exit 1; }
gcc -std=c99 -O0 -w -o "$T/bad" "$T/m/src/tools/judge_vc_driver.c" -I "$T/m/src" || { echo "the mutant does not build"; exit 1; }
cd "$T" || exit 1
for b in real good bad; do for p in fact proof; do timeout 120 ./$b $p.ln --check-hyps > $b.$p.txt 2>&1; done; done
fail() { echo "$1"; grep -E '^(FALSE|OBLIGATION|SUMMARY)' "$2" | cut -c1-160 | head -4; exit 1; }
for p in fact proof; do
    grep -q '^FALSE' real.$p.txt && fail "$p.ln: the run ends at the obligation that fails, and a fact is called false" real.$p.txt
    grep -q '^OBLIGATION FAILED, not proved: ' real.$p.txt || fail "$p.ln: the obligation the run ends at is not reported" real.$p.txt
    grep -q 'PROOF FAILED at .*: a result of a refined type is ' real.$p.txt || fail "$p.ln: the run does not end at the refined cast" real.$p.txt
    grep -q '^FALSE' good.$p.txt && fail "$p.ln: a fact after the obligation that fails is called false" good.$p.txt
    grep -q '^OBLIGATION FAILED, not proved: ' good.$p.txt || fail "$p.ln: the obligation that fails is not reported" good.$p.txt
    grep -qE '^SUMMARY.* after-failure=[1-9]' good.$p.txt || fail "$p.ln: the facts set aside are not counted" good.$p.txt
done
grep -qE '^FALSE .*\(type %v[0-9]+ u16\)' bad.fact.txt || fail "a wrong fact before the obligation that fails is not called false" bad.fact.txt
grep -q '^FALSE .* goal (an obligation the judge PROVES)' bad.proof.txt || fail "a false proof in a refused program is not called false" bad.proof.txt
echo "ok"
