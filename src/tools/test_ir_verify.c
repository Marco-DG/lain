// src/tools/test_ir_verify.c — the IR typing judgement (src/ir/verify.h) on hand-built functions.
//
// Lowering produces well-typed IR or a compiler bug, so the corpus never shows a rule firing: a
// rule that stopped checking would pass every gate. Each case here builds one function by hand
// that breaks one rule and expects exactly that rule, beside well-typed functions that must pass.
// The pending classes (TV_ON_*) are checked both ways: off, the case passes; on, it is refused.
//
// Build & run:
//   gcc -std=c99 -o /tmp/test_ir_verify src/tools/test_ir_verify.c -I src && /tmp/test_ir_verify
#include "utils/common/def.h"
#include "utils/arena.h"
#include "utils/common/system/memory.h"
#include "ir/ir.h"
#include "ir/build.h"
#include "ir/verify.h"
#include <string.h>

static Arena A;
static int fails, cases;
static IrName *nm(const char *s) { return ir_intern(&A, s, (isize)strlen(s)); }
static IrType *ptr_to(IrType *t) { IrType *p = ir_type_new(&A, IRT_PTR); p->elem = t; p->ptr_mut = true; return p; }
static IrType *array_of(IrType *t, int64_t n) { IrType *a = ir_type_new(&A, IRT_ARRAY); a->elem = t; a->array_len = n; return a; }

// One case: `want` is the rule expected, or NULL for a function that must pass.
static void judge_case(const char *what, IrFunc *f, const char *want) {
    ir_finalize_cfg(f);
    tv_last_rule = NULL;
    int n = ir_type_verify(f, f, true);
    bool ok = want ? n == 1 && tv_last_rule && strcmp(tv_last_rule, want) == 0 : n == 0;
    cases++;
    if (!ok) { fails++; printf("  FAIL %s: %d violations, last %s (wanted %s)\n", what, n, tv_last_rule ? tv_last_rule : "none", want ? want : "none"); }
    else printf("  ok   %s%s%s\n", what, want ? ": " : "", want ? want : "");
}

int main(void) {
    A = arena_new(memory_alloc, MEMORY_PAGE_MINIMUM_SIZE * 64);
    IrType *i32 = ir_type_int(&A, 32, true), *i64 = ir_type_int(&A, 64, true), *bt = ir_type_bool(&A);

    // func count(n i32) i32 { var i = 0; while i < n { i = i + 1 } return i }: well typed
    {
        IrFunc *f = ir_func_new(&A, nm("count"), i32, IR_FUNC_PURE);
        IrValue *pn = ir_add_param(f, i32, nm("n"));
        IrBlock *e = f->entry, *head = ir_new_block(f), *body = ir_new_block(f), *exit = ir_new_block(f);
        IrValue *slot = ir_alloca(f, e, i32);
        ir_store(f, e, slot, ir_const_int(f, e, 0, i32));
        ir_set_br(e, head);
        ir_set_br_cond(head, ir_icmp(f, head, IR_CMP_SLT, ir_load(f, head, slot, i32), pn), body, exit);
        ir_store(f, body, slot, ir_binop(f, body, IR_ADD, ir_load(f, body, slot, i32), ir_const_int(f, body, 1, i32), i32));
        ir_set_br(body, head);
        ir_set_ret(exit, ir_load(f, exit, slot, i32));
        judge_case("a loop over a slot", f, NULL);
    }
    // An integer's width is not compared at the top level (C converts; LAIN_TV=report-width
    // measures those sites): the cases are kinds, the shape of holes 31-35, an address where an
    // integer belongs and an integer where an address does.
    IrType *pi32 = ptr_to(i32), *f64 = ir_type_float(&A, 64);
    {
        IrFunc *f = ir_func_new(&A, nm("st"), i32, IR_FUNC_PURE);
        IrBlock *e = f->entry;
        IrValue *slot = ir_alloca(f, e, i32);
        ir_store(f, e, slot, ir_add_param(f, pi32, nm("p")));
        ir_set_ret(e, ir_load(f, e, slot, i32));
        judge_case("an address stored into an i32 slot", f, "TV-STORE");
    }
    {
        IrFunc *f = ir_func_new(&A, nm("st2"), i32, IR_FUNC_PURE);
        IrBlock *e = f->entry;
        IrValue *slot = ir_alloca(f, e, i32);
        ir_store(f, e, slot, ir_add_param(f, f64, nm("d")));
        ir_set_ret(e, ir_load(f, e, slot, i32));
        judge_case("an f64 stored into an i32 slot", f, "TV-STORE");
    }
    {
        IrFunc *f = ir_func_new(&A, nm("ld"), pi32, IR_FUNC_PURE);
        IrBlock *e = f->entry;
        IrValue *slot = ir_alloca(f, e, i32);
        ir_store(f, e, slot, ir_const_int(f, e, 1, i32));
        ir_set_ret(e, ir_load(f, e, slot, pi32));
        judge_case("an address loaded through *i32", f, "TV-LOAD");
    }
    {
        IrFunc *f = ir_func_new(&A, nm("ar"), i32, IR_FUNC_PURE);
        IrValue *x = ir_add_param(f, i32, nm("x")), *y = ir_add_param(f, pi32, nm("y"));
        ir_set_ret(f->entry, ir_binop(f, f->entry, IR_ADD, x, y, i32));
        judge_case("i32 + an address", f, "TV-ARITH");
    }
    {
        IrFunc *f = ir_func_new(&A, nm("rt"), i32, IR_FUNC_PURE);
        ir_set_ret(f->entry, ir_add_param(f, pi32, nm("p")));
        judge_case("an address returned for an i32", f, "TV-RET");
    }
    // a function with a result that returns nothing
    {
        IrFunc *f = ir_func_new(&A, nm("rn"), i32, IR_FUNC_PURE);
        ir_add_param(f, i32, nm("x"));
        ir_set_ret(f->entry, NULL);
        judge_case("no value returned for an i32", f, "TV-RET");
    }
    // a branch on a pointer: the COND class (spec 07), off and on
    for (int on = 0; on < 2; on++) {
        tv_cond = on;
        IrFunc *f = ir_func_new(&A, nm("br"), i32, IR_FUNC_PURE);
        IrValue *p = ir_add_param(f, ptr_to(i32), nm("p"));
        IrBlock *t = ir_new_block(f), *el = ir_new_block(f);
        ir_set_br_cond(f->entry, p, t, el);
        ir_set_ret(t, ir_const_int(f, t, 1, i32));
        ir_set_ret(el, ir_const_int(f, el, 0, i32));
        judge_case(on ? "a branch on a pointer, COND on" : "a branch on a pointer, COND off", f, on ? "TV-BRANCH" : NULL);
    }
    tv_cond = false;
    // a branch on a bool and on an integer pass in either mode
    {
        IrFunc *f = ir_func_new(&A, nm("bi"), i32, IR_FUNC_PURE);
        IrValue *b = ir_add_param(f, bt, nm("b")), *k = ir_add_param(f, i32, nm("k"));
        IrBlock *t = ir_new_block(f), *el = ir_new_block(f), *t2 = ir_new_block(f);
        tv_cond = true;
        ir_set_br_cond(f->entry, b, t, el);
        ir_set_br_cond(t, k, t2, el);
        ir_set_ret(t2, ir_const_int(f, t2, 1, i32));
        ir_set_ret(el, ir_const_int(f, el, 0, i32));
        judge_case("branches on a bool and an integer, COND on", f, NULL);
        tv_cond = false;
    }
    // the integer 0 stored as a `*i32`: the NULL class (hole 51), off and on
    for (int on = 0; on < 2; on++) {
        tv_null = on;
        IrFunc *f = ir_func_new(&A, nm("nl"), i32, IR_FUNC_PURE);
        IrBlock *e = f->entry;
        IrValue *slot = ir_alloca(f, e, ptr_to(i32));
        ir_store(f, e, slot, ir_const_int(f, e, 0, i32));
        ir_set_ret(e, ir_const_int(f, e, 0, i32));
        judge_case(on ? "0 stored as a *i32, NULL on" : "0 stored as a *i32, NULL off", f, on ? "TV-STORE" : NULL);
    }
    tv_null = false;
    // an array local read whole through its slot, typed by today's convention as a pointer to
    // its first element: the AGG class (aggregates are values, addresses are pointers), off and on
    for (int on = 0; on < 2; on++) {
        tv_agg = on;
        IrType *arr = array_of(i32, 4);
        IrFunc *f = ir_func_new(&A, nm("ag"), arr, IR_FUNC_PURE);
        IrBlock *e = f->entry;
        IrValue *slot = ir_alloca_array(f, e, arr);
        ir_set_ret(e, ir_load(f, e, slot, arr));
        ir_finalize_cfg(f);
        tv_last_rule = NULL;
        int n = ir_type_verify(f, f, true);
        // strict mode also refuses the slot itself and the aggregate result: the load must be among them
        bool ok = on ? n >= 1 : n == 0;
        cases++;
        if (!ok) { fails++; printf("  FAIL an array read whole through its slot, AGG %s: %d violations\n", on ? "on" : "off", n); }
        else printf("  ok   an array read whole through its slot, AGG %s%s\n", on ? "on: " : "off", on ? "refused" : "");
    }
    tv_agg = false;
    // ...and not any array through any pointer: a different element type is refused in either mode
    {
        IrType *arr = array_of(i32, 4);
        IrFunc *f = ir_func_new(&A, nm("ag2"), arr, IR_FUNC_PURE);
        IrBlock *e = f->entry;
        IrValue *slot = ir_alloca(f, e, i64);
        ir_store(f, e, slot, ir_const_int(f, e, 0, i64));
        ir_set_ret(e, ir_load(f, e, slot, arr));
        judge_case("an i32[4] loaded through an i64 slot", f, "TV-LOAD");
    }
    printf("%d of %d cases\n", cases - fails, cases);
    return fails ? 1 : 0;
}
