#!/usr/bin/env bash
# The C of `&` on an array has no pointer of another type: gcc 14 refuses what gcc 13 warns about.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
D="$(mktemp -d)"; trap 'rm -rf "$D"' EXIT
cd "$ROOT" && "$ROOT/lain" tests/unsafe/address_of_array_pass.ln -o "$D/t.c" >/dev/null 2>&1 || { echo "refused"; exit 1; }
for O in 0 2; do
    gcc -O$O -Werror=incompatible-pointer-types -Werror=int-conversion -fsanitize=address,undefined -o "$D/t" "$D/t.c" 2> "$D/e" ||
        { head -5 "$D/e"; exit 1; }
    "$D/t"; [ $? = 7 ] || { echo "-O$O: a wrong answer"; exit 1; }
done
