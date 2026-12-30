#!/usr/bin/env bash
# judge_check_zero_byte.sh: judge_check refuses a file with a zero byte. The text ended there for it: of
# two questions with a zero byte between them, the second with no proof, it said `vcs=1 implied=1`, exit 0.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
D="$(mktemp -d)"; trap 'rm -rf "${D:?}"' EXIT
gcc -std=c99 -O1 -w -o "$D/jc" "$ROOT/src/tools/judge_check.c" -I "$ROOT/src" || exit 1
vc() { printf 'vc f 0 bb0.%s assume 0\n  var x\n  hyp h1 a : 1*x <= %s\n  goal 1*x <= 0\nend\n' "$1" "$2"; }
cert() { printf 'cert f 0 bb0.%s assume 0 v1\n  f1 = lin 1*h1 + 1*g\n  close f1\nend\nwork 1 0 0\n' "$1"; }
one() { "$D/jc" "$D/$1" "$D/$2" > "$D/out" 2>&1; rc=$?; [ $rc -eq "$3" ] || { echo "$4: exit $rc, expected $3:"; cat "$D/out"; exit 1; }; }
vc 1 0 > "$D/v1"; cert 1 > "$D/a1"; vc 2 5 > "$D/v2"; cert 2 > "$D/a2"
cat "$D/v1" "$D/v2" > "$D/vs"; cat "$D/a1" "$D/a2" > "$D/as"
{ cat "$D/v1"; printf '\0'; cat "$D/v2"; } > "$D/vz"; { cat "$D/a1"; printf '\0'; cat "$D/a2"; } > "$D/az"
one v1 a1 0 "a question proved"
one vs as 1 "two questions, the second certificate wrong"
one vz az 2 "a zero byte in both files"
grep -q "zero byte" "$D/out" || { echo "wrong message:"; cat "$D/out"; exit 1; }
one vz a1 2 "a zero byte in the questions"
one v1 az 2 "a zero byte in the answers"
exit 0
