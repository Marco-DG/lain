#!/usr/bin/env bash
# A type pun inside `unsafe` reads the same at every optimisation level (strict_alias_*_pass.ln).
# The suite's oracle builds a program's C at gcc's default -O0, where type-based alias analysis is
# off, so it cannot see a pun that -O2 miscompiles: `*p = 1; *q = 0.0; return *p` (pun_i32)
# returned the 1 it had stored. This builds each program with the recipe LANGUAGE.md §13.3 documents less its
# belt-and-braces -fno-strict-aliasing (the C must not need it), at -O0 to -O3 and -Os, with clang
# -O2 too where clang is installed, and compares every run with the program's .expected.
cd "$(dirname "$0")/../.." || exit 2
LAIN=./lain
[ -x "$LAIN" ] || { echo "no ./lain"; exit 2; }
D=$(mktemp -d); trap 'rm -rf "$D"' EXIT
bad=0
for t in tests/unsafe/strict_alias_pun_pass tests/unsafe/strict_alias_bytes_pass; do
    "$LAIN" "$t.ln" -o "$D/out.c" > "$D/lain.err" 2>&1 || { echo "$t.ln refused"; cat "$D/lain.err"; bad=1; continue; }
    builds="gcc:-O0 gcc:-O1 gcc:-O2 gcc:-O3 gcc:-Os"
    command -v clang > /dev/null 2>&1 && builds="$builds clang:-O2"
    for b in $builds; do
        cc=${b%%:*} lvl=${b#*:}
        if ! "$cc" "$lvl" "$D/out.c" -o "$D/prog" -Dlibc_printf=printf -Dlibc_puts=puts -w 2> "$D/cc.err"; then
            echo "$t: $cc $lvl rejected the C: $(head -1 "$D/cc.err")"; bad=1; continue
        fi
        timeout 10 "$D/prog" > "$D/run.out" 2> /dev/null
        diff -q "$D/run.out" "$t.expected" > /dev/null || { echo "$t: $cc $lvl printed"; cat "$D/run.out"; bad=1; }
    done
done
exit $bad
