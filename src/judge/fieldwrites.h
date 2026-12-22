// src/judge/fieldwrites.h: the PER-FIELD write footprint (contracts plan 1.4), the judge's own.
// WHERE below a parameter a call may write, read from the callee's body. It lives under src/judge/
// so the trusted side computes it itself (judge_includes.py rule 1): the analyses' footprint.h
// says whether a function writes a parameter at all, and shares no code with this.
#ifndef LAIN_JUDGE_FIELDWRITES_H
#define LAIN_JUDGE_FIELDWRITES_H
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ir/ir.h"

static IrFunc *jfw_find(IrFunc *mod, const IrName *name) {
    if (!name) return NULL;
    for (IrFunc *f = mod; f; f = f->next)
        if (f->name && f->name->length == name->length && memcmp(f->name->name, name->name, (size_t)name->length) == 0) return f;
    return NULL;
}
static int jfw_param_index(IrFunc *f, IrValue *v) {
    int i = 0;
    for (IrParam *p = f->params; p; p = p->next, i++) if (p->value == v) return i;
    return -1;
}
// ir_param_writes says whether f writes through parameter k at all; this says where, as paths
// below k's pointee in the judge's cell syntax (gen.h's cpath): `.j` field j, `[c]` the element at
// constant index c. A write through any other index, or a slice made of the place, is the whole
// path above that step; "" is the whole pointee. `next(var cur Cursor)` that writes `cur.pos`
// writes ".1", and a caller keeps what it knows of `cur.src` across the call: the loop over a
// cursor from another module ranks without `ensures cur.src.len == old cur.src.len`. Across a
// module boundary this is a footprint (R7: contracts, types, effect rows and footprints), read
// from the callee's body as the effect row is.
// FAIL CLOSED: the whole pointee where the body is not visible (an extern, an indirect call, an
// opaque write), where an address below k is used as anything but a load's, a store's or an
// address step's base, or a call's argument (stored, cast, put in a constructor: written later
// through another name), where a store's address comes through a pointer LOADED from below k,
// on recursion, and past JFW_MAX paths. A readonly reference parameter is never written.
#define JFW_MAX 8
#define JFW_LEN 64
typedef struct { int n; char p[JFW_MAX][JFW_LEN]; } JFieldWrites;
static bool jfw_inside(const char *p, const char *q) {       // p at or below q (gen.h's jg_inside)
    size_t n = strlen(q);
    return !strncmp(p, q, n) && (p[n] == 0 || p[n] == '.' || p[n] == '[');
}
static void jfw_add(JFieldWrites *w, const char *p) {
    if (strlen(p) >= JFW_LEN) { w->n = 1; w->p[0][0] = 0; return; }   // too deep: the whole
    for (int q = 0; q < w->n; q++) if (jfw_inside(p, w->p[q])) return;  // covered already
    int m = 0;
    for (int q = 0; q < w->n; q++) if (!jfw_inside(w->p[q], p)) { if (m != q) memcpy(w->p[m], w->p[q], JFW_LEN); m++; }
    w->n = m;
    if (w->n == JFW_MAX) { w->n = 1; w->p[0][0] = 0; return; }
    memcpy(w->p[w->n++], p, strlen(p) + 1);
}
static void jfw_whole(JFieldWrites *w) { w->n = 1; w->p[0][0] = 0; }
// The parameter address v is below, and its path into out (deepest steps dropped where a step has
// no constant path); -1 when v is not an address below a parameter. *load: a pointer LOADED from
// below the parameter is on the way (what it names is not the parameter's own place).
static int jfw_path(IrFunc *f, IrInstr **def, int nvar, IrValue *v, char *out, bool *load) {
    char steps[16][24]; int ns = 0;
    *load = false;
    for (int guard = 0; v && v->id >= 0 && v->id < nvar && guard < 1000; guard++) {
        IrInstr *d = def[v->id];
        if (!d) {
            int k = jfw_param_index(f, v);
            if (k < 0) return -1;
            out[0] = 0;
            for (int q = ns - 1; q >= 0; q--) {
                if (strlen(out) + strlen(steps[q]) >= JFW_LEN) break;   // deeper: the path above
                strcat(out, steps[q]);
            }
            return k;
        }
        switch (d->op) {
            case IR_FIELD_PTR:
                if (ns < 16) snprintf(steps[ns++], sizeof steps[0], ".%lld", (long long)d->aux.field_idx); else ns = 0;
                break;
            case IR_ELEM_PTR: {
                IrInstr *ci = d->n_operands >= 2 && d->operands[1] && d->operands[1]->id >= 0 && d->operands[1]->id < nvar ? def[d->operands[1]->id] : NULL;
                // a WIDE access (a vector's elem_width elements, h28) is no one element: the array's path
                if (ci && ci->op == IR_CONST && ci->aux.imm >= 0 && d->aux.elem_width <= 1 && ns < 16) snprintf(steps[ns++], sizeof steps[0], "[%lld]", (long long)ci->aux.imm);
                else ns = 0;                                   // any element: the array's path
                break;
            }
            case IR_SLICE_DATA: case IR_MAKE_SLICE: case IR_SUBSLICE: ns = 0; break;
            case IR_LOAD:
                if (!d->result || !d->result->type || (d->result->type->kind != IRT_PTR && d->result->type->kind != IRT_SLICE)) return -1;
                *load = true; ns = 0; break;
            default: return -1;
        }
        v = d->n_operands >= 1 ? d->operands[0] : NULL;
    }
    return -1;
}
static bool jfw_field_writes_v(IrFunc *f, IrFunc *mod, int k, JFieldWrites *w, IrFunc **stk, int nstk) {
    w->n = 0;
    if (!f || f->is_extern || !f->entry || nstk >= 8) { jfw_whole(w); return true; }
    for (int q = 0; q < nstk; q++) if (stk[q] == f) { jfw_whole(w); return true; }   // recursion
    IrParam *pk = f->params; for (int q = 0; pk && q < k; q++) pk = pk->next;
    if (!pk || !pk->value) { jfw_whole(w); return true; }
    const IrType *pt = pk->value->type;
    if (pt && pt->kind == IRT_PTR && !pt->is_raw && !pt->ptr_mut) return true;         // readonly
    stk[nstk++] = f;
    int nvar = f->next_value_id > 0 ? f->next_value_id : 1;
    IrInstr **def = calloc((size_t)nvar, sizeof *def);
    if (!def) { jfw_whole(w); return true; }
    for (IrBlock *b = f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next)
            if (i->result && i->result->id >= 0 && i->result->id < nvar) def[i->result->id] = i;
    char pth[JFW_LEN]; bool load;
    for (IrBlock *b = f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next) {
            if (i->op == IR_OPAQUE && i->aux.opaque.writes) { jfw_whole(w); goto done; }
            int first = i->op == IR_CALL && !i->aux.callee ? 1 : 0;
            IrFunc *cf = i->op == IR_CALL && i->aux.callee ? jfw_find(mod, i->aux.callee) : NULL;
            for (int o = 0; o < i->n_operands; o++) {
                if (jfw_path(f, def, nvar, i->operands[o], pth, &load) != k) continue;
                bool base = o == 0 && (i->op == IR_LOAD || i->op == IR_STORE || i->op == IR_FIELD_PTR ||
                                       i->op == IR_ELEM_PTR || i->op == IR_SLICE_DATA || i->op == IR_MAKE_SLICE ||
                                       i->op == IR_SUBSLICE || i->op == IR_SLICE_LEN);
                if (load) {                                    // through a pointer kept below k
                    if ((i->op == IR_STORE && o == 0) || (i->op == IR_CALL && o >= first)) { jfw_whole(w); goto done; }
                    continue;
                }
                if (base) { if (i->op == IR_STORE) jfw_add(w, pth); continue; }
                if (i->op == IR_CALL && o >= first) {
                    if (!cf) { jfw_add(w, pth); continue; }  // an indirect or unknown callee: all of it
                    JFieldWrites cw;
                    jfw_field_writes_v(cf, mod, o - first, &cw, stk, nstk);
                    for (int q = 0; q < cw.n; q++) {
                        char full[2 * JFW_LEN];
                        snprintf(full, sizeof full, "%s%s", pth, cw.p[q]);
                        if (strlen(full) >= JFW_LEN) jfw_add(w, pth); else jfw_add(w, full);
                    }
                    continue;
                }
                jfw_whole(w); goto done;                      // stored, cast, constructed: escapes
            }
        }
done:
    free(def);
    return true;
}
static bool jg_field_writes(IrFunc *f, IrFunc *mod, int k, JFieldWrites *w) {
    IrFunc *stk[8];
    return jfw_field_writes_v(f, mod, k, w, stk, 0);
}
#endif
