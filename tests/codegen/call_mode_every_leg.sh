#!/usr/bin/env bash
# Modes written where they are taken (cm1), run on every leg: the interpreter, and the emitted C at
# -O0 and -O2 must give each program's exit value.
#  - `mov` in a case expression's arms: the arm's place is given up and the case yields its value (3);
#  - `var x` lent inside a comprehension, an array literal and `@likely`, which the old call-site walk
#    never visited (hole 42): x counts 5 calls, then +10 (18);
#  - `mov` into an array literal's elements, which initialise their slots as a constructor's arguments do (7).
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
LAIN="$ROOT/lain"
D="$(mktemp -d)"; trap 'rm -rf "$D"' EXIT
rc=0
for pair in call_mode_mov_in_case_arms_pass:3 call_mode_var_in_nested_positions_pass:18 call_mode_mov_into_array_literal_pass:7; do
    name=${pair%%:*}; want=${pair##*:}
    f="$ROOT/tests/ownership/$name.ln"
    "$LAIN" "$f" -o "$D/p.c" >"$D/out" 2>&1 || { echo "$name: lain refused it"; head -2 "$D/out"; rc=1; continue; }
    ( cd "$ROOT" && timeout 30 "$LAIN" --interpret "$f" >/dev/null 2>&1 ); i=$?
    gcc -w -O0 "$D/p.c" -o "$D/a0" && timeout 30 "$D/a0"; a=$?
    gcc -w -O2 "$D/p.c" -o "$D/a2" && timeout 30 "$D/a2"; b=$?
    [ "$i" = "$want" ] && [ "$a" = "$want" ] && [ "$b" = "$want" ] && continue
    echo "$name: want $want on every leg, got interpreter $i, -O0 $a, -O2 $b"; rc=1
done
exit $rc
