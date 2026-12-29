#!/usr/bin/env bash
# A Lain function's C name is its own, and no C linked with the program can bind to it (hole 54).
#   libc     `memalign` of a module `posix` was `posix_memalign`, a global symbol: a C helper calling
#            libc's got the Lain function. The helper must get libc's, whatever the module's name.
#   modules  `b_c` of module `a` and `c` of module `a_b` were both `a_b_c`; so were two constant tables.
#   instance the instance of a generic `id` beside declared functions of the names it would take: the
#            interpreter called the declared one.
# Each on --interpret where no C is linked, and in C at -O0, -O2 and under ASan and UBSan.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
LAIN="$ROOT/lain"
D="$(mktemp -d)"; trap 'rm -rf "$D"' EXIT
bad=0
mkdir "$D/libc" "$D/modules" "$D/instance"
printf 'func memalign() i32 { return 0 }\n' > "$D/libc/posix.ln"
cat > "$D/libc/m.ln" <<'LN'
import posix.{memalign}
extern func c_buffer_ok() i32 effects io, alloc
func main() i32 effects io, alloc {
    return memalign() +% c_buffer_ok()
}
LN
cat > "$D/libc/helper.c" <<'C'
#define _POSIX_C_SOURCE 200112L
#include <stdlib.h>
#include <string.h>
int c_buffer_ok(void) {
    void *p = NULL;
    if (posix_memalign(&p, 64, 128) != 0 || !p) return 1;
    memset(p, 0, 128);
    free(p);
    return 7;
}
C
printf 'func b_c() i32 { return 1 }\nb_x i32[4] = [3, 3, 3, 3]\nfunc b_t(k usize in 0..4) i32 { return b_x[k] }\n' > "$D/modules/a.ln"
printf 'func c() i32 { return 2 }\nx i32[4] = [4, 4, 4, 4]\nfunc t(k usize in 0..4) i32 { return x[k] }\n' > "$D/modules/a_b.ln"
cat > "$D/modules/m.ln" <<'LN'
import a.{b_c, b_t}
import a_b.{c, t}
func at(k usize in 0..4) i32 { return b_t(k) *% 10 +% t(k) }
func main() i32 { return b_c() *% 10 +% c() +% at(2) }
LN
cat > "$D/instance/m.ln" <<'LN'
func id(T type, x T) T { return x }
func id_i32(x i32) i32 { return x +% 7 }
func m_id_i32_2(x i32) i32 { return x +% 100 }
func main() i32 { return id(i32, 3) +% id_i32(1) +% m_id_i32_2(1) }
LN
check() {   # dir, exit value, C helper
    cd "$D/$1" || exit 2
    "$LAIN" m.ln -o m.c > log 2>&1 || { echo "$1: refused"; cat log; bad=1; return; }
    if [ -z "$3" ]; then "$LAIN" m.ln --interpret > /dev/null 2>&1; [ $? = "$2" ] || { echo "$1: --interpret is not $2"; bad=1; }; fi
    for o in "-O0" "-O2" "-O1 -fsanitize=address,undefined"; do
        gcc -std=c99 $o -w -o m m.c $3 2> gcc.log || { echo "$1 $o: gcc refuses the C"; head -3 gcc.log; bad=1; continue; }
        ./m > /dev/null 2>&1; r=$?
        [ $r = "$2" ] || { echo "$1 $o: exit $r, not $2"; bad=1; }
    done
}
check libc 7 helper.c
check modules 46 ""
check instance 112 ""
# nothing but main is visible outside the file
cd "$D/instance" && gcc -std=c99 -w -c -o m.o m.c && [ "$(nm -g --defined-only m.o | wc -l)" = 1 ] || { echo "a Lain function is an external symbol"; bad=1; }
exit $bad
