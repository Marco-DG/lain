#!/usr/bin/env bash
# A refused `assert` says it is one; inside a loop it names the loop and what an invariant owes;
# --try-invariants compiles again with the condition as the loop's invariant and says what that
# proves (src/frontends/lain/assert_hint.h, contracts plan 2.5).
cd "$(dirname "$0")/../.." || exit 2
LAIN=./lain
[ -x "$LAIN" ] || { echo "no ./lain"; exit 2; }
D=$(mktemp -d); trap 'rm -rf "$D"' EXIT
bad=0
want() { grep -qF -- "$2" "$1" || { echo "missing in $(basename "$1"): $2"; bad=1; }; }
lack() { grep -qF -- "$2" "$1" && { echo "unexpected in $(basename "$1"): $2"; bad=1; }; }
prog() {   # prog NAME BODY: a function f with a loop at Ln 3
    printf 'func f(n i32 in 0..100) i32 {\n    var i = 0\n%s\n    return i\n}\n\nfunc main() i32 { return f(3) }\n' "$2" > "$D/$1.ln"
}

# proved: the parity loop the fail test refuses, its invariant proved and the assert with it
"$LAIN" tests/contracts/assert_in_loop_fail.ln -o "$D/a.c" --try-invariants 2> "$D/parity.err"
[ $? -eq 1 ] || { echo "parity: not refused with 1"; bad=1; }
want "$D/parity.err" '[E012] Error Ln 9, Col 9: this `assert` is not provably true here'
want "$D/parity.err" 'holds at every test of the loop (Ln 8), state that as `invariant` there'
want "$D/parity.err" 'note: Ln 9, Col 9: as an `invariant` of the loop at Ln 8 this condition is proved, and the assert with it'

# not kept: `i < 5` is true on entry, and the loop does not keep it
prog kept '    while i < n {
        assert i < 5
        i = i + 1
    }'
"$LAIN" "$D/kept.ln" -o "$D/k.c" --try-invariants 2> "$D/kept.err"
want "$D/kept.err" 'note: Ln 4, Col 9: as an `invariant` of the loop at Ln 3 this condition is not provably kept by the loop (E147)'

# not true on entry: `x < 5` is kept by the loop, and false where it is entered
prog entry '    var x = 7
    while i < n {
        assert x < 5
        x = x - 1
        i = i + 1
    }'
"$LAIN" "$D/entry.ln" -o "$D/e.c" --try-invariants 2> "$D/entry.err"
want "$D/entry.err" 'note: Ln 5, Col 9: as an `invariant` of the loop at Ln 4 this condition is not provably true where the loop is entered (E146)'

# not an invariant there: `t` is declared in the body, not visible at the loop's test
prog local '    while i < n {
        t = i + 0
        assert t < 5
        i = i + 1
    }'
"$LAIN" "$D/local.ln" -o "$D/l.c" --try-invariants 2> "$D/local.err"
want "$D/local.err" 'this condition cannot be an `invariant` of the loop at Ln 3'

# without the flag nothing is tried: the note, no `note:` verdict
"$LAIN" "$D/kept.ln" -o "$D/k.c" 2> "$D/plain.err"
want "$D/plain.err" '(--try-invariants tries it)'
lack "$D/plain.err" 'note: Ln'

# outside a loop: the assert's message, no loop note; a call's precondition keeps its own words
printf 'func f(n i32) i32 {\n    assert n > 0\n    return n\n}\n\nfunc main() i32 { return f(3) }\n' > "$D/flat.ln"
"$LAIN" "$D/flat.ln" -o "$D/f.c" --try-invariants 2> "$D/flat.err"
want "$D/flat.err" 'this `assert` is not provably true here'
lack "$D/flat.err" 'inside a loop'
printf 'func g(x i32, y i32)\n    requires x + y > 10\n{\n}\n\nfunc main() i32 {\n    g(1, 2)\n    return 0\n}\n' > "$D/req.ln"
"$LAIN" "$D/req.ln" -o "$D/r.c" 2> "$D/req.err"
want "$D/req.err" 'a required precondition is not established here'
exit $bad
