// src/analysis/borrow.h — Phase 3.1: borrow / region checking as a sovereign IR pass.
//
// The high-value core is the DANGLING REFERENCE: a function must not return a pointer or
// slice whose provenance roots in one of ITS OWN local allocations — that storage dies at
// the return, so the caller would hold a dangling reference (a use-after-return / stack
// use-after-free). This is exactly what the old engine's E-borrow / region check catches.
//
// Method: escape analysis (bor_check_escapes). Every value that can flow into a returned
// reference, a store into storage the caller owns, or an argument a callee keeps is followed
// back; if any roots in a local IR_ALLOCA the reference escapes → flag. A param is a POINTER
// value (a borrow of the caller's storage), not an alloca, so returning it is fine.
//
// Sovereign: reads only ir.h. (NLL region lifetimes and two-phase borrows are follow-ups;
// this cut is the escaping-local-reference core — the memory-safety heart.)
#ifndef LAIN_BORROW_H
#define LAIN_BORROW_H

#include "../ir/ir.h"
#include "../ir/place.h"
#include "vra.h"          // phase D: numeric index disjointness
#include "effects.h"      // C5: the per-parameter write footprint
#include <stdlib.h>
#include <string.h>

// code: 10 = dangling return (E010) ; 4 = conflicting co-argument borrows (E004-class)
// view: 0, or 1 + what changed memory a slice still views (view.h): 1 a write, 2 a `var` loan, 3 a move,
// 4 a temporary made again, 5 a call given both the holder and what it views (`field`: the holder's only slice, `loop`:
// it was left there a turn before), 6 an argument before this one (bor_check_earlier). `owner` and `holder` are the two names, where the program
// gave them; `holds`: the holder is not the slice but a value that has it inside; `self`: it is the owner.
typedef struct { isize line, col; int code; int view; bool holds, owns, self, addr, pay, loop; IrName *owner, *holder, *field; } BorrowFinding;
typedef struct { IrFunc *f; IrInstr **def; int nvar; BorrowFinding *finds; int nfinds, cap; } Borrow;

static void bor_add(Borrow *B, isize line, isize col, int code) {
    // A deferred statement is replayed at every exit: one write through a reference is one E009.
    if (code == 9)
        for (int k = 0; k < B->nfinds; k++)
            if (B->finds[k].code == 9 && B->finds[k].line == line && B->finds[k].col == col) return;
    if (B->nfinds==B->cap){ B->cap=B->cap?B->cap*2:4; B->finds=realloc(B->finds,B->cap*sizeof*B->finds); }
    B->finds[B->nfinds++] = (BorrowFinding){ .line = line, .col = col, .code = code };
}
// ★ A CALL THROUGH A FUNCTION VALUE HAS A SIGNATURE (fm1): its type's. The checks below ask a callee which
// arguments it borrows, moves and writes, and looked it up by NAME: with none they returned, so
// `h = f; h(var x, var x)` was accepted (6 at -O0, 5 at -O2) where `f(var x, var x)` is E004. This is that
// signature as a function: parameter 0 stands for the function value (operand 0) and lends nothing, and
// `var` and `mov` parameters are written, for there is no body to say they are not.
typedef struct { const IrType *ft; IrFunc *fn; } BorSig;
static BorSig *bor_sigs; static int bor_nsigs, bor_csigs; static IrFunc *bor_sigs_mod;
static IrFunc *bor_find_func(IrFunc *mod, const IrName *n);
static const IrType *bor_call_type(const IrInstr *call) {
    const IrType *ft = !call->aux.callee && call->n_operands >= 1 && call->operands[0] ? call->operands[0]->type : NULL;
    if (ft && ft->kind == IRT_PTR && ft->elem) ft = ft->elem;
    return ft && ft->kind == IRT_FUNC ? ft : NULL;
}
static IrFunc *bor_call_target(IrFunc *mod, const IrInstr *call) {
    if (call->aux.callee) return bor_find_func(mod, call->aux.callee);
    const IrType *ft = bor_call_type(call);
    if (!ft) return NULL;
    if (bor_sigs_mod != mod) {                                // types are the module's
        for (int i = 0; i < bor_nsigs; i++) free(bor_sigs[i].fn);
        bor_nsigs = 0; bor_sigs_mod = mod;
    }
    for (int i = 0; i < bor_nsigs; i++) if (bor_sigs[i].ft == ft) return bor_sigs[i].fn;
    if (bor_nsigs == bor_csigs) {
        bor_csigs = bor_csigs ? 2 * bor_csigs : 16;
        bor_sigs = realloc(bor_sigs, sizeof *bor_sigs * (size_t)bor_csigs);
        if (!bor_sigs) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
    }
    int n = ft->n_fields;
    IrFunc *g = calloc(1, sizeof *g + (size_t)(n + 1) * (sizeof(IrParam) + sizeof(IrValue)));
    if (!g) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
    IrParam *p = (IrParam *)(g + 1); IrValue *v = (IrValue *)(p + n + 1);
    for (int k = 0; k <= n; k++) {
        p[k].next = k < n ? &p[k + 1] : NULL; v[k].id = -1;
        if (!k) continue;
        IrParamMode m = ir_fn_param_mode(ft, k - 1);
        p[k].value = &v[k]; v[k].type = ft->fields[k - 1]; v[k].owns = m == IR_PMODE_MOV; p[k].is_var = m == IR_PMODE_VAR;
        if (k < 64 && m != IR_PMODE_SHARED) g->param_writes |= (IrWriteFootprint)1 << k;
    }
    g->params = p; g->ret_type = ft->elem; g->param_writes_done = true;
    bor_sigs[bor_nsigs++] = (BorSig){ ft, g };
    return g;
}
// ★ THE FUNCTIONS A CALL THROUGH A VALUE CAN REACH (fv1). A function value is made of a function's name and of nothing
// else. Where this function shows the names (`h = put; h(var o, s)`, or one of two in a branch), it is those (exact).
// Else it is any whose address the module takes and that has the type's parameters, in number, mode and type (E122); types
// that may be one count as one. Such a value may also come from C, and C is believed by its types, as an extern called by
// name is. Every call through a value is looked at once per module.
typedef struct { const IrInstr *call; IrFunc **fn; int n; bool exact; } BorReach;
static BorReach *bor_reach; static size_t bor_creach; static int bor_nreach; static IrFunc *bor_reach_mod;   // open addressing, by call
typedef struct { IrFunc *f; const IrType *ft; } BorTaken;       // a function, and the type its address is taken with
static bool bor_may_be(const IrType *a, const IrType *b, int d) {
    if (!a || !b || d > 8) return true;
    if (a->kind != b->kind) return false;
    if (a->kind == IRT_INT) return a->bits == b->bits;
    if ((a->kind == IRT_STRUCT || a->kind == IRT_SUM) && a->sname && b->sname)
        return a->sname->length == b->sname->length && !memcmp(a->sname->name, b->sname->name, (size_t)a->sname->length);
    return bor_may_be(a->elem, b->elem, d + 1);
}
static void *bor_grow(void *p, size_t n) {
    p = realloc(p, n); if (!p) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
    return p;
}
static void bor_reach_add(BorReach *r, IrFunc *g) {
    for (int k = 0; k < r->n; k++) if (r->fn[k] == g) return;
    if (!(r->n & (r->n - 1))) r->fn = bor_grow(r->fn, sizeof *r->fn * (size_t)(r->n ? 2 * r->n : 1));
    r->fn[r->n++] = g;
}
// Is `v` made of functions' names, all to be seen here? A slot counts when it is only stored to and loaded. Past the
// work the question may take, the answer is no: then the call reaches every function of its type.
static int bor_names_work;
static bool bor_names(IrFunc *mod, IrFunc *f, IrInstr **def, IrValue *v, BorReach *r, int depth) {
    IrInstr *d = v && v->id >= 0 && v->id < f->next_value_id ? def[v->id] : NULL;
    if (!d || depth > 4 || --bor_names_work < 0) return false;
    if (d->op == IR_FUNC_REF) { bor_reach_add(r, bor_find_func(mod, d->aux.callee)); return true; }
    if (d->op == IR_PHI) {
        for (IrPhiArg *a = d->phi_args; a; a = a->next) if (!bor_names(mod, f, def, a->value, r, depth + 1)) return false;
        return d->phi_args != NULL;
    }
    IrInstr *s = d->op == IR_LOAD && d->n_operands && d->operands[0] && d->operands[0]->id >= 0 && d->operands[0]->id < f->next_value_id ? def[d->operands[0]->id] : NULL;
    if (!s || s->op != IR_ALLOCA) return false;
    bool any = false;
    for (IrBlock *b = f->blocks; b; b = b->next) {
        for (IrInstr *i = b->phis; i; i = i->next) for (IrPhiArg *a = i->phi_args; a; a = a->next) if (a->value == s->result) return false;
        for (IrInstr *i = b->instrs; i; i = i->next)
            for (int o = 0; o < i->n_operands; o++) {
                if (i->operands[o] != s->result || i->op == IR_LOAD) continue;
                if (i->op != IR_STORE || o || i->n_operands < 2 || !bor_names(mod, f, def, i->operands[1], r, depth + 1)) return false;
                any = true;
            }
        if (b->term.cond == s->result) return false;
    }
    return any;
}
static BorReach *bor_reach_at(const IrInstr *call) {
    size_t h = ((uintptr_t)call >> 4) * 11400714819323198485u;
    for (h &= bor_creach - 1; bor_reach[h].call && bor_reach[h].call != call; h = (h + 1) & (bor_creach - 1)) {}
    return &bor_reach[h];
}
static void bor_reach_module(IrFunc *mod) {
    for (size_t i = 0; i < bor_creach; i++) free(bor_reach[i].fn);
    BorTaken *tk = NULL; int nt = 0; bor_nreach = 0;
    for (IrFunc *f = mod; f; f = f->next)
        for (IrBlock *b = f->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next) {
                if (i->op == IR_CALL && bor_call_type(i)) bor_nreach++;
                if (i->op != IR_FUNC_REF) continue;
                IrFunc *g = i->aux.callee ? bor_find_func(mod, i->aux.callee) : NULL;
                const IrType *t = i->result ? i->result->type : NULL;
                if (t && t->kind == IRT_PTR && t->elem) t = t->elem;
                if (!g) { fprintf(stderr, "internal error: the address of a function the module does not have\n"); exit(70); }
                if (!(nt & (nt - 1))) tk = bor_grow(tk, sizeof *tk * (size_t)(nt ? 2 * nt : 1));
                tk[nt++] = (BorTaken){ g, t };
            }
    for (bor_creach = 8; bor_creach < 2 * (size_t)bor_nreach + 1; bor_creach *= 2) {}
    bor_reach = bor_grow(bor_reach, sizeof *bor_reach * bor_creach); memset(bor_reach, 0, sizeof *bor_reach * bor_creach);
    for (IrFunc *f = mod; f && bor_nreach; f = f->next) {
        IrInstr **def = bor_grow(NULL, sizeof *def * (size_t)(f->next_value_id > 0 ? f->next_value_id : 1)); memset(def, 0, sizeof *def * (size_t)(f->next_value_id > 0 ? f->next_value_id : 1));
        for (IrBlock *b = f->blocks; b; b = b->next) {
            for (IrInstr *i = b->phis; i; i = i->next) if (i->result) def[i->result->id] = i;
            for (IrInstr *i = b->instrs; i; i = i->next) if (i->result) def[i->result->id] = i;
        }
        for (IrBlock *b = f->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next) {
                const IrType *ft = i->op == IR_CALL ? bor_call_type(i) : NULL;
                if (!ft) continue;
                BorReach r = { i, NULL, 0, false };
                bor_names_work = 256;
                r.exact = bor_names(mod, f, def, i->operands[0], &r, 0);
                if (!r.exact) r.n = 0;
                for (int t = 0; t < nt && !r.exact; t++) {
                    const IrType *g = tk[t].ft; bool typed = g && g->kind == IRT_FUNC, fits = !typed || g->n_fields == ft->n_fields;
                    for (int k = 0; fits && typed && k < ft->n_fields; k++)
                        fits = ir_fn_param_mode(ft, k) == ir_fn_param_mode(g, k) && (!ft->fields || !g->fields || bor_may_be(ft->fields[k], g->fields[k], 0));
                    if (fits) bor_reach_add(&r, tk[t].f);
                }
                *bor_reach_at(i) = r;
            }
        free(def);
    }
    free(tk); bor_reach_mod = mod;
}
static const BorReach *bor_reaches(IrFunc *mod, const IrInstr *call) {
    static const BorReach NONE = { NULL, NULL, 0, false };
    if (!bor_call_type(call)) return &NONE;
    if (bor_reach_mod != mod) bor_reach_module(mod);
    const BorReach *r = bor_reach_at(call);
    if (!r->call) { fprintf(stderr, "internal error: a call through a value that was not looked at\n"); exit(70); }
    return r;
}
static IrFunc *bor_find_func(IrFunc *mod, const IrName *n) {
    if (!n) return NULL;
    for (IrFunc *f=mod; f; f=f->next)
        if (f->name && f->name->length==n->length && memcmp(f->name->name,n->name,(size_t)n->length)==0) return f;
    return NULL;
}

// Does v's provenance root in a LOCAL alloca? (⇒ returning it dangles.) Follows only the
// address-forming ops; a load/call/param/global root stops the walk (conservatively safe).
// The single value ever stored into `slot`, or NULL if it is written zero or many times.
static IrValue *bor_unique_store_value(IrFunc *f, IrValue *slot) {
    if (!f || !slot) return NULL;
    IrValue *found = NULL; int n = 0;
    for (IrBlock *b=f->blocks; b; b=b->next)
        for (IrInstr *i=b->instrs; i; i=i->next)
            if (i->op==IR_STORE && i->n_operands>=2 && i->operands[0]==slot) { found = i->operands[1]; n++; }
    return n==1 ? found : NULL;
}

// The SLOT a place was reached through, when its root is a pointer LOADED from a local slot —
// the shape of every use of a reference binding (`r = 9`, `q.x = 5` after `var q = var p`).
// NULL when the root is anything else.
static IrValue *bor_deref_slot(IrInstr **def, int nvar, const IrPlace *t) {
    if (!t->valid || t->base_kind != IRPB_DEREF || t->base_id < 0 || t->base_id >= nvar) return NULL;
    IrInstr *ld = def[t->base_id];
    if (!ld || ld->op != IR_LOAD || ld->n_operands < 1 || !ld->operands[0]) return NULL;
    IrValue *slot = ld->operands[0];
    if (slot->id < 0 || slot->id >= nvar || !def[slot->id] || def[slot->id]->op != IR_ALLOCA) return NULL;
    return slot;
}

static IrValue *bor_unique_store_value(IrFunc *f, IrValue *slot);   // fwd
// Is an access at place `t` made THROUGH the reference held in `slot` — directly, or through a
// REBORROW of it (`var r2 = var r` stores the pointer loaded from r's slot into r2's)? Such an
// access is the loan being used, not a rival to it: `var r2 = var r; r2 = 6; r = r +% 1` wrote
// through r2 inside r's live region and was refused as a conflict with r itself.
static bool bor_slot_reborrows(IrFunc *f, IrInstr **def, int nvar, IrValue *x, IrValue *slot);
static bool bor_through_carrier(IrFunc *f, IrInstr **def, int nvar, const IrPlace *t, IrValue *slot) {
    if (!slot) return false;
    return bor_slot_reborrows(f, def, nvar, bor_deref_slot(def, nvar, t), slot);
}
// Is the reference binding in slot `x` the carrier `slot`, or a reborrow of it (through a chain), whole
// or of a part (`var t0 = var t.a`)?
static bool bor_slot_reborrows(IrFunc *f, IrInstr **def, int nvar, IrValue *x, IrValue *slot) {
    if (!slot) return false;
    for (int guard = 0; x && guard < 32; guard++) {
        if (x == slot) return true;
        IrValue *held = bor_unique_store_value(f, x);           // what x's binding was given
        if (!held) return false;
        IrPlace h = ir_place_of(def, nvar, held);
        x = bor_deref_slot(def, nvar, &h);                      // ...read from the pointer another slot held
    }
    return false;
}

// ★ A WRITE THROUGH A REFERENCE BINDING HAS A KNOWN TARGET. `r = 7` after `var r = var p.x` stores
// through a pointer LOADED from r's slot, and `ir_place_of` reads any load as a pointer of unknown
// provenance (IRPB_DEREF), which "may alias anything". So with two bindings to DISJOINT fields —
// `var r = var p.x` and `var s = var p.y` — a write through r was reported as conflicting with s's
// loan on p.y, "conflicting borrows of the same value", although the two places cannot overlap.
//
// The binding's slot is written EXACTLY ONCE (its initialiser), so the pointer it holds is the place
// that initialiser named, and a write through it touches that place — extended by whatever field
// path the write adds (`q.x = 5` through `var q = var p` is p.x). Only a UNIQUE store qualifies: a
// slot written twice might point at either referent, and then the conservative DEREF reading
// stands. Sound in the direction that matters — it can only narrow a DEREF to the one place the
// slot provably holds, and only when that place has a named root (a local or a parameter).
static IrPlace bor_provenance(IrFunc *f, IrInstr **def, int nvar, IrValue *v);   // below
static IrPlace bor_place_through_binding(IrFunc *f, IrInstr **def, int nvar, IrValue *ptr) {
    return bor_provenance(f, def, nvar, ptr);
}

// A growable list of places.
typedef struct { IrPlace *p; int n, cap; } BorPlaces;
static void bor_places_add(BorPlaces *l, const IrPlace *p) {
    if (l->n == l->cap) {
        l->cap = l->cap ? 2 * l->cap : 8;
        l->p = realloc(l->p, sizeof *l->p * (size_t)l->cap);
        if (!l->p) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
    }
    l->p[l->n++] = *p;
}
static bool bor_places_overlap(const BorPlaces *l, const IrPlace *p) {
    for (int i = 0; i < l->n; i++) if (ir_place_overlaps(&l->p[i], p)) return true;
    return false;
}

// ── loans at a call site (borrow phase A) ────────────────────────────────────
// Every call argument that names storage creates a LOAN on that place for the duration of
// the call. Two loans on OVERLAPPING places conflict when at least one is mutable — that is
// the conflict rule of borrow_checker_design.md §1.4, specialised to one program point
// (co-arguments), which needs no region inference.
//
// The borrow KIND comes from the callee's parameter type: a `var` param lowers to a pointer
// with ptr_mut. The borrowed PLACE comes from the argument: either an address (a `var x`
// argument) or — for a by-value shared borrow — the place the value was LOADED from, which
// is what keeps `f(data, var data)` visible even though the first argument is a copy.
static IrFunc *bor_loan_mod = NULL;   // module for the write-footprint query (C5)

static bool bor_origins_of(IrFunc *f, IrInstr **def, int nvar, IrValue *v, bool raw, BorPlaces *out);   // below
// The places argument `arg` lends, whatever is called. A by-value read lends the place read; an
// address, the place it names. A POINTER or a SLICE read from a slot is neither: what the callee
// reaches is what it points at, the places the binding was given (bor_origins), and only when those
// are unknown the slot itself (so `g(var t, t)` still meets itself). False: no place is known.
static bool bor_arg_places(Borrow *B, IrValue *arg, BorPlaces *out) {
    out->n = 0;
    if (!arg) return false;
    IrInstr *d = (arg->id>=0 && arg->id<B->nvar) ? B->def[arg->id] : NULL;
    bool read = d && d->op==IR_LOAD && d->n_operands>=1;
    bool ref  = arg->type && ((arg->type->kind==IRT_PTR && !arg->type->is_raw) || arg->type->kind==IRT_SLICE);
    if (bor_origins_of(B->f, B->def, B->nvar, (read && !ref) ? d->operands[0] : arg, false, out)) return true;
    out->n = 0;
    IrPlace pl = ir_place_of(B->def, B->nvar, read ? d->operands[0] : arg);
    if (!pl.valid || pl.base_kind==IRPB_DEREF) return false;
    bor_places_add(out, &pl);
    return true;
}
static bool bor_places_index(const BorPlaces *l) {              // does one of them name an element?
    for (int o=0; o<l->n; o++)
        for (int q=0; q<l->p[o].nproj; q++) if (l->p[o].proj[q].kind==IRPJ_INDEX) return true;
    return false;
}

static IrWriteFootprint vw_writes(IrFunc *mod, const IrInstr *c, IrFunc *sig);   // view.h: what a call writes, by value too
static bool lin_has_release_obligation(const IrType *t, int depth);   // linearity.h
static bool bor_owns(const IrType *t) { return t && (t->kind == IRT_SUM || t->kind == IRT_STRUCT) && lin_has_release_obligation(t, 0); }
static bool bor_arg_loans(Borrow *B, const IrInstr *call, IrFunc *callee, int k, IrValue *arg, BorPlaces *out,
                          bool *is_mut, bool *is_arr, bool *is_mv) {
    out->n = 0;
    if (!arg) return false;
    *is_mut = false;
    IrParam *p = callee ? callee->params : NULL;
    for (int i=0; i<k && p; i++) p = p->next;
    IrType *pt = (p && p->value) ? p->value->type : NULL;
    if (!pt) return false;
    // Only a BORROW creates a loan that is live across the call. A by-value COPY (a scalar
    // parameter) is read during argument evaluation and cannot conflict with anything — this
    // is what makes `ms(var a, a)` and `v.push_n(v.cap)` legal (the two-phase pattern: the
    // mutable borrow is merely RESERVED while the copy is read). An aggregate parameter
    // (ptr / struct / slice) IS a live reference for the call's duration.
    // ★ IRT_ARRAY BELONGS IN THIS LIST, and its absence was a soundness hole. A fixed-array
    // parameter is passed BY REFERENCE and the backend lowers it to `int32_t* restrict` —
    // `annot.h` says so explicitly ("a DECAYED fixed-array reference" returns true from the
    // restrict predicate). This list enumerated three aggregate kinds and omitted the fourth, so
    // an array argument was not a loan at all, the co-argument check never compared two of them,
    // and `addto(var x, x)` was ACCEPTED — emitting `e087_addto(v0, v0)` against a signature whose
    // two parameters are both `restrict`. Passing one pointer to two `restrict` parameters is
    // undefined behaviour whatever the optimiser happens to do with it today.
    //
    // Two lists had to agree about what a reference is and only one of them was maintained. The
    // legacy front end's E087 covered the gap until its seam stood it down, which is why this was
    // reachable at all — [[seam-only-where-engine-opines]]: the seam is legitimate only where the
    // new engine emits the obligation, and here it did not.
    bool is_borrow = (pt->kind==IRT_PTR || pt->kind==IRT_STRUCT || pt->kind==IRT_SLICE
                   || pt->kind==IRT_ARRAY);
    // A MOVE is an access too, and the strongest one: `conflict(res, mov res)` reads res
    // through one parameter while consuming it through another, leaving the first looking at
    // a moved-from value. Folding moves into the borrow framework as an access (design §2)
    // rather than a separate pass is what makes one conflict rule cover it — a consuming
    // parameter invalidates the place, so it conflicts with any overlapping access, exactly
    // as a mutable borrow does. This also makes a `mov` of a SCALAR a tracked access, which
    // a by-value copy is not.
    bool is_move = (p && p->value && p->value->owns);
    // A sum comes by value. If it owns something, that is a copy of the pointer it owns: `swap_in(s, var s)` read what it had
    // released (hole 132). What was given may own where the parameter does not say it: `mov *T | none` for `*T | none`.
    is_borrow |= bor_owns(pt) || bor_owns(arg->type);
    if (!is_borrow && !is_move) return false;
    // C5: mutability comes from the WRITE FOOTPRINT, not from the parameter's type.
    //
    // The type says a parameter MAY be written; the footprint says whether it IS. That
    // matters in BOTH directions and the type alone got both wrong:
    //   • a `var` scalar the callee never writes is not a mutable access — two arguments
    //     naming the same place is only undefined behaviour when one is WRITTEN (C's
    //     `restrict` is violated by a write, not by a reference), so `f(var a[i], var a[i])`
    //     with a callee that writes neither is legal, and was rejected;
    //   • a SLICE or STRUCT parameter never set is_mut at all, because only IRT_PTR carries
    //     `ptr_mut` — so `vadd(n, a, a)` writing `dst[i]` produced NO mutable loan and the
    //     whole-array aliasing case went uncaught. (That gap was invisible until the E087
    //     suppression made these programs reachable by the new pass.)
    //
    // A move always writes. Without a footprint (no module, or an extern) fall back to the
    // type, which is the conservative reading.
    if (is_move) *is_mut = true;
    else if (callee && bor_loan_mod && k < 64) {
        IrWriteFootprint w = vw_writes(bor_loan_mod, call, callee);
        *is_mut = ((w >> k) & 1u) != 0;
    } else if (callee && bor_loan_mod) {
        // Past the footprint's 64 bits nothing says what the callee writes. The type fallback
        // below is the reading that MISSED slice and struct writes (above), so here anything
        // that can carry a write is taken as written: only a `*T` is known read-only.
        *is_mut = !(pt->kind==IRT_PTR && !pt->ptr_mut);
    } else {
        *is_mut = (pt->kind==IRT_PTR && pt->ptr_mut);
    }
    if (!bor_arg_places(B, arg, out)) return false;             // unresolved: no loan tracked
    // An ARRAY or SLICE reaching two parameters is the `restrict` violation the language
    // names E087, not a generic borrow conflict: it is what makes the emitted `restrict`
    // a lie. Reporting it as E004 loses the reason.
    // ...and also when the parameter is a SCALAR but the place is an ELEMENT of one:
    // `mix(var a[i], var a[j])` passes two i32s, yet what reaches the callee twice is the
    // array `a`. The projection says so even when the parameter type does not.
    // A MOVE beside a borrow of the same place is the narrower constraint E008 names,
    // "cannot move X because it is currently borrowed": `conflict(res, mov res)` and
    // `consume_data(var d, mov d)`. Reporting it as a generic conflict loses which of
    // the two arguments is the problem.
    if (is_mv) *is_mv = is_move;
    if (is_arr) {
        bool elem = bor_places_index(out);
        *is_arr = (pt->kind==IRT_SLICE || pt->kind==IRT_ARRAY || elem);
    }
    return true;
}

// The loans of one call, each with the argument that made it: two places of ONE argument are
// alternatives, not rivals.
typedef struct { IrPlace p; bool mut, arr, mv; int arg;
                 bool ro;                                       // ro: an extern has a copy of it
                 int from, over; } BorLoan;                     // over: taken by a nested call, arguments from .. over-1, that has returned
// An extern's write footprint is "everything", having no body to say less. But a struct it takes by value is a
// copy, and so is a raw pointer read from a variable: `strlen(p)` can write through p, never p itself. An address
// made at the call (`&a[0]`) is not one of these: the extern may write `a`, and nothing checks what it declares.
static bool bor_extern_copies(Borrow *B, const IrFunc *g, int k, const IrValue *arg) {
    if (!g || !g->is_extern || !arg) return false;
    const IrParam *p = g->params;
    while (p && k-- > 0) p = p->next;
    const IrType *t = p && p->value ? p->value->type : NULL;
    if (t && t->kind == IRT_STRUCT) return true;
    const IrInstr *d = arg->id >= 0 && arg->id < B->nvar ? B->def[arg->id] : NULL;
    while (d && d->op == IR_CAST && d->n_operands && d->operands[0]->type && d->operands[0]->type->kind == IRT_PTR) {
        arg = d->operands[0]; d = arg->id >= 0 && arg->id < B->nvar ? B->def[arg->id] : NULL;
    }
    return t && t->kind == IRT_PTR && arg->type && arg->type->kind == IRT_PTR && arg->type->is_raw && (!d || d->op == IR_LOAD);
}
typedef struct { BorLoan *l; int n, cap, args; } BorLoans;
static void bor_loans_add(BorLoans *L, const BorLoan *x) {
    if (L->n == L->cap) {
        L->cap = L->cap ? 2 * L->cap : 16;
        L->l = realloc(L->l, sizeof *L->l * (size_t)L->cap);
        if (!L->l) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
    }
    L->l[L->n++] = *x;
}

// Collect the loans a call's arguments create, INCLUDING those made by a nested call that
// computes an argument.
//
// An argument is lent when the call BEGINS, after every argument has been evaluated, so a nested call
// that computes one has finished by then. What it only READ is free again: `v.push(v.len())` and
// `scale(var v, length(v))` lend v once. Two things outlast it:
//   · its RESULT, when that can hold a reference: `f(var v, view(v))` hands f a view of v beside v. Where
//     the view points is not always known, and then everything the nested call was lent stands for it;
//   · what it CHANGED. A struct argument travels as an address, taken when its turn comes, so in
//     `two(b, bump(var b))` the callee read b as bump left it (202 for the 102 of a copy made first).
//     A place the nested call writes counts against an EARLIER argument that lends it shared, and one it takes
//     away against every other. It counts against nothing later, `add(t(var log, 1), t(var log, 2))`, and not
//     against an earlier `var`: `v.push(v.pop())` hands push the place, and push reads v as pop left it.
// It was 3, so the rule above read differently four calls down. The tree's own depth bounds it.
#define BOR_ARG_DEPTH 512
static bool bor_holds_ref(const IrType *t, int depth);          // below: can a value of this type hold a reference?
static void bor_collect_loans(Borrow *B, IrFunc *mod, IrInstr *call, IrFunc *callee, BorLoans *L, int depth) {
    for (int k=0; k<call->n_operands; k++) {
        IrValue *arg = call->operands[k];
        BorPlaces p = {0}; BorLoan x = {0};
        x.arg = L->args++;
        bool lent = bor_arg_loans(B, call, callee, k, arg, &p, &x.mut, &x.arr, &x.mv);
        x.ro = bor_extern_copies(B, callee, k, arg);
        for (int o=0; lent && o<p.n; o++) { x.p = p.p[o]; bor_loans_add(L, &x); }
        free(p.p);
        if (lent) continue;
        if (depth >= BOR_ARG_DEPTH || !arg || arg->id<0 || arg->id>=B->nvar) continue;
        IrInstr *d = B->def[arg->id];
        if (!d || d->op != IR_CALL) continue;
        int first = L->n;
        IrFunc *inner = bor_call_target(mod, d);
        if (inner) bor_collect_loans(B, mod, d, inner, L, depth+1);
        if (bor_holds_ref(arg->type, 0)) continue;
        int kept = first;                                       // a plain value: only what was changed counts
        for (int o = first; o < L->n; o++) if ((L->l[o].mut && !L->l[o].ro) || L->l[o].mv) L->l[kept++] = L->l[o];
        L->n = kept;
        for (int o = first; o < L->n; o++) if (!L->l[o].over) { L->l[o].from = x.arg + 1; L->l[o].over = L->args; }
    }
}

// May loans x and y, x taken first, not stand together in one call? Whoever asks about the loans of a call asks this.
static bool bor_loans_meet(const BorLoan *x, const BorLoan *y) {
    if (x->arg == y->arg || !(x->mut || y->mut)) return false;
    if (x->over && y->arg >= x->over) return x->mv;             // x was over before y was lent
    if (y->over && x->arg < y->from) return !x->mut || y->mv;    // y came and went while x was lent
    return true;
}
// Report the first two loans of one call that overlap when one of them writes, and drop the list.
static void bor_check_rivals(Borrow *B, IrInstr *call, BorLoans *L) {
    for (int i=0;i<L->n;i++)
        for (int j=i+1;j<L->n;j++) {
            const BorLoan *x = &L->l[i], *y = &L->l[j];
            if (bor_loans_meet(x, y) && ir_place_overlaps(&x->p, &y->p)) {
                // 87 when an array/slice reaches two parameters (the restrict violation),
                // 4 otherwise. Two names for two constraints, as Annex B has them.
                // Three constraints, three names: 8 = one side MOVES what the other
                // borrows (E008); 87 = an array reaches two parameters (E087); 4 = a
                // conflict with neither shape. Move is checked first because it names the
                // ACTION, and an array can be moved too.
                int code = (x->mv != y->mv) ? 8 : (x->arr || y->arr) ? 87 : 4;
                bor_add(B, call->line, call->col, code);
                free(L->l);
                return;                                  // one finding per call is enough
            }
        }
    free(L->l);
}
static void bor_check_call(Borrow *B, IrFunc *mod, IrInstr *call) {
    IrFunc *callee = bor_call_target(mod, call);
    if (!callee || call->n_operands < 2) return;
    BorLoans L = {0};
    bor_collect_loans(B, mod, call, callee, &L, 0);
    bor_check_rivals(B, call, &L);
}

// ── phase A2: loans that outlive their statement (liveness regions) ──────────
// A call that takes a MUTABLE borrow and RETURNS a reference hands the caller a reference
// derived from that borrow (Rust would say the return borrows from the reference parameter
// — lifetime elision). The loan therefore stays live as long as the returned reference is
// live, not just for the call. Any conflicting borrow of an overlapping place inside that
// window is an error — this is the `r = get_ref(var d); read_data(d); use(r)` family.
//
// Region = the span from the creating call to the carrier's LAST USE. The carrier is the
// result value, plus the slot it is stored into (`var r = get_ref(var d)`), so loads of
// that slot extend the region. Straight-line spans are exact; branches are approximated by
// instruction order, which can only ever be *narrower or equal* here because a use on any
// path still extends the window — and the gate verifies no over-rejection.
#define BOR_MAX_INSTR 4096
typedef struct { IrInstr *ins[BOR_MAX_INSTR]; int n; } BorSeq;

// D-37: truncating at BOR_MAX_INSTR was SILENT, so every loan in a larger function was checked
// against a prefix of it. The conflict scan now walks the CFG directly (D-36), so this sequence
// is only used to find a carrier's home slot and to ask whether it is used at all — but a
// truncated answer to either is still a missed conflict. Measured over the corpus and std the
// high-water mark is 0 truncations, so the bound is generous; what was wrong was proceeding
// without saying so. A limit that is not reported is indistinguishable from a proof.
static void bor_linearize(IrFunc *f, BorSeq *s) {
    s->n = 0;
    for (IrBlock *b=f->blocks;b;b=b->next)
        for (IrInstr *i=b->instrs;i;i=i->next) {
            if (s->n >= BOR_MAX_INSTR) {
                ir_limit_open(f);
                fprintf(stderr, "exceeds %d instructions, more than the borrow checker can sequence (an "
                        "implementation limit). Its loans would be checked against a truncated function, so it is "
                        "refused. Split the function.\n", BOR_MAX_INSTR);
                exit(1);
            }
            s->ins[s->n++] = i;
        }
}
// last index at which `val` (or a load of `slot`) is used; -1 if never
static int bor_last_use(BorSeq *s, int from, IrValue *val, IrValue *slot) {
    int last = -1;
    for (int k=from+1;k<s->n;k++) {
        IrInstr *i = s->ins[k];
        bool used = false;
        for (int o=0; o<i->n_operands && !used; o++) {
            IrValue *op = i->operands[o]; if (!op) continue;
            // ANY mention keeps the reference alive: a LOAD of the slot, but equally an
            // ADDRESS use — `consume_ref(var ref)` passes the slot itself, which is exactly
            // how these tests keep the borrow live, and only counting loads missed it.
            if ((val && op==val) || (slot && op==slot)) used = true;
        }
        if (used) last = k;
    }
    return last;
}
// the slot a call result is immediately stored into, if any (`var r = call(...)`)
static IrValue *bor_result_slot(BorSeq *s, int at, IrValue *res) {
    if (!res) return NULL;
    for (int k=at+1;k<s->n && k<=at+4;k++) {
        IrInstr *i = s->ins[k];
        if (i->op==IR_STORE && i->n_operands>=2 && i->operands[1]==res) return i->operands[0];
    }
    return NULL;
}

// ── which PARAMETER does a returned reference borrow from? (design §5) ───────────────────
// INFERRED from the body, never guessed from the signature. `pick(var a, var b) var i32` may
// return either parameter; the old syntactic rule ("the first mutable reference param") is
// UNSOUND for `return var b.x` — the loan is charged to `a` and every conflict on `b` goes
// unreported. Rooting each returned reference to its parameter is exact where it succeeds,
// and falls back to *every* reference parameter (sound, over-strict) where it does not.
//
// This is strictly stronger than Rust, which cannot infer a body fact across the signature
// boundary and so rejects the ambiguous signature outright ("missing lifetime specifier").

// provenance walk to the ROOT value: a parameter (no defining instruction) or a local slot.
// Address-forming ops only, so provenance is not laundered through a load or a call.
static IrValue *bor_root_value(IrInstr **def, int nvar, IrValue *v) {
    for (int guard=0; v && v->id>=0 && v->id<nvar && guard<100000; guard++) {
        IrInstr *d = def[v->id];
        if (!d) return v;                                  // no def ⇒ a parameter: the root
        switch (d->op) {
            case IR_ALLOCA: return v;                      // a local stack slot: the root
            case IR_ELEM_PTR: case IR_FIELD_PTR:
            case IR_SLICE_DATA: case IR_MAKE_SLICE:
                v = d->n_operands>=1 ? d->operands[0] : NULL; break;
            default: return NULL;                          // opaque provenance
        }
    }
    return NULL;
}
static int bor_param_index(IrFunc *f, IrValue *v) {
    int idx = 0;
    for (IrParam *p = f->params; p; p = p->next, idx++)
        if (p->value == v) return idx;
    return -1;
}
static uint64_t bor_all_ref_params(IrFunc *f) {
    uint64_t m = 0; int idx = 0;
    for (IrParam *p = f->params; p; p = p->next, idx++) {
        IrType *t = p->value ? p->value->type : NULL;
        if (idx < 64 && t && (t->kind==IRT_PTR || t->kind==IRT_STRUCT || t->kind==IRT_SLICE))
            m |= (1ull<<idx);
    }
    return m;
}
static uint64_t bor_ret_borrow_mask(IrFunc *f);   // below
// The module the origins of a binding look callees up in: set for the whole of borrow_analyze_mod
// (every phase meets bindings), unlike bor_loan_mod, which also switches the co-argument phase to
// footprints.
static IrFunc *bor_prov_mod = NULL;

// Is the storage at `addr` (a slot, or a field or element of one) used other than as a load's address,
// a store's destination or an argument its callee does not write? Then something else (a callee, a
// pointer to it) may write it, and the stores in this function are not all it holds.
static bool bor_slot_escapes(IrFunc *f, IrValue *addr) {
    for (IrBlock *b = f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next)
            for (int o = 0; o < i->n_operands; o++) {
                if (i->operands[o] != addr) continue;
                if (o == 0 && (i->op == IR_LOAD || i->op == IR_STORE)) continue;
                if (o == 0 && i->op == IR_INIT) continue;               // a fact, not an access
                if (o == 0 && (i->op == IR_FIELD_PTR || i->op == IR_ELEM_PTR) && i->result &&
                    !bor_slot_escapes(f, i->result)) continue;
                if (i->op == IR_CALL && i->aux.callee && o < 64 && bor_prov_mod) {
                    IrFunc *g = bor_find_func(bor_prov_mod, i->aux.callee);
                    if (g && !g->is_extern && !((ir_param_writes(g, bor_prov_mod) >> o) & 1u)) continue;
                }
                return true;
            }
    return false;
}

// ★ A BINDING LENDS WHAT IT WAS GIVEN. `ir_place_of` stops at a LOAD: a pointer or a slice read from
// a local slot "may alias anything" (IRPB_DEREF), and a call argument with such a root created NO
// loan, while a slice read from a slot was charged to the slot, not to what it views. So two
// arguments reaching one place through bindings were never compared, and the C made both `restrict`:
//     var t u8[] = arr[0..4]; s u8[] = arr[0..2]; g(var t, s)          -O0 8, -O2 0
//     var b1 = var foo.bar1.int1; var f1 = var foo.bar1; g(var b1, var f1)
//     var m5 = id_mut(var x2); var r6 = var m5; f(var r6, x2)
// while each written directly (`g(var arr[0..4], arr[0..2])`) was refused.
//
// The origins of a pointer or slice are ALL the places it may lie in: those of every value stored
// into its slot, followed again through a reborrow, a copied slice, a view kept in a local struct or
// array, and a call whose result borrows from its arguments (`ret_borrow_mask`). Two origins
// are two answers, not none: after `var t = a[0..4]  if c { t = b[0..4] }` both a and b are lent.
// A view the CALLER put in a parameter's struct is named by the field that holds it: `var t = v.s`
// beside `v.s` is one view twice, whatever it views.
//
// Three things a place found this way must not claim:
//   · WHERE inside an origin the value starts, once it was advanced (`t = t[1..t.len]`) or came back
//     from a call: it lies somewhere inside, so a field or index taken from it is not appended;
//   · an index of ANOTHER ITERATION: with two stores, `t = a[i + 1..i + 2]` may be the last round's,
//     and the numeric domain knows this round's i. Only constant indices survive a second store;
//   · more than was looked at: past the step budget the answer is a place that overlaps everything.
// Unknown (false) stays unknown: a slot whose address escapes and a callee nothing is known of. A RAW
// pointer lends nothing, for it may name a `var` parameter's storage (spec 11: `kept(var y, py)` with
// py = &y), so an argument does not follow one; a WRITE through one (`raw`) has the target it was given.
typedef struct BorSlotPath { IrValue *slot; const struct BorSlotPath *up; } BorSlotPath;
typedef struct { IrFunc *f; IrInstr **def; int nvar; int steps; bool raw; } BorWalk;   // raw: follow raw pointers too
#define BOR_ORIGIN_STEPS 4096
#define BOR_ORIGIN_FIELDS 8
#define BOR_ANY_ELEM (-1)                                       // a path step into an array: some element

static bool bor_origins(BorWalk *w, IrValue *v, const BorSlotPath *path, BorPlaces *out, bool *inside);

// The origins of field `rest[0].rest[1]...` of the aggregate `v` (of `v` itself when there is none).
static bool bor_origins_at(BorWalk *w, IrValue *v, const int *rest, int nrest, const BorSlotPath *path,
                           BorPlaces *out, bool *inside);
static int bor_path_step(const IrInstr *d) { return d->op == IR_FIELD_PTR ? d->aux.field_idx : BOR_ANY_ELEM; }
// Does this function leave the storage of parameter `v` as it found it?
static bool bor_param_steady(BorWalk *w, IrValue *v) {
    if (bor_slot_escapes(w->f, v)) return false;
    for (IrBlock *b = w->f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next)
            if (i->op == IR_STORE && i->n_operands >= 1) {
                IrPlace p = ir_place_of(w->def, w->nvar, i->operands[0]);
                if (p.valid && p.base_kind == IRPB_PARAM && p.base_id == v->id) return false;
            }
    return true;
}
// The origins of what the storage at `addr`, field `rest`, holds: every store that reaches it.
static bool bor_origins_held(BorWalk *w, IrValue *addr, const int *rest, int nrest, const BorSlotPath *path,
                             BorPlaces *out, bool *inside) {
    int fld[BOR_ORIGIN_FIELDS], n = 0;
    for (int i = nrest - 1; i >= 0; i--) { if (n == BOR_ORIGIN_FIELDS) return false; fld[n++] = rest[i]; }
    IrValue *slot = addr;                                      // fld: innermost first
    for (;;) {
        if (!slot || slot->id < 0 || slot->id >= w->nvar) return false;
        IrInstr *d = w->def[slot->id];
        if (!d) {                                               // a parameter: named by the field it is in
            IrPlace p = ir_place_of(w->def, w->nvar, addr);
            if (!p.valid || p.base_kind != IRPB_PARAM || nrest) return false;
            bor_places_add(out, &p);
            if (!bor_param_steady(w, slot)) *inside = true;     // written here: two reads may differ
            return true;
        }
        if (d->op == IR_ALLOCA) break;
        if (n == BOR_ORIGIN_FIELDS || !(d->op == IR_FIELD_PTR || d->op == IR_ELEM_PTR)) return false;
        fld[n++] = bor_path_step(d); slot = d->operands[0];
    }
    for (const BorSlotPath *p = path; p; p = p->up)
        if (p->slot == slot) { *inside = true; return true; }   // an advance of itself: inside the others
    if (bor_slot_escapes(w->f, slot)) return false;
    BorSlotPath here = { slot, path };
    int stores = 0, first = out->n;
    for (IrBlock *b = w->f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next) {
            if (i->op != IR_STORE || i->n_operands < 2) continue;
            int sf[BOR_ORIGIN_FIELDS], m = 0; IrValue *a = i->operands[0];
            while (a && a->id >= 0 && a->id < w->nvar && w->def[a->id] &&
                   (w->def[a->id]->op == IR_FIELD_PTR || w->def[a->id]->op == IR_ELEM_PTR)) {
                if (m == BOR_ORIGIN_FIELDS) return false;
                sf[m++] = bor_path_step(w->def[a->id]); a = w->def[a->id]->operands[0];
            }
            if (a != slot) continue;
            int k = 0; while (k < m && k < n && sf[m - 1 - k] == fld[n - 1 - k]) k++;
            if (k < m && k < n) continue;                       // another field
            if (k < m) return false;                            // a part of what is asked: not a reference
            int left[BOR_ORIGIN_FIELDS]; for (int q = k; q < n; q++) left[q - k] = fld[n - 1 - q];
            int before = out->n;
            if (!bor_origins_at(w, i->operands[1], left, n - k, &here, out, inside)) return false;
            if (out->n > before) stores++;
        }
    if (out->n == first) return *inside;                        // nothing but advances, or nothing at all
    if (stores > 1)
        for (int q = first; q < out->n; q++)
            for (int j = 0; j < out->p[q].nproj; j++) {
                const IrProj *x = &out->p[q].proj[j];
                if (x->kind == IRPJ_INDEX && !(x->off_known && (!x->ranged || x->span_known))) {
                    out->p[q].nproj = j; break;
                }
            }
    return true;
}
static bool bor_origins_at(BorWalk *w, IrValue *v, const int *rest, int nrest, const BorSlotPath *path,
                           BorPlaces *out, bool *inside) {
    if (!nrest) return bor_origins(w, v, path, out, inside);
    IrInstr *d = (v && v->id >= 0 && v->id < w->nvar) ? w->def[v->id] : NULL;
    if (!d) return false;
    if (d->op == IR_ARRAY_NEW && rest[0] == BOR_ANY_ELEM) {
        for (int k = 0; k < d->n_operands; k++)
            if (!bor_origins_at(w, d->operands[k], rest + 1, nrest - 1, path, out, inside)) return false;
        return d->n_operands > 0;
    }
    if (d->op == IR_STRUCT_NEW && rest[0] >= 0 && rest[0] < d->n_operands)
        return bor_origins_at(w, d->operands[rest[0]], rest + 1, nrest - 1, path, out, inside);
    if (d->op == IR_LOAD && d->n_operands >= 1)
        return bor_origins_held(w, d->operands[0], rest, nrest, path, out, inside);
    return false;
}
static bool bor_origins(BorWalk *w, IrValue *v, const BorSlotPath *path, BorPlaces *out, bool *inside) {
    if (++w->steps > BOR_ORIGIN_STEPS) {
        IrPlace any; memset(&any, 0, sizeof any); any.base_id = -1;   // not valid: overlaps everything
        bor_places_add(out, &any);
        return true;
    }
    IrPlace t = ir_place_of(w->def, w->nvar, v);
    if (!t.valid) return false;
    if (t.base_kind != IRPB_DEREF) { bor_places_add(out, &t); return true; }
    if (t.base_id < 0 || t.base_id >= w->nvar) return false;
    if (!w->raw && v && v->type && v->type->kind == IRT_PTR && v->type->is_raw) return false;
    IrInstr *d = w->def[t.base_id];
    int first = out->n; bool in = false;
    if (d && d->op == IR_LOAD && d->n_operands >= 1) {
        if (!bor_origins_held(w, d->operands[0], NULL, 0, path, out, &in)) return false;
    } else if (d && d->op == IR_CALL && bor_prov_mod) {
        IrFunc *g = bor_find_func(bor_prov_mod, d->aux.callee);
        uint64_t m = (g && ir_ret_is_borrow(g)) ? bor_ret_borrow_mask(g) : 0;
        if (!m) return false;                                   // no source named
        for (int k = 0; k < d->n_operands; k++)
            if (k >= 64 || ((m >> k) & 1u))
                if (!bor_origins(w, d->operands[k], path, out, &in)) return false;
        in = true;                                              // somewhere inside its argument
    } else return false;
    if (in) *inside = true;
    else for (int q = first; q < out->n; q++) {
        IrPlace *r = &out->p[q];
        if (!r->valid || r->truncated || r->nproj + t.nproj > IR_PLACE_MAX_PROJ) continue;   // a prefix covers it
        for (int i = 0; i < t.nproj; i++) r->proj[r->nproj++] = t.proj[i];
    }
    return true;
}
static bool bor_origins_of(IrFunc *f, IrInstr **def, int nvar, IrValue *v, bool raw, BorPlaces *out) {
    BorWalk w = { f, def, nvar, 0, raw }; bool inside = false;
    out->n = 0;
    return f && bor_origins(&w, v, NULL, out, &inside) && out->n > 0;
}

// The longest projection path two places of ONE root share, or an invalid place when the roots
// differ. Every place either names lies inside it.
static IrPlace bor_place_common(const IrPlace *a, const IrPlace *b) {
    IrPlace r = *a;
    if (!a->valid || !b->valid || a->base_kind != b->base_kind || a->base_id != b->base_id) {
        memset(&r, 0, sizeof r); return r;
    }
    int n = 0;
    while (n < a->nproj && n < b->nproj) {
        const IrProj *x = &a->proj[n], *y = &b->proj[n];
        if (x->kind != y->kind) break;
        if (x->kind == IRPJ_FIELD && x->field != y->field) break;
        if (x->kind == IRPJ_INDEX && !(x->index == y->index && x->ranged == y->ranged &&
                                       x->span_known == y->span_known && (!x->span_known || x->span == y->span)))
            break;
        n++;
    }
    r.nproj = n; r.truncated = a->truncated || b->truncated;
    return r;
}
// The ONE place that covers every origin of `v`, or `v`'s own unresolved place when there is none.
static IrPlace bor_provenance(IrFunc *f, IrInstr **def, int nvar, IrValue *v) {
    IrPlace t = ir_place_of(def, nvar, v);
    if (!t.valid || t.base_kind != IRPB_DEREF) return t;
    BorPlaces o = {0}; IrPlace r = t;
    if (bor_origins_of(f, def, nvar, v, true, &o)) {
        r = o.p[0];
        for (int i = 1; i < o.n && r.valid; i++) r = bor_place_common(&r, &o.p[i]);
        if (!r.valid) r = t;
    }
    free(o.p);
    return r;
}

static uint64_t bor_ret_borrow_mask(IrFunc *f) {
    if (!ir_ret_is_borrow(f)) return 0;
    if (f->ret_borrow_mask_done) return f->ret_borrow_mask;
    f->ret_borrow_mask_done = true;
    int nvar = f->next_value_id>0?f->next_value_id:1;
    IrInstr **def = calloc(nvar,sizeof(IrInstr*));
    if (!def) { f->ret_borrow_mask = bor_all_ref_params(f); return f->ret_borrow_mask; }
    for (IrBlock *b=f->blocks;b;b=b->next)
        for (IrInstr *i=b->instrs;i;i=i->next)
            if (i->result && i->result->id>=0 && i->result->id<nvar) def[i->result->id]=i;
    uint64_t mask = 0; bool opaque = false;
    // NO BODY (an extern) — nothing to infer from, so the honest answer is "it may borrow any
    // of them". An empty mask would say "it borrows nothing", which is a claim, not an absence
    // of one, and it silently discharged every conflict on an extern's returned reference.
    // Keyed on is_extern, not on `!f->blocks`: ir_func_new always makes an entry block, so an
    // extern has one — empty, but present.
    if (f->is_extern) opaque = true;
    for (IrBlock *b=f->blocks;b;b=b->next) {
        if (b->term.kind!=IR_TERM_RET || !b->term.cond) continue;
        IrValue *root = bor_root_value(def, nvar, b->term.cond);
        if (!root) { opaque = true; continue; }                    // cannot attribute
        int pi = bor_param_index(f, root);
        if (pi >= 0) { if (pi < 64) mask |= (1ull<<pi); else opaque = true; continue; }
        IrInstr *d = (root->id>=0 && root->id<nvar) ? def[root->id] : NULL;
        if (d && d->op==IR_ALLOCA) continue;   // roots in a LOCAL ⇒ the dangling case (code 10),
        opaque = true;                          // reported separately; it lends no parameter
    }
    free(def);
    if (opaque) mask |= bor_all_ref_params(f);   // sound fallback: assume it borrows them all
    // F1. On an EXTERN the annotation REPLACES the fallback: there is no body, so believing it
    // is what `extern` already means. On a function WITH a body the inferred mask is the
    // truth, and an annotation claiming LESS than the body does is a lie — reported, not
    // trusted. That check is only possible because the engine infers the answer independently;
    // it is the same shape as B2, where a caller may LEARN a fact only because the callee is
    // made to PROVE it.
    if (f->ret_borrow_annot) {
        if (f->is_extern) mask = f->ret_borrow_annot_mask;
        else if (mask & ~f->ret_borrow_annot_mask) {
            // Narrower than the truth. Keep the INFERRED mask — soundness is not negotiable —
            // and record it so the function's own analysis reports it.
            f->ret_borrow_annot_wrong = true;
        } else mask = f->ret_borrow_annot_mask;
    }
    f->ret_borrow_mask = mask;
    return mask;
}

static Borrow *borrow_analyze_mod(IrFunc *f, IrFunc *mod);
static maybe_unused Borrow *borrow_analyze(IrFunc *f) { return borrow_analyze_mod(f, NULL); }

// A SCOPED loan: `IR_BORROW place` … `IR_BORROW_END place`. Unlike the liveness-derived
// regions below, the extent is stated by the construct, because nothing's liveness expresses
// it — `case &x { 42: x = 99 }` borrows x for the whole match while no value in the arms
// reads that borrow.
static void bor_check_scoped(Borrow *B, IrFunc *mod, IrFunc *f) {
    for (IrBlock *sb=f->blocks; sb; sb=sb->next)
    for (IrInstr *si=sb->instrs; si; si=si->next) {
        if (si->op != IR_BORROW || si->n_operands < 1 || si->until) continue;   // an argument's: bor_check_earlier
        IrValue *place = si->operands[0];
        IrPlace one = ir_place_of(B->def, B->nvar, place);
        if (!one.valid) continue;
        // `case &p`, p a reference: the places p was given. Unknown, it was any place, and `n = 1` in an arm was E004.
        BorPlaces src = {0};
        if (one.base_kind != IRPB_DEREF || !bor_arg_places(B, place, &src)) { src.n = 0; bor_places_add(&src, &one); }
        // The region is every block REACHABLE from the borrow without passing its END — a
        // CFG question, not a textual one. A linear scan over the flattened instruction list
        // gets this wrong: the match's JOIN block (holding borrow_end) is emitted BEFORE the
        // arms, so the scan ended the region before ever reaching the writes it must catch.
        bool *seen = calloc(f->next_block_id, sizeof(bool));
        IrBlock **work = malloc(sizeof(IrBlock*) * (size_t)f->next_block_id);
        int nw = 0;
        bool reported = false;
        // walk the rest of the borrow's own block, then fan out
        for (IrBlock *cur = sb; cur && !reported; ) {
            IrInstr *from = (cur == sb) ? si->next : cur->instrs;
            bool ended = false;
            for (IrInstr *o = from; o && !reported; o = o->next) {
                if (o->op==IR_BORROW_END && o->n_operands>=1 && o->operands[0]==place) { ended=true; break; }
                if (o->op==IR_STORE && o->n_operands>=1 && o->operands[0]) {
                    IrPlace t = ir_place_of(B->def, B->nvar, o->operands[0]);
                    if (bor_places_overlap(&src, &t)) { bor_add(B, o->line, o->col, 4); reported=true; }
                } else if (o->op==IR_CALL && mod) {
                    IrFunc *oc = bor_call_target(mod, o);
                    if (oc) for (int a=0;a<o->n_operands;a++) {
                        BorPlaces p = {0}; bool m, arr, mv;
                        bool hit = bor_arg_loans(B, o, oc, a, o->operands[a], &p, &m, &arr, &mv) && m;
                        bool met = false;
                        for (int q = 0; hit && q < src.n && !met; q++) met = bor_places_overlap(&p, &src.p[q]);
                        hit = met; free(p.p);
                        if (hit) { bor_add(B, o->line, o->col, 4); reported=true; break; }
                    }
                }
            }
            if (!ended && !reported) {                     // fan out to successors
                IrBlock *succ[3]={0,0,0}; int ns=0;
                switch (cur->term.kind) {
                    case IR_TERM_BR:      succ[ns++]=cur->term.a; break;
                    case IR_TERM_BR_COND: succ[ns++]=cur->term.a; succ[ns++]=cur->term.b; break;
                    case IR_TERM_SWITCH:                     // never reached: ir_finalize_cfg refuses a switch
                        succ[ns++]=cur->term.a;
                        for (IrSwitchCase *c=cur->term.cases;c;c=c->next) if(ns<3) succ[ns++]=c->target;
                        break;
                    default: break;
                }
                for (int k=0;k<ns;k++)
                    if (succ[k] && !seen[succ[k]->id]) { seen[succ[k]->id]=true; work[nw++]=succ[k]; }
            }
            cur = nw ? work[--nw] : NULL;
        }
        free(seen); free(work); free(src.p);
        if (reported) return;
    }
}

// ── D-36: a loan's region is LIVENESS OVER THE CFG, not a window in a flattened list ────────
//
// `bor_linearize` walks f->blocks in LIST order and `bor_last_use` scans that list forward, so
// the region was the index range (creation, last_use]. Inside a loop whose body uses the
// carrier BEFORE it writes the borrowed place, the computed window ends before the write — and
// the back edge, which makes the next iteration's use follow it, is not in the list at all:
//
//     var ref = get_ref(var data)
//     while i < 3 {
//         consume_ref(var ref)    // use
//         data.value = 99         // conflict, at a LATER index than the use
//         i = i + 1
//     }                           // back edge: the next iteration uses an invalidated ref
//
// Accepted; --engine=legacy reports E004. The source comment claimed branch approximation was
// "narrower or equal" — narrower is the unsound direction, and a back edge is where it bites.
//
// The fix is the standard one (Brandner et al., "Computing Liveness Sets for SSA-Form
// Programs", which is what Hylo's last-use stage uses): compute, per block, whether a use of
// the carrier is REACHABLE FROM ITS ENTRY. A back edge is then an ordinary edge and needs no
// special case.
//
//     R[b] = uses(b) OR (OR over successors s of R[s])
//
// A loan created at instruction i0 is live at instruction j iff j is reachable from i0 and a
// use is reachable from j — i.e. a later use inside j's block, or R[s] for some successor.
#define BOR_MAX_BLOCKS 4096
typedef struct { bool reach_use[BOR_MAX_BLOCKS]; bool from_new[BOR_MAX_BLOCKS]; int nb; } BorLive;

static int bor_succs(IrBlock *b, IrBlock **out) {
    int n = 0;
    switch (b->term.kind) {
        case IR_TERM_BR:      if (b->term.a) out[n++] = b->term.a; break;
        case IR_TERM_BR_COND:
            if (b->term.a) out[n++] = b->term.a;
            if (b->term.b) out[n++] = b->term.b;
            break;
        case IR_TERM_SWITCH:                                // never reached: ir_finalize_cfg refuses a switch
            if (b->term.a) out[n++] = b->term.a;
            for (IrSwitchCase *c = b->term.cases; c && n < 3; c = c->next)
                if (c->target) out[n++] = c->target;
            break;
        default: break;
    }
    return n;
}

// A DEFINITION of the carrier ends the old loan's liveness rather than extending it: the store
// that (re)initialises the slot — `var r = var i` inside a loop body runs again on the next
// iteration — or the instruction that defines the carrying value. Counting that store as a USE
// made the loan live across the back edge, so the loop condition's read of `i` sat inside the
// PREVIOUS iteration's region and `while i < 10 { var r = var i; r = 0; i = i + 1 }` drew E004
// on a reference that was already dead.
static bool bor_instr_kills(IrInstr *i, IrValue *val, IrValue *slot) {
    if (slot && i->op == IR_STORE && i->n_operands >= 1 && i->operands[0] == slot) return true;
    return val && i->result == val;
}
static bool bor_instr_uses(IrInstr *i, IrValue *val, IrValue *slot) {
    if (bor_instr_kills(i, val, slot)) return false;
    for (int o = 0; o < i->n_operands; o++) {
        IrValue *op = i->operands[o];
        if (!op) continue;
        if ((val && op == val) || (slot && op == slot)) return true;
    }
    return false;
}

// R[b]: is a use of the carrier reachable from the entry of block b? Backward fixpoint.
// `from_new[b]`: is b reachable from the creating block? Forward fixpoint.
static void bor_live_sets(IrFunc *f, IrBlock *newb, IrValue *val, IrValue *slot, BorLive *L) {
    L->nb = f->next_block_id > 0 ? f->next_block_id : 1;
    // This used to CLAMP to BOR_MAX_BLOCKS, and every block numbered past it was then "not
    // reachable from the loan", so bor_live_at said dead there and a conflicting access in
    // such a block was never reported: the D-37 silent truncation again, on blocks. Refuse.
    if (L->nb > BOR_MAX_BLOCKS) {
        ir_limit_open(f);
        fprintf(stderr, "has %d blocks, more than the borrow checker's liveness tables hold (%d, an implementation "
                "limit). Its loans would be checked on part of the function, so it is refused. Split the "
                "function.\n", L->nb, BOR_MAX_BLOCKS);
        exit(1);
    }
    for (int i = 0; i < L->nb; i++) { L->reach_use[i] = false; L->from_new[i] = false; }

    // A block decides for itself when its first carrier event is a use (live) or a kill (dead
    // on entry, whatever follows); only a block with neither inherits from its successors.
    bool killed[BOR_MAX_BLOCKS];
    for (IrBlock *b = f->blocks; b; b = b->next) {
        if (b->id < 0 || b->id >= L->nb) continue;
        killed[b->id] = false;
        for (IrInstr *i = b->instrs; i; i = i->next) {
            if (bor_instr_uses(i, val, slot))  { L->reach_use[b->id] = true; break; }
            if (bor_instr_kills(i, val, slot)) { killed[b->id] = true;       break; }
        }
    }
    IrBlock *sc[4];
    for (bool ch = true; ch; ) {                       // backward: use reachable from entry
        ch = false;
        for (IrBlock *b = f->blocks; b; b = b->next) {
            if (b->id < 0 || b->id >= L->nb || L->reach_use[b->id] || killed[b->id]) continue;
            int ns = bor_succs(b, sc);
            for (int k = 0; k < ns; k++)
                if (sc[k]->id >= 0 && sc[k]->id < L->nb && L->reach_use[sc[k]->id]) {
                    L->reach_use[b->id] = true; ch = true; break;
                }
        }
    }
    if (newb && newb->id >= 0 && newb->id < L->nb) L->from_new[newb->id] = true;
    for (bool ch = true; ch; ) {                       // forward: reachable from the creation
        ch = false;
        for (IrBlock *b = f->blocks; b; b = b->next) {
            if (b->id < 0 || b->id >= L->nb || !L->from_new[b->id]) continue;
            int ns = bor_succs(b, sc);
            for (int k = 0; k < ns; k++)
                if (sc[k]->id >= 0 && sc[k]->id < L->nb && !L->from_new[sc[k]->id]) {
                    L->from_new[sc[k]->id] = true; ch = true;
                }
        }
    }
}

// Is the loan live at instruction `at` in block `b`? A use later in the same block keeps it
// live; otherwise it is live iff a use is reachable from some successor.
static bool bor_live_at(IrBlock *b, IrInstr *at, IrValue *val, IrValue *slot, BorLive *L) {
    if (b->id < 0 || b->id >= L->nb || !L->from_new[b->id]) return false;
    for (IrInstr *i = at->next; i; i = i->next) {
        if (bor_instr_uses(i, val, slot)) return true;
        if (bor_instr_kills(i, val, slot)) return false;   // a new loan starts here
    }
    IrBlock *sc[4]; int ns = bor_succs(b, sc);
    for (int k = 0; k < ns; k++)
        if (sc[k]->id >= 0 && sc[k]->id < L->nb && L->reach_use[sc[k]->id]) return true;
    return false;
}

static IrBlock *bor_block_of(IrFunc *f, IrInstr *target) {
    for (IrBlock *b = f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next)
            if (i == target) return b;
    return NULL;
}
// A carrier may be used only across a back edge, which the flattened scan cannot see; ask the
// CFG instead before concluding the reference is never used.
static bool bor_carrier_used_anywhere(IrFunc *f, IrInstr *create, IrValue *val, IrValue *slot) {
    for (IrBlock *b = f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next)
            if (i != create && bor_instr_uses(i, val, slot)) return true;
    return false;
}

// Is `v` the SLOT of a reference binding — an alloca whose contents are a mutable borrow
// (`var q = var p`)? Lowering types it `*var (*var T)` with the inner pointer marked borrowed,
// which a raw `*var T` local is not.
static bool bor_is_ref_slot(Borrow *B, IrValue *v) {
    if (!v || v->id < 0 || v->id >= B->nvar || !B->def[v->id]) return false;
    IrInstr *d = B->def[v->id];
    IrType  *t = (d->op == IR_ALLOCA) ? d->aux.alloca_ty : NULL;
    return t && t->kind == IRT_PTR && t->ptr_mut && t->borrowed;
}

static void bor_check_regions_in(Borrow *B, IrFunc *mod, IrFunc *f, BorPlaces *src);
static void bor_check_regions(Borrow *B, IrFunc *mod, IrFunc *f) {
    BorPlaces src = {0};
    bor_check_regions_in(B, mod, f, &src);
    free(src.p);
}
static void bor_check_regions_in(Borrow *B, IrFunc *mod, IrFunc *f, BorPlaces *src) {
    BorSeq s; bor_linearize(f, &s);
    for (int k=0;k<s.n;k++) {
        IrInstr *ins = s.ins[k];
        src->n = 0;
        // What keeps the loan alive: uses of `carrier` (the borrowing value) or of `slot`.
        IrValue *carrier = ins->result, *slot = NULL;
        if (ins->op == IR_STORE && ins->n_operands >= 2 && bor_is_ref_slot(B, ins->operands[0])) {
            // ★ A BORROW OF A WHOLE PLACE HAS NO ADDRESS INSTRUCTION OF ITS OWN. `var q = var p`
            // stores p's slot itself, `var r = var x` stores a `var` parameter's pointer, and
            // `var r2 = var r` stores the pointer r holds — none of them is the field/element
            // address the branch below recognises, so none created a loan, and `p = P(3, 4)` or
            // a read of `p.y` while q was still used went unchecked. The loan is created where
            // the binding is: the store into its slot. Field/element addresses and returned
            // borrows keep their own branches (they have a creating instruction to key on).
            IrValue *held = ins->operands[1];
            IrInstr *hd = (held && held->id >= 0 && held->id < B->nvar) ? B->def[held->id] : NULL;
            if (hd && (hd->op == IR_FIELD_PTR || hd->op == IR_ELEM_PTR || hd->op == IR_CALL)) continue;
            IrPlace p = bor_place_through_binding(f, B->def, B->nvar, held);
            if (!p.valid || p.base_kind == IRPB_DEREF) continue;   // an address we cannot name
            bor_places_add(src, &p);
            slot = ins->operands[0]; carrier = NULL;
        } else if (!ins->result) {
            continue;
        } else if (ins->op == IR_CALL) {
            IrFunc *callee = bor_find_func(mod, ins->aux.callee);
            if (!callee || !ir_ret_is_borrow(callee)) continue;  // the return must BORROW a parameter
            // Loans on every place passed to a parameter the RETURN may borrow from. The mask
            // is inferred from the callee's body, so `pick(var a, var b) var i32` charges the
            // loan to the parameter actually returned — and to both only if it returns either.
            uint64_t want = bor_ret_borrow_mask(callee);
            for (int a=0;a<ins->n_operands;a++) {
                if (a < 64 && !((want>>a)&1u)) continue;
                BorPlaces p = {0}; bool m, arr, mv;
                if (bor_arg_loans(B, ins, callee, a, ins->operands[a], &p, &m, &arr, &mv))
                    for (int o=0;o<p.n;o++) bor_places_add(src, &p.p[o]);
                free(p.p);
            }
        } else if (ins->op == IR_FIELD_PTR || ins->op == IR_ELEM_PTR) {
            // A DIRECT borrow: `var ref = var d.value` takes an address and PARKS IT IN A
            // SLOT, so the loan outlives the statement exactly like a returned reference.
            // Requiring the address to be stored into a slot is what separates a borrow from
            // ordinary field/element access: `a[i] = v` and `x = d.value` feed the address
            // straight to a store/load and create no lasting loan (treating every elem_ptr as
            // a loan would make `a[i] = v` conflict with itself).
            if (!bor_result_slot(&s, k, ins->result)) continue;
            // `var t0 = var t.a` through a reference t holds the place t names, for as long as t0 lives.
            IrPlace p = bor_place_through_binding(f, B->def, B->nvar, ins->result);
            // A PARAMETER's field is as nameable a place as a local's: `var a = var p.x` inside
            // `f(p var P)` holds p.x exactly as it would a local's. Keyed on LOCAL only, two live
            // bindings to the same parameter field created no loan at all and were accepted.
            if (!p.valid || p.base_kind == IRPB_DEREF) continue;
            bor_places_add(src, &p);
        } else continue;
        if (!src->n) continue;
        if (!slot) slot = bor_result_slot(&s, k, ins->result);
        if (bor_last_use(&s, k, carrier, slot) < 0 &&
            !bor_carrier_used_anywhere(f, ins, carrier, slot))
            continue;                                 // reference never used ⇒ no live region

        // D-36: the region is LIVENESS OVER THE CFG, not the index range (k, last]. Walk every
        // block reachable from the creating one and test each instruction for liveness, so an
        // instruction that follows the creation only across a BACK EDGE is inside the region.
        BorLive live;
        bor_live_sets(f, bor_block_of(f, ins), carrier, slot, &live);
        for (IrBlock *ob = f->blocks; ob; ob = ob->next) {
            if (ob->id < 0 || ob->id >= live.nb || !live.from_new[ob->id]) continue;
            bool after_creation = (ob != bor_block_of(f, ins));
            for (IrInstr *other = ob->instrs; other; other = other->next) {
                if (!after_creation) {                // skip up to and including the creation
                    if (other == ins) after_creation = true;
                    continue;
                }
                if (!bor_live_at(ob, other, carrier, slot, &live)) continue;
            // An array that goes into a struct or an enum is read as a whole, and moved if it owns: `x = Pair(mov a, 0)` while
            // a reference into a is still used. Its address is the operand, and no load or consume says so (ir_takes_array).
            for (int a = 0; a < other->n_operands; a++) {
                if (other->op == IR_STORE || !ir_takes_array(other, a)) continue;
                IrPlace t = bor_place_through_binding(f, B->def, B->nvar, other->operands[a]);
                if (t.valid && t.base_kind != IRPB_DEREF && bor_places_overlap(src, &t)) { bor_add(B, other->line, other->col, 4); return; }
            }
            // A DIRECT WRITE conflicts with a live loan just as a second borrow does — the
            // conflict rule (design §1.4) is over ACCESSES, not over calls. Loans were only
            // ever created and checked at call arguments, so `r = get_ref(var d); d.value = 99`
            // and whole-owner reassignment `d = D(99)` were both invisible.
            //
            // The store that CREATES the carrier (`store ref, <the borrow>`) targets the
            // carrier slot, not the borrowed place, so it cannot self-conflict; and a write
            // THROUGH the reference roots at the carrier for the same reason.
            //
            // ★ ...and a write through THIS reference is a USE of the loan, not a rival to it.
            // The old exemption compared the target's root with the carrier slot, but a write
            // through the reference stores via a pointer LOADED from that slot, whose place is
            // a DEREF rooted at the load — never the slot — so the exemption could not fire.
            // It went unnoticed because the write was always the reference's LAST use, where it
            // is no longer live; `r = 9; r = r +% 1` refused its own first line.
            if (other->op == IR_STORE && other->n_operands>=1 && other->operands[0]) {
                IrPlace t0 = ir_place_of(B->def, B->nvar, other->operands[0]);
                if (slot && bor_through_carrier(f, B->def, B->nvar, &t0, slot)) continue;
                IrPlace t = bor_place_through_binding(f, B->def, B->nvar, other->operands[0]);
                if (!(slot && t.base_kind==IRPB_LOCAL && t.base_id==slot->id) && bor_places_overlap(src, &t)) {
                    bor_add(B, other->line, other->col, 4); return;
                }
                continue;
            }
            // ★ A READ of the borrowed place conflicts too — exclusivity is over ACCESSES, and a
            // load is one. Only stores and calls were checked, so `var r = var p.x; r = 9;
            // var t = p.x; r = 10` read the owner under a live mutable reference and was
            // accepted. (It LOOKED rejected: the E004 came from `r = 9`, which the region then
            // mistook for a rival to its own loan — one bug hiding another.) Loading the carrier
            // slot itself, or through the pointer it holds, is the reference being used.
            if (other->op == IR_LOAD && other->n_operands>=1 && other->operands[0]) {
                IrPlace t0 = ir_place_of(B->def, B->nvar, other->operands[0]);
                if (slot && t0.base_kind==IRPB_LOCAL && t0.base_id==slot->id) continue;
                if (slot && bor_through_carrier(f, B->def, B->nvar, &t0, slot)) continue;
                IrPlace t = bor_place_through_binding(f, B->def, B->nvar, other->operands[0]);
                // A read through an UNRESOLVED pointer is not charged. Every way such a pointer can
                // reach the borrowed place — another reference, a call's returned borrow — was
                // itself a conflicting access when it was created, and was refused there; charging
                // the read again would refuse every load through any pointer while a loan lives.
                if (t.base_kind == IRPB_DEREF) continue;
                if (bor_places_overlap(src, &t)) { bor_add(B, other->line, other->col, 4); return; }
                continue;
            }
            if (other->op != IR_CALL) continue;
            IrFunc *oc = bor_call_target(mod, other);
            if (!oc) continue;
            for (int a=0;a<other->n_operands;a++) {
                // Is the argument the loan being USED: the carrier's slot, a reborrow of it, or a place
                // reached through it? That is asked of the place AS WRITTEN, as the read and write
                // branches do: the loans below name what a reference LENDS, so `consume_ref(var ref)`
                // names data.value, the loan's own place, and would refuse itself.
                if (slot) {
                    IrValue *av = other->operands[a];
                    IrInstr *ad = (av && av->id>=0 && av->id<B->nvar) ? B->def[av->id] : NULL;
                    IrPlace r0 = (ad && ad->op==IR_LOAD && ad->n_operands>=1)
                               ? ir_place_of(B->def, B->nvar, ad->operands[0]) : ir_place_of(B->def, B->nvar, av);
                    if (r0.valid && r0.base_kind==IRPB_LOCAL && r0.nproj==0 && r0.base_id>=0 && r0.base_id<B->nvar &&
                        B->def[r0.base_id] && bor_slot_reborrows(f, B->def, B->nvar, B->def[r0.base_id]->result, slot)) continue;
                    if (bor_through_carrier(f, B->def, B->nvar, &r0, slot)) continue;
                }
                BorPlaces p = {0}; bool m, arr, mv, hit = false;
                if (bor_arg_loans(B, other, oc, a, other->operands[a], &p, &m, &arr, &mv))
                    for (int o=0;o<p.n && !hit;o++)
                        hit = !(slot && p.p[o].base_kind==IRPB_LOCAL && p.p[o].base_id==slot->id)
                           && bor_places_overlap(src, &p.p[o]);
                free(p.p);
                if (hit) { bor_add(B, other->line, other->col, 4); return; }
            }
            }
        }
    }
}

// ── E010, TOTAL: a reference must not outlive the storage it points into ─────────────────────
// A local's storage dies when the function returns, so a reference into it may reach neither the
// return value nor any place the caller owns. The check used to chase ONE provenance chain
// and answer "not local" wherever it could not follow, so it failed OPEN: a
// struct returned through a binding (`s = St(1, xs[0..3])  return s`), a field store
// (`s.s = xs[0..3]`), a nested constructor, any sum, a variable assigned twice
// (`var p = &xs[0]  if c { p = &ys[0] }  return p`), and a local's slice stored into a `var`
// parameter's field all compiled, and each read a dead frame (ASan stack-use-after-return;
// `lain --interpret` "no longer live"). Only `return St(..)` and `return &xs[0]` were refused.
//
// Now every value that can flow into a reference is followed, and anything unknown counts as
// local unless it is provably not: a φ by all its inputs, a slot by everything stored into it
// (directly, through a reference binding, or by a call that receives its address), a constructor
// by its reference operands, a call by the arguments its callee may hand back. Three sinks:
//   · a returned value that can hold a reference;
//   · a store into storage that outlives the frame (a parameter's, or one reached through it);
//   · an argument the callee RETAINS (ir_param_retains) beside a destination that outlives the
//     frame. An extern is C's contract: it is believed to keep no pointer past the call.
// An ARRAY operand of a constructor is COPIED into the field, so it lends nothing (a struct or
// sum holds its arrays inline): `return St2(1, xs)` with an array field was refused as a borrow.
#define BOR_ESC_MAX_SLOTS 16
// `rodata`: it may point into a module constant's static table, which outlives every frame
// (so E010 lets it go) and is never written (so E009 refuses any write that reaches it).
typedef struct { int16_t n; int8_t state; bool outliving, rodata; int slots[BOR_ESC_MAX_SLOTS]; } BorTargets;
// `in`: not v itself, but what the place v names holds (a callee copied it out of there).
typedef struct { IrValue **v; bool *in; int n, cap; } BorVals;
typedef struct {
    IrFunc *f, *mod; IrInstr **def; int nvar;
    int *pidx;           // per value: its parameter index, or -1
    BorTargets *tg;      // per value: the local slots a pointer may point into, or "outliving"
    BorVals *direct;     // per slot: values stored straight into it (its address chain, no load)
    BorVals *stored;     // per slot: every value that may be stored into it
} BorEsc;

// What a callee does with its PARAMETERS' references, from the same walk:
//   ret   the parameters whose references may flow into its result;
//   keep  the parameters whose references may outlive the call: returned, stored where its
//         caller owns, or handed to a callee that keeps them beside such a place.
// A by-value aggregate is copied into a local slot before a field is read, so a summary taken
// off address-forming ops alone (bor_ret_borrow_mask, ir_param_retains) lost it:
// `unwrap(b Box) i32[] { return b.s }` handed back nothing, and `return unwrap(Box(xs[0..2]))`
// read a dead frame. An extern has no body: its result borrows what its type says
// (bor_ret_borrow_mask), and it is believed to keep nothing else. Memoized per module. The
// functions of a recursive cycle are solved together, as a least fixpoint (bor_sum_visit): the
// answer was "every parameter", so a recursion that only READS a struct holding a slice of an
// immutable array was E009, and one that returns a number was E010.
// and, for E009 (immutable storage), what it WRITES through them:
//   wsh   the parameters whose referent it writes (`d[0] = 9` through a slice parameter);
//   wdp   the parameters through which it writes storage a reference HELD in them points to
//         (`t = b.s  t[0] = 9` for a by-value `b Box`), so a struct passed `var` whose callee
//         writes only its own fields does not count as writing what its slices point into.
// ★ THE ADDRESS OF A PLACE, OR WHAT IT HOLDS (cr1). `next(c C) C { return C(c.s[1..], c.n) }` gives back a slice that c
// holds and nothing of c itself, whose place is the caller's to lose. Both were "c's reference", so `return next(c)`
// on a local c was E010. Of ret and keep, `_at` are the parameters whose own reference may be what is meant, the
// address of the place it names; for the others it is only what that place holds. `self_at` are those whose own
// reference may be stored in the very place it names: `link(var h H) { h.s = h.a[0..2] }`. The caller did not see
// that, and `link(var h) return h.s` gave back a slice of a dead frame.
typedef struct { IrFunc *f; uint64_t ret, keep, wsh, wdp, ret_at, keep_at, self_at; int state; } BorSum;
#define BOR_SUM_MAX 4096
static BorSum  bor_sums[BOR_SUM_MAX];
static int     bor_nsums;
static IrFunc *bor_sums_mod;
static void bor_summary(IrFunc *callee, IrFunc *mod, uint64_t *ret, uint64_t *keep);
static void bor_summary_at(IrFunc *callee, IrFunc *mod, uint64_t *ret_at, uint64_t *keep_at, uint64_t *self_at);
static void bor_summary_w(IrFunc *callee, IrFunc *mod, uint64_t *wsh, uint64_t *wdp);

// ★ PAST THE CAP, THE SAFE ANSWER. A cap's answer past it is the conservative one for its
// own question; an accepted program never reaches a type cap, since types nest at most
// LAIN_TYPE_NEST_MAX levels by value (E100), a quarter of it.
static bool bor_holds_ref(const IrType *t, int depth) {
    if (!t) return false;
    if (depth > 64) return true;                             // it was `false` past 16 (hole 25)
    switch (t->kind) {
        case IRT_PTR: case IRT_SLICE: return true;
        case IRT_ARRAY: return bor_holds_ref(t->elem, depth + 1);
        case IRT_STRUCT: case IRT_SUM:
            for (int k = 0; k < t->n_fields; k++) if (bor_holds_ref(t->fields[k], depth + 1)) return true;
            return false;
        default: return false;
    }
}
static bool bor_can_hold_itself(const IrType *root, const IrType *t, int depth);
// ★ AN ARRAY IS GIVEN BY ITS ADDRESS (hole 99). Does operand o give its callee a reference that may end in a `to`? What
// holds one does. An array of numbers holds none, and the walks passed over it, but its place is what the callee gets:
// `return part(x.buf)` with `func part(b u8[4]) u8[] { return b[0..4] }` gave back a slice of a dead frame. It counts
// where the callee may hand on its own reference (`at`) and a `to` can hold a view of what lies in it.
static bool bor_gives(const IrValue *o, int ai, uint64_t at, const IrType *to) {
    if (!o || !o->type) return false;
    if (bor_holds_ref(o->type, 0)) return true;
    return o->type->kind == IRT_ARRAY && (ai >= 64 || ((at >> ai) & 1u)) && bor_can_hold_itself(o->type->elem, to, 0);
}
static void bor_vals_add_in(BorVals *L, IrValue *v, bool in) {
    if (!v) return;
    for (int k = 0; k < L->n; k++) if (L->v[k] == v) { L->in[k] = L->in[k] && in; return; }   // v itself says more
    if (L->n == L->cap) {
        L->cap = L->cap ? L->cap * 2 : 4;
        L->v = realloc(L->v, (size_t)L->cap * sizeof *L->v); L->in = realloc(L->in, (size_t)L->cap * sizeof *L->in);
    }
    L->in[L->n] = in; L->v[L->n++] = v;
}
static void bor_vals_add(BorVals *L, IrValue *v) { bor_vals_add_in(L, v, false); }
static void bor_tg_union(BorTargets *a, const BorTargets *b) {
    if (b->outliving) a->outliving = true;
    if (b->rodata) a->rodata = true;
    for (int k = 0; k < b->n; k++) {
        bool have = false;
        for (int j = 0; j < a->n; j++) if (a->slots[j] == b->slots[k]) have = true;
        if (have) continue;
        if (a->n == BOR_ESC_MAX_SLOTS) { a->outliving = true; continue; }   // too many: assume the worst
        a->slots[a->n++] = b->slots[k];
    }
}
// Which operand of a call holds argument 0 (an indirect call's op[0] is the callee).
static int bor_call_arg0(IrInstr *call) { return call->aux.callee ? 0 : 1; }
// Operand k of a call through a function value: does the value's type take it as a lent struct?
static bool bor_arrow_lends(const IrInstr *call, int k) {
    const IrType *ft = call->n_operands >= 1 && call->operands[0] ? call->operands[0]->type : NULL;
    if (ft && ft->kind == IRT_PTR) ft = ft->elem;
    const IrType *p = ft && ft->kind == IRT_FUNC && k >= 1 && k - 1 < ft->n_fields ? ft->fields[k - 1] : NULL;
    return ir_lent_struct(p);
}
// ★ A CALL THROUGH A FUNCTION VALUE WRITES NOTHING THROUGH A SHARED PARAMETER (fm1). The value's type says
// which are shared, and a shared parameter is read-only: `c(a[0..3], a[1..4])` with `a` immutable and a
// comparator in `c` was E009. *flat: those whose memory holds no reference either, so nothing is written
// through one. A struct that holds a raw pointer keeps its deep write: unsafe code may use it. A raw
// pointer argument is written through whatever its mode, as in a direct call.
static uint64_t bor_indirect_shared(const IrInstr *call, uint64_t *flat) {
    const IrType *ft = bor_call_type(call); uint64_t m = 0; *flat = 0;
    for (int k = 0; ft && k < ft->n_fields && k < 64; k++) {
        const IrType *pt = ft->fields[k];
        if (!pt || (pt->kind == IRT_PTR && pt->is_raw) || ir_fn_param_mode(ft, k) != IR_PMODE_SHARED) continue;
        m |= 1ull << k;
        bool ref = pt->kind == IRT_PTR || pt->kind == IRT_SLICE || pt->kind == IRT_ARRAY;
        if (!bor_holds_ref(ref ? pt->elem : pt, 0)) *flat |= 1ull << k;
    }
    return m;
}
// What a call through a function value writes: what its type lets C write, and what any function it can reach does, by its
// body, `unsafe` code in it included (fv1). By the type alone a struct that holds a slice was written through: `h(l)`, l a
// cursor over an immutable text, was E009.
static IrWriteFootprint vw_writes_of(IrFunc *mod, IrFunc *g);
static void bor_reached_w(IrFunc *mod, const IrInstr *call, uint64_t *wsh, uint64_t *wdp) {
    uint64_t flat; *wsh = *wdp = ~bor_indirect_shared(call, &flat);
    if (!bor_call_type(call)) return;
    const BorReach *r = bor_reaches(mod, call);
    if (r->exact) *wsh = *wdp = 0;
    // A recursion's summary says "all" (it is not solved yet); its footprint is, and says which referents are written.
    // What a parameter without a reference inside points on to is nothing.
    for (int t = 0; t < r->n; t++) { uint64_t a, b; bor_summary_w(r->fn[t], mod, &a, &b); *wsh |= a & vw_writes_of(mod, r->fn[t]); *wdp |= b & ~flat; }
}
// What it gives back and keeps. Where the function's names are seen, what those functions do. Else it keeps what a
// function of its type keeps (C is believed to keep nothing, as an extern called by name is), and may give back anything:
// C can put a function into a struct of ours whose result E131 did not ask about.
static void bor_reached_at(IrFunc *mod, const IrInstr *call, uint64_t *ret, uint64_t *keep, uint64_t *ret_at, uint64_t *keep_at, uint64_t *self_at) {
    *ret = *keep = *ret_at = *keep_at = *self_at = ~(uint64_t)0;
    if (!bor_call_type(call)) return;
    const BorReach *r = bor_reaches(mod, call);
    if (r->exact) *ret = *ret_at = 0;
    *keep = *keep_at = *self_at = 0;
    for (int t = 0; t < r->n; t++) {
        uint64_t a, b, c, d, e; bor_summary(r->fn[t], mod, &a, &b); bor_summary_at(r->fn[t], mod, &c, &d, &e);
        *ret |= a; *keep |= b; *ret_at |= c; *keep_at |= d; *self_at |= e;
    }
}
// The same of any call; `callee` is the function it names, or NULL.
static void bor_call_at(IrFunc *mod, const IrInstr *call, IrFunc *callee, uint64_t *ret, uint64_t *keep, uint64_t *ret_at, uint64_t *keep_at, uint64_t *self_at) {
    if (!callee) { bor_reached_at(mod, call, ret, keep, ret_at, keep_at, self_at); return; }
    bor_summary(callee, mod, ret, keep); bor_summary_at(callee, mod, ret_at, keep_at, self_at);
}
static IrFunc *bor_callee(BorEsc *E, IrInstr *call) {
    return call->aux.callee && E->mod ? ireff_find(E->mod, call->aux.callee) : NULL;
}
// The storage a pointer value may point into: local slots, or "outliving" (a parameter's, a
// call's, anything not followed). A cycle reads as outliving: the conservative answer.
static const BorTargets *bor_targets(BorEsc *E, IrValue *p) {
    static const BorTargets OUT = { 0, 2, true, false, {0} };
    if (!p || p->id < 0 || p->id >= E->nvar) return &OUT;
    BorTargets *T = &E->tg[p->id];
    if (T->state == 2) return T;
    if (T->state == 1) return &OUT;
    T->state = 1;
    BorTargets R; memset(&R, 0, sizeof R);
    IrInstr *d = E->def[p->id];
    if (!d) R.outliving = true;                                   // a parameter: the caller's
    else switch (d->op) {
        case IR_ALLOCA:
            if (d->data) R.outliving = R.rodata = true;           // read-only static data
            else { R.n = 1; R.slots[0] = p->id; }
            break;
        case IR_FIELD_PTR: case IR_ELEM_PTR: case IR_SLICE_DATA: case IR_MAKE_SLICE:
        case IR_SUBSLICE: case IR_CAST:
            bor_tg_union(&R, bor_targets(E, d->n_operands >= 1 ? d->operands[0] : NULL));
            break;
        case IR_LOAD: {                                           // the pointers stored there
            const BorTargets *at = bor_targets(E, d->n_operands >= 1 ? d->operands[0] : NULL);
            if (at->outliving) R.outliving = true;
            for (int k = 0; k < at->n; k++) {
                BorVals *L = &E->direct[at->slots[k]];
                for (int j = 0; j < L->n; j++) bor_tg_union(&R, bor_targets(E, L->v[j]));
            }
            break;
        }
        case IR_PHI:
            for (IrPhiArg *a = d->phi_args; a; a = a->next) bor_tg_union(&R, bor_targets(E, a->value));
            break;
        case IR_CALL: {                     // a returned reference points where its arguments do
            IrFunc *callee = bor_callee(E, d);
            uint64_t rm, km, ra, ka, sa;
            bor_call_at(E->mod, d, callee, &rm, &km, &ra, &ka, &sa);
            int a0 = bor_call_arg0(d);
            R.outliving = true;                                   // ...or somewhere it owns
            for (int k = a0; k < d->n_operands; k++)
                if (k - a0 >= 64 || ((rm >> (k - a0)) & 1u)) bor_tg_union(&R, bor_targets(E, d->operands[k]));
            break;
        }
        default: R.outliving = true; break;
    }
    R.state = 2; *T = R;
    return T;
}
// The address chain of a store, followed without loads: the slot it writes directly, or -1.
static int bor_direct_slot(BorEsc *E, IrValue *a) {
    for (int guard = 0; a && a->id >= 0 && a->id < E->nvar && guard < 1000; guard++) {
        IrInstr *d = E->def[a->id];
        if (!d) return -1;
        if (d->op == IR_ALLOCA) return d->data ? -1 : a->id;
        if (d->op != IR_FIELD_PTR && d->op != IR_ELEM_PTR) return -1;
        a = d->n_operands >= 1 ? d->operands[0] : NULL;
    }
    return -1;
}

static bool bor_is_ref(const IrType *t) {
    return t && (t->kind == IRT_PTR || t->kind == IRT_SLICE || t->kind == IRT_ARRAY);
}
// The parameters an address that leaves the frame may come from: storage the caller passed in.
// Anything not followed counts as every parameter (fail-closed for the summary).
static uint64_t bor_addr_params(BorEsc *E, IrValue *a, int depth) {
    if (!a || a->id < 0 || a->id >= E->nvar || depth > 64) return ~(uint64_t)0;
    IrInstr *d = E->def[a->id];
    if (!d) { int pi = E->pidx[a->id]; return pi < 0 ? 0 : pi < 64 ? (uint64_t)1 << pi : ~(uint64_t)0; }
    uint64_t m = 0;
    switch (d->op) {
        case IR_ALLOCA: return 0;                                 // the frame's, or static data
        case IR_FIELD_PTR: case IR_ELEM_PTR: case IR_SLICE_DATA: case IR_MAKE_SLICE:
        case IR_SUBSLICE: case IR_CAST:
            return bor_addr_params(E, d->n_operands >= 1 ? d->operands[0] : NULL, depth + 1);
        case IR_PHI:
            for (IrPhiArg *p = d->phi_args; p; p = p->next) m |= bor_addr_params(E, p->value, depth + 1);
            return m;
        case IR_LOAD: {                                           // a pointer held in memory
            const BorTargets *t = bor_targets(E, d->n_operands >= 1 ? d->operands[0] : NULL);
            for (int k = 0; k < t->n; k++) {
                BorVals *L = &E->direct[t->slots[k]];
                for (int j = 0; j < L->n; j++) m |= bor_addr_params(E, L->v[j], depth + 1);
            }
            if (t->outliving) m |= bor_addr_params(E, d->n_operands >= 1 ? d->operands[0] : NULL, depth + 1);
            return m;
        }
        case IR_CALL: {
            IrFunc *callee = bor_callee(E, d);
            uint64_t rm, km, ra, ka, sa;
            bor_call_at(E->mod, d, callee, &rm, &km, &ra, &ka, &sa);
            int a0 = bor_call_arg0(d);
            for (int k = a0; k < d->n_operands; k++)
                if (k - a0 >= 64 || ((rm >> (k - a0)) & 1u)) m |= bor_addr_params(E, d->operands[k], depth + 1);
            return m;
        }
        case IR_STR_CONST: case IR_CONST: return 0;
        default: return ~(uint64_t)0;
    }
}

// Where can the references that flow into v come from? Returns true if any roots in one of this
// function's locals, and adds the parameters any roots in to *params. *at gets those of them whose own
// reference it may be, and not only one that the place it names holds. With `in0`, the references asked
// about are those that the place v names holds.
static bool bor_walk(BorEsc *E, IrValue *v0, bool in0, uint64_t *params, uint64_t *at) {
    char *seen = calloc((size_t)E->nvar, 1);
    typedef struct { IrValue *v; bool in; } BorItem;
    BorItem *wl = malloc((size_t)(E->nvar > 0 ? E->nvar : 1) * 2 * sizeof *wl);
    if (!seen || !wl) { free(seen); free(wl); *params = *at = ~(uint64_t)0; return true; }
    int top = 0; bool local = false;
#define BOR_PUSH_IN(x, i_) do { IrValue *x_ = (x); bool in_ = (i_) && x_ && bor_is_ref(x_->type); \
        if (x_ && x_->id >= 0 && x_->id < E->nvar && !(seen[x_->id] & (in_ ? 2 : 1))) { seen[x_->id] |= in_ ? 2 : 1; wl[top++] = (BorItem){ x_, in_ }; } } while (0)
#define BOR_PUSH(x) BOR_PUSH_IN(x, false)
    BOR_PUSH_IN(v0, in0);
    while (top > 0) {
        BorItem it = wl[--top];
        IrValue *v = it.v;
        if (it.in) {                                              // what is stored in the place v names
            const BorTargets *t = bor_targets(E, v);
            for (int k = 0; k < t->n; k++) {
                BorVals *L = &E->stored[t->slots[k]];
                for (int j = 0; j < L->n; j++) BOR_PUSH_IN(L->v[j], L->in[j]);
            }
            // storage that outlives the frame holds what the caller put there: its parameters'
            // references (anything local stored there is a sink of its own)
            if (t->outliving) *params |= bor_addr_params(E, v, 0);
            continue;
        }
        IrInstr *d = E->def[v->id];
        if (!d) {                                                 // a parameter: the caller's
            int pi = E->pidx[v->id];
            if (pi >= 0) { uint64_t m = pi < 64 ? (uint64_t)1 << pi : ~(uint64_t)0; *params |= m; *at |= m; }
            continue;
        }
        switch (d->op) {
            case IR_ALLOCA: if (!d->data) local = true; break;
            // ★ AN ARRAY PAYLOAD IS THIS FRAME'S STORAGE (hole 60). An array value is its address, and
            // the one a payload has is inside the copy of the sum this function took apart, whatever
            // the sum came from: `case &u { A(b): return b[0..8] }` returned a slice of a dead frame,
            // in safe code. Any other payload is a value, and what it refers to came with the sum.
            case IR_SUM_PAYLOAD:
                if (v->type && v->type->kind == IRT_ARRAY) { local = true; break; }
                if (d->n_operands >= 1) BOR_PUSH(d->operands[0]);
                break;
            case IR_FIELD_PTR: case IR_ELEM_PTR: case IR_SLICE_DATA: case IR_MAKE_SLICE:
            case IR_SUBSLICE: case IR_CAST:
                if (d->n_operands >= 1) BOR_PUSH(d->operands[0]);
                break;
            case IR_PHI:
                for (IrPhiArg *a = d->phi_args; a; a = a->next) BOR_PUSH(a->value);
                break;
            case IR_LOAD:                                         // whatever was stored there
                if (d->n_operands >= 1 && d->operands[0] && bor_is_ref(d->operands[0]->type)) BOR_PUSH_IN(d->operands[0], true);
                else { *params = *at = ~(uint64_t)0; local = true; }
                break;
            case IR_STRUCT_NEW: case IR_SUM_NEW: {
                IrType *rt = d->result ? d->result->type : NULL;
                IrType *pl = rt && rt->kind == IRT_SUM && d->aux.sum.variant >= 0 && d->aux.sum.variant < rt->n_fields
                           ? rt->fields[d->aux.sum.variant] : rt;
                for (int k = 0; k < d->n_operands; k++) {
                    IrValue *o = d->operands[k];
                    IrType *ft = pl && (pl->kind == IRT_STRUCT || pl->kind == IRT_SUM) && k < pl->n_fields ? pl->fields[k] : NULL;
                    if (ft && ft->kind == IRT_ARRAY) {            // copied in: lends nothing, but
                        if (bor_holds_ref(ft->elem, 0)) BOR_PUSH_IN(o, true);   // the references it holds move
                        continue;
                    }
                    if (o && bor_holds_ref(o->type, 0)) BOR_PUSH(o);
                }
                break;
            }
            case IR_CALL: {
                IrFunc *callee = bor_callee(E, d);
                uint64_t rm, km, ra, ka, sa;
                bor_call_at(E->mod, d, callee, &rm, &km, &ra, &ka, &sa);
                int a0 = bor_call_arg0(d);
                for (int k = a0; k < d->n_operands; k++) {
                    int ai = k - a0;
                    if (ai < 64 && !((rm >> ai) & 1u)) continue;
                    if (bor_gives(d->operands[k], ai, ra, v->type)) BOR_PUSH_IN(d->operands[k], ai < 64 && !((ra >> ai) & 1u));
                }
                break;
            }
            case IR_CONST: case IR_STR_CONST: case IR_FUNC_REF: case IR_OPAQUE:
            case IR_SUM_TAG: case IR_SLICE_LEN: case IR_ICMP:
                break;
            default:                                              // anything else: its inputs
                for (int k = 0; k < d->n_operands; k++)
                    if (d->operands[k] && bor_holds_ref(d->operands[k]->type, 0)) BOR_PUSH(d->operands[k]);
                break;
        }
    }
#undef BOR_PUSH
#undef BOR_PUSH_IN
    free(seen); free(wl);
    return local;
}

// One pass over f: what each slot may hold, then the three sinks. With B it reports E010 for
// every reference to a local that reaches one; it always fills f's summary (*ret, *keep).
// The parameters a write through `a` changes: *sh those whose referent it writes, *dp those
// through which it reaches storage by a reference held inside them (a by-value aggregate's
// references, or one read out of a parameter's referent).
static void bor_write_params(BorEsc *E, IrValue *a, bool deep0, uint64_t *sh, uint64_t *dp) {
    char *seen = calloc((size_t)E->nvar * 2, 1);
    IrValue **wv = malloc((size_t)E->nvar * 2 * sizeof *wv); char *wd = malloc((size_t)E->nvar * 2);
    if (!seen || !wv || !wd) { free(seen); free(wv); free(wd); *sh = *dp = ~(uint64_t)0; return; }
    int top = 0;
#define BOR_WPUSH(x, dd) do { IrValue *x_ = (x); bool d_ = (dd); if (x_ && x_->id >= 0 && x_->id < E->nvar && !seen[x_->id * 2 + d_]) { seen[x_->id * 2 + d_] = 1; wv[top] = x_; wd[top++] = d_; } } while (0)
    BOR_WPUSH(a, deep0);
    while (top > 0) {
        --top; IrValue *v = wv[top]; bool deep = wd[top];
        IrInstr *d = E->def[v->id];
        if (!d) {
            int pi = E->pidx[v->id];
            if (pi < 0) continue;
            uint64_t bit = pi < 64 ? (uint64_t)1 << pi : ~(uint64_t)0;
            if (deep || !bor_is_ref(v->type)) *dp |= bit; else *sh |= bit;
            continue;
        }
        switch (d->op) {
            case IR_ALLOCA: break;                                // the frame's own storage
            case IR_FIELD_PTR: case IR_ELEM_PTR: case IR_SLICE_DATA: case IR_MAKE_SLICE:
            case IR_SUBSLICE: case IR_CAST: case IR_SUM_PAYLOAD:
                if (d->n_operands >= 1) BOR_WPUSH(d->operands[0], deep);
                break;
            case IR_PHI:
                for (IrPhiArg *p = d->phi_args; p; p = p->next) BOR_WPUSH(p->value, deep);
                break;
            case IR_LOAD: {                    // a copy of what was stored, or a reference read
                const BorTargets *t = bor_targets(E, d->n_operands >= 1 ? d->operands[0] : NULL);
                for (int k = 0; k < t->n; k++) {               // out of the caller's storage
                    BorVals *L = &E->stored[t->slots[k]];
                    for (int j = 0; j < L->n; j++) BOR_WPUSH(L->v[j], deep);
                }
                if (t->outliving && d->n_operands >= 1) BOR_WPUSH(d->operands[0], true);
                break;
            }
            case IR_CALL: {
                IrFunc *callee = bor_callee(E, d);
                uint64_t rm, km, ra, ka, sa;
                bor_call_at(E->mod, d, callee, &rm, &km, &ra, &ka, &sa);
                int a0 = bor_call_arg0(d);
                for (int k = a0; k < d->n_operands; k++)
                    if (k - a0 >= 64 || ((rm >> (k - a0)) & 1u)) BOR_WPUSH(d->operands[k], deep);
                break;
            }
            case IR_CONST: case IR_STR_CONST: case IR_FUNC_REF: case IR_OPAQUE:
            case IR_SUM_TAG: case IR_SLICE_LEN: case IR_ICMP:
                break;
            default:
                for (int k = 0; k < d->n_operands; k++)
                    if (d->operands[k] && bor_holds_ref(d->operands[k]->type, 0)) BOR_WPUSH(d->operands[k], deep);
                break;
        }
    }
#undef BOR_WPUSH
    free(seen); free(wv); free(wd);
}
static int32_t bor_slot_seal(BorEsc *E, int slot) {
    IrInstr *d = (slot >= 0 && slot < E->nvar) ? E->def[slot] : NULL;
    return d && d->op == IR_ALLOCA ? d->seal : 0;
}
// Does a write through a reference HELD in or by v (not v's own referent) reach immutable
// storage whose seal is not `own`?
static bool bor_deep_hits_seal(BorEsc *E, IrValue *v, int32_t own) {
    char *seen = calloc((size_t)E->nvar, 1);
    IrValue **wl = malloc((size_t)(E->nvar > 0 ? E->nvar : 1) * sizeof *wl);
    if (!seen || !wl) { free(seen); free(wl); return true; }
    int top = 0; bool hit = false;
#define BOR_DPUSH(x) do { IrValue *x_ = (x); if (x_ && x_->id >= 0 && x_->id < E->nvar && !seen[x_->id] && bor_holds_ref(x_->type, 0)) { seen[x_->id] = 1; wl[top++] = x_; } } while (0)
    if (bor_is_ref(v->type)) {                                   // what its referent holds
        const BorTargets *t = bor_targets(E, v);
        for (int s = 0; s < t->n; s++) { BorVals *L = &E->stored[t->slots[s]]; for (int j = 0; j < L->n; j++) BOR_DPUSH(L->v[j]); }
    } else BOR_DPUSH(v);
    while (top > 0 && !hit) {
        IrValue *x = wl[--top];
        if (bor_is_ref(x->type)) {                               // a reference: where it points,
            const BorTargets *t = bor_targets(E, x);             // and what is held there
            if (t->rodata) { hit = true; break; }
            for (int s = 0; s < t->n; s++) {
                int32_t sl = bor_slot_seal(E, t->slots[s]);
                if (sl && sl != own) { hit = true; break; }
                BorVals *L = &E->stored[t->slots[s]]; for (int j = 0; j < L->n; j++) BOR_DPUSH(L->v[j]);
            }
            continue;
        }
        IrInstr *d = E->def[x->id];                              // an aggregate: its references
        if (!d) continue;
        switch (d->op) {
            case IR_LOAD: {
                const BorTargets *t = bor_targets(E, d->n_operands >= 1 ? d->operands[0] : NULL);
                for (int s = 0; s < t->n; s++) { BorVals *L = &E->stored[t->slots[s]]; for (int j = 0; j < L->n; j++) BOR_DPUSH(L->v[j]); }
                break;
            }
            case IR_PHI: for (IrPhiArg *p = d->phi_args; p; p = p->next) BOR_DPUSH(p->value); break;
            case IR_CALL: {
                IrFunc *callee = bor_callee(E, d);
                uint64_t rm, km, ra, ka, sa;
                bor_call_at(E->mod, d, callee, &rm, &km, &ra, &ka, &sa);
                int a0 = bor_call_arg0(d);
                for (int k = a0; k < d->n_operands; k++)
                    if (k - a0 >= 64 || ((rm >> (k - a0)) & 1u)) BOR_DPUSH(d->operands[k]);
                break;
            }
            default: for (int k = 0; k < d->n_operands; k++) BOR_DPUSH(d->operands[k]); break;
        }
    }
#undef BOR_DPUSH
    free(seen); free(wl);
    return hit;
}

// Can a place of type t hold a reference to a part of itself? Only when a reference in it is to a type that lies in
// it too: `{ a u8[4], s u8[] }` can, `{ s u8[], at usize }` cannot. Asked where nothing is known of the callee.
static bool bor_lies_in(const IrType *t, const IrType *want, int depth) {
    if (!t || !want || depth > 64) return true;
    if (t->kind == want->kind)
        switch (t->kind) {
            case IRT_INT: if (t->bits == want->bits) return true; break;
            case IRT_FLOAT: if (t->float_bits == want->float_bits) return true; break;
            case IRT_STRUCT: case IRT_SUM:
                if (!t->sname || !want->sname || (t->sname->length == want->sname->length && !memcmp(t->sname->name, want->sname->name, (size_t)t->sname->length))) return true;
                break;
            default: return true;
        }
    if (t->kind == IRT_ARRAY || t->kind == IRT_VECTOR) return bor_lies_in(t->elem, want, depth + 1);
    if (t->kind != IRT_STRUCT && t->kind != IRT_SUM) return false;
    if (t->n_fields > 0 && !t->fields) return true;
    for (int k = 0; k < t->n_fields; k++) if (t->fields[k] && bor_lies_in(t->fields[k], want, depth + 1)) return true;
    return false;
}
static bool bor_can_hold_itself(const IrType *root, const IrType *t, int depth) {
    if (!t) return false;
    if (depth > 64) return true;
    switch (t->kind) {
        case IRT_PTR: case IRT_SLICE: return bor_lies_in(root, t->elem, 0);
        case IRT_ARRAY: case IRT_VECTOR: return bor_can_hold_itself(root, t->elem, depth + 1);
        case IRT_STRUCT: case IRT_SUM:
            if (t->n_fields > 0 && !t->fields) return true;
            for (int k = 0; k < t->n_fields; k++) if (bor_can_hold_itself(root, t->fields[k], depth + 1)) return true;
            return false;
        default: return false;
    }
}
// May the call store operand k's own address in operand k's own place? The summary says so, of the function named or of
// those a value can be. Where none is known yet (`!~sa`, a recursion), a value's type says what is only lent (fm1).
static bool bor_stores_own(const IrInstr *call, int k, int ak, uint64_t sa) {
    if (ak < 64 && !((sa >> ak) & 1u)) return false;
    uint64_t flat;
    return call->aux.callee || ~sa || !(bor_arrow_lends(call, k) || (ak < 64 && ((bor_indirect_shared(call, &flat) >> ak) & 1u)));
}
// The parameters in whose place the call may store operand j: those named by the other operands it writes, and by j when
// the callee stores j's own reference in j's own place. `h(var x.v, x.buf[0..4])` may leave a slice of x in x. Of a
// callee not known (`!~sa`) the types say what a place can hold: `h(var x)`, x a `T { s u8[], k i32 }`, no slice of x.
static uint64_t bor_kept_in(BorEsc *E, IrInstr *call, int j, uint64_t w, uint64_t sa) {
    int a0 = bor_call_arg0(call); uint64_t m = 0;
    const IrType *jt = call->operands[j]->type, *of = bor_is_ref(jt) ? jt->elem : NULL;
    bool typed = !~sa || !bor_holds_ref(jt, 0);
    for (int k = a0; k < call->n_operands; k++) {
        IrValue *dst = call->operands[k]; int ak = k - a0;
        if (!dst || !bor_is_ref(dst->type) || (ak < 64 && !((w >> ak) & 1u)) || !bor_targets(E, dst)->outliving) continue;
        if (k == j && !bor_stores_own(call, j, ak, sa)) continue;
        if (typed && !bor_can_hold_itself(of, dst->type->elem, 0)) continue;
        m |= bor_addr_params(E, dst, 0);
    }
    return m;
}
static void bor_escape_pass(Borrow *B, IrFunc *f, IrFunc *mod, BorSum *S) {
    uint64_t *ret = &S->ret, *keep = &S->keep, *wsh = &S->wsh, *wdp = &S->wdp;
    *ret = *keep = *wsh = *wdp = 0; S->ret_at = S->keep_at = S->self_at = 0;
    BorEsc E; memset(&E, 0, sizeof E);
    E.f = f; E.mod = mod; E.nvar = f->next_value_id > 0 ? f->next_value_id : 1;
    E.def = calloc((size_t)E.nvar, sizeof *E.def);
    E.pidx = malloc((size_t)E.nvar * sizeof *E.pidx);
    E.tg = calloc((size_t)E.nvar, sizeof *E.tg);
    E.direct = calloc((size_t)E.nvar, sizeof *E.direct);
    E.stored = calloc((size_t)E.nvar, sizeof *E.stored);
    if (!E.def || !E.pidx || !E.tg || !E.direct || !E.stored) { *ret = *keep = *wsh = *wdp = S->ret_at = S->keep_at = S->self_at = ~(uint64_t)0; goto done; }
    for (int k = 0; k < E.nvar; k++) E.pidx[k] = -1;
    { int pi = 0;
      for (IrParam *p = f->params; p; p = p->next, pi++)
          if (p->value && p->value->id >= 0 && p->value->id < E.nvar) E.pidx[p->value->id] = pi; }
    for (IrBlock *b = f->blocks; b; b = b->next) {
        for (IrInstr *i = b->phis; i; i = i->next) if (i->result && i->result->id < E.nvar) E.def[i->result->id] = i;
        for (IrInstr *i = b->instrs; i; i = i->next) if (i->result && i->result->id < E.nvar) E.def[i->result->id] = i;
    }
    // what each slot holds: direct stores first (bor_targets reads them), then the rest
    for (IrBlock *b = f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next)
            if (i->op == IR_STORE && i->n_operands >= 2) {
                int s = bor_direct_slot(&E, i->operands[0]);
                if (s >= 0) bor_vals_add(&E.direct[s], i->operands[1]);
            }
    for (IrBlock *b = f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next) {
            if (i->op == IR_STORE && i->n_operands >= 2) {
                IrValue *val = i->operands[1];
                if (!val || !bor_holds_ref(val->type, 0)) continue;
                const BorTargets *t = bor_targets(&E, i->operands[0]);
                for (int k = 0; k < t->n; k++) bor_vals_add(&E.stored[t->slots[k]], val);
            } else if (i->op == IR_CALL) {
                // A callee may store any reference it keeps into storage another argument
                // reaches: a slot passed by address may come back holding it.
                IrFunc *callee = bor_callee(&E, i);
                uint64_t rm, km, ra, ka, sa;
                bor_call_at(mod, i, callee, &rm, &km, &ra, &ka, &sa);
                int a0 = bor_call_arg0(i);
                for (int k = a0; k < i->n_operands; k++) {
                    IrValue *dst = i->operands[k];
                    if (!dst || !dst->type || (dst->type->kind != IRT_PTR && dst->type->kind != IRT_SLICE && dst->type->kind != IRT_ARRAY)) continue;
                    const BorTargets *t = bor_targets(&E, dst);
                    for (int s = 0; s < t->n; s++)
                        for (int j = a0; j < i->n_operands; j++) {
                            int aj = j - a0;
                            if (j == k) {                         // its own address, into its own place
                                if (bor_stores_own(i, k, aj, sa) && (~sa || bor_can_hold_itself(dst->type->elem, dst->type->elem, 0))) bor_vals_add(&E.stored[t->slots[s]], dst);
                                continue;
                            }
                            if (aj < 64 && !((km >> aj) & 1u)) continue;
                            if (bor_gives(i->operands[j], aj, ka, dst->type->elem)) bor_vals_add_in(&E.stored[t->slots[s]], i->operands[j], aj < 64 && !((ka >> aj) & 1u));
                        }
                }
            }
        }
    // the sinks
    for (IrBlock *b = f->blocks; b; b = b->next) {
        for (IrInstr *i = b->instrs; i; i = i->next) {
            // E009: what this instruction writes, for the summary, and whether it reaches
            // immutable storage from outside the seal that initialises it
            if (i->op == IR_STORE && i->n_operands >= 2) {
                bor_write_params(&E, i->operands[0], false, wsh, wdp);
                const BorTargets *t = bor_targets(&E, i->operands[0]);
                bool hit = t->rodata;
                for (int s = 0; !hit && s < t->n; s++) {
                    int32_t sl = bor_slot_seal(&E, t->slots[s]);
                    if (sl && sl != i->seal) hit = true;
                }
                if (B && hit) bor_add(B, i->line, i->col, 9);
            } else if (i->op == IR_CALL) {
                IrFunc *callee = bor_callee(&E, i);
                uint64_t ws = ~(uint64_t)0, wd = ~(uint64_t)0;
                if (callee) bor_summary_w(callee, mod, &ws, &wd);
                else if (!i->aux.callee) bor_reached_w(mod, i, &ws, &wd);
                int a0 = bor_call_arg0(i);
                bool reported = false;
                for (int k = a0; k < i->n_operands; k++) {
                    IrValue *a = i->operands[k]; int ak = k - a0;
                    if (!a) continue;
                    bool sh = ak >= 64 || ((ws >> ak) & 1u), dp = ak >= 64 || ((wd >> ak) & 1u);
                    if (sh) bor_write_params(&E, a, false, wsh, wdp);
                    if (dp) bor_write_params(&E, a, true, wsh, wdp);
                    // ee32cee reports an immutable array passed straight to a writing parameter
                    if (!B || reported || (ak < 64 && ((i->ro_args >> ak) & 1u))) continue;
                    if (sh && bor_is_ref(a->type)) {
                        const BorTargets *t = bor_targets(&E, a);
                        if (t->rodata) { bor_add(B, i->line, i->col, 9); reported = true; }
                        for (int s = 0; s < t->n && !reported; s++) {
                            int32_t sl = bor_slot_seal(&E, t->slots[s]);
                            if (sl && sl != i->seal) { bor_add(B, i->line, i->col, 9); reported = true; }
                        }
                    }
                    if (dp && !reported && bor_holds_ref(a->type, 0) && bor_deep_hits_seal(&E, a, i->seal)) {
                        bor_add(B, i->line, i->col, 9); reported = true;
                    }
                }
            }
            if (i->op == IR_STORE && i->n_operands >= 2) {        // into storage the caller owns
                IrValue *val = i->operands[1];
                if (!val || !bor_holds_ref(val->type, 0)) continue;
                if (!bor_targets(&E, i->operands[0])->outliving) continue;
                uint64_t pm = 0, pa = 0;
                if (bor_walk(&E, val, false, &pm, &pa) && B) bor_add(B, i->line, i->col, 10);
                *keep |= pm; S->keep_at |= pa; S->self_at |= pa & bor_addr_params(&E, i->operands[0], 0);
            } else if (i->op == IR_CALL) {                        // kept by a callee beside it
                IrFunc *callee = bor_callee(&E, i);
                uint64_t rm, km, ra, ka, sa;
                bor_call_at(mod, i, callee, &rm, &km, &ra, &ka, &sa);
                int a0 = bor_call_arg0(i);
                bool outliving_dst = false; uint64_t outs = 0;    // the operands naming such places
                uint64_t ws = ~(uint64_t)0, wd = ~(uint64_t)0;
                if (callee) bor_summary_w(callee, mod, &ws, &wd);
                else if (!i->aux.callee) bor_reached_w(mod, i, &ws, &wd);
                for (int k = a0; k < i->n_operands; k++) {
                    IrValue *dst = i->operands[k]; int ak = k - a0;
                    if (!dst || !dst->type) continue;
                    // An array or a slice counts when an element can hold a reference and the callee writes there:
                    // `put(var os, t[0..2])` left a slice of this frame in the caller's array (only a pointer was asked).
                    if ((dst->type->kind == IRT_SLICE || dst->type->kind == IRT_ARRAY) &&
                        (!bor_holds_ref(dst->type->elem, 0) || (ak < 64 && !(((ws | wd) >> ak) & 1u)))) continue;
                    if (bor_is_ref(dst->type) && bor_targets(&E, dst)->outliving) { outliving_dst = true; outs |= (uint64_t)1 << (ak < 63 ? ak : 63); }
                }
                if (!outliving_dst) continue;
                bool reported = false;
                for (int j = a0; j < i->n_operands; j++) {
                    int aj = j - a0;
                    if (aj < 64 && !((km >> aj) & 1u)) continue;
                    IrValue *a = i->operands[j];
                    bool given = false;
                    for (int k = a0; k < i->n_operands && !given; k++)
                        given = k != j && ((outs >> (k - a0 < 63 ? k - a0 : 63)) & 1u) && bor_is_ref(i->operands[k]->type) && bor_gives(a, aj, ka, i->operands[k]->type->elem);
                    if (!given && (!a || !bor_holds_ref(a->type, 0))) continue;
                    uint64_t pm = 0, pa = 0;
                    if (bor_walk(&E, a, aj < 64 && !((ka >> aj) & 1u), &pm, &pa) && B && !reported) { bor_add(B, i->line, i->col, 10); reported = true; }
                    *keep |= pm; S->keep_at |= pa;
                    if (pa) S->self_at |= pa & bor_kept_in(&E, i, j, ws | wd, sa);
                }
            }
        }
        if (b->term.kind == IR_TERM_RET && b->term.cond) {        // returned
            IrValue *rv = b->term.cond;
            if (!bor_holds_ref(rv->type, 0)) continue;
            uint64_t pm = 0, pa = 0;
            if (bor_walk(&E, rv, false, &pm, &pa) && B)           // reported at the `return`
                bor_add(B, b->term.line ? b->term.line : rv->line, b->term.line ? b->term.col : rv->col, 10);
            *ret |= pm; *keep |= pm; S->ret_at |= pa; S->keep_at |= pa;
        }
    }
done:
    for (int k = 0; k < E.nvar; k++) {
        if (E.direct) { free(E.direct[k].v); free(E.direct[k].in); }
        if (E.stored) { free(E.stored[k].v); free(E.stored[k].in); }
    }
    free(E.def); free(E.pidx); free(E.tg); free(E.direct); free(E.stored);
}

static int bor_sum_index(const IrFunc *f) {
    for (int k = 0; k < bor_nsums; k++) if (bor_sums[k].f == f) return k;
    return -1;
}
// ★ THE FUNCTIONS THAT CALL EACH OTHER ARE SOLVED TOGETHER. f gets the next entry, then every function it calls
// and has none. The result is the lowest entry still open (state 1) that f reaches: when that is its own, the open
// entries from it on are one group, whose calls out of it are all answered. From "nothing", each pass over a body
// reads what its group is known to do so far and adds what it finds. It ends when a pass over the whole group adds
// nothing, and then the masks hold for every run: a run's calls nest to a finite depth, and by induction on that
// depth no call does more than its mask says. Nothing is closed (state 2) before that (ft1). A function that is in
// no cycle needs one pass.
static int bor_sum_visit(IrFunc *f, IrFunc *mod) {
    int me = bor_nsums++, low = me; bool again = false;
    memset(&bor_sums[me], 0, sizeof bor_sums[me]);
    bor_sums[me].f = f; bor_sums[me].state = 1;
    for (IrBlock *b = f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next) {
            IrFunc *g = i->op == IR_CALL && i->aux.callee ? ireff_find(mod, i->aux.callee) : NULL;
            if (!g || g->is_extern) continue;
            int k = bor_sum_index(g);
            if (k >= 0 && bor_sums[k].state == 2) continue;
            if (k < 0) {
                if (bor_nsums == BOR_SUM_MAX) continue;           // no entry: it may do everything
                k = bor_sum_visit(g, mod);
            }
            if (k <= me) again = true;                            // f is in a cycle
            if (k < low) low = k;
        }
    if (low < me) return low;
    do {
        bool grew = false;
        for (int k = me; k < bor_nsums; k++) {
            BorSum *s = &bor_sums[k];
            if (s->state == 2) continue;
            BorSum n; bor_escape_pass(NULL, s->f, mod, &n);
#define BOR_JOIN(m) (grew = grew || (n.m & ~s->m), s->m |= n.m)
            BOR_JOIN(ret); BOR_JOIN(keep); BOR_JOIN(wsh); BOR_JOIN(wdp); BOR_JOIN(ret_at); BOR_JOIN(keep_at); BOR_JOIN(self_at);
#undef BOR_JOIN
        }
        again = again && grew;
    } while (again);
    for (int k = me; k < bor_nsums; k++) bor_sums[k].state = 2;
    return me;
}
// The entry of a function with a body, or NULL past the cap: it may do everything.
static const BorSum *bor_sum_of(IrFunc *f, IrFunc *mod) {
    if (mod != bor_sums_mod) { bor_nsums = 0; bor_sums_mod = mod; }
    int k = bor_sum_index(f);
    if (k < 0 && bor_nsums < BOR_SUM_MAX) { k = bor_nsums; bor_sum_visit(f, mod); }
    return k < 0 ? NULL : &bor_sums[k];
}

static void bor_summary(IrFunc *callee, IrFunc *mod, uint64_t *ret, uint64_t *keep) {
    *ret = *keep = ~(uint64_t)0;
    if (!callee) return;
    if (callee->is_extern) {
        *ret = *keep = ir_ret_is_borrow(callee) ? bor_ret_borrow_mask(callee) : 0;
        return;
    }
    const BorSum *s = bor_sum_of(callee, mod);
    if (s) { *ret = s->ret; *keep = s->keep; }
}
// Of those, the parameters whose OWN reference is meant (BorSum), and those whose own may be stored. An extern is
// believed to store none (spec 17).
static void bor_summary_at(IrFunc *callee, IrFunc *mod, uint64_t *ret_at, uint64_t *keep_at, uint64_t *self_at) {
    *ret_at = *keep_at = *self_at = ~(uint64_t)0;
    if (!callee) return;
    uint64_t r, kp;
    bor_summary(callee, mod, &r, &kp);                            // fills the memo entry
    if (callee->is_extern) { *ret_at = r; *keep_at = kp; *self_at = 0; return; }
    const BorSum *s = bor_sum_of(callee, mod);
    if (s) { *ret_at = s->ret_at; *keep_at = s->keep_at; *self_at = s->self_at; }
}
// What a callee writes through its parameters. An extern is believed by its TYPES: a `*var T`,
// an array or a slice parameter (an output reference) may be written, through anything it
// reaches; a `*T` may not.
static void bor_summary_w(IrFunc *callee, IrFunc *mod, uint64_t *wsh, uint64_t *wdp) {
    *wsh = *wdp = ~(uint64_t)0;
    if (!callee) return;
    if (callee->is_extern) {
        uint64_t m = 0; int k = 0;
        for (IrParam *p = callee->params; p; p = p->next, k++) {
            IrType *t = p->value ? p->value->type : NULL;
            if (k < 64 && t && ((t->kind == IRT_PTR && t->ptr_mut) || t->kind == IRT_ARRAY || t->kind == IRT_SLICE))
                m |= (uint64_t)1 << k;
        }
        *wsh = *wdp = m;
        return;
    }
    const BorSum *s = bor_sum_of(callee, mod);
    if (s) { *wsh = s->wsh; *wdp = s->wdp; }
}

static void bor_check_escapes(Borrow *B, IrFunc *f, IrFunc *mod) {
    BorSum S;
    bor_escape_pass(B, f, mod, &S);
}

// ── AN ARGUMENT LENT AS SHARED IS TAKEN BEFORE THE ONES AFTER IT ───────────────────────────
// `two(b, bump(var b) +% 0)` hands `two` the address of b, and then bump changes b: `two` reads a value the
// argument never had when it was written. bor_check_call sees it only where the later argument IS the call,
// so the lowering states the loan (IR_BORROW, `until` the call) and no instruction from there to the call may
// change what it lends. A `var` argument is only reserved: `v.push(v.pop() +% 1)` is legal. A scalar is a
// copy, and is no loan. One path does not count: the one that leaves before the call (`try`).
static bool bor_holds_instr(const IrBlock *b, const IrInstr *x) {
    for (const IrInstr *i = b->instrs; i; i = i->next) if (i == x) return true;
    return false;
}
// Does `o` change one of the places `src`? The place it changes, or NULL.
static const IrPlace *bor_changes(Borrow *B, IrFunc *mod, IrInstr *o, const BorPlaces *src) {
    if (o->ghost) return NULL;
    if (o->op == IR_STORE && o->n_operands >= 1 && o->operands[0]) {
        IrPlace t = ir_place_of(B->def, B->nvar, o->operands[0]);
        for (int k = 0; k < src->n; k++) if (ir_place_overlaps(&src->p[k], &t)) return &src->p[k];
    }
    IrFunc *g = o->op == IR_CALL ? bor_call_target(mod, o) : NULL;
    const IrPlace *hit = NULL;
    for (int a = 0; g && a < o->n_operands && !hit; a++) {
        BorPlaces p = {0}; bool m, arr, mv;
        IrValue *arg = o->operands[a];                         // `read(0, &a[0] as *var u8, n)` names a's address too
        for (IrInstr *d = arg && arg->id >= 0 && arg->id < B->nvar ? B->def[arg->id] : NULL;
             d && d->op == IR_CAST && d->n_operands && d->operands[0]->type && d->operands[0]->type->kind == IRT_PTR;
             d = arg->id >= 0 && arg->id < B->nvar ? B->def[arg->id] : NULL) arg = d->operands[0];
        if (bor_arg_loans(B, o, g, a, arg, &p, &m, &arr, &mv) && m && !bor_extern_copies(B, g, a, arg))
            for (int k = 0; k < src->n && !hit; k++) if (bor_places_overlap(&p, &src->p[k])) hit = &src->p[k];
        free(p.p);
    }
    return hit;
}
static IrName *bor_base_name(Borrow *B, const IrPlace *p) {
    if (p->base_id >= 0 && p->base_id < B->nvar && B->def[p->base_id]) return B->def[p->base_id]->result->src_name;
    for (IrParam *q = B->f->params; q; q = q->next) if (q->value && q->value->id == p->base_id) return q->value->src_name;
    return NULL;
}
static void bor_check_earlier(Borrow *B, IrFunc *mod, IrFunc *f, VraDisjoint *D) {
    for (IrBlock *sb = f->blocks; sb; sb = sb->next)
    for (IrInstr *si = sb->instrs; si; si = si->next) {
        if (si->op != IR_BORROW || !si->until || si->ghost) continue;
        IrInstr *call = si->until;
        int told = -1;                                         // bor_check_call refused this call already: an
        for (int k = 0; k < B->nfinds && told < 0; k++)        // E004 of its own gets the reason, E008 and E139 stay
            if (B->finds[k].line == call->line && B->finds[k].col == call->col) told = k;
        BorPlaces src = {0};
        if ((told >= 0 && (B->finds[told].code != 4 || B->finds[told].view)) || !bor_arg_places(B, si->operands[0], &src)) { free(src.p); continue; }
        // the blocks from which the call is still reached, this loan not taken again on the way
        size_t nb = (size_t)(f->next_block_id > 0 ? f->next_block_id : 1);
        bool *ends = calloc(nb, sizeof *ends), *seen = calloc(nb, sizeof *seen);
        IrBlock **work = malloc(nb * sizeof *work), *s[3];
        if (!ends || !seen || !work) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
        for (IrBlock *b = f->blocks; b; b = b->next) ends[b->id] = bor_holds_instr(b, call);
        for (bool more = true; more; ) {
            more = false;
            for (IrBlock *b = f->blocks; b; b = b->next) {
                if (ends[b->id] || b == sb) continue;
                for (int n = bor_succs(b, s); n-- > 0; ) if (ends[s[n]->id]) ends[b->id] = more = true;
            }
        }
        int nw = 0; bool done = false;
        for (IrBlock *b = sb; b && !done; b = nw ? work[--nw] : NULL) {
            bool ended = false;
            for (IrInstr *o = b == sb ? si->next : b->instrs; o && !done && !ended; o = o->next) {
                if (o == call) { ended = true; break; }
                if (D) { D->blk = b; D->at = o; }
                const IrPlace *p = bor_changes(B, mod, o, &src);
                if (!p) continue;
                if (told < 0) { bor_add(B, o->line, o->col, 4); told = B->nfinds - 1; }
                BorrowFinding *fi = &B->finds[told];
                fi->line = o->line; fi->col = o->col;
                fi->view = 6; fi->owner = bor_base_name(B, p); done = true;
            }
            if (ended) continue;
            for (int n = bor_succs(b, s); n-- > 0; )
                if (ends[s[n]->id] && s[n] != sb && !seen[s[n]->id]) { seen[s[n]->id] = true; work[nw++] = s[n]; }
        }
        free(ends); free(seen); free(work); free(src.p);
    }
}

#include "cover.h"        // a loop that passes every index
#include "view.h"         // a slice is a borrow of what it views

static Borrow *borrow_analyze_mod(IrFunc *f, IrFunc *mod) {
    Borrow *B = calloc(1,sizeof *B); B->f=f;
    bor_prov_mod = mod;                                       // origins are followed through calls
    B->nvar = f->next_value_id>0?f->next_value_id:1;
    B->def = calloc(B->nvar,sizeof(IrInstr*));
    for (IrBlock *b=f->blocks;b;b=b->next)
        for (IrInstr *i=b->instrs;i;i=i->next) if (i->result) B->def[i->result->id]=i;
    bor_check_escapes(B, f, mod);                             // E010: returns, stores, calls
    // phase A2: loans that outlive their statement
    if (mod) bor_check_regions(B, mod, f);
    // Scoped loans stated by a construct (`case &x`). Unlike the other phases this does NOT
    // require a module: a write conflicting with a scoped borrow is visible in one function.
    bor_check_scoped(B, mod, f);
    // phase A: conflicting co-argument borrows at each call.
    //
    // ★ Phase D is active here: the numeric domain answers `a[i]` vs `a[j]`. The conflict
    // rule stays conservative by DEFAULT (unknown indices ⇒ assume overlap, which is what
    // catches `f(var a[i], var a[i])`), and the octagon only ever REMOVES a conflict it can
    // prove is not one. The query needs a POINT — the octagon state is per-block — so the
    // block and instruction are set before each call is examined.
    // F1: an `in <param>` that claims less than the body actually borrows. Asking for the mask
    // is what computes this, so the query has to happen before the report.
    if (ir_ret_is_borrow(f)) { (void)bor_ret_borrow_mask(f);
        if (f->ret_borrow_annot_wrong) bor_add(B, 0, 0, 11); }
    if (mod) {
        bor_loan_mod = mod;
        VraDisjoint *D = vra_disjoint_open(f);
        for (IrBlock *b=f->blocks;b;b=b->next)
            for (IrInstr *i=b->instrs;i;i=i->next)
                if (i->op==IR_CALL) {
                    if (D) { D->blk = b; D->at = i; }
                    bor_check_call(B, mod, i);
                }
        bor_check_earlier(B, mod, f, D);
        vra_disjoint_close(D);
        bor_loan_mod = NULL;
        bor_check_views(B, mod, f);
    }
    bor_prov_mod = NULL;
    return B;
}
static void borrow_free(Borrow *B){ if(!B)return; free(B->def); free(B->finds); free(B); }

#endif // LAIN_BORROW_H
