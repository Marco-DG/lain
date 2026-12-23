#!/usr/bin/env bash
# The bit intrinsics and `~`, `<<%` at odd widths compute at the operand's width on EVERY leg: the
# interpreter, and the emitted C at -O0 and -O2 (bi1, hole 36). The C counted @clz/@ctz/@popcount at
# 32 bits whatever the operand (a u8 promoted, a u64 truncated), and kept a u4 container's spare bits,
# while the interpreter and every proof used the real width. Each program's exit value is pinned.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
LAIN="$ROOT/lain"
D="$(mktemp -d)"; trap 'rm -rf "$D"' EXIT
fail=0
while read -r name want; do
    f="$ROOT/tests/codegen/$name.ln"
    "$LAIN" "$f" -o "$D/p.c" >"$D/out" 2>&1 || { echo "$name: lain refused it"; head -2 "$D/out"; fail=1; continue; }
    ( cd "$ROOT" && timeout 30 "$LAIN" --interpret "$f" >/dev/null 2>&1 ); i=$?
    gcc -w -O0 "$D/p.c" -o "$D/a0" && timeout 30 "$D/a0"; a=$?
    gcc -w -O2 "$D/p.c" -o "$D/a2" && timeout 30 "$D/a2"; b=$?
    if [ "$i" != "$want" ] || [ "$a" != "$want" ] || [ "$b" != "$want" ]; then
        echo "$name: want $want on every leg, got interpreter $i, -O0 $a, -O2 $b"; fail=1
    fi
done <<'TABLE'
bit_width_clz_u8_as_index_pass 5
bit_width_popcount_negative_i8_as_index_pass 5
bit_width_ctz_u64_high_bit_pass 40
bit_width_clz_u8_value_pass 7
bit_width_clz_u16_value_pass 15
bit_width_popcount_i8_value_pass 8
bit_width_clz_u64_value_pass 63
bit_width_popcount_u64_high_bits_pass 8
bit_width_bnot_u4_as_index_pass 5
bit_width_shl_wrap_u4_as_index_pass 5
TABLE
exit $fail
