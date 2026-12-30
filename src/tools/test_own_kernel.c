// test_own_kernel.c — the ownership kernel (src/judge/own_kernel.h) on hand-built IR (ok1). Each
// rule is made to fire once on a function written for it, a correct function beside it must pass,
// and the witness check is fed witnesses that are wrong in each way it looks for. A kernel that
// ACCEPTS a wrong program or a wrong witness is worse than none, so the refusals matter most.
//   gcc -std=c99 -o /tmp/test_ok src/tools/test_own_kernel.c -I src && /tmp/test_ok
#include "utils/common/def.h"
#include "utils/arena.h"
#include "utils/common/system/memory.h"
#include "ir/ir.h"
#include "ir/build.h"
#include "analysis/own_finder.h"
#include <stdio.h>
#include <stdlib.h>

static Arena A;
static IrName *nm(const char *s) { return ir_intern(&A, s, (isize)strlen(s)); }
static int failures = 0;
#define REGION ((size_t)16 << 20)
static char *R;
static IrFunc *mod_head, *mod_tail;

static IrFunc *fn(const char *name, IrType *ret, bool ext) {
    IrFunc *f = ir_func_new(&A, nm(name), ret, IR_FUNC_PROC);
    f->is_extern = ext;
    if (mod_tail) mod_tail->next = f; else mod_head = f;
    mod_tail = f;
    return f;
}
static IrValue *param(IrFunc *f, IrType *t, bool owns, const char *name) {
    IrValue *v = ir_add_param(f, t, nm(name)); v->owns = owns; return v;
}
static IrValue *call(IrFunc *f, IrBlock *b, IrFunc *g, IrValue *a0, IrValue *a1) {
    int n = (a0 != NULL) + (a1 != NULL);
    IrType *rt = g->ret_type && g->ret_type->kind != IRT_UNIT ? g->ret_type : NULL;
    IrInstr *x = ir_instr(f, IR_CALL, rt, n);
    x->aux.callee = g->name;
    if (a0) x->operands[0] = a0;
    if (a1) x->operands[1] = a1;
    ir_emit(b, x);
    return x->result;
}
// the kernel's verdict on the finder's witness: 1 accepts, 0 refuses (rule in `why`), -1 undecided
static int verdict(IrFunc *f, char *why, size_t cap) {
    ir_finalize_cfg(f);
    JMem m = jmem_over(R, REGION); OkK K; OkWitness w;
    why[0] = 0;
    if (!ok_setup(&K, f, mod_head, &m, 1000000) || !own_find(&K, &w)) { snprintf(why, cap, "(undecided)"); return -1; }
    return own_kernel_check(&K, &w, why, cap) ? 1 : 0;
}
// rule NULL: the kernel must accept; otherwise it must refuse, naming `rule`
static void ok_expect(const char *what, IrFunc *f, const char *rule) {
    char why[400]; int v = verdict(f, why, sizeof why);
    bool good = rule ? (v == 0 && strncmp(why, rule, strlen(rule)) == 0) : v == 1;
    printf("  %-58s : %s%s%s\n", what, v == 1 ? "accepts" : v == 0 ? "refuses" : "undecided",
           why[0] ? " — " : "", why);
    if (!good) { printf("      <<< WRONG (expected %s)\n", rule ? rule : "accept"); failures++; }
}
static void check(const char *what, bool ok) {
    printf("  %-58s : %s\n", what, ok ? "ok" : "<<< WRONG");
    if (!ok) failures++;
}

int main(void) {
    A = arena_new(memory_alloc, MEMORY_PAGE_MINIMUM_SIZE * 256);
    R = malloc(REGION);
    if (!R) return 2;
    IrType *i32 = ir_type_int(&A, 32, true), *boolt = ir_type_bool(&A), *unit = ir_type_new(&A, IRT_UNIT);
    IrType *optr = ir_type_new(&A, IRT_PTR); optr->elem = i32; optr->linear = true;     // `mov *i32`
    IrType *pptr = ir_type_new(&A, IRT_PTR); pptr->elem = i32;                          // `*i32`
    // Box { Full(mov *i32), Empty }
    IrType *full = ir_type_new(&A, IRT_STRUCT); full->n_fields = 1;
    full->fields = arena_push_many_aligned(&A, IrType *, 1); full->fields[0] = optr;
    IrType *box = ir_type_new(&A, IRT_SUM); box->sname = nm("Box"); box->n_fields = 2;
    box->fields = arena_push_many_aligned(&A, IrType *, 2); box->fields[0] = full; box->fields[1] = NULL;
    // a linear struct with no resource in it: `mov` is the type's word, not a field's
    IrType *ls = ir_type_new(&A, IRT_STRUCT); ls->linear = true; ls->n_fields = 1;
    ls->fields = arena_push_many_aligned(&A, IrType *, 1); ls->fields[0] = i32;

    IrFunc *acquire = fn("acquire", optr, true);
    IrFunc *release = fn("release", unit, true); param(release, optr, true, "p");
    IrFunc *peek = fn("peek", unit, true); param(peek, optr, false, "p");
    IrFunc *make_box = fn("make_box", box, true);
    IrFunc *drop_box = fn("drop_box", unit, true); param(drop_box, box, true, "b");
    IrFunc *sink_ls = fn("sink_ls", unit, true); param(sink_ls, ls, true, "s");
    // W { mov a [2]mov *i32 }: lowering gives the field its own array type, and passes an array
    // into an aggregate by the address of its first element
    IrType *arr = ir_type_new(&A, IRT_ARRAY); arr->elem = optr; arr->array_len = 2; arr->linear = true;
    IrType *farr = ir_type_new(&A, IRT_ARRAY); *farr = *arr;
    IrType *wty = ir_type_new(&A, IRT_STRUCT); wty->linear = true; wty->n_fields = 1;
    wty->fields = arena_push_many_aligned(&A, IrType *, 1); wty->fields[0] = farr;
    IrFunc *drop_w = fn("drop_w", unit, true); param(drop_w, wty, true, "w");
    // R-COARG: `wr(var x i32, y i32) { x = y }` writes its first parameter, `rd2(var x, var y)`
    // writes neither (W3: footprint.h's claims, which the finder copies into the witness)
    IrType *rptr = ir_type_new(&A, IRT_PTR); rptr->elem = i32; rptr->ptr_mut = true; rptr->borrowed = true;
    IrType *sptr = ir_type_new(&A, IRT_PTR); sptr->elem = i32; sptr->borrowed = true;
    IrFunc *wr = fn("wr", unit, false);
    { IrValue *x = param(wr, rptr, false, "x"), *y = param(wr, sptr, false, "y");
      ir_store(wr, wr->entry, x, ir_load(wr, wr->entry, y, i32)); ir_set_ret(wr->entry, NULL); ir_finalize_cfg(wr); }
    IrFunc *rd2 = fn("rd2", unit, false);
    { param(rd2, rptr, false, "x"); param(rd2, rptr, false, "y"); ir_set_ret(rd2->entry, NULL); ir_finalize_cfg(rd2); }

    printf("── rules that must fire ──\n");
    { IrFunc *f = fn("dropped_result", unit, false); IrBlock *e = f->entry;          // dr1
      call(f, e, acquire, NULL, NULL); ir_set_ret(e, NULL);
      ok_expect("a call's linear result dropped: R-LEAK", f, "R-LEAK"); }
    { IrFunc *f = fn("held_in_slot", unit, false); IrBlock *e = f->entry;
      IrValue *s = ir_alloca(f, e, optr); s->owns = true;
      ir_store(f, e, s, call(f, e, acquire, NULL, NULL)); ir_set_ret(e, NULL);
      ok_expect("a slot still holding a resource at return: R-LEAK", f, "R-LEAK"); }
    { IrFunc *f = fn("read_after_release", unit, false); IrBlock *e = f->entry;
      IrValue *v = call(f, e, acquire, NULL, NULL);
      call(f, e, release, v, NULL); call(f, e, peek, v, NULL); ir_set_ret(e, NULL);
      ok_expect("a released value read: R-READ", f, "R-READ"); }
    { IrFunc *f = fn("moved_twice", unit, false); IrBlock *e = f->entry;
      IrValue *s = ir_alloca(f, e, optr); s->owns = true;
      ir_store(f, e, s, call(f, e, acquire, NULL, NULL));
      ir_consume(f, e, s); ir_consume(f, e, s); ir_set_ret(e, NULL);
      ok_expect("a slot moved twice: R-MOVE", f, "R-MOVE"); }
    { IrFunc *f = fn("overwritten", unit, false); IrBlock *e = f->entry;
      IrValue *s = ir_alloca(f, e, optr); s->owns = true;
      ir_store(f, e, s, call(f, e, acquire, NULL, NULL));
      ir_store(f, e, s, call(f, e, acquire, NULL, NULL)); ir_set_ret(e, NULL);
      ok_expect("a store over a held resource: R-OVERWRITE", f, "R-OVERWRITE"); }
    { IrFunc *f = fn("moves_a_borrow", unit, false); IrBlock *e = f->entry;
      IrValue *p = param(f, optr, false, "p");
      call(f, e, release, p, NULL); ir_set_ret(e, NULL);
      ok_expect("a borrowed parameter released: R-BORROW", f, "R-BORROW"); }
    // a place lent `var` (OKR_LENT): `var r Res`, Res { mov p *i32 }, and `var b Box`
    IrType *res = ir_type_new(&A, IRT_STRUCT); res->linear = true; res->n_fields = 1;
    res->fields = arena_push_many_aligned(&A, IrType *, 1); res->fields[0] = optr;
    IrType *vres = ir_type_new(&A, IRT_PTR); vres->elem = res; vres->ptr_mut = true; vres->borrowed = true;
    IrType *vbox = ir_type_new(&A, IRT_PTR); vbox->elem = box; vbox->ptr_mut = true; vbox->borrowed = true;
    IrFunc *fill = fn("fill", unit, true); param(fill, vbox, false, "b");
#define TAKE(F, B, P) do { IrValue *q_ = ir_field_ptr(F, B, P, 0, optr), *v_ = ir_load(F, B, q_, optr); \
                           ir_consume(F, B, q_); call(F, B, release, v_, NULL); } while (0)
#define FILL(F, B, P) ir_store(F, B, ir_field_ptr(F, B, P, 0, optr), call(F, B, acquire, NULL, NULL))
    { IrFunc *f = fn("lent_left_out", unit, false); IrBlock *e = f->entry;
      IrValue *p = param(f, vres, false, "r");
      TAKE(f, e, p); ir_set_ret(e, NULL);
      ok_expect("a lent leaf out at the return: R-BORROW", f, "R-BORROW"); }
    { IrFunc *f = fn("lent_one_path", unit, false);
      IrValue *p = param(f, vres, false, "r"), *c = param(f, boolt, false, "c");
      IrBlock *e = f->entry, *t = ir_new_block(f), *j = ir_new_block(f);
      TAKE(f, e, p); ir_set_br_cond(e, c, t, j); FILL(f, t, p); ir_set_br(t, j); ir_set_ret(j, NULL);
      ok_expect("a lent leaf put back on one path only: R-BORROW", f, "R-BORROW"); }
    { IrFunc *f = fn("lent_overwritten", unit, false); IrBlock *e = f->entry;
      IrValue *p = param(f, vres, false, "r");
      FILL(f, e, p); ir_set_ret(e, NULL);
      ok_expect("a store over a live lent leaf: R-OVERWRITE", f, "R-OVERWRITE"); }
    { IrFunc *f = fn("lent_used_while_out", unit, false); IrBlock *e = f->entry;
      IrValue *p = param(f, vres, false, "r");
      IrFunc *look = fn("look_res", unit, true); param(look, vres, false, "r");
      TAKE(f, e, p); call(f, e, look, p, NULL); FILL(f, e, p); ir_set_ret(e, NULL);
      ok_expect("a lent place lent on while a leaf is out: R-READ", f, "R-READ"); }
    { IrFunc *f = fn("lent_sum_filled", unit, false);                 // `Empty: fill(var b)`, then nothing: it holds one now
      IrBlock *e = f->entry, *a = ir_new_block(f), *b = ir_new_block(f);
      IrValue *s = ir_alloca(f, e, box); s->owns = true;
      ir_store(f, e, s, call(f, e, make_box, NULL, NULL));
      IrValue *v = ir_load(f, e, s, box), *t = ir_sum_tag(f, e, v);
      ir_set_br_cond(e, ir_icmp(f, e, IR_CMP_EQ, t, ir_const_int(f, e, 0, t->type)), a, b);
      { IrValue *w = ir_load(f, a, s, box); ir_consume(f, a, s); call(f, a, drop_box, w, NULL); ir_set_ret(a, NULL); }
      call(f, b, fill, s, NULL); ir_set_ret(b, NULL);
      ok_expect("a sum known empty, lent `var` to a call: R-LEAK", f, "R-LEAK"); }
    { IrFunc *f = fn("lent_sum_filled_by_ref", unit, false);          // the same through `var r = var b`, made in the arm
      IrBlock *e = f->entry, *a = ir_new_block(f), *b = ir_new_block(f);
      IrValue *s = ir_alloca(f, e, box); s->owns = true;
      ir_store(f, e, s, call(f, e, make_box, NULL, NULL));
      IrValue *v = ir_load(f, e, s, box), *t = ir_sum_tag(f, e, v);
      ir_set_br_cond(e, ir_icmp(f, e, IR_CMP_EQ, t, ir_const_int(f, e, 0, t->type)), a, b);
      { IrValue *w = ir_load(f, a, s, box); ir_consume(f, a, s); call(f, a, drop_box, w, NULL); ir_set_ret(a, NULL); }
      IrValue *r = ir_alloca(f, b, vbox); ir_store(f, b, r, s);
      call(f, b, fill, ir_load(f, b, r, vbox), NULL); ir_set_ret(b, NULL);
      ok_expect("the same sum, lent through a reference: R-LEAK", f, "R-LEAK"); }
    { IrFunc *f = fn("returns_plain", pptr, false); IrBlock *e = f->entry;
      ir_set_ret(e, call(f, e, acquire, NULL, NULL));
      ok_expect("a resource returned as a plain pointer: R-RETURN", f, "R-RETURN"); }
    // R-KEEP: `mov i32`, a number that owes; the ways to give or lend it to what owes nothing, and each beside its right form
    { IrType *oi = ir_type_int(&A, 32, true); { IrType *c = ir_type_new(&A, IRT_INT); *c = *oi; c->linear = true; oi = c; }
      IrType *ps = ir_type_new(&A, IRT_STRUCT); ps->n_fields = 1; ps->fields = arena_push_many_aligned(&A, IrType *, 1); ps->fields[0] = i32;
      IrType *os = ir_type_new(&A, IRT_STRUCT); os->linear = true; os->n_fields = 1; os->fields = arena_push_many_aligned(&A, IrType *, 1); os->fields[0] = oi;
      IrType *soi = ir_type_new(&A, IRT_SLICE); soi->elem = oi; soi->ptr_mut = true; soi->borrowed = true;
      IrFunc *open = fn("open_n", oi, true), *cls = fn("close_n", unit, true); param(cls, oi, true, "n");
      IrFunc *drop = fn("drop_os", unit, true); param(drop, os, true, "s");
      IrFunc *over = fn("over_n", unit, true); param(over, rptr, false, "k"); over->params->is_var = true;
      IrFunc *look = fn("look_n", unit, true); param(look, sptr, false, "k");
      enum { TO_PLAIN, TO_OWED, CAST, CAST_UNSAFE, MAKE_PLAIN, MAKE_OWED, RET_PLAIN, RET_OWED, LEND, LEND_SHARED, LEND_UNSAFE, BIND, VIA_VIEW, VIA_VIEW_UNSAFE, NK };
      static const struct { const char *what, *rule; } W[NK] = {
        { "an owned number stored in a plain place", "R-KEEP" }, { "...in a place that owes", NULL }, { "...cast, then stored", "R-KEEP" },
        { "...cast in `unsafe`", NULL }, { "...given to a plain field", "R-KEEP" }, { "...to a field that owes", NULL },
        { "...returned as a plain number", "R-RETURN" }, { "...returned as one that owes", NULL }, { "...lent `var` as a plain number", "R-KEEP" },
        { "...lent to be read", NULL }, { "...lent `var` in `unsafe`", NULL }, { "...bound by `var r = var n`", "R-KEEP" },
        { "a plain number stored through a view of an owed one", "R-OVERWRITE" }, { "...in `unsafe`", NULL } };
      for (int k = 0; k < NK; k++) {
        char fname[32]; snprintf(fname, sizeof fname, "keep_%d", k);
        IrFunc *f = fn(fname, k == RET_PLAIN ? i32 : k == RET_OWED ? oi : unit, false); IrBlock *e = f->entry; IrValue *ret = NULL;
        if (k == VIA_VIEW || k == VIA_VIEW_UNSAFE) {
          IrValue *p = ir_slice_data(f, e, param(f, soi, false, "s"), oi);
          ir_store(f, e, p, ir_const_int(f, e, 3, i32)); e->instrs_tail->in_unsafe = k == VIA_VIEW_UNSAFE;
        } else {
          IrValue *n = ir_alloca(f, e, oi); n->owns = true;
          ir_store(f, e, n, call(f, e, open, NULL, NULL));
          if (k <= RET_OWED) {
            IrValue *v = ir_load(f, e, n, oi); ir_consume(f, e, n);
            if (k == TO_PLAIN || k == TO_OWED) {
              IrValue *q = ir_alloca(f, e, k == TO_OWED ? oi : i32); q->owns = true; ir_store(f, e, q, v);
              if (k == TO_OWED) { IrValue *w = ir_load(f, e, q, oi); ir_consume(f, e, q); call(f, e, cls, w, NULL); }
            } else if (k == CAST || k == CAST_UNSAFE) {
              IrInstr *c = ir_instr(f, IR_CAST, i32, 1); c->operands[0] = v; ir_emit(e, c); c->in_unsafe = k == CAST_UNSAFE;
              IrValue *q = ir_alloca(f, e, i32); q->owns = true; ir_store(f, e, q, c->result);
            } else if (k == MAKE_PLAIN || k == MAKE_OWED) {
              IrValue *s = ir_struct_new(f, e, k == MAKE_OWED ? os : ps, &v, 1);
              if (k == MAKE_OWED) call(f, e, drop, s, NULL);
            } else ret = v;
          } else {
            if (k == BIND) { IrValue *r = ir_alloca(f, e, rptr); ir_store(f, e, r, n); }
            else { call(f, e, k == LEND_SHARED ? look : over, n, NULL); e->instrs_tail->in_unsafe = k == LEND_UNSAFE; }
            IrValue *w = ir_load(f, e, n, oi); ir_consume(f, e, n); call(f, e, cls, w, NULL);
          }
        }
        ir_set_ret(e, ret);
        ok_expect(W[k].what, f, W[k].rule);
      } }
    { IrFunc *f = fn("loop_reacquires", unit, false);
      IrValue *c = param(f, boolt, false, "c");
      IrBlock *e = f->entry, *h = ir_new_block(f), *x = ir_new_block(f);
      ir_set_br(e, h);
      IrValue *v = call(f, h, acquire, NULL, NULL); ir_set_br_cond(h, c, h, x);
      call(f, x, release, v, NULL); ir_set_ret(x, NULL);
      ok_expect("a resource lost when the loop runs its root again: R-SCOPE", f, "R-SCOPE"); }
    { IrFunc *f = fn("moved_on_one_branch", unit, false);
      IrValue *c = param(f, boolt, false, "c");
      IrBlock *e = f->entry, *t = ir_new_block(f), *j = ir_new_block(f);
      IrValue *s = ir_alloca(f, e, ls); s->owns = true;
      IrValue *fld = ir_const_int(f, e, 7, i32);
      ir_store(f, e, s, ir_struct_new(f, e, ls, &fld, 1)); ir_set_br_cond(e, c, t, j);
      IrValue *v = ir_load(f, t, s, ls); ir_consume(f, t, s); call(f, t, sink_ls, v, NULL); ir_set_br(t, j);
      ir_set_ret(j, NULL);
      ok_expect("a linear value moved on one branch only: R-BRANCH", f, "R-BRANCH"); }
    { IrFunc *f = fn("indirect_call", unit, false); IrBlock *e = f->entry;
      IrValue *fp = param(f, pptr, false, "fp");
      IrValue *v = call(f, e, acquire, NULL, NULL);
      IrInstr *x = ir_instr(f, IR_CALL, NULL, 2); x->operands[0] = fp; x->operands[1] = v; ir_emit(e, x);
      call(f, e, release, v, NULL); ir_set_ret(e, NULL);
      ok_expect("a linear argument to a call the kernel cannot see: R-CALL", f, "R-CALL"); }
    { IrFunc *f = fn("no_owner", unit, false); IrBlock *e = f->entry;
      IrValue *v = ir_opaque(f, e, optr, false, "test", NULL, 0);
      call(f, e, release, v, NULL); ir_set_ret(e, NULL);
      ok_expect("a linear value of no known owner handed over: R-ESCAPE", f, "R-ESCAPE"); }
    { IrFunc *f = fn("wrong_arm_drops", unit, false);
      IrBlock *e = f->entry, *a = ir_new_block(f), *b = ir_new_block(f);
      IrValue *s = call(f, e, make_box, NULL, NULL), *t = ir_sum_tag(f, e, s);
      ir_set_br_cond(e, ir_icmp(f, e, IR_CMP_EQ, t, ir_const_int(f, e, 0, t->type)), a, b);
      ir_set_ret(a, NULL);                                            // Full, dropped
      call(f, b, release, ir_sum_payload(f, b, s, 0, 0, optr), NULL); ir_set_ret(b, NULL);
      ok_expect("the Full arm of a match drops its resource: R-LEAK", f, "R-LEAK"); }
    { // ★ a tag read in another block does not narrow: the place was written on the way (ok1's fix)
      IrFunc *f = fn("stale_tag", unit, false);
      IrBlock *e = f->entry, *bb = ir_new_block(f), *z = ir_new_block(f), *x = ir_new_block(f), *y = ir_new_block(f);
      IrValue *s = ir_alloca(f, e, box); s->owns = true;
      ir_store(f, e, s, call(f, e, make_box, NULL, NULL));
      IrValue *old = ir_load(f, e, s, box), *t = ir_sum_tag(f, e, old);
      ir_set_br_cond(e, ir_icmp(f, e, IR_CMP_EQ, t, ir_const_int(f, e, 1, t->type)), bb, z);
      ir_store(f, bb, s, call(f, bb, make_box, NULL, NULL));           // s is Empty here: no overwrite
      IrValue *t2 = ir_sum_tag(f, bb, old);                            // the OLD value's tag
      ir_set_br_cond(bb, ir_icmp(f, bb, IR_CMP_EQ, t2, ir_const_int(f, bb, 1, t2->type)), x, y);
      ir_set_ret(x, NULL);                                             // s may hold a Full box
      IrBlock *rel[2] = { y, z };
      for (int k = 0; k < 2; k++) { IrValue *v = ir_load(f, rel[k], s, box); ir_consume(f, rel[k], s);
                                    call(f, rel[k], drop_box, v, NULL); ir_set_ret(rel[k], NULL); }
      ok_expect("a stale tag test narrows nothing: R-LEAK", f, "R-LEAK"); }
    { // ★ ...nor through a sole predecessor that writes the place (the walk back stops at a write)
      IrFunc *f = fn("stale_tag_pred", unit, false);
      IrBlock *e = f->entry, *w = ir_new_block(f), *bb = ir_new_block(f), *z = ir_new_block(f), *x = ir_new_block(f), *y = ir_new_block(f);
      IrValue *s = ir_alloca(f, e, box); s->owns = true;
      ir_store(f, e, s, call(f, e, make_box, NULL, NULL));
      IrValue *old = ir_load(f, e, s, box), *t = ir_sum_tag(f, e, old);
      ir_set_br_cond(e, ir_icmp(f, e, IR_CMP_EQ, t, ir_const_int(f, e, 1, t->type)), w, z);
      ir_store(f, w, s, call(f, w, make_box, NULL, NULL)); ir_set_br(w, bb);   // written one block back
      ir_set_br_cond(bb, ir_icmp(f, bb, IR_CMP_EQ, t, ir_const_int(f, bb, 1, t->type)), x, y);
      ir_set_ret(x, NULL);                                             // s may hold a Full box
      IrBlock *rel[2] = { y, z };
      for (int k = 0; k < 2; k++) { IrValue *v = ir_load(f, rel[k], s, box); ir_consume(f, rel[k], s);
                                    call(f, rel[k], drop_box, v, NULL); ir_set_ret(rel[k], NULL); }
      ok_expect("a tag test past a write one block back: R-LEAK", f, "R-LEAK"); }
    { // ★ ...nor at a join, where one way in wrote the place
      IrFunc *f = fn("stale_tag_join", unit, false);
      IrBlock *e = f->entry, *m = ir_new_block(f), *p1 = ir_new_block(f), *p2 = ir_new_block(f), *j = ir_new_block(f),
              *z = ir_new_block(f), *x = ir_new_block(f), *y = ir_new_block(f);
      IrValue *c = param(f, boolt, false, "c"), *s = ir_alloca(f, e, box); s->owns = true;
      ir_store(f, e, s, call(f, e, make_box, NULL, NULL));
      IrValue *old = ir_load(f, e, s, box), *t = ir_sum_tag(f, e, old);
      ir_set_br_cond(e, ir_icmp(f, e, IR_CMP_EQ, t, ir_const_int(f, e, 1, t->type)), m, z);
      ir_set_br_cond(m, c, p1, p2);
      ir_store(f, p1, s, call(f, p1, make_box, NULL, NULL)); ir_set_br(p1, j);
      ir_set_br(p2, j);
      ir_set_br_cond(j, ir_icmp(f, j, IR_CMP_EQ, t, ir_const_int(f, j, 1, t->type)), x, y);
      ir_set_ret(x, NULL);
      IrBlock *rel[2] = { y, z };
      for (int k = 0; k < 2; k++) { IrValue *v = ir_load(f, rel[k], s, box); ir_consume(f, rel[k], s);
                                    call(f, rel[k], drop_box, v, NULL); ir_set_ret(rel[k], NULL); }
      ok_expect("a tag test at a join one way in wrote: R-LEAK", f, "R-LEAK"); }

    { IrFunc *f = fn("borrowed_array_into_struct", unit, false); IrBlock *e = f->entry;
      IrType *ep = ir_type_new(&A, IRT_PTR); ep->elem = optr;               // an array's address
      IrValue *p = param(f, ep, false, "a");                                  // borrowed
      call(f, e, drop_w, ir_struct_new(f, e, wty, &p, 1), NULL); ir_set_ret(e, NULL);
      ok_expect("a borrowed array copied into an owned struct: R-BORROW", f, "R-BORROW"); }

    // lm4b: `case &x` (IrInstr.lent) and the slot that gives a lent payload an address (IrValue.view). The kernel takes either
    // mark only where it checks: taken at its word, a payload and the sum it is in could both release one resource.
    IrType *rst = ir_type_new(&A, IRT_STRUCT); rst->linear = true; rst->n_fields = 2;       // Res { mov h *i32, v i32 }
    rst->fields = arena_push_many_aligned(&A, IrType *, 2); rst->fields[0] = optr; rst->fields[1] = i32;
    IrType *rfl = ir_type_new(&A, IRT_STRUCT); rfl->n_fields = 1;
    rfl->fields = arena_push_many_aligned(&A, IrType *, 1); rfl->fields[0] = rst;
    IrType *foo = ir_type_new(&A, IRT_SUM); foo->sname = nm("Foo"); foo->n_fields = 2; foo->linear = true;     // Foo { Value(Res), Empty }
    foo->fields = arena_push_many_aligned(&A, IrType *, 2); foo->fields[0] = rfl; foo->fields[1] = NULL;
    IrType *rsp = ir_type_new(&A, IRT_PTR); rsp->elem = rst; rsp->borrowed = true;                              // `r Res`: shared
    IrType *rmp = ir_type_new(&A, IRT_PTR); rmp->elem = rst; rmp->borrowed = true; rmp->ptr_mut = true;       // `var r Res`
    IrFunc *make_foo = fn("lc_make_foo", foo, true), *make_res = fn("lc_make_res", rst, true);
    IrFunc *drop_foo = fn("lc_drop_foo", unit, true); param(drop_foo, foo, true, "x");
    IrFunc *drop_res = fn("lc_drop_res", unit, true); param(drop_res, rst, true, "r");
    IrFunc *look_res = fn("lc_look_res", unit, false); param(look_res, rsp, false, "r");       // has a body
    ir_set_ret(look_res->entry, NULL); ir_finalize_cfg(look_res);
    IrFunc *look_ext = fn("lc_look_ext", unit, true); param(look_ext, rsp, false, "r");        // an extern
    IrFunc *poke_res = fn("lc_poke_res", unit, true); param(poke_res, rmp, false, "r");
    static const struct { const char *name, *what, *rule; } CL[] = {
        { "lent_field",        "`case &s` reads a field of its payload, then s is released", NULL },
        { "lent_shared",       "...lends the payload to a function that reads it", NULL },
        { "lent_unmarked",     "the same slot without the view mark: the payload is moved", "R-BORROW" },
        { "lent_loaded_out",   "a pointer loaded from a view slot is released", "R-BORROW" },
        { "lent_loaded_cast",  "...through a cast, and s never released", "R-BORROW" },
        { "lent_loaded_lent",  "...and only lent on", NULL },
        { "lent_loaded_late",  "...and lent on after s was released", "R-READ" },
        { "lent_twice",        "a view slot stored twice: no view", "R-BORROW" },
        { "lent_var",          "a view slot lent to a `var` parameter: no view", "R-BORROW" },
        { "lent_extern",       "...to an extern, whose body is not checked: no view", "R-BORROW" },
        { "lent_released",     "`case &s` releases its payload", "R-BORROW" },
        { "lent_after_drop",   "s released in the arm, then its payload is read", "R-READ" },
        { "lent_kept_drop",    "a view made, s released, then the view lent on", "R-READ" },
        { "lent_kept_block",   "a view made in one block and lent on in the next", NULL },
        { "lent_kept_block_drop", "...where s was released before", "R-READ" },
        { "lent_kept_store",   "a view stored into again in the next block: no view", "R-BORROW" },
        { "lent_leak",         "`case &s`, and s is never released", "R-LEAK" },
        { "view_of_an_owner",  "a view slot filled with a value this function owns", "R-ESCAPE" },
        { "lent_mark_on_move", "a lent mark on a `mov` load: an owner, so its payload is released", NULL },
        { "lent_mark_leak",    "...and only looked at: a leak", "R-LEAK" } };
    for (int k = 0; k < (int)(sizeof CL / sizeof *CL); k++) {
      const char *n = CL[k].name; IrFunc *f = fn(n, unit, false);
      IrBlock *e = f->entry, *bf = ir_new_block(f), *be = ir_new_block(f), *j = ir_new_block(f);
      bool moved = !strcmp(n, "lent_mark_on_move") || !strcmp(n, "lent_mark_leak"), drop = !strcmp(n, "lent_after_drop") || !strcmp(n, "lent_loaded_late") || !strcmp(n, "lent_kept_drop") || !strcmp(n, "lent_kept_block_drop");
      IrValue *s = ir_alloca(f, e, foo); s->owns = true; ir_store(f, e, s, call(f, e, make_foo, NULL, NULL));
      IrValue *v = ir_load(f, e, s, foo); e->instrs_tail->lent = true;                      // `case &s`
      if (moved) ir_consume(f, e, s);                                                      // ...as the `mov` lowering
      IrValue *t = ir_sum_tag(f, e, v);
      ir_set_br_cond(e, ir_icmp(f, e, IR_CMP_EQ, t, ir_const_int(f, e, 0, t->type)), bf, be);
      IrValue *pl = ir_sum_payload(f, bf, v, 0, 0, rst);
      if (!strcmp(n, "lent_after_drop")) { IrValue *w = ir_load(f, bf, s, foo); ir_consume(f, bf, s); call(f, bf, drop_foo, w, NULL); }
      if (!strcmp(n, "lent_released") || !strcmp(n, "lent_mark_on_move")) call(f, bf, drop_res, pl, NULL);
      else if (strcmp(n, "lent_mark_leak")) {
          IrValue *tmp = ir_alloca(f, bf, rst); tmp->owns = true; tmp->view = strcmp(n, "lent_unmarked") != 0;
          ir_store(f, bf, tmp, !strcmp(n, "view_of_an_owner") ? call(f, bf, make_res, NULL, NULL) : pl);
          if (!strcmp(n, "lent_twice")) ir_store(f, bf, tmp, pl);
          if (!strncmp(n, "lent_kept_", 10)) {
              if (drop) { IrValue *w = ir_load(f, bf, s, foo); ir_consume(f, bf, s); call(f, bf, drop_foo, w, NULL); }
              if (strcmp(n, "lent_kept_drop")) { IrBlock *b2 = ir_new_block(f); ir_set_br(bf, b2); bf = b2; }
              if (!strcmp(n, "lent_kept_store")) ir_store(f, bf, tmp, pl);
              call(f, bf, look_res, tmp, NULL);
          } else if (!strcmp(n, "lent_loaded_out")) call(f, bf, release, ir_load(f, bf, ir_field_ptr(f, bf, tmp, 0, optr), optr), NULL);
          else if (!strcmp(n, "lent_loaded_cast")) {
              IrValue *h = ir_load(f, bf, ir_field_ptr(f, bf, tmp, 0, optr), optr);
              IrInstr *cx = ir_instr(f, IR_CAST, optr, 1); cx->operands[0] = h; ir_emit(bf, cx); call(f, bf, release, cx->result, NULL);
          } else if (!strncmp(n, "lent_loaded_l", 13)) {
              IrValue *h = ir_load(f, bf, ir_field_ptr(f, bf, tmp, 0, optr), optr);
              if (drop) { IrValue *w = ir_load(f, bf, s, foo); ir_consume(f, bf, s); call(f, bf, drop_foo, w, NULL); }
              call(f, bf, peek, h, NULL);
          } else if (!strcmp(n, "lent_var")) call(f, bf, poke_res, tmp, NULL);
          else if (!strcmp(n, "lent_shared")) call(f, bf, look_res, tmp, NULL);
          else if (!strcmp(n, "lent_extern")) call(f, bf, look_ext, tmp, NULL);
          else ir_load(f, bf, ir_field_ptr(f, bf, tmp, 1, i32), i32);
      }
      ir_set_br(bf, j); ir_set_br(be, j);
      if (!moved && !drop && strcmp(n, "lent_leak") && strcmp(n, "lent_loaded_cast")) { IrValue *w = ir_load(f, j, s, foo); ir_consume(f, j, s); call(f, j, drop_foo, w, NULL); }
      if (drop) { IrValue *w = ir_load(f, be, s, foo); ir_consume(f, be, s); call(f, be, drop_foo, w, NULL); }
      ir_set_ret(j, NULL);
      ok_expect(CL[k].what, f, CL[k].rule); }
    // ...and only of a value that is lent: a view of a plain load, or of a value nobody is known to own, would drop a duty.
    { IrType *two = ir_type_new(&A, IRT_STRUCT); two->linear = true; two->n_fields = 2;
      two->fields = arena_push_many_aligned(&A, IrType *, 2); two->fields[0] = two->fields[1] = optr;
      IrFunc *mk2 = fn("lc_mk2", two, true);
      for (int k = 0; k < 2; k++) {
        IrFunc *f = fn(k ? "view_of_unknown" : "view_of_plain_load", unit, false); IrBlock *e = f->entry; IrValue *v;
        if (k) { IrInstr *o = ir_instr(f, IR_OPAQUE, two, 0); ir_emit(e, o); v = o->result; }
        else { IrValue *s = ir_alloca(f, e, two); s->owns = true; ir_store(f, e, s, call(f, e, mk2, NULL, NULL)); v = ir_load(f, e, s, two); }
        IrValue *t = ir_alloca(f, e, two); t->owns = true; t->view = true; ir_store(f, e, t, v);
        IrValue *h = ir_load(f, e, ir_field_ptr(f, e, t, 0, optr), optr);
        if (!k) call(f, e, release, h, NULL);
        ir_set_ret(e, NULL);
        ok_expect(k ? "a view of a value of no known owner" : "a view of a plain load, one of its two resources released", f, "R-ESCAPE"); } }
    { IrFunc *f = fn("coarg_same", unit, false); IrBlock *e = f->entry;
      IrValue *a = ir_alloca(f, e, i32); ir_store(f, e, a, ir_const_int(f, e, 1, i32));
      call(f, e, wr, a, a); ir_set_ret(e, NULL);
      ok_expect("one slot to a written and a read parameter: R-COARG", f, "R-COARG"); }
    { IrFunc *f = fn("coarg_param_twice", unit, false); IrBlock *e = f->entry;
      IrValue *p = param(f, rptr, false, "p");
      call(f, e, wr, p, p); ir_set_ret(e, NULL);
      ok_expect("one parameter to both: R-COARG", f, "R-COARG"); }
    { IrFunc *f = fn("coarg_through_slot", unit, false); IrBlock *e = f->entry;
      IrValue *a = ir_alloca(f, e, i32); ir_store(f, e, a, ir_const_int(f, e, 1, i32));
      IrValue *r = ir_alloca(f, e, rptr); ir_store(f, e, r, a);              // `var r = var a`
      call(f, e, wr, ir_load(f, e, r, rptr), a); ir_set_ret(e, NULL);
      ok_expect("a reference binding of the slot beside it: R-COARG", f, "R-COARG"); }
    { IrFunc *f = fn("coarg_after_join", unit, false); IrBlock *e = f->entry;
      IrValue *c = param(f, boolt, false, "c");
      IrValue *a = ir_alloca(f, e, i32), *b = ir_alloca(f, e, i32), *r = ir_alloca(f, e, rptr);
      ir_store(f, e, a, ir_const_int(f, e, 1, i32)); ir_store(f, e, b, ir_const_int(f, e, 2, i32));
      ir_store(f, e, r, b);
      IrBlock *t = ir_new_block(f), *j = ir_new_block(f);
      ir_set_br_cond(e, c, t, j); ir_store(f, t, r, a); ir_set_br(t, j);    // r is a or b
      call(f, j, wr, a, ir_load(f, j, r, rptr)); ir_set_ret(j, NULL);
      ok_expect("a reference that may be either slot after a join: R-COARG", f, "R-COARG"); }
    { IrFunc *f = fn("two_loads_one_consume", optr, false); IrBlock *e = f->entry;   // `defer close(mov f); return f`
      IrValue *s = ir_alloca(f, e, optr); ir_store(f, e, s, call(f, e, acquire, NULL, NULL));
      IrValue *r = ir_load(f, e, s, optr), *v = ir_load(f, e, s, optr); ir_consume(f, e, s); call(f, e, release, v, NULL);
      ir_set_ret(e, r);
      ok_expect("a slot loaded twice before one move, both used", f, "R-READ"); }
    { IrFunc *f = fn("dyn_refill_other_index", unit, false); IrBlock *e = f->entry;  // mov a[i]; a[j] = v
      IrValue *a = ir_alloca_array(f, e, arr), *is = ir_alloca(f, e, i32), *js = ir_alloca(f, e, i32);
      for (int k = 0; k < 2; k++) ir_store(f, e, ir_elem_ptr(f, e, a, ir_const_int(f, e, k, i32), optr), call(f, e, acquire, NULL, NULL));
      ir_store(f, e, is, ir_const_int(f, e, 1, i32)); ir_store(f, e, js, ir_const_int(f, e, 0, i32));
      IrValue *v = ir_load(f, e, ir_elem_ptr(f, e, a, ir_load(f, e, is, i32), optr), optr);
      ir_consume(f, e, ir_elem_ptr(f, e, a, ir_load(f, e, is, i32), optr)); call(f, e, release, v, NULL);
      ir_store(f, e, ir_elem_ptr(f, e, a, ir_load(f, e, js, i32), optr), call(f, e, acquire, NULL, NULL));
      ir_set_ret(e, NULL);
      ok_expect("a move at a[i], a store at a[j]: R-OVERWRITE", f, "R-OVERWRITE"); }
    printf("── correct functions that must pass ──\n");
    { IrFunc *f = fn("dyn_refill", unit, false); IrBlock *e = f->entry;   // mov a[i]; a[i] = v; then a released
      IrValue *a = ir_alloca_array(f, e, arr), *is = ir_alloca(f, e, i32);
      for (int k = 0; k < 2; k++) ir_store(f, e, ir_elem_ptr(f, e, a, ir_const_int(f, e, k, i32), optr), call(f, e, acquire, NULL, NULL));
      ir_store(f, e, is, ir_const_int(f, e, 1, i32));
      IrValue *v = ir_load(f, e, ir_elem_ptr(f, e, a, ir_load(f, e, is, i32), optr), optr);
      ir_consume(f, e, ir_elem_ptr(f, e, a, ir_load(f, e, is, i32), optr)); call(f, e, release, v, NULL);
      ir_store(f, e, ir_elem_ptr(f, e, a, ir_load(f, e, is, i32), optr), call(f, e, acquire, NULL, NULL));
      for (int k = 0; k < 2; k++) {
          IrValue *ek = ir_elem_ptr(f, e, a, ir_const_int(f, e, k, i32), optr);
          IrValue *w = ir_load(f, e, ek, optr); ir_consume(f, e, ek); call(f, e, release, w, NULL);
      }
      ir_set_ret(e, NULL);
      ok_expect("a move at a computed a[i], then a[i] refilled", f, NULL); }
    { IrFunc *f = fn("dyn_transform", unit, false); IrBlock *e = f->entry;   // a[i] = g(mov a[i]): the destination's i first
      IrValue *a = ir_alloca_array(f, e, arr), *is = ir_alloca(f, e, i32);
      for (int k = 0; k < 2; k++) ir_store(f, e, ir_elem_ptr(f, e, a, ir_const_int(f, e, k, i32), optr), call(f, e, acquire, NULL, NULL));
      ir_store(f, e, is, ir_const_int(f, e, 1, i32));
      IrValue *dst = ir_elem_ptr(f, e, a, ir_load(f, e, is, i32), optr);
      IrValue *v = ir_load(f, e, ir_elem_ptr(f, e, a, ir_load(f, e, is, i32), optr), optr);
      ir_consume(f, e, ir_elem_ptr(f, e, a, ir_load(f, e, is, i32), optr)); call(f, e, release, v, NULL);
      ir_store(f, e, dst, call(f, e, acquire, NULL, NULL));
      for (int k = 0; k < 2; k++) {
          IrValue *ek = ir_elem_ptr(f, e, a, ir_const_int(f, e, k, i32), optr);
          IrValue *w = ir_load(f, e, ek, optr); ir_consume(f, e, ek); call(f, e, release, w, NULL);
      }
      ir_set_ret(e, NULL);
      ok_expect("a[i] refilled through an address formed before the move", f, NULL); }
    { IrFunc *f = fn("array_into_struct", unit, false); IrBlock *e = f->entry;
      IrValue *a = ir_alloca_array(f, e, arr);
      for (int k = 0; k < 2; k++)
          ir_store(f, e, ir_elem_ptr(f, e, a, ir_const_int(f, e, k, i32), optr), call(f, e, acquire, NULL, NULL));
      call(f, e, drop_w, ir_struct_new(f, e, wty, &a, 1), NULL); ir_set_ret(e, NULL);
      ok_expect("an array moved into a struct by its address", f, NULL); }
    { IrFunc *f = fn("coarg_two_slots", unit, false); IrBlock *e = f->entry;
      IrValue *a = ir_alloca(f, e, i32), *b = ir_alloca(f, e, i32), *r = ir_alloca(f, e, rptr);
      ir_store(f, e, a, ir_const_int(f, e, 1, i32)); ir_store(f, e, b, ir_const_int(f, e, 2, i32));
      ir_store(f, e, r, b);
      call(f, e, wr, a, ir_load(f, e, r, rptr)); ir_set_ret(e, NULL);
      ok_expect("two slots, one through a reference binding", f, NULL); }
    { IrFunc *f = fn("coarg_unwritten", unit, false); IrBlock *e = f->entry;
      IrValue *a = ir_alloca(f, e, i32); ir_store(f, e, a, ir_const_int(f, e, 1, i32));
      call(f, e, rd2, a, a); ir_set_ret(e, NULL);
      ok_expect("one slot to two parameters the callee never writes", f, NULL); }
    { IrFunc *f = fn("coarg_two_params", unit, false); IrBlock *e = f->entry;
      IrValue *p = param(f, rptr, false, "p"), *q = param(f, sptr, false, "q");
      call(f, e, wr, p, q); ir_set_ret(e, NULL);
      ok_expect("two parameters, each to one", f, NULL); }
    { IrFunc *f = fn("lent_refilled", unit, false); IrBlock *e = f->entry;
      IrValue *p = param(f, vres, false, "r");
      TAKE(f, e, p); FILL(f, e, p); ir_set_ret(e, NULL);
      ok_expect("a lent leaf taken out and put back", f, NULL); }
    { IrFunc *f = fn("lent_panics", unit, false);
      IrValue *p = param(f, vres, false, "r"), *c = param(f, boolt, false, "c");
      IrBlock *e = f->entry, *t = ir_new_block(f), *j = ir_new_block(f);
      TAKE(f, e, p); ir_set_br_cond(e, c, t, j); ir_set_unreachable(t); FILL(f, j, p); ir_set_ret(j, NULL);
      ok_expect("a lent leaf out where the path never returns", f, NULL); }
    { IrFunc *f = fn("lent_swapped", unit, false); IrBlock *e = f->entry;
      IrValue *p = param(f, vres, false, "a"), *q = param(f, vres, false, "b");
      IrValue *pp = ir_field_ptr(f, e, p, 0, optr), *qp = ir_field_ptr(f, e, q, 0, optr);
      IrValue *x = ir_load(f, e, pp, optr); ir_consume(f, e, pp);
      IrValue *y = ir_load(f, e, qp, optr); ir_consume(f, e, qp);
      ir_store(f, e, pp, y); ir_store(f, e, qp, x); ir_set_ret(e, NULL);
      ok_expect("two lent places exchanged", f, NULL); }
    { IrFunc *f = fn("acquire_release", unit, false); IrBlock *e = f->entry;
      call(f, e, release, call(f, e, acquire, NULL, NULL), NULL); ir_set_ret(e, NULL);
      ok_expect("acquire, then release", f, NULL); }
    { IrFunc *f = fn("slot_round_trip", unit, false); IrBlock *e = f->entry;
      IrValue *s = ir_alloca(f, e, optr); s->owns = true;
      ir_store(f, e, s, call(f, e, acquire, NULL, NULL));
      call(f, e, peek, ir_load(f, e, s, optr), NULL);
      IrValue *v = ir_load(f, e, s, optr); ir_consume(f, e, s); call(f, e, release, v, NULL);
      ir_store(f, e, s, call(f, e, acquire, NULL, NULL));              // live again after the move
      IrValue *v2 = ir_load(f, e, s, optr); ir_consume(f, e, s); call(f, e, release, v2, NULL);
      ir_set_ret(e, NULL);
      ok_expect("a slot: store, borrow, move, store again, move", f, NULL); }
    { IrFunc *f = fn("match_releases", unit, false);
      IrBlock *e = f->entry, *a = ir_new_block(f), *b = ir_new_block(f);
      IrValue *s = call(f, e, make_box, NULL, NULL), *t = ir_sum_tag(f, e, s);
      ir_set_br_cond(e, ir_icmp(f, e, IR_CMP_EQ, t, ir_const_int(f, e, 1, t->type)), a, b);
      ir_set_ret(a, NULL);                                            // Empty owns nothing
      call(f, b, release, ir_sum_payload(f, b, s, 0, 0, optr), NULL); ir_set_ret(b, NULL);
      ok_expect("a match: Empty returns, Full releases its payload", f, NULL); }
    { IrFunc *f = fn("loop_releases", unit, false);
      IrValue *c = param(f, boolt, false, "c");
      IrBlock *e = f->entry, *h = ir_new_block(f), *x = ir_new_block(f);
      ir_set_br(e, h);
      call(f, h, release, call(f, h, acquire, NULL, NULL), NULL); ir_set_br_cond(h, c, h, x);
      ir_set_ret(x, NULL);
      ok_expect("a loop that acquires and releases each time", f, NULL); }
    { IrFunc *f = fn("returns_owner", optr, false); IrBlock *e = f->entry;
      ir_set_ret(e, call(f, e, acquire, NULL, NULL));
      ok_expect("a resource returned as `mov`", f, NULL); }

    printf("── a call through a pointer (ic2) ──\n");
    // `*func(Box) i32` lends its argument; `*func(mov Box)` takes it. The modes are bits of the
    // function type (fn_lent: bit j set when parameter j is a borrow), and every function's
    // address must carry its own parameters' modes.
    {
      IrType *ft_lend = ir_type_new(&A, IRT_FUNC); ft_lend->elem = unit; ft_lend->n_fields = 1;
      ft_lend->fields = arena_push_many_aligned(&A, IrType *, 1); ft_lend->fields[0] = optr; ft_lend->fn_lent = 1;
      IrType *ft_mov = ir_type_new(&A, IRT_FUNC); *ft_mov = *ft_lend; ft_mov->fn_lent = 0;
      IrType *ft_none = ir_type_new(&A, IRT_FUNC); ft_none->elem = unit;           // no parameters given
      IrType *pf_lend = ir_type_new(&A, IRT_PTR); pf_lend->elem = ft_lend;
      IrType *pf_mov = ir_type_new(&A, IRT_PTR); pf_mov->elem = ft_mov;
      IrType *pf_none = ir_type_new(&A, IRT_PTR); pf_none->elem = ft_none;
      #define ICALL(f, e, fp, a) do { IrInstr *x_ = ir_instr(f, IR_CALL, NULL, 2); x_->operands[0] = fp; x_->operands[1] = a; ir_emit(e, x_); } while (0)
      { IrFunc *f = fn("lent_through_pointer", unit, false); IrBlock *e = f->entry;
        IrValue *fp = param(f, pf_lend, false, "fp"), *v = call(f, e, acquire, NULL, NULL);
        ICALL(f, e, fp, v); call(f, e, release, v, NULL); ir_set_ret(e, NULL);
        ok_expect("lent through a pointer, then released: accepts", f, NULL); }
      { IrFunc *f = fn("lent_through_pointer_leaked", unit, false); IrBlock *e = f->entry;
        IrValue *fp = param(f, pf_lend, false, "fp"), *v = call(f, e, acquire, NULL, NULL);
        ICALL(f, e, fp, v); ir_set_ret(e, NULL);
        ok_expect("lent through a pointer, never released: R-LEAK", f, "R-LEAK"); }
      { IrFunc *f = fn("moved_through_pointer", unit, false); IrBlock *e = f->entry;
        IrValue *fp = param(f, pf_mov, false, "fp"), *v = call(f, e, acquire, NULL, NULL);
        ICALL(f, e, fp, v); ir_set_ret(e, NULL);
        ok_expect("moved through a pointer: accepts", f, NULL); }
      { IrFunc *f = fn("moved_through_pointer_released", unit, false); IrBlock *e = f->entry;
        IrValue *fp = param(f, pf_mov, false, "fp"), *v = call(f, e, acquire, NULL, NULL);
        ICALL(f, e, fp, v); call(f, e, release, v, NULL); ir_set_ret(e, NULL);
        ok_expect("moved through a pointer, then released: refused", f, "R-"); }
      { IrFunc *f = fn("past_the_pointer_arity", unit, false); IrBlock *e = f->entry;
        IrValue *fp = param(f, pf_none, false, "fp"), *v = call(f, e, acquire, NULL, NULL);
        ICALL(f, e, fp, v); call(f, e, release, v, NULL); ir_set_ret(e, NULL);
        ok_expect("a linear argument past the type's parameters: R-CALL", f, "R-CALL"); }
      // the address of `release(mov p)` typed as lending its parameter
      { IrFunc *f = fn("address_with_wrong_modes", unit, false); IrBlock *e = f->entry;
        ir_func_ref(f, e, release->name, pf_lend); ir_set_ret(e, NULL);
        ok_expect("a function's address typed lent where it takes: R-CALL", f, "R-CALL"); }
      { IrFunc *f = fn("address_with_its_modes", unit, false); IrBlock *e = f->entry;
        ir_func_ref(f, e, release->name, pf_mov); ir_set_ret(e, NULL);
        ok_expect("a function's address with its own modes: accepts", f, NULL); }
      { IrFunc *f = fn("address_with_wrong_arity", unit, false); IrBlock *e = f->entry;
        ir_func_ref(f, e, release->name, pf_none); ir_set_ret(e, NULL);
        ok_expect("a function's address with fewer parameters: R-CALL", f, "R-CALL"); }
      #undef ICALL
    }

    printf("── two fields of a lent struct (kf1) ──\n");
    { IrType *vt = ir_type_new(&A, IRT_STRUCT); vt->n_fields = 2; vt->fields = arena_push_many_aligned(&A, IrType *, 2); vt->fields[0] = vt->fields[1] = i32;
      IrType *xt = ir_type_new(&A, IRT_STRUCT); xt->n_fields = 2; xt->fields = arena_push_many_aligned(&A, IrType *, 2); xt->fields[0] = vt; xt->fields[1] = vt;
      IrType *vx = ir_type_new(&A, IRT_PTR); vx->elem = xt; vx->ptr_mut = true; vx->borrowed = true;
      enum { APART, INNER, SAME, WHOLE, PAST_CAST, PAST_UNSAFE, OTHER_BASE, NF };
      static const struct { const char *what, *rule; } F[NF] = {
        { "x.a.0 and x.b.0, x lent", NULL }, { "x.a.0 and x.a.1, x.a formed twice", NULL }, { "x.a.0 and x.a.0", "R-COARG" }, { "x.a and x.a.1", "R-COARG" },
        { "x.a and, past a cast, x.b", "R-COARG" }, { "x.a and, formed in `unsafe`, x.b", "R-COARG" }, { "x.a and y.b, y a cast of x", "R-COARG" } };
      for (int k = 0; k < NF; k++) {
        char fname[32]; snprintf(fname, sizeof fname, "fields_%d", k);
        IrFunc *f = fn(fname, unit, false); IrBlock *e = f->entry; IrValue *x = param(f, vx, false, "x"), *y = x, *p, *q;
        if (k == OTHER_BASE) { IrInstr *c = ir_instr(f, IR_CAST, vx, 1); c->operands[0] = x; ir_emit(e, c); y = c->result; }
        p = ir_field_ptr(f, e, x, 0, vt); q = ir_field_ptr(f, e, y, k == APART || k >= PAST_CAST ? 1 : 0, vt);
        if (k == PAST_UNSAFE) e->instrs_tail->in_unsafe = true;
        if (k == PAST_CAST) { IrInstr *c = ir_instr(f, IR_CAST, rptr, 1); c->operands[0] = q; ir_emit(e, c); q = c->result; }
        if (k <= SAME) p = ir_field_ptr(f, e, p, 0, i32);
        if (k <= WHOLE) q = ir_field_ptr(f, e, q, k == INNER || k == WHOLE ? 1 : 0, i32);
        call(f, e, wr, p, q); ir_set_ret(e, NULL);
        ok_expect(F[k].what, f, F[k].rule);
      } }
    printf("── witnesses the check must refuse ──\n");
    { IrFunc *f = fn("witnessed", unit, false);
      IrValue *c = param(f, boolt, false, "c");
      IrBlock *e = f->entry, *h = ir_new_block(f), *x = ir_new_block(f);
      ir_set_br(e, h);
      call(f, h, release, call(f, h, acquire, NULL, NULL), NULL); ir_set_br_cond(h, c, h, x);
      ir_set_ret(x, NULL); ir_finalize_cfg(f);
      JMem m = jmem_over(R, REGION); OkK K; OkWitness w; char why[400];
      bool built = ok_setup(&K, f, mod_head, &m, 1000000) && own_find(&K, &w);
      check("the least witness is found", built);
      if (built) {
          check("the least witness is accepted", own_kernel_check(&K, &w, why, sizeof why));
          int clears = 0, refused = 0;                      // every bit is needed
          for (int32_t b = 0; b < w.nb; b++)
              for (int32_t i = 0; i < w.nleaf; i++)
                  for (int k = 0; k < 32; k++) {
                      OkS bit = (OkS)1 << k;
                      if (!(w.in[b][i] & bit)) continue;
                      w.in[b][i] &= ~bit; clears++;
                      refused += !own_kernel_check(&K, &w, why, sizeof why);
                      w.in[b][i] |= bit;
                  }
          printf("    %d single-bit clears, %d refused\n", clears, refused);
          check("every single-bit clear of the witness is refused", clears > 0 && refused == clears);
          w.nb--; check("a witness of the wrong shape is refused", !own_kernel_check(&K, &w, why, sizeof why) && strncmp(why, "WITNESS", 7) == 0); w.nb++;
          OkS keep = w.in[f->entry->id][0]; w.in[f->entry->id][0] = OK_M;
          check("an entry state without the initial one is refused", !own_kernel_check(&K, &w, why, sizeof why) && strstr(why, "entry"));
          w.in[f->entry->id][0] = keep;
          check("the same witness is accepted again", own_kernel_check(&K, &w, why, sizeof why));
          K.budget = 3;
          check("a spent work budget refuses", !own_kernel_check(&K, &w, why, sizeof why) && strstr(why, "budget"));
      }
    // W2: r is stored on both paths, with the same place, so at j it is a. (Two different places
    // would join to "not known", which overlaps d too: the lattice has one root per reference.)
    { IrFunc *f = fn("witnessed_w2", unit, false); IrBlock *e = f->entry;
      IrValue *c = param(f, boolt, false, "c");
      IrValue *a = ir_alloca(f, e, i32), *b = ir_alloca(f, e, i32), *d = ir_alloca(f, e, i32), *r = ir_alloca(f, e, rptr);
      ir_store(f, e, a, ir_const_int(f, e, 1, i32)); ir_store(f, e, b, ir_const_int(f, e, 2, i32));
      ir_store(f, e, d, ir_const_int(f, e, 3, i32)); ir_store(f, e, r, a);
      IrBlock *t = ir_new_block(f), *j = ir_new_block(f);
      ir_set_br_cond(e, c, t, j); ir_store(f, t, r, a); ir_set_br(t, j);
      call(f, j, wr, d, ir_load(f, j, r, rptr)); ir_set_ret(j, NULL); ir_finalize_cfg(f);
      (void)b;
      JMem m = jmem_over(R, REGION); OkK K; OkWitness w; char why[400];
      bool built = ok_setup(&K, f, mod_head, &m, 1000000) && own_find(&K, &w);
      check("W2: the least witness is accepted", built && own_kernel_check(&K, &w, why, sizeof why));
      int tried = 0, refused = 0;
      for (int32_t bb = 0; built && bb < w.nb; bb++)
          for (int32_t i = 0; i < w.nleaf; i++) {
              OkP keep = w.pin[bb][i];
              if (keep.t == OKT_BOT) continue;
              w.pin[bb][i] = OK_PBOT; tried++;
              refused += !own_kernel_check(&K, &w, why, sizeof why);
              w.pin[bb][i] = keep;
          }
      printf("    %d provenance narrowings, %d refused\n", tried, refused);
      check("W2: every provenance narrowed to nothing is refused", tried > 0 && refused == tried);
      if (built) { OkP keep = w.pin[j->id][3]; w.pin[j->id][3] = OK_PTOP;
                   check("W2: r not known at j makes the call R-COARG", !own_kernel_check(&K, &w, why, sizeof why) && strstr(why, "R-COARG"));
                   w.pin[j->id][3] = keep; } }
      JMem tiny = jmem_over(R, 64); OkK K2;
      check("a region too small to lay out refuses", !ok_setup(&K2, f, mod_head, &tiny, 1000000)); }

    printf("=================================================================\n");
    printf(failures ? "own kernel: %d FAILURE(S)\n" : "own kernel: ALL PASSED\n", failures);
    free(R);
    return failures ? 1 : 0;
}
