#!/usr/bin/env bash
# `q - p` costs what C's own does (no division, no rounding fix for a power of two), and the C builds strictly.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
D="$(mktemp -d)"; trap 'rm -rf "$D"' EXIT
cd "$ROOT" && "$ROOT/lain" tests/unsafe/pointer_arithmetic_pass.ln -o "$D/t.c" >/dev/null 2>&1 || { echo "refused"; exit 1; }
for O in 0 2; do
    gcc -O$O -Werror=incompatible-pointer-types -Werror=int-conversion -fsanitize=address,undefined -o "$D/t" "$D/t.c" 2> "$D/e" ||
        { head -5 "$D/e"; exit 1; }
    "$D/t"; [ $? = 7 ] || { echo "-O$O: a wrong answer"; exit 1; }
done
printf 'func gap(p *u32, q *u32) isize {\n    unsafe { return q - p }\n}\nfunc main() i32 { return 0 }\n' > "$D/g.ln"
"$ROOT/lain" "$D/g.ln" -o "$D/g.c" >/dev/null 2>&1 || { echo "gap refused"; exit 1; }
gcc -O2 -S -o "$D/g.s" "$D/g.c" 2>/dev/null || exit 1
if grep -qE 'cmov|idiv|imul' "$D/g.s"; then echo "the difference is more than a subtraction and a shift"; exit 1; fi
