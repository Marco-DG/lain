#!/usr/bin/env bash
# An `[allocator]` that returns null: the program's test for it is there at every optimization level, for a result
# that says `| none` and for a plain pointer compared with 0. gcc deleted both.
set -u
ulimit -c 0
cd "$(dirname "$0")/../.." || exit 1
D="$(mktemp -d)"; trap 'rm -rf "$D"' EXIT
cat > "$D/lib.c" <<'C'
#include <stdint.h>
#include <stddef.h>
void *my_alloc(size_t n) { (void)n; return 0; }
uint8_t *my_raw(size_t n) { (void)n; return 0; }
void my_free(void *p) { (void)p; }
C
cat > "$D/none.ln" <<'LN'
[allocator]
extern func my_alloc(n usize) mov *void | none effects io, alloc
extern func my_free(p mov *void) effects io
func main() i32 effects io, alloc, raises {
    p = my_alloc(8) else panic("no memory")
    my_free(mov p)
    return 0
}
LN
cat > "$D/raw.ln" <<'LN'
[allocator]
extern func my_raw(n usize) *u8 effects io, alloc
func main() i32 effects io, alloc {
    p = my_raw(8)
    unsafe {
        if p as usize == 0 { return 7 }
    }
    return 0
}
LN
fail=0
for t in none raw; do
    want=7; [ $t = none ] && want=134        # it panics
    ./lain "$D/$t.ln" -o "$D/$t.c" > "$D/out" 2>&1 || { echo "$t is refused"; grep '^\[E' "$D/out"; fail=1; continue; }
    grep -q '__attribute__((malloc))' "$D/$t.c" || { echo "$t: the C does not say malloc"; fail=1; }
    for cc in gcc clang; do
        command -v $cc > /dev/null || continue
        $cc -c -w -o "$D/lib.o" "$D/lib.c"
        for o in -O0 -O2 -O3; do
            $cc -w $o -o "$D/t" "$D/$t.c" "$D/lib.o" || { fail=1; continue; }
            { "$D/t"; } 2> /dev/null; r=$?; [ $r = $want ] || { echo "$t $cc $o: exit $r, not $want"; fail=1; }
        done
    done
done
exit $fail
