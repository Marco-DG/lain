#!/usr/bin/env bash
# refinement_ends_one_reader.sh: the ends of a refined type are read in one place, ir_int_ends (src/ir/ir.h).
# `usize >= 1` has no upper end, and the field that would hold it holds 2^63 - 1. A reader that compares with the
# field takes a correct value for one outside the type, and nothing else shows it. So the three fields are
# named in ir.h alone. The unit tests build types by hand, and may write them.
# One other function may, by name: it_admits in src/ir/interp.h. A run of the interpreter checks the facts that come
# from ir_int_ends, so it has its own reading of a type, and the rest of interp.h calls nothing of ir.h's.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT
named() {   # ROOT: file:line of each reader that is not allowed
    find "$1/src" -name '*.[ch]' ! -path "$1/src/tools/*" ! -path "$1/src/ir/ir.h" -exec awk '
        FNR == 1 { own = 0; run = FILENAME ~ /\/src\/ir\/interp\.h$/ }
        run && /^static bool it_admits\(.*\{$/ { own = 1 }
        !own && /(->|\.)[ \t]*refine_(lo|hi|open)([^A-Za-z0-9_]|$)/ { print FILENAME ":" FNR ":" $0 }
        run && /(ir_int_ends|ir_refinement_holds|ir_above_i64|ir_same_refinement|irtype_int_range)\(/ { print FILENAME ":" FNR ":" $0 }
        own && /^}/ { own = 0 }' {} +
}
f=$(named "$ROOT")
[ -z "$f" ] || { echo "a refinement's end is read outside ir.h (ask ir_int_ends or ir_refinement_holds), or by the interpreter outside it_admits:"; echo "$f"; exit 1; }
grep -q '^static inline bool ir_int_ends(' "$ROOT/src/ir/ir.h" || { echo "ir.h has no ir_int_ends any more: update this test"; exit 1; }
grep -q '^static bool it_admits(.*{$' "$ROOT/src/ir/interp.h" || { echo "interp.h has no it_admits any more: update this test"; exit 1; }
# the search finds a reader where there is one, in each form it can have
mkdir -p "$T/src/ir" "$T/src/tools"
printf 'a = t->refine_hi;\nb = (*t).refine_lo;\nif (t->refine_open)\nint64_t x = t-> refine_lo\n' > "$T/src/ir/x.h"
printf 'a = t->refine_ne; b = c->ref_hi; d = t->refine_high;\n' > "$T/src/ir/y.h"
printf 't->refine_hi = 3;\n' | tee "$T/src/tools/t.c" > "$T/src/ir/ir.h"
printf 'static bool it_admits(int x) {\n    a = t->refine_hi;\n}\nb = t->refine_hi;\nok = ir_int_ends(t, &l, &h);\n' | tee "$T/src/ir/interp.h" > "$T/src/ir/z.h"
n=$(named "$T" | wc -l)
[ "$n" = 8 ] || { echo "the search finds $n of 8 readers in files made for it:"; named "$T"; exit 1; }
