#!/usr/bin/env bash
# judge_finder_loop_frame.sh — a loop header gets no candidate pairing its versions with a cell the
# loop neither writes nor reads (finder.h's fd_loop_reads): that cell is fixed across the loop, and
# its claims are its own header's, which the generator states wherever its version appears. Four
# sequential counting loops whose counters are all read after the last (so fd_claim_dead keeps
# them) proposed every earlier counter's pairs at every later header: 50e6 operations, 14 s, and
# 6 loops 152e6. Here the finder's cap is 30e6 (judge_vc_driver --finder-work): the four loops
# stay under it (20.6e6) and every obligation is proved.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT
gcc -std=c99 -O2 -w -o "$T/jvc" "$ROOT/src/tools/judge_vc_driver.c" -I "$ROOT/src" || { echo "judge_vc_driver does not build"; exit 1; }
{ echo 'func main() i32 {'
  for n in 0 1 2 3; do
    printf '    var n%s i32 = 0\n    var last%s u32 = 0\n    for k in 0 as u32..10 as u32 {\n' $n $n
    printf '        n%s = n%s +%% 1\n        last%s = k\n    }\n' $n $n $n
  done
  echo '    return n0 +% n1 +% n2 +% n3'
  echo '}'; } > "$T/loops.ln"
out=$(cd "$T" && timeout 120 ./jvc loops.ln --judge --finder-work=30000000 2>&1); rc=$?
[ $rc -ne 124 ] || { echo "four sequential loops ran past 120 s"; exit 1; }
echo "$out" | grep -q '^# finder work=[0-9]* out=0$' || { echo "four sequential loops ran out of a 30e6 cap:"; echo "$out" | grep '^#'; exit 1; }
echo "$out" | grep -q 'not-implied=0 outside=0 budget=0 capacity=0 solver-bug=0 uncertified=0 refused=0' \
    || { echo "four sequential loops: an obligation is not proved:"; echo "$out" | grep '^#'; exit 1; }
echo "ok"
