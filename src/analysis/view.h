// analysis/view.h: A SLICE IS A BORROW OF WHAT IT VIEWS (sb1, hole 62).
//
//     s = view(b)            // a slice of b's buffer
//     close(mov b)           // frees it
//     return s[0]            // read a freed buffer, in safe code
//
// borrow.h made a loan for a `var` reference that outlives its statement, and none for a slice. The
// rule: while a slice is still used, what it views may not be written, freed, moved, replaced or lent
// `var`. Three questions answer it, for one function at a time:
//
//   1. WHAT DOES A VALUE VIEW? (vw_mem, vw_held) Memory is named by a place and how it is reached:
//        SELF  the storage of the place itself                     a[0..4], b.d[0..2]
//        PTR   memory a pointer (or an owned slice) held there reaches: the owner's own buffer   b.p.d[0..n]
//        VIEW  memory a plain slice held there views: somebody else's                            l.src
//      A call answers with its callee's summary: which of the three it may return for each parameter.
//   2. WHAT CHANGES MEMORY? (vw_events) a store, a move, a `var` argument, and a temporary made again.
//      Writing the place `b` ends views of SELF, not of what a pointer in it reaches; moving or lending
//      it ends both; neither ends a view of what its slices view.
//   3. WHAT KEEPS A VIEW ALIVE? A creation (a value made, a store into a slot, a callee that keeps an
//      argument) reaches a change with no overwriting between, and something that can still yield the
//      slice is read after it. A place behind a parameter is read by the caller at the exit.
//
// AN ADDRESS INTO A BUFFER IS A VIEW OF IT TOO (ea1, hole 72). `wr(var v.items[0], grow(var v))` takes the address
// first, and grow frees the buffer; so do `for x in v.items { grow(var v) }`, `v.items[0] = growb(var v)` and
// a `var` binding of an element. Only memory behind an owner's pointer can go away under an address, and only
// when the owner is lent `var` or moved: writing it, or the owner's own storage, is no fault here.
//
// ★ AN ORIGIN THAT IS NOT KNOWN MAY BE ANYTHING (holes 101 to 104). An empty answer means "views nothing", and it was also
// what a case that nobody had thought of gave: a payload of an enum that came by value, a struct that C gave back. So each
// question ends in `top`, and what views nothing says so by name: a constant, a text, a function, an empty slice, and a
// raw pointer, which lends nothing (spec 11), so that a slice made from one of unknown origin is no loan. The rest
// fails closed: past the step budget a view is of anything.
#ifndef LAIN_VIEW_H
#define LAIN_VIEW_H
#include "linearity.h"    // lin_has_release_obligation: does a value of this type own something?

typedef enum { VW_SELF, VW_PTR, VW_VIEW } VwKind;
// `at`: the place (SELF) or where the pointer or slice is held. `in`: the projections inside that memory.
// `loose`: somewhere inside, so nothing is appended. `deep`: seen by a slice stored in the viewed memory. `behind`: reached
// by a pointer that lies in it, `x[0].p.d[0..4]` with x a slice: lending x[0] as `var` ends it, and `x[0] = y` does not.
typedef struct { VwKind kind; bool loose, deep, behind; IrPlace at, in; } VwMem;
typedef struct { VwMem *m; int n, cap; bool top; } VwMems;
typedef struct { int d, k; unsigned bits; } VwKeep;            // the callee stores a view of k into d
#define VW_B_MEM  1u                                           // the memory the argument itself points into
#define VW_B_PTR  2u                                           // memory a pointer inside it reaches
#define VW_B_HELD 4u                                           // what slices inside it view, and slices in that, to any depth: vw_reach
typedef struct { IrFunc *f; unsigned char ret[64]; VwKeep *keep; int nkeep, ckeep; bool top; } VwSum;

typedef struct {
    IrInstr *i; IrBlock *b;
    VwMems to;                                                 // a store of slices: where to
    VwMems rd;                                                 // memory holding slices that this reads
    int8_t to_state;                                           // 0 not asked, 1 being asked, 2 known
} VwIns;
typedef struct {
    IrFunc *f, *mod; IrInstr **def; IrValue **par; int nvar;
    VwIns *ins; int n; int *first, *last; int nb;              // by block id: [first, last)
    long steps; int asking;                                    // steps: of the question being answered
    const char *before; int held_q;                            // vw_check_rivals: what the call at held_q is handed
} Vw;
typedef struct VwPath { int id; const struct VwPath *up; } VwPath;
#define VW_STEPS 60000
#define VW_FIELDS 8
#define VW_ANY (-1)
#define VW_SUM_STEP(v, j) (1000 * ((v) + 1) + (j))

static void *vw_grow(void *p, size_t n) {
    p = realloc(p, n); if (!p) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
    return p;
}
// The types a walk has been in: a type may hold a slice of itself (`Node { kids Node[] }`), and many of one other. False:
// asked before, or too many to remember (*full: the walk answers yes).
typedef struct { const IrType *t[64]; int n; bool full; } VwSeen;
static bool vw_first(VwSeen *s, const IrType *t) {
    for (int k = 0; k < s->n; k++) if (s->t[k] == t) return false;      // not by name: two enums may each have a `Some`
    if (s->n == 64) { s->full = true; return false; }
    s->t[s->n++] = t; return true;
}
// Can a value of this type yield a plain slice? What an owned pointer or an owned slice reaches is the value's own, however
// deep it lies: `NB { mov p *var Node }`, Node with a slice (hole 108). A plain pointer is not followed: that is its owner's.
static bool vw_holds_in(const IrType *t, VwSeen *s) {
    for (; t && (t->kind == IRT_ARRAY || t->kind == IRT_SLICE || (t->kind == IRT_PTR && t->linear)); t = t->elem) if (t->kind == IRT_SLICE && !t->linear) return true;
    if (!t || (t->kind != IRT_STRUCT && t->kind != IRT_SUM) || !t->fields || !vw_first(s, t)) return s->full;
    for (int k = 0; k < t->n_fields; k++) if (t->fields[k] && vw_holds_in(t->fields[k], s)) return true;
    return false;
}
static bool vw_holds(const IrType *t) { VwSeen s; s.n = 0; s.full = false; return vw_holds_in(t, &s); }
// ★ WHAT A SLICE CAN VIEW, BY ITS TYPE. Is an array of `e`, or of what `e` lies in, inside memory of type `m`? A slice is
// made of an array or of another slice, so `Q { s u8[], k u8 }` has no storage a `u8[]` can view, and `Q { a u8[4] }` has.
static bool vw_same(const IrType *a, const IrType *b) {
    if (!a || !b || a->kind != b->kind) return !a || !b;
    if (a->kind == IRT_INT) return a->bits == b->bits;
    if (a->kind == IRT_FLOAT) return a->float_bits == b->float_bits;
    if ((a->kind == IRT_STRUCT || a->kind == IRT_SUM) && a->sname && b->sname)
        return a->sname->length == b->sname->length && !memcmp(a->sname->name, b->sname->name, (size_t)a->sname->length);
    return true;                                               // two of one kind, not told apart
}
static bool vw_empty(const IrType *t, int k) {                // a variant that carries nothing
    return t->kind == IRT_SUM && (!t->fields[k] || (t->fields[k]->kind == IRT_STRUCT && !t->fields[k]->n_fields));
}
static bool vw_lies_in(const IrType *e, const IrType *m, bool arrays, int depth) {      // arrays: only as an element
    if (!e || !m || depth > 16) return true;
    if (!arrays && vw_same(e, m)) return true;
    if (m->kind == IRT_ARRAY || m->kind == IRT_VECTOR) return vw_lies_in(e, m->elem, false, depth + 1);
    if (m->kind != IRT_STRUCT && m->kind != IRT_SUM) return false;
    if (m->n_fields <= 0 || !m->fields) return true;           // opaque: C knows what is there
    for (int k = 0; k < m->n_fields; k++) if (!vw_empty(m, k) && vw_lies_in(e, m->fields[k], arrays, depth + 1)) return true;
    return false;
}
// Can a value of type `t` hold, at any depth, a slice or an address of memory of type `m`? Of `m` itself, of an array in
// it, or of something larger that `m` is a part of.
static bool vw_may_view_in(const IrType *t, const IrType *m, VwSeen *s) {
    if (!t || !m) return true;
    switch (t->kind) {
        case IRT_PTR: case IRT_SLICE:
            return vw_same(t->elem, m) || vw_lies_in(t->elem, m, t->kind == IRT_SLICE, 0) || vw_lies_in(m, t->elem, false, 0) || vw_may_view_in(t->elem, m, s);
        case IRT_ARRAY: case IRT_VECTOR: return vw_may_view_in(t->elem, m, s);
        case IRT_STRUCT: case IRT_SUM:
            if (t->n_fields <= 0 || !t->fields) return true;
            if (!vw_first(s, t)) return s->full;
            for (int k = 0; k < t->n_fields; k++) if (!vw_empty(t, k) && vw_may_view_in(t->fields[k], m, s)) return true;
            return false;
        default: return false;
    }
}
static bool vw_may_view(const IrType *t, const IrType *m) { VwSeen s; s.n = 0; s.full = false; return vw_may_view_in(t, m, &s); }
// Can a pointer in a value of this type, or an owned slice, reach memory that is not the value's own?
static bool vw_points_in(const IrType *t, VwSeen *s) {
    while (t && t->kind == IRT_ARRAY) t = t->elem;
    if (!t) return false;
    if (t->kind == IRT_PTR) return true;
    if (t->kind == IRT_SLICE) return t->linear || vw_points_in(t->elem, s);
    if ((t->kind != IRT_STRUCT && t->kind != IRT_SUM) || !t->fields) return false;
    if (!vw_first(s, t)) return s->full;
    for (int k = 0; k < t->n_fields; k++) if (t->fields[k] && vw_points_in(t->fields[k], s)) return true;
    return false;
}
static bool vw_points(const IrType *t) { VwSeen s; s.n = 0; s.full = false; return vw_points_in(t, &s); }
// Does a slice in a value of this type view memory that holds slices again? Then what it reaches is more than what it holds.
static bool vw_nested_in(const IrType *t, VwSeen *s) {
    while (t && (t->kind == IRT_ARRAY || (t->kind == IRT_PTR && t->linear))) t = t->elem;
    if (!t) return false;
    if (t->kind == IRT_SLICE) return vw_holds(t->elem);
    if ((t->kind != IRT_STRUCT && t->kind != IRT_SUM) || !t->fields) return false;
    if (!vw_first(s, t)) return s->full;
    for (int k = 0; k < t->n_fields; k++) if (t->fields[k] && vw_nested_in(t->fields[k], s)) return true;
    return false;
}
static bool vw_nested(const IrType *t) { VwSeen s; s.n = 0; s.full = false; return vw_nested_in(t, &s); }
// An address the program holds, or an owned slice read from its owner: not a slice of its own (vw_holds).
static bool vw_address(const IrType *t) {
    return t && ((t->kind == IRT_PTR && !t->is_raw && !t->linear) || (t->kind == IRT_SLICE && t->linear));
}
// Does i compute an address the program goes on to use? That of an ARRAY has the array's own type: `for x in s.p.d`,
// d a `u8[4]` in the block s.p owns, holds it for the whole loop.
static bool vw_makes_address(const IrInstr *i) {
    return i->result && i->op != IR_ALLOCA && (vw_address(i->result->type) ||
           (i->result->type && i->result->type->kind == IRT_ARRAY && (i->op == IR_FIELD_PTR || i->op == IR_ELEM_PTR)));
}
static bool vw_proj_eq(const IrPlace *a, const IrPlace *b) {
    if (a->nproj != b->nproj) return false;
    for (int i = 0; i < a->nproj; i++) {
        const IrProj *x = &a->proj[i], *y = &b->proj[i];
        if (x->kind != y->kind) return false;
        if (x->kind == IRPJ_FIELD ? x->field != y->field
            : !(x->index == y->index && x->ranged == y->ranged && x->span_known == y->span_known && (!x->span_known || x->span == y->span)))
            return false;
    }
    return true;
}
static void vw_add(VwMems *o, const VwMem *m) {
    for (int i = 0; i < o->n; i++) {
        VwMem *x = &o->m[i];
        if (x->kind == m->kind && x->at.base_id == m->at.base_id && x->deep == m->deep && x->behind == m->behind && x->loose == m->loose &&
            x->at.truncated == m->at.truncated && vw_proj_eq(&x->at, &m->at) && vw_proj_eq(&x->in, &m->in)) return;
    }
    if (o->n == o->cap) { o->cap = o->cap ? 2 * o->cap : 4; o->m = vw_grow(o->m, sizeof *o->m * (size_t)o->cap); }
    o->m[o->n++] = *m;
}
static void vw_free(VwMems *o) { free(o->m); memset(o, 0, sizeof *o); }
static VwMem vw_of(VwKind k, const IrPlace *at) {
    VwMem m; memset(&m, 0, sizeof m); m.kind = k; m.at = *at;
    m.in.valid = true; m.in.base_kind = IRPB_LOCAL; m.in.base_id = -2;
    return m;
}
static IrPlace vw_root(IrPlaceBaseKind k, int id) {
    IrPlace p; memset(&p, 0, sizeof p); p.valid = true; p.base_kind = k; p.base_id = id; return p;
}
static void vw_append(IrPlace *p, const IrPlace *t, int from) {
    for (int i = from; i < t->nproj; i++) {
        if (p->nproj == IR_PLACE_MAX_PROJ) return;             // a prefix covers it
        p->proj[p->nproj++] = t->proj[i];
    }
}
// An index kept in memory may be another turn's: only constants survive.
static void vw_steady(IrPlace *p) {
    for (int i = 0; i < p->nproj; i++)
        if (p->proj[i].kind == IRPJ_INDEX && !(p->proj[i].off_known && (!p->proj[i].ranged || p->proj[i].span_known))) { p->nproj = i; return; }
}

static bool vw_at_meets(const VwMem *a, const VwMem *b) {
    return a->at.base_id == b->at.base_id && ir_place_overlaps(&a->at, &b->at);
}
static int vw_arg0(const IrInstr *c) { return c->aux.callee ? 0 : 1; }
static void vw_mem(Vw *w, IrValue *v, const VwPath *path, VwMems *out);
static void vw_held(Vw *w, IrValue *v, const int *rest, int nrest, const VwPath *path, VwMems *out);
static void vw_held_at(Vw *w, IrValue *addr, const int *rest, int nrest, const VwPath *path, VwMems *out);
static void vw_behind_value(Vw *w, IrValue *v, const VwPath *path, VwMems *out);
static void vw_reach(Vw *w, IrValue *arg, const VwPath *path, VwMems *out);
static void vw_put(VwMems *out, VwMems *a);
static const VwSum *vw_summary(IrFunc *g, IrFunc *mod);

static bool vw_in_path(const VwPath *p, int id) { for (; p; p = p->up) if (p->id == id) return true; return false; }
static IrInstr *vw_def(Vw *w, IrValue *v) { return v && v->id >= 0 && v->id < w->nvar ? w->def[v->id] : NULL; }
static bool vw_ptrish(const IrType *t) { return t && (t->kind == IRT_PTR || t->kind == IRT_SLICE || t->kind == IRT_ARRAY); }

// What the pointers kept in the memory h reach. It is named by where the pointer is held. In an element of a slice that is
// both: what the slice views, since `renew(var x[0])` lends the element, and what a pointer behind x reaches.
// A COPY HAS ITS OWN MEMORY, AND THE POINTERS OF WHAT IT WAS MADE OF. The array payload of an enum is one, and so is the slot
// the lowering makes to give a payload an address, `A(r): return r.p.d[0..4]`: it has no name in the source, or it does not
// own. What its pointers reach belongs to where they were read. (`c = b` in the source is a second owner, or unsafe code's.)
static void vw_behind_copy(Vw *w, const IrPlace *at, const VwPath *path, VwMems *out) {
    IrInstr *d = at->base_kind == IRPB_LOCAL && at->base_id >= 0 && at->base_id < w->nvar ? w->def[at->base_id] : NULL;
    if (!d || !d->result) return;
    if (d->op != IR_ALLOCA) { vw_behind_value(w, d->result, path, out); return; }
    if ((d->result->src_name && d->result->owns) || !vw_points(d->aux.alloca_ty) || vw_in_path(path, at->base_id)) return;
    VwPath here = { at->base_id, path };
    for (int q = 0; q < w->n && !out->top; q++) {
        IrInstr *s = w->ins[q].i;
        if (s->op != IR_STORE || s->n_operands < 2 || !s->operands[1]) continue;
        IrPlace p = ir_place_of(w->def, w->nvar, s->operands[0]);
        if (p.valid && p.base_kind == IRPB_LOCAL && p.base_id == at->base_id && ir_place_overlaps(&p, at)) vw_behind_value(w, s->operands[1], &here, out);
    }
}
static void vw_behind(Vw *w, const VwMems *h, const VwPath *path, VwMems *out) {
    if (h->top) out->top = true;
    for (int i = 0; i < h->n; i++) {
        VwMem m = vw_of(VW_PTR, &h->m[i].at); m.loose = true; vw_steady(&m.at); vw_add(out, &m);
        if (h->m[i].kind == VW_SELF) vw_behind_copy(w, &h->m[i].at, path, out);
        if (h->m[i].kind == VW_VIEW) { m = h->m[i]; m.loose = m.behind = true; vw_steady(&m.in); vw_add(out, &m); }
    }
}
// What the pointers inside v reach, v a value that need be in no place: `case o { P(p): .. p.d[0..8] }` with o an enum given by
// value, or `g(o)`. Followed to where v comes from.
static void vw_behind_value(Vw *w, IrValue *v, const VwPath *path, VwMems *out) {
    if (!v || out->top || !vw_points(v->type) || vw_in_path(path, v->id)) return;
    if (++w->steps > VW_STEPS) { out->top = true; return; }
    if (vw_holds(v->type)) {                                   // `W { xs Raw[] }`: pointers in what its slices view
        VwMems h = {0}; vw_reach(w, v, path, &h); vw_behind(w, &h, path, out); vw_free(&h);
    }
    IrInstr *d = vw_def(w, v); VwPath here = { v->id, path }; VwMems h = {0};
    if (v->type->kind == IRT_PTR || v->type->kind == IRT_SLICE) { vw_mem(w, v, path, out); return; }
    if (!d) { IrPlace p = vw_root(IRPB_PARAM, v->id); h.top = false; VwMem m = vw_of(VW_SELF, &p); vw_add(&h, &m); vw_behind(w, &h, &here, out); vw_free(&h); return; }
    switch (d->op) {
        case IR_LOAD: vw_mem(w, d->operands[0], &here, &h); vw_behind(w, &h, &here, out); break;
        case IR_SUM_PAYLOAD: case IR_CALL: {                   // it owns what it has: a payload of two owners is one of them
            IrPlace p = vw_root(IRPB_LOCAL, v->id); VwMem m = vw_of(VW_SELF, &p); vw_add(&h, &m); vw_behind(w, &h, &here, out);
            if (d->op == IR_SUM_PAYLOAD) vw_behind_value(w, d->operands[0], &here, out);
            break;
        }
        case IR_PHI: for (IrPhiArg *a = d->phi_args; a; a = a->next) vw_behind_value(w, a->value, &here, out); break;
        case IR_STRUCT_NEW: case IR_SUM_NEW: case IR_ARRAY_NEW: case IR_CAST:
            for (int k = 0; k < d->n_operands; k++) vw_behind_value(w, d->operands[k], &here, out);
            break;
        case IR_CONST: case IR_STR_CONST: case IR_FUNC_REF: break;                 // outlives everything
        default:
            if (v->type->kind != IRT_ARRAY) { out->top = true; break; }
            vw_mem(w, v, &here, &h); vw_behind(w, &h, &here, out); break;                      // its address
    }
    vw_free(&h);
}
// ★ ONE VALUE, TWO TYPES (hole 146). `s = f(o, z)`, o a `mov i32[] | Bad`, and f takes an `i32[] | Bad`: a union is no declared type, so the owned one is
// lent as the plain one. In f its slice is one that the argument HOLDS. Here it is an owned slice, which holds nothing (vw_holds), and is
// what a pointer in o reaches. The record says the first, and s was tied to nothing. Is there such a slice: owned in a, plain in p?
static bool vw_owned_in(const IrType *a, const IrType *p, VwSeen *s) {
    if (!a || !p || a->kind != p->kind) return true;           // not known: it may be
    if (a == p) return false;
    if (a->kind == IRT_SLICE && a->linear && !p->linear) return true;
    if (a->kind == IRT_SLICE || a->kind == IRT_ARRAY || a->kind == IRT_PTR) return a->elem && vw_owned_in(a->elem, p->elem, s);
    if (a->kind != IRT_STRUCT && a->kind != IRT_SUM) return false;
    if (!vw_first(s, a)) return s->full;
    for (int k = 0; k < a->n_fields; k++) if (a->fields && a->fields[k] && vw_owned_in(a->fields[k], p->fields && k < p->n_fields ? p->fields[k] : NULL, s)) return true;
    return false;
}
// Argument k of a call, as the callee's summary bits name it.
static void vw_apply(Vw *w, const IrInstr *c, int k, unsigned bits, const VwPath *path, VwMems *out) {
    IrValue *arg = c->operands[k];
    if (!arg || !bits) return;
    if ((bits & VW_B_HELD) && !(bits & VW_B_PTR) && vw_points(vw_ptrish(arg->type) ? arg->type->elem : arg->type)) {
        IrFunc *g = bor_call_target(w->mod, c); IrParam *p = g ? g->params : NULL;
        for (int n = 0; p && n < k; n++) p = p->next;            // a function value is operand 0, and has its place here too
        VwSeen s; s.n = 0; s.full = false; if (vw_owned_in(arg->type, p && p->value ? p->value->type : NULL, &s)) bits |= VW_B_PTR;
    }
    bool ref = vw_ptrish(arg->type);
    if (ref && (bits & (VW_B_MEM | VW_B_PTR))) {
        VwMems a = {0}; vw_mem(w, arg, path, &a);
        if (a.top) out->top = true;
        for (int i = 0; i < a.n; i++) {
            VwMem m = a.m[i]; m.loose = true; vw_steady(&m.at); vw_steady(&m.in);
            if (bits & VW_B_MEM) vw_add(out, &m);
            if ((bits & VW_B_PTR) && m.kind != VW_SELF) vw_add(out, &m);
        }
        if (bits & VW_B_PTR) vw_behind(w, &a, path, out);
        vw_free(&a);
        const IrType *el = arg->type->elem;                    // `rslice(w.xs)` in the callee, w lent
        if ((bits & VW_B_PTR) && vw_holds(el) && vw_points(el)) { vw_reach(w, arg, path, &a); vw_behind(w, &a, path, out); vw_free(&a); }
    }
    if (!ref && (bits & VW_B_PTR)) vw_behind_value(w, arg, path, out);
    if ((bits & VW_B_HELD) || (!ref && bits)) {
        VwMems a = {0}; vw_reach(w, arg, path, &a);
        if (a.top) out->top = true;
        for (int i = 0; i < a.n; i++) { a.m[i].loose = true; vw_add(out, &a.m[i]); }
        vw_free(&a);
    }
}
// The functions a call can reach, one by one, then NULL: the one it names, or those a value of its type can be.
static IrFunc *vw_reached(IrFunc *mod, const IrInstr *c, int t) {
    if (c->aux.callee) return t ? NULL : bor_find_func(mod, c->aux.callee);
    const BorReach *r = bor_reaches(mod, c);
    return t < r->n ? r->fn[t] : NULL;
}
// What a call may store into an argument: operand k's memory or views (bits) into operand d, for every function it can
// reach. `for (VwKept z = {0}; vw_kept(mod, call, &z); )` gives them one by one. A callee may add an entry while it is
// read (the summaries are a fixpoint), so the place in the list is kept as numbers.
typedef struct { int t, i, d, k; unsigned bits; } VwKept;
// C has no summary. What it gives back, or leaves in a place it is lent as `var`, may be a slice of any argument that has or
// reaches memory of the kind; the types are believed. A raw pointer lends nothing, and says so.
static unsigned vw_c_bits(const IrType *to, const IrValue *arg) {
    const IrType *t = arg ? arg->type : NULL; bool ref = vw_ptrish(t); const IrType *in = ref ? t->elem : t;
    if (!t || (t->kind == IRT_PTR && t->is_raw)) return 0;
    return (ref && vw_may_view(to, in) ? VW_B_MEM : 0) | (vw_points(in) ? VW_B_PTR : 0) | (vw_holds(ref ? in : t) ? VW_B_HELD : 0);
}
static bool vw_kept(IrFunc *mod, const IrInstr *c, VwKept *z) {
    for (IrFunc *g; (g = vw_reached(mod, c, z->t)); z->t++, z->i = 0) {
        for (int a0 = vw_arg0(c), n = c->n_operands - a0; g->is_extern && z->i < n * n; ) {
            z->d = z->i / n + a0; z->k = z->i++ % n + a0;
            const IrType *to = c->operands[z->d] ? c->operands[z->d]->type : NULL;
            if (z->d == z->k || !to || to->kind != IRT_PTR || to->is_raw || !to->ptr_mut || !vw_holds(to->elem)) continue;
            if ((z->bits = vw_c_bits(to->elem, c->operands[z->k]))) return true;
        }
        const VwSum *S = g->is_extern ? NULL : vw_summary(g, mod);
        while (S && z->i < S->nkeep) {
            const VwKeep *e = &S->keep[z->i++];
            z->d = e->d + vw_arg0(c); z->k = e->k + vw_arg0(c); z->bits = e->bits;
            if (z->d < c->n_operands && z->k < c->n_operands) return true;
        }
    }
    return false;
}
// What a call's result views.
static void vw_call(Vw *w, IrInstr *c, const VwPath *path, VwMems *out) {
    IrFunc *g = bor_call_target(w->mod, c);                    // through a function value: its type's signature
    const IrType *rt = c->result ? c->result->type : NULL;
    bool ref = rt && rt->kind == IRT_PTR && rt->borrowed && !rt->is_raw, known = false;
    uint64_t mask = g && ref ? bor_ret_borrow_mask(g) : 0;
    unsigned char ret[64] = {0}, rest = 0; bool c_made = false;     // what any function the call can reach gives back
    for (int t = 0; ; t++) {
        IrFunc *r = vw_reached(w->mod, c, t);
        if (!r) break;
        const VwSum *s = r->is_extern ? NULL : vw_summary(r, w->mod);
        c_made |= r->is_extern && (vw_holds(rt) || ref);
        if (!s) continue;                                      // its result can hold no slice and no address
        known = true;
        for (int a = 0; a < 64; a++) ret[a] |= s->top ? 7u : s->ret[a];
        rest = 7u;
    }
    for (int k = vw_arg0(c); k < c->n_operands; k++) {
        int a = k - vw_arg0(c);
        unsigned bits = a < 64 ? ret[a] : rest;
        if (ref && (a >= 64 || ((mask >> a) & 1u))) bits |= VW_B_MEM;
        const IrType *at = c->operands[k] ? c->operands[k]->type : NULL;
        // Where the function's names are not seen, C may have made the value, and its result may be any argument's.
        if (!c->aux.callee && !bor_reaches(w->mod, c)->exact && (vw_holds(rt) || ref)) bits = 7u;
        if (c_made) bits |= vw_c_bits(rt, c->operands[k]);
        if (at && at->kind == IRT_PTR && at->is_raw && !known) bits = 0;
        // Of a function value the types are known too: `a = h(var l)`, l a `Lex { src u8[], pos usize }`, gives back a
        // slice l holds and none of l, which has no bytes to view. That says nothing of what a pointer in it reaches:
        // `s = f(b)`, b a `P { p *var Blk }`, is a slice of b's buffer.
        if (!c->aux.callee && at && vw_ptrish(at) && at->elem && !vw_may_view(rt, at->elem)) bits &= VW_B_HELD | (vw_points(at->elem) ? VW_B_PTR : 0);
        vw_apply(w, c, k, bits, path, out);
    }
}

// The memory a pointer, a slice or an array value lies in.
static void vw_mem(Vw *w, IrValue *v, const VwPath *path, VwMems *out) {
    if (!v || out->top) return;
    if (++w->steps > VW_STEPS) { out->top = true; return; }
    IrInstr *vd = vw_def(w, v); int64_t len;                   // `""` in a `var` slice is no elements of a hidden local
    if (vd && vd->op == IR_MAKE_SLICE && vd->n_operands >= 2 && ir_place_const_of(w->def, w->nvar, vd->operands[1], &len) && len == 0) return;
    IrPlace t = ir_place_of(w->def, w->nvar, v);
    bool raw_v = v->type && v->type->kind == IRT_PTR && v->type->is_raw;     // lends nothing (spec 11)
    if (!t.valid) { out->top |= !raw_v; return; }
    if (t.truncated) { t.nproj = 0; t.truncated = false; w->steps++; }           // too deep to name: the whole root
    if (t.base_kind == IRPB_LOCAL) { VwMem m = vw_of(VW_SELF, &t); vw_add(out, &m); return; }
    if (t.base_kind == IRPB_PARAM) {
        IrValue *pv = t.base_id >= 0 && t.base_id < w->nvar ? w->par[t.base_id] : NULL;
        const IrType *pt = pv ? pv->type : NULL;
        bool sl = pt && pt->kind == IRT_SLICE, raw = pt && pt->kind == IRT_PTR && (pt->is_raw || pt->linear);
        if (!sl && !raw) { VwMem m = vw_of(VW_SELF, &t); vw_add(out, &m); return; }
        IrPlace at = vw_root(IRPB_PARAM, t.base_id);
        VwMem m = vw_of(sl && !pt->linear ? VW_VIEW : VW_PTR, &at); vw_append(&m.in, &t, 0); vw_add(out, &m);
        return;
    }
    IrInstr *d = t.base_id >= 0 && t.base_id < w->nvar ? w->def[t.base_id] : NULL;
    if (!d) { out->top |= !raw_v; return; }
    VwMems sub = {0}; IrValue *r = d->result; const IrType *rt = r ? r->type : NULL; VwPath here = { t.base_id, path };
    switch (d->op) {
        case IR_LOAD: {
            if (rt && rt->kind == IRT_SLICE && !rt->linear) { vw_held_at(w, d->operands[0], NULL, 0, path, &sub); break; }
            // a whole array read, as the one a `case` chose is: the memory it was read from, not an address found there
            if (rt && rt->kind == IRT_ARRAY) { vw_mem(w, d->operands[0], path, &sub); break; }
            bool ref = rt && rt->kind == IRT_PTR && rt->borrowed && !rt->is_raw && !rt->linear;
            VwMems h = {0}; vw_mem(w, d->operands[0], path, &h);
            if (h.top) sub.top = true;
            for (int i = 0; i < h.n; i++) {
                if (!ref) {
                    VwMem m = vw_of(VW_PTR, &h.m[i].at); vw_steady(&m.at); vw_add(&sub, &m);
                    if (h.m[i].kind == VW_SELF) vw_behind_copy(w, &h.m[i].at, path, &sub);
                    if (h.m[i].kind == VW_VIEW) { m = h.m[i]; m.loose = m.behind = true; vw_steady(&m.in); vw_add(&sub, &m); }     // see vw_behind
                }
                if (ref && (h.m[i].kind != VW_SELF || h.m[i].at.base_kind != IRPB_LOCAL)) sub.top = true;               // a reference lies in a local or nowhere
                if (h.m[i].kind != VW_SELF || h.m[i].at.base_kind != IRPB_LOCAL || vw_in_path(path, h.m[i].at.base_id)) continue;
                VwPath sp = { h.m[i].at.base_id, path };       // a local pointer: also what it was given
                for (int q = 0; q < w->n; q++) {
                    IrInstr *s = w->ins[q].i;
                    if (s->op != IR_STORE || s->n_operands < 2 || !s->operands[1] || !s->operands[1]->type || s->operands[1]->type->kind != IRT_PTR) continue;
                    IrPlace sa = ir_place_of(w->def, w->nvar, s->operands[0]);
                    if (sa.base_kind == IRPB_LOCAL && sa.base_id == h.m[i].at.base_id && ir_place_overlaps(&sa, &h.m[i].at)) {
                        VwMems g = {0}; vw_mem(w, s->operands[1], &sp, &g); if (g.top) sub.top = true;
                        for (int j = 0; j < g.n; j++) { vw_steady(&g.m[j].at); vw_steady(&g.m[j].in); vw_add(&sub, &g.m[j]); }
                        vw_free(&g);
                    }
                }
            }
            vw_free(&h);
            break;
        }
        case IR_CALL: vw_call(w, d, path, &sub); break;
        case IR_SUM_PAYLOAD:
            if (rt && rt->kind == IRT_ARRAY) { IrPlace tp = vw_root(IRPB_LOCAL, r->id); VwMem m = vw_of(VW_SELF, &tp); vw_add(&sub, &m); break; }
            if (rt && rt->kind == IRT_SLICE && !rt->linear) { vw_held(w, r, NULL, 0, path, &sub); break; }
            {
                VwMems h = {0}; IrPlace own = vw_root(IRPB_LOCAL, r->id); VwMem m = vw_of(VW_PTR, &own); vw_add(&sub, &m);
                vw_behind_value(w, d->operands[0], path, &h); vw_put(&sub, &h);     // a pointer in a payload: held where the sum is
            }
            break;
        case IR_PHI:
            if (vw_in_path(path, t.base_id)) break;
            for (IrPhiArg *a = d->phi_args; a; a = a->next) vw_mem(w, a->value, &here, &sub);
            break;
        case IR_CAST: case IR_SUBSLICE: case IR_ADD: case IR_SUB:
            for (int k = 0; k < d->n_operands; k++)
                if (d->operands[k] && vw_ptrish(d->operands[k]->type)) vw_mem(w, d->operands[k], path, &sub);
            for (int i = 0; i < sub.n; i++) sub.m[i].loose = true;
            break;
        case IR_CONST: case IR_STR_CONST: case IR_FUNC_REF: break;                    // outlives everything
        default:
            if (rt && (rt->kind == IRT_ARRAY || rt->kind == IRT_STRUCT || rt->kind == IRT_SUM)) {   // a temporary of this frame
                IrPlace tp = vw_root(IRPB_LOCAL, r->id); VwMem m = vw_of(VW_SELF, &tp); vw_add(&sub, &m);
            } else if (!raw_v && !(rt && rt->kind == IRT_PTR && rt->is_raw)) sub.top = true;
            break;
    }
    if (sub.top) out->top = true;
    for (int i = 0; i < sub.n; i++) {
        VwMem m = sub.m[i];
        if (!m.loose) vw_append(m.kind == VW_SELF ? &m.at : &m.in, &t, 0);
        vw_add(out, &m);
    }
    vw_free(&sub);
}

static int vw_step(const IrProj *p) { return p->kind == IRPJ_FIELD ? p->field : VW_ANY; }
static void vw_put(VwMems *out, VwMems *a) {
    if (a->top) out->top = true;
    for (int i = 0; i < a->n; i++) { vw_steady(&a->m[i].at); vw_steady(&a->m[i].in); vw_add(out, &a->m[i]); }
    vw_free(a);
}
// Does a store to `p` leave no slice of before in the place of type t that p's first `from` steps name? A store of the
// whole place does, and so does one to its only field that holds any: `l.s = ""`.
static bool vw_covers(const IrType *t, const IrPlace *p, int from) {
    if (!p->valid || p->truncated) return false;
    for (int k = from; k < p->nproj; k++) {
        if (!t || t->kind != IRT_STRUCT || !t->fields || p->proj[k].kind != IRPJ_FIELD || p->proj[k].field < 0 || p->proj[k].field >= t->n_fields) return false;
        for (int f = 0; f < t->n_fields; f++) if (f != p->proj[k].field && vw_holds(t->fields[f])) return false;
        t = t->fields[p->proj[k].field];
    }
    return true;
}
// The type of the place that p's first m steps name in a local, or NULL.
static const IrType *vw_type_at(const Vw *w, const IrPlace *p, int m) {
    const IrInstr *d = p->base_kind == IRPB_LOCAL && p->base_id >= 0 && p->base_id < w->nvar ? w->def[p->base_id] : NULL;
    const IrType *t = d && d->op == IR_ALLOCA ? d->aux.alloca_ty : NULL;
    for (int k = 0; t && k < m; k++) {
        const IrProj *x = &p->proj[k];
        if (x->kind == IRPJ_FIELD) t = t->kind == IRT_STRUCT && t->fields && x->field >= 0 && x->field < t->n_fields ? t->fields[x->field] : NULL;
        else t = x->kind == IRPJ_INDEX && t->kind == IRT_ARRAY && !x->ranged ? t->elem : NULL;
    }
    return t;
}
static bool vw_same_steps(const IrPlace *a, const IrPlace *b, int m) {
    if (a->nproj < m || b->nproj < m) return false;
    for (int k = 0; k < m; k++) {
        const IrProj *x = &a->proj[k], *y = &b->proj[k];
        if (x->kind != y->kind || x->kind == IRPJ_DEREF) return false;
        if (x->kind == IRPJ_FIELD ? x->field != y->field : !(x->off_known && y->off_known && x->off == y->off && !x->ranged && !y->ranged)) return false;
    }
    return true;
}
// `l[0..2]` of a `Line[2]` is l.
static void vw_whole(const Vw *w, IrPlace *p) {
    while (p->nproj && !p->truncated) {
        const IrProj *x = &p->proj[p->nproj - 1]; const IrType *t = vw_type_at(w, p, p->nproj - 1);
        if (!t || t->kind != IRT_ARRAY || x->kind != IRPJ_INDEX || !x->ranged || !x->off_known || x->off != 0 || !x->span_known || x->span != t->array_len) return;
        p->nproj--;
    }
}
// The part of p that holds all its slices: `g.l` for g, a struct whose other fields hold none.
static void vw_only(const Vw *w, IrPlace *p) {
    for (const IrType *t; !p->truncated && p->nproj < IR_PLACE_MAX_PROJ && (t = vw_type_at(w, p, p->nproj)) && t->kind == IRT_STRUCT && t->fields; ) {
        int only = -1, many = 0;
        for (int k = 0; k < t->n_fields; k++) if (vw_holds(t->fields[k])) { only = k; many++; }
        if (many != 1) return;
        memset(&p->proj[p->nproj], 0, sizeof(IrProj)); p->proj[p->nproj].kind = IRPJ_FIELD; p->proj[p->nproj++].field = only;
    }
}
// Could instruction s put a slice into the local `base`, one that was there before too?
static bool vw_refills(const Vw *w, const IrInstr *s, int base) {
    if (s->op == IR_OPAQUE) return true;
    for (int o = 0; s->op == IR_CALL && o < s->n_operands; o++) {
        const IrType *ot = s->operands[o] ? s->operands[o]->type : NULL;
        IrPlace p = ir_place_of(w->def, w->nvar, s->operands[o]);
        if (ot && ot->kind == IRT_SLICE && !bor_holds_ref(ot->elem, 0)) continue;         // no slice is reached through it
        if (vw_ptrish(ot) ? !p.valid || p.base_kind != IRPB_LOCAL || p.base_id == base : bor_holds_ref(ot, 0)) return true;
    }
    if (s->op != IR_STORE || s->n_operands < 2) return false;
    IrPlace p = ir_place_of(w->def, w->nvar, s->operands[0]);
    return !p.valid || p.base_kind == IRPB_DEREF || (p.base_kind == IRPB_LOCAL && p.base_id == base);
}
// `l = [a, b]` stores the elements one by one, and so may a program. Is instruction k, of block b, the last of them, with
// all the others before it and nothing between that could put a slice back? The array is `at`, or all in it that holds any.
// `from`: what this instruction left there is asked for, so it may not be one of them itself; -1 where it cannot be.
static bool vw_ends_array(Vw *w, int k, const IrPlace *at, int from) {
    IrInstr *i = w->ins[k].i;
    IrPlace pl = *at; vw_only(w, &pl); at = &pl;
    int m = at->nproj; const IrType *t = vw_type_at(w, at, m);
    if (!t || t->kind != IRT_ARRAY || t->array_len < 1 || t->array_len > 256 || i->op != IR_STORE) return false;
    int64_t want = t->array_len - 1;
    for (int q = k; q >= 0 && w->ins[q].b == w->ins[k].b; q--) {
        IrInstr *s = w->ins[q].i;
        if (q == from) return false;
        if (!vw_refills(w, s, at->base_id)) { if (q == k) return false; continue; }
        if (s->op != IR_STORE || s->n_operands < 2) return false;
        IrPlace p = ir_place_of(w->def, w->nvar, s->operands[0]);
        if (!p.valid || p.base_kind != IRPB_LOCAL || p.base_id != at->base_id || !vw_same_steps(at, &p, m) || p.nproj <= m) return false;
        const IrProj *x = &p.proj[m];
        if (p.truncated || x->kind != IRPJ_INDEX || !x->off_known || x->ranged || x->off != want || !vw_covers(t->elem, &p, m + 1)) return false;
        if (want-- == 0) return true;
    }
    return false;
}
// `for i in 0..2 { l[i] = Line("", 0) }`: is b the header of a loop that stores over every element of an array that holds
// the place `at`, and `to` where it goes when it is over? What instruction `made` left there before the loop is gone then
// (cover.h). What is left there by the loop itself is not: it may be the last turn's.
static bool vw_loop_ends(Vw *w, IrBlock *b, IrBlock *to, const IrPlace *at, int made) {
    if (b->term.kind != IR_TERM_BR_COND || b->term.b != to || at->base_kind != IRPB_LOCAL || at->truncated) return false;
    IrPlace pl = *at; vw_only(w, &pl); at = &pl;
    int m = 0; const IrType *t = NULL;
    for (; m <= at->nproj; m++) { t = vw_type_at(w, at, m); if (!t || t->kind == IRT_ARRAY) break; }
    if (!t || m > at->nproj) return false;
    CvLoop l; if (!cv_counts(w->f, w->def, w->nvar, w->nb, b, &l)) return false;
    char *each_in = calloc((size_t)w->nb + 1, 1); if (!each_in) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
    bool r = false, back = false; IrBlock *mb = made >= 0 && made < w->n ? w->ins[made].b : NULL;
    for (; m <= at->nproj && !r && mb && mb != b && !l.in[mb->id]; m++) {
        t = vw_type_at(w, at, m);
        if (!t || t->kind != IRT_ARRAY || t->array_len > l.n || (m && !vw_same_steps(at, at, m))) continue;
        memset(each_in, 0, (size_t)w->nb + 1);
        for (int q = 0; q < w->n; q++) {
            IrInstr *s = w->ins[q].i;
            if (!l.in[w->ins[q].b->id] || !vw_refills(w, s, at->base_id)) continue;
            IrPlace p = s->op == IR_STORE ? ir_place_of(w->def, w->nvar, s->operands[0]) : (IrPlace){ 0 };
            const IrProj *x = p.valid && !p.truncated && p.nproj > m ? &p.proj[m] : NULL;
            bool each = x && p.base_kind == IRPB_LOCAL && p.base_id == at->base_id && vw_same_steps(at, &p, m) && x->kind == IRPJ_INDEX && !x->ranged &&
                        !x->off_known && cv_index(w->f, &l, w->def, w->nvar, x->index) && vw_covers(t->elem, &p, m + 1);
            if (each) each_in[w->ins[q].b->id] = 1; else if (s->op != IR_STORE || !p.valid || p.base_kind == IRPB_DEREF || vw_holds(s->operands[1]->type)) back = true;
        }
        r = cv_always(w->f, &l, each_in);
    }
    free(each_in); cv_free(&l);
    return r && !back;
}
// Is there a way from `from` to `to` on which what the local at `at` holds is not stored over?
static bool vw_lasts(Vw *w, int from, int to, const IrPlace *at) {
    char *seen = calloc((size_t)w->nb + 1, 1); IrBlock **st = malloc(sizeof *st * ((size_t)w->nb + 1));
    if (!seen || !st) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
    IrInstr *ld = at->base_kind == IRPB_LOCAL && at->base_id >= 0 && at->base_id < w->nvar ? w->def[at->base_id] : NULL;
    const IrType *whole = ld && ld->op == IR_ALLOCA ? ld->aux.alloca_ty : NULL;
    IrPlace all = *at; all.nproj = 0;
    int top = 0, k = from + 1; IrBlock *b = w->ins[from].b; bool r = !whole;
    while (!r) {
        bool stop = false;
        for (; k < w->last[b->id] && !stop && !r; k++) {
            IrInstr *s = w->ins[k].i;
            if (k == to) { r = true; break; }
            if (s->op != IR_STORE || s->n_operands < 2) continue;
            IrPlace p = ir_place_of(w->def, w->nvar, s->operands[0]);
            stop = p.valid && p.base_kind == IRPB_LOCAL && p.base_id == at->base_id && (vw_covers(whole, &p, 0) || vw_ends_array(w, k, &all, from) || vw_ends_array(w, k, at, from));
        }
        IrBlock *sc[4]; int ns = stop ? 0 : bor_succs(b, sc);
        for (int j = 0; j < ns; j++) {
            if (!sc[j] || sc[j]->id < 0 || sc[j]->id >= w->nb || seen[sc[j]->id] || vw_loop_ends(w, b, sc[j], at, from)) continue;
            seen[sc[j]->id] = 1; st[top++] = sc[j];
        }
        if (r || !top) break;
        b = st[--top]; k = w->first[b->id];
    }
    free(seen); free(st);
    return r;
}
static const VwMems *vw_target(Vw *w, int q) {
    VwIns *x = &w->ins[q];
    const char *before = w->before; w->before = NULL;          // the answer is kept: it is not of one question
    if (x->to_state == 0) { x->to_state = 1; w->asking++; vw_mem(w, x->i->operands[0], NULL, &x->to); w->asking--; x->to_state = 2; }
    w->before = before;
    return &x->to;
}
// The slices stored in the memories a, field `rest`. `now`: see vw_held_at.
static bool vw_lasts(Vw *w, int from, int to, const IrPlace *at);
static void vw_held_in(Vw *w, const VwMems *a, const int *rest, int nrest, int now, const VwPath *path, VwMems *out) {
    if (a->top) out->top = true;
    for (int i = 0; i < a->n && !out->top; i++) {
        const VwMem *m = &a->m[i]; int full[2 * VW_FIELDS + IR_PLACE_MAX_PROJ], nf = 0;
        if (m->kind == VW_VIEW) { VwMem x = *m; x.loose = x.deep = true; x.behind = false; vw_add(out, &x); continue; }
        if (m->kind == VW_PTR || m->at.base_kind == IRPB_PARAM) {
            VwMem x = vw_of(VW_VIEW, &m->at); x.loose = m->kind == VW_PTR || m->loose; x.deep = x.loose;
            for (int q = 0; q < nrest && rest[q] >= 0 && rest[q] < 1000 && !x.loose && x.at.nproj < IR_PLACE_MAX_PROJ; q++) {
                memset(&x.at.proj[x.at.nproj], 0, sizeof(IrProj)); x.at.proj[x.at.nproj].kind = IRPJ_FIELD; x.at.proj[x.at.nproj++].field = rest[q];
            }
            vw_steady(&x.at); vw_add(out, &x);
        }
        if (m->kind == VW_SELF) for (int q = 0; q < m->at.nproj; q++) full[nf++] = vw_step(&m->at.proj[q]);
        for (int q = 0; q < nrest && q < VW_FIELDS && m->kind == VW_SELF && !m->loose; q++) full[nf++] = rest[q];
        IrInstr *bd = m->at.base_kind == IRPB_LOCAL && m->at.base_id >= 0 && m->at.base_id < w->nvar ? w->def[m->at.base_id] : NULL;
        if (bd && bd->op == IR_SUM_PAYLOAD && m->kind == VW_SELF) {           // an array payload: its sum's
            int sf[2 * VW_FIELDS + IR_PLACE_MAX_PROJ + 1]; sf[0] = VW_SUM_STEP(bd->aux.sum.variant, bd->aux.sum.field);
            for (int q = 0; q < nf; q++) sf[q + 1] = full[q];
            vw_held(w, bd->operands[0], sf, nf + 1, path, out); continue;
        }
        if (vw_in_path(path, m->at.base_id)) continue;                         // an advance of itself: inside the others
        VwPath here = { m->at.base_id, path };
        for (int q = 0; q < w->n; q++) {
            IrInstr *s = w->ins[q].i;
            if (w->before && (!w->before[q] || (now >= 0 && m->kind == VW_SELF && !vw_lasts(w, q, now, &m->at)))) continue;
            if (s->op == IR_STORE && s->n_operands >= 2 && s->operands[1] && vw_holds(s->operands[1]->type)) {
                if (w->ins[q].to_state == 1) continue;
                const VwMems *to = vw_target(w, q);
                if (to->top) { out->top = true; break; }
                for (int j = 0; j < to->n; j++) {
                    const VwMem *y = &to->m[j];
                    // An owned slice moved in brings what its elements view: `ks = mov hs`, `g = G(mov hs, 1)`.
                    if (m->kind == VW_PTR && y->kind == VW_SELF && vw_at_meets(y, m)) {
                        VwMems g = {0}; vw_held(w, s->operands[1], NULL, 0, &here, &g); vw_put(out, &g); continue;
                    }
                    if (y->at.base_id != m->at.base_id || y->kind != m->kind) continue;
                    if (m->kind != VW_SELF) { VwMems g = {0}; vw_held(w, s->operands[1], NULL, 0, &here, &g); vw_put(out, &g); continue; }
                    int k = 0; while (k < y->at.nproj && k < nf && (vw_step(&y->at.proj[k]) == full[k])) k++;
                    if (k < y->at.nproj && k < nf) continue;                   // another field
                    VwMems g = {0};
                    if (k < y->at.nproj || y->loose) vw_held(w, s->operands[1], NULL, 0, &here, &g);
                    else vw_held(w, s->operands[1], full + k, nf - k, &here, &g);
                    vw_put(out, &g);
                }
            } else if (s->op == IR_CALL) {                                     // a callee that keeps an argument in it
                for (VwKept z = {0}; vw_kept(w->mod, s, &z); ) {
                    VwMems dst = {0}; vw_mem(w, s->operands[z.d], &here, &dst); bool hit = dst.top;
                    for (int j = 0; j < dst.n && !hit; j++) hit = dst.m[j].at.base_id == m->at.base_id && ir_place_overlaps(&dst.m[j].at, &m->at);
                    vw_free(&dst);
                    if (hit) { VwMems h = {0}; vw_apply(w, s, z.k, z.bits, &here, &h); vw_put(out, &h); }
                }
            }
        }
    }
}
// The slices stored in the memory at `addr`.
static void vw_held_at(Vw *w, IrValue *addr, const int *rest, int nrest, const VwPath *path, VwMems *out) {
    int now = w->before ? w->held_q : -1; w->held_q = -1;      // asked of the place itself, not of what was read there
    VwMems a = {0}; vw_mem(w, addr, path, &a);
    vw_held_in(w, &a, rest, nrest, now, path, out); vw_free(&a);
}
// What the slices inside `v`, field `rest`, view.
static void vw_held(Vw *w, IrValue *v, const int *rest, int nrest, const VwPath *path, VwMems *out) {
    if (!v || out->top || nrest > VW_FIELDS + IR_PLACE_MAX_PROJ) { if (v && nrest) out->top = true; return; }
    if (++w->steps > VW_STEPS) { out->top = true; return; }
    const IrType *t = v->type; IrInstr *d = vw_def(w, v);
    if (t && t->kind == IRT_ARRAY) { vw_held_at(w, v, rest, nrest, path, out); return; }
    // An owned slice or pointer views nothing, what it reaches may. What a call gives back, or the arms of a branch, says it below.
    bool own = t && t->kind == IRT_PTR && t->linear; if (own) nrest = 0;
    if (t && (t->kind == IRT_SLICE || own) && !(d && (d->op == IR_SUM_PAYLOAD || (t->linear && (d->op == IR_CALL || d->op == IR_PHI))))) {
        if (nrest) vw_held_at(w, v, rest[0] == VW_ANY ? rest + 1 : rest, rest[0] == VW_ANY ? nrest - 1 : nrest, path, out);
        else if (t->linear) vw_held_at(w, v, NULL, 0, path, out);
        else vw_mem(w, v, path, out);
        return;
    }
    if (!vw_holds(t) && !(t && t->kind == IRT_PTR)) return;
    if (!d) {                                                  // an aggregate parameter taken by value
        IrPlace p = vw_root(IRPB_PARAM, v->id); VwMem m = vw_of(VW_VIEW, &p); m.loose = m.deep = true; vw_add(out, &m);
        return;
    }
    switch (d->op) {
        case IR_STRUCT_NEW: case IR_SUM_NEW: case IR_ARRAY_NEW: {
            int from = 0, to = d->n_operands;
            if (nrest) {
                if (d->op == IR_STRUCT_NEW && rest[0] >= 0) { from = rest[0]; to = from + 1; }
                else if (d->op == IR_SUM_NEW && rest[0] >= 1000) {
                    if (rest[0] / 1000 - 1 != d->aux.sum.variant) return;
                    from = rest[0] % 1000; to = from + 1;
                } else if (d->op != IR_ARRAY_NEW) nrest = 0;
            }
            for (int k = from; k < to && k < d->n_operands; k++) {
                if (!d->operands[k]) continue;
                const int *r2 = nrest ? rest + 1 : NULL; int n2 = nrest ? nrest - 1 : 0;
                if (ir_takes_array(d, k) && d->operands[k]->type->kind == IRT_PTR && vw_holds(ir_receiver(d, k)))
                    vw_held_at(w, d->operands[k], r2, n2, path, out);
                else if (vw_holds(d->operands[k]->type)) vw_held(w, d->operands[k], r2, n2, path, out);
            }
            return;
        }
        case IR_LOAD: vw_held_at(w, d->operands[0], rest, nrest, path, out); return;
        case IR_SUM_PAYLOAD: {
            int full[VW_FIELDS + IR_PLACE_MAX_PROJ + 1]; full[0] = VW_SUM_STEP(d->aux.sum.variant, d->aux.sum.field);
            for (int q = 0; q < nrest; q++) full[q + 1] = rest[q];
            vw_held(w, d->operands[0], full, nrest + 1, path, out); return;
        }
        case IR_CALL: vw_call(w, d, path, out); return;
        case IR_PHI: {
            if (vw_in_path(path, v->id)) return;
            VwPath here = { v->id, path };
            for (IrPhiArg *a = d->phi_args; a; a = a->next) vw_held(w, a->value, rest, nrest, &here, out);
            return;
        }
        default:
            for (int k = 0; k < d->n_operands; k++)
                if (d->operands[k] && vw_holds(d->operands[k]->type)) vw_held(w, d->operands[k], NULL, 0, path, out);
            return;
    }
}

// All that the slices in an argument reach: what they view, what the slices lying there view, and so on, until nothing new
// comes. A CALLEE'S RECORD SAYS "HELD IN IT" OF ANY DEPTH, so whoever reads the record asks this, and not vw_held, which is one
// step: `first(W(arr[0..1]))` gives back arr[0].s, a slice of what o owns (hole 120). In one body the steps are taken by the loads.
static void vw_reach(Vw *w, IrValue *arg, const VwPath *path, VwMems *out) {
    const IrType *t = arg->type; bool ref = vw_ptrish(t); VwMems r = {0};
    if (ref) vw_held_at(w, arg, NULL, 0, path, &r); else vw_held(w, arg, NULL, 0, path, &r);
    bool more = vw_nested(ref ? t->elem : t);
    for (int i = 0; more && i < r.n && !r.top; i++) {
        if (++w->steps > VW_STEPS) { r.top = true; break; }
        VwMem m = r.m[i]; VwMems one = { &m, 1, 1, false };    // a copy: r grows
        vw_held_in(w, &one, NULL, 0, -1, path, &r);
    }
    vw_put(out, &r);
}
static void vw_ask_reach(Vw *w, IrValue *v, VwMems *out) { w->steps = 0; w->asking++; vw_reach(w, v, NULL, out); w->asking--; }
// ★ THE PAYLOAD OF A SUM THAT STAYS WHERE IT IS (case_on_a_var_parameter, 30 December). `func g(var o Opt)`: in `case o { Full(p): change(var o)
// return peek(p) }` p is a copy of the pointer that o owns, and change has freed what it points to. o keeps what it owns when it is not this
// function's: a `var` parameter, a part of one, an element of a slice, what a reference refers to. (Of its own variable `case o` takes the
// payload out, and p is the owner then; `case &x` takes nothing out.) So p is an address into o's buffer, as a reference to an element is (ea1): it may be used
// until o is moved, or lent `var` to who may free it. A payload that owns nothing is a copy, and `case s.e { Num(n): s.e = E.Num(n + 1) }` is right.
static bool vw_left_there(Vw *w, const IrInstr *i) {
    if (i->op != IR_SUM_PAYLOAD || !i->result || !lin_has_release_obligation(i->result->type, 0)) return false;
    IrInstr *d = vw_def(w, i->operands[0]);
    for (int k = 0; d && d->op == IR_SUM_PAYLOAD && k < 64; k++) d = vw_def(w, d->operands[0]);      // a payload of a payload
    if (!d || d->op != IR_LOAD) return false;
    if (d->lent) return true;                                  // `case &x`: x keeps what it has, whose variable it is or not
    IrPlace p = ir_place_of(w->def, w->nvar, d->operands[0]);
    return !p.valid || p.base_kind != IRPB_LOCAL;
}
static void vw_ask_behind(Vw *w, IrValue *v, VwMems *out) { w->steps = 0; w->asking++; vw_behind_value(w, v, NULL, out); w->asking--; }
static void vw_ask_mem(Vw *w, IrValue *v, VwMems *out)  { w->steps = 0; w->asking++; vw_mem(w, v, NULL, out); w->asking--; }
static void vw_ask_held(Vw *w, IrValue *v, VwMems *out) { w->steps = 0; w->asking++; vw_held(w, v, NULL, 0, NULL, out); w->asking--; }
static void vw_ask_held_at(Vw *w, IrValue *a, VwMems *out) { w->steps = 0; w->asking++; vw_held_at(w, a, NULL, 0, NULL, out); w->asking--; }

// ── the function laid out ────────────────────────────────────────────────────────────────────
static void vw_open(Vw *w, IrFunc *f, IrFunc *mod) {
    memset(w, 0, sizeof *w); w->f = f; w->mod = mod;
    w->nvar = f->next_value_id > 0 ? f->next_value_id : 1; w->nb = f->next_block_id > 0 ? f->next_block_id : 1;
    w->def = calloc((size_t)w->nvar, sizeof *w->def); w->par = calloc((size_t)w->nvar, sizeof *w->par);
    w->first = calloc((size_t)w->nb, sizeof *w->first); w->last = calloc((size_t)w->nb, sizeof *w->last);
    int n = 0;
    for (IrBlock *b = f->blocks; b; b = b->next) { for (IrInstr *i = b->phis; i; i = i->next) n++; for (IrInstr *i = b->instrs; i; i = i->next) n++; }
    w->ins = calloc((size_t)n + 1, sizeof *w->ins);
    if (!w->def || !w->par || !w->first || !w->last || !w->ins) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
    for (IrParam *p = f->params; p; p = p->next) if (p->value && p->value->id >= 0 && p->value->id < w->nvar) w->par[p->value->id] = p->value;
    for (IrBlock *b = f->blocks; b; b = b->next) {
        if (b->id >= 0 && b->id < w->nb) w->first[b->id] = w->n;
        for (int ph = 0; ph < 2; ph++)
            for (IrInstr *i = ph ? b->instrs : b->phis; i; i = i->next) {
                w->ins[w->n].i = i; w->ins[w->n++].b = b;
                if (i->result && i->result->id >= 0 && i->result->id < w->nvar) w->def[i->result->id] = i;
            }
        if (b->id >= 0 && b->id < w->nb) w->last[b->id] = w->n;
    }
}
static void vw_close(Vw *w) {
    for (int i = 0; i < w->n; i++) { vw_free(&w->ins[i].to); vw_free(&w->ins[i].rd); }
    free(w->def); free(w->par); free(w->first); free(w->last); free(w->ins);
}

// ── summaries: a fixpoint over the module's functions that can carry a view ──────────────────
static VwSum  *vw_sums; static int vw_nsums; static IrFunc *vw_sums_mod;
static VwSum *vw_find_sum(IrFunc *g) { for (int i = 0; i < vw_nsums; i++) if (vw_sums[i].f == g) return &vw_sums[i]; return NULL; }
static int vw_pidx(IrFunc *f, int id) { int k = 0; for (IrParam *p = f->params; p; p = p->next, k++) if (p->value && p->value->id == id) return k; return -1; }
static unsigned vw_bits(Vw *w, const VwMem *m) {
    IrValue *pv = m->at.base_id >= 0 && m->at.base_id < w->nvar ? w->par[m->at.base_id] : NULL;
    bool own = pv && pv->type && (pv->type->kind == IRT_SLICE || (pv->type->kind == IRT_PTR && (pv->type->is_raw || pv->type->linear)));
    if (m->kind == VW_SELF) return VW_B_MEM;
    if (m->behind) return VW_B_PTR;
    if (own && !m->at.nproj && !m->deep) return VW_B_MEM;      // the parameter is itself the pointer or slice
    return m->kind == VW_PTR ? VW_B_PTR : VW_B_HELD;
}
static bool vw_sum_keep(VwSum *s, int d, int k, unsigned bits) {
    for (int i = 0; i < s->nkeep; i++) if (s->keep[i].d == d && s->keep[i].k == k) {
        if ((s->keep[i].bits | bits) == s->keep[i].bits) return false;
        s->keep[i].bits |= bits; return true;
    }
    if (s->nkeep == s->ckeep) { s->ckeep = s->ckeep ? 2 * s->ckeep : 4; s->keep = vw_grow(s->keep, sizeof *s->keep * (size_t)s->ckeep); }
    s->keep[s->nkeep++] = (VwKeep){ d, k, bits };
    return true;
}
// What is stored is not known, or not where: then any slice of an argument may be in any other that can hold one.
static bool vw_sum_lost(VwSum *s, const VwMems *to, const VwMems *from) {
    bool ch = false; int d = 0;
    for (IrParam *p = s->f->params; p; p = p->next, d++) {
        const IrType *t = p->value ? p->value->type : NULL; bool in = to->top && t && vw_ptrish(t) && vw_holds(t->elem);
        for (int j = 0; j < to->n && !in; j++) in = to->m[j].at.base_kind == IRPB_PARAM && vw_pidx(s->f, to->m[j].at.base_id) == d;
        int k = 0;
        for (IrParam *q = s->f->params; in && q; q = q->next, k++) {
            bool has = from->top;
            for (int x = 0; x < from->n && !has; x++) has = from->m[x].at.base_kind == IRPB_PARAM && vw_pidx(s->f, from->m[x].at.base_id) == k;
            if (has && k != d) ch |= vw_sum_keep(s, d, k, 7u);
        }
    }
    return ch;
}
static bool vw_sum_pass(VwSum *s, IrFunc *mod) {
    Vw w; vw_open(&w, s->f, mod); bool ch = false;
    for (IrBlock *b = s->f->blocks; b; b = b->next) {
        if (b->term.kind != IR_TERM_RET || !b->term.cond) continue;
        VwMems m = {0}; IrValue *v = b->term.cond;
        if (vw_holds(v->type)) vw_ask_held(&w, v, &m);
        if (v->type && v->type->kind == IRT_PTR) { VwMems p = {0}; vw_ask_mem(&w, v, &p); vw_put(&m, &p); }
        if (m.top && !s->top) { s->top = true; ch = true; }
        for (int i = 0; i < m.n; i++) {
            int k = m.m[i].at.base_kind == IRPB_PARAM ? vw_pidx(s->f, m.m[i].at.base_id) : -1;
            unsigned bits = vw_bits(&w, &m.m[i]);
            if (k >= 0 && k < 64 && (s->ret[k] | bits) != s->ret[k]) { s->ret[k] |= (unsigned char)bits; ch = true; }
        }
        vw_free(&m);
    }
    for (int q = 0; q < w.n; q++) {
        IrInstr *i = w.ins[q].i; VwMems src = {0};
        if (i->op == IR_STORE && i->n_operands >= 2 && i->operands[1] && vw_holds(i->operands[1]->type)) {
            const VwMems *to = vw_target(&w, q); bool out = to->top;
            for (int j = 0; j < to->n; j++) out |= to->m[j].at.base_kind == IRPB_PARAM;
            if (!out) continue;
            vw_ask_held(&w, i->operands[1], &src);
            if (src.top || to->top) ch |= vw_sum_lost(s, to, &src);
            for (int j = 0; j < to->n; j++) {
                int d = to->m[j].at.base_kind == IRPB_PARAM ? vw_pidx(s->f, to->m[j].at.base_id) : -1;
                for (int x = 0; d >= 0 && x < src.n; x++) {
                    int k = src.m[x].at.base_kind == IRPB_PARAM ? vw_pidx(s->f, src.m[x].at.base_id) : -1;
                    if (k >= 0 && !(k == d && src.m[x].kind == VW_VIEW)) ch |= vw_sum_keep(s, d, k, vw_bits(&w, &src.m[x]));
                }
            }
        } else if (i->op == IR_CALL) {
            for (VwKept z = {0}; vw_kept(mod, i, &z); ) {
                VwMems dst = {0}, from = {0};
                vw_ask_mem(&w, i->operands[z.d], &dst); vw_apply(&w, i, z.k, z.bits, NULL, &from);
                if (dst.top || from.top) ch |= vw_sum_lost(s, &dst, &from);
                for (int j = 0; j < dst.n; j++) {
                    int d = dst.m[j].at.base_kind == IRPB_PARAM ? vw_pidx(s->f, dst.m[j].at.base_id) : -1;
                    for (int x = 0; d >= 0 && x < from.n; x++) {
                        int k = from.m[x].at.base_kind == IRPB_PARAM ? vw_pidx(s->f, from.m[x].at.base_id) : -1;
                        if (k >= 0 && !(k == d && from.m[x].kind == VW_VIEW)) ch |= vw_sum_keep(s, d, k, vw_bits(&w, &from.m[x]));
                    }
                }
                vw_free(&dst); vw_free(&from);
            }
        }
        vw_free(&src);
    }
    vw_close(&w);
    return ch;
}
static void vw_module(IrFunc *mod) {
    if (vw_sums_mod == mod) return;
    for (int i = 0; i < vw_nsums; i++) free(vw_sums[i].keep);
    free(vw_sums); vw_sums = NULL; vw_nsums = 0; vw_sums_mod = mod;
    int n = 0; for (IrFunc *f = mod; f; f = f->next) n++;
    vw_sums = calloc((size_t)n + 1, sizeof *vw_sums); if (!vw_sums) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
    for (IrFunc *f = mod; f; f = f->next) {
        if (f->is_extern) continue;
        bool rel = vw_holds(f->ret_type) || (f->ret_type && f->ret_type->kind == IRT_PTR);
        for (IrParam *p = f->params; p && !rel; p = p->next) {
            const IrType *t = p->value ? p->value->type : NULL;
            rel = t && (t->kind == IRT_PTR || t->kind == IRT_ARRAY || t->kind == IRT_SLICE) && vw_holds(t->elem);
            rel = rel || (t && t->kind == IRT_PTR && !t->is_raw && t->ptr_mut);
        }
        if (rel) vw_sums[vw_nsums++].f = f;
    }
    for (bool ch = true; ch; ) { ch = false; for (int i = 0; i < vw_nsums; i++) ch |= vw_sum_pass(&vw_sums[i], mod); }
}
static const VwSum *vw_summary(IrFunc *g, IrFunc *mod) { (void)mod; return vw_find_sum(g); }

// ── events: what changes memory ──────────────────────────────────────────────────────────────
typedef enum { VW_WRITE, VW_LEND, VW_MOVE, VW_AGAIN } VwAct;
typedef struct { int q; VwAct act; VwMems m; bool strong, written, taken, bare; IrValue *via; } VwEvent;     // taken: see vw_owner; bare: see vw_bare_move

// ★ WHO RECEIVES AN OWNER ENDS IT (hole 103). `mov x` is an IR_CONSUME of x's slot, and some owners have none: an array
// that is a parameter or a payload is the address it came as, and any owned parameter or payload may be the value itself.
// `func go(mov o Box[2]) { s = g(o)  drop(mov o)  s[0] }` was a call and no more. So what can receive one is asked, as
// linearity.h asks it: an argument the callee owns, a part of a new value, a store.
static bool vw_receives(IrFunc *mod, const IrInstr *i, int k) {
    // The copy of a lent payload (IrValue.view) receives nothing: `s = vb(b)`, `t = vb(b)` makes a second copy, and e is not moved.
    // If anything were taken out of the copy, linearity.h and the kernel would not take the slot for one, and the store is E020.
    if (i->op == IR_STORE && i->n_operands && i->operands[0] && i->operands[0]->view) return false;
    if (i->op == IR_STRUCT_NEW || i->op == IR_SUM_NEW) return true;
    if (i->op == IR_STORE) return k == 1;
    if (i->op != IR_CALL || k < vw_arg0(i)) return false;
    IrFunc *g = bor_call_target(mod, i); IrParam *p = g ? g->params : NULL;
    for (int n = 0; p && n < k; n++) p = p->next;
    return !g || (p && p->value && p->value->owns);
}
// The one resource of the variant a payload comes from? Then who receives it receives all that the sum owned.
static bool vw_sole_owner(const IrInstr *d) {
    const IrType *t = d->n_operands && d->operands[0] ? d->operands[0]->type : NULL; int v = d->aux.sum.variant, n = 0;
    t = t && t->kind == IRT_SUM && t->fields && v >= 0 && v < t->n_fields ? t->fields[v] : NULL;
    if (!t || t->kind != IRT_STRUCT || !t->fields) return true;
    for (int k = 0; k < t->n_fields; k++) n += lin_has_release_obligation(t->fields[k], 0);
    return n <= 1;
}
// The places that end when `by` receives v, an owner without a slot of its own. Nothing for one that has a slot: a CONSUME of
// it stands between its load and `by`.
static void vw_owner(Vw *w, IrValue *v, const IrInstr *by, VwMems *out) {
    IrInstr *d = vw_def(w, v);
    if (!v || !lin_has_release_obligation(v->type, 0)) return;
    while (d && d->op == IR_CAST && d->n_operands) { v = d->operands[0]; d = vw_def(w, v); }
    if (d && d->op == IR_LOAD) {                               // `c = mov o`: element by element
        IrPlace p = ir_place_of(w->def, w->nvar, d->operands[0]);
        for (const IrInstr *c = d->next; c && c != by; c = c->next) {
            IrPlace m = c->op == IR_CONSUME && c->n_operands ? ir_place_of(w->def, w->nvar, c->operands[0]) : (IrPlace){0};
            if (m.valid && p.valid && ir_place_overlaps(&m, &p)) return;
        }
        IrInstr *r = p.valid ? vw_def(w, p.base_id >= 0 && p.base_id < w->nvar && w->def[p.base_id] ? w->def[p.base_id]->result : NULL) : NULL;
        if (!p.valid || (r ? r->op != IR_SUM_PAYLOAD : p.base_kind != IRPB_PARAM)) return;
        VwMems m = {0}; vw_ask_mem(w, d->operands[0], &m); if (m.top) out->top = true;
        for (int k = 0; k < m.n; k++) if (m.m[k].kind == VW_SELF) vw_add(out, &m.m[k]);
        vw_free(&m); return;
    }
    while (d && d->op == IR_SUM_PAYLOAD && d->n_operands) {
        IrPlace own = vw_root(IRPB_LOCAL, d->result->id); VwMem m = vw_of(VW_SELF, &own); vw_add(out, &m);
        if (!vw_sole_owner(d)) return;
        v = d->operands[0]; d = vw_def(w, v);
        if (d && d->op == IR_LOAD) {
            VwMems h = {0}; vw_ask_mem(w, d->operands[0], &h); if (h.top) out->top = true;
            for (int k = 0; k < h.n; k++) { VwMem x = vw_of(VW_SELF, &h.m[k].at); vw_add(out, &x); }
            vw_free(&h);
        }
    }
    if (!d && v && v->id >= 0 && v->id < w->nvar && w->par[v->id]) { IrPlace p = vw_root(IRPB_PARAM, v->id); VwMem m = vw_of(VW_SELF, &p); vw_add(out, &m); }
}

// ★ A MOVE WITHOUT THE WORD (hole 107). `return q`, `g = q`, `w.q = q`, `W(q, 1)`, `[q]` and a `case` that gives q move q as
// `mov q` does. There is a load and no CONSUME; who receives what was loaded owns it. So the load is the move, whoever
// receives, a `return` included, and what q held of itself is asked here for all of them. got: the values that are received.
static char *vw_received(const Vw *w) {
    char *got = calloc((size_t)w->nvar + 1, 1);
    if (!got) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
    for (IrBlock *b = w->f->blocks; b; b = b->next) {
        IrInstr *i = b->instrs; int k = 0;
        for (bool ret = b->term.kind == IR_TERM_RET; i || ret; ) {
            IrValue *v = NULL;
            if (!i) { v = b->term.cond; ret = false; }
            else if (k >= i->n_operands) { i = i->next; k = 0; continue; }
            else { if (vw_receives(w->mod, i, k)) v = i->operands[k]; k++; }
            for (IrInstr *d; v && v->id >= 0 && v->id < w->nvar && !got[v->id]; v = d && d->op == IR_CAST && d->n_operands ? d->operands[0] : NULL) got[v->id] = 1, d = w->def[v->id];
        }
    }
    return got;
}
static bool vw_bare_move(const Vw *w, const IrInstr *i, const char *got) {
    if (i->op != IR_LOAD || !i->result || i->result->id < 0 || i->result->id >= w->nvar || !got[i->result->id] || !lin_has_release_obligation(i->result->type, 0)) return false;
    IrPlace p = ir_place_of(w->def, w->nvar, i->operands[0]);
    for (const IrInstr *c = i->next; c; c = c->next) {         // `mov q`: the CONSUME that follows says it
        for (int k = 0; k < c->n_operands; k++) if (c->operands[k] == i->result) return true;
        IrPlace m = c->op == IR_CONSUME && c->n_operands ? ir_place_of(w->def, w->nvar, c->operands[0]) : (IrPlace){0};
        if (m.valid && p.valid && ir_place_overlaps(&m, &p)) return false;
    }
    return true;
}

// The type of the memory a slice kept in a parameter's place views, or NULL.
static const IrType *vw_viewed(const Vw *w, const IrPlace *at) {
    const IrValue *pv = at->base_kind == IRPB_PARAM && at->base_id >= 0 && at->base_id < w->nvar ? w->par[at->base_id] : NULL;
    const IrType *t = pv ? pv->type : NULL;
    if (t && t->kind == IRT_PTR && !t->is_raw) t = t->elem;
    for (int k = 0; t && k < at->nproj; k++) {
        const IrProj *x = &at->proj[k];
        if (x->kind == IRPJ_FIELD) t = t->kind == IRT_STRUCT && t->fields && x->field >= 0 && x->field < t->n_fields ? t->fields[x->field] : NULL;
        else t = t->kind == IRT_ARRAY && !x->ranged ? t->elem : NULL;
    }
    return t && !at->truncated && t->kind == IRT_SLICE ? t->elem : NULL;
}
// What x's elements view (deep) and x's own memory are two memories: `t = x[i]; x[i] = x[j]; x[j] = t`, the inner line
// of a sort, changes x and nothing t.s shows. One only if an element can hold a slice of x's memory.
static bool vw_apart(const Vw *w, const VwMem *a, const VwMem *b) {
    if (a->deep == b->deep) return false;
    const IrType *m = vw_viewed(w, &a->at), *n = vw_viewed(w, &b->at);
    return m && n && !vw_may_view(m, m) && !vw_may_view(n, n);
}
static bool vw_conflict(const Vw *w, const VwMem *x, const VwEvent *e) {
    for (int i = 0; i < e->m.n; i++) {
        const VwMem *y = &e->m.m[i];
        if (!vw_at_meets(x, y)) continue;
        bool same_in = x->loose || y->loose || !vw_proj_eq(&x->at, &y->at) || ir_place_overlaps(&x->in, &y->in);
        switch (x->kind) {
            case VW_SELF: if (y->kind == VW_SELF && (e->act != VW_LEND || e->written)) return true; break;
            case VW_PTR:
                if (e->act == VW_WRITE ? y->kind == VW_PTR && same_in
                  : e->act == VW_LEND  ? (e->strong && y->kind != VW_VIEW) || (e->written && y->kind == VW_PTR && same_in)
                  : e->act == VW_MOVE  ? y->kind == VW_SELF : false) return true;
                break;
            case VW_VIEW:
                if (x->behind) {
                    if (y->kind == VW_VIEW && same_in && (e->act == VW_MOVE || (e->act == VW_LEND && (e->strong || e->written)))) return true;
                    break;
                }
                if (y->kind == VW_VIEW && same_in && !vw_apart(w, x, y) && (e->act == VW_WRITE || (e->act == VW_LEND && e->written))) return true;
                break;
        }
    }
    return false;
}

// ── what keeps a view alive ──────────────────────────────────────────────────────────────────
typedef struct { IrValue *ssa; VwMem slot; bool exit_use, addr, lost, pay, look; IrValue *until; } VwCarrier;   // addr: an address, not a slice (ea1); pay: a payload left in its sum, or made from one (vw_left_there); look: a copy of what stays (vw_only_looks); until: the loan of a `case &`, to its end lost: it is not known where the slice was stored, so anything may read it

static bool vw_reads(const VwCarrier *c, const VwMems *rd) {
    for (int i = 0; i < rd->n; i++) {
        const VwMem *y = &rd->m[i];
        if (!vw_at_meets(&c->slot, y) || (y->kind == VW_VIEW && c->slot.kind != VW_VIEW)) continue;
        // `q[0].s`, q a slice parameter: read by what reads that part of what q views, or all of it, `rd(q)`
        if (y->kind == VW_VIEW) { if (y->loose || c->slot.loose || ir_place_overlaps(&y->in, &c->slot.in)) return true; continue; }
        if (c->slot.kind == y->kind || y->at.nproj <= c->slot.at.nproj) return true;
    }
    return rd->top;
}
// Is a pointer read out of the place `at`, or the place handed to someone who can?
static bool vw_uses_place(Vw *w, const IrInstr *i, const IrPlace *at) {
    if (i->op == IR_FIELD_PTR || i->op == IR_ELEM_PTR || i->op == IR_CAST || i->op == IR_CONSUME || i->op == IR_BORROW || i->op == IR_BORROW_END) return false;
    if (i->op == IR_LOAD && !(i->result && vw_points(i->result->type))) return false;                 // `b.k`, a number
    for (int o = i->op == IR_STORE ? 1 : 0; o < i->n_operands; o++) {
        const IrType *t = i->operands[o] ? i->operands[o]->type : NULL;
        if (!t || (t->kind != IRT_PTR && t->kind != IRT_ARRAY)) continue;
        IrPlace p = ir_place_of(w->def, w->nvar, i->operands[o]);
        if (p.valid && p.base_kind == at->base_kind && p.base_id == at->base_id && ir_place_overlaps(&p, at)) return true;
    }
    return false;
}
static bool vw_uses(Vw *w, int q, const VwCarrier *c) {
    IrInstr *i = w->ins[q].i;
    if (c->lost) return true;
    if (c->pay && !c->ssa) return vw_uses_place(w, i, &c->slot.at);
    if (!c->ssa) return vw_reads(c, &w->ins[q].rd);
    for (int o = 0; o < i->n_operands; o++) if (i->operands[o] == c->ssa) return true;
    for (IrPhiArg *a = i->phi_args; a; a = a->next) if (a->value == c->ssa) return true;
    return false;
}
static bool vw_kills(Vw *w, int q, const VwCarrier *c) {
    IrInstr *i = w->ins[q].i;
    if (c->until) return i->op == IR_BORROW_END && i->n_operands >= 1 && i->operands[0] == c->until;
    if (c->ssa) return i->result == c->ssa;
    if (c->lost) return false;
    if (i->op != IR_STORE || c->slot.kind != VW_SELF || i->n_operands < 2) return false;
    IrPlace p = ir_place_of(w->def, w->nvar, i->operands[0]);
    if (!p.valid || p.base_kind == IRPB_DEREF || p.truncated || p.base_id != c->slot.at.base_id) return false;
    if (p.nproj > c->slot.at.nproj && c->addr) return false;
    IrInstr *root = p.base_id >= 0 && p.base_id < w->nvar ? w->def[p.base_id] : NULL;
    const IrType *t = root && root->op == IR_ALLOCA ? root->aux.alloca_ty : NULL;
    if (p.nproj > c->slot.at.nproj) {                          // a part of the place: is it all that holds slices there?
        for (int k = 0; k < c->slot.at.nproj && t; k++)
            t = t->kind == IRT_ARRAY ? t->elem : t->kind == IRT_STRUCT && t->fields && c->slot.at.proj[k].kind == IRPJ_FIELD && c->slot.at.proj[k].field < t->n_fields ? t->fields[c->slot.at.proj[k].field] : NULL;
        if (vw_ends_array(w, q, &c->slot.at, -1)) return true;
        if (!t || !vw_covers(t, &p, c->slot.at.nproj)) return false;
    }
    for (int k = 0; k < p.nproj && k < c->slot.at.nproj; k++) {
        const IrProj *x = &p.proj[k], *y = &c->slot.at.proj[k];
        if (x->kind != y->kind) return false;
        if (x->kind == IRPJ_FIELD ? x->field != y->field : !(x->off_known && y->off_known && x->off == y->off && !x->ranged && !y->ranged)) return false;
    }
    return true;
}
// From just after instruction `q`: is `to` reached with the carrier not overwritten (to >= 0), or is the
// carrier used before it is overwritten (to < 0)? `made`: the instruction that left the slice there.
static bool vw_walk(Vw *w, int q, int to, const VwCarrier *c, int made) {
    char *seen = calloc((size_t)w->nb, 1); IrBlock **st = malloc(sizeof *st * (size_t)(2 * w->nb + 2));
    if (!seen || !st) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
    int top = 0; IrBlock *b = w->ins[q].b; int from = q + 1; bool r = false;
    for (;;) {
        bool stop = false;
        for (int k = from; k < w->last[b->id] && !stop; k++) {
            if (to >= 0 ? k == to : vw_uses(w, k, c)) { r = true; goto done; }
            if (vw_kills(w, k, c)) stop = true;
        }
        if (!stop) {
            if (to < 0 && b->term.kind == IR_TERM_RET && (c->ssa ? b->term.cond == c->ssa : c->exit_use)) { r = true; goto done; }
            IrBlock *sc[4]; int ns = bor_succs(b, sc);
            for (int k = 0; k < ns; k++) {
                if (!sc[k] || sc[k]->id < 0 || sc[k]->id >= w->nb || seen[sc[k]->id]) continue;
                if (!c->ssa && !c->addr && c->slot.kind == VW_SELF && vw_loop_ends(w, b, sc[k], &c->slot.at, made)) continue;
                seen[sc[k]->id] = 1; st[top++] = sc[k];
            }
        }
        if (!top) break;
        b = st[--top]; from = w->first[b->id];
    }
done:
    free(seen); free(st);
    return r;
}
// ★ THE ARRAY OF A PAYLOAD ENDS WITH ITS ARM (holes 84 and 106). `case e { S(v): t = v[0..2] ..}`: v is a copy, made with
// the copy of all of e, before the arms part. So the next `case` writes over it whichever arm it takes, and a slice of v is good
// inside the arm only. Is the carrier, made at `q`, used after the arm that begins with `home` has been left?
static bool vw_outlives(Vw *w, int q, const IrBlock *home, const VwCarrier *c) {
    int nb = w->nb, top = 0; char *in = calloc((size_t)nb + 1, 1), *seen = calloc((size_t)(2 * nb) + 2, 1); int *st = malloc(sizeof *st * (size_t)(2 * nb + 2));
    if (!in || !seen || !st) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
    IrBlock **at = calloc((size_t)nb + 1, sizeof *at); if (!at) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
    for (IrBlock *b = w->f->blocks; b; b = b->next) if (b->id >= 0 && b->id < nb) { at[b->id] = b; in[b->id] = 1; }
    if (w->f->entry != home) { in[w->f->entry->id] = 0; st[top++] = w->f->entry->id; }
    while (top) {                                              // not in the arm: what the entry reaches past it
        IrBlock *sc[4]; int ns = bor_succs(at[st[--top]], sc);
        for (int k = 0; k < ns; k++) if (sc[k] && sc[k] != home && sc[k]->id >= 0 && sc[k]->id < nb && in[sc[k]->id]) { in[sc[k]->id] = 0; st[top++] = sc[k]->id; }
    }
    // Made outside, it was read from where a slice of v was put inside; that store is asked itself, and knows what came after it.
    IrBlock *b = w->ins[q].b; int from = q + 1; bool out = false, r = false;
    for (bool made = in[b->id]; made; ) {
        bool stop = false;
        for (int k = from; k < w->last[b->id] && !stop && !r; k++) { if (out && vw_uses(w, k, c)) r = true; else stop = vw_kills(w, k, c); }
        if (r || (!stop && out && b->term.kind == IR_TERM_RET && (c->ssa ? b->term.cond == c->ssa : c->exit_use))) { r = true; break; }
        IrBlock *sc[4]; int ns = stop ? 0 : bor_succs(b, sc);
        for (int k = 0; k < ns; k++) {
            if (!sc[k] || sc[k]->id < 0 || sc[k]->id >= nb) continue;
            int s = 2 * sc[k]->id + (out || !in[sc[k]->id] || sc[k] == home);
            if (!seen[s]) { seen[s] = 1; st[top++] = s; }
        }
        if (!top) break;
        int s = st[--top]; b = at[s / 2]; out = s & 1; from = w->first[b->id];
    }
    free(in); free(seen); free(st); free(at);
    return r;
}
// Does the access go through the carrier, or a slice taken from it? Then it is the view being used.
static bool vw_through(Vw *w, IrValue *v, const VwCarrier *c, int depth) {
    if (!v || depth > 24) return false;
    if (c->ssa && v == c->ssa) return true;
    IrInstr *d = vw_def(w, v);
    if (!d) return false;
    switch (d->op) {
        case IR_ELEM_PTR: case IR_FIELD_PTR: case IR_SLICE_DATA: case IR_MAKE_SLICE: case IR_SUBSLICE: case IR_CAST:
            return vw_through(w, d->operands[0], c, depth + 1);
        case IR_LOAD: {
            IrPlace p = ir_place_of(w->def, w->nvar, d->operands[0]);
            if (!p.valid || p.base_kind == IRPB_DEREF) return false;
            if (!c->ssa && c->slot.kind == VW_SELF && p.base_id == c->slot.at.base_id && ir_place_overlaps(&p, &c->slot.at)) return true;
            if (p.base_kind != IRPB_LOCAL || p.nproj) return false;
            int n = 0;                                         // a slice of it kept in another local
            for (int q = 0; q < w->n; q++) {
                IrInstr *s = w->ins[q].i;
                if (s->op != IR_STORE || s->n_operands < 2) continue;
                IrPlace a = ir_place_of(w->def, w->nvar, s->operands[0]);
                if (a.base_kind != IRPB_LOCAL || a.base_id != p.base_id) continue;
                if (a.nproj || !vw_through(w, s->operands[1], c, depth + 4)) return false;
                n++;
            }
            return n > 0;
        }
        default: return false;
    }
}

// The name of value `id`, or of the place it was read from; *at gets which.
static IrName *vw_name(Vw *w, int id, int *at) {
    IrValue *v = id >= 0 && id < w->nvar ? (w->def[id] ? w->def[id]->result : w->par[id]) : NULL;
    *at = id;
    if (v && v->src_name) return v->src_name;
    IrInstr *d = v ? w->def[id] : NULL;                        // a value just read from a named slot
    if (d && (d->op == IR_LOAD || d->op == IR_SUM_PAYLOAD) && d->n_operands) {
        IrPlace p = ir_place_of(w->def, w->nvar, d->operands[0]);
        if (p.valid && p.base_id != id) return vw_name(w, p.base_id, at);
    }
    return NULL;
}
// Is the carrier an argument that waits, taken before the instruction q for a call or a new value that comes after it?
static bool vw_waits(Vw *w, int q, const VwCarrier *c) {
    if (!c->ssa || vw_uses(w, q, c)) return false;
    for (int k = q + 1; k < w->n; k++) {
        IrOp o = w->ins[k].i->op;
        if ((o == IR_CALL || o == IR_STRUCT_NEW || o == IR_SUM_NEW || o == IR_ARRAY_NEW) && vw_uses(w, k, c)) return true;
    }
    return false;
}
static void vw_report(Borrow *B, Vw *w, const VwEvent *e, const VwCarrier *c, const VwMem *x) {
    IrInstr *i = w->ins[e->q].i;
    for (int k = 0; k < B->nfinds; k++) if (B->finds[k].line == i->line && (B->finds[k].code == 4 || B->finds[k].col == i->col || (c->look && (B->finds[k].code == 8 || B->finds[k].code == 87)))) {
        BorrowFinding *o = &B->finds[k]; int at;
        if (c->look && o->code == 4 && !o->view && vw_waits(w, e->q, c)) {       // bor_check_call saw it, and does not know why
            o->view = 6; o->owner = vw_name(w, x ? x->at.base_id : -1, &at); o->line = i->line; o->col = i->col;
        }
        return;
    }
    int n = B->nfinds; bor_add(B, i->line, i->col, 4);
    if (B->nfinds == n) return;
    BorrowFinding *f = &B->finds[B->nfinds - 1];
    f->view = 1 + (int)e->act;
    int h; f->owner = vw_name(w, x ? x->at.base_id : -1, &h);
    f->holder = vw_name(w, c->ssa ? c->ssa->id : c->slot.at.base_id, &h);
    f->self = x && x->at.base_id == h;
    f->addr = c->addr; f->pay = c->pay;
    if (c->look && vw_uses(w, e->q, c)) f->view = 0;            // one call is given both
    else if (c->look && vw_waits(w, e->q, c)) f->view = 6;      // a later argument changes it
    if (c->look) f->pay = false;
    if (c->pay && c->ssa && vw_def(w, c->ssa) && vw_def(w, c->ssa)->op == IR_SUM_PAYLOAD) f->holder = NULL;     // the payload itself, not what it was read through
    // read again only by the next turn of a loop (`for x in v.items`): no use of it follows the change in the text
    f->loop = c->ssa && !c->ssa->src_name;
    for (int k = e->q; k < w->n && f->loop; k++) if (vw_uses(w, k, c) || (k + 1 == w->last[w->ins[k].b->id] && w->ins[k].b->term.kind == IR_TERM_RET && c->ssa && w->ins[k].b->term.cond == c->ssa)) f->loop = false;
    IrInstr *hd = h >= 0 && h < w->nvar ? w->def[h] : NULL;
    const IrType *ht = hd && hd->op == IR_ALLOCA ? hd->aux.alloca_ty : c->ssa ? c->ssa->type : NULL;
    f->holds = !(ht && ht->kind == IRT_SLICE);
    f->owns = f->holds && !f->self && lin_has_release_obligation(ht, 0);
}

// Is `v` the value the move at `q` takes? It was read from that place last before the move: it left the owner
// with the move, and is no view of it.
static bool vw_moved_out(Vw *w, int q, const IrValue *v) {
    IrPlace p = ir_place_of(w->def, w->nvar, w->ins[q].i->operands[0]);
    for (int k = q - 1; k >= 0 && w->ins[k].b == w->ins[q].b; k--) {
        IrInstr *i = w->ins[k].i;
        if (i->op != IR_LOAD) continue;
        IrPlace a = ir_place_of(w->def, w->nvar, i->operands[0]);
        if (a.valid && p.valid && a.base_kind == p.base_kind && a.base_id == p.base_id && a.nproj == p.nproj && ir_place_overlaps(&a, &p)) return i->result == v;
    }
    return false;
}
// One creation at `q`: is what it views changed while its carrier is still used?
static void vw_check_creation(Borrow *B, Vw *w, int q, const VwCarrier *c, const VwMems *src, const VwEvent *ev, int nev) {
    if (!src->n && !src->top) return;
    for (int k = 0; k < nev; k++) {
        const VwEvent *e = &ev[k]; const VwMem *x = NULL;
        if (c->addr && !(e->act == VW_MOVE || (e->act == VW_LEND && e->strong))) continue;
        if (c->addr && c->ssa && e->act == VW_MOVE && (e->bare ? w->ins[e->q].i->result == c->ssa : vw_moved_out(w, e->q, c->ssa))) continue;
        for (int j = 0; j < src->n && !x; j++) if (vw_conflict(w, &src->m[j], e)) x = &src->m[j];
        if (!x && !((src->top || e->m.top) && e->act != VW_AGAIN)) continue;     // not known: of anything, to anything
        if (e->act == VW_AGAIN) { if (vw_outlives(w, q, w->ins[e->q].b, c)) vw_report(B, w, e, c, x); continue; }
        if (e->act == VW_WRITE && !c->ssa && vw_kills(w, e->q, c)) continue;   // the holder given a new view
        // The change makes the carrier again: `d = part(var b)` in a loop. The uses that follow are of the new d; the
        // one of the turn before is gone, unless it was kept, and what keeps it is a carrier with a creation of its own.
        if (c->ssa && !e->bare && vw_kills(w, e->q, c)) continue;
        if (!(e->bare && e->q == q) && !vw_walk(w, q, e->q, c, q)) continue;     // a bare move: what was loaded holds what q held
        // a call that changes the memory and is handed the slice too uses it: `work(var q)` after
        // `q.v = q.d[0..2]` gave work one place as two fields, and its proofs take two fields for two places
        // `f(mov o, s)`, s a slice of what o owns: f may release it, and then read s
        // `two(var o, p)`, p a payload of o: two may change o first and read p then
        bool handed = ((e->act == VW_LEND && (!c->ssa || c->pay)) || e->taken) && vw_uses(w, e->q, c);
        if (!handed && !vw_walk(w, e->q, -1, c, q)) continue;
        if (e->via && vw_through(w, e->via, c, 0)) continue;
        vw_report(B, w, e, c, x);
    }
}

// ★ BEFORE THE CALL. `read(var l, var buf)` fills buf and leaves a slice of it in l. That slice is no second way to buf
// while read runs: l had none when the call began. So what an argument holds counts if it was stored where the call can
// still come after it, in a loop by the call itself, a turn before: then read is handed the old slice as it fills buf.
// A new l each turn, `var l = Line("", 0)`, has none, nor has one whose slice is stored over, `l.s = ""` (vw_lasts).
static char *vw_before(Vw *w, int q) {
    char *at = calloc((size_t)w->n + 1, 1), *into = calloc((size_t)w->nb + 1, 1); int home = w->ins[q].b->id;
    if (!at || !into) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
    for (bool ch = true; ch; ) {                               // the blocks from whose end the call is reached
        ch = false;
        for (IrBlock *b = w->f->blocks; b; b = b->next) {
            IrBlock *sc[4]; int ns = bor_succs(b, sc);
            if (b->id < 0 || b->id >= w->nb || into[b->id]) continue;
            for (int k = 0; k < ns && !into[b->id]; k++) if (sc[k] && sc[k]->id >= 0 && sc[k]->id < w->nb && (sc[k]->id == home || into[sc[k]->id])) into[b->id] = 1, ch = true;
        }
    }
    for (int k = 0; k < w->n; k++) { int b = w->ins[k].b->id; at[k] = b < 0 || b >= w->nb || into[b] || (b == home && k < q); }
    free(into);
    return at;
}
// The names for "`l` still holds a slice of `b`": of the holder, of what it views, and of its field if only one has slices.
static void vw_say_held(Vw *w, BorrowFinding *f, IrValue *arg, IrValue *via, bool turn) {
    IrPlace a = ir_place_of(w->def, w->nvar, arg), b = ir_place_of(w->def, w->nvar, via); int h, o;
    if (!a.valid || !b.valid || a.base_id == b.base_id) return;
    IrName *hn = vw_name(w, a.base_id, &h), *on = vw_name(w, b.base_id, &o);
    if (!hn || !on || h == o) return;
    f->view = 5; f->holder = hn; f->owner = on; f->loop = turn;
    const IrType *t = a.nproj ? NULL : arg->type->elem, *lt = vw_type_at(w, &a, 0); int only = -1, many = 0;
    if (lt && lt->kind == IRT_ARRAY) t = NULL;                 // `l`, a `Line[2]`, has no `l.s`
    for (int k = 0; t && t->kind == IRT_STRUCT && t->fields && k < t->n_fields; k++) if (vw_holds(t->fields[k])) { only = k; many++; }
    if (many == 1 && t->fields[only]->kind == IRT_SLICE && t->field_names) f->field = t->field_names[only];
}
static bool vw_rival(Vw *w, int q, IrValue *arg, bool own, bool inside, const VwEvent *e) {
    VwMems m = {0}; bool ref = vw_ptrish(arg->type);
    if (own) vw_ask_mem(w, arg, &m);
    if (inside) { VwMems h = {0}; w->held_q = ref ? q : -1; if (ref) vw_ask_held_at(w, arg, &h); else vw_ask_held(w, arg, &h); vw_put(&m, &h); }
    bool hit = m.top || e->m.top;
    for (int j = 0; j < m.n && !hit; j++) hit = vw_conflict(w, &m.m[j], e);
    if (!hit && inside && vw_nested(ref ? arg->type->elem : arg->type)) {
        VwMems h = {0}; vw_ask_reach(w, arg, &h); hit = h.top;
        for (int j = 0; j < h.n && !hit; j++) hit = vw_conflict(w, &h.m[j], e);
        vw_free(&h);
    }
    vw_free(&m);
    return hit;
}
// Two arguments of one call that reach one memory, one of them written, where bor_origins cannot name what
// one of them views: a view in a payload, in a struct a call returned, or in a struct lent `var` before.
// A slice INSIDE the other argument counts too, `g(var a, W(a[0..2]))`. One inside the written argument does
// not: `f(var lexer, text)` writes the lexer, and is legal.
static void vw_check_rivals(Borrow *B, Vw *w, int q, const VwEvent *ev, int from, int to) {
    IrInstr *i = w->ins[q].i;
    for (int e = from; e < to; e++) {
        if (!ev[e].written) continue;
        BorPlaces p = {0}; bool named = bor_origins_of(w->f, w->def, w->nvar, ev[e].via, false, &p); free(p.p);
        for (int k = vw_arg0(i); k < i->n_operands; k++) {
            IrValue *arg = i->operands[k]; bool other = false;
            if (!arg || arg == ev[e].via || !arg->type || (arg->type->kind == IRT_PTR && arg->type->is_raw)) continue;
            const IrType *at = arg->type; bool ref = vw_ptrish(at), inside = vw_holds(ref ? at->elem : at);
            if (named && ref) { BorPlaces o = {0}; other = bor_origins_of(w->f, w->def, w->nvar, arg, false, &o); free(o.p); }
            bool own = ref && !(named && other);                               // else compared (bor_check_call)
            if (!vw_rival(w, q, arg, own, inside, &ev[e])) continue;
            char *at_q = vw_before(w, q); w->before = at_q; w->held_q = -1;
            bool hit = vw_rival(w, q, arg, own, inside, &ev[e]), held = hit && ref && !vw_rival(w, q, arg, own, false, &ev[e]);
            for (int z = q; z < w->n && held; z++) at_q[z] = 0;                // stored on the way here, or a turn before?
            bool turn = held && !vw_rival(w, q, arg, own, inside, &ev[e]);
            w->before = NULL; free(at_q);
            if (!hit) continue;
            for (int z = 0; z < B->nfinds; z++) if (B->finds[z].line == i->line && B->finds[z].col == i->col) return;
            const IrType *et = ev[e].via->type; if (et->kind == IRT_PTR && et->elem && et->elem->kind == IRT_ARRAY) et = et->elem;
            int n = B->nfinds; bor_add(B, i->line, i->col, at->kind == IRT_PTR && et->kind == IRT_PTR ? 4 : 87);
            if (held && B->nfinds > n) vw_say_held(w, &B->finds[n], arg, ev[e].via, turn);
            return;
        }
    }
}

// The arguments a call writes. The footprint (footprint.h) takes what is handed to a function value as written; here such a
// call writes what the functions it can reach write, and what its type lets C write. In all else the two are the same sum,
// a least fixpoint over the module, and in a module that never calls through a value they are one.
static bool vw_not_done(IrFunc *g) { (void)g; return false; }
static IrFunc *vw_writes_mod; static bool vw_writes_apart;
static void vw_solve_writes(IrFunc *mod) {
    IrFunc *want = NULL; vw_writes_mod = mod; vw_writes_apart = false;
    for (IrFunc *f = mod; f; f = f->next) {
        if (!f->is_extern && !want) want = f;
        for (IrBlock *b = f->blocks; b; b = b->next) for (IrInstr *i = b->instrs; i; i = i->next) if (i->op == IR_CALL && bor_call_type(i)) vw_writes_apart = true;
    }
    IreffSys S; bool ok = true;
    if (!vw_writes_apart) return;
    if (!ireff_sys_init(&S, mod, want, vw_not_done)) { vw_writes_apart = false; return; }
    for (int k = 0; k < S.n && ok; k++) {
        IrFunc *f = S.fs[k]; int nvar; IrInstr **def = ireff_defs(f, &nvar); IrWriteFootprint w = 0;
        ireff_memo = calloc((size_t)nvar, sizeof *ireff_memo); ireff_mstate = calloc((size_t)nvar, 1);
        ok = def && ireff_memo && ireff_mstate;
        for (IrBlock *b = f->blocks; b && ok; b = b->next)
            for (IrInstr *i = b->instrs; i && ok; i = i->next) {
                if (i->op == IR_STORE && i->n_operands >= 1) w |= ireff_write_roots(f, def, nvar, i->operands[0], 0);
                else if (i->op == IR_OPAQUE && i->aux.opaque.writes) w = ~(IrWriteFootprint)0;
                if (i->op != IR_CALL) continue;
                IrFunc *sig = i->aux.callee ? NULL : bor_call_target(mod, i);
                bool typed = sig && !bor_reaches(mod, i)->exact;
                for (int o = 0; o < i->n_operands; o++) {
                    IrWriteFootprint r = ireff_write_roots(f, def, nvar, i->operands[o], 0); int a = o - vw_arg0(i); IrFunc *g;
                    if (!r || (sig && a < 0)) continue;
                    if (a < 0 || a >= 64 || (!sig && !i->aux.callee) || (typed && ((ir_param_writes(sig, mod) >> o) & 1u))) { w |= r; continue; }
                    int t = 0;
                    for (; (g = vw_reached(mod, i, t)); t++) if (g->is_extern) w |= r; else if (!ireff_sys_edge(&S, k, g, a, r)) ok = false;
                    if (!t && !sig) w |= r;                    // a name the module does not have
                }
            }
        free(ireff_memo); free(ireff_mstate); ireff_memo = NULL; ireff_mstate = NULL; free(def);
        S.base[k] = w;
    }
    for (int k = 0; k < S.n; k++) S.fs[k]->param_writes_reached = ok ? S.base[k] : ~(IrWriteFootprint)0;
    for (bool ch = ok; ch; ) {
        ch = false;
        for (int k = 0; k < S.n; k++)
            for (int q = 0; q < S.ne[k]; q++) {
                IreffEdge *e = &S.e[k][q]; IrWriteFootprint *w = &S.fs[k]->param_writes_reached;
                if (((e->callee->param_writes_reached >> e->arg) & 1u) && (e->roots & ~*w)) { *w |= e->roots; ch = true; }
            }
    }
    ireff_sys_free(&S);
}
static IrWriteFootprint vw_writes_of(IrFunc *mod, IrFunc *g) {
    if (vw_writes_mod != mod) vw_solve_writes(mod);
    return ir_param_writes(g, mod) & (vw_writes_apart && !g->is_extern ? g->param_writes_reached : ~(IrWriteFootprint)0);
}
static IrWriteFootprint vw_param_writes(IrFunc *f, IrFunc *mod) { return vw_writes_of(mod, f); }     // as ir_param_writes is asked
static IrWriteFootprint vw_writes(IrFunc *mod, const IrInstr *c, IrFunc *sig) {     // sig: bor_call_target's answer for c
    if (!sig) return ~(IrWriteFootprint)0;
    if (c->aux.callee) return vw_writes_of(mod, sig);
    const BorReach *r = bor_reaches(mod, c);
    IrWriteFootprint w = r->exact ? 0 : ir_param_writes(sig, mod);                // C's, by the type
    for (int t = 0; t < r->n; t++) w |= vw_writes_of(mod, r->fn[t]) << 1;         // operand 0 is the value itself
    return w;
}

// ★ THE FRAME IS ONE MORE OWNER THAT ENDS. bor_escape_pass (E010) follows a reference itself: returned, stored in a place of the
// caller's, or left there by a callee. It does not ask what lies behind an owned pointer that leaves: `return mkn(a[0..4])`, a of
// this frame, mkn putting the slice in a node. Does m hold a slice of what ends with this frame?
static bool vw_of_frame(Vw *w, const VwMems *m) {
    for (int k = 0; k < m->n; k++) {
        IrInstr *d = m->m[k].kind == VW_SELF && m->m[k].at.base_kind == IRPB_LOCAL && m->m[k].at.base_id >= 0 && m->m[k].at.base_id < w->nvar ? w->def[m->m[k].at.base_id] : NULL;
        if (d && !(d->op == IR_ALLOCA && d->data)) return true;
    }
    return m->top;
}
static bool vw_in_param(const VwMems *to) { for (int k = 0; k < to->n; k++) if (to->m[k].at.base_kind == IRPB_PARAM) return true; return false; }
static void vw_leaves(Borrow *B, isize line, isize col) {
    for (int k = 0; k < B->nfinds; k++) if (B->finds[k].line == line && B->finds[k].code == 10) return;
    bor_add(B, line, col, 10);
}
// ★ WHAT A PAYLOAD IS HANDED ON INTO. `q = same(p)`, `x = Pair(p, 1)`, `l.last = p`: q, x and l.last reach what p reaches. A call's result, by what the
// callee gives back (bor_summary; C, or a function that is not known, anything that can hold a pointer); a local it is stored in, and what is
// read from there; what is built of it. Not what `unsafe` reads THROUGH it: that is the block's to know.
// ★ A LOAD IS NOT A POINTER FOLLOWED. `case e { A(y): w = same(y[0].p)`, y an array of owners: y is an address, y[0].p a step from it, and what is read
// there is the pointer that e owns. safe: an address that safe code reads through (an array, a slice, a reference, and each step from one);
// what owns something there is the payload's. Through a pointer, `p.next`, only `unsafe` reads.
typedef struct { VwCarrier c; int q; bool safe; } VwGiven;
static bool vw_safe_address(const IrType *t) { return t && (t->kind == IRT_ARRAY || t->kind == IRT_SLICE || (t->kind == IRT_PTR && !t->is_raw && !t->linear)); }
static bool vw_step_op(IrOp o) {
    return o == IR_ELEM_PTR || o == IR_FIELD_PTR || o == IR_SLICE_DATA || o == IR_MAKE_SLICE || o == IR_SUBSLICE || o == IR_CAST || o == IR_ADD || o == IR_SUB || o == IR_PHI;
}
static void vw_give(Vw *w, VwGiven **g, int *n, int *cap, int q, IrValue *ssa, const IrPlace *at) {
    for (int k = 0; k < *n; k++) {
        const VwCarrier *c = &(*g)[k].c;
        if (ssa ? c->ssa == ssa : (*g)[k].q == q && !c->ssa && c->slot.at.base_id == at->base_id) return;
    }
    if (*n == *cap) *g = vw_grow(*g, sizeof **g * (size_t)(*cap = *cap ? 2 * *cap : 16));
    VwGiven *x = &(*g)[(*n)++]; memset(x, 0, sizeof *x); x->q = q; x->c.ssa = ssa; x->c.addr = x->c.pay = true;
    if (!at) return;
    x->c.slot = vw_of(VW_SELF, at); x->c.exit_use = at->base_kind != IRPB_LOCAL;          // the caller's place: it reads it at the return
    (void)w;
}
// ★ WHAT OWNS SOMETHING AND IS GIVEN WITHOUT `mov` IS LENT, WHATEVER THE C DOES WITH IT (hole 132). `see(s, renew(var s))`, s a sum: see is
// given a copy of s, with the pointer that s owns, and renew frees what it points to before see runs. A struct was refused, since it
// goes by its address, and the loan of an argument was stated for addresses. So the question is not how it is given. A load of what owns
// something either takes it out, and then someone receives it (vw_received), or it looks at what stays, and is an address into it.
static bool vw_only_looks(const Vw *w, const IrInstr *i, const char *got) {
    return i->op == IR_LOAD && i->result && i->result->id >= 0 && i->result->id < w->nvar && lin_has_release_obligation(i->result->type, 0) && !got[i->result->id];
}
// The same value under another type: `mov *T | none` where a `*T | none` is asked for. And a slice given where a pointer is asked, `ext(v, close(mov a[0]))`
// with v a slice of a: what C is given is the address in it (IR_SLICE_DATA), and that looks at what v views, until the call that
// takes it is over (hole 133). step: from an address to one inside. Kept in a variable a pointer lends nothing (LANGUAGE 4.4).
static void vw_check_look(Borrow *B, Vw *w, int q, bool step, const VwMems *src, const VwEvent *ev, int nev) {
    VwGiven *g = NULL; int n = 0, cap = 0; vw_give(w, &g, &n, &cap, q, w->ins[q].i->result, NULL);
    for (int j = 0; j < n; j++) {
        for (int k = 0; k < w->n; k++) {
            IrInstr *i = w->ins[k].i;
            bool in = step && (i->op == IR_ELEM_PTR || i->op == IR_FIELD_PTR || i->op == IR_ADD || i->op == IR_SUB);
            if (i->result && (in || i->op == IR_CAST || i->op == IR_SUM_NEW || i->op == IR_PHI) && vw_uses(w, k, &g[j].c)) vw_give(w, &g, &n, &cap, k, i->result, NULL);
        }
        VwCarrier c = g[j].c; c.look = true; if (step) c.addr = c.pay = false;
        vw_check_creation(B, w, g[j].q, &c, src, ev, nev);
    }
    free(g);
}
static void vw_check_payload(Borrow *B, Vw *w, int q, IrValue *v, const VwMems *src, const VwEvent *ev, int nev) {
    VwGiven *g = NULL; int n = 0, cap = 0; vw_give(w, &g, &n, &cap, q, v, NULL); g[0].safe = vw_safe_address(v->type);
    for (int j = 0; j < n; j++) {
        VwCarrier c = g[j].c;
        for (int k = 0; k < w->n; k++) {
            IrInstr *i = w->ins[k].i;
            if (!vw_uses(w, k, &c)) continue;
            const IrType *rt = i->result ? i->result->type : NULL;
            if (i->op == IR_LOAD && c.ssa && !(g[j].safe && rt && (rt->kind == IRT_ARRAY || lin_has_release_obligation(rt, 0)))) continue;
            if (i->op == IR_STORE) { IrPlace p = ir_place_of(w->def, w->nvar, i->operands[0]); if (i->operands[1] && vw_points(i->operands[1]->type)) vw_give(w, &g, &n, &cap, k, NULL, &p); continue; }
            uint64_t ret = ~(uint64_t)0, keep = 0; IrFunc *f = i->op == IR_CALL && i->aux.callee ? bor_find_func(w->mod, i->aux.callee) : NULL;
            if (f) bor_summary(f, w->mod, &ret, &keep);
            bool back = i->op != IR_CALL;
            for (int o = 0; i->op == IR_CALL && o < i->n_operands; o++) {
                VwCarrier one = c; IrInstr probe = *i; IrValue *op = i->operands[o]; probe.operands = &op; probe.n_operands = 1;
                if (one.ssa ? op != one.ssa : !vw_uses_place(w, &probe, &one.slot.at)) continue;
                back |= o >= 64 || ((ret >> o) & 1u);
                for (int d = 0; d < i->n_operands && (o >= 64 || ((keep >> o) & 1u)); d++) {        // left in another argument
                    const IrType *t = i->operands[d] ? i->operands[d]->type : NULL;
                    if (d == o || !t || !((t->kind == IRT_PTR && t->ptr_mut) || t->kind == IRT_ARRAY) || !vw_points(t->elem)) continue;
                    IrPlace p = ir_place_of(w->def, w->nvar, i->operands[d]); vw_give(w, &g, &n, &cap, k, NULL, &p);
                }
            }
            if (!back || !rt || !vw_points(rt)) continue;
            vw_give(w, &g, &n, &cap, k, i->result, NULL);
            bool safe = vw_safe_address(rt) || (c.ssa && g[j].safe && vw_step_op(i->op));
            for (int z = 0; z < n; z++) if (g[z].c.ssa == i->result && safe && !g[z].safe) { g[z].safe = true; if (z < j) j = z - 1, k = w->n; break; }   // read again from there
        }
    }
    for (int j = 0; j < n; j++) vw_check_creation(B, w, g[j].q, &g[j].c, src, ev, nev);
    free(g);
}
// ★ `case &a[0]`, AND THE WHOLE ARRAY LENT (hole 130). Until its end the place is lent, and a call in an arm may not change it. bor_check_scoped asks
// that of the parameter's TYPE, where a pointer says that it is written through; an array and a slice say nothing, and `cha(var a)`
// passed. The answer is the one a kept slice gets: what the call is lent (VW_LEND), and whether that and the place are one memory.
// Not known what it is lent: any memory that its type can reach.
static void vw_check_lent(Borrow *B, Vw *w, const VwEvent *ev, int nev) {
    for (int q = 0; q < w->n; q++) {
        IrInstr *i = w->ins[q].i;
        if (i->op != IR_BORROW || i->n_operands < 1 || i->until || !i->operands[0]) continue;    // until: an argument's loan
        VwMems at = {0}; vw_ask_mem(w, i->operands[0], &at);
        const IrType *t = i->operands[0]->type; if (t && t->kind == IRT_PTR) t = t->elem;
        VwCarrier c; memset(&c, 0, sizeof c); c.until = i->operands[0];
        for (int k = 0; k < nev; k++) {
            const VwEvent *e = &ev[k]; IrInstr *o = w->ins[e->q].i; bool hit = false, said = false;
            if (e->act != VW_LEND) continue;
            if (at.top || e->m.top) hit = vw_may_view(e->via->type, t);
            for (int x = 0; x < at.n && !hit; x++) for (int y = 0; y < e->m.n && !hit; y++) {
                const VwMem *a = &at.m[x], *b = &e->m.m[y];
                hit = a->kind == b->kind && vw_at_meets(a, b) && (a->kind != VW_VIEW || a->loose || b->loose || ir_place_overlaps(&a->in, &b->in));
            }
            for (int z = 0; z < B->nfinds; z++) said |= B->finds[z].line == o->line && B->finds[z].col == o->col;
            if (hit && !said && vw_walk(w, q, e->q, &c, q)) bor_add(B, o->line, o->col, 4);
        }
        vw_free(&at);
    }
}
static void bor_check_views(Borrow *B, IrFunc *mod, IrFunc *f) {
    vw_module(mod);
    Vw w; vw_open(&w, f, mod);
    VwEvent *ev = NULL; int nev = 0, cev = 0; char *got = vw_received(&w);
#define VW_EV(Q, A) (nev == cev ? (void)(cev = cev ? 2 * cev : 16, ev = vw_grow(ev, sizeof *ev * (size_t)cev)) : (void)0, \
                     memset(&ev[nev], 0, sizeof *ev), ev[nev].q = (Q), ev[nev].act = (A), &ev[nev++])
    for (int q = 0; q < w.n; q++) {
        IrInstr *i = w.ins[q].i;
        if (i->op == IR_LOAD && i->result && (vw_holds(i->result->type) || (vw_address(i->result->type) && i->result->type->borrowed))) vw_ask_mem(&w, i->operands[0], &w.ins[q].rd);
        for (int k = 0; k < i->n_operands; k++) if (ir_takes_array(i, k) && vw_holds(i->operands[k]->type->elem)) vw_ask_mem(&w, i->operands[k], &w.ins[q].rd);
        if (vw_bare_move(&w, i, got)) { VwEvent *e = VW_EV(q, VW_MOVE); e->bare = true; vw_ask_mem(&w, i->operands[0], &e->m); }
        for (int k = 0; k < i->n_operands; k++) {
            VwMems own = {0}; if (vw_receives(mod, i, k)) vw_owner(&w, i->operands[k], i, &own);
            if (own.n || own.top) { VwEvent *e = VW_EV(q, VW_MOVE); e->taken = true; e->via = i->operands[k]; e->m = own; }
        }
        if (i->op == IR_STORE && i->n_operands >= 1) {
            VwEvent *e = VW_EV(q, VW_WRITE); e->via = i->operands[0]; vw_ask_mem(&w, i->operands[0], &e->m);
        } else if (i->op == IR_CONSUME && i->n_operands >= 1) {
            VwEvent *e = VW_EV(q, VW_MOVE); vw_ask_mem(&w, i->operands[0], &e->m);
        } else if (i->op == IR_SUM_PAYLOAD && i->result && i->result->type && i->result->type->kind == IRT_ARRAY) {
            VwEvent *e = VW_EV(q, VW_AGAIN); IrPlace p = vw_root(IRPB_LOCAL, i->result->id); VwMem m = vw_of(VW_SELF, &p); vw_add(&e->m, &m);
        } else if (i->op == IR_CALL) {
            IrFunc *g = bor_call_target(mod, i);               // through a function value: its type's signature
            IrWriteFootprint wr = vw_writes(mod, i, g);
            IrParam *p = g ? g->params : NULL; int ev0 = nev;
            for (int k = 0; k < i->n_operands; k++, p = p ? p->next : NULL) {
                IrValue *arg = i->operands[k];
                const IrType *pt = p ? (p->value ? p->value->type : NULL) : g || k < vw_arg0(i) ? NULL : arg ? arg->type : NULL;
                if (arg && arg->type && vw_nested(vw_ptrish(arg->type) ? arg->type->elem : arg->type)) {     // through the slices in it too
                    VwMems h = {0}; vw_ask_reach(&w, arg, &h); vw_put(&w.ins[q].rd, &h);
                }
                if (!arg || !pt || !vw_ptrish(arg->type)) continue;
                const IrType *el = arg->type->elem;
                if (vw_holds(el) || (el && (el->kind == IRT_STRUCT || el->kind == IRT_SUM))) vw_ask_mem(&w, arg, &w.ins[q].rd);
                if (pt->kind == IRT_PTR && (pt->is_raw || pt->linear)) continue;       // lends nothing
                // A struct lent as `var` comes as a pointer, an array or a slice as itself, with the mark of its mode. Its callee may
                // free what a pointer in an element reaches and write nothing: `func fa(var o RP[2]) { free(o[1].p) }`.
                bool strong = (pt->kind == IRT_PTR && pt->ptr_mut) || (pt->kind != IRT_PTR && p && p->is_var && vw_points(el)), written = (k >= 64 || ((wr >> k) & 1u)) && (strong || pt->kind != IRT_PTR);
                if (!strong && !written) continue;
                VwEvent *e = VW_EV(q, VW_LEND); e->strong = strong; e->written = written; e->via = arg; vw_ask_mem(&w, arg, &e->m);
            }
            vw_check_rivals(B, &w, q, ev, ev0, nev);
        }
    }
    for (int q = 0; q < w.n; q++) {                            // every creation: `link(var h)` too, h a parameter
        IrInstr *i = w.ins[q].i;
        if (i->result && vw_holds(i->result->type) && i->op != IR_ALLOCA) {
            VwCarrier c; memset(&c, 0, sizeof c); c.ssa = i->result;
            VwMems s = {0}; vw_ask_held(&w, i->result, &s);
            vw_check_creation(B, &w, q, &c, &s, ev, nev); vw_free(&s);
        }
        if (vw_only_looks(&w, i, got)) { VwMems s = {0}; vw_ask_behind(&w, i->result, &s); vw_check_look(B, &w, q, false, &s, ev, nev); vw_free(&s); }
        if (i->op == IR_SLICE_DATA && i->n_operands && i->operands[0] && vw_holds(i->operands[0]->type)) { VwMems s = {0}; vw_ask_held(&w, i->operands[0], &s); vw_check_look(B, &w, q, true, &s, ev, nev); vw_free(&s); }
        if (vw_left_there(&w, i)) { VwMems s = {0}; vw_ask_behind(&w, i->result, &s); vw_check_payload(B, &w, q, i->result, &s, ev, nev); vw_free(&s); }
        bool kept = i->op == IR_STORE && i->n_operands >= 2 && i->operands[1] && vw_address(i->operands[1]->type) && i->operands[1]->type->kind == IRT_PTR;
        if (vw_makes_address(i) || kept) {       // an address into a buffer (ea1)
            VwMems s = {0}, b = {0}; vw_ask_mem(&w, kept ? i->operands[1] : i->result, &s);
            for (int j = 0; j < s.n; j++) if (s.m[j].kind == VW_PTR) vw_add(&b, &s.m[j]);
            if (b.n && !kept) {
                VwCarrier c; memset(&c, 0, sizeof c); c.ssa = i->result; c.addr = true;
                vw_check_creation(B, &w, q, &c, &b, ev, nev);
            }
            const VwMems *to = b.n && kept ? vw_target(&w, q) : NULL;
            for (int j = 0; to && j < to->n; j++) {
                VwCarrier c; memset(&c, 0, sizeof c); c.slot = to->m[j]; c.addr = true;
                if (c.slot.kind == VW_SELF) vw_check_creation(B, &w, q, &c, &b, ev, nev);
            }
            vw_free(&s); vw_free(&b);
        }
        if (i->op == IR_STORE && i->n_operands >= 2 && i->operands[1] && vw_holds(i->operands[1]->type)) {
            VwMems s = {0}; vw_ask_held(&w, i->operands[1], &s);
            const VwMems *to = vw_target(&w, q);
            if (to->top || vw_in_param(to)) { if (vw_of_frame(&w, &s)) vw_leaves(B, i->line, i->col); }
            for (int j = 0; (s.n || s.top) && j < to->n; j++) {
                VwCarrier c; memset(&c, 0, sizeof c); c.slot = to->m[j]; vw_whole(&w, &c.slot.at); c.exit_use = to->m[j].at.base_kind == IRPB_PARAM;
                vw_check_creation(B, &w, q, &c, &s, ev, nev);
            }
            if (to->top) { VwCarrier c; memset(&c, 0, sizeof c); c.lost = c.exit_use = true; c.slot.at.base_id = -1; vw_check_creation(B, &w, q, &c, &s, ev, nev); }
            vw_free(&s);
        }
        if (i->op == IR_CALL) {
            for (VwKept z = {0}; vw_kept(mod, i, &z); ) {
                VwMems dst = {0}, s = {0}; vw_ask_mem(&w, i->operands[z.d], &dst);
                vw_apply(&w, i, z.k, z.bits, NULL, &s);
                if ((dst.top || vw_in_param(&dst)) && vw_of_frame(&w, &s)) vw_leaves(B, i->line, i->col);
                for (int j = 0; j < dst.n; j++) {
                    VwCarrier c; memset(&c, 0, sizeof c); c.slot = dst.m[j]; vw_whole(&w, &c.slot.at); c.exit_use = dst.m[j].at.base_kind == IRPB_PARAM;
                    vw_check_creation(B, &w, q, &c, &s, ev, nev);
                }
                if (dst.top) { VwCarrier c; memset(&c, 0, sizeof c); c.lost = c.exit_use = true; c.slot.at.base_id = -1; vw_check_creation(B, &w, q, &c, &s, ev, nev); }
                vw_free(&dst); vw_free(&s);
            }
        }
    }
#undef VW_EV
    vw_check_lent(B, &w, ev, nev);                             // after the payloads, which say more
    for (int k = 0; k < nev; k++) vw_free(&ev[k].m);
    for (IrBlock *b = f->blocks; b; b = b->next) {
        IrValue *v = b->term.kind == IR_TERM_RET ? b->term.cond : NULL; if (!v || !vw_holds(v->type)) continue;
        VwMems s = {0}; vw_ask_held(&w, v, &s);
        if (vw_of_frame(&w, &s)) vw_leaves(B, b->term.line ? b->term.line : v->line, b->term.line ? b->term.col : v->col);
        vw_free(&s);
    }
    free(ev); free(got); vw_close(&w);
}
#endif // LAIN_VIEW_H
