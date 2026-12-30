#!/usr/bin/env bash
# array_copied_whole.sh — tests/memory/array_copied_whole_pass.ln gives 0, compiled at -O0 and at -O2 and
# interpreted; and a copy of 4096 elements is one copy in the C, compiled in under 2 s of CPU.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT
F="$ROOT/tests/memory/array_copied_whole_pass.ln"
"$ROOT/lain" "$F" -o "$T/a.c" > "$T/log" 2>&1 || { echo "does not compile:"; head -5 "$T/log"; exit 1; }
for o in -O0 -O2; do
    gcc -std=c99 $o -w -o "$T/a" "$T/a.c" || { echo "gcc $o refuses the C"; exit 1; }
    "$T/a"; rc=$?; [ $rc = 0 ] || { echo "$o: main returned $rc, expected 0"; exit 1; }
done
"$ROOT/lain" "$F" --interpret -o "$T/i.c" > "$T/log" 2>&1; rc=$?
[ $rc = 0 ] || { echo "interpreted: $rc, expected 0"; tail -3 "$T/log"; exit 1; }
prlimit --cpu=2 "$ROOT/lain" "$ROOT/tests/memory/array_copied_4096_pass.ln" -o "$T/b.c" > "$T/log" 2>&1; rc=$?
[ $rc = 0 ] || { echo "4096 elements: exit $rc"; tail -3 "$T/log"; exit 1; }
n=$(grep -c "memmove(v[0-9]*, v[0-9]*, 4096" "$T/b.c")
[ "$n" = 1 ] || { echo "4096 elements: $n whole copies in the C, expected 1"; exit 1; }
echo ok
