#ifndef ANALYSIS_COVER_H
#define ANALYSIS_COVER_H
// cover.h — A LOOP THAT PASSES EVERY INDEX. `for i in 0..2 { l[i] = Line("", 0) }` has replaced the whole of l when it
// is over, as `l = [Line("", 0), Line("", 0)]` has. Three questions, each answered from the blocks alone:
//   1. WHICH LOOP COUNTS? (cv_counts) Its header tests `i < n`, n a constant; i is a cell of its own, 0 where the loop
//      is entered and one more at the end of each turn, and nothing else touches it.
//   2. IS THIS THE TURN'S INDEX? (cv_index) A value read from i in the loop, before the turn's step.
//   3. DOES EVERY TURN PASS HERE? (cv_always) No way from the header to the next turn goes around the blocks named.
// Together: who leaves by the header has passed the place once with each of 0 .. n-1. Who leaves by a `break` has not,
// so an answer holds of ONE EDGE, header to exit. FAIL-CLOSED: what is not of this shape counts nothing.
#include "../ir/ir.h"
#include <stdlib.h>
#include <string.h>

typedef struct { IrBlock *head, *body, *exit, *latch; IrInstr *step; int cell; int64_t n; char *in; int nb; } CvLoop;   // in: by block id, the turn's blocks

// A cast that keeps every number this file speaks of (none is past 2^20). `l[i as% u8]` is another index than i.
static bool cv_same(const IrInstr *i) {
    const IrType *t = i->op == IR_CAST && i->n_operands >= 1 && i->result ? i->result->type : NULL;
    return t && t->kind == IRT_INT && t->bits >= 32;
}
static bool cv_const(IrInstr **def, int nvar, const IrValue *v, int64_t *out) {
    for (int d = 0; v && v->id >= 0 && v->id < nvar && def[v->id] && d < 8; d++) {
        const IrInstr *i = def[v->id];
        if (i->op == IR_CONST) { *out = i->aux.imm; return true; }
        if (!cv_same(i)) return false;
        v = i->operands[0];
    }
    return false;
}
// The cell a value was read from, or -1; *rd gets the load.
static int cv_read(IrInstr **def, int nvar, const IrValue *v, const IrInstr **rd) {
    for (int d = 0; v && v->id >= 0 && v->id < nvar && def[v->id] && d < 8; d++) {
        const IrInstr *i = def[v->id];
        if (i->op == IR_LOAD && i->n_operands >= 1 && i->operands[0]) { *rd = i; return i->operands[0]->id; }
        if (!cv_same(i)) return -1;
        v = i->operands[0];
    }
    return -1;
}
static int cv_succs(const IrBlock *b, IrBlock **out) {          // -1: a terminator that is none of the plain ones
    int n = 0;
    if (b->term.kind == IR_TERM_SWITCH) return -1;
    if ((b->term.kind == IR_TERM_BR || b->term.kind == IR_TERM_BR_COND) && b->term.a) out[n++] = b->term.a;
    if (b->term.kind == IR_TERM_BR_COND && b->term.b) out[n++] = b->term.b;
    return n;
}
static void cv_free(CvLoop *l) { free(l->in); l->in = NULL; }
static IrBlock *cv_block_of(IrFunc *f, const IrInstr *x) {
    for (IrBlock *b = f->blocks; b; b = b->next) for (IrInstr *i = b->instrs; i; i = i->next) if (i == x) return b;
    return NULL;
}
// 1. Is h the header of a loop that counts? The caller frees `out` (cv_free) when it is.
static bool cv_counts(IrFunc *f, IrInstr **def, int nvar, int nb, IrBlock *h, CvLoop *out) {
    memset(out, 0, sizeof *out);
    if (h->term.kind != IR_TERM_BR_COND || !h->term.a || !h->term.b || h->term.a == h->term.b || !h->term.cond) return false;
    const IrValue *cv = h->term.cond; const IrInstr *c = cv->id >= 0 && cv->id < nvar ? def[cv->id] : NULL, *rd = NULL;
    if (!c || c->op != IR_ICMP || c->n_operands < 2) return false;
    IrCmp cmp = c->aux.cmp; bool incl = cmp == IR_CMP_SLE || cmp == IR_CMP_ULE;
    if (!incl && cmp != IR_CMP_SLT && cmp != IR_CMP_ULT) return false;
    int64_t n;
    int cell = cv_read(def, nvar, c->operands[0], &rd);
    if (cell < 0 || cell >= nvar || !def[cell] || def[cell]->op != IR_ALLOCA || !cv_const(def, nvar, c->operands[1], &n) || n < 0 || n > (1 << 20)) return false;
    bool seen_rd = false, seen_c = false;
    for (IrInstr *i = h->instrs; i; i = i->next) {             // the header only tests
        if (i->op == IR_STORE || i->op == IR_CALL || i->op == IR_OPAQUE) return false;
        seen_rd |= i == rd; seen_c |= i == c;
    }
    if (!seen_rd || !seen_c) return false;
    IrBlock *pre = NULL, *latch = NULL, *sb[2] = { NULL, NULL }; IrInstr *st[2] = { NULL, NULL }; int ns = 0;
    for (IrBlock *b = f->blocks; b; b = b->next) {
        IrBlock *sc[2]; int k = cv_succs(b, sc);
        if (k < 0 || b->id < 0 || b->id >= nb) return false;
        for (int j = 0; j < k; j++) if (sc[j] == h) { if (!pre) pre = b; else if (!latch) latch = b; else return false; }
        for (IrInstr *i = b->instrs; i; i = i->next)
            for (int o = 0; o < i->n_operands; o++) {
                if (!i->operands[o] || i->operands[o]->id != cell || (i->op == IR_LOAD && o == 0)) continue;
                if (i->op != IR_STORE || o != 0 || ns == 2) return false;    // its address goes somewhere, or a third store
                sb[ns] = b; st[ns++] = i;
            }
    }
    if (!latch || ns != 2) return false;
    int64_t v0; const IrInstr *r2 = NULL;
    int in = cv_const(def, nvar, st[0]->operands[1], &v0) ? 0 : cv_const(def, nvar, st[1]->operands[1], &v0) ? 1 : -1;
    if (in < 0 || v0 != 0) return false;
    if (sb[in] != pre) { IrBlock *t = pre; pre = latch; latch = t; }
    if (sb[in] != pre || sb[1 - in] != latch || pre == latch) return false;
    const IrValue *sv = st[1 - in]->operands[1]; const IrInstr *add = sv && sv->id >= 0 && sv->id < nvar ? def[sv->id] : NULL;
    int64_t one;
    if (!add || add->op != IR_ADD || add->n_operands < 2 || cv_read(def, nvar, add->operands[0], &r2) != cell || !cv_const(def, nvar, add->operands[1], &one) || one != 1) return false;
    bool here = false; for (IrInstr *i = latch->instrs; i && i != st[1 - in]; i = i->next) here |= i == r2;
    if (!here) return false;
    char *m = calloc((size_t)nb + 1, 1); if (!m) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
    m[latch->id] = 1;                                          // the turn: what reaches the latch and does not pass the header
    for (bool ch = latch != h; ch; ) {
        ch = false;
        for (IrBlock *b = f->blocks; b; b = b->next) {
            IrBlock *sc[2]; int k = b == h || m[b->id] ? 0 : cv_succs(b, sc);
            for (int j = 0; j < k; j++) if (m[sc[j]->id]) { m[b->id] = 1; ch = true; break; }
        }
    }
    bool a = m[h->term.a->id], b = m[h->term.b->id];
    if (latch == h || a == b || m[pre->id] || m[f->blocks->id] || !a) { free(m); return false; }     // entered from elsewhere, or no exit
    *out = (CvLoop){ h, h->term.a, h->term.b, latch, st[1 - in], cell, incl ? n + 1 : n, m, nb };
    return true;
}
// 2. Is v the index of the turn it is used in?
static bool cv_index(IrFunc *f, const CvLoop *l, IrInstr **def, int nvar, const IrValue *v) {
    const IrInstr *rd = NULL;
    if (cv_read(def, nvar, v, &rd) != l->cell) return false;
    IrBlock *b = cv_block_of(f, rd);
    if (!b || (b != l->head && !l->in[b->id])) return false;
    if (b == l->latch) for (const IrInstr *i = l->step; i; i = i->next) if (i == rd) return false;    // read after the step
    return true;
}
// 3. Does every turn that comes to its end pass one of the blocks marked in x (by block id)?
static bool cv_always(IrFunc *f, const CvLoop *l, const char *x) {
    if (x[l->latch->id] || x[l->body->id]) return true;
    if (l->latch == l->body) return false;
    char *seen = calloc((size_t)l->nb + 1, 1); if (!seen) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
    seen[l->body->id] = 1; bool r = true;
    for (bool ch = true; ch && r; ) {
        ch = false;
        for (IrBlock *b = f->blocks; b && r; b = b->next) {
            IrBlock *sc[2]; int k = seen[b->id] == 1 ? cv_succs(b, sc) : 0;
            if (k) seen[b->id] = 2;
            for (int j = 0; j < k; j++) if (!x[sc[j]->id] && sc[j] != l->head && l->in[sc[j]->id] && !seen[sc[j]->id]) { seen[sc[j]->id] = 1; ch = true; if (sc[j] == l->latch) r = false; }
        }
    }
    free(seen);
    return r;
}
#endif // ANALYSIS_COVER_H
