// src/analysis/definite_init.h — DEFINITE ASSIGNMENT (Stage III item 3.0).
//
// The analysis the plan had MISSED: the old linearity.h quietly implements it alongside
// ownership (E005 use-of-uninitialized, E019 partial-init), so "port linearity" silently
// meant porting two analyses. The C1 gate exposed it as 15 tracked divergences.
//
// Forward MUST-init dataflow over the CFG, on the shared place lattice (ir/place.h):
//   • a local alloca starts UNINITIALISED; parameters are initialised by definition
//   • a STORE to a place initialises it (whole, or one field)
//   • a struct whose every field is initialised becomes wholly initialised
//   • a READ of a place that is not initialised on EVERY path is an error
// Merge at a join is INTERSECTION — initialised only if initialised on all incoming paths,
// which is the sound direction (a value initialised on just one branch is not safe to read).
//
//   E005  read of an uninitialised place
//   E019  read of a partially-initialised aggregate (some fields written, not all)
//
// Sovereign: reads only ir.h + place.h. No AST.
#ifndef LAIN_DEFINITE_INIT_H
#define LAIN_DEFINITE_INIT_H

#include "../ir/ir.h"
#include "../ir/place.h"

// The module, for looking up a callee's parameter conventions. Set by `di_analyze_mod`; NULL
// when the caller has no module to give, in which case the shared-borrow read rule below
// simply does not fire — fail-open for a PRECISION rule, and the legacy engine still covers
// the case until the split is complete. (borrow.h has carried the same handle for the same
// reason since the co-argument aliasing check needed it.)
static IrFunc *di_mod = NULL;
static IrFunc *di_find_func(const IrName *n) {
    if (!n || !di_mod) return NULL;
    for (IrFunc *g=di_mod; g; g=g->next)
        if (g->name && g->name->length==n->length
            && memcmp(g->name->name, n->name, (size_t)n->length)==0) return g;
    return NULL;
}

// The declared type of the parameter that operand `k` of a call meets. A named callee declares it, a
// call through a function value reads it from the value's type (operand 0 is the function itself,
// the arguments follow). NULL for that operand, a variadic extra and an unknown target.
static IrType *di_param_type(const IrInstr *call, int k) {
    if (call->aux.callee) {
        IrFunc *g = di_find_func(call->aux.callee);
        IrParam *p = g ? g->params : NULL;
        for (int i = 0; p && i < k; i++) p = p->next;
        return (p && p->value) ? p->value->type : NULL;
    }
    IrType *ft = (k >= 1 && call->operands[0]) ? call->operands[0]->type : NULL;
    if (ft && ft->kind == IRT_PTR) ft = ft->elem;
    return (ft && ft->kind == IRT_FUNC && k - 1 < ft->n_fields) ? ft->fields[k - 1] : NULL;
}

#include <stdlib.h>
#include <string.h>

// ★ DEFINED HERE, NOT BESIDE ITS USE. This macro is used ~250 lines below and used to be
// defined ~50 lines after that, so this header compiled ONLY when linearity.h — which
// defines the same pair — had been included first. Including analysis/definite_init.h on
// its own gave `implicit declaration of function 'LAIN_FIXPOINT_BOUND'` and a link error,
// which is exactly what src/tools/test_definite_init.c does. A header that needs another
// header included first is a header that does not say what it needs.
#ifndef LAIN_FIXPOINT_BOUND
#define LAIN_FIXPOINT_BOUND(nb, nvar) ((long)(nb) * (long)(nvar) + 2L)
#define LAIN_FIXPOINT_EXHAUSTED(what, nb, nvar) do { \
    fprintf(stderr, "internal error: %s did not reach a fixpoint within the derived bound " \
            "(%ld sweeps for %d blocks x %d slots). This is a compiler bug: the transfer " \
            "function is not monotone. Refusing to report analysis results.\n", \
            (what), LAIN_FIXPOINT_BOUND(nb, nvar), (int)(nb), (int)(nvar)); \
    exit(70); \
} while (0)
#endif

// ── THE STATE: one bit per LEAF of each tracked local ────────────────────────────────────
// A tracked local's type is laid out as a sequence of leaves: a scalar is one leaf, a struct
// is its fields' leaves in order, and a fixed array is its elements' leaves in order. A place
// `p.f[3].g` names a contiguous RANGE of those leaves, found by walking its projections over
// the type, at any depth. A store sets the range, a read asks whether all of it is set, and a
// join intersects. "Whole", "partial" and "promote when every field is set" all fall out of
// the range question; nothing needs a mask word of its own.
//
// ★ WHY NOT MASKS. This pass used to keep one 64-bit word per local (bit 63 = whole, bits
// 0..62 = fields or constant elements) plus a submask per depth-1 field. Every edge of that
// representation FAILED OPEN, because a write it could not represent credited the enclosing
// thing (measured on 427609d6, each accepted with rc 0 and caught by `--interpret`):
//   • `var h u32[63]; return h[7]`: arrays of 63+ elements were not tracked, so never checked;
//   • a store to field 63+ set the WHOLE struct ("beyond the mask");
//   • `p.arr[0] = 1` credited all of `p.arr` (an index under a field read as `p.f = v`);
//   • `a[0].x = 1` credited all of `a[0]` (a field under an index was never looked at);
//   • `p.b.c.x = 1` credited all of `p.b.c` (depth 3 read as depth 2).
// The rule now: a store credits EXACTLY the range its place resolves to, and a store whose
// place does not resolve to a range credits NOTHING. A read whose place does not fully
// resolve checks the enclosing range, which is a superset, so the answer can only be stricter.
//
// The one bound left is on ARRAY EXPANSION: an array is laid out element by element when that
// costs at most DI_ARRAY_EXPAND leaves, and is ONE leaf otherwise (a "summary"). A summary is
// set only by a whole store, an IR_INIT fact (a comprehension, or a recognised fill loop) or a
// store to an enclosing place; a store to one element of it credits nothing. That is the fail-
// closed side of the bound, and a read refused because of it says so (DiFinding.cap).
#define DI_ARRAY_EXPAND 256
#define DI_BASE_MAX     (1 << 16)    // a local with more leaves is tracked as ONE leaf

typedef struct { int base; isize line, col; int code; bool cap; } DiFinding;   // 5 = E005, 19 = E019, 100 = E100

typedef struct {
    IrFunc    *f;
    int        nvar, nb;
    IrInstr  **def;
    uint64_t **in;        // in[block][word]; a tracked base's leaves start at bit off[base]
    bool      *tracked;   // tracked[v] = v is a local alloca we track
    IrType   **alloca_ty; // the alloca's type per tracked base
    int       *off;       // first leaf of each tracked base in the state
    int       *nleaf;     // its leaf count (1 when its layout exceeded DI_BASE_MAX)
    int        nbits, nwords;
    DiFinding *finds; int nfinds, cap;
    bool       reporting; // the reporting sweep
    bool       last_cap;  // the last di_check_read went through a summary
} Di;

static void di_add(Di *D, int base, isize line, isize col, int code) {
    if (D->nfinds==D->cap){ D->cap=D->cap?D->cap*2:8; D->finds=realloc(D->finds,D->cap*sizeof*D->finds); }
    D->finds[D->nfinds++] = (DiFinding){base,line,col,code,false};
}

// Leaves of a type. Pure in the type, so the layout and every path walk agree. A struct's
// width is bounded by its source; an array's by DI_ARRAY_EXPAND; nesting by the type's depth.
static long di_leaves(const IrType *t) {
    if (!t) return 1;
    if (t->kind==IRT_STRUCT && t->n_fields>0 && t->fields) {
        long n = 0;
        for (int i=0;i<t->n_fields;i++) { n += di_leaves(t->fields[i]); if (n > DI_BASE_MAX) return DI_BASE_MAX+1; }
        return n;
    }
    if (t->kind==IRT_ARRAY && t->array_len>0) {
        long e = di_leaves(t->elem);
        if (e <= DI_ARRAY_EXPAND && t->array_len <= DI_ARRAY_EXPAND / e) return e * (long)t->array_len;
        return 1;                                                           // summary
    }
    return 1;
}
// Is this array laid out as ONE leaf (see DI_ARRAY_EXPAND)?
static bool di_is_summary(const IrType *t) {
    if (!t || t->kind!=IRT_ARRAY || t->array_len<=0) return false;
    long e = di_leaves(t->elem);
    return !(e <= DI_ARRAY_EXPAND && t->array_len <= DI_ARRAY_EXPAND / e);
}

// The CONSTANT value of an index, or -1. Per-element tracking only ever applies to indices
// the IR states as literals; anything computed stays in the conservative path.
static int64_t di_const_index(Di *D, const IrValue *ix) {
    if (!ix || ix->id < 0 || ix->id >= D->nvar) return -1;
    IrInstr *d = D->def[ix->id];
    if (!d || d->op != IR_CONST) return -1;
    return d->aux.imm;
}

// Resolve a place on a tracked local to a leaf range [*lo, *lo + *n). Returns true when every
// projection was resolved (the range is EXACTLY the place); false when the walk stopped early,
// in which case the range is the innermost resolved place ENCLOSING it. *summ is set when the
// walk stopped at a summary array.
static bool di_range(Di *D, const IrPlace *p, int *lo, int *n, bool *summ) {
    int b = p->base_id;
    *summ = false;
    *lo = D->off[b]; *n = D->nleaf[b];
    if (p->truncated) return false;                       // the path is unknown: the whole base
    if (p->nproj > 0 && di_leaves(D->alloca_ty[b]) > DI_BASE_MAX) { *summ = true; return false; }
    const IrType *t = D->alloca_ty[b];
    for (int i=0;i<p->nproj;i++) {
        const IrProj *pj = &p->proj[i];
        if (pj->kind==IRPJ_FIELD) {
            if (!t || t->kind!=IRT_STRUCT || !t->fields || pj->field<0 || pj->field>=t->n_fields) return false;
            long o = 0;
            for (int k=0;k<pj->field;k++) o += di_leaves(t->fields[k]);
            t = t->fields[pj->field];
            *lo += (int)o; *n = (int)di_leaves(t);
            continue;
        }
        if (pj->kind==IRPJ_INDEX) {
            // a WIDE access (h28) as the last step: its span's leaves, exactly, where its index and
            // width are constants inside the array; else the enclosing array (stricter to read, and
            // a store credits nothing)
            if (pj->wide && i == p->nproj-1 && t && t->kind==IRT_ARRAY && !di_is_summary(t) && pj->span_known) {
                int64_t k = di_const_index(D, pj->index);
                if (k < 0 || pj->span <= 0 || k + pj->span > t->array_len) return false;
                long e = di_leaves(t->elem);
                *lo += (int)(k * e); *n = (int)(pj->span * e);
                return true;
            }
            if (!t || t->kind!=IRT_ARRAY || pj->ranged) return false;
            if (di_is_summary(t)) { *summ = true; return false; }
            int64_t k = di_const_index(D, pj->index);
            if (k < 0 || k >= t->array_len) return false;   // unknown index: the whole array
            long e = di_leaves(t->elem);
            t = t->elem;
            *lo += (int)(k * e); *n = (int)e;
            continue;
        }
        return false;
    }
    return true;
}

static void di_set_range(uint64_t *st, int lo, int n) {
    for (int i=lo;i<lo+n;i++) st[i>>6] |= 1ull << (i & 63);
}
static int di_count_range(const uint64_t *st, int lo, int n) {
    int c = 0;
    for (int i=lo;i<lo+n;i++) c += (int)((st[i>>6] >> (i & 63)) & 1u);
    return c;
}

// mark a place initialised in `st`
static void di_mark_init(Di *D, uint64_t *st, const IrPlace *p, isize line, isize col) {
    if (!p->valid || p->base_kind!=IRPB_LOCAL) return;
    int b = p->base_id; if (b<0 || b>=D->nvar || !D->tracked[b]) return;
    int lo, n; bool summ;
    if (di_range(D, p, &lo, &n, &summ)) { di_set_range(st, lo, n); return; }
    // Not resolvable: a computed index (the element could be any of them), a store into one
    // element of a summary, or a path too deep for the place walk. Nothing is credited. A
    // truncated path gets its own refusal, because the later E005 would blame the program for
    // a limit of the walk — unless the enclosing range is already set, when nothing is lost.
    if (p->truncated && D->reporting && di_count_range(st, lo, n) != n) di_add(D, b, line, col, 100);
    (void)line; (void)col;
}

// is the place readable (initialised) under `st`?  returns 0 = ok, 5 = E005, 19 = E019
static int di_check_read(Di *D, const uint64_t *st, const IrPlace *p) {
    D->last_cap = false;
    if (!p->valid || p->base_kind!=IRPB_LOCAL) return 0;                    // params/derefs: fine
    int b = p->base_id; if (b<0 || b>=D->nvar || !D->tracked[b]) return 0;
    int lo, n; bool summ;
    (void)di_range(D, p, &lo, &n, &summ);                 // inexact ⇒ an enclosing range: stricter
    int c = di_count_range(st, lo, n);
    if (c == n) return 0;
    D->last_cap = summ;
    if (c > 0) return 19;                                 // part of what is read is set
    // Nothing read is set. At depth 0-1 a write elsewhere in the local makes it E019 (the
    // local is partially initialised); deeper, the unset leaf is reported as E005. These
    // are the codes the mask version gave, and the _fail tests pin them.
    if (p->nproj <= 1 && di_count_range(st, D->off[b], D->nleaf[b]) > 0) return 19;
    return 5;
}

static void di_run_block(Di *D, IrBlock *b, uint64_t *st, bool report) {
    for (IrInstr *ins=b->instrs; ins; ins=ins->next) {
        if (ins->op==IR_INIT && ins->n_operands>=1) {      // a declared whole-initialisation
            // It initialises the place it names, not its whole root: the fact on a
            // comprehension stored into `p.arr` says nothing about `p.k`.
            IrPlace t = ir_place_of(D->def, D->nvar, ins->operands[0]);
            di_mark_init(D, st, &t, ins->line, ins->col);
            continue;
        }
        if (ins->op==IR_STORE && ins->n_operands>=1) {
            IrPlace t = ir_place_of(D->def, D->nvar, ins->operands[0]);
            di_mark_init(D, st, &t, ins->line, ins->col);
            continue;
        }
        // A READ of memory is exactly an IR_LOAD. Every other instruction consumes SSA
        // VALUES, not places — and crucially, taking an ADDRESS (field_ptr / elem_ptr /
        // passing `var x`) is NOT a read: `a[i] = v` feeds the alloca to elem_ptr as an
        // address, and treating that as a read flagged every array write as uninitialised.
        if (report && ins->op==IR_LOAD && ins->n_operands>=1 && ins->operands[0]) {
            IrPlace q = ir_place_of(D->def, D->nvar, ins->operands[0]);
            int c = di_check_read(D, st, &q);
            if (c) { di_add(D, q.base_id, ins->line, ins->col, c); D->finds[D->nfinds-1].cap = D->last_cap; }
        }
        // ── ...AND PASSING A SHARED BORROW IS A READ OF THE WHOLE PLACE ──────────────────
        // The comment above is right that taking an address is not a read. A shared borrow is
        // the exception, and it is a LANGUAGE rule rather than an artefact of how the argument
        // travels: the callee may read every field, so the place must be fully initialised
        // before it is lent. `func sum(p Point) i32 { return p.x }` called on a `p` with only
        // `p.x` written is an error whether or not the callee happens to touch `p.y`.
        //
        // ★ It was previously enforced BY ACCIDENT. A shared aggregate argument used to travel
        // BY VALUE, so the call site emitted a LOAD of the whole struct and the rule above
        // caught it. Passing the address instead (which removes a copy P1 forbids, and gives
        // the backend a pointer to annotate) made the load vanish and took the diagnostic with
        // it — two corpus fail-tests started compiling. A guarantee that rests on an ABI
        // detail is a guarantee waiting to be lost, so it is stated here instead.
        //
        // MUTABLE borrows are deliberately excluded: `var p` is how a caller hands storage to
        // be FILLED, and requiring it initialised first would refuse the out-parameter idiom
        // the language is built on.
        // ★ The question is about the CALLEE'S PARAMETER, not the argument's type. The
        // argument is the caller's local SLOT, and an alloca is always `*var T` — so reading
        // the convention off the argument says "mutable" for every call and the rule never
        // fires. Only the callee's signature knows whether the place is being LENT for reading
        // or handed over to be filled, and a function VALUE has a signature too: asked of named
        // callees only, `g = tk; g(d)` read an unwritten d once a call through a value passed
        // its struct by address, as a direct call does.
        if (report && ins->op==IR_CALL) {
            for (int k = 0; k < ins->n_operands; k++) {
                IrType *pt = di_param_type(ins, k);
                IrValue *av = ins->operands[k];
                if (!pt || !av) continue;
                // An extern's shared struct is declared as the struct itself; the address still travels.
                bool lent = pt->kind==IRT_STRUCT
                          ? av->type && av->type->kind==IRT_PTR
                          : pt->kind==IRT_PTR && pt->borrowed && !pt->ptr_mut && !pt->is_raw
                            && pt->elem && pt->elem->kind==IRT_STRUCT;
                if (!lent) continue;
                IrPlace q = ir_place_of(D->def, D->nvar, av);
                int c = di_check_read(D, st, &q);
                if (c) { di_add(D, q.base_id, ins->line, ins->col, c); D->finds[D->nfinds-1].cap = D->last_cap; }
            }
        }
    }
}

static Di *di_analyze(IrFunc *f) {
    Di *D = calloc(1,sizeof *D);
    D->f=f; D->nvar = f->next_value_id>0?f->next_value_id:1; D->nb = f->next_block_id;
    D->def = calloc(D->nvar,sizeof(IrInstr*));
    D->tracked = calloc(D->nvar,sizeof(bool));
    D->alloca_ty = calloc(D->nvar,sizeof(IrType*));
    for (IrBlock *b=f->blocks;b;b=b->next)
        for (IrInstr *i=b->instrs;i;i=i->next) {
            if (i->result) D->def[i->result->id]=i;
            // Tracked: every local whose type has a static layout. SCALARS, pointers,
            // STRUCTS and fixed ARRAYS of any length (an array used to be tracked only below
            // 63 elements, and an untracked local is never checked: `var h u32[63]; h[7]`
            // was accepted). A fill loop or comprehension states IR_INIT, which credits the
            // whole array whatever its length.
            if (i->op==IR_ALLOCA && i->result && i->aux.alloca_ty) {
                IrTypeKind k = i->aux.alloca_ty->kind;
                // A SUM, SLICE, VECTOR or function pointer is ONE leaf. They were not
                // tracked, so never checked: `var c Color; case c {...}` read an
                // uninitialised tag and was accepted. A store to a part of one (a lane, a
                // payload) does not resolve to a range, so it credits nothing: fail-closed.
                bool trackable = (k==IRT_INT || k==IRT_BOOL || k==IRT_FLOAT
                                  || k==IRT_PTR || k==IRT_STRUCT || k==IRT_SUM
                                  || k==IRT_SLICE || k==IRT_VECTOR || k==IRT_FUNC
                                  || (k==IRT_ARRAY && i->aux.alloca_ty->array_len>0));
                if (trackable) { D->tracked[i->result->id]=true; D->alloca_ty[i->result->id]=i->aux.alloca_ty; }
            }
        }
    D->off = calloc(D->nvar,sizeof(int));
    D->nleaf = calloc(D->nvar,sizeof(int));
    for (int v=0; v<D->nvar; v++) if (D->tracked[v]) {
        long n = di_leaves(D->alloca_ty[v]);
        if (n > DI_BASE_MAX) n = 1;                      // too wide: one leaf (see di_range)
        D->off[v] = D->nbits; D->nleaf[v] = (int)n; D->nbits += (int)n;
    }
    D->nwords = (D->nbits + 63) / 64; if (D->nwords < 1) D->nwords = 1;
    D->in = calloc(D->nb,sizeof(uint64_t*));
    for (int i=0;i<D->nb;i++) D->in[i]=calloc((size_t)D->nwords,sizeof(uint64_t));
    bool *seen = calloc(D->nb,sizeof(bool));
    size_t DIN = (size_t)D->nwords;
    uint64_t *cur = malloc(DIN*sizeof(uint64_t));

    // MUST fixpoint: in[succ] = INTERSECTION over preds of out[pred]. A sweep that changes
    // anything either reaches a block for the first time (at most nb of those) or clears a
    // leaf bit of one (at most nb*nbits), hence the bound over nbits+1 slots.
    bool changed=true; int sweeps=0;
    seen[f->entry->id]=true;
    while (changed) {
        if (sweeps++ > LAIN_FIXPOINT_BOUND(D->nb, D->nbits+1)) LAIN_FIXPOINT_EXHAUSTED("definite initialisation", D->nb, D->nbits+1);
        changed=false;
        for (IrBlock *b=f->blocks;b;b=b->next) {
            if (!seen[b->id]) continue;
            memcpy(cur, D->in[b->id], DIN*sizeof(uint64_t));
            di_run_block(D,b,cur,false);
            IrBlock *succ[3]={0,0,0}; int ns=0;
            switch (b->term.kind) {
                case IR_TERM_BR:      succ[ns++]=b->term.a; break;
                case IR_TERM_BR_COND: succ[ns++]=b->term.a; succ[ns++]=b->term.b; break;
                case IR_TERM_SWITCH:                     // never reached: ir_finalize_cfg refuses a switch
                    succ[ns++]=b->term.a;
                    for (IrSwitchCase *c=b->term.cases;c;c=c->next) if(ns<3) succ[ns++]=c->target;
                    break;
                default: break;
            }
            for (int k=0;k<ns;k++){ IrBlock *s=succ[k]; if(!s) continue;
                if (!seen[s->id]) { memcpy(D->in[s->id],cur,DIN*sizeof(uint64_t)); seen[s->id]=true; changed=true; continue; }
                for (size_t v=0;v<DIN;v++) {
                    uint64_t merged = D->in[s->id][v] & cur[v];       // INTERSECTION (must-init)
                    if (merged != D->in[s->id][v]) { D->in[s->id][v]=merged; changed=true; }
                }
            }
        }
    }
    D->reporting = true;
    for (IrBlock *b=f->blocks;b;b=b->next) {                                  // reporting sweep
        if (!seen[b->id]) continue;
        memcpy(cur, D->in[b->id], DIN*sizeof(uint64_t));
        di_run_block(D,b,cur,true);
    }
    free(cur); free(seen);
    return D;
}
static void di_free(Di *D){ if(!D)return; for(int i=0;i<D->nb;i++) free(D->in[i]);
    free(D->in); free(D->def); free(D->tracked); free(D->alloca_ty); free(D->off); free(D->nleaf);
    free(D->finds); free(D); }

// ── P3: a fixpoint bound must be DERIVED and its exhaustion must be LOUD ───────────────────
// Spec pillar P3 requires verification to be "decidable and polynomial in program size. No SMT
// solver or unbounded fixpoint iteration is required." So a bound here is not a wart — it is
// the pillar. What was wrong is that it was the constant 1000 with no diagnostic: measured over
// the corpus and std, the high-water mark is 114 sweeps, so the headroom was 8.8x, and a
// program an order of magnitude larger would have silently proceeded over a NON-fixpoint.
// Silently, because the loop simply stopped.
//
// These lattices are finite and the transfer functions monotone, so the iteration cannot need
// more sweeps than there are (block, slot) pairs it could still change, plus one to observe
// that nothing did. That is the derived bound below. Reaching it does not mean "the program is
// too big" — it means the monotonicity assumption is false, which is a compiler bug, so it
// aborts rather than reporting a result it cannot stand behind.
// (the derived-bound macros were lifted to the top of this header — see there)


#endif // LAIN_DEFINITE_INIT_H
