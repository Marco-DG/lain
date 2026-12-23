#!/usr/bin/env bash
# A call that returns `var T`, used where a T value is taken, is READ THROUGH on every leg: the
# interpreter, and the emitted C at -O0 and -O2 (rv1, hole 34). It yielded the address and the
# conversion to T was silent, so the address was used as the value. Each exit value is pinned.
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
var_result_into_typed_local_pass 3
var_result_as_shared_arg_pass 3
var_result_as_index_pass 3
var_result_field_read_pass 4
var_result_field_write_pass 9
var_result_as_operand_pass 7
var_result_into_typed_struct_pass 5
var_result_as_ctor_field_pass 0
TABLE
exit $fail
