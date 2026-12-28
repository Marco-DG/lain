// test_emit_wide.c — values of more than 64 bits, over a hand-built IR: the C that emit_c.h prints and the interpreter,
// against the integers.
//
// A comparison is exact: `x - y < z` on 64-bit operands is a difference in 66 bits, then the comparison. Where such a difference,
// or the cast that widens an operand to it, was marked as wrapping or unchecked, the C masked it in a uint64_t: 1 - 2 was above 3.
// `unsafe { if a - b < c }` lowered to that until `unsafe` waived only what goes through a raw pointer; since then no known source
// program reaches it, so the IR is built here. Two more faults of the same kind: a comparison with an unsigned operand
// beside the wide value cut both to a uint64_t, and the interpreter wrapped a negative value to 128 bits one too low.
//
//   gcc -std=c99 -o test_emit_wide src/tools/test_emit_wide.c -I src && ./test_emit_wide       (it runs gcc)
#define _POSIX_C_SOURCE 200809L
#include "utils/common/def.h"
#include "utils/arena.h"
#include "utils/common/system/memory.h"
#include "ir/ir.h"
#include "ir/build.h"
#include "ir/emit_c.h"
#include "ir/interp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef __int128 Int;
enum { UNCHECKED, WRAPPING, WIDENED, FORMS };          // the difference itself unchecked, or wrapping, or of operands cast first
static const char *form_name[] = { "unchecked", "wrapping", "operands widened by a wrapping cast" };
typedef struct { int form; bool sub, xs, ys, zs, to128; IrCmp cmp; IrFunc *f; } Case;

static Arena A;
static Int ends(bool sgn, int k) {
    static const int64_t s[] = { INT64_MIN, INT64_MIN + 1, -1, 0, 1, 2, 3, INT64_MAX - 1, INT64_MAX };
    static const uint64_t u[] = { 0, 1, 2, 3, INT64_MAX, (uint64_t)INT64_MAX + 1, (uint64_t)INT64_MAX + 2, UINT64_MAX - 1, UINT64_MAX };
    return sgn ? (Int)s[k] : (Int)u[k];
}
static bool holds(IrCmp c, Int a, Int b) { return c == IR_CMP_SLT ? a < b : c == IR_CMP_SLE ? a <= b : c == IR_CMP_SGT ? a > b : c == IR_CMP_SGE ? a >= b : c == IR_CMP_EQ ? a == b : a != b; }
static IrValue *wide_cast(IrFunc *f, IrValue *v, IrType *t) {
    IrInstr *k = ir_instr(f, IR_CAST, t, 1);
    k->operands[0] = v; k->aux.cast_kind = v->type->is_signed ? IR_CAST_SEXT : IR_CAST_ZEXT; k->wrap = IR_WRAP_MODULAR;
    ir_emit(f->entry, k);
    return k->result;
}
static void build(Case *c, int n) {
    IrType *i64 = ir_type_int(&A, 64, true), *u64 = ir_type_int(&A, 64, false), *i66 = ir_type_int(&A, 66, true);
    char *nm = arena_push_many_aligned(&A, char, 16);
    IrName *name = arena_push_aligned(&A, IrName);
    name->length = snprintf(nm, 16, "t%d", n); name->name = nm;
    IrFunc *f = c->f = ir_func_new(&A, name, ir_type_int(&A, 32, true), IR_FUNC_PURE);
    IrValue *x = ir_add_param(f, c->xs ? i64 : u64, NULL), *y = ir_add_param(f, c->ys ? i64 : u64, NULL), *z = ir_add_param(f, c->zs ? i64 : u64, NULL);
    if (c->form == WIDENED) { x = wide_cast(f, x, i66); y = wide_cast(f, y, i66); }
    IrValue *d = ir_binop(f, f->entry, c->sub ? IR_SUB : IR_ADD, x, y, i66);
    if (c->form == UNCHECKED) f->entry->instrs_tail->unchecked = true; else f->entry->instrs_tail->wrap = IR_WRAP_MODULAR;
    if (c->to128) d = wide_cast(f, d, ir_type_int(&A, 128, true));
    IrValue *r = ir_icmp(f, f->entry, c->cmp, d, z);
    IrBlock *yes = ir_new_block(f), *no = ir_new_block(f);
    ir_set_br_cond(f->entry, r, yes, no);
    ir_set_ret(yes, ir_const_int(f, yes, 1, f->ret_type)); ir_set_ret(no, ir_const_int(f, no, 0, f->ret_type));
    ir_finalize_cfg(f);
}
static void say(const Case *c, const char *who, Int x, Int y, Int z, int got) {
    static const char *cn[] = { [IR_CMP_EQ] = "==", [IR_CMP_NE] = "!=", [IR_CMP_SLT] = "<", [IR_CMP_SLE] = "<=", [IR_CMP_SGT] = ">", [IR_CMP_SGE] = ">=" };
    printf("  FAIL %s: x %s y %s z with x %s, y %s, z %s, %s%s: x = %lld, y = %lld, z = %lld (as 64 bits) gives %d\n", who, c->sub ? "-" : "+", cn[c->cmp], c->xs ? "i64" : "u64",
           c->ys ? "i64" : "u64", c->zs ? "i64" : "u64", form_name[c->form], c->to128 ? ", then cast to i128" : "", (long long)x, (long long)y, (long long)z, got);
}

int main(void) {
    A = arena_new(memory_alloc, 64 * 1024 * 1024);
    static Case t[FORMS * 16 * 3]; int n = 0;
    static const IrCmp cmps[] = { IR_CMP_SLT, IR_CMP_SGE, IR_CMP_EQ };
    for (int form = 0; form < FORMS; form++) for (int s = 0; s < 16; s++) for (int k = 0; k < 3; k++)
        t[n++] = (Case){ .form = form, .sub = s & 1, .xs = s & 2, .ys = s & 4, .zs = s & 8, .to128 = (s + k) % 3 == 0, .cmp = cmps[k] };
    for (int i = 0; i < n; i++) { build(&t[i], i); if (i) t[i - 1].f->next = t[i].f; }

    long bad = 0, bad_i = 0, runs = 0;
    // the interpreter
    for (int i = 0; i < n; i++) { bool said = false; for (int v = 0; v < 729; v++) {
        Int x = ends(t[i].xs, v / 81), y = ends(t[i].ys, v / 9 % 9), z = ends(t[i].zs, v % 9);
        IVal a[3], out; memset(&out, 0, sizeof out); iv_int(&a[0], x); iv_int(&a[1], y); iv_int(&a[2], z);
        long long used = 0; ii_quiet = true;
        int st = ir_interpret_call(t[i].f, t[0].f, "test_emit_wide", a, 3, &out, 1000, &used);
        ii_quiet = false; runs++;
        int want = holds(t[i].cmp, t[i].sub ? x - y : x + y, z), got = st ? -st : (int)out.i;
        if (got != want) { bad_i++; if (!said) say(&t[i], "the interpreter", x, y, z, got); said = true; }
    } }
    // the C, at -O0, at -O2, and at -O2 with gcc's check for undefined behaviour
    char dir[] = "/tmp/test_emit_wide.XXXXXX", p[96], cmd[400];
    if (!mkdtemp(dir)) { printf("no temporary folder\n"); return 2; }
    snprintf(p, sizeof p, "%s/t.c", dir);
    FILE *o = fopen(p, "w"); if (!o) return 2;
    ir_emit_module_c(t[0].f, o, &A);
    fprintf(o, "\n#include <stdio.h>\nint main(void) {\n");
    for (int i = 0; i < n; i++) {
        fprintf(o, "  { %s x[] = {", t[i].xs ? "int64_t" : "uint64_t"); for (int k = 0; k < 9; k++) fprintf(o, "(%s)%lluULL,", t[i].xs ? "int64_t" : "uint64_t", (unsigned long long)ends(t[i].xs, k));
        fprintf(o, "}; %s y[] = {", t[i].ys ? "int64_t" : "uint64_t"); for (int k = 0; k < 9; k++) fprintf(o, "(%s)%lluULL,", t[i].ys ? "int64_t" : "uint64_t", (unsigned long long)ends(t[i].ys, k));
        fprintf(o, "}; %s z[] = {", t[i].zs ? "int64_t" : "uint64_t"); for (int k = 0; k < 9; k++) fprintf(o, "(%s)%lluULL,", t[i].zs ? "int64_t" : "uint64_t", (unsigned long long)ends(t[i].zs, k));
        fprintf(o, "};\n    for (int v = 0; v < 729; v++) putchar('0' + t%d(x[v / 81], y[v / 9 %% 9], z[v %% 9])); }\n", i);
    }
    fprintf(o, "  return 0;\n}\n"); fclose(o);
    static const char *fl[] = { "-O0", "-O2", "-O2 -fsanitize=undefined -fno-sanitize-recover=all" };
    for (int b = 0; b < 3; b++) {
        snprintf(cmd, sizeof cmd, "gcc -std=gnu99 -w %s -o %s/x %s && %s/x", fl[b], dir, p, dir);
        FILE *q = popen(cmd, "r"); long got = 0; int last = -1;
        for (int ch; q && (ch = fgetc(q)) != EOF; got++) {
            if (got >= (long)n * 729) break;
            int i = (int)(got / 729), v = (int)(got % 729); Int x = ends(t[i].xs, v / 81), y = ends(t[i].ys, v / 9 % 9), z = ends(t[i].zs, v % 9);
            if (ch - '0' != holds(t[i].cmp, t[i].sub ? x - y : x + y, z)) { bad++; if (last != i) say(&t[i], fl[b], x, y, z, ch - '0'); last = i; }
        }
        int rc = q ? pclose(q) : -1; runs += got;
        if (rc || got != (long)n * 729) { printf("  FAIL %s: the C ended with %d after %ld of %ld answers\n", fl[b], rc, got, (long)n * 729); bad++; }
    }
    snprintf(cmd, sizeof cmd, "%s/x", dir); remove(cmd); remove(p); rmdir(dir);
    printf("test_emit_wide: %d functions, %ld runs, %ld wrong in the C, %ld wrong in the interpreter\n", n, runs, bad, bad_i);
    return bad || bad_i ? 1 : 0;
}
