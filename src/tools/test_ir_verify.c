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
    // TV-CONTRACT: `func g(n u64, a u8[>= F])` states its bound at entry, and its caller before the call. The two must be
    // one statement as they are WRITTEN: the check computes nothing, so lowering folds a constant part in both (ck2).
    {
        IrType *u64 = ir_type_int(&A, 64, false), *sl = ir_type_new(&A, IRT_SLICE);
        sl->elem = ir_type_int(&A, 8, false);
        enum { K4, K5, N4, N5, D };                            // 4; 5; n + 4; n + 5; 6 - 2, not folded
        static const struct { const char *what; int own, call; bool one; } C[] = {
            {"a bound of 4, called with 4", K4, K4, true},        {"a bound of 4, called with 5", K4, K5, false},
            {"a bound of 5, called with 4", K5, K4, false},       {"n + 4, called with n + 4", N4, N4, true},
            {"n + 5, called with n + 4", N5, N4, false},          {"n + 4, called with 4", N4, K4, false},
            {"6 - 2 unfolded, called with 4", D, K4, false},      {"6 - 2 unfolded, called with 5", D, K5, false},
        };
        for (int c = 0; c < (int)(sizeof C / sizeof *C); c++) {
            IrFunc *fn[2]; IrInstr *call = NULL;
            for (int s = 0; s < 2; s++) {                      // 0 the function, 1 its caller
                IrFunc *f = fn[s] = ir_func_new(&A, nm(s ? "caller" : "g"), i32, IR_FUNC_PURE);
                IrBlock *e = f->entry;
                IrValue *n = ir_add_param(f, u64, nm("n")), *a = ir_add_param(f, sl, nm("a"));
                if (s) { call = ir_instr(f, IR_CALL, i32, 2); call->aux.callee = nm("g"); call->operands[0] = n; call->operands[1] = a; }
                int k = s ? C[c].call : C[c].own;
                IrValue *b = k == K4 || k == K5 ? ir_const_int(f, e, k == K4 ? 4 : 5, u64)
                           : ir_binop(f, e, k == D ? IR_SUB : IR_ADD, k == D ? ir_const_int(f, e, 6, u64) : n, ir_const_int(f, e, k == D ? 2 : k == N4 ? 4 : 5, u64), u64);
                IrValue *ge = ir_icmp(f, e, IR_CMP_UGE, ir_slice_len(f, e, a), b);
                if (s) ir_assert_coded(f, e, ge, 87); else ir_assume(f, e, ge);
                e->instrs_tail->ct = 5 << 24 | 1 << 8 | 2; e->instrs_tail->ct_call = call;
                if (s) ir_emit(e, call);
                ir_set_ret(e, ir_const_int(f, e, 0, i32)); ir_finalize_cfg(f);
            }
            fn[1]->next = fn[0];
            int bad = tv_contracts(fn[1], true);
            cases++;
            if (bad != !C[c].one) { fails++; printf("  FAIL %s: %d refused\n", C[c].what, bad); }
            else printf("  ok   %s%s\n", C[c].what, C[c].one ? "" : ": TV-CONTRACT");
        }
    }
    // ...and one VALUE given for two parameters (ck2b), `g(n, n, k)`: the caller's form names the first of them. What the function says
    // of either is what the caller says of the value; what it says of the third, or says otherwise, is another statement.
    {
        IrType *u64 = ir_type_int(&A, 64, false);
        static const struct { const char *what; int own, call, plus; IrCmp oc, cc; bool one; } C[] = {
            {"r >= p1, one value for p0 and p1", 1, 1, 0, IR_CMP_UGE, IR_CMP_UGE, true},   {"r >= p0, one value for p0 and p1", 0, 0, 0, IR_CMP_UGE, IR_CMP_UGE, true},
            {"r >= p2, called as r >= p1", 2, 1, 0, IR_CMP_UGE, IR_CMP_UGE, false},        {"r >= p1, called as r >= p2", 1, 2, 0, IR_CMP_UGE, IR_CMP_UGE, false},
            {"r >= p1, called as r >= p1 + 1", 1, 1, 1, IR_CMP_UGE, IR_CMP_UGE, false},    {"r >= p1, called as r > p1", 1, 1, 0, IR_CMP_UGE, IR_CMP_UGT, false},
            {"r >= p1, called as r <= p1", 1, 1, 0, IR_CMP_UGE, IR_CMP_ULE, false},
        };
        for (int c = 0; c < (int)(sizeof C / sizeof *C); c++) {
            IrFunc *g = ir_func_new(&A, nm("g3"), u64, IR_FUNC_PURE), *f = ir_func_new(&A, nm("caller3"), u64, IR_FUNC_PURE);
            IrValue *p[3] = { ir_add_param(g, u64, nm("a")), ir_add_param(g, u64, nm("b")), ir_add_param(g, u64, nm("c")) };
            IrValue *r = ir_binop(g, g->entry, IR_OR, p[0], p[1], u64);
            ir_assert_coded(g, g->entry, ir_icmp(g, g->entry, C[c].oc, r, p[C[c].own]), 86);
            g->entry->instrs_tail->ct = 3 << 24; ir_set_ret(g->entry, r); ir_finalize_cfg(g);
            IrValue *n = ir_add_param(f, u64, nm("n")), *k = ir_add_param(f, u64, nm("k")), *q[3] = { n, n, k };
            IrInstr *call = ir_instr(f, IR_CALL, u64, 3); call->aux.callee = nm("g3");
            for (int i = 0; i < 3; i++) call->operands[i] = q[i];
            ir_emit(f->entry, call);
            IrValue *b = q[C[c].call];
            if (C[c].plus) b = ir_binop(f, f->entry, IR_ADD, b, ir_const_int(f, f->entry, 1, u64), u64);
            ir_assume(f, f->entry, ir_icmp(f, f->entry, C[c].cc, call->result, b));
            f->entry->instrs_tail->ct = 3 << 24; f->entry->instrs_tail->ct_call = call;
            ir_set_ret(f->entry, call->result); ir_finalize_cfg(f); f->next = g;
            int bad = tv_contracts(f, true); cases++;
            if (bad != !C[c].one) { fails++; printf("  FAIL %s: %d refused\n", C[c].what, bad); }
            else printf("  ok   %s%s\n", C[c].what, C[c].one ? "" : ": TV-CONTRACT");
        }
    }
    // ...and forms of any length and depth: a chain of `or` that differs in its innermost part only, and values of the two bodies
    // that happen to have one number.
    {
        IrType *u64 = ir_type_int(&A, 64, false), *b1 = ir_type_bool(&A);
        static const struct { const char *what; int n; bool differ, body, one; } C[] = {
            {"8 parts", 8, false, false, true},      {"8 parts, the innermost another", 8, true, false, false},
            {"30 parts", 30, false, false, true},    {"30 parts, the innermost another", 30, true, false, false},
            {"500 parts", 500, false, false, true},  {"500 parts, the innermost another", 500, true, false, false},
            {"a value of each body, numbered alike", 0, false, true, false},
        };
        for (int c = 0; c < (int)(sizeof C / sizeof *C); c++) {
            IrFunc *fn[2]; IrInstr *call = NULL;
            for (int s = 0; s < 2; s++) {
                IrFunc *f = fn[s] = ir_func_new(&A, nm(s ? "caller4" : "g4"), i32, IR_FUNC_PURE); IrBlock *e = f->entry;
                IrValue *n = ir_add_param(f, u64, nm("n")), *k = ir_const_int(f, e, 77 + (s && C[c].differ), u64), *z = NULL;
                if (C[c].body) { IrInstr *o = ir_instr(f, IR_CALL, u64, 0); o->aux.callee = nm("other"); ir_emit(e, o); k = o->result; }
                if (s) { call = ir_instr(f, IR_CALL, i32, 1); call->aux.callee = nm("g4"); call->operands[0] = n; }
                z = ir_icmp(f, e, IR_CMP_EQ, n, k);
                for (int i = 1; i < C[c].n; i++) z = ir_binop(f, e, IR_OR, z, ir_icmp(f, e, IR_CMP_EQ, n, ir_const_int(f, e, i, u64)), b1);
                if (s) ir_assert_coded(f, e, z, 87); else ir_assume(f, e, z);
                e->instrs_tail->ct = 1 << 24; e->instrs_tail->ct_call = call;
                if (s) ir_emit(e, call);
                ir_set_ret(e, ir_const_int(f, e, 0, i32)); ir_finalize_cfg(f);
            }
            fn[1]->next = fn[0];
            int bad = tv_contracts(fn[1], true); cases++;
            if (bad != !C[c].one) { fails++; printf("  FAIL %s: %d refused\n", C[c].what, bad); }
            else printf("  ok   %s%s\n", C[c].what, C[c].one ? "" : ": TV-CONTRACT");
        }
    }
    // ...and conversions (ck2d): what the contract converts is written so; only an argument's landing in its parameter's type is not
    {
        IrType *u32 = ir_type_int(&A, 32, false), *u16 = ir_type_int(&A, 16, false), *u8 = ir_type_int(&A, 8, false), *i8 = ir_type_int(&A, 8, true), *u64 = ir_type_int(&A, 64, false);
        const struct { const char *what; IrType *arg, *own, *call; IrWrapMode ow, cw; bool one; } C[] = {   // arg: the caller's own type; own, call: into what
            {"as% u8 in both", u32, u8, u8, IR_WRAP_MODULAR, IR_WRAP_MODULAR, true},       {"as| u8 in both", u32, u8, u8, IR_WRAP_SATURATE, IR_WRAP_SATURATE, true},
            {"as u8 in both", u32, u8, u8, IR_WRAP_CHECK, IR_WRAP_CHECK, true},            {"as% u32 of a u32 in both", u32, u32, u32, IR_WRAP_MODULAR, IR_WRAP_MODULAR, true},
            {"none, the argument a u16 that lands in a u32", u16, NULL, u32, IR_WRAP_CHECK, IR_WRAP_CHECK, true},
            {"none, called with as% u8", u32, NULL, u8, IR_WRAP_CHECK, IR_WRAP_MODULAR, false},
            {"none, called with as| u8", u32, NULL, u8, IR_WRAP_CHECK, IR_WRAP_SATURATE, false},
            {"as% u8, called with none", u32, u8, NULL, IR_WRAP_MODULAR, IR_WRAP_CHECK, false},
            {"as% u8, called with as% i8", u32, u8, i8, IR_WRAP_MODULAR, IR_WRAP_MODULAR, false},
            {"as% u8, called with as% u16", u32, u8, u16, IR_WRAP_MODULAR, IR_WRAP_MODULAR, false},
            {"as% u8, called with as| u8", u32, u8, u8, IR_WRAP_MODULAR, IR_WRAP_SATURATE, false},
        };
        for (int c = 0; c < (int)(sizeof C / sizeof *C); c++) {
            IrFunc *fn[2]; IrInstr *call = NULL;
            for (int s = 0; s < 2; s++) {
                IrFunc *f = fn[s] = ir_func_new(&A, nm(s ? "caller6" : "g6"), i32, IR_FUNC_PURE); IrBlock *e = f->entry;
                IrValue *n = ir_add_param(f, s ? C[c].arg : u32, nm("n")), *v = n;
                IrType *to = s ? C[c].call : C[c].own;
                if (s) { call = ir_instr(f, IR_CALL, i32, 1); call->aux.callee = nm("g6"); call->operands[0] = n; }
                if (to) {
                    IrInstr *k = ir_instr(f, IR_CAST, to, 1); k->operands[0] = v; k->wrap = s ? C[c].cw : C[c].ow;
                    k->aux.cast_kind = to->bits < v->type->bits ? IR_CAST_TRUNC : to->bits > v->type->bits ? IR_CAST_ZEXT : IR_CAST_BITCAST; ir_emit(e, k); v = k->result;
                }
                IrInstr *w = ir_instr(f, IR_CAST, u64, 1); w->operands[0] = v; w->aux.cast_kind = v->type->is_signed ? IR_CAST_SEXT : IR_CAST_ZEXT; ir_emit(e, w);
                IrValue *z = ir_icmp(f, e, IR_CMP_ULE, w->result, ir_const_int(f, e, 120, u64));
                if (s) ir_assert_coded(f, e, z, 87); else ir_assume(f, e, z);
                e->instrs_tail->ct = 1 << 24; e->instrs_tail->ct_call = call;
                if (s) ir_emit(e, call);
                ir_set_ret(e, ir_const_int(f, e, 0, i32)); ir_finalize_cfg(f);
            }
            fn[1]->next = fn[0];
            int bad = tv_contracts(fn[1], true); cases++;
            if (bad != !C[c].one) { fails++; printf("  FAIL a conversion: %s: %d refused\n", C[c].what, bad); }
            else printf("  ok   a conversion: %s%s\n", C[c].what, C[c].one ? "" : ": TV-CONTRACT");
        }
    }
    // ...and the operations (ck2c): what the function says with one, the caller says with the same
    {
        IrType *u64 = ir_type_int(&A, 64, true);                // signed: no operand shows that it is not negative
        static const struct { const char *n; IrOp op; } O[] = { {"+", IR_ADD}, {"-", IR_SUB}, {"*", IR_MUL}, {"/", IR_UDIV}, {"/ signed", IR_SDIV}, {"%", IR_UREM},
            {"% signed", IR_SREM}, {"&", IR_AND}, {"|", IR_OR}, {"^", IR_XOR}, {"<<", IR_SHL}, {">>", IR_LSHR}, {">> signed", IR_ASHR} };
        enum { NO = sizeof O / sizeof *O };
        int right = 0, wrong = 0;
        for (int c = 0; c < NO * NO; c++) {
            IrFunc *fn[2]; IrInstr *call = NULL;
            for (int s = 0; s < 2; s++) {
                IrFunc *f = fn[s] = ir_func_new(&A, nm(s ? "caller5" : "g5"), i32, IR_FUNC_PURE); IrBlock *e = f->entry;
                IrValue *n = ir_add_param(f, u64, nm("n")), *m = ir_add_param(f, u64, nm("m"));
                if (s) { call = ir_instr(f, IR_CALL, i32, 2); call->aux.callee = nm("g5"); call->operands[0] = n; call->operands[1] = m; }
                IrValue *z = ir_icmp(f, e, IR_CMP_ULT, ir_binop(f, e, O[s ? c % NO : c / NO].op, n, m, u64), ir_const_int(f, e, 9, u64));
                if (s) ir_assert_coded(f, e, z, 87); else ir_assume(f, e, z);
                e->instrs_tail->ct = 1 << 24; e->instrs_tail->ct_call = call;
                if (s) ir_emit(e, call);
                ir_set_ret(e, ir_const_int(f, e, 0, i32)); ir_finalize_cfg(f);
            }
            fn[1]->next = fn[0];
            if (tv_contracts(fn[1], true) == (c / NO != c % NO)) right++;
            else { wrong++; printf("  FAIL a contract with %s, called with %s\n", O[c / NO].n, O[c % NO].n); }
        }
        for (int c = 0; c < 6; c++) {                          // 7 / m, m a u8: `/` of both signs is one; of an i64 it is not
            static const IrOp S[3][2] = { {IR_SDIV, IR_UDIV}, {IR_SREM, IR_UREM}, {IR_ASHR, IR_LSHR} };
            IrFunc *fn[2]; IrInstr *call = NULL; bool plain = c < 3;
            for (int s = 0; s < 2; s++) {
                IrFunc *f = fn[s] = ir_func_new(&A, nm(s ? "caller7" : "g7"), i32, IR_FUNC_PURE); IrBlock *e = f->entry;
                IrType *t = plain ? ir_type_int(&A, 8, false) : u64;
                IrValue *n = ir_add_param(f, t, nm("n")), *m = ir_add_param(f, t, nm("m")), *w[2] = { n, m };
                if (s) { call = ir_instr(f, IR_CALL, i32, 2); call->aux.callee = nm("g7"); call->operands[0] = n; call->operands[1] = m; }
                for (int k = 0; plain && k < 2; k++) { IrInstr *z = ir_instr(f, IR_CAST, u64, 1); z->operands[0] = w[k]; z->aux.cast_kind = IR_CAST_ZEXT; ir_emit(e, z); w[k] = z->result; }
                IrValue *z = ir_icmp(f, e, IR_CMP_ULT, ir_binop(f, e, S[c % 3][s], w[0], w[1], u64), ir_const_int(f, e, 9, u64));
                if (s) ir_assert_coded(f, e, z, 87); else ir_assume(f, e, z);
                e->instrs_tail->ct = 1 << 24; e->instrs_tail->ct_call = call;
                if (s) ir_emit(e, call);
                ir_set_ret(e, ir_const_int(f, e, 0, i32)); ir_finalize_cfg(f);
            }
            fn[1]->next = fn[0];
            if (tv_contracts(fn[1], true) != !plain) { wrong++; printf("  FAIL the two signs of operation %d, %s operands\n", c % 3, plain ? "unsigned" : "signed"); }
        }
        cases++; if (wrong) fails++; else printf("  ok   each of %d operations is its own: %d pairs\n", (int)NO, right);
    }
    // ...and the sign and width of a value that wrapped, or was complemented, under another operation. The function is on i32.
    {
        IrType *i = ir_type_int(&A, 32, true), *u = ir_type_int(&A, 32, false), *r = ir_type_int(&A, 64, false);
        static const struct { const char *what; IrOp gop, fop; int k, c, mode; bool fs, stop; } C[] = {      // mode: a; a -% b; a +% b; ~a
            {"i32 on both sides: (a -% b) % 3 == 1", IR_SREM, IR_SREM, 3, 1, 1, true, false},
            {"u32 at the call, a % 3 == 1, the same number", IR_SREM, IR_UREM, 3, 1, 0, false, false},
            {"u32 at the call, (a -% b) % 3 == 1", IR_SREM, IR_UREM, 3, 1, 1, false, true},
            {"u32 at the call, (a +% b) / 3 == 1", IR_SDIV, IR_UDIV, 3, 1, 2, false, true},
            {"u32 at the call, (a -% b) >> 1 == 1", IR_ASHR, IR_LSHR, 1, 1, 1, false, true},
            {"i32 at the call, an unsigned remainder of (a -% b)", IR_SREM, IR_UREM, 3, 1, 1, true, true},
            {"i32 on both sides: ~a % 3 == 2", IR_SREM, IR_SREM, 3, 2, 3, true, false},
            {"u32 at the call, ~a % 3 == 2", IR_SREM, IR_UREM, 3, 2, 3, false, true},
            {"u32 at the call, ~a >> 1 == 0", IR_ASHR, IR_LSHR, 1, 0, 3, false, true},
            {"u32 at the call, ~a == 5", IR_CONST, IR_CONST, 0, 5, 3, false, true},
        };
        for (int c = 0; c < (int)(sizeof C / sizeof *C); c++) {
            IrFunc *fn[2]; IrInstr *call = NULL;
            for (int s = 0; s < 2; s++) {
                IrFunc *f = fn[s] = ir_func_new(&A, nm(s ? "caller8" : "g8"), r, IR_FUNC_PURE); IrBlock *e = f->entry;
                IrType *t = s && !C[c].fs ? u : i;
                IrValue *a = ir_add_param(f, t, nm("a")), *b = ir_add_param(f, t, nm("b")), *v = a;
                if (s) { call = ir_instr(f, IR_CALL, r, 2); call->aux.callee = nm("g8"); call->operands[0] = a; call->operands[1] = b; }
                if (C[c].mode == 3) { IrInstr *n = ir_instr(f, IR_BNOT, t, 1); n->operands[0] = a; ir_emit(e, n); v = n->result; }
                else if (C[c].mode) { v = ir_binop(f, e, C[c].mode == 1 ? IR_SUB : IR_ADD, a, b, t); e->instrs_tail->wrap = IR_WRAP_MODULAR; }
                IrOp op = s ? C[c].fop : C[c].gop;
                if (op != IR_CONST) v = ir_binop(f, e, op, v, ir_const_int(f, e, C[c].k, t), t);
                IrValue *z = ir_icmp(f, e, IR_CMP_EQ, v, ir_const_int(f, e, C[c].c, t));
                if (s) ir_assert_coded(f, e, z, 12); else ir_assume(f, e, z);
                e->instrs_tail->ct = 1 << 24; e->instrs_tail->ct_call = call;
                if (s) ir_emit(e, call);
                ir_set_ret(e, ir_const_int(f, e, 0, r)); ir_finalize_cfg(f);
            }
            fn[1]->next = fn[0];
            int bad = tv_contracts(fn[1], true); cases++;
            if (bad != C[c].stop) { fails++; printf("  FAIL a sign: %s: %d refused\n", C[c].what, bad); }
            else printf("  ok   a sign: %s%s\n", C[c].what, C[c].stop ? ": TV-CONTRACT" : "");
        }
    }
    // TV-REFINED (rf2): a result of a refined type comes from what establishes it, at the very refinement of its source
    {
        IrType *nz = ir_type_int(&A, 32, true), *lo3 = ir_type_int(&A, 32, true), *u8 = ir_type_int(&A, 8, false);
        nz->has_ne = true; nz->refine_ne = 0; lo3->has_refine = true; lo3->refine_lo = 0; lo3->refine_hi = 3;
        enum { ADD, ADDW, WRAPC, SATC, FLOATC, BITC, LOADP, LOADN, CALLP, PAYP, VECL, WSTORE, CASTOK, BOOLOK, LOADOK, CALLOK, PAYOK, KOK, KNOT, OPAQ, PTRC, NKIND };
        static const char *W[NKIND] = { "a checked sum", "a wrapping sum", "a wrapping cast", "a saturating cast", "a cast from a float", "a bit count",
            "a load of a plain place", "a load of another refinement", "a call of what returns a plain i32", "a payload of a plain field",
            "a vector of refined lanes", "a vector stored over refined elements", "a checked cast", "a checked cast of a bool", "a load of the same refinement",
            "a call of what returns it", "a payload of a field of it", "the constant 5", "the constant 0, compared with one",
            "an unmodelled value", "a checked cast of an address" };
        for (int k = 0; k < NKIND; k++) {
            IrFunc *f = ir_func_new(&A, nm("rf"), i32, IR_FUNC_PURE), *g = ir_func_new(&A, nm("src"), k == CALLOK ? nz : i32, IR_FUNC_PURE);
            IrBlock *e = f->entry; IrValue *x = ir_add_param(f, i32, nm("x")); IrInstr *i = NULL;
            ir_set_ret(g->entry, ir_const_int(g, g->entry, 1, k == CALLOK ? nz : i32)); ir_finalize_cfg(g); f->next = g;
            if (k == ADD || k == ADDW) { i = ir_instr(f, IR_ADD, nz, 2); i->operands[0] = x; i->operands[1] = x; i->wrap = k == ADDW ? IR_WRAP_MODULAR : IR_WRAP_CHECK; }
            else if (k == WRAPC || k == SATC || k == CASTOK) { i = ir_instr(f, IR_CAST, nz, 1); i->operands[0] = x; i->aux.cast_kind = IR_CAST_TRUNC; i->wrap = k == WRAPC ? IR_WRAP_MODULAR : k == SATC ? IR_WRAP_SATURATE : IR_WRAP_CHECK; }
            else if (k == BOOLOK) { i = ir_instr(f, IR_CAST, nz, 1); i->operands[0] = ir_icmp(f, e, IR_CMP_EQ, x, x); i->aux.cast_kind = IR_CAST_ZEXT; }
            else if (k == FLOATC) { i = ir_instr(f, IR_CAST, nz, 1); i->operands[0] = ir_add_param(f, f64, nm("d")); i->aux.cast_kind = IR_CAST_FTOI; }
            else if (k == OPAQ) i = ir_instr(f, IR_OPAQUE, nz, 0);
            else if (k == PTRC) { i = ir_instr(f, IR_CAST, nz, 1); i->operands[0] = ir_add_param(f, ptr_to(i32), nm("p")); i->aux.cast_kind = IR_CAST_BITCAST; }
            else if (k == BITC) { i = ir_instr(f, IR_POPCOUNT, lo3, 1); i->operands[0] = x; }
            else if (k == LOADP || k == LOADN || k == LOADOK) { i = ir_instr(f, IR_LOAD, nz, 1); i->operands[0] = ir_add_param(f, ptr_to(k == LOADP ? i32 : k == LOADN ? lo3 : nz), nm("p")); }
            else if (k == CALLP || k == CALLOK) { i = ir_instr(f, IR_CALL, nz, 0); i->aux.callee = nm("src"); }
            else if (k == PAYP || k == PAYOK) {
                IrType *s = ir_type_new(&A, IRT_SUM), *v = ir_type_new(&A, IRT_STRUCT); IrType **sf = arena_push_many_aligned(&A, IrType*, 1), **vf = arena_push_many_aligned(&A, IrType*, 1);
                vf[0] = k == PAYP ? i32 : nz; v->fields = vf; v->n_fields = 1; sf[0] = v; s->fields = sf; s->n_fields = 1; s->sname = nm("S");
                i = ir_instr(f, IR_SUM_PAYLOAD, nz, 1); i->operands[0] = ir_add_param(f, s, nm("s"));
            }
            else if (k == KNOT || k == KOK) { i = ir_instr(f, IR_CONST, nz, 0); i->aux.imm = k == KOK ? 5 : 0; }
            else if (k == VECL) { IrType *v = ir_type_new(&A, IRT_VECTOR); v->elem = nz; v->array_len = 4; i = ir_instr(f, IR_LOAD, v, 1); i->operands[0] = ir_add_param(f, ptr_to(v), nm("p")); }
            else { IrType *v = ir_type_new(&A, IRT_VECTOR); v->elem = i32; v->array_len = 4; i = ir_instr(f, IR_STORE, NULL, 2); i->operands[0] = ir_add_param(f, ptr_to(nz), nm("p")); i->operands[1] = ir_add_param(f, v, nm("v")); }
            (void)u8; ir_emit(e, i); ir_set_ret(e, x);
            bool good = k >= CASTOK && k != PTRC; char what[120]; snprintf(what, sizeof what, "refined result: %s", W[k]);
            ir_finalize_cfg(f); tv_last_rule = NULL; int n = ir_type_verify(f, f, true);
            bool ok = good ? n == 0 : n >= 1 && tv_last_rule && !strcmp(tv_last_rule, "TV-REFINED"); cases++;
            if (!ok) { fails++; printf("  FAIL %s: %d violations, last %s\n", what, n, tv_last_rule ? tv_last_rule : "none"); }
            else printf("  ok   %s%s\n", what, good ? "" : ": TV-REFINED");
        }
    }
    // TV-SENTINEL (ts1): a slice said to end in a 0 comes from what puts the 0 there
    {
        IrType *u8 = ir_type_int(&A, 8, false), *u64 = ir_type_int(&A, 64, false), *pl = ir_type_new(&A, IRT_SLICE), *se = ir_type_new(&A, IRT_SLICE);
        pl->elem = u8; se->elem = u8; se->sentinel = true;
        enum { SHORT, LONG, NOZERO, ONE, OTHER, BIG, AGAIN, BETWEEN, PARAMP, LOADPL, FILL, LIT, COPY, LOADSE, DROP, NKIND };
        static const char *W[NKIND] = { "part of a literal", "past a literal", "an array with no 0 stored", "an array that ends in a 1", "an array with its 0 elsewhere",
            "an array longer than len + 1", "an array whose 0 is written over", "the same, by the last instruction before", "a pointer handed in",
            "a load of a plain slice", "a plain slice stored where one is required", "a whole literal", "a literal's copy", "a load of such a slice", "one stored in a plain place" };
        for (int k = 0; k < NKIND; k++) {
            IrFunc *f = ir_func_new(&A, nm("sn"), i32, IR_FUNC_PURE); IrBlock *e = f->entry; IrValue *d = NULL, *n = NULL, *r = NULL;
            #define SN_K(v) ir_const_int(f, e, v, u64)
            #define SN_PUT(at, v) do { IrValue *ix_ = SN_K(at), *ep_ = ir_elem_ptr(f, e, d, ix_, u8), *vv_ = ir_const_int(f, e, v, u8); ir_store(f, e, ep_, vv_); } while (0)
            if (k == SHORT || k == LONG || k == LIT) { d = ir_str_const(f, e, "abc", 3); n = SN_K(k == SHORT ? 2 : k == LONG ? 4 : 3); }
            else if (k == PARAMP) { d = ir_add_param(f, ptr_to(u8), nm("p")); n = SN_K(3); }
            else if ((k >= NOZERO && k <= BETWEEN) || k == COPY) {
                d = ir_alloca_array(f, e, array_of(u8, k == BIG ? 5 : 4));
                if (k == BETWEEN) {
                    n = SN_K(3); IrValue *q = ir_elem_ptr(f, e, d, SN_K(3), u8), *z = ir_const_int(f, e, 0, u8), *s7 = ir_const_int(f, e, 7, u8);
                    ir_store(f, e, q, z); ir_store(f, e, q, s7);
                } else {
                    if (k == NOZERO) SN_PUT(2, 7); else SN_PUT(k == OTHER ? 2 : 3, k == ONE);
                    if (k == AGAIN) SN_PUT(3, 7);
                    n = SN_K(3);
                }
            }
            if (d) { r = ir_make_slice(f, e, d, n, u8); r->type->sentinel = true; }
            else if (k == LOADPL || k == LOADSE) (void)ir_load(f, e, ir_add_param(f, ptr_to(k == LOADPL ? pl : se), nm("p")), se);
            else ir_store(f, e, ir_add_param(f, ptr_to(k == FILL ? se : pl), nm("p")), ir_add_param(f, k == FILL ? pl : se, nm("s")));
            #undef SN_K
            #undef SN_PUT
            ir_set_ret(e, ir_const_int(f, e, 0, i32));
            bool good = k >= LIT; const char *want = k == FILL ? "TV-STORE" : "TV-SENTINEL";
            ir_finalize_cfg(f); tv_last_rule = NULL; int nb = ir_type_verify(f, f, true);
            bool ok = good ? nb == 0 : nb >= 1 && tv_last_rule && !strcmp(tv_last_rule, want); cases++;
            if (!ok) { fails++; printf("  FAIL sentinel: %s: %d violations, last %s\n", W[k], nb, tv_last_rule ? tv_last_rule : "none"); }
            else printf("  ok   sentinel: %s%s%s\n", W[k], good ? "" : ": ", good ? "" : want);
        }
    }
    // TV-FIELD (fi1): `type S { cap, len <= cap }`. One relation, and each way to say it wrong
    {
        IrType *S = ir_type_new(&A, IRT_STRUCT), **sf = arena_push_many_aligned(&A, IrType*, 2); sf[0] = sf[1] = i32;
        static IrFieldFact fact = { 1, 0, IR_CMP_SLE, false, 0 }; IrName **fnm = arena_push_many_aligned(&A, IrName*, 2); fnm[0] = nm("cap"); fnm[1] = nm("len");
        S->fields = sf; S->n_fields = 2; S->field_names = fnm; S->sname = nm("SF"); S->facts = &fact; S->n_facts = 1;
        enum { MAKE, STLEN, STCAP, READ, UNMARKED, MNONE, MOTHER, MCMP, SNONE, SOTHER, SPLACE, SLATE, CAPNONE, RPLACE, RCMP, RLATE, NKIND };
        static const char *W[NKIND] = { "made with its assert", "len stored with it", "cap stored with it", "assumed of one place", "an assumption without a contract",
            "made without it", "made, the assert of another value", "made, the assert of another order", "len stored without it", "len stored, the assert of another value",
            "len stored, cap of another place", "len stored, a write since cap was read", "cap stored without it", "assumed of two places", "assumed in another order", "assumed, a write since the read" };
        for (int k = 0; k < NKIND; k++) {
            IrFunc *f = ir_func_new(&A, nm("ff"), i32, IR_FUNC_PURE); IrBlock *e = f->entry;
            IrValue *p = ir_add_param(f, ptr_to(S), nm("p")), *q = ir_add_param(f, ptr_to(S), nm("q")), *x = ir_add_param(f, i32, nm("x")), *y = ir_add_param(f, i32, nm("y"));
            if (k == MAKE || (k >= MNONE && k <= MCMP)) {
                if (k != MNONE) ir_assert_coded(f, e, ir_icmp(f, e, k == MCMP ? IR_CMP_SGE : IR_CMP_SLE, k == MOTHER ? x : y, x), 121);
                IrValue *o[2] = { x, y }; (void)ir_struct_new(f, e, S, o, 2);
            } else if (k == STLEN || (k >= SNONE && k <= SLATE)) {
                IrValue *cap = ir_load(f, e, ir_field_ptr(f, e, k == SPLACE ? q : p, 0, i32), i32);
                if (k == SLATE) ir_store(f, e, ir_field_ptr(f, e, q, 0, i32), x);
                if (k != SNONE) ir_assert_coded(f, e, ir_icmp(f, e, IR_CMP_SLE, k == SOTHER ? x : y, cap), 121);
                if (k == SLATE) { IrValue *c2 = ir_load(f, e, ir_field_ptr(f, e, q, 1, i32), i32); ir_assert_coded(f, e, ir_icmp(f, e, IR_CMP_SLE, c2, x), 121); }
                ir_store(f, e, ir_field_ptr(f, e, p, 1, i32), y);
            } else if (k == STCAP || k == CAPNONE) {
                IrValue *len = ir_load(f, e, ir_field_ptr(f, e, p, 1, i32), i32);
                if (k == STCAP) ir_assert_coded(f, e, ir_icmp(f, e, IR_CMP_SLE, len, x), 121);
                ir_store(f, e, ir_field_ptr(f, e, p, 0, i32), x);
            } else {
                IrValue *len = ir_load(f, e, ir_field_ptr(f, e, p, 1, i32), i32), *cap = ir_load(f, e, ir_field_ptr(f, e, k == RPLACE ? q : p, 0, i32), i32);
                if (k == RLATE) { IrInstr *o = ir_instr(f, IR_OPAQUE, i32, 0); o->aux.opaque.writes = true; ir_emit(e, o); }
                ir_assume(f, e, ir_icmp(f, e, k == RCMP ? IR_CMP_SLT : IR_CMP_SLE, len, cap));
                e->instrs_tail->ct = k == UNMARKED ? 0 : 7 << 24;
            }
            ir_set_ret(e, x); ir_finalize_cfg(f); tv_last_rule = NULL;
            int n = ir_type_verify(f, f, true); bool good = k <= READ, ok = good ? n == 0 : n >= 1 && tv_last_rule && !strcmp(tv_last_rule, "TV-FIELD"); cases++;
            if (!ok) { fails++; printf("  FAIL a relation of fields: %s: %d violations, last %s\n", W[k], n, tv_last_rule ? tv_last_rule : "none"); }
            else printf("  ok   a relation of fields: %s%s\n", W[k], good ? "" : ": TV-FIELD");
        }
    }
    // TV-DOM: made before it is used, on every way. entry -> (left | right) -> join
    {
        enum { OK_ENTRY, OK_ABOVE, OK_LOOP, OK_DEAD, BELOW, ONE_WAY, NEXT_TURN, NOBODY, COND, NDOM };
        static const char *W[NDOM] = { "made in the entry, used at the join", "made above, in one block", "made at a loop's head, used in its body", "used where no way comes",
            "used above where it is made", "made on one of two ways, used at the join", "made in a loop's body, used at its head", "made by nobody", "a branch on a value of one way" };
        for (int k = 0; k < NDOM; k++) {
            IrType *bt = ir_type_bool(&A);
            IrFunc *f = ir_func_new(&A, nm("dom"), i32, IR_FUNC_PURE); IrBlock *e = f->entry, *l = ir_new_block(f), *r = ir_new_block(f), *j = ir_new_block(f), *z = ir_new_block(f);
            IrValue *x = ir_add_param(f, i32, nm("x")), *c = ir_add_param(f, bt, nm("c")), *ret = x;
            if (k == OK_LOOP || k == NEXT_TURN) {                         // e -> l (head) -> r (body) -> l; l -> j
                ir_set_br(e, l); IrValue *h = k == OK_LOOP ? ir_icmp(f, l, IR_CMP_SLT, x, x) : NULL, *b = ir_icmp(f, r, IR_CMP_SLT, x, x);
                if (h) (void)ir_icmp(f, r, IR_CMP_EQ, h, h); else (void)ir_icmp(f, l, IR_CMP_EQ, b, b);
                ir_set_br_cond(l, c, r, j); ir_set_br(r, l);
            } else {
                IrValue *a = ir_icmp(f, e, IR_CMP_SLT, x, x), *w = ir_icmp(f, l, IR_CMP_SLT, x, x);
                if (k == OK_ENTRY) (void)ir_icmp(f, j, IR_CMP_EQ, a, a);
                if (k == OK_ABOVE) (void)ir_icmp(f, l, IR_CMP_EQ, w, w);
                if (k == OK_DEAD) (void)ir_icmp(f, z, IR_CMP_EQ, w, w);
                if (k == ONE_WAY) (void)ir_icmp(f, j, IR_CMP_EQ, w, w);
                if (k == BELOW) { IrValue *q = ir_icmp(f, r, IR_CMP_EQ, a, a); r->instrs->operands[0] = r->instrs->operands[1] = q; }
                if (k == NOBODY) { IrValue *q = ir_icmp(f, r, IR_CMP_EQ, a, a); r->instrs->result = NULL; (void)ir_icmp(f, r, IR_CMP_EQ, q, q); }
                ir_set_br_cond(e, c, l, r); ir_set_br(l, j); ir_set_br(r, j);
                if (k == COND) { IrBlock *y = ir_new_block(f); ir_set_br_cond(j, w, y, z); ir_set_ret(y, x); }
            }
            if (k != COND) ir_set_ret(j, ret);
            ir_set_ret(z, x); ir_finalize_cfg(f); tv_last_rule = NULL;
            int n = ir_type_verify(f, f, true); bool good = k <= OK_DEAD, ok = good ? n == 0 : n >= 1 && tv_last_rule && !strcmp(tv_last_rule, "TV-DOM"); cases++;
            if (!ok) { fails++; printf("  FAIL %s: %d violations, last %s\n", W[k], n, tv_last_rule ? tv_last_rule : "none"); }
            else printf("  ok   %s%s\n", W[k], good ? "" : ": TV-DOM");
        }
    }
    printf("%d of %d cases\n", cases - fails, cases);
    return fails ? 1 : 0;
}
