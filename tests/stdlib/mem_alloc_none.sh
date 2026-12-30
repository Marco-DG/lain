#!/usr/bin/env bash
# An allocation that fails is `none`, and the test for it is still there after gcc has optimised: with a malloc and a calloc
# that return null, and with the system's own and a size no system has. At -O0 and at -O2.
set -u
M="-Dlibc_malloc=malloc -Dlibc_calloc=calloc -Dlibc_free=free"     # needed until the C names of std.mem are C's own
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
D="$(mktemp -d)"; trap 'rm -rf "$D"' EXIT
ln -s "$ROOT/std" "$D/std"; cd "$D" || exit 1
fail=0
cat > ask.ln <<'LN'
import std.mem.{mem_alloc, mem_alloc_zeroed, mem_free}

func ask(n usize, zeroed bool) i32 effects io, alloc { return held(first(n, zeroed)) }

func held(mov p *u8 | none) i32 effects io {
    if p {
        mem_free(mov p)
        return 0
    }
    return 1
}

func first(n usize, zeroed bool) mov *u8 | none effects io, alloc {
    if zeroed { return mem_alloc_zeroed(n) }
    return mem_alloc(n)
}

func main(argc i32, argv **u8) i32 effects io, alloc {
    var n usize = 8
    if argc > 1 { n = 4611686018427387904 }
    return ask(n, false) + ask(n, true) * 2
}
LN
cat > null.c <<'C'
#include <stddef.h>
void *__wrap_malloc(size_t n) { (void)n; return 0; }
void *__wrap_calloc(size_t n, size_t m) { (void)n; (void)m; return 0; }
C
"$ROOT/lain" ask.ln -o ask.c > ask.out 2>&1 || { echo refused; grep -m2 '^\[E' ask.out; exit 1; }
t() { "${@:3}" > /dev/null 2>&1; r=$?; [ $r = "$2" ] || { echo "$1: exit $r, not $2"; fail=1; }; }
for o in -O0 -O2; do
    gcc -w $o $M -o ask ask.c && gcc -w $o $M -Wl,--wrap=malloc,--wrap=calloc -o ask_null ask.c null.c || exit 1
    t "$o, memory" 0 ./ask
    t "$o, a size no system has" 3 ./ask much
    t "$o, a malloc that fails" 3 ./ask_null
done
exit $fail
