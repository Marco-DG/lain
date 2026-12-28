#!/usr/bin/env bash
# The common type of two integers, over every pair of widths 1..64 of both signs, usize and isize: one type
# whatever the order, and one that holds every value of both, unless it is the unsigned type of a width C has.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
D="$(mktemp -d)"; trap 'rm -rf "$D"' EXIT
cat > "$D/t.c" <<'C'
#define main lain_main
#include "frontends/lain/main.c"
#undef main
int main(void) {
    static Arena ar; ar = arena_new(memory_alloc, MEMORY_PAGE_MINIMUM_SIZE * 4096); sema_arena = &ar;
    target_init_for(NULL);
    Type *t[130]; int n = 0, bad = 0, pairs = 0;
    for (int w = 1; w <= 64; w++) { t[n++] = make_int_type(w, false); t[n++] = make_int_type(w, true); }
    t[n++] = type_simple(sema_arena, id(sema_arena, 5, "usize")); t[n++] = type_simple(sema_arena, id(sema_arena, 5, "isize"));
    for (int i = 0; i < n; i++) for (int j = 0; j < n; j++) for (int nn = 0; nn < 4; nn++, pairs++) {
        Type *x = common_integer_type(t[i], t[j], nn & 1, nn >> 1), *y = common_integer_type(t[j], t[i], nn >> 1, nn & 1);
        int wx, wy, wi, wj; bool sx, sy, si, sj;
        bool ok = sema_int_shape(x, &wx, &sx) && sema_int_shape(y, &wy, &sy) && sema_int_shape(t[i], &wi, &si) && sema_int_shape(t[j], &wj, &sj);
        ok = ok && wx == wy && sx == sy && x->base_type->length == y->base_type->length &&
             !memcmp(x->base_type->name, y->base_type->name, (size_t)x->base_type->length);
        bool hi = sema_int_shape_holds(wx, sx, wi, si) || (si && (nn & 1) && wx >= wi - 1);
        bool hj = sema_int_shape_holds(wx, sx, wj, sj) || (sj && (nn >> 1) && wx >= wj - 1);
        bool c_width = !sx && (wx == 8 || wx == 16 || wx == 32 || wx == 64) && wx >= wi && wx >= wj;
        if (!ok || !((hi && hj) || c_width)) {
            if (bad++ < 5) printf("%.*s and %.*s: %.*s, %.*s\n", (int)t[i]->base_type->length, t[i]->base_type->name,
                                  (int)t[j]->base_type->length, t[j]->base_type->name, (int)x->base_type->length, x->base_type->name,
                                  (int)y->base_type->length, y->base_type->name);
        }
    }
    printf("%d pairs, %d wrong\n", pairs, bad);
    return bad != 0;
}
C
gcc -std=c99 -O0 -w -I "$ROOT/src" -o "$D/t" "$D/t.c" || { echo "the harness does not build"; exit 1; }
"$D/t"
