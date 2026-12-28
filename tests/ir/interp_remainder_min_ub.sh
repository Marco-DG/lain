#!/usr/bin/env bash
# I.185: C makes `a % b` undefined when `a / b` is not representable (C11 6.5.5p6), so
# INT64_MIN % -1 traps natively (SIGFPE on x86). The interpreter computed it in 128 bits, got 0,
# and ran on: the oracle missed undefined behaviour the native program dies on. It must stop,
# naming the remainder. Until uw1 `unsafe` waived the division's proofs and the interpreter stopped
# there as undefined behaviour (exit 96); the program is refused now (E015, E086), so it runs under
# --check-contracts, which runs a refused program and stops at the proof it lacks (exit 99).
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
D="$(mktemp -d)"; trap 'rm -rf "${D:?}"' EXIT
cat > "$D/rem.ln" <<'LN'
func f(x i64, y i64) i64 {
    var r i64 = 0
    r = x % y
    return r
}
func main() i32 {
    r = f(-9223372036854775807 - 1, -1)
    return 0
}
LN
out=$(cd "$D" && "$ROOT/lain" --check-contracts rem.ln 2>&1); rc=$?
[ $rc -eq 99 ] || { echo "expected exit 99 (a failed proof), got $rc: $out"; exit 1; }
echo "$out" | grep -q "remainder of the type's minimum by -1" || { echo "wrong message: $out"; exit 1; }
exit 0
