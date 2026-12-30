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
// store to an enclosing place; a store to one element of it credits nothing here (di_elem_written). That is the fail-
// closed side of the bound, and a read refused because of it says so (DiFinding.cap).
#define DI_ARRAY_EXPAND 256
#define DI_BASE_MAX     (1 << 16)    // a local with more leaves is tracked as ONE leaf

// Why a place had to be written (DiFinding.why), when the finding is not a plain read.
enum { DI_READ, DI_VAR_READ,      // lent `var` to a callee that reads it first, at by_line
       DI_VAR_VALUE,              // lent `var` through a function value: nothing says what it does
       DI_VAR_EXTERN,             // lent `var` to an extern outside `unsafe`
       DI_ADDRESS };              // its address taken outside `unsafe`
typedef struct {
    int base; isize line, col; int code; bool cap;                     // 5 = E005, 19 = E019, 100 = E100
    int why; const IrFunc *by; isize by_line;
} DiFinding;
// What a function does with a `var` parameter it is given UNWRITTEN, per leaf of the parameter:
// `reads`, some path reads the leaf before writing it (first at line[leaf]); `fills`, every path to a
// return has written it.
typedef struct { const IrFunc *f; int k, n; uint64_t *reads, *fills; isize *line; } DiSummary;
// A claim made inside `unsafe`: the place is written by the function it is given to (--trust-report).
typedef struct { isize line, col; const IrValue *base; const IrName *callee; bool writes; } DiClaim;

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
    IrBlock   *blk;       // the block di_run_block is in
    bool       last_cap;  // the last di_check_read went through a summary
    int       *vla;       // vla[slot] = 1 + the dynamic allocation the slice variable `slot` names, or 0
    bool       summarise; // the `var` parameters are tracked, as unwritten (di_summaries)
    uint64_t  *reads;     // summarise: leaves of them some path reads unwritten,
    isize     *read_line; //   and where first
    uint64_t  *at_ret;    // summarise: what is written at every return; NULL, it never returns
    DiClaim   *claims; int nclaims, claimcap;
} Di;

static void di_add(Di *D, int base, isize line, isize col, int code) {
    if (D->nfinds==D->cap){ D->cap=D->cap?D->cap*2:8; D->finds=realloc(D->finds,D->cap*sizeof*D->finds); }
    D->finds[D->nfinds++] = (DiFinding){base,line,col,code,false,DI_READ,NULL,0};
}
// Is `v` a frame allocation whose length is a run-time value (`var a u8[n]`)?
static bool di_dynamic(const Di *D, int v) { return D->def[v] && D->def[v]->op == IR_ALLOCA && D->def[v]->n_operands == 1; }
static void di_claim(Di *D, const IrInstr *ins, int base, bool writes) {
    if (D->nclaims == D->claimcap) {
        D->claimcap = D->claimcap ? D->claimcap*2 : 8;
        D->claims = realloc(D->claims, (size_t)D->claimcap * sizeof *D->claims);
        if (!D->claims) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
    }
    D->claims[D->nclaims++] = (DiClaim){ ins->line, ins->col, D->def[base] ? D->def[base]->result : NULL,
                                         ins->op == IR_CALL ? ins->aux.callee : NULL, writes };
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
    if (p->nproj > 0 && p->base_kind == IRPB_LOCAL && di_dynamic(D, b)) { *summ = true; return false; }   // tracked whole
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
            // `d[0..3]`, the same with its literal bounds
            if (pj->ranged && !pj->wide && i == p->nproj-1 && t && t->kind==IRT_ARRAY && !di_is_summary(t)
                && pj->off_known && pj->span_known) {
                if (pj->off < 0 || pj->span < 0 || pj->off + pj->span > t->array_len) return false;
                long e = di_leaves(t->elem);
                *lo += (int)(pj->off * e); *n = (int)(pj->span * e);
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

// The place `v` names. `var a u8[n]` is reached through a slice variable, so its elements would be
// "somewhere behind a load": they are the dynamic allocation's.
static IrPlace di_place(const Di *D, IrValue *v) {
    IrPlace p = ir_place_of(D->def, D->nvar, v);
    if (!p.valid || p.base_kind != IRPB_DEREF || p.base_id < 0 || p.base_id >= D->nvar || !D->vla) return p;
    const IrInstr *l = D->def[p.base_id];
    int sl = (l && l->op == IR_LOAD && l->n_operands && l->operands[0]) ? l->operands[0]->id : -1;
    if (sl >= 0 && sl < D->nvar && D->vla[sl]) { p.base_kind = IRPB_LOCAL; p.base_id = D->vla[sl] - 1; }
    return p;
}
// Is the state of this place followed: a tracked local's, or (summarise) a `var` parameter's?
static bool di_followed(const Di *D, const IrPlace *p) {
    return p->valid && p->base_id >= 0 && p->base_id < D->nvar && D->tracked[p->base_id]
        && (p->base_kind == IRPB_LOCAL || p->base_kind == IRPB_PARAM);
}
// mark a place initialised in `st`
static void di_mark_init(Di *D, uint64_t *st, const IrPlace *p, isize line, isize col) {
    if (!di_followed(D, p)) return;
    int b = p->base_id;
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
    if (!di_followed(D, p)) return 0;                                       // params/derefs: fine
    int b = p->base_id;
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

// The place `p` is used as a value: it must be written. Under di_summaries, a parameter's leaf read
// unwritten is what is being asked, and a local's was reported by the function's own pass.
static bool di_elem_written(Di *D, IrBlock *b, IrInstr *at, const IrPlace *q);   // below
static void di_use(Di *D, const uint64_t *st, const IrPlace *p, const IrInstr *ins, isize line, isize col,
                   int why, const IrFunc *by, isize by_line) {
    if (!D->reporting) return;
    int c = di_check_read(D, st, p);
    if (!c || (ins && di_elem_written(D, D->blk, (IrInstr *)ins, p))) return;
    if (D->summarise) {
        if (p->base_kind != IRPB_PARAM) return;
        int lo, n; bool summ; (void)di_range(D, p, &lo, &n, &summ);
        for (int i = lo; i < lo + n; i++)
            if (!((st[i>>6] >> (i & 63)) & 1u) && !((D->reads[i>>6] >> (i & 63)) & 1u)) {
                D->reads[i>>6] |= 1ull << (i & 63); D->read_line[i] = line;
            }
        return;
    }
    (void)ins;
    bool cap = D->last_cap;
    di_add(D, p->base_id, line, col, c);
    DiFinding *f = &D->finds[D->nfinds-1];
    f->cap = cap; f->why = why; f->by = by; f->by_line = by_line;
}
static const DiSummary *di_summary(const IrFunc *g, int k);   // below
// Is `v` the ADDRESS of a place (`&d`, `&d[0]`, an array or struct passed by its address) or a view
// of one (`d[0..4]`), rather than a value read from somewhere? A pointer cast is looked through.
static bool di_place_operand(Di *D, IrValue *v, IrPlace *p, IrOp *step) {
    for (int guard = 0; v && v->id >= 0 && v->id < D->nvar && guard < 64; guard++) {
        IrInstr *d = D->def[v->id];
        if (d && d->op == IR_CAST && d->result && d->result->type && d->result->type->kind == IRT_PTR && d->n_operands) {
            v = d->operands[0]; continue;
        }
        if (d && !(d->op == IR_ALLOCA || d->op == IR_FIELD_PTR || d->op == IR_ELEM_PTR || d->op == IR_LOAD ||
                   d->op == IR_MAKE_SLICE || d->op == IR_SLICE_DATA)) return false;
        *p = di_place(D, v);
        if (d && d->op == IR_LOAD && !(p->valid && p->base_kind == IRPB_LOCAL)) return false;   // a value
        *step = d ? d->op : IR_ALLOCA;                          // a parameter: its own storage
        return di_followed(D, p);
    }
    return false;
}
static bool di_raw(const IrType *t) { return t && t->kind == IRT_PTR && t->is_raw; }

// ★ THE PREFIX A COUNTER COUNTS. `buf[n] = c; n = n + 1` writes buf from the start, and buf[0..n] is
// then written, though which elements that is depends on the run. It holds for every value n ever has
// when each store to n is 0, or n + 1 with buf[n] written since n last changed, or a smaller value: an
// element stays written, so an old value of n is as good as the current one. n is a local whose
// address goes nowhere. A `buf` declared again on each trip of a loop starts afresh, so n must be
// declared beside it.
static IrInstr *di_def(const Di *D, const IrValue *v) { return v && v->id >= 0 && v->id < D->nvar ? D->def[v->id] : NULL; }
// The variable `v` was read from, a widening looked through, or NULL.
static IrValue *di_read_of(const Di *D, IrValue *v) {
    IrInstr *d = di_def(D, v);
    while (d && d->op == IR_CAST && (d->aux.cast_kind == IR_CAST_ZEXT || d->aux.cast_kind == IR_CAST_SEXT)) d = di_def(D, d->operands[0]);
    return d && d->op == IR_LOAD && di_def(D, d->operands[0]) && di_def(D, d->operands[0])->op == IR_ALLOCA ? d->operands[0] : NULL;
}
static bool di_is_step(const Di *D, const IrInstr *i, IrOp op, const IrValue *n, int64_t *c) {   // `n op constant`
    if (!i || i->op != op || i->n_operands != 2 || di_read_of(D, i->operands[0]) != n) return false;
    const IrInstr *k = di_def(D, i->operands[1]);
    while (k && k->op == IR_CAST && k->n_operands) k = di_def(D, k->operands[0]);
    if (!k || k->op != IR_CONST) return false;
    *c = k->aux.imm;
    return true;
}
static bool di_edge(const IrBlock *a, const IrBlock *b) {
    return (a->term.kind == IR_TERM_BR && a->term.a == b) ||
           (a->term.kind == IR_TERM_BR_COND && (a->term.a == b || a->term.b == b));
}
// Going back from `at` on every path, is `goal` met before a store to n and before the entry? With no
// `goal`, a store of a[n] is what is looked for, its own n read since n last changed.
static bool di_back(Di *D, IrBlock *b, IrInstr *at, const IrInstr *goal, int a, const IrValue *n, char *seen) {
    IrInstr *hit = NULL;                                        // the last event of this block before `at`
    bool ok = false;
    for (IrInstr *i = b->instrs; i && i != at; i = i->next) {
        if (goal ? i == goal : false) { hit = i; ok = true; continue; }
        if (i->op != IR_STORE || i->n_operands < 2) continue;
        if (i->operands[0] == n) { hit = i; ok = false; continue; }
        if (goal) continue;
        IrPlace p = di_place(D, i->operands[0]);
        if (!di_followed(D, &p) || p.base_id != a || p.nproj != 1 || p.truncated || p.proj[0].kind != IRPJ_INDEX ||
            p.proj[0].ranged || p.proj[0].wide || di_read_of(D, p.proj[0].index) != n) continue;
        IrInstr *ld = di_def(D, p.proj[0].index);
        while (ld && ld->op == IR_CAST) ld = di_def(D, ld->operands[0]);
        char *s2 = calloc((size_t)D->nb + 1, 1);
        bool fresh = s2 && di_back(D, b, i, ld, a, n, s2);
        free(s2);
        if (fresh) { hit = i; ok = true; }
    }
    if (hit) return ok;
    if (b == D->f->entry) return false;
    bool any = false;
    for (IrBlock *q = D->f->blocks; q; q = q->next) {
        if (!di_edge(q, b)) continue;
        any = true;
        if (seen[q->id]) continue;                              // a loop with no event in it: the other ways in decide
        seen[q->id] = 1;
        if (!di_back(D, q, NULL, goal, a, n, seen)) return false;
    }
    return any;
}
static bool di_counts(Di *D, int a, const IrValue *n) {
    IrBlock *ab = NULL, *nb = NULL;
    for (IrBlock *b = D->f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next) {
            if (i->result && i->result->id == a) ab = b;
            if (i->result == n) nb = b;
            for (int o = 0; o < i->n_operands; o++)
                if (i->operands[o] == n && !(o == 0 && (i->op == IR_LOAD || i->op == IR_STORE))) return false;
        }
    if (ab && ab != nb) {                                       // is a's declaration on a loop?
        char *seen = calloc((size_t)D->nb + 1, 1);
        IrBlock **w = malloc(sizeof *w * ((size_t)D->nb + 1)); int nw = 0; bool loop = !seen || !w;
        if (!loop) w[nw++] = ab;
        while (nw && !loop) {
            IrBlock *q = w[--nw];
            for (IrBlock *t = D->f->blocks; t; t = t->next) {
                if (!di_edge(q, t)) continue;
                if (t == ab) { loop = true; break; }
                if (!seen[t->id]) { seen[t->id] = 1; w[nw++] = t; }
            }
        }
        free(seen); free(w);
        if (loop) return false;
    }
    for (IrBlock *b = D->f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next) {
            if (i->op != IR_STORE || i->n_operands < 2 || i->operands[0] != n) continue;
            IrInstr *v = di_def(D, i->operands[1]);
            while (v && v->op == IR_CAST && v->n_operands && v->operands[0]->type && v->operands[0]->type->kind == IRT_INT) v = di_def(D, v->operands[0]);
            int64_t c = 0;
            if (v && v->op == IR_CONST && v->aux.imm == 0) continue;
            if (di_is_step(D, v, IR_SUB, n, &c) && c >= 0 && v->wrap != IR_WRAP_MODULAR && !v->unchecked) continue;
            if (!di_is_step(D, v, IR_ADD, n, &c) || c != 1) return false;
            IrInstr *ld = di_def(D, v->operands[0]);
            while (ld && ld->op == IR_CAST) ld = di_def(D, ld->operands[0]);
            char *s1 = calloc((size_t)D->nb + 1, 1), *s2 = calloc((size_t)D->nb + 1, 1);
            bool ok = s1 && s2 && di_back(D, b, i, ld, a, n, s1) && di_back(D, b, i, NULL, a, n, s2);
            free(s1); free(s2);
            if (!ok) return false;
        }
    return true;
}
// ★ THE ELEMENT JUST WRITTEN. An array too long to lay out, one whose length is a run-time value, and any array
// at a computed index credit nothing for a store to one element. `a[k] = v` followed by a read of a[k] is
// written all the same: going back from the read, every path meets a store of that element, or of the whole
// it is in, before the array is declared again. Two indices are one when they are the same constant, or in one
// of two senses, asked one after the other and never mixed: the same VALUE, which ends where that value is
// made (a loop makes it again), or read from the same VARIABLE, which ends at a store to it. `x = i`, then
// `i = i + 1`, `a[i] = 7` and a read of a[x]: x is no longer what i holds, so both reads must be of its
// present value.
static IrValue *di_widened(const Di *D, IrValue *v) {
    for (IrInstr *d = di_def(D, v); d && d->op == IR_CAST && d->n_operands &&
         (d->aux.cast_kind == IR_CAST_ZEXT || d->aux.cast_kind == IR_CAST_SEXT); d = di_def(D, v)) v = d->operands[0];
    return v;
}
static bool di_private(const Di *D, const IrValue *n) {         // only ever loaded and stored: no address of it is kept
    for (IrBlock *b = D->f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next)
            for (int o = 0; o < i->n_operands; o++)
                if (i->operands[o] == n && !(o == 0 && (i->op == IR_LOAD || i->op == IR_STORE))) return false;
    return true;
}
// The variable the index `v` is read from, when variables are what is compared.
static IrValue *di_index_var(const Di *D, IrValue *v, bool by_var) { return by_var ? di_read_of(D, v) : NULL; }
// Was the variable n last changed before `ld` read it, on every way back from `at`?
static bool di_fresh(Di *D, IrBlock *b, IrInstr *at, IrValue *v, int a, const IrValue *n) {
    char *seen = calloc((size_t)D->nb + 1, 1);
    bool ok = seen && di_back(D, b, at, di_def(D, v), a, n, seen);
    free(seen);
    return ok;
}
// Does the store `i` to `t` write all of the place `q`?
static bool di_covers(Di *D, IrBlock *b, IrInstr *i, const IrPlace *t, const IrPlace *q, bool by_var) {
    if (!t->valid || t->truncated || t->base_id != q->base_id || t->base_kind != q->base_kind || t->nproj > q->nproj) return false;
    for (int k = 0; k < t->nproj; k++) {
        const IrProj *x = &t->proj[k], *y = &q->proj[k];
        if (x->kind != y->kind) return false;
        if (x->kind != IRPJ_INDEX) { if (x->field != y->field) return false; continue; }
        if (x->ranged || x->wide || y->ranged || y->wide || !x->index || !y->index) return false;
        IrValue *vx = di_widened(D, x->index), *vy = di_widened(D, y->index);
        if (di_const_index(D, vx) >= 0 && di_const_index(D, vx) == di_const_index(D, vy)) continue;
        IrValue *n = di_index_var(D, vy, by_var);
        if (n ? di_read_of(D, vx) != n || !di_fresh(D, b, i, vx, q->base_id, n) : vx != vy) return false;
    }
    return true;
}
// Does `i` end what is known of q's element: the array declared, or a value or a variable of an index given again?
static bool di_ends_elem(Di *D, const IrInstr *i, const IrPlace *q, bool by_var) {
    if (i->result && i->result->id == q->base_id) return true;
    for (int k = 0; k < q->nproj; k++) {
        if (q->proj[k].kind != IRPJ_INDEX || !q->proj[k].index) continue;
        IrValue *v = di_widened(D, q->proj[k].index), *n = di_index_var(D, v, by_var);
        if (n ? i->op == IR_STORE && i->operands[0] == n : i->result == v && di_const_index(D, v) < 0) return true;
    }
    return false;
}
static bool di_elem_back(Di *D, IrBlock *b, const IrInstr *at, const IrPlace *q, bool by_var, char *seen) {
    bool hit = false, ok = false;                               // the last event of this block before `at`
    for (IrInstr *i = b->instrs; i && i != at; i = i->next) {
        if (di_ends_elem(D, i, q, by_var)) { hit = true; ok = false; }
        if (i->op != IR_STORE || i->n_operands < 2 || !i->operands[0]) continue;
        IrPlace t = di_place(D, i->operands[0]);
        if (di_covers(D, b, i, &t, q, by_var)) hit = ok = true;
    }
    if (hit) return ok;
    if (b == D->f->entry) return false;
    for (IrInstr *i = b->phis; i; i = i->next) if (di_ends_elem(D, i, q, by_var)) return false;
    bool any = false;
    for (IrBlock *p = D->f->blocks; p; p = p->next) {
        if (!di_edge(p, b)) continue;
        any = true;
        if (seen[p->id]) continue;                              // a loop with no event in it: the other ways in decide
        seen[p->id] = 1;
        if (!di_elem_back(D, p, NULL, q, by_var, seen)) return false;
    }
    return any;
}
static bool di_elem_written(Di *D, IrBlock *b, IrInstr *at, const IrPlace *q) {
    bool index = false, by_var = false, fresh = true;
    for (int k = 0; k < q->nproj; k++) {
        if (q->proj[k].kind != IRPJ_INDEX) continue;
        if (!q->proj[k].index || q->proj[k].ranged || q->proj[k].wide) return false;
        IrValue *v = di_widened(D, q->proj[k].index), *n = di_read_of(D, v);
        if (n) { by_var = true; fresh = fresh && di_private(D, n) && di_fresh(D, b, at, v, q->base_id, n); }
        index = true;
    }
    if (!index || q->truncated || !b || !at) return false;
    bool ok = false;
    for (int s = 0; s < 2 && !ok; s++) {                        // the same value, then the same variable
        if (s && !(by_var && fresh)) break;
        char *seen = calloc((size_t)D->nb + 1, 1);
        ok = seen && di_elem_back(D, b, at, q, s == 1, seen);
        free(seen);
    }
    return ok;
}
// Is `v` the slice a[lo..n], or a[lo..n - c], of an array the counter n counts?
static bool di_prefix(Di *D, IrValue *v, const IrPlace *p) {
    IrInstr *m = di_def(D, v), *len, *lo;
    if (!m || m->op != IR_MAKE_SLICE || m->n_operands < 2 || p->nproj != 1 || !p->proj[0].ranged) return false;
    len = di_def(D, m->operands[1]); lo = di_def(D, m->operands[0]);
    if (!len || len->op != IR_SUB || len->wrap == IR_WRAP_MODULAR || !lo || lo->op != IR_ELEM_PTR ||
        len->operands[1] != lo->operands[1]) return false;
    IrValue *hi = len->operands[0];
    for (IrInstr *h = di_def(D, hi); h && h->op == IR_SUB && h->wrap == IR_WRAP_CHECK && !h->unchecked; h = di_def(D, hi)) {
        IrInstr *k = di_def(D, h->operands[1]);
        if (!k || k->op != IR_CONST || k->aux.imm < 0) return false;
        hi = h->operands[0];
    }
    IrValue *n = di_read_of(D, hi);
    return n && di_counts(D, p->base_id, n);
}

// ★ A PLACE THAT IS NOT WRITTEN MAY NOT BE USED AS A VALUE, whatever carries it. A scalar and a struct
// are LOADED, and the load is checked. An array never is: a constructor, a payload, an argument, a
// comparison or a cast receives its address, and so does a reference binding, whatever its type.
// Those were not reads to this pass, so `W(d, 0)` copied d's storage unwritten and `var b = var d`
// read it. So every operand that is a place, not a step towards one, is a use, and the type
// of what receives it says of which kind: a raw pointer takes the ADDRESS, anything else the value.
// Taking the address of an unwritten place belongs in `unsafe`: nothing after it says who writes there.
static void di_operand(Di *D, const uint64_t *st, const IrInstr *ins, IrValue *v, const IrType *to) {
    IrPlace p; IrOp step;
    if (!di_place_operand(D, v, &p, &step)) return;
    if (step == IR_SLICE_DATA) return;                          // `s.data`: reading through it needs `unsafe`
    int sl = ins->op == IR_STORE && ins->operands[0] ? ins->operands[0]->id : -1;
    if (sl >= 0 && sl < D->nvar && D->vla[sl] == p.base_id + 1) return;   // `var a u8[n]` naming its own storage
    if (di_check_read(D, st, &p) && di_prefix(D, v, &p)) return;
    if (!di_raw(to)) { di_use(D, st, &p, ins, ins->line, ins->col, DI_READ, NULL, 0); return; }
    if (!ins->in_unsafe) di_use(D, st, &p, ins, ins->line, ins->col, DI_ADDRESS, NULL, 0);
    else if (D->reporting && !D->summarise && di_check_read(D, st, &p)) di_claim(D, ins, p.base_id, false);
}
// The type that receives operand `o` of an instruction that is not a call.
static const IrType *di_receiver(const IrInstr *i, int o) {
    const IrType *r = i->result ? i->result->type : NULL;
    switch (i->op) {
        case IR_STORE:      return i->operands[0]->type ? i->operands[0]->type->elem : NULL;
        case IR_STRUCT_NEW: return (r && r->kind == IRT_STRUCT && o < r->n_fields) ? r->fields[o] : NULL;
        case IR_SUM_NEW: {
            const IrType *v = (r && r->kind == IRT_SUM && i->aux.sum.variant >= 0 && i->aux.sum.variant < r->n_fields)
                            ? r->fields[i->aux.sum.variant] : NULL;
            return (v && v->kind == IRT_STRUCT && o < v->n_fields) ? v->fields[o] : v;
        }
        case IR_ARRAY_NEW:  return r ? r->elem : NULL;
        case IR_CAST:       return r;
        default:            return NULL;
    }
}

// ★ WHAT A CALL DOES WITH A PLACE IT IS GIVEN. By the parameter's declaration:
//   · shared, or `mov`: read, all of it, whatever the body does (the language's rule);
//   · `var`: what the callee's body does with it unwritten (di_summary). It must not read a leaf
//     before writing it, and the leaves it writes on every path are written after the call. Through a
//     function value nothing is known, so it reads. An extern is believed inside `unsafe` alone;
//   · a raw pointer, `f(&d)`: an address. Inside `unsafe`, given directly to a `*var T` or a variadic
//     parameter, it states that the function writes exactly that place.
static void di_call(Di *D, IrInstr *ins, uint64_t *st) {
    IrFunc *g = ins->aux.callee ? di_find_func(ins->aux.callee) : NULL;
    for (int k = ins->aux.callee ? 0 : 1; k < ins->n_operands; k++) {
        IrPlace p; IrOp step;
        if (!di_place_operand(D, ins->operands[k], &p, &step) || step == IR_SLICE_DATA) continue;
        if (di_check_read(D, st, &p) && di_prefix(D, ins->operands[k], &p)) continue;
        const IrType *pt = di_param_type(ins, k);
        IrParam *pp = g ? g->params : NULL;
        for (int i = 0; pp && i < k; i++) pp = pp->next;
        bool var = pp ? pp->is_var : pt && pt->kind == IRT_PTR && pt->borrowed && pt->ptr_mut;
        if (di_raw(pt) || !pt) {
            bool open = di_check_read(D, st, &p) != 0;
            if (!open) continue;
            if (!ins->in_unsafe) { di_use(D, st, &p, ins, ins->line, ins->col, DI_ADDRESS, NULL, 0); continue; }
            bool writes = !pt || pt->ptr_mut;
            if (D->reporting && !D->summarise) di_claim(D, ins, p.base_id, writes);
            if (writes) di_mark_init(D, st, &p, ins->line, ins->col);
            continue;
        }
        if (!var) { di_use(D, st, &p, ins, ins->line, ins->col, DI_READ, NULL, 0); continue; }
        if (!di_check_read(D, st, &p)) continue;                // written already: nothing to ask
        if (!g) { di_use(D, st, &p, ins, ins->line, ins->col, DI_VAR_VALUE, NULL, 0); continue; }
        if (g->is_extern) {
            if (!ins->in_unsafe) { di_use(D, st, &p, ins, ins->line, ins->col, DI_VAR_EXTERN, g, 0); continue; }
            if (D->reporting && !D->summarise) di_claim(D, ins, p.base_id, true);
            di_mark_init(D, st, &p, ins->line, ins->col);
            continue;
        }
        const DiSummary *s = di_summary(g, k);
        int lo, n; bool summ, exact = di_range(D, &p, &lo, &n, &summ);
        bool same = exact && s && s->n == n;                    // leaf i of the parameter is leaf lo + i here
        isize at = 0; bool reads = !s;
        for (int i = 0; s && i < s->n; i++)
            if (((s->reads[i>>6] >> (i & 63)) & 1u) && !(same && ((st[(lo+i)>>6] >> ((lo+i) & 63)) & 1u))) {
                if (!reads || s->line[i] < at) at = s->line[i];
                reads = true;
            }
        if (reads) di_use(D, st, &p, ins, ins->line, ins->col, DI_VAR_READ, g, at);
        if (!s) continue;
        bool all = true;
        for (int i = 0; i < s->n; i++) {
            bool w = (s->fills[i>>6] >> (i & 63)) & 1u;
            all = all && w;
            if (w && same) st[(lo+i)>>6] |= 1ull << ((lo+i) & 63);
        }
        if (all && exact) di_mark_init(D, st, &p, ins->line, ins->col);
    }
}

static void di_run_block(Di *D, IrBlock *b, uint64_t *st, bool report) {
    D->blk = b;
    for (IrInstr *ins=b->instrs; ins; ins=ins->next) {
        if (ins->op==IR_INIT && ins->n_operands>=1) {      // a declared whole-initialisation
            // It initialises the place it names, not its whole root: the fact on a
            // comprehension stored into `p.arr` says nothing about `p.k`.
            IrPlace t = di_place(D, ins->operands[0]);
            di_mark_init(D, st, &t, ins->line, ins->col);
            continue;
        }
        // A place among the operands is a use (di_operand), but for the steps towards a place.
        switch (ins->op) {
            case IR_CALL: di_call(D, ins, st); break;
            case IR_LOAD: case IR_FIELD_PTR: case IR_ELEM_PTR: case IR_SLICE_LEN: case IR_SLICE_DATA:
            case IR_MAKE_SLICE: case IR_SUBSLICE: case IR_INIT: case IR_CONSUME: case IR_SHAPE:
            case IR_BORROW: case IR_BORROW_END: case IR_OPAQUE: break;
            default:
                for (int o = ins->op==IR_STORE ? 1 : 0; o < ins->n_operands; o++)
                    di_operand(D, st, ins, ins->operands[o], di_receiver(ins, o));
        }
        if (ins->op==IR_STORE && ins->n_operands>=1) {
            IrPlace t = di_place(D, ins->operands[0]);
            di_mark_init(D, st, &t, ins->line, ins->col);
            continue;
        }
        // A READ of memory is exactly an IR_LOAD. Every other instruction consumes SSA
        // VALUES, not places — and crucially, taking an ADDRESS (field_ptr / elem_ptr /
        // passing `var x`) is NOT a read: `a[i] = v` feeds the alloca to elem_ptr as an
        // address, and treating that as a read flagged every array write as uninitialised.
        if (report && ins->op==IR_LOAD && ins->n_operands>=1 && ins->operands[0]) {
            IrPlace q = di_place(D, ins->operands[0]);
            di_use(D, st, &q, ins, ins->line, ins->col, DI_READ, NULL, 0);
        }
    }
    if (b->term.kind == IR_TERM_RET && b->term.cond) {          // `return d`: an array's elements, a `var` place
        IrPlace p; IrOp step;
        if (di_place_operand(D, b->term.cond, &p, &step) && step != IR_SLICE_DATA)
            di_use(D, st, &p, NULL, b->term.line, b->term.col, di_raw(D->f->ret_type) ? DI_ADDRESS : DI_READ, NULL, 0);
    }
}

static Di *di_run(IrFunc *f, bool summarise);
static Di *di_analyze(IrFunc *f) { return di_run(f, false); }
static Di *di_run(IrFunc *f, bool summarise) {
    Di *D = calloc(1,sizeof *D);
    D->summarise = summarise;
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
    // `var a u8[n]` is a DYNAMIC allocation and a slice variable that names it (di_place)
    D->vla = calloc((size_t)D->nvar, sizeof *D->vla);
    for (IrBlock *b=f->blocks;b;b=b->next)
        for (IrInstr *i=b->instrs;i;i=i->next) {
            if (i->op != IR_STORE || i->n_operands < 2 || !i->operands[0] || !i->operands[1]) continue;
            int sl = i->operands[0]->id, v = i->operands[1]->id;
            if (sl < 0 || sl >= D->nvar || v < 0 || v >= D->nvar || !D->def[v] || D->def[v]->op != IR_MAKE_SLICE) continue;
            IrValue *base = D->def[v]->operands[0];
            if (base && base->id >= 0 && base->id < D->nvar && di_dynamic(D, base->id)) D->vla[sl] = base->id + 1;
        }
    if (summarise)
        for (IrParam *p = f->params; p; p = p->next) {
            IrType *t = p->value ? p->value->type : NULL;
            if (!p->is_var || !t || p->value->id < 0 || p->value->id >= D->nvar) continue;
            D->tracked[p->value->id] = true;
            D->alloca_ty[p->value->id] = t->kind == IRT_PTR && t->borrowed ? t->elem : t;
        }
    D->off = calloc(D->nvar,sizeof(int));
    D->nleaf = calloc(D->nvar,sizeof(int));
    for (int v=0; v<D->nvar; v++) if (D->tracked[v]) {
        long n = di_leaves(D->alloca_ty[v]);
        if (n > DI_BASE_MAX) n = 1;                      // too wide: one leaf (see di_range)
        D->off[v] = D->nbits; D->nleaf[v] = (int)n; D->nbits += (int)n;
    }
    D->nwords = (D->nbits + 63) / 64; if (D->nwords < 1) D->nwords = 1;
    if (summarise) {
        D->reads = calloc((size_t)D->nwords, sizeof *D->reads);
        D->read_line = calloc((size_t)D->nbits + 1, sizeof *D->read_line);
    }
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
        if (D->summarise && b->term.kind == IR_TERM_RET) {                    // what every return has written
            if (!D->at_ret) { D->at_ret = malloc(DIN*sizeof(uint64_t)); memcpy(D->at_ret, cur, DIN*sizeof(uint64_t)); }
            else for (size_t v=0; v<DIN; v++) D->at_ret[v] &= cur[v];
        }
    }
    free(cur); free(seen);
    return D;
}
static void di_free(Di *D){ if(!D)return; for(int i=0;i<D->nb;i++) free(D->in[i]);
    free(D->in); free(D->def); free(D->tracked); free(D->alloca_ty); free(D->off); free(D->nleaf);
    free(D->finds); free(D->reads); free(D->read_line); free(D->at_ret); free(D->claims); free(D->vla); free(D); }

// The summaries of a module, made when a call first gives a `var` parameter an unwritten place. They
// start as "reads nothing, writes everything" and lose what a body contradicts until none changes.
// Recursion is sound that way: a read before a write, or a return without one, happens in a run whose
// calls end, so some finite number of rounds finds it.
static struct { const IrFunc *mod; DiSummary *s; int n; } di_sums;
static void di_summaries_free(void) {
    for (int i = 0; i < di_sums.n; i++) { free(di_sums.s[i].reads); free(di_sums.s[i].fills); free(di_sums.s[i].line); }
    free(di_sums.s); di_sums.s = NULL; di_sums.n = 0; di_sums.mod = NULL;
}
static bool di_summary_round(const IrFunc *g) {
    bool changed = false;
    Di *D = NULL;
    for (int i = 0; i < di_sums.n; i++) {
        DiSummary *s = &di_sums.s[i];
        if (s->f != g) continue;
        if (!D) D = di_run((IrFunc *)g, true);
        const IrParam *p = g->params;
        for (int k = 0; p && k < s->k; k++) p = p->next;
        int off = p ? D->off[p->value->id] : 0;
        for (int j = 0; p && j < s->n; j++) {
            uint64_t bit = 1ull << (j & 63); int a = off + j;
            if (((D->reads[a>>6] >> (a & 63)) & 1u) && !(s->reads[j>>6] & bit)) {
                s->reads[j>>6] |= bit; s->line[j] = D->read_line[a]; changed = true;
            }
            if (D->at_ret && !((D->at_ret[a>>6] >> (a & 63)) & 1u) && (s->fills[j>>6] & bit)) {
                s->fills[j>>6] &= ~bit; changed = true;
            }
        }
    }
    di_free(D);
    return changed;
}
static const DiSummary *di_summary(const IrFunc *g, int k) {
    if (di_sums.mod != di_mod) {
        di_summaries_free();
        di_sums.mod = di_mod;
        for (const IrFunc *f = di_mod; f; f = f->next) {
            if (f->is_extern || f->incomplete) continue;        // no body to ask: no summary, it reads
            int i = 0;
            for (const IrParam *p = f->params; p; p = p->next, i++) {
                if (!p->is_var || !p->value || !p->value->type) continue;
                const IrType *t = p->value->type;
                long n = di_leaves(t->kind == IRT_PTR && t->borrowed ? t->elem : t);
                if (n > DI_BASE_MAX) n = 1;
                DiSummary *ns = realloc(di_sums.s, (size_t)(di_sums.n + 1) * sizeof *ns);
                if (!ns) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
                di_sums.s = ns;
                DiSummary *s = &ns[di_sums.n++];
                size_t w = (size_t)(n + 63) / 64;
                *s = (DiSummary){ f, i, (int)n, calloc(w, 8), malloc(w * 8), calloc((size_t)n, sizeof(isize)) };
                if (!s->reads || !s->fills || !s->line) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
                memset(s->fills, 0xff, w * 8);
            }
        }
        for (bool more = true; more; ) {
            more = false;
            for (int i = 0; i < di_sums.n; i++)
                if (i == 0 || di_sums.s[i].f != di_sums.s[i-1].f) more |= di_summary_round(di_sums.s[i].f);
        }
    }
    for (int i = 0; i < di_sums.n; i++) if (di_sums.s[i].f == g && di_sums.s[i].k == k) return &di_sums.s[i];
    return NULL;
}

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
