#ifndef LAIN_JUDGE_OWN_KERNEL_H
#define LAIN_JUDGE_OWN_KERNEL_H
// own_kernel.h — the OWNERSHIP KERNEL: linearity (ok1) and co-argument borrows (ob1). The design
// and its measurements are local/internal/design/ownership_certificates.md. TRUSTED, and kept
// small: it is to the ownership analyses what kernel.h is to the proof search. It ENFORCES its
// linearity rules beside linearity.h (ok2, analysis/own_shadow.h's own_enforce_func): a program
// either refuses is refused. Its co-argument rule (R-COARG) runs only in `--own-kernel=shadow`,
// where every verdict is compared with linearity.h's and borrow.h's and changes nothing. It decides whether a WITNESS (the state of
// every tracked place at every block's entry, W1, and what every reference held in one may point
// into, W2, given every function's write claim, W3) is an inductive invariant of a function under
// the rules below, and whether that invariant implies the function's ownership obligations.
// It searches nothing: one pass over each block, in block-list order. The witness comes from the
// untrusted side (own_finder.h computes the least one; an analysis may write its own).
//
// THE STATE (spec 11.2, "Linear states"): per LEAF of each tracked ROOT, the SET of states the
// leaf may be in: U (Uninit), L (Unconsumed: holds a value), M (Consumed). A set, so a join is a
// union and a check asks "may it be M?" A leaf that is a SUM of at most OK_VARIANTS variants also
// says WHICH variants it may hold while L (one bit each): a tag test narrows them on each edge, so
// the arm of a variant that owns nothing holds no resource, and the impossible fall-through of an
// exhaustive match is left with no state at all, which marks it unreachable. A ROOT is an alloca,
// an owned parameter, a parameter LENT `var` whose type owns something, or an OWNER value (a linear value that came into being here: a call's
// result, an aggregate built here, a payload taken out of an owned sum, a load a `mov` turned into
// the moved value). A root's leaves are its type's scalar positions: every field at every depth,
// every element of an array of at most OK_MAX_LEAVES leaves; a longer array is ONE leaf, updated
// weakly. A place a projection cannot name exactly (a computed index, a cast) is its enclosing
// range, updated weakly: S ∪ {new}.
//
// THE RULES, each tied to its clause (the refusal names it):
//   R-READ      11.3 E001  a place read, borrowed or compared may not be M at any leaf under it
//   R-MOVE      11.3 E002  a place moved (CONSUME, or a linear value handed to a new owner) may not
//                          be M at any leaf under it; it becomes M
//   R-OVERWRITE 11.8 E021  a store may not cover an owned resource leaf that may be L
//   R-BORROW    11.8 E020  nothing is moved out of, and no linear value stored into, a place this
//                          function does not own (a borrowed parameter, anything reached through a
//                          loaded pointer). A LENT root is the exception: its leaves may be moved out
//                          and stored into, and none may be moved at a return, so the caller finds
//                          the place whole. A path that does not return (a panic) owes nothing
//   R-MATCH     15, LANGUAGE 4.3  reading a tag moves nothing; taking a payload that owes a release
//                          out of an owned sum moves the sum (the payload is the owner now)
//   R-KEEP      07 E012    a value that owes a release goes only where the taker owes it: into a place, a field, an
//                          element or a payload whose type does; and a place that owes one is lent `var` only as one
//   R-RETURN    11.3 E140  a value that owes a release is returned only under a return type that owes it
//   R-LEAK      11.3 E003  at a return, no owned resource leaf may be L
//   R-BRANCH    11.13 E016 at a return, no resource leaf (and no leaf of a linear root that holds
//                          no resource) may be both L and M
//   R-SCOPE     11.3 E003  a root re-entered (its alloca or definition run again, a loop) may not
//                          still hold an owned resource
//   R-DESTRUCT  LANGUAGE 4.3/4.7  a destructuring parameter releases its scalar `mov` leaves; a
//                          field that is itself a linear aggregate stays owned by its binding
//   R-CALL      a linear argument goes only to a call whose parameters the kernel can see
//   R-ESCAPE    a linear value handed over must have a known owner (a root, or a place it was loaded from)
//   R-COARG     11.3 E004  two reference arguments of one call may not reach overlapping storage when
//                          the callee's write claim (W3) writes through either: both are `restrict`
//
// PROVENANCE (W2, ob1): per leaf that holds a reference (a borrowed pointer that is not raw, or a
// slice), the leaves of one root it may point into, a borrowed parameter, static storage, nothing
// yet, or "not known" (which overlaps everything). Two different roots join to "not known".
// WHAT IT BELIEVES: the IR (lowering), its types' `linear`/`owns`/`borrowed` flags and parameter
// modes, an extern's declared parameter modes, and the W3 write claims, which footprint.h computes
// and R-FOOT is to check (until it lands, R-COARG is as sound as footprint.h's claims). Two
// parameters are disjoint where either is written: R-COARG checks every caller it sees, but it is not counted when
// the kernel enforces: there borrow.h answers for it.
// ★ A LENT ROOT RELIES ON THIS MORE THAN ANYTHING ELSE HERE: the function may free what it was lent and put a new
// value in, so an overlap the caller's check missed is a use after free, not only a stale value. That no other name
// writes the place during the call is the one hypothesis under which the rule is proved (Lent.lean, `whole`).
// A value loaded from a place, and a payload a `case &x` lends, is not used after the place is released and FILLED AGAIN: the
// place is live, so R-READ is silent. borrow.h's loan (E004) says so, not this kernel.
// Uninitialised reads (E005) are definite initialisation's rule over the same state, not checked here yet.
//
// Its memory is the caller's region (mem.h): running out refuses. Its work is counted against a
// budget: exhausting it refuses. It keeps no state between calls and never aborts.
#include <string.h>
#include <stdio.h>
#include "ir/ir.h"
#include "judge/mem.h"

typedef uint32_t OkS;
enum { OK_U = 1, OK_L = 2, OK_M = 4, OK_VSHIFT = 3, OK_VARIANTS = 29 };
#define OK_MAX_LEAVES 256          // an array laid out element by element at most this many leaves
#define OK_ROOT_CAP  4096          // a root with more leaves is one leaf
#define OK_DEPTH       24

// lfull: L and every variant. cap: the leaf stands for a whole value past a limit (OK_DEPTH,
// OK_MAX_LEAVES, OK_ROOT_CAP) that owes a release somewhere inside: updated weakly, it fails closed,
// and a refusal over it is reported as the limit it is (own_shadow.h), not as a rule broken.
// owe: owed by the `mov` of the field it is or lies under, whose type owes nothing itself (an enum, a plain struct):
// live is owed then, and no variant changes that.
typedef struct { const IrType *ty; uint8_t res, owned, ref, cap, owe; OkS lfull; } OkLeaf;
// PROVENANCE (R-COARG, ob1): what a REFERENCE (a borrowed pointer that is not raw, or a slice) may
// point into. t >= 0: leaves lo .. lo+n-1 of this function's root t. Otherwise one of the targets
// below; a borrowed parameter k is OKT_PARAM0 - k. A raw pointer is not a reference: the spec lets
// it alias anything (11, unsafe), and nothing is promised about it.
typedef struct { int32_t t, lo, n; } OkP;
enum { OKT_TOP = -1, OKT_BOT = -2, OKT_STATIC = -3, OKT_PARAM0 = -4 };
static const OkP OK_PTOP = { OKT_TOP, 0, 0 }, OK_PBOT = { OKT_BOT, 0, 0 };
enum { OKR_NONE, OKR_PLACE, OKR_OWNER, OKR_LENT };
typedef struct { int32_t first, n; uint8_t kind, linear, hasres; const IrType *ty; } OkRoot;
enum { OKP_FOREIGN, OKP_LOCAL };
typedef struct { uint8_t k, weak, stop; int32_t root, lo, n, pd; const IrType *ty; } OkPlace;   // pd: ty's depth in the root's layout
enum { OKV_NOTLIN, OKV_OWNER, OKV_VIEW, OKV_UNKNOWN };

typedef struct {
    const IrFunc *f, *mod; JMem *m;
    int32_t nv, nb, nleaf, cleaf;
    IrInstr **def; OkRoot *root; OkLeaf *leaf;
    OkPlace *pl; uint8_t *pl_done;
    uint64_t work, budget;
    bool check, failed; char *why; size_t whycap;
    // The first refusal, for a diagnostic: its rule, the value it names, and where (the instruction,
    // or the return's line). `enforce`: R-COARG is not counted (ok2 enforces linearity only; a
    // co-argument refusal changes no state, so the check goes on past it).
    bool enforce; const char *fail_rule; int32_t fail_v; isize fail_line, fail_col, term_col;
    // A REFILL in flight (block-local): a move out of a[i] at a computed index, the array's states
    // before it (pend_st), and the index; pend_root < 0 when none.
    int32_t pend_root, pend_lo, pend_n; IrValue *pend_ix; OkS *pend_st;
    const IrBlock **pred1;   // each block's one predecessor; NULL when it has none or several
    // A VIEW slot (IrValue.view, verified by ok_view_slots): an alloca lowering makes so that a field of a value binding has
    // an address. It holds a COPY to read plain fields from; the binding keeps what it owns. 1 where every use checks.
    uint8_t *viewok; IrValue **viewval;    // ...and the value it is a copy of
    OkP *vp; int32_t *vp_blk, *parx; int32_t cur;   // a load's provenance, and the block that made it
    // W3, the WRITE CLAIMS: bit k of wc_w[i] says function wc_fn[i] may write through its parameter
    // k. R-COARG reads them; R-FOOT (not yet: the claims come from footprint.h, untrusted, until
    // it lands) is the rule that checks each against its function's body. A callee with no claim,
    // or a parameter past bit 63, is taken as written unless its type is a shared `*T`.
    const IrFunc *const *wc_fn; const uint64_t *wc_w; int32_t wc_n;
} OkK;

static void ok_fail(OkK *K, const IrInstr *at, isize line, const char *rule, const char *what, int32_t v) {
    if (!K->check || K->failed) return;
    if (K->enforce && strncmp(rule, "R-COARG", 7) == 0) return;
    K->failed = true;
    K->fail_rule = rule; K->fail_v = v; K->fail_line = at ? at->line : line; K->fail_col = at ? at->col : K->term_col;
    if (K->why && K->whycap)
        snprintf(K->why, K->whycap, "%s: %s (%%%d, line %lld)", rule, what, v,
                 (long long)(at ? at->line : line));
}
static bool ok_work(OkK *K, uint64_t n) {
    K->work += n;
    if (K->work <= K->budget) return true;
    if (!K->failed && K->why && K->whycap) snprintf(K->why, K->whycap, "the kernel's work budget is spent");
    K->failed = true;                                         // in either mode: the run stops counting
    return false;
}

// May leaf i, in state s, hold a resource? Live, and (for a sum that names its variants) live as a
// variant whose payload owes a release.
static bool ok_res(const IrType *t, int d);
static bool ok_lres(const OkK *K, int32_t i, OkS s) {
    const OkLeaf *l = &K->leaf[i];
    if (!(s & OK_L) || !l->res) return false;
    if (l->owe || l->lfull == OK_L) return true;
    for (int k = 0; k < l->ty->n_fields; k++)
        if (((s >> (OK_VSHIFT + k)) & 1u) && ok_res(l->ty->fields[k], 1)) return true;
    return false;
}

// ── types: what owes a release, what is linear, how many leaves ───────────────────────────────
// A release obligation (a RESOURCE): a linear non-aggregate (a `mov` pointer, slice or scalar:
// LANGUAGE 4.3, "whatever the field's type"), an aggregate holding one, and an aggregate whose
// fields the IR does not show (fail-closed: what cannot be seen is assumed to own).
static bool ok_fres(const IrType *t, int d) { return t && (t->linear || ok_res(t, d)); }      // a FIELD of type t
static bool ok_res(const IrType *t, int d) {
    if (!t) return false;
    if (d > OK_DEPTH) return true;
    if (t->kind == IRT_STRUCT || t->kind == IRT_SUM) {
        if (t->n_fields <= 0 || !t->fields) return t->linear;
        for (int i = 0; i < t->n_fields; i++) if (ok_fres(t->fields[i], d + 1)) return true;
        return false;
    }
    if (t->kind == IRT_ARRAY) return ok_res(t->elem, d + 1);
    if (t->kind == IRT_SLICE) return t->linear;  // owned; else a view: its elements are the viewed array's to release
    return t->linear;
}
static bool ok_lin(const IrType *t) { return t && (t->linear || ok_res(t, 0)); }
static bool ok_agg(const IrType *t) { return t && t->kind == IRT_STRUCT && t->n_fields > 0 && t->fields; }
static bool ok_isref(const IrType *t) {
    return t && ((t->kind == IRT_PTR && t->borrowed && !t->is_raw) || t->kind == IRT_SLICE);
}
// A PARAMETER that is a reference: also an array not taken by `mov`, which is passed by address (an
// array field, by contrast, is the storage itself)
static bool ok_isrefparam(const IrType *t) { return ok_isref(t) || (t && t->kind == IRT_ARRAY); }
// The type of the place a parameter lends `var`, when it owns something this function may take out and put
// back. Not an array: the callee's elements are reached at any index.
static int64_t ok_count(const IrType *t, int d);
static const IrType *ok_lent(const IrValue *v) {
    const IrType *t = v ? v->type : NULL;
    if (!t || v->owns || t->kind != IRT_PTR || !t->borrowed || !t->ptr_mut || t->is_raw || !t->elem) return NULL;
    return t->elem->kind != IRT_ARRAY && ok_res(t->elem, 0) && ok_count(t->elem, 0) <= OK_ROOT_CAP ? t->elem : NULL;
}
static int64_t ok_count(const IrType *t, int d) {
    if (!t || d > OK_DEPTH) return 1;
    if (ok_agg(t)) {
        int64_t n = 0;
        for (int i = 0; i < t->n_fields; i++) { n += ok_count(t->fields[i], d + 1); if (n > OK_ROOT_CAP) return OK_ROOT_CAP + 1; }
        return n ? n : 1;
    }
    if (t->kind == IRT_ARRAY && t->array_len > 0) {
        int64_t e = ok_count(t->elem, d + 1);
        return e * t->array_len <= OK_MAX_LEAVES ? e * t->array_len : 1;
    }
    return 1;
}
static bool ok_summary(const IrType *t) { return t && t->kind == IRT_ARRAY && t->array_len > 0 && ok_count(t, 0) == 1 && ok_count(t->elem, 0) * t->array_len != 1; }
// A one-element array of one-leaf elements is laid out as its element (`OptP[1]`: the leaf is the
// sum, so a `case a[0]` narrows it), and addressed so (ok_place).
static bool ok_one(const IrType *t, int d) {
    return t && d <= OK_DEPTH && t->kind == IRT_ARRAY && t->array_len == 1 && ok_count(t, d) == 1;
}
static void ok_lay(OkK *K, const IrType *t, int d, uint8_t owned, int32_t *at);
static void ok_lay_field(OkK *K, const IrType *t, int d, uint8_t owned, int32_t *at) {
    int32_t lo = *at;
    ok_lay(K, t, d, owned, at);
    if (t && t->linear && !ok_res(t, d)) for (; lo < *at; lo++) K->leaf[lo].res = K->leaf[lo].owe = 1;
}
static void ok_lay(OkK *K, const IrType *t, int d, uint8_t owned, int32_t *at) {
    if (ok_one(t, d)) { ok_lay(K, t->elem, d + 1, owned, at); return; }
    if (t && d <= OK_DEPTH && ok_agg(t)) {
        for (int i = 0; i < t->n_fields; i++) ok_lay_field(K, t->fields[i], d + 1, owned, at);
        return;
    }
    if (t && d <= OK_DEPTH && t->kind == IRT_ARRAY && t->array_len > 0 && !ok_summary(t) && ok_count(t, d) > 1) {
        for (int64_t k = 0; k < t->array_len; k++) ok_lay(K, t->elem, d + 1, owned, at);
        return;
    }
    OkLeaf *l = &K->leaf[(*at)++];
    l->ty = t; l->owe = 0; l->res = (uint8_t)ok_res(t, d); l->owned = owned; l->lfull = OK_L; l->ref = (uint8_t)ok_isref(t);
    l->cap = (uint8_t)(l->res && t && (((ok_agg(t) || t->kind == IRT_ARRAY) && d > OK_DEPTH) || ok_summary(t)));
    if (t && t->kind == IRT_SUM && t->fields && t->n_fields > 0 && t->n_fields <= OK_VARIANTS)
        l->lfull |= (((OkS)1 << t->n_fields) - 1) << OK_VSHIFT;
}
// Lay out root v of type t. `destruct`: R-DESTRUCT — only the leaves under a depth-1 field that is
// itself an aggregate stay owned.
static const IrType *ok_payload_field(const IrInstr *x) {           // the field a sum_payload reads, as the variant declares it
    const IrType *s = x->operands[0] ? x->operands[0]->type : NULL; int v = x->aux.sum.variant, i = x->aux.sum.field;
    const IrType *vt = s && s->kind == IRT_SUM && s->fields && v >= 0 && v < s->n_fields ? s->fields[v] : NULL;
    return vt && ok_agg(vt) && i >= 0 && i < vt->n_fields ? vt->fields[i] : x->result ? x->result->type : NULL;
}
static bool ok_root(OkK *K, int32_t v, const IrType *t, uint8_t kind, bool owned, bool destruct) {
    if (v < 0 || v >= K->nv || K->root[v].kind) return true;
    int64_t n = ok_count(t, 0);
    bool whole = n > OK_ROOT_CAP;
    if (whole) n = 1;
    OkRoot *r = &K->root[v];
    r->kind = kind; r->first = K->nleaf; r->n = (int32_t)n; r->linear = (uint8_t)ok_lin(t); r->ty = whole ? NULL : t;
    if (K->nleaf + n > K->cleaf) {                       // grow by doubling, in the caller's region
        int64_t c = K->cleaf ? K->cleaf : 64;
        while (c < K->nleaf + n) c *= 2;
        OkLeaf *g = JMEM_NEW(K->m, OkLeaf, c);
        if (!g) return false;
        if (K->nleaf) memcpy(g, K->leaf, sizeof *g * (size_t)K->nleaf);
        K->leaf = g; K->cleaf = (int32_t)c;
    }
    OkLeaf *nl = K->leaf;
    int32_t at = K->nleaf;
    if (whole) { nl[at].ty = t; nl[at].owe = 0; nl[at].res = (uint8_t)ok_res(t, 0); nl[at].owned = owned; nl[at].lfull = OK_L; nl[at].ref = 0;
                 nl[at].cap = nl[at].res; at++; }
    else if (destruct && ok_agg(t)) {
        for (int i = 0; i < t->n_fields; i++) {
            const IrType *ft = t->fields[i];
            ok_lay_field(K, ft, 1, (uint8_t)(ft && (ft->kind == IRT_STRUCT || ft->kind == IRT_SUM || ft->kind == IRT_ARRAY)), &at);
        }
    } else ok_lay(K, t, 0, owned, &at);
    K->nleaf = at;
    for (int32_t i = r->first; i < at; i++) r->hasres |= K->leaf[i].res;
    return at == r->first + r->n;
}
// Does root v hold a leaf past a limit (OkLeaf.cap)?
static bool ok_root_capped(const OkK *K, int32_t v) {
    if (v < 0 || v >= K->nv || !K->root[v].kind) return false;
    for (int32_t i = K->root[v].first; i < K->root[v].first + K->root[v].n; i++) if (K->leaf[i].cap) return true;
    return false;
}

// ── places: which leaves an address names ─────────────────────────────────────────────────────
static OkPlace ok_place(OkK *K, IrValue *v, int d) {
    OkPlace p; memset(&p, 0, sizeof p); p.k = OKP_FOREIGN; p.root = -1;
    if (!v || v->id < 0 || v->id >= K->nv || d > 64) return p;
    if (K->pl_done[v->id]) return K->pl[v->id];
    const OkRoot *r = &K->root[v->id];
    IrInstr *x = K->def[v->id];
    if (r->kind) {
        p.k = OKP_LOCAL; p.root = v->id; p.lo = r->first; p.n = r->n; p.ty = r->ty;
        p.weak = p.stop = (uint8_t)(r->ty == NULL);
    } else if (x && (x->op == IR_FIELD_PTR || x->op == IR_ELEM_PTR || x->op == IR_CAST) && x->n_operands >= 1) {
        p = ok_place(K, x->operands[0], d + 1);
        // A step counts leaves at the depth its type has in the root's layout (pd), as ok_lay laid
        // them out: past OK_DEPTH an aggregate is ONE leaf, and a field of it is that leaf, weakly.
        // Counted from depth 1 instead, a field below the cap named leaves of the NEXT root.
        if (p.k == OKP_LOCAL && !p.stop) {
            const IrType *t = p.ty;
            if (x->op == IR_CAST) p.weak = p.stop = 1;                  // a punned view: all of it, weakly
            else if (x->op == IR_FIELD_PTR) {
                int i = x->aux.field_idx;
                if (!ok_agg(t) || p.pd > OK_DEPTH || i < 0 || i >= t->n_fields) p.weak = p.stop = 1;
                else {
                    for (int k = 0; k < i; k++) p.lo += (int32_t)ok_count(t->fields[k], p.pd + 1);
                    p.n = (int32_t)ok_count(t->fields[i], p.pd + 1); p.ty = t->fields[i]; p.pd++;
                }
            } else {                                                      // ELEM_PTR
                IrInstr *ix = (x->n_operands >= 2 && x->operands[1] && x->operands[1]->id >= 0 &&
                               x->operands[1]->id < K->nv) ? K->def[x->operands[1]->id] : NULL;
                // A WIDE access (`@load(u8x16, buf, 0)`, `@store`) spans elem_width elements from the
                // index: a[k..k+w). Read as one element, a 16-byte load of an array with one byte
                // stored looked initialised, and a 16-byte store missed a live borrow of a[3] (rs1
                // hole 28). Such a place ends here (stop): nothing addresses into a vector.
                int64_t w = x->aux.elem_width > 1 ? x->aux.elem_width : 1;
                if (w == 1 && ok_one(t, p.pd)) { p.ty = t->elem; p.pd++; }          // in bounds: element 0
                else if (!t || t->kind != IRT_ARRAY || p.pd > OK_DEPTH || ok_summary(t) || ok_count(t, p.pd) <= 1) p.weak = p.stop = 1;
                else if (ix && ix->op == IR_CONST && ix->aux.imm >= 0 && ix->aux.imm + w <= t->array_len) {
                    int32_t e = (int32_t)ok_count(t->elem, p.pd + 1);
                    p.lo += (int32_t)ix->aux.imm * e; p.n = e * (int32_t)w; p.ty = t->elem; p.pd++;
                    if (w > 1) p.stop = 1;
                } else p.weak = p.stop = 1;                               // a computed index: every element
            }
            const OkRoot *pr = &K->root[p.root];                          // never past its own root
            if (p.lo < pr->first || p.n < 0 || p.lo + p.n > pr->first + pr->n) {
                p.lo = pr->first; p.n = pr->n; p.weak = p.stop = 1;
            }
        }
    }
    K->pl[v->id] = p; K->pl_done[v->id] = 1;
    return p;
}
// SAME INDEX: do index values a and c hold the same number where they are read? The same SSA
// value, or two loads of one local slot whose address never escapes (every use of it is a load's
// or a store's address), with no store to it between the two loads, in one block, in either
// order. `mov a[i]` lowers to a load of a[i] and a consume of a[i] that read i twice, and
// `a[i] = f(mov a[i])` reads the destination's i before the move's.
static bool ok_same_index(OkK *K, IrValue *a, IrValue *c) {
    if (a == c) return true;
    if (!a || !c || a->id < 0 || a->id >= K->nv || c->id < 0 || c->id >= K->nv) return false;
    const IrInstr *da = K->def[a->id], *dc = K->def[c->id];
    if (!da || !dc || da->op != IR_LOAD || dc->op != IR_LOAD || da->n_operands < 1 || dc->n_operands < 1) return false;
    IrValue *sl = da->operands[0];
    if (!sl || sl != dc->operands[0] || sl->id < 0 || sl->id >= K->nv || !K->def[sl->id] || K->def[sl->id]->op != IR_ALLOCA) return false;
    const IrInstr *lo = da, *hi = dc, *y;
    for (int pass = 0; pass < 2; pass++) {         // which comes first: the walk forward finds the other
        for (y = lo->next; y && y != hi; y = y->next) if (!ok_work(K, 1)) return false;
        if (y) break;
        lo = dc; hi = da;
    }
    if (!y) return false;                          // not in one block
    for (y = lo->next; y != hi; y = y->next)
        if (y->op == IR_STORE && y->n_operands >= 1 && y->operands[0] == sl) return false;
    for (const IrBlock *b = K->f->blocks; b; b = b->next)
        for (const IrInstr *z = b->instrs; z; z = z->next) {
            if (!ok_work(K, 1)) return false;
            for (int k = 0; k < z->n_operands; k++)
                if (z->operands[k] == sl && !((z->op == IR_LOAD || z->op == IR_STORE) && k == 0)) return false;
        }
    return true;
}
// An element of an exactly known array at a computed index: its array's place and the index.
static bool ok_dyn_elem(OkK *K, IrValue *v, OkPlace *base, IrValue **ix) {
    const IrInstr *d = (v && v->id >= 0 && v->id < K->nv) ? K->def[v->id] : NULL;
    if (!d || d->op != IR_ELEM_PTR || d->n_operands < 2 || !d->operands[1] || d->aux.elem_width > 1) return false;
    IrValue *i = d->operands[1];
    const IrInstr *di = (i->id >= 0 && i->id < K->nv) ? K->def[i->id] : NULL;
    if (di && di->op == IR_CONST) return false;
    *base = ok_place(K, d->operands[0], 0);
    if (base->k != OKP_LOCAL || base->weak || !base->ty || base->ty->kind != IRT_ARRAY) return false;
    *ix = i;
    return true;
}
// Where a linear value comes from: an OWNER root (itself), a VIEW of the place it was loaded from,
// or nothing known. Casts are transparent: `libc_free(mov p as *void)` hands over p.
static bool ok_arith(IrOp op) {
    switch (op) {
        case IR_ADD: case IR_SUB: case IR_MUL: case IR_SDIV: case IR_UDIV: case IR_SREM: case IR_UREM:
        case IR_AND: case IR_OR: case IR_XOR: case IR_SHL: case IR_LSHR: case IR_ASHR:
        case IR_NEG: case IR_BNOT: return true;
        default: return false;
    }
}
// LENT by a borrowed `case &x`: the scrutinee's load (IrInstr.lent) when no `mov` made it an owner, and every payload
// projected out of a lent value. Moving out of one is a move out of a borrow (R-BORROW); reading one reads the scrutinee's
// place. What is loaded from a view slot is as lent as the value the slot is a copy of. The mark only takes rights away.
// Returns that load, or NULL.
static int32_t ok_view_base(const OkK *K, const IrValue *v, int d);
static IrValue *ok_view_copy(const OkK *K, const IrInstr *x) {               // x loads from a view slot: the value it is a copy of
    int32_t r = x && x->op == IR_LOAD && x->n_operands >= 1 ? ok_view_base(K, x->operands[0], 0) : -1;
    return r >= 0 && K->viewok[r] ? K->viewval[r] : NULL;
}
static const IrInstr *ok_case_lent(const OkK *K, const IrValue *v, int d) {
    if (!v || v->id < 0 || v->id >= K->nv || d > 64 || K->root[v->id].kind == OKR_OWNER) return NULL;
    const IrInstr *x = K->def[v->id];
    if (!x || x->n_operands < 1) return NULL;
    if (x->op == IR_LOAD) return x->lent ? x : ok_view_copy(K, x) ? ok_case_lent(K, ok_view_copy(K, x), d + 1) : NULL;
    return x->op == IR_SUM_PAYLOAD || x->op == IR_CAST ? ok_case_lent(K, x->operands[0], d + 1) : NULL;
}
static int ok_vsrc(OkK *K, IrValue *v, OkPlace *pl, int d) {
    memset(pl, 0, sizeof *pl); pl->k = OKP_FOREIGN; pl->root = -1;
    if (!v || v->id < 0 || v->id >= K->nv || d > 64) return OKV_UNKNOWN;
    IrInstr *x = K->def[v->id];
    // ARITHMETIC ON VALUES THAT OWE NOTHING OWES NOTHING: `y = mov v +% 0` with v a plain i32
    // payload is typed linear by the `mov` (an operand mode the type checker keeps), but the sum is a
    // new number and no resource. With a linear operand (a scalar handle) it stays unknown: an
    // obligation must not vanish through arithmetic.
    if (x && ok_arith(x->op) && K->root[v->id].kind != OKR_OWNER) {
        bool plain = true;
        for (int k = 0; k < x->n_operands; k++) plain &= x->operands[k] && !ok_lin(x->operands[k]->type);
        if (plain) return OKV_NOTLIN;
    }
    if (x && x->op == IR_CAST && x->n_operands >= 1 && K->root[v->id].kind != OKR_OWNER) {
        int k = ok_vsrc(K, x->operands[0], pl, d + 1);
        if (k != OKV_NOTLIN || !ok_lin(v->type)) return k;
    }
    if (!ok_lin(v->type)) return OKV_NOTLIN;
    if (K->root[v->id].kind) { *pl = ok_place(K, v, 0); return K->root[v->id].kind == OKR_OWNER ? OKV_OWNER : OKV_VIEW; }
    const IrInstr *ld = x && x->op == IR_SUM_PAYLOAD ? ok_case_lent(K, v, 0) : NULL;
    if (ld) { *pl = ok_place(K, ld->operands[0], 0); return OKV_VIEW; }   // a payload `case &x` lends: x
    if (!x || x->op == IR_SUM_PAYLOAD) return OKV_VIEW;           // a borrowed parameter, a borrowed payload
    if (ok_view_copy(K, x)) return ok_vsrc(K, ok_view_copy(K, x), pl, d + 1);       // read from a copy: its original's
    if (x->op == IR_LOAD && x->n_operands >= 1) { *pl = ok_place(K, x->operands[0], 0); return OKV_VIEW; }
    return OKV_UNKNOWN;
}

// ── the transfer: reads, moves, stores, definitions ───────────────────────────────────────────
static void ok_read(OkK *K, OkS *st, const OkPlace *p, const IrInstr *at) {
    if (p->k != OKP_LOCAL || !ok_work(K, (uint64_t)p->n)) return;
    for (int32_t i = p->lo; i < p->lo + p->n; i++)
        if (st[i] & OK_M) { ok_fail(K, at, 0, "R-READ (11.3 E001)", "a place that may have been moved is used", p->root); return; }
}
static void ok_move(OkK *K, OkS *st, const OkPlace *p, const IrInstr *at, isize line) {
    if (p->k != OKP_LOCAL) { ok_fail(K, at, line, "R-BORROW (11.8 E020)", "a move out of a place this function does not own", p->root); return; }
    if (!ok_work(K, (uint64_t)p->n)) return;
    for (int32_t i = p->lo; i < p->lo + p->n; i++) {
        if (st[i] & OK_M) ok_fail(K, at, line, "R-MOVE (11.3 E002)", "a place that may have been moved is moved again", p->root);
        st[i] = p->weak ? (st[i] | OK_M) : (OkS)OK_M;
    }
}
// R-KEEP. Does a leaf of this place owe a release while it is live? Asked of the PLACE, not of the value's type: `mov n` of a plain number is
// typed linear and owes nothing. A sum by the variants it may hold here.
static bool ok_owes(const OkK *K, const OkS *st, const OkPlace *p) {
    if (p->k != OKP_LOCAL) return false;
    for (int32_t i = p->lo; i < p->lo + p->n; i++) if (ok_lres(K, i, (OkS)(st[i] | OK_L)) && (st[i] & OK_L)) return true;
    return false;
}
// The one way out: a cast written inside `unsafe` says that somebody else releases it. (To go when the front end refuses that too, all but `_ = mov x as T`.)
static bool ok_let_go(const OkK *K, const IrValue *v) {
    for (int d = 0; v && v->id >= 0 && v->id < K->nv && d < 64; d++) {
        const IrInstr *x = K->def[v->id];
        if (!x || x->op != IR_CAST || x->n_operands < 1) return false;
        if (x->in_unsafe) return true;
        v = x->operands[0];
    }
    return false;
}
// v is given to a taker of type `to` (NULL: one the kernel cannot see).
static void ok_keep(OkK *K, const OkS *st, IrValue *v, const IrType *to, const IrInstr *at, isize line, const char *rule, const char *why) {
    OkPlace p; int k = ok_vsrc(K, v, &p, 0);
    if ((k != OKV_OWNER && k != OKV_VIEW) || ok_fres(to, 0) || !ok_work(K, (uint64_t)p.n) || !ok_owes(K, st, &p) || ok_let_go(K, v)) return;
    ok_fail(K, at, line, rule, why, p.root);
}
static OkP ok_vprov(OkK *K, IrValue *v, int d);
// The address v is lent `var`, or bound, as one of a `to` (what the taker sees there; elements for an array or a slice).
static void ok_keep_lent(OkK *K, const OkS *st, IrValue *v, const IrType *to, const IrInstr *at) {
    if (at->in_unsafe || !v || v->id < 0 || v->id >= K->nv) return;
    while (to && (to->kind == IRT_ARRAY || (to->kind == IRT_SLICE && !to->linear))) to = to->elem;
    if (ok_fres(to, 0)) return;
    OkPlace p = ok_place(K, v, 0);
    if (p.k != OKP_LOCAL && v->type && v->type->kind == IRT_SLICE) {        // a slice of a place: what it views
        OkP q = ok_vprov(K, v, 0);
        if (q.t < 0) return;
        memset(&p, 0, sizeof p); p.k = OKP_LOCAL; p.root = q.t; p.lo = q.lo; p.n = q.n;
    }
    if (p.k != OKP_LOCAL || !ok_work(K, (uint64_t)p.n) || !ok_owes(K, st, &p)) return;
    ok_fail(K, at, 0, "R-KEEP (07 E012)", "a place that owes a release is lent `var` as one that owes none", p.root);
}
// A linear value handed to a new owner (a store, an owned argument, an aggregate, a return).
static void ok_escape(OkK *K, OkS *st, IrValue *v, const IrInstr *at, isize line) {
    OkPlace p; int k = ok_vsrc(K, v, &p, 0);
    if (k == OKV_NOTLIN) return;
    if (k == OKV_UNKNOWN) { ok_fail(K, at, line, "R-ESCAPE", "a linear value of no known owner is handed over", v ? v->id : -1); return; }
    if (ok_case_lent(K, v, 0)) { ok_fail(K, at, line, "R-BORROW (11.8 E020)", "a move out of a value a borrowed `case` lends", v->id); return; }
    ok_move(K, st, &p, at, line);
}
// A value about to be handed over whose source may have been moved: a SECOND MOVE (E002, as
// linearity names it), checked before the handover's read would call it a use (E001).
static void ok_moved_again(OkK *K, OkS *st, IrValue *v, const IrInstr *at) {
    OkPlace p; int k = ok_vsrc(K, v, &p, 0);
    if ((k != OKV_OWNER && k != OKV_VIEW) || p.k != OKP_LOCAL || ok_case_lent(K, v, 0) || !ok_work(K, (uint64_t)p.n)) return;
    for (int32_t i = p.lo; i < p.lo + p.n; i++)
        if (st[i] & OK_M) { ok_fail(K, at, 0, "R-MOVE (11.3 E002)", "a place that may have been moved is moved again", p.root); return; }
}
// An operand used in place: an address of a local place is a read of it; a VIEW is a read of its place.
static void ok_use(OkK *K, OkS *st, IrValue *v, const IrInstr *at) {
    if (!v || v->id < 0 || v->id >= K->nv) return;
    int32_t vs = ok_view_base(K, v, 0);                    // an address into a view slot: what the copy was made of is used
    if (vs >= 0 && K->viewok[vs] && K->viewval[vs]) ok_use(K, st, K->viewval[vs], at);
    OkPlace p = ok_place(K, v, 0);
    if (p.k == OKP_LOCAL) { ok_read(K, st, &p, at); return; }
    if (ok_vsrc(K, v, &p, 0) == OKV_VIEW) ok_read(K, st, &p, at);
}
// A root (re)defined: R-SCOPE, then every leaf takes `s`.
static void ok_define(OkK *K, OkS *st, OkP *pv, int32_t v, bool live, const IrInstr *at) {
    const OkRoot *r = &K->root[v];
    if (!ok_work(K, (uint64_t)r->n)) return;
    for (int32_t i = r->first; i < r->first + r->n; i++) {
        pv[i] = live ? OK_PTOP : OK_PBOT;          // a slot starts empty; a value made here, unknown
        if (K->leaf[i].owned && ok_lres(K, i, st[i]))
            ok_fail(K, at, 0, "R-SCOPE (11.3 E003)", "a resource is lost when its root is entered again", v);
        st[i] = live ? K->leaf[i].lfull : (OkS)OK_U;
    }
}
// ── provenance: the lattice, and what a value points into ────────────────────────────────────────
static OkP ok_pjoin(OkP a, OkP b) {
    if (a.t == OKT_BOT) return b;
    if (b.t == OKT_BOT) return a;
    if (a.t != b.t || a.t == OKT_TOP) return OK_PTOP;
    if (a.t < 0) return a;                                   // the same parameter, or static storage
    int32_t lo = a.lo < b.lo ? a.lo : b.lo, hi = a.lo + a.n > b.lo + b.n ? a.lo + a.n : b.lo + b.n;
    OkP r = { a.t, lo, hi - lo };
    return r;
}
static bool ok_pin(OkP a, OkP b) {                           // a is contained in b
    if (a.t == OKT_BOT || b.t == OKT_TOP) return true;
    if (a.t != b.t) return false;
    return a.t < 0 || (a.lo >= b.lo && a.lo + a.n <= b.lo + b.n);
}
static bool ok_poverlap(OkP a, OkP b) {
    if (a.t == OKT_BOT || b.t == OKT_BOT || a.t == OKT_STATIC || b.t == OKT_STATIC) return false;
    if (a.t == OKT_TOP || b.t == OKT_TOP) return true;
    if (a.t != b.t) return false;                            // two roots, two parameters, a root and a parameter
    return a.t < 0 || (a.lo < b.lo + b.n && b.lo < a.lo + a.n);
}
// A constant index or length: an IR constant, or a sum or difference of two (`a[0..4]` lowers its
// length as `4 - 0`). Only small non-negative values, so nothing here can overflow.
static bool ok_cval(const OkK *K, IrValue *v, int64_t *out, int d) {
    if (!v || v->id < 0 || v->id >= K->nv || d > 8) return false;
    IrInstr *x = K->def[v->id];
    int64_t a, b;
    if (!x) return false;
    if (x->op == IR_CONST) { *out = x->aux.imm; return *out >= 0 && *out <= ((int64_t)1 << 40); }
    if ((x->op != IR_ADD && x->op != IR_SUB) || x->n_operands != 2) return false;
    if (!ok_cval(K, x->operands[0], &a, d + 1) || !ok_cval(K, x->operands[1], &b, d + 1)) return false;
    *out = x->op == IR_ADD ? a + b : a - b;
    return *out >= 0;
}
// What value v points into, at this point of the block being replayed. A place of this function
// is its leaves; a parameter that is a reference is that parameter; a load of a reference from a
// leaf is what the state said the leaf held when the load ran (in another block: not known); a
// slice `a[lo..hi]` of a local array is its elements lo .. hi-1 when both bounds are constants,
// else the whole array. Anything else is not known (OKT_TOP), which overlaps everything.
static OkP ok_vprov(OkK *K, IrValue *v, int d) {
    if (!v || v->id < 0 || v->id >= K->nv || d > 16) return OK_PTOP;
    OkPlace p = ok_place(K, v, 0);
    if (p.k == OKP_LOCAL && K->root[p.root].kind == OKR_LENT) { OkP r = { OKT_PARAM0 - (K->parx[p.root] - 1), 0, 0 }; return r; }
    if (p.k == OKP_LOCAL) { OkP r = { p.root, p.lo, p.n }; return r; }
    IrInstr *x = K->def[v->id];
    if (!x) {
        if (K->parx[v->id] > 0 && ok_isrefparam(v->type)) { OkP r = { OKT_PARAM0 - (K->parx[v->id] - 1), 0, 0 }; return r; }
        return OK_PTOP;
    }
    switch (x->op) {
        case IR_LOAD: return K->vp_blk[v->id] == K->cur ? K->vp[v->id] : OK_PTOP;
        case IR_CAST: case IR_FIELD_PTR: case IR_ELEM_PTR: case IR_SLICE_DATA: case IR_SUBSLICE:
            return x->n_operands >= 1 ? ok_vprov(K, x->operands[0], d + 1) : OK_PTOP;
        case IR_MAKE_SLICE: {
            IrValue *data = x->n_operands >= 1 ? x->operands[0] : NULL;
            IrInstr *dd = (data && data->id >= 0 && data->id < K->nv) ? K->def[data->id] : NULL;
            if (!dd || dd->op != IR_ELEM_PTR || dd->n_operands < 2) return ok_vprov(K, data, d + 1);
            OkP whole = ok_vprov(K, dd->operands[0], d + 1);
            OkPlace bp = ok_place(K, dd->operands[0], 0);
            const IrType *t = bp.ty;
            int64_t lo, len;
            if (whole.t < 0 || bp.k != OKP_LOCAL || bp.weak || !t || t->kind != IRT_ARRAY || ok_summary(t)
                || x->n_operands < 2 || !ok_cval(K, dd->operands[1], &lo, 0) || !ok_cval(K, x->operands[1], &len, 0)
                || lo + len > t->array_len)
                return whole;
            int64_t e = (int64_t)ok_count(t->elem, bp.pd + 1);
            if (e * t->array_len != bp.n) return whole;          // not one leaf group per element
            OkP r = { bp.root, bp.lo + (int32_t)(lo * e), (int32_t)(len * e) };
            return r;
        }
        case IR_STR_CONST: { OkP r = { OKT_STATIC, 0, 0 }; return r; }
        case IR_CONST: return OK_PBOT;
        default: return OK_PTOP;
    }
}
// R-COARG (11.3 E004 E139): two reference arguments of one call that may point into the same
// storage, where the callee may write through either. The C passes both `restrict`, and a write
// through one is then undefined for a read through the other (LANGUAGE 4.4: `f(var a[i], var a[i])`
// is legal when f writes neither). Whether the callee writes through parameter k is its write
// claim (W3); without one, anything but a shared `*T` is taken as written.
static const IrFunc *ok_callee(OkK *K, const IrInstr *c);
static bool ok_writes(OkK *K, const IrFunc *g, int k, const IrType *pt) {
    if (k < 64)
        for (int32_t i = 0; i < K->wc_n; i++)
            if (ok_work(K, 1) && K->wc_fn[i] == g) return (K->wc_w[i] >> k) & 1u;
    return !(pt->kind == IRT_PTR && !pt->ptr_mut);
}
// The type of the function a call goes through a value to: the value's, or what it points to. NULL: a direct call, or none.
static const IrType *ok_ind_ft(const IrInstr *x) {
    const IrType *t = !x->aux.callee && x->n_operands >= 1 && x->operands[0] ? x->operands[0]->type : NULL;
    if (t && t->kind == IRT_PTR && t->elem) t = t->elem;
    return t && t->kind == IRT_FUNC ? t : NULL;
}
// May a call through a pointer of type ft write through parameter j? A `var` or `mov` one, yes. A SHARED one is written by no safe
// code (E009, the front end's), but that is not believed here: the call reaches a function of this module whose address is taken
// and that fits ft (E122: the same parameters, in type and in mode), so it writes there if the claim (W3) of any of those says so,
// `unsafe` code included. Types that may be one count as one.
static bool ok_may_be(const IrType *a, const IrType *b, int d) {
    if (!a || !b || d > 8) return true;
    if (a->kind != b->kind) return false;
    if (a->kind == IRT_INT) return a->bits == b->bits && a->is_signed == b->is_signed;
    if ((a->kind == IRT_STRUCT || a->kind == IRT_SUM) && a->sname && b->sname)
        return a->sname->length == b->sname->length && memcmp(a->sname->name, b->sname->name, (size_t)a->sname->length) == 0;
    return ok_may_be(a->elem, b->elem, d + 1);
}
static bool ok_ind_writes(OkK *K, const IrType *ft, int j) {
    if (ir_fn_param_mode(ft, j) != IR_PMODE_SHARED) return true;
    for (const IrFunc *f = K->mod; f; f = f->next)
        for (const IrBlock *b = f->blocks; b; b = b->next)
            for (const IrInstr *x = b->instrs; x; x = x->next) {
                if (x->op != IR_FUNC_REF) continue;
                if (!ok_work(K, 1)) return true;
                const IrFunc *g = ok_callee(K, x);
                if (!g) return true;                           // a function this module does not show
                int n = 0; const IrType *pt = NULL; bool fits = true;
                for (const IrParam *p = g->params; p && fits; p = p->next, n++) {
                    const IrType *t = p->value ? p->value->type : NULL;
                    if (n == j) pt = t;
                    fits = n < ft->n_fields && p->is_var == (ir_fn_param_mode(ft, n) == IR_PMODE_VAR) && (!ft->fields || ok_may_be(ft->fields[n], t, 0));
                }
                if (fits && n == ft->n_fields && (!pt || ok_writes(K, g, j, pt))) return true;
            }
    return false;
}
// TWO FIELDS OF ONE STRUCT ARE TWO PLACES, whoever owns the struct: `put(var x.v, x.buf[0..4])`, x a `var` parameter. Of what a
// parameter points to only the parameter is kept (OKT_PARAM0), so its parts are told apart by how the two addresses are formed.
// The same address: one SSA value, or the same field of the same address.
static bool ok_same_addr(const OkK *K, const IrValue *a, const IrValue *b, int d) {
    if (a == b) return a != NULL;
    if (!a || !b || a->id < 0 || a->id >= K->nv || b->id < 0 || b->id >= K->nv || d > 8) return false;
    const IrInstr *x = K->def[a->id], *y = K->def[b->id];
    return x && y && x->op == IR_FIELD_PTR && y->op == IR_FIELD_PTR && x->aux.field_idx == y->aux.field_idx && ok_same_addr(K, x->operands[0], y->operands[0], d + 1);
}
// One step from an address toward what it is a part of. A step stays inside the part: a field, an element (in bounds: the judge's),
// a slice of an array. A cast ends it, for past one the size is another; so do a load, whose value points elsewhere, and `unsafe`.
static const IrInstr *ok_part_of(const OkK *K, const IrValue *v) {
    const IrInstr *x = v && v->id >= 0 && v->id < K->nv ? K->def[v->id] : NULL;
    return x && !x->in_unsafe && x->n_operands >= 1 && (x->op == IR_FIELD_PTR || x->op == IR_ELEM_PTR || x->op == IR_MAKE_SLICE) ? x : NULL;
}
static bool ok_two_fields(OkK *K, const IrValue *a, const IrValue *b) {
    int i = 0, j;
    for (const IrInstr *x = ok_part_of(K, a); x && i < 16; x = ok_part_of(K, x->operands[0]), i++) {
        const IrType *s = x->op == IR_FIELD_PTR && x->operands[0] && x->operands[0]->type ? x->operands[0]->type->elem : NULL;
        if (!ok_agg(s)) continue;
        j = 0;
        for (const IrInstr *y = ok_part_of(K, b); y && j < 16; y = ok_part_of(K, y->operands[0]), j++) {
            if (!ok_work(K, 1)) return false;
            if (y->op == IR_FIELD_PTR && y->aux.field_idx != x->aux.field_idx && ok_same_addr(K, x->operands[0], y->operands[0], 0)) return true;
        }
    }
    return false;
}
// R-COARG for a direct call (g), or a call through a function value of type ft.
static void ok_coarg(OkK *K, const IrInstr *x, const IrFunc *g, const IrType *ft) {
    enum { NA = 16 };
    OkP pr[NA]; bool mu[NA]; int32_t ids[NA]; const IrValue *av[NA]; int n = 0;
    const IrParam *pp = g ? g->params : NULL;
    int k0 = x->aux.callee ? 0 : 1;
    for (int k = k0; k < x->n_operands && (pp || !g); k++, pp = pp ? pp->next : NULL) {
        const IrType *pt = g ? (pp->value ? pp->value->type : NULL) : k - k0 < ft->n_fields ? ft->fields[k - k0] : NULL;
        if (g ? !pp->value || pp->value->owns : k - k0 < 64 && ir_fn_param_mode(ft, k - k0) == IR_PMODE_MOV) continue;
        if (!g && (!pt || k - k0 >= 64) && x->operands[k] && ok_isrefparam(x->operands[k]->type)) {
            ok_fail(K, x, 0, "R-COARG", "a reference past the parameters whose modes the kernel can read", -1); return;
        }
        if (!ok_isrefparam(pt)) continue;
        if (n == NA) { ok_fail(K, x, 0, "R-COARG", "more reference arguments than the kernel compares", -1); return; }
        pr[n] = ok_vprov(K, x->operands[k], 0);
        mu[n] = g ? ok_writes(K, g, k - k0, pt) : ok_ind_writes(K, ft, k - k0);
        ids[n] = x->operands[k] ? x->operands[k]->id : -1; av[n] = x->operands[k];
        n++;
    }
    if (!ok_work(K, (uint64_t)(n * n))) return;
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if ((mu[i] || mu[j]) && ok_poverlap(pr[i], pr[j]) && !ok_two_fields(K, av[i], av[j])) {
                ok_fail(K, x, 0, "R-COARG (11.3 E004)", "two arguments may reach the same storage, and the callee may write through one", ids[j]);
                return;
            }
}
// The type operand k of an aggregate constructor fills: a struct's field, a variant's payload field,
// an array's element.
static const IrType *ok_slot_type(const IrInstr *x, int k) {
    const IrType *t = x->result ? x->result->type : NULL;
    if (!t) return NULL;
    if (x->op == IR_ARRAY_NEW) return t->kind == IRT_ARRAY ? t->elem : NULL;
    if (x->op == IR_SUM_NEW) {
        int v = x->aux.sum.variant;
        if (t->kind != IRT_SUM || !t->fields || v < 0 || v >= t->n_fields) return NULL;
        t = t->fields[v];
    }
    return (t && ok_agg(t) && k < t->n_fields) ? t->fields[k] : NULL;
}
// ...the same, where the payload of a variant is one value and no struct.
static const IrType *ok_part_type(const IrInstr *x, int k) {
    const IrType *t = x->op == IR_SUM_NEW && x->result ? x->result->type : NULL; int v = x->op == IR_SUM_NEW ? x->aux.sum.variant : 0;
    if (t && t->kind == IRT_SUM && t->fields && v >= 0 && v < t->n_fields && t->fields[v] && !ok_agg(t->fields[v])) return t->fields[v];
    return ok_slot_type(x, k);
}
static const IrFunc *ok_callee(OkK *K, const IrInstr *c) {
    const IrName *n = c->aux.callee;
    if (!n) return NULL;
    for (const IrFunc *g = K->mod; g; g = g->next)
        if (ok_work(K, 1) && g->name && g->name->length == n->length && memcmp(g->name->name, n->name, (size_t)n->length) == 0) return g;
    return NULL;
}
// An ARRAY goes into an aggregate, or to an owned array parameter, by its ADDRESS, a pointer to its
// first element: `struct_new (%tmp)` for `W([mk(), mk()])`, `call rela(%tmp)` for
// `rela([mk(), mk()])`, %tmp the array built in place. The array moves, so the place moves (the
// new root or the callee holds its resources); out of a place this function does not own, that is
// R-BORROW; and a place of another shape than the slot's array is refused, not guessed at.
static bool ok_hand_array(OkK *K, OkS *st, const IrType *slot, IrValue *a, const IrInstr *x) {
    if (!slot || slot->kind != IRT_ARRAY || !ok_lin(slot) || !a || !a->type || a->type->kind != IRT_PTR) return false;
    OkPlace p = ok_place(K, a, 0);
    if (p.k == OKP_LOCAL && !(p.ty && p.ty->kind == IRT_ARRAY && p.ty->array_len == slot->array_len))
        ok_fail(K, x, 0, "R-ESCAPE", "a linear array handed over through a pointer to a place of another shape", a->id);
    else ok_move(K, st, &p, x, 0);
    return true;
}
// AFTER A CALL, what was lent is whole, but a sum in it may hold another variant: a callee that may write through an
// argument may take a value out and put a new one in. What a branch on the tag showed before the call no longer holds.
// Two questions decide, and not the shape of the argument: can a sum that owns something be reached from its type, and
// may the callee write through it (it is lent `var`, or the write claim, W3, says so of a slice, an array or what
// holds one). A reference is followed to what it points into; where that is not known, to any sum.
// ★ The claims come from footprint.h and no kernel checks them yet (R-FOOT): one that says "writes nothing" of a callee
// that does write lets a leak in safe code through here, as it did for functions that call each other in a cycle.
static bool ok_reaches_sum(const IrType *t, int d) {
    if (!t) return false;
    if (d > OK_DEPTH) return true;
    if (t->kind == IRT_SUM && ok_res(t, 0)) return true;
    if (t->kind == IRT_PTR || t->kind == IRT_SLICE || t->kind == IRT_ARRAY) return ok_reaches_sum(t->elem, d + 1);
    if (t->kind == IRT_STRUCT || t->kind == IRT_SUM)
        for (int i = 0; t->fields && i < t->n_fields; i++) if (ok_reaches_sum(t->fields[i], d + 1)) return true;
    return false;
}
static void ok_any_variant(OkK *K, OkS *st, const OkP *pv, OkP at, int d) {
    int32_t lo = at.lo, n = at.n;
    if (at.t == OKT_TOP) { lo = 0; n = K->nleaf; }
    else if (at.t <= OKT_PARAM0) {                                 // a parameter: its lent root, if it has one
        n = 0;
        for (int32_t v = 0; v < K->nv; v++)
            if (K->root[v].kind == OKR_LENT && K->parx[v] - 1 == OKT_PARAM0 - at.t) { lo = K->root[v].first; n = K->root[v].n; }
    } else if (at.t < 0) return;
    if (!ok_work(K, (uint64_t)n + 1)) return;
    for (int32_t i = lo; i < lo + n; i++) {
        if (K->leaf[i].lfull != OK_L && (st[i] & K->leaf[i].lfull)) st[i] |= K->leaf[i].lfull;
        if (K->leaf[i].ref && at.t != OKT_TOP && ok_reaches_sum(K->leaf[i].ty, 0))   // a slice kept in what was lent
            ok_any_variant(K, st, pv, d < 8 ? pv[i] : OK_PTOP, d + 1);
    }
}
static void ok_refilled(OkK *K, OkS *st, const OkP *pv, const IrInstr *x, const IrFunc *g) {
    const IrParam *pp = g ? g->params : NULL;
    const IrType *ft = ok_ind_ft(x);
    int k0 = x->aux.callee ? 0 : 1;
    for (int k = k0; k < x->n_operands; k++) {
        IrValue *a = x->operands[k];
        const IrType *t = pp && pp->value ? pp->value->type : ft && k - 1 < ft->n_fields ? ft->fields[k - 1] : a ? a->type : NULL;
        bool known = pp || ft, var = pp ? pp->is_var : ft && ir_fn_param_mode(ft, k - 1) == IR_PMODE_VAR;
        if (pp) pp = pp->next;
        if (!a || !t || (t->kind == IRT_PTR && (t->is_raw || t->linear)) || !ok_reaches_sum(t, 0)) continue;
        bool writes = !known || var || (t->kind == IRT_PTR && t->ptr_mut) ||
                      (g ? ok_writes(K, g, k - k0, t) : ok_ind_writes(K, ft, k - 1));
        if (!writes) continue;
        OkPlace q = ok_place(K, a, 0);
        ok_any_variant(K, st, pv, q.k == OKP_LOCAL ? (OkP){ q.root, q.lo, q.n } : ok_vprov(K, a, 0), 0);
    }
}
static void ok_block(OkK *K, const IrBlock *b, OkS *st, OkP *pv) {
    IrValue *hand[16]; int nh = 0;                 // the places the CONSUMEs before a call hand over
    IrValue *proj[16]; int projv[16], npj = 0;     // the owned sums this block has taken a payload from, and the variant
    K->cur = b->id;
    K->pend_root = -1;
    for (const IrInstr *x = b->instrs; x && !(K->failed && K->check); x = x->next) {
        if (x->ghost) continue;                    // never emitted (ir/ghost.h)
        IrValue *o0 = x->n_operands >= 1 ? x->operands[0] : NULL;
        // A REFILL: `mov a[i]; ...; a[i] = v` with the same i, nothing touching a between (forming an
        // address does not): a's states return to what they were before the move, the element
        // holding a value again. Anything else that names a place of a's cancels it.
        bool refill = false;
        if (K->pend_root >= 0) {
            OkPlace bp; IrValue *ix;
            if (x->op == IR_STORE && ok_dyn_elem(K, o0, &bp, &ix) && bp.root == K->pend_root && bp.lo == K->pend_lo &&
                bp.n == K->pend_n && ok_same_index(K, K->pend_ix, ix)) refill = true;
            else if (x->op != IR_ELEM_PTR && x->op != IR_FIELD_PTR && x->op != IR_CAST)
                for (int k = 0; k < x->n_operands; k++) {
                    OkPlace q = ok_place(K, x->operands[k], 0);
                    if (q.k == OKP_LOCAL && q.root == K->pend_root) { K->pend_root = -1; break; }
                }
        }
        if (x->op == IR_LOAD && x->result && x->result->id >= 0 && x->result->id < K->nv && ok_isref(x->result->type)) {
            OkPlace lp = ok_place(K, o0, 0);       // what the loaded reference points into, now
            OkP got = OK_PBOT; bool any = false;
            if (lp.k == OKP_LOCAL && ok_work(K, (uint64_t)lp.n))
                for (int32_t i = lp.lo; i < lp.lo + lp.n; i++) if (K->leaf[i].ref) { got = ok_pjoin(got, pv[i]); any = true; }
            K->vp[x->result->id] = any ? got : OK_PTOP;
            K->vp_blk[x->result->id] = K->cur;
        }
        switch (x->op) {
            case IR_FIELD_PTR: case IR_ELEM_PTR:   // forming a sub-place's address is not a use (D-31)
                for (int k = 1; k < x->n_operands; k++) ok_use(K, st, x->operands[k], x);
                break;
            case IR_STORE: {
                IrValue *val = x->n_operands >= 2 ? x->operands[1] : NULL;
                ok_moved_again(K, st, val, x);
                ok_use(K, st, val, x);
                const IrType *into = o0 && o0->type && o0->type->kind == IRT_PTR ? o0->type->elem : NULL;
                ok_keep(K, st, val, into, x, 0, "R-KEEP (07 E012)", "a value that owes a release is stored in a place that owes none");
                if (into && into->kind == IRT_PTR && into->borrowed && into->ptr_mut && !into->is_raw)
                    ok_keep_lent(K, st, val, into->elem, x);          // `var r = var f.fd`
                if (o0 && o0->id >= 0 && o0->id < K->nv && K->viewok[o0->id] && K->root[o0->id].kind) {
                    OkPlace q;                                        // a view slot takes a copy of what somebody else owns: nothing moves
                    int vk = ok_vsrc(K, val, &q, 0);                  // ...lent by a `case`, or out of a place this function does not own
                    if (vk != OKV_NOTLIN && !ok_case_lent(K, val, 0) && (vk != OKV_VIEW || q.k == OKP_LOCAL))
                        ok_fail(K, x, 0, "R-ESCAPE", "a value that is not lent stored into a slot that owes nothing", val ? val->id : -1);
                } else ok_escape(K, st, val, x, 0);
                OkPlace p = ok_place(K, o0, 0);
                bool lin = val && ok_lin(val->type);
                if (p.k != OKP_LOCAL) {
                    if (lin) ok_fail(K, x, 0, "R-BORROW (11.8 E021)", "a linear value stored into a place this function does not own", o0 ? o0->id : -1);
                    else if (ok_res(into, 0) && !x->in_unsafe)        // a plain value over what somebody else's place may still hold
                        ok_fail(K, x, 0, "R-OVERWRITE (11.8 E021)", "a store over a resource of a place this function does not own", o0 ? o0->id : -1);
                    break;
                }
                if (!ok_work(K, (uint64_t)p.n)) break;
                OkP sp = p.n == 1 ? ok_vprov(K, val, 0) : OK_PTOP;   // a whole aggregate: not followed
                // `v.a[i].k = 3`: some plain part of it. A typed store into a plain place misses every owned leaf; through a
                // cast in `unsafe` it could hit one, and the unsafe code answers for that. The address says what it points to, not the
                // value's alone: a field written `mov` is owed whatever its type.
                if (!lin && p.weak && K->root[p.root].kind == OKR_LENT && !(o0 && o0->type && ok_lin(o0->type->elem))) {
                    for (int32_t i = p.lo; i < p.lo + p.n; i++) if (K->leaf[i].ref) pv[i] = OK_PTOP;
                    break;
                }
                for (int32_t i = p.lo; i < p.lo + p.n; i++) {
                    if (refill) st[i] = (OkS)(K->pend_st[i - p.lo] | K->leaf[i].lfull);   // the moved element is filled
                    else {
                        if (K->leaf[i].owned && ok_lres(K, i, st[i]))
                            ok_fail(K, x, 0, "R-OVERWRITE (11.8 E021)", "a store over a resource that may still be held", p.root);
                        st[i] = p.weak ? (st[i] | K->leaf[i].lfull) : K->leaf[i].lfull;
                    }
                    if (K->leaf[i].ref) pv[i] = p.weak ? ok_pjoin(pv[i], sp) : sp;
                }
                if (refill) K->pend_root = -1;
                break;
            }
            case IR_CONSUME: {
                OkPlace p = ok_place(K, o0, 0), bp;
                IrValue *ix;
                bool dyn = p.k == OKP_LOCAL && ok_dyn_elem(K, o0, &bp, &ix) && bp.lo == p.lo && bp.n == p.n && K->pend_st &&
                           ok_work(K, (uint64_t)p.n);
                if (dyn) memcpy(K->pend_st, st + p.lo, sizeof *st * (size_t)p.n);   // before the move
                ok_move(K, st, &p, x, 0);
                if (dyn) { K->pend_root = p.root; K->pend_lo = p.lo; K->pend_n = p.n; K->pend_ix = ix; }
                if (nh < 16) hand[nh++] = o0;
                break;
            }
            case IR_CALL: {
                const IrFunc *g = ok_callee(K, x);
                const IrParam *pp = g ? g->params : NULL;
                // Through a function value: its type has each parameter's type and mode, and every function that
                // becomes a value of the type has those (E122). The call is judged by them, as by a callee's (ol1).
                const IrType *ft = g ? NULL : ok_ind_ft(x);
                if (g || ft) ok_coarg(K, x, g, ft);
                for (int k = x->aux.callee ? 0 : 1; k < x->n_operands; k++) {
                    IrValue *a = x->operands[k];
                    bool typed = ft && k - 1 < ft->n_fields && k - 1 < 64, handed = false;
                    bool owned = typed ? ir_fn_param_mode(ft, k - 1) == IR_PMODE_MOV : pp && pp->value && pp->value->owns;
                    const IrType *ptype = typed ? ft->fields[k - 1] : pp && pp->value ? pp->value->type : NULL;
                    for (int h = 0; h < nh; h++) handed |= hand[h] == a;
                    bool lent = typed ? ir_fn_param_mode(ft, k - 1) == IR_PMODE_VAR : pp && pp->is_var;
                    if (lent && ptype) ok_keep_lent(K, st, a, ptype->kind == IRT_PTR ? ptype->elem : ptype, x);
                    if (pp) pp = pp->next;
                    if (owned && handed) continue;                        // `consume %a; call f(%a)` (D-35)
                    OkPlace tmp;
                    if (!g && !typed && ok_vsrc(K, a, &tmp, 0) != OKV_NOTLIN) { ok_fail(K, x, 0, "R-CALL", "a linear argument to a call the kernel cannot see", a ? a->id : -1); break; }
                    if (owned) ok_moved_again(K, st, a, x);
                    ok_use(K, st, a, x);
                    if (owned && ok_hand_array(K, st, ptype, a, x)) continue;   // `rela([mk(), mk()])`
                    if (owned) ok_escape(K, st, a, x, 0);
                }
                if (!x->aux.callee) ok_use(K, st, o0, x);
                ok_refilled(K, st, pv, x, g);
                nh = 0;
                break;
            }
            case IR_STRUCT_NEW: case IR_SUM_NEW: case IR_ARRAY_NEW: case IR_MAKE_SLICE:
                for (int k = 0; k < x->n_operands; k++) {
                    IrValue *a = x->operands[k];
                    ok_moved_again(K, st, a, x);
                    ok_use(K, st, a, x);
                    const IrType *slot = x->op == IR_MAKE_SLICE ? NULL : ok_slot_type(x, k);
                    if (ok_hand_array(K, st, slot, a, x)) continue;   // an ARRAY goes in by its address
                    ok_keep(K, st, a, x->op == IR_MAKE_SLICE ? (x->result ? x->result->type : NULL) : ok_part_type(x, k), x, 0, "R-KEEP (07 E012)",
                            "a value that owes a release is given to a part that owes none");
                    ok_escape(K, st, a, x, 0);
                }
                break;
            case IR_SUM_PAYLOAD: {                 // R-MATCH: an owned payload takes the sum's ownership
                if (!x->result || x->result->id < 0 || x->result->id >= K->nv || K->root[x->result->id].kind != OKR_OWNER) {
                    // A plain field of the variant this block took the owned payloads of: the sum
                    // moved into those payloads, and this field stays where it is, as a plain field
                    // of a struct stays readable after its linear sibling is moved (`A(k, n)` with
                    // `mov k`, then n).
                    bool part = false;
                    for (int h = 0; h < npj; h++) part |= proj[h] == o0 && projv[h] == x->aux.sum.variant;
                    if (!part) ok_use(K, st, o0, x);
                    break;
                }
                bool again = false;                // the arm's other payload fields project the same value
                for (int h = 0; h < npj; h++) again |= proj[h] == o0;
                if (again) break;
                OkPlace p; ok_vsrc(K, o0, &p, 0);
                ok_move(K, st, &p, x, 0);
                if (npj < 16) { proj[npj] = o0; projv[npj++] = x->aux.sum.variant; }
                // The sum moves into the payloads this block takes, so a payload field of the
                // variant that owes a release and is never taken here is lost with it: `Both(a)`
                // for `Both { mov a, mov b }` leaks b (rs1 hole 16, multi_field m3).
                const IrType *st_ = o0 ? o0->type : NULL; int vk = x->aux.sum.variant;
                const IrType *vt = (st_ && st_->kind == IRT_SUM && st_->fields && vk >= 0 && vk < st_->n_fields) ? st_->fields[vk] : NULL;
                for (int fi = 0; vt && ok_agg(vt) && fi < vt->n_fields && fi < 64; fi++) {
                    if (!ok_fres(vt->fields[fi], 1)) continue;
                    bool taken = false;
                    for (const IrInstr *y = b->instrs; y && !taken; y = y->next)
                        taken = !y->ghost && y->op == IR_SUM_PAYLOAD && y->n_operands >= 1 && y->operands[0] == o0 &&
                                y->aux.sum.variant == vk && y->aux.sum.field == fi && y->result &&
                                y->result->id >= 0 && y->result->id < K->nv && K->root[y->result->id].kind == OKR_OWNER;
                    if (!taken) { ok_fail(K, x, 0, "R-LEAK (11.3 E003)", "a payload field that owes a release is never bound", p.k == OKP_LOCAL ? p.root : -1); break; }
                }
                break;
            }
            case IR_FUNC_REF: {                    // ic2: an address carries its function's modes
                // A call through a pointer reads each argument's mode from the pointer's type, so
                // every function's address must say what the function's parameters say: bit j of
                // fn_lent set exactly when parameter j does not own its argument, bit j of fn_var when it is `var`. The masks cover
                // 64 parameters; a call refuses a linear argument past them.
                const IrFunc *g = ok_callee(K, x);
                const IrType *ft = x->result ? x->result->type : NULL;
                if (ft && ft->kind == IRT_PTR && ft->elem) ft = ft->elem;
                if (!g || !ft || ft->kind != IRT_FUNC) {
                    if (ft && ft->kind == IRT_FUNC && ft->n_fields > 0)
                        ok_fail(K, x, 0, "R-CALL", "the address of a function whose parameters the kernel cannot see", x->result ? x->result->id : -1);
                    break;
                }
                int j = 0;
                for (const IrParam *q = g->params; q; q = q->next, j++)
                    if (j < 64 && (!q->value || (((ft->fn_lent >> j) & 1u) != 0) == q->value->owns || (((ft->fn_var >> j) & 1u) != 0) != q->is_var)) {
                        ok_fail(K, x, 0, "R-CALL", "a function's address typed with modes its parameters do not have", x->result ? x->result->id : -1);
                        break;
                    }
                if (!K->failed && j != ft->n_fields)
                    ok_fail(K, x, 0, "R-CALL", "a function's address typed with another number of parameters", x->result ? x->result->id : -1);
                break;
            }
            case IR_LOAD:                          // the `mov` lowering's load (its value an owner, a CONSUME next):
                if (x->result && x->result->id >= 0 && x->result->id < K->nv && K->root[x->result->id].kind == OKR_OWNER) {
                    OkPlace p = ok_place(K, o0, 0);   // a moved place is MOVED AGAIN (E002), as linearity names it
                    if (p.k == OKP_LOCAL && ok_work(K, (uint64_t)p.n))
                        for (int32_t i = p.lo; i < p.lo + p.n; i++)
                            if (st[i] & OK_M) { ok_fail(K, x, 0, "R-MOVE (11.3 E002)", "a place that may have been moved is moved again", p.root); break; }
                }
                ok_use(K, st, o0, x);
                break;
            default:
                for (int k = 0; k < x->n_operands; k++) ok_use(K, st, x->operands[k], x);
                break;
        }
        if (x->op != IR_CONSUME && x->op != IR_CONST && x->op != IR_FIELD_PTR && x->op != IR_ELEM_PTR &&
            x->op != IR_LOAD && x->op != IR_CAST && x->op != IR_CALL) nh = 0;
        if (x->result && x->result->id >= 0 && x->result->id < K->nv && K->root[x->result->id].kind)
            ok_define(K, st, pv, x->result->id, x->op != IR_ALLOCA, x);
    }
    if (b->term.kind == IR_TERM_BR_COND && !(K->failed && K->check)) ok_use(K, st, b->term.cond, NULL);
    if (b->term.kind != IR_TERM_RET || (K->failed && K->check)) return;
    IrValue *rv = b->term.cond; isize line = b->term.line;
    K->term_col = b->term.col;
    if (rv) {
        if (ok_res(rv->type, 0) && !ok_res(K->f->ret_type, 0))
            ok_fail(K, NULL, line, "R-RETURN (11.3 E140)", "a value that owes a release is returned as a plain one", rv->id);
        ok_use(K, st, rv, NULL);
        if (!ok_res(rv->type, 0)) ok_keep(K, st, rv, K->f->ret_type, NULL, line, "R-RETURN (11.3 E140)", "a value that owes a release is returned as a plain one");
        ok_escape(K, st, rv, NULL, line);
    }
    for (int32_t v = 0; v < K->nv; v++) {                                 // the exit: R-LEAK, R-BRANCH
        const OkRoot *r = &K->root[v];
        if (!r->kind || !ok_work(K, (uint64_t)r->n)) continue;
        for (int32_t i = r->first; i < r->first + r->n; i++) {
            if (r->kind == OKR_LENT) {                       // the caller's: it must be whole, and is not ours to release
                if (st[i] & OK_M) ok_fail(K, NULL, line, "R-BORROW (11.8 E020)", "a place lent to this function may be left moved at the return", v);
                continue;
            }
            if (K->leaf[i].owned && ok_lres(K, i, st[i]))         // released on some path: E016
                ok_fail(K, NULL, line, (st[i] & OK_M) ? "R-LEAK (11.13 E016)" : "R-LEAK (11.3 E003)",
                        "a resource may still be held at the return", v);
            if ((ok_lres(K, i, st[i]) || (r->linear && !r->hasres && (st[i] & OK_L))) && (st[i] & OK_M))
                ok_fail(K, NULL, line, "R-BRANCH (11.13 E016)", "consumed on some paths and not on others", v);
        }
    }
}
static int ok_succs(const IrBlock *b, const IrBlock **s) {
    int n = 0;
    if (b->term.kind == IR_TERM_BR) s[n++] = b->term.a;
    else if (b->term.kind == IR_TERM_BR_COND) { s[n++] = b->term.a; s[n++] = b->term.b; }
    else if (b->term.kind == IR_TERM_SWITCH) s[n++] = NULL;              // refused: lowering never makes one
    return n;
}

// ── the roots, once per function ──────────────────────────────────────────────────────────────
// The view slot a value addresses: the slot itself, or a field, element or cast of its address.
static int32_t ok_view_base(const OkK *K, const IrValue *v, int d) {
    if (!v || v->id < 0 || v->id >= K->nv || d > 64) return -1;
    const IrInstr *x = K->def[v->id];
    if (!x) return -1;
    if (x->op == IR_ALLOCA) return (x->result && x->result->view) ? v->id : -1;
    if ((x->op == IR_FIELD_PTR || x->op == IR_ELEM_PTR || x->op == IR_CAST) && x->n_operands >= 1) return ok_view_base(K, x->operands[0], d + 1);
    return -1;
}
// Argument k of call y goes to a SHARED reference parameter of a function with a body: `*T`, not
// `var`, not owned. Such a callee only reads through it (it is checked for that itself); an
// extern's body is not, so a view lent to one is not a view (as linearity.h's
// lin_call_param_shared).
static bool ok_shared_arg(OkK *K, const IrInstr *y, int k) {
    const IrFunc *g = y->aux.callee ? ok_callee(K, y) : NULL;
    if (!g || g->is_extern) return false;
    const IrParam *pp = g->params;
    for (int i = 0; i < k && pp; i++) pp = pp->next;
    const IrType *pt = pp && pp->value ? pp->value->type : NULL;
    return pt && !pp->value->owns && pt->kind == IRT_PTR && !pt->ptr_mut;
}
// IrValue.view is the lowering's word; the kernel takes it only where it checks. A slot is a view when its first use, in its
// own block, is the one store that fills it from a value that is not itself an address into a view, and every other use forms a
// field, element or cast address of it, loads through one, states a loan or lends one to a shared parameter. Then the slot holds a copy nothing
// is ever moved or released out of: what is loaded from it is lent as its original is, and R-BORROW stands against moving that.
// Using it, in whatever block, is using the original (ok_use), so R-READ stands against using it after the original was
// released. The store moves nothing and the slot owes nothing. A slot that fails any of this is an ordinary one: the
// store moves the value into it.
static bool ok_view_slots(OkK *K, const IrFunc *f) {
    K->viewok = JMEM_NEW(K->m, uint8_t, K->nv); K->viewval = JMEM_NEW(K->m, IrValue *, K->nv);
    int32_t *vblk = JMEM_NEW(K->m, int32_t, K->nv);
    if (!K->viewok || !K->viewval || !vblk) return false;
    memset(K->viewval, 0, sizeof *K->viewval * (size_t)K->nv);
    memset(K->viewok, 0, (size_t)K->nv);
    bool any = false;
    for (const IrBlock *b = f->blocks; b; b = b->next)
        for (const IrInstr *x = b->instrs; x; x = x->next)
            if (x->op == IR_ALLOCA && x->result && x->result->view && x->result->id >= 0 && x->result->id < K->nv && !x->ghost) {
                K->viewok[x->result->id] = 1; vblk[x->result->id] = b->id; any = true;
                bool seen = false;                 // the first use after the slot is the store that fills it
                for (const IrInstr *y = x->next; y && !seen; y = y->next) {
                    if (!ok_work(K, (uint64_t)y->n_operands + 1)) return false;
                    for (int k = 0; k < y->n_operands && !seen; k++)
                        if (ok_view_base(K, y->operands[k], 0) == x->result->id) {
                            seen = true;
                            if (!(y->op == IR_STORE && k == 0 && y->operands[0] == x->result && y->n_operands >= 2 &&
                                  ok_view_base(K, y->operands[1], 0) < 0)) K->viewok[x->result->id] = 0;
                        }
                }
            }
    if (!any) return true;
    for (const IrBlock *b = f->blocks; b; b = b->next) {
        for (const IrInstr *y = b->instrs; y; y = y->next) {
            if (!ok_work(K, (uint64_t)y->n_operands + 1)) return false;
            int nstore = 0;
            for (int k = 0; k < y->n_operands; k++) {
                int32_t r = ok_view_base(K, y->operands[k], 0);
                if (r < 0 || !K->viewok[r]) continue;
                bool ok = !y->ghost;
                if (ok) {
                    if ((y->op == IR_FIELD_PTR || y->op == IR_CAST) && k == 0) ;
                    else if (y->op == IR_ELEM_PTR && k == 0) ;
                    else if (y->op == IR_LOAD && k == 0 && y->result) ;         // lent, as the payload is (ok_case_lent)
                    else if (y->op == IR_BORROW || y->op == IR_BORROW_END) ;    // a loan stated on it: no code
                    else if (y->op == IR_CALL && ok_shared_arg(K, y, k)) ;
                    else if (y->op == IR_STORE && k == 0 && y->operands[0] && y->operands[0]->id == r && vblk[r] == b->id && ++nstore == 1 &&
                             y->n_operands >= 2 && ok_view_base(K, y->operands[1], 0) < 0) {
                        K->viewval[r] = y->operands[1];        // one filling store per slot: a second one anywhere refuses the view
                        for (const IrInstr *z = y->next; z; z = z->next)
                            if (z->op == IR_STORE && z->n_operands >= 1 && ok_view_base(K, z->operands[0], 0) == r) ok = false;
                    } else ok = false;
                }
                if (!ok) K->viewok[r] = 0;
            }
        }
        if (b->term.cond) { int32_t r = ok_view_base(K, b->term.cond, 0); if (r >= 0) K->viewok[r] = 0; }
    }
    return true;
}
static bool ok_setup(OkK *K, const IrFunc *f, const IrFunc *mod, JMem *m, uint64_t budget) {
    memset(K, 0, sizeof *K);
    K->f = f; K->mod = mod; K->m = m; K->budget = budget;
    K->nv = f->next_value_id > 0 ? f->next_value_id : 1; K->nb = f->next_block_id;
    K->def = JMEM_NEW(m, IrInstr *, K->nv); K->root = JMEM_NEW(m, OkRoot, K->nv);
    K->pl = JMEM_NEW(m, OkPlace, K->nv); K->pl_done = JMEM_NEW(m, uint8_t, K->nv);
    K->vp = JMEM_NEW(m, OkP, K->nv); K->vp_blk = JMEM_NEW(m, int32_t, K->nv); K->parx = JMEM_NEW(m, int32_t, K->nv);
    if (!K->def || !K->root || !K->pl || !K->pl_done || !K->vp || !K->vp_blk || !K->parx) return false;
    memset(K->vp_blk, 0xff, sizeof *K->vp_blk * (size_t)K->nv); memset(K->parx, 0, sizeof *K->parx * (size_t)K->nv);
    K->cur = -1;
    { int32_t k = 0;                                                       // parameter k is parx = k + 1
      for (IrParam *p = f->params; p; p = p->next, k++) if (p->value && p->value->id >= 0 && p->value->id < K->nv) K->parx[p->value->id] = k + 1; }
    memset(K->def, 0, sizeof *K->def * (size_t)K->nv); memset(K->root, 0, sizeof *K->root * (size_t)K->nv);
    memset(K->pl_done, 0, (size_t)K->nv);
    for (IrBlock *b = f->blocks; b; b = b->next) {
        if (b->id < 0 || b->id >= K->nb || b->phis) return false;         // lowering makes no φ
        for (IrInstr *x = b->instrs; x; x = x->next)
            if (x->result) { if (x->result->id < 0 || x->result->id >= K->nv || K->def[x->result->id]) return false; K->def[x->result->id] = x; }
    }
    if (!ok_view_slots(K, f)) return false;
    for (IrParam *p = f->params; p; p = p->next)                         // an owned parameter is a root
        if (p->value && p->value->owns && p->value->id >= 0 && p->value->id < K->nv)
            if (!ok_root(K, p->value->id, p->value->type, p->value->type && p->value->type->kind == IRT_ARRAY ? OKR_PLACE : OKR_OWNER, true, false)) return false;
    for (IrParam *p = f->params; p; p = p->next)                         // so is one lent `var`: its place, not its address
        if (ok_lent(p->value) && p->value->id >= 0 && p->value->id < K->nv)
            if (!ok_root(K, p->value->id, ok_lent(p->value), OKR_LENT, true, false)) return false;
    for (IrBlock *b = f->blocks; b; b = b->next)
        for (IrInstr *x = b->instrs; x; x = x->next) {
            if (!x->result || x->ghost) continue;
            int32_t r = x->result->id;
            if (x->op == IR_ALLOCA && x->aux.alloca_ty) {
                bool view = K->viewok[r];                                // a view slot owes nothing
                if (!ok_root(K, r, x->aux.alloca_ty, OKR_PLACE, x->result->owns && !view, !x->result->owns && !view)) return false;
            } else if ((x->op == IR_CALL || x->op == IR_STRUCT_NEW || x->op == IR_SUM_NEW || x->op == IR_ARRAY_NEW ||
                        x->op == IR_MAKE_SLICE) && ok_lin(x->result->type)) {
                if (!ok_root(K, r, x->result->type, OKR_OWNER, true, false)) return false;
            } else if (x->op == IR_LOAD && x->n_operands >= 1 && ok_lin(x->result->type)) {
                // the `mov` lowering: LOAD P; address arithmetic; CONSUME P — the loaded value is the owner now
                const IrInstr *c = x->next;
                // an index read between (`mov a[i]` reads i twice); never a second linear load, which
                // would make two owners of one value (`return f` beside a `defer` that moves f)
                while (c && (c->op == IR_CONST || c->op == IR_ELEM_PTR || c->op == IR_FIELD_PTR || c->op == IR_CAST ||
                             (c->op == IR_LOAD && !(c->result && ok_lin(c->result->type))))) c = c->next;
                if (c && c->op == IR_CONSUME && c->n_operands >= 1) {
                    OkPlace a = ok_place(K, x->operands[0], 0), b2 = ok_place(K, c->operands[0], 0), ba, bb;
                    IrValue *ia, *ib;                       // a computed index: the same element only by ok_same_index
                    bool same = c->operands[0] == x->operands[0] ||
                                (a.k == OKP_LOCAL && b2.k == OKP_LOCAL && !a.weak && !b2.weak && a.root == b2.root && a.lo == b2.lo && a.n == b2.n) ||
                                (ok_dyn_elem(K, x->operands[0], &ba, &ia) && ok_dyn_elem(K, c->operands[0], &bb, &ib) &&
                                 ba.root == bb.root && ba.lo == bb.lo && ba.n == bb.n && ok_same_index(K, ia, ib));
                    if (same && !ok_root(K, r, x->result->type, OKR_OWNER, true, false)) return false;
                }
            } else if (x->op == IR_CAST && x->unchecked && x->n_operands >= 1 && x->operands[0] &&
                       ok_lin(x->result->type) && !ok_lin(x->operands[0]->type)) {
                // `p as mov *T` inside `unsafe`: the unsafe code asserts it owns the pointer, as an
                // extern's `mov` result does, so the cast MAKES a resource (an owner, released like
                // any other). Outside `unsafe` a value cast into ownership has no owner the kernel
                // knows (R-ESCAPE): forging is the type checker's to refuse (pv1, hole 15).
                if (!ok_root(K, r, x->result->type, OKR_OWNER, true, false)) return false;
            } else if (x->op == IR_SUM_PAYLOAD && x->n_operands >= 1 && ok_fres(ok_payload_field(x), 1)) {
                OkPlace p; int k = ok_vsrc(K, x->operands[0], &p, 0);    // a payload of an OWNED sum is owned
                bool owned = p.k == OKP_LOCAL && K->root[p.root].kind != OKR_LENT && (k == OKV_OWNER || (k == OKV_VIEW && K->leaf[p.lo].owned)) &&
                             !ok_case_lent(K, x->operands[0], 0);        // `case &x` lends its payloads
                if (owned && !ok_root(K, r, x->result->type, OKR_OWNER, true, false)) return false;
                if (owned && !ok_res(x->result->type, 0)) {              // owed by the field's `mov`, not by its type (ok_lay_field)
                    for (int32_t i = K->root[r].first; i < K->root[r].first + K->root[r].n; i++) K->leaf[i].res = K->leaf[i].owe = 1;
                    K->root[r].hasres = 1;
                }
            }
        }
    memset(K->pl_done, 0, (size_t)K->nv);       // roots made after a place was first asked: ask again
    K->pend_root = -1; K->pend_st = JMEM_NEW(m, OkS, K->nleaf ? K->nleaf : 1);
    K->pred1 = JMEM_NEW(m, const IrBlock *, K->nb ? K->nb : 1);
    uint8_t *np = JMEM_NEW(m, uint8_t, K->nb ? K->nb : 1);
    if (!K->pend_st || !K->pred1 || !np) return false;
    memset(K->pred1, 0, sizeof *K->pred1 * (size_t)(K->nb ? K->nb : 1)); memset(np, 0, (size_t)(K->nb ? K->nb : 1));
    for (const IrBlock *b = f->blocks; b; b = b->next) {
        const IrBlock *sc[2]; int ns = ok_succs(b, sc);
        for (int j = 0; j < ns; j++) {
            if (!sc[j] || sc[j]->id < 0 || sc[j]->id >= K->nb || (j == 1 && sc[1] == sc[0])) continue;
            if (np[sc[j]->id] < 2) np[sc[j]->id]++;
            K->pred1[sc[j]->id] = b;
        }
    }
    for (int32_t i = 0; i < K->nb; i++) if (np[i] != 1) K->pred1[i] = NULL;
    return true;
}
// The state at the function's entry: an owned parameter and a lent place hold their value, every other leaf is Uninit.
static void ok_initial(const OkK *K, OkS *st, OkP *pv) {
    for (int32_t i = 0; i < K->nleaf; i++) { st[i] = OK_U; pv[i] = OK_PBOT; }
    for (IrParam *p = K->f->params; p; p = p->next) {
        if (!p->value || p->value->id < 0 || p->value->id >= K->nv) continue;
        const OkRoot *r = &K->root[p->value->id];
        for (int32_t i = r->kind ? r->first : 0; r->kind && i < r->first + r->n; i++) { st[i] = K->leaf[i].lfull; pv[i] = OK_PTOP; }
    }
}

// ── the edges: what a tag test says about the sum it tested (R-MATCH) ─────────────────────────
// On the edge where `sum_tag s == k` holds, s is variant k; where it fails, s is not. Only for a
// value that cannot change between the test and the branch: an owner (an SSA value), or a load in
// this block after which nothing in the block writes memory.
static bool ok_writes_none(const IrInstr *x) {
    for (; x; x = x->next)
        if (!ir_op_writes_nothing(x->op) || x->op == IR_CONSUME) return false;   // a move ends the sum it reads
    return true;
}
static bool ok_stable(const OkK *K, const IrBlock *b, IrValue *s) {
    if (!s || s->id < 0 || s->id >= K->nv) return false;
    if (K->root[s->id].kind == OKR_OWNER) return true;
    const IrInstr *d = K->def[s->id];
    if (!d || d->op != IR_LOAD) return false;
    // ★ A LOAD IN ANOTHER BLOCK is stable only back through SOLE predecessors that write nothing,
    // to the load's block, where nothing after the load writes: every path to this branch then
    // passes the load and no write after it. Anything else may have changed the place, and the tag
    // tested is the old value's (the first version read "not found in this block" as "nothing
    // after it writes" and narrowed the place by a stale tag). A `case` on a sum of three or more
    // variants tests its second tag one block after the load.
    for (int hop = 0; b && hop < 64; hop++) {
        const IrInstr *x = b->instrs;
        while (x && x != d) x = x->next;
        if (x) return ok_writes_none(x->next);
        if (!ok_writes_none(b->instrs) || b->id < 0 || b->id >= K->nb) return false;
        b = K->pred1[b->id];
    }
    return false;
}
static void ok_edge(OkK *K, const IrBlock *b, int j, OkS *st) {
    if (b->term.kind != IR_TERM_BR_COND || !b->term.cond || b->term.cond->id < 0 || b->term.cond->id >= K->nv) return;
    const IrInstr *c = K->def[b->term.cond->id];
    // A branch on a CONSTANT takes one side: the other edge carries no state (`if true { ... }`
    // with no else; its empty state marks the target unreachable from here).
    if (c && c->op == IR_CONST && b->term.a != b->term.b) {
        if ((c->aux.imm != 0) != (j == 0)) memset(st, 0, sizeof *st * (size_t)K->nleaf);
        return;
    }
    if (!c || c->op != IR_ICMP || c->n_operands != 2 || (c->aux.cmp != IR_CMP_EQ && c->aux.cmp != IR_CMP_NE)) return;
    for (int side = 0; side < 2; side++) {
        IrValue *a = c->operands[side], *kv = c->operands[1 - side];
        const IrInstr *t = (a && a->id >= 0 && a->id < K->nv) ? K->def[a->id] : NULL;
        const IrInstr *kc = (kv && kv->id >= 0 && kv->id < K->nv) ? K->def[kv->id] : NULL;
        if (!t || t->op != IR_SUM_TAG || t->n_operands < 1 || !kc || kc->op != IR_CONST) continue;
        IrValue *sv = t->operands[0];
        OkPlace p; int vk = ok_vsrc(K, sv, &p, 0);
        if ((vk != OKV_OWNER && vk != OKV_VIEW) || p.k != OKP_LOCAL || p.n != 1 || p.weak || !ok_stable(K, b, sv)) return;
        OkS full = K->leaf[p.lo].lfull & ~(OkS)OK_L;
        if (!full || kc->aux.imm < 0 || kc->aux.imm >= K->leaf[p.lo].ty->n_fields) return;
        OkS vk_bit = (OkS)1 << (OK_VSHIFT + kc->aux.imm);
        bool is_k = (c->aux.cmp == IR_CMP_EQ) == (j == 0);         // edge a is the comparison's true side
        OkS live = st[p.lo] & full;
        live = is_k ? (live & vk_bit) : (live & ~vk_bit);
        st[p.lo] = (st[p.lo] & ~(full | (OkS)OK_L)) | live | (live ? (OkS)OK_L : 0);
        return;
    }
}

// ── the check ─────────────────────────────────────────────────────────────────────────────────
// `w[b]` is block b's entry state (nleaf words). Accepts iff the entry block's state holds the
// initial one, every edge's out-state is contained in its target's, and no rule fails anywhere.
// A leaf with NO state marks its block unreachable: every leaf's set is nonempty at the entry, and
// only an edge whose tag test cannot hold empties one, so the edge checks keep every reached
// block's sets nonempty. Such a block is not run (its code never executes).
// in: W1, each block's entry state; pin: W2, the provenance of its references; wc: W3, the write
// claims (see OkK)
typedef struct { int32_t nb, nleaf; OkS **in; OkP **pin; const IrFunc *const *wc_fn; const uint64_t *wc_w; int32_t wc_n; } OkWitness;
static bool ok_dead(const OkK *K, const OkS *s) { for (int32_t i = 0; i < K->nleaf; i++) if (!s[i]) return true; return false; }
static bool own_kernel_check(OkK *K, const OkWitness *w, char *why, size_t whycap) {
    K->check = true; K->failed = false; K->why = why; K->whycap = whycap; K->work = 0;
    K->fail_rule = NULL; K->fail_v = -1; K->fail_line = K->fail_col = 0;
    if (why && whycap) why[0] = 0;
    if (!w || w->nb != K->nb || w->nleaf != K->nleaf || !w->in || !w->pin || w->wc_n < 0 || (w->wc_n && (!w->wc_fn || !w->wc_w))) { ok_fail(K, NULL, 0, "WITNESS", "its shape is not this function's", -1); return false; }
    K->wc_fn = w->wc_fn; K->wc_w = w->wc_w; K->wc_n = w->wc_n;
    int32_t nl = K->nleaf ? K->nleaf : 1;
    OkS *st = JMEM_NEW(K->m, OkS, nl), *init = JMEM_NEW(K->m, OkS, nl), *es = JMEM_NEW(K->m, OkS, nl);
    OkP *pv = JMEM_NEW(K->m, OkP, nl), *pinit = JMEM_NEW(K->m, OkP, nl);
    if (!st || !init || !es || !pv || !pinit) { ok_fail(K, NULL, 0, "MEMORY", "the caller's region is full", -1); return false; }
    ok_initial(K, init, pinit);
    const IrBlock *e = K->f->entry;
    if (!e || e->id < 0 || e->id >= K->nb || !w->in[e->id] || !w->pin[e->id]) { ok_fail(K, NULL, 0, "WITNESS", "no entry state", -1); return false; }
    for (int32_t i = 0; i < K->nleaf; i++)
        if ((init[i] & ~w->in[e->id][i]) || !ok_pin(pinit[i], w->pin[e->id][i])) { ok_fail(K, NULL, 0, "WITNESS", "the entry state does not hold the initial one", i); return false; }
    for (const IrBlock *b = K->f->blocks; b && !K->failed; b = b->next) {
        if (b->id < 0 || b->id >= K->nb || !w->in[b->id] || !w->pin[b->id]) { ok_fail(K, NULL, 0, "WITNESS", "a block with no state", b->id); return false; }
        if (K->nleaf && ok_dead(K, w->in[b->id])) continue;
        memcpy(st, w->in[b->id], sizeof *st * (size_t)K->nleaf);
        memcpy(pv, w->pin[b->id], sizeof *pv * (size_t)K->nleaf);
        ok_block(K, b, st, pv);
        const IrBlock *s[2]; int ns = ok_succs(b, s);
        for (int j = 0; j < ns && !K->failed; j++) {
            if (!s[j] || s[j]->id < 0 || s[j]->id >= K->nb || !w->in[s[j]->id] || !w->pin[s[j]->id]) { ok_fail(K, NULL, 0, "WITNESS", "an edge to a block with no state", b->id); break; }
            if (!ok_work(K, (uint64_t)K->nleaf)) break;
            memcpy(es, st, sizeof *es * (size_t)K->nleaf);
            ok_edge(K, b, j, es);
            for (int32_t i = 0; i < K->nleaf; i++)
                if ((es[i] & ~w->in[s[j]->id][i]) || !ok_pin(pv[i], w->pin[s[j]->id][i])) { ok_fail(K, NULL, 0, "WITNESS", "not inductive: an edge leaves a state its target does not hold", s[j]->id); break; }
        }
    }
    return !K->failed;
}
#endif // LAIN_JUDGE_OWN_KERNEL_H
