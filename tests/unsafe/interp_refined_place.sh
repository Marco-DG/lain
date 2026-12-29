#!/usr/bin/env bash
# The interpreter holds every place and every result of a refined type to it (rf2). A store of 0 into an `i32 != 0` through a
# pointer to the plain type is undefined: the run stops AT the store, 96, not at the division after it with a failed proof.
# The same store of 5 is an ordinary one, and the place keeps its type: a second store is judged too.
cd "$(dirname "$0")/../.." || exit 2
[ -x ./lain ] || { echo "no ./lain"; exit 2; }
D="$(mktemp -d)"; trap 'rm -rf "$D"' EXIT; bad=0
prog() { cat > "$D/p.ln" <<LN
type NonZero = i32 != 0
func main() i32 {
    var z NonZero = 1
    unsafe {
        p = (&z) as *var i32
        *p = $1
        *p = $2
    }
    return 100 / z
}
LN
}
want() { # first, second, exit code, line of the message (0: none)
    prog "$1" "$2"; ./lain "$D/p.ln" --interpret > "$D/out" 2>&1; rc=$?
    [ $rc = "$3" ] || { echo "stores $1, $2: exit $rc, not $3"; head -2 "$D/out"; bad=1; }
    [ "$4" = 0 ] || grep -q "p.ln:$4:" "$D/out" || { echo "stores $1, $2: not at line $4"; head -2 "$D/out"; bad=1; }
}
want 5 4 25 0
want 0 4 96 6
want 5 0 96 7
exit $bad
