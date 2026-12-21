#ifndef LAIN_ANALYSIS_OWN_FINDER_H
#define LAIN_ANALYSIS_OWN_FINDER_H
// own_finder.h — UNTRUSTED (ok1): writes the witness the ownership kernel (judge/own_kernel.h)
// checks. It iterates the kernel's own transfer to its least fixpoint (a union at each join), which
// is the most precise witness in the kernel's lattice: if the kernel refuses it, it refuses every
// witness, so "the kernel refuses the finder's witness" means "no certificate exists". An analysis
// may write a witness of its own instead; the kernel does not care where one comes from.
#include "judge/own_kernel.h"
#include "footprint.h"

// W3: every function's write claim, as footprint.h computes it (R-FOOT will check them).
// ir_param_writes caches its answer in the function, so the module is not const here.
static bool own_claims(OkK *K, OkWitness *wt, IrFunc *mod) {
    int32_t n = 0;
    for (IrFunc *g = mod; g; g = g->next) n++;
    const IrFunc **fn = JMEM_NEW(K->m, const IrFunc *, n ? n : 1);
    uint64_t *w = JMEM_NEW(K->m, uint64_t, n ? n : 1);
    if (!fn || !w) return false;
    n = 0;
    for (IrFunc *g = mod; g; g = g->next) { fn[n] = g; w[n] = ir_param_writes(g, mod); n++; }
    K->wc_fn = wt->wc_fn = fn; K->wc_w = wt->wc_w = w; K->wc_n = wt->wc_n = n;
    return true;
}
static bool own_find(OkK *K, OkWitness *w) {
    w->nb = K->nb; w->nleaf = K->nleaf;
    if (!own_claims(K, w, (IrFunc *)K->mod)) return false;
    int32_t nl = K->nleaf ? K->nleaf : 1;
    w->in = JMEM_NEW(K->m, OkS *, K->nb ? K->nb : 1); w->pin = JMEM_NEW(K->m, OkP *, K->nb ? K->nb : 1);
    OkS *st = JMEM_NEW(K->m, OkS, nl), *es = JMEM_NEW(K->m, OkS, nl);
    OkP *pv = JMEM_NEW(K->m, OkP, nl);
    if (!w->in || !w->pin || !st || !es || !pv) return false;
    for (int32_t b = 0; b < K->nb; b++) {
        w->in[b] = JMEM_NEW(K->m, OkS, nl); w->pin[b] = JMEM_NEW(K->m, OkP, nl);
        if (!w->in[b] || !w->pin[b]) return false;
        memset(w->in[b], 0, sizeof(OkS) * (size_t)nl);
        for (int32_t i = 0; i < nl; i++) w->pin[b][i] = OK_PBOT;
    }
    if (!K->f->entry) return false;
    ok_initial(K, w->in[K->f->entry->id], w->pin[K->f->entry->id]);
    K->check = false; K->failed = false; K->work = 0;
    bool changed = true;
    // every word only grows (a set gains bits; a provenance climbs BOT, a range, a wider range, TOP),
    // so the sweeps are bounded
    for (int64_t sweep = 0; changed; sweep++) {
        if (sweep > 4 * (int64_t)K->nleaf * K->nb + 2 || K->failed) return false;
        changed = false;
        for (const IrBlock *b = K->f->blocks; b; b = b->next) {
            if (K->nleaf && ok_dead(K, w->in[b->id])) continue;              // not reached (yet)
            memcpy(st, w->in[b->id], sizeof *st * (size_t)K->nleaf);
            memcpy(pv, w->pin[b->id], sizeof *pv * (size_t)K->nleaf);
            ok_block(K, b, st, pv);
            const IrBlock *s[2]; int ns = ok_succs(b, s);
            for (int j = 0; j < ns; j++) {
                if (!s[j]) return false;
                OkS *t = w->in[s[j]->id]; OkP *tp = w->pin[s[j]->id];
                memcpy(es, st, sizeof *es * (size_t)K->nleaf);
                ok_edge(K, b, j, es);
                for (int32_t i = 0; i < K->nleaf; i++) {
                    if ((t[i] | es[i]) != t[i]) { t[i] |= es[i]; changed = true; }
                    if (!ok_pin(pv[i], tp[i])) { tp[i] = ok_pjoin(tp[i], pv[i]); changed = true; }
                }
            }
        }
    }
    return true;
}
#endif
