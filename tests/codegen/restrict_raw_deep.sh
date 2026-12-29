#!/usr/bin/env bash
# A `var` parameter loses `restrict` when another parameter may carry a raw pointer that could
# alias it (tests/codegen/restrict_raw_alias.sh). The question walked the other parameter's type and
# answered "carries none" past 16 levels, so with the pointer 16 levels down `n` was `restrict` and
# -O2 returned 3 where the program says 6. It now walks past the nesting limit (16, LANGUAGE 2.12).
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
LAIN="$ROOT/lain"
D="$(mktemp -d)"; trap 'rm -rf "$D"' EXIT
{
    echo 'type W0 { q *var u32 }'
    for i in $(seq 1 15); do echo "type W$i { w W$((i-1)) }"; done
    echo 'func kept(var n u32, h W15) u32 {'
    echo '    n = 3'
    echo '    six u32 = 6'
    echo "    unsafe { *h$(printf '.w%.0s' $(seq 15)).q = six }"
    echo '    return n'
    echo '}'
    echo 'func main() i32 { return 0 }'
} > "$D/m.ln"
"$LAIN" "$D/m.ln" -o "$D/m.c" >/dev/null 2>&1 || { echo "lain refused the program"; exit 1; }
grep -m1 -E "^[^ ].*[_a-z]kept\(" "$D/m.c" | grep -q 'uint32_t\* restrict' && { echo "kept: n is restrict beside a raw pointer 16 levels down"; exit 1; }
exit 0
