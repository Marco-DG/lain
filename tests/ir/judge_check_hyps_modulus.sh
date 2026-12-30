#!/usr/bin/env bash
# judge_check_hyps_modulus.sh — --check-hyps calls a WRONG MODULUS false (judge_vc_driver.c's
# hk_cons). `x <<% k` is stated as r = 2^k*x - 2^w*z, z some integer, whose recipe is
# (2^k*x - r) / 2^w. With 2^(w+1) in its place that quotient is no integer on a run that wraps an
# odd number of times: no z satisfies the equality, yet the hypothesis was counted "not evaluable"
# and never called false. The generator is mutated in a copy; the tree's own must say false=0.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT
cat > "$T/wrap.ln" <<'LN'
func f(x u8) i32 {
    t = x <<% 1
    return t as i32 + 1
}
func main() i32 {
    return f(200) - 145
}
LN
line='                    __int128 M = (__int128)1 << w;'
[ "$(grep -cxF "$line" "$ROOT/src/judge/gen.h")" = 1 ] || { echo "gen.h's shl.wrap modulus is not one line any more: update this test"; exit 1; }
mkdir -p "$T/m" && cp -r "$ROOT/src" "$T/m/src"
sed -i 's/^                    __int128 M = (__int128)1 << w;$/                    __int128 M = (__int128)1 << (w + 1);/' "$T/m/src/judge/gen.h"
gcc -std=c99 -O1 -w -o "$T/good" "$ROOT/src/tools/judge_vc_driver.c" -I "$ROOT/src" || { echo "judge_vc_driver does not build"; exit 1; }
gcc -std=c99 -O1 -w -o "$T/bad" "$T/m/src/tools/judge_vc_driver.c" -I "$T/m/src" || { echo "the mutant does not build"; exit 1; }
(cd "$T" && timeout 120 ./good wrap.ln --check-hyps > good.txt 2>&1; timeout 120 ./bad wrap.ln --check-hyps > bad.txt 2>&1)
g=$(grep '^SUMMARY' "$T/good.txt" | grep -oE ' false=[0-9]+' | cut -d= -f2)
[ "$g" = 0 ] || { echo "the generator's own modulus is called false (false=${g:-none})"; exit 1; }
# the hypothesis itself, not a claim it lets the finder make
grep -qE '^FALSE .*\(def %v[0-9]+ shl\.wrap\)' "$T/bad.txt" || { echo "a modulus of 2^(w+1) is not called false:"; grep '^SUMMARY' "$T/bad.txt" | cut -c1-120; exit 1; }
echo "ok"
