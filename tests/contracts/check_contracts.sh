#!/usr/bin/env bash
# --check-contracts (USAGE.md, spec 12): the program runs even when it is refused, and the first
# contract that does not hold on the run stops it with CONTRACT FAILED (exit 95), naming the clause.
# An accepted program runs as under --interpret, every contract checked, its own exit status kept.
cd "$(dirname "$0")/../.." || exit 2
LAIN=./lain
[ -x "$LAIN" ] || { echo "no ./lain"; exit 2; }
bad=0
expect_fail() {   # file, clause text
    out=$("$LAIN" "$1" --check-contracts 2>&1); rc=$?
    if [ $rc -ne 95 ] || ! echo "$out" | grep -q "CONTRACT FAILED.*$2"; then
        echo "check-contracts: $1: exit $rc, expected 95 and '$2'"; echo "$out" | tail -3; bad=1
    fi
}
expect_fail tests/contracts/runtime_requires_fail.ln "a \`requires\` does not hold at this call"
expect_fail tests/contracts/runtime_ensures_fail.ln "an \`ensures\` does not hold at this return"
expect_fail tests/contracts/runtime_invariant_fail.ln "a loop invariant is not kept"
expect_fail tests/contracts/requires_index_not_established_fail.ln "a \`requires\` does not hold at this call"
expect_fail tests/contracts/forall_false_assert_fail.ln "first failing value of its \`forall\`: 2"
expect_fail tests/contracts/forall_nested_range_fail.ln "first failing value of its \`forall\`: 1"
expect_fail tests/contracts/forall_invariant_fill_fail.ln "a loop invariant is not kept.*: 5)"
out=$("$LAIN" tests/contracts/requires_index_guarded_pass.ln --check-contracts 2>&1); rc=$?
[ $rc -eq 0 ] && [ "$out" = "16" ] || { echo "check-contracts: requires_index_guarded_pass: exit $rc, output '$out'"; bad=1; }
out=$("$LAIN" tests/contracts/requires_field_pass.ln --check-contracts 2>&1); rc=$?
[ $rc -eq 0 ] && [ "$out" = "7 7" ] || { echo "check-contracts: requires_field_pass: exit $rc, output '$out'"; bad=1; }
out=$("$LAIN" tests/contracts/invariant_total_pass.ln --check-contracts 2>&1); rc=$?
[ $rc -eq 0 ] && [ "$out" = "8589934597" ] || { echo "check-contracts: invariant_total_pass: exit $rc, output '$out'"; bad=1; }
exit $bad
