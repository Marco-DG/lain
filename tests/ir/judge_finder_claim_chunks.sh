#!/usr/bin/env bash
# judge_finder_claim_chunks.sh — a block's candidates whose claim VCs do not fit the generator's
# region are asked in halves (finder.h's fd_bound_chunks), down to one, instead of none. A header
# whose candidates did not fit got NO claim, its plain bounds included: Keccak-f[1600]'s
# `var b u64[25] = [0 for i in 0..25]` lost `i <= 24` past 21 stores into b in its rounds' loop,
# and `b[i] = 0` was E085. Here judge_module's region is made small (judge_vc_driver
# --judge-region=N, a quarter of it the generator's) so that a comprehension and a loop of eight
# stores overflow it: halved, every obligation is proved; asked whole, two are not.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT
gcc -std=c99 -O2 -w -o "$T/jvc" "$ROOT/src/tools/judge_vc_driver.c" -I "$ROOT/src" || { echo "judge_vc_driver does not build"; exit 1; }
{ echo 'func f(var a u64[8]) {'
  echo '    var b u64[8] = [0 for i in 0..8]'
  echo '    for round in 0..4 {'
  for k in 0 1 2 3 4 5 6 7; do printf '        b[%s] = a[%s]\n' $k $(( (k + 1) % 8 )); done
  echo '        a[0] = b[1]'
  echo '    }'
  echo '}'
  echo 'func main() i32 {'
  echo '    var a u64[8] = [1, 2, 3, 4, 5, 6, 7, 8]'
  echo '    f(var a)'
  echo '    if a[0] == 6 { return 0 }'
  echo '    return 1'
  echo '}'; } > "$T/chunks.ln"
out=$(cd "$T" && timeout 300 ./jvc chunks.ln --judge --judge-region=16000000 2>&1); rc=$?
[ $rc -ne 124 ] || { echo "the program ran past 300 s"; exit 1; }
echo "$out" | grep -q '^# judge region=16000000$' || { echo "judge_vc_driver took no --judge-region:"; echo "$out" | tail -3; exit 1; }
echo "$out" | grep -q 'not-implied=0 outside=0 budget=0 capacity=0 solver-bug=0 uncertified=0 refused=0' \
    || { echo "an obligation is not proved in a 16e6-byte region:"; echo "$out" | grep '^#'; exit 1; }
echo "ok"
