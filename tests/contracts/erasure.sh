#!/usr/bin/env bash
# Contracts are erased (spec 12, src/ir/ghost.h): every accepted program here emits the C of the
# same program with its contracts removed, byte for byte (--check-erasure, exit 70 otherwise).
cd "$(dirname "$0")/../.." || exit 2
LAIN=./lain
[ -x "$LAIN" ] || { echo "no ./lain"; exit 2; }
out=$(mktemp); trap 'rm -f "$out"' EXIT
bad=0
for f in tests/contracts/*_pass.ln; do
    "$LAIN" "$f" -o "$out" --check-erasure > /dev/null 2>&1
    rc=$?
    if [ $rc -ne 0 ]; then echo "erasure: $f exit $rc"; bad=1; fi
done
exit $bad
