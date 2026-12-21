#!/usr/bin/env bash
# determinism_gate.sh: the compiler's output is a function of its input (local/research/vx/STUDY.md
# N5). Each tests/**/*.ln is compiled twice and the two runs must agree byte for byte: the exit
# status, everything printed (diagnostics included, not only their codes), and the emitted C.
#
#   run A: ./lain as it is (address-space layout randomized, the caller's environment);
#   run B: setarch -R (no randomization), MALLOC_PERTURB_=165 (glibc fills each malloc'd block
#          with 0x5a and each freed one with 0xa5), and 4 KiB more environment (the stack moves).
#
# So a difference means the output depends on something other than the program: an address (a
# pointer hashed, compared or printed), memory read before it is written, a freed block read
# again, the stack layout, or an order that comes from any of those. The stack bound's two-pass
# workflow and `par`'s "byte-identical to the sequential build" both rely on the absence of all of
# these (STUDY.md §4.2). A refused program counts too: its diagnostics must not depend on them.
#
# WHAT IT CANNOT SEE: a dependence on the time, the machine, the build, or anything both runs
# share (one binary, one environment otherwise, one cwd). The two runs are one sample each.
#
# Each compile gets 60 CPU-seconds (judge_gate.sh's lim). A run killed by that limit in one run
# but not in the other is a load artifact, not a difference: it is compiled again, both runs, once.
set -u
cd "$(cd "$(dirname "$0")/../.." && pwd)"
[ -x ./lain ] || { echo "build first: make"; exit 2; }
command -v setarch > /dev/null || { echo "setarch missing (util-linux)"; exit 2; }
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
J="${LAIN_GATE_JOBS:-$(nproc)}"
PAD=$(printf 'x%.0s' $(seq 4096))
export PAD
cat > "$T/one.sh" <<'SH'
# one.sh OUTDIR FILE...: compile each FILE as run A and run B; print one line per FILE:
# "same F", "differs F: what", or "limit F" (a run hit the CPU limit)
o="$1"; shift
lim() { local n="$1"; shift; timeout -s KILL $((n * 5)) prlimit --cpu="$n" "$@"; }
for f in "$@"; do
  b="$o/$(printf '%s' "$f" | tr '/' '_')"
  lim 60 ./lain "$f" -o "$b.a.c" > "$b.a.out" 2>&1; ra=$?
  lim 60 env MALLOC_PERTURB_=165 LAIN_DET_PAD="$PAD" setarch "$(uname -m)" -R ./lain "$f" -o "$b.b.c" > "$b.b.out" 2>&1; rb=$?
  if [ $ra -eq 137 ] || [ $rb -eq 137 ]; then echo "limit $f"; rm -f "$b".*; continue; fi
  w=""
  [ $ra -eq $rb ] || w="$w exit $ra vs $rb;"
  cmp -s "$b.a.out" "$b.b.out" || w="$w the printed output differs;"
  if [ -f "$b.a.c" ] || [ -f "$b.b.c" ]; then cmp -s "$b.a.c" "$b.b.c" 2>/dev/null || w="$w the C differs;"; fi
  if [ -z "$w" ]; then echo "same $f"; rm -f "$b".*; else echo "differs $f:$w"; fi
done
SH
mkdir -p "$T/o"
find tests -name '*.ln' -type f | sort > "$T/list"
n=$(wc -l < "$T/list")
xargs -a "$T/list" -d '\n' -n 16 -P "$J" bash "$T/one.sh" "$T/o" > "$T/res"
# a run that hit the limit: both runs again, one file at a time
grep '^limit ' "$T/res" | cut -d' ' -f2- > "$T/again"
if [ -s "$T/again" ]; then
  grep -v '^limit ' "$T/res" > "$T/res2"
  xargs -a "$T/again" -d '\n' -n 1 bash "$T/one.sh" "$T/o" >> "$T/res2"
  mv "$T/res2" "$T/res"
fi
ns=$(grep -c '^same ' "$T/res"); nd=$(grep -c '^differs ' "$T/res"); nl=$(grep -c '^limit ' "$T/res")
echo "=================================================================="
echo "determinism gate: $n programs, each compiled twice (ASLR on / off + MALLOC_PERTURB_ + env)"
echo "  identical exit, output and C       : $ns"
echo "  something differs                  : $nd   <- must stay 0"
echo "  hit the CPU limit twice            : $nl   <- must stay 0"
[ "$nd" -gt 0 ] && { echo "── differs (first 10):"; grep '^differs ' "$T/res" | head -10
  echo "   by hand: ./lain F -o a.c > a.out 2>&1; MALLOC_PERTURB_=165 setarch $(uname -m) -R ./lain F -o b.c > b.out 2>&1"
  echo "   then cmp a.c b.c; diff a.out b.out (and valgrind ./lain F for a read of unwritten memory)"; }
[ "$nl" -gt 0 ] && { echo "── over the limit:"; grep '^limit ' "$T/res" | head -10; }
echo "=================================================================="
[ $((ns + nd + nl)) -eq "$n" ] || { echo "only $((ns + nd + nl)) of $n programs reported: the gate did not judge the corpus"; exit 1; }
[ "$n" -ge 1000 ] || { echo "only $n programs: the gate is not judging the corpus"; exit 1; }
[ "$nd" -eq 0 ] && [ "$nl" -eq 0 ]
