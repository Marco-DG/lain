#!/usr/bin/env bash
# judge_proof_too_large.sh: a proof past the kernel's limits (a count of levels and steps, never a time) is
# refused at its place as too large: exit 1 with the obligation's code, not an internal error, and not
# "false". No real proof comes near the limit, so a compiler is built here that allows no branch at all.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT
cat > "$T/p.ln" <<'LN'
func f(x i32) i32 {
    if x != 3 {
        return 10 / (x - 3)
    }
    return 0
}
func main() i32 { return f(3) }
LN
[ "$(grep -c '^#define J_MAX_DEPTH 256$' "$ROOT/src/judge/format.h")" = 1 ] || { echo "J_MAX_DEPTH is not defined as it was: update this test"; exit 1; }
cp -r "$ROOT/src" "$T/src"; sed -i 's/^#define J_MAX_DEPTH 256$/#define J_MAX_DEPTH 0/' "$T/src/judge/format.h"
gcc -std=c99 -O0 -w -o "$T/small" "$T/src/frontends/lain/main.c" -I "$T/src" || { echo "the compiler does not build"; exit 1; }
(cd "$T" && "$ROOT/lain" p.ln -o p.c > own.txt 2>&1); rc=$?
[ $rc -eq 0 ] || { echo "with the limit as it is the program is refused (exit $rc):"; cat "$T/own.txt"; exit 1; }
(cd "$T" && ./small p.ln -o p.c > small.txt 2>&1); rc=$?
[ $rc -eq 1 ] || { echo "a proof too large: exit $rc, expected 1:"; cat "$T/small.txt"; exit 1; }
grep -q '^\[E015\] Error Ln 3' "$T/small.txt" && grep -q "the proof is too large for the prover here" "$T/small.txt" || { echo "wrong message:"; cat "$T/small.txt"; exit 1; }
echo "ok"
