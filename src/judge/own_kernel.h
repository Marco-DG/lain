#ifndef LAIN_JUDGE_OWN_KERNEL_H
#define LAIN_JUDGE_OWN_KERNEL_H
// own_kernel.h — the OWNERSHIP KERNEL, linearity part (ok1; the design and its measurements are
// local/internal/design/ownership_certificates.md). TRUSTED, and kept small: it is to the ownership
// analyses what kernel.h is to the proof search. Today it runs only in `--own-kernel=shadow`
// (analysis/own_shadow.h), where its verdict is compared with linearity.h's and changes nothing. It decides whether a WITNESS (the
// state of every tracked place at every block's entry) is an inductive invariant of a function
// under the rules below, and whether that invariant implies the function's ownership obligations.
// It searches nothing: one pass over each block, in block-list order. The witness comes from the
// untrusted side (own_finder.h computes the least one; an analysis may write its own).
//
// THE STATE (spec 11.2, "Linear states"): per LEAF of each tracked ROOT, the SET of states the leaf
// may be in: U (Uninit), L (Unconsumed: holds a value), M (Consumed). A set, so a join is a union
// and a check asks "may it be M?" A leaf that is a SUM of at most OK_VARIANTS variants also says
// WHICH variants it may hold while L (one bit each): a tag test narrows them on each edge, so the
// arm of a variant that owns nothing holds no resource, and the impossible fall-through of an
// exhaustive match is left with no state at all, which marks it unreachable. A ROOT is an alloca, an owned parameter, or an OWNER value (a
// linear value that came into being here: a call's result, an aggregate built here, a payload
// taken out of an owned sum, a load a `mov` turned into the moved value). A root's leaves are its
// type's scalar positions: every field at every depth, every element of an array of at most
// OK_MAX_LEAVES leaves; a longer array is ONE leaf, updated weakly. A place a projection cannot
// name exactly (a computed index, a cast) is its enclosing range, updated weakly: S ∪ {new}.
//
// THE RULES, each tied to its clause (the refusal names it):
//   R-READ      11.3 E001  a place read, borrowed or compared may not be M at any leaf under it
//   R-MOVE      11.3 E002  a place moved (CONSUME, or a linear value handed to a new owner) may not
//                          be M at any leaf under it; it becomes M
//   R-OVERWRITE 11.8 E021  a store may not cover an owned resource leaf that may be L
//   R-BORROW    11.8 E020  nothing is moved out of, and no linear value stored into, a place this
//                          function does not own (a borrowed parameter, anything reached through a
//                          loaded pointer)
//   R-MATCH     15, LANGUAGE 4.3  reading a tag moves nothing; taking a payload that owes a release
//                          out of an owned sum moves the sum (the payload is the owner now)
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
// WHAT IT BELIEVES: the IR (lowering), its types' `linear`/`owns` flags and parameter modes, and
// an extern's declared parameter modes. Uninitialised reads (E005) are definite initialisation's
// rule over the same state, not checked here yet.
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

typedef struct { const IrType *ty; uint8_t res, owned; OkS lfull; } OkLeaf;   // lfull: L and every variant
enum { OKR_NONE, OKR_PLACE, OKR_OWNER };
typedef struct { int32_t first, n; uint8_t kind, linear, hasres; const IrType *ty; } OkRoot;
enum { OKP_FOREIGN, OKP_LOCAL };
typedef struct { uint8_t k, weak, stop; int32_t root, lo, n; const IrType *ty; } OkPlace;
enum { OKV_NOTLIN, OKV_OWNER, OKV_VIEW, OKV_UNKNOWN };

typedef struct {
    const IrFunc *f, *mod; JMem *m;
    int32_t nv, nb, nleaf, cleaf;
    IrInstr **def; OkRoot *root; OkLeaf *leaf;
    OkPlace *pl; uint8_t *pl_done;
    uint64_t work, budget;
    bool check, failed; char *why; size_t whycap;
} OkK;

static void ok_fail(OkK *K, const IrInstr *at, isize line, const char *rule, const char *what, int32_t v) {
    if (!K->check || K->failed) return;
    K->failed = true;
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
    if (l->lfull == OK_L) return true;
    for (int k = 0; k < l->ty->n_fields; k++)
        if (((s >> (OK_VSHIFT + k)) & 1u) && ok_res(l->ty->fields[k], 1)) return true;
    return false;
}

// ── types: what owes a release, what is linear, how many leaves ───────────────────────────────
// A release obligation (a RESOURCE): a linear non-aggregate (a `mov` pointer, slice or scalar:
// LANGUAGE 4.3, "whatever the field's type"), an aggregate holding one, and an aggregate whose
// fields the IR does not show (fail-closed: what cannot be seen is assumed to own).
static bool ok_res(const IrType *t, int d) {
    if (!t) return false;
    if (d > OK_DEPTH) return true;
    if (t->kind == IRT_STRUCT || t->kind == IRT_SUM) {
        if (t->n_fields <= 0 || !t->fields) return t->linear;
        for (int i = 0; i < t->n_fields; i++) if (ok_res(t->fields[i], d + 1)) return true;
        return false;
    }
    if (t->kind == IRT_ARRAY) return ok_res(t->elem, d + 1);
    return t->linear;
}
static bool ok_lin(const IrType *t) { return t && (t->linear || ok_res(t, 0)); }
static bool ok_agg(const IrType *t) { return t && t->kind == IRT_STRUCT && t->n_fields > 0 && t->fields; }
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
static void ok_lay(OkK *K, const IrType *t, int d, uint8_t owned, int32_t *at) {
    if (t && d <= OK_DEPTH && ok_agg(t)) {
        for (int i = 0; i < t->n_fields; i++) ok_lay(K, t->fields[i], d + 1, owned, at);
        return;
    }
    if (t && d <= OK_DEPTH && t->kind == IRT_ARRAY && t->array_len > 0 && !ok_summary(t) && ok_count(t, d) > 1) {
        for (int64_t k = 0; k < t->array_len; k++) ok_lay(K, t->elem, d + 1, owned, at);
        return;
    }
    OkLeaf *l = &K->leaf[(*at)++];
    l->ty = t; l->res = (uint8_t)ok_res(t, d); l->owned = owned; l->lfull = OK_L;
    if (t && t->kind == IRT_SUM && t->fields && t->n_fields > 0 && t->n_fields <= OK_VARIANTS)
        l->lfull |= (((OkS)1 << t->n_fields) - 1) << OK_VSHIFT;
}
// Lay out root v of type t. `destruct`: R-DESTRUCT — only the leaves under a depth-1 field that is
// itself an aggregate stay owned.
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
    if (whole) { nl[at].ty = t; nl[at].res = (uint8_t)ok_res(t, 0); nl[at].owned = owned; nl[at].lfull = OK_L; at++; }
    else if (destruct && ok_agg(t)) {
        for (int i = 0; i < t->n_fields; i++) {
            const IrType *ft = t->fields[i];
            ok_lay(K, ft, 1, (uint8_t)(ft && (ft->kind == IRT_STRUCT || ft->kind == IRT_SUM || ft->kind == IRT_ARRAY)), &at);
        }
    } else ok_lay(K, t, 0, owned, &at);
    K->nleaf = at;
    for (int32_t i = r->first; i < at; i++) r->hasres |= K->leaf[i].res;
    return at == r->first + r->n;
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
        if (p.k == OKP_LOCAL && !p.stop) {
            const IrType *t = p.ty;
            if (x->op == IR_CAST) p.weak = p.stop = 1;                  // a punned view: all of it, weakly
            else if (x->op == IR_FIELD_PTR) {
                int i = x->aux.field_idx;
                if (!ok_agg(t) || i < 0 || i >= t->n_fields) p.weak = p.stop = 1;
                else {
                    for (int k = 0; k < i; k++) p.lo += (int32_t)ok_count(t->fields[k], 1);
                    p.n = (int32_t)ok_count(t->fields[i], 1); p.ty = t->fields[i];
                }
            } else {                                                      // ELEM_PTR
                IrInstr *ix = (x->n_operands >= 2 && x->operands[1] && x->operands[1]->id >= 0 &&
                               x->operands[1]->id < K->nv) ? K->def[x->operands[1]->id] : NULL;
                if (!t || t->kind != IRT_ARRAY || ok_summary(t) || ok_count(t, 1) <= 1) p.weak = p.stop = 1;
                else if (ix && ix->op == IR_CONST && ix->aux.imm >= 0 && ix->aux.imm < t->array_len) {
                    int32_t e = (int32_t)ok_count(t->elem, 1);
                    p.lo += (int32_t)ix->aux.imm * e; p.n = e; p.ty = t->elem;
                } else p.weak = p.stop = 1;                               // a computed index: every element
            }
        }
    }
    K->pl[v->id] = p; K->pl_done[v->id] = 1;
    return p;
}
// Where a linear value comes from: an OWNER root (itself), a VIEW of the place it was loaded from,
// or nothing known. Casts are transparent: `libc_free(mov p as *void)` hands over p.
static int ok_vsrc(OkK *K, IrValue *v, OkPlace *pl, int d) {
    memset(pl, 0, sizeof *pl); pl->k = OKP_FOREIGN; pl->root = -1;
    if (!v || v->id < 0 || v->id >= K->nv || d > 64) return OKV_UNKNOWN;
    IrInstr *x = K->def[v->id];
    if (x && x->op == IR_CAST && x->n_operands >= 1 && K->root[v->id].kind != OKR_OWNER) {
        int k = ok_vsrc(K, x->operands[0], pl, d + 1);
        if (k != OKV_NOTLIN || !ok_lin(v->type)) return k;
    }
    if (!ok_lin(v->type)) return OKV_NOTLIN;
    if (K->root[v->id].kind) { *pl = ok_place(K, v, 0); return K->root[v->id].kind == OKR_OWNER ? OKV_OWNER : OKV_VIEW; }
    if (!x || x->op == IR_SUM_PAYLOAD) return OKV_VIEW;           // a borrowed parameter, a borrowed payload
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
// A linear value handed to a new owner (a store, an owned argument, an aggregate, a return).
static void ok_escape(OkK *K, OkS *st, IrValue *v, const IrInstr *at, isize line) {
    OkPlace p; int k = ok_vsrc(K, v, &p, 0);
    if (k == OKV_NOTLIN) return;
    if (k == OKV_UNKNOWN) { ok_fail(K, at, line, "R-ESCAPE", "a linear value of no known owner is handed over", v ? v->id : -1); return; }
    ok_move(K, st, &p, at, line);
}
// An operand used in place: an address of a local place is a read of it; a VIEW is a read of its place.
static void ok_use(OkK *K, OkS *st, IrValue *v, const IrInstr *at) {
    if (!v || v->id < 0 || v->id >= K->nv) return;
    OkPlace p = ok_place(K, v, 0);
    if (p.k == OKP_LOCAL) { ok_read(K, st, &p, at); return; }
    if (ok_vsrc(K, v, &p, 0) == OKV_VIEW) ok_read(K, st, &p, at);
}
// A root (re)defined: R-SCOPE, then every leaf takes `s`.
static void ok_define(OkK *K, OkS *st, int32_t v, bool live, const IrInstr *at) {
    const OkRoot *r = &K->root[v];
    if (!ok_work(K, (uint64_t)r->n)) return;
    for (int32_t i = r->first; i < r->first + r->n; i++) {
        if (K->leaf[i].owned && ok_lres(K, i, st[i]))
            ok_fail(K, at, 0, "R-SCOPE (11.3 E003)", "a resource is lost when its root is entered again", v);
        st[i] = live ? K->leaf[i].lfull : (OkS)OK_U;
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
static const IrFunc *ok_callee(OkK *K, const IrInstr *c) {
    const IrName *n = c->aux.callee;
    if (!n) return NULL;
    for (const IrFunc *g = K->mod; g; g = g->next)
        if (ok_work(K, 1) && g->name && g->name->length == n->length && memcmp(g->name->name, n->name, (size_t)n->length) == 0) return g;
    return NULL;
}
static void ok_block(OkK *K, const IrBlock *b, OkS *st) {
    IrValue *hand[16]; int nh = 0;                 // the places the CONSUMEs before a call hand over
    IrValue *proj[16]; int npj = 0;                // the owned sums this block has taken a payload from
    for (const IrInstr *x = b->instrs; x && !(K->failed && K->check); x = x->next) {
        if (x->ghost) continue;                    // never emitted (ir/ghost.h)
        IrValue *o0 = x->n_operands >= 1 ? x->operands[0] : NULL;
        switch (x->op) {
            case IR_FIELD_PTR: case IR_ELEM_PTR:   // forming a sub-place's address is not a use (D-31)
                for (int k = 1; k < x->n_operands; k++) ok_use(K, st, x->operands[k], x);
                break;
            case IR_STORE: {
                IrValue *val = x->n_operands >= 2 ? x->operands[1] : NULL;
                ok_use(K, st, val, x);
                ok_escape(K, st, val, x, 0);
                OkPlace p = ok_place(K, o0, 0);
                bool lin = val && ok_lin(val->type);
                if (p.k != OKP_LOCAL) {
                    if (lin) ok_fail(K, x, 0, "R-BORROW (11.8 E021)", "a linear value stored into a place this function does not own", o0 ? o0->id : -1);
                    break;
                }
                if (!ok_work(K, (uint64_t)p.n)) break;
                for (int32_t i = p.lo; i < p.lo + p.n; i++) {
                    if (K->leaf[i].owned && ok_lres(K, i, st[i]))
                        ok_fail(K, x, 0, "R-OVERWRITE (11.8 E021)", "a store over a resource that may still be held", p.root);
                    st[i] = p.weak ? (st[i] | K->leaf[i].lfull) : K->leaf[i].lfull;
                }
                break;
            }
            case IR_CONSUME: {
                OkPlace p = ok_place(K, o0, 0);
                ok_move(K, st, &p, x, 0);
                if (nh < 16) hand[nh++] = o0;
                break;
            }
            case IR_CALL: {
                const IrFunc *g = ok_callee(K, x);
                const IrParam *pp = g ? g->params : NULL;
                for (int k = x->aux.callee ? 0 : 1; k < x->n_operands; k++) {
                    IrValue *a = x->operands[k];
                    bool owned = pp && pp->value && pp->value->owns, handed = false;
                    for (int h = 0; h < nh; h++) handed |= hand[h] == a;
                    if (pp) pp = pp->next;
                    if (owned && handed) continue;                        // `consume %a; call f(%a)` (D-35)
                    OkPlace tmp;
                    if (!g && ok_vsrc(K, a, &tmp, 0) != OKV_NOTLIN) { ok_fail(K, x, 0, "R-CALL", "a linear argument to a call the kernel cannot see", a ? a->id : -1); break; }
                    ok_use(K, st, a, x);
                    if (owned) ok_escape(K, st, a, x, 0);
                }
                if (!x->aux.callee) ok_use(K, st, o0, x);
                nh = 0;
                break;
            }
            case IR_STRUCT_NEW: case IR_SUM_NEW: case IR_ARRAY_NEW: case IR_MAKE_SLICE:
                for (int k = 0; k < x->n_operands; k++) {
                    IrValue *a = x->operands[k];
                    ok_use(K, st, a, x);
                    // An ARRAY goes into an aggregate by its ADDRESS, a pointer to its first element:
                    // `struct_new (%tmp)` for `W([mk(), mk()])`, %tmp the array built in place. The
                    // array moves into the new value, so the place moves (the new root holds its
                    // resources); out of a place this function does not own, that is R-BORROW; and a
                    // place of another shape than the slot's array is refused, not guessed at.
                    const IrType *slot = x->op == IR_MAKE_SLICE ? NULL : ok_slot_type(x, k);
                    if (slot && slot->kind == IRT_ARRAY && ok_lin(slot) && a && a->type && a->type->kind == IRT_PTR) {
                        OkPlace p = ok_place(K, a, 0);
                        if (p.k == OKP_LOCAL && !(p.ty && p.ty->kind == IRT_ARRAY && p.ty->array_len == slot->array_len))
                            ok_fail(K, x, 0, "R-ESCAPE", "a linear array handed over through a pointer to a place of another shape", a->id);
                        else ok_move(K, st, &p, x, 0);
                        continue;
                    }
                    ok_escape(K, st, a, x, 0);
                }
                break;
            case IR_SUM_PAYLOAD: {                 // R-MATCH: an owned payload takes the sum's ownership
                if (!x->result || x->result->id < 0 || x->result->id >= K->nv || K->root[x->result->id].kind != OKR_OWNER) { ok_use(K, st, o0, x); break; }
                bool again = false;                // the arm's other payload fields project the same value
                for (int h = 0; h < npj; h++) again |= proj[h] == o0;
                if (again) break;
                OkPlace p; ok_vsrc(K, o0, &p, 0);
                ok_move(K, st, &p, x, 0);
                if (npj < 16) proj[npj++] = o0;
                break;
            }
            default:
                for (int k = 0; k < x->n_operands; k++) ok_use(K, st, x->operands[k], x);
                break;
        }
        if (x->op != IR_CONSUME && x->op != IR_CONST && x->op != IR_FIELD_PTR && x->op != IR_ELEM_PTR &&
            x->op != IR_LOAD && x->op != IR_CAST && x->op != IR_CALL) nh = 0;
        if (x->result && x->result->id >= 0 && x->result->id < K->nv && K->root[x->result->id].kind)
            ok_define(K, st, x->result->id, x->op != IR_ALLOCA, x);
    }
    if (b->term.kind == IR_TERM_BR_COND && !(K->failed && K->check)) ok_use(K, st, b->term.cond, NULL);
    if (b->term.kind != IR_TERM_RET || (K->failed && K->check)) return;
    IrValue *rv = b->term.cond; isize line = b->term.line;
    if (rv) {
        if (ok_res(rv->type, 0) && !ok_res(K->f->ret_type, 0))
            ok_fail(K, NULL, line, "R-RETURN (11.3 E140)", "a value that owes a release is returned as a plain one", rv->id);
        ok_use(K, st, rv, NULL);
        ok_escape(K, st, rv, NULL, line);
    }
    for (int32_t v = 0; v < K->nv; v++) {                                 // the exit: R-LEAK, R-BRANCH
        const OkRoot *r = &K->root[v];
        if (!r->kind || !ok_work(K, (uint64_t)r->n)) continue;
        for (int32_t i = r->first; i < r->first + r->n; i++) {
            if (K->leaf[i].owned && ok_lres(K, i, st[i]))
                ok_fail(K, NULL, line, "R-LEAK (11.3 E003)", "a resource may still be held at the return", v);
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
static bool ok_setup(OkK *K, const IrFunc *f, const IrFunc *mod, JMem *m, uint64_t budget) {
    memset(K, 0, sizeof *K);
    K->f = f; K->mod = mod; K->m = m; K->budget = budget;
    K->nv = f->next_value_id > 0 ? f->next_value_id : 1; K->nb = f->next_block_id;
    K->def = JMEM_NEW(m, IrInstr *, K->nv); K->root = JMEM_NEW(m, OkRoot, K->nv);
    K->pl = JMEM_NEW(m, OkPlace, K->nv); K->pl_done = JMEM_NEW(m, uint8_t, K->nv);
    if (!K->def || !K->root || !K->pl || !K->pl_done) return false;
    memset(K->def, 0, sizeof *K->def * (size_t)K->nv); memset(K->root, 0, sizeof *K->root * (size_t)K->nv);
    memset(K->pl_done, 0, (size_t)K->nv);
    for (IrBlock *b = f->blocks; b; b = b->next) {
        if (b->id < 0 || b->id >= K->nb || b->phis) return false;         // lowering makes no φ
        for (IrInstr *x = b->instrs; x; x = x->next)
            if (x->result) { if (x->result->id < 0 || x->result->id >= K->nv || K->def[x->result->id]) return false; K->def[x->result->id] = x; }
    }
    for (IrParam *p = f->params; p; p = p->next)                         // an owned parameter is a root
        if (p->value && p->value->owns && p->value->id >= 0 && p->value->id < K->nv)
            if (!ok_root(K, p->value->id, p->value->type, p->value->type && p->value->type->kind == IRT_ARRAY ? OKR_PLACE : OKR_OWNER, true, false)) return false;
    for (IrBlock *b = f->blocks; b; b = b->next)
        for (IrInstr *x = b->instrs; x; x = x->next) {
            if (!x->result || x->ghost) continue;
            int32_t r = x->result->id;
            if (x->op == IR_ALLOCA && x->aux.alloca_ty) {
                if (!ok_root(K, r, x->aux.alloca_ty, OKR_PLACE, x->result->owns, !x->result->owns)) return false;
            } else if ((x->op == IR_CALL || x->op == IR_STRUCT_NEW || x->op == IR_SUM_NEW || x->op == IR_ARRAY_NEW ||
                        x->op == IR_MAKE_SLICE) && ok_lin(x->result->type)) {
                if (!ok_root(K, r, x->result->type, OKR_OWNER, true, false)) return false;
            } else if (x->op == IR_LOAD && x->n_operands >= 1 && ok_lin(x->result->type)) {
                // the `mov` lowering: LOAD P; address arithmetic; CONSUME P — the loaded value is the owner now
                const IrInstr *c = x->next;
                while (c && (c->op == IR_CONST || c->op == IR_ELEM_PTR || c->op == IR_FIELD_PTR || c->op == IR_CAST)) c = c->next;
                if (c && c->op == IR_CONSUME && c->n_operands >= 1) {
                    OkPlace a = ok_place(K, x->operands[0], 0), b2 = ok_place(K, c->operands[0], 0);
                    bool same = c->operands[0] == x->operands[0] ||
                                (a.k == OKP_LOCAL && b2.k == OKP_LOCAL && a.root == b2.root && a.lo == b2.lo && a.n == b2.n);
                    if (same && !ok_root(K, r, x->result->type, OKR_OWNER, true, false)) return false;
                }
            } else if (x->op == IR_SUM_PAYLOAD && x->n_operands >= 1 && ok_res(x->result->type, 0)) {
                OkPlace p; int k = ok_vsrc(K, x->operands[0], &p, 0);    // a payload of an OWNED sum is owned
                bool owned = p.k == OKP_LOCAL && (k == OKV_OWNER || (k == OKV_VIEW && K->leaf[p.lo].owned));
                if (owned && !ok_root(K, r, x->result->type, OKR_OWNER, true, false)) return false;
            }
        }
    memset(K->pl_done, 0, (size_t)K->nv);       // roots made after a place was first asked: ask again
    return true;
}
// The state at the function's entry: an owned parameter holds its value, every other leaf is Uninit.
static void ok_initial(const OkK *K, OkS *st) {
    for (int32_t i = 0; i < K->nleaf; i++) st[i] = OK_U;
    for (IrParam *p = K->f->params; p; p = p->next) {
        if (!p->value || p->value->id < 0 || p->value->id >= K->nv) continue;
        const OkRoot *r = &K->root[p->value->id];
        for (int32_t i = r->kind ? r->first : 0; r->kind && i < r->first + r->n; i++) st[i] = K->leaf[i].lfull;
    }
}

// ── the edges: what a tag test says about the sum it tested (R-MATCH) ─────────────────────────
// On the edge where `sum_tag s == k` holds, s is variant k; where it fails, s is not. Only for a
// value that cannot change between the test and the branch: an owner (an SSA value), or a load in
// this block after which nothing in the block writes memory.
static bool ok_stable(const OkK *K, const IrBlock *b, IrValue *s) {
    if (!s || s->id < 0 || s->id >= K->nv) return false;
    if (K->root[s->id].kind == OKR_OWNER) return true;
    const IrInstr *d = K->def[s->id];
    if (!d || d->op != IR_LOAD) return false;
    const IrInstr *x = b->instrs;
    while (x && x != d) x = x->next;
    // ★ A LOAD IN ANOTHER BLOCK IS NOT STABLE: a store on the way to this block may have changed the
    // place, and the tag tested is the old value's. The first version read "not found in this block"
    // as "nothing after it writes" and narrowed the place by a stale tag.
    if (!x) return false;
    for (x = x->next; x; x = x->next)
        if (x->op == IR_STORE || x->op == IR_CALL || x->op == IR_CONSUME || x->op == IR_OPAQUE) return false;
    return true;
}
static void ok_edge(OkK *K, const IrBlock *b, int j, OkS *st) {
    if (b->term.kind != IR_TERM_BR_COND || !b->term.cond || b->term.cond->id < 0 || b->term.cond->id >= K->nv) return;
    const IrInstr *c = K->def[b->term.cond->id];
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
typedef struct { int32_t nb, nleaf; OkS **in; } OkWitness;
static bool ok_dead(const OkK *K, const OkS *s) { for (int32_t i = 0; i < K->nleaf; i++) if (!s[i]) return true; return false; }
static bool own_kernel_check(OkK *K, const OkWitness *w, char *why, size_t whycap) {
    K->check = true; K->failed = false; K->why = why; K->whycap = whycap; K->work = 0;
    if (why && whycap) why[0] = 0;
    if (!w || w->nb != K->nb || w->nleaf != K->nleaf || !w->in) { ok_fail(K, NULL, 0, "WITNESS", "its shape is not this function's", -1); return false; }
    OkS *st = JMEM_NEW(K->m, OkS, K->nleaf ? K->nleaf : 1), *init = JMEM_NEW(K->m, OkS, K->nleaf ? K->nleaf : 1),
        *es = JMEM_NEW(K->m, OkS, K->nleaf ? K->nleaf : 1);
    if (!st || !init || !es) { ok_fail(K, NULL, 0, "MEMORY", "the caller's region is full", -1); return false; }
    ok_initial(K, init);
    const IrBlock *e = K->f->entry;
    if (!e || e->id < 0 || e->id >= K->nb || !w->in[e->id]) { ok_fail(K, NULL, 0, "WITNESS", "no entry state", -1); return false; }
    for (int32_t i = 0; i < K->nleaf; i++)
        if (init[i] & ~w->in[e->id][i]) { ok_fail(K, NULL, 0, "WITNESS", "the entry state does not hold the initial one", i); return false; }
    for (const IrBlock *b = K->f->blocks; b && !K->failed; b = b->next) {
        if (b->id < 0 || b->id >= K->nb || !w->in[b->id]) { ok_fail(K, NULL, 0, "WITNESS", "a block with no state", b->id); return false; }
        if (K->nleaf && ok_dead(K, w->in[b->id])) continue;
        memcpy(st, w->in[b->id], sizeof *st * (size_t)K->nleaf);
        ok_block(K, b, st);
        const IrBlock *s[2]; int ns = ok_succs(b, s);
        for (int j = 0; j < ns && !K->failed; j++) {
            if (!s[j] || s[j]->id < 0 || s[j]->id >= K->nb || !w->in[s[j]->id]) { ok_fail(K, NULL, 0, "WITNESS", "an edge to a block with no state", b->id); break; }
            if (!ok_work(K, (uint64_t)K->nleaf)) break;
            memcpy(es, st, sizeof *es * (size_t)K->nleaf);
            ok_edge(K, b, j, es);
            for (int32_t i = 0; i < K->nleaf; i++)
                if (es[i] & ~w->in[s[j]->id][i]) { ok_fail(K, NULL, 0, "WITNESS", "not inductive: an edge leaves a state its target does not hold", s[j]->id); break; }
        }
    }
    return !K->failed;
}
#endif // LAIN_JUDGE_OWN_KERNEL_H
