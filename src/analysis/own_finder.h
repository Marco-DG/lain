#ifndef LAIN_ANALYSIS_OWN_FINDER_H
#define LAIN_ANALYSIS_OWN_FINDER_H
// own_finder.h — UNTRUSTED (ok1): writes the witness the ownership kernel (judge/own_kernel.h)
// checks. It iterates the kernel's own transfer to its least fixpoint (a union at each join), which
// is the most precise witness in the kernel's lattice: if the kernel refuses it, it refuses every
// witness, so "the kernel refuses the finder's witness" means "no certificate exists". An analysis
// may write a witness of its own instead; the kernel does not care where one comes from.
#include "judge/own_kernel.h"

static bool own_find(OkK *K, OkWitness *w) {
    w->nb = K->nb; w->nleaf = K->nleaf;
    w->in = JMEM_NEW(K->m, OkS *, K->nb ? K->nb : 1);
    OkS *st = JMEM_NEW(K->m, OkS, K->nleaf ? K->nleaf : 1), *es = JMEM_NEW(K->m, OkS, K->nleaf ? K->nleaf : 1);
    if (!w->in || !st || !es) return false;
    for (int32_t b = 0; b < K->nb; b++) {
        w->in[b] = JMEM_NEW(K->m, OkS, K->nleaf ? K->nleaf : 1);
        if (!w->in[b]) return false;
        memset(w->in[b], 0, sizeof(OkS) * (size_t)(K->nleaf ? K->nleaf : 1));
    }
    if (!K->f->entry) return false;
    ok_initial(K, w->in[K->f->entry->id]);
    K->check = false; K->failed = false; K->work = 0;
    bool changed = true;
    for (int64_t sweep = 0; changed; sweep++) {
        if (sweep > 3 * (int64_t)K->nleaf * K->nb + 2 || K->failed) return false;
        changed = false;
        for (const IrBlock *b = K->f->blocks; b; b = b->next) {
            if (K->nleaf && ok_dead(K, w->in[b->id])) continue;              // not reached (yet)
            memcpy(st, w->in[b->id], sizeof *st * (size_t)K->nleaf);
            ok_block(K, b, st);
            const IrBlock *s[2]; int ns = ok_succs(b, s);
            for (int j = 0; j < ns; j++) {
                if (!s[j]) return false;
                OkS *t = w->in[s[j]->id];
                memcpy(es, st, sizeof *es * (size_t)K->nleaf);
                ok_edge(K, b, j, es);
                for (int32_t i = 0; i < K->nleaf; i++) if ((t[i] | es[i]) != t[i]) { t[i] |= es[i]; changed = true; }
            }
        }
    }
    return true;
}
#endif
