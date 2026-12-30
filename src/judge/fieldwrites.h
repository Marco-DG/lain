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
            if (i->op != IR_STORE && i->op != IR_CALL && i->op != IR_OPAQUE && !ir_op_writes_nothing(i->op)) { jfw_whole(w); goto done; }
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
// A VIEW is a value a write may go through to storage nobody names at the write: a slice, a pointer,
// or an aggregate that holds one. Too deep a type is assumed to.
static bool jfw_carries_view(const IrType *t, int depth) {
    if (!t) return false;
    if (depth > 8) return true;
    switch (t->kind) {
        case IRT_PTR: case IRT_SLICE: return true;
        case IRT_ARRAY: case IRT_VECTOR: return jfw_carries_view(t->elem, depth + 1);
        case IRT_STRUCT: case IRT_SUM:
            for (int k = 0; k < t->n_fields; k++) if (jfw_carries_view(t->fields[k], depth + 1)) return true;
            return false;
        default: return false;
    }
}
// Does i give a view, or the place of one, at a type that CARRIES none: an address cast to an integer,
// a place that holds a pointer loaded or addressed as bytes, integers or lanes? The value is the
// view's still, and no type says so from there on: what follows views by their type stops here, and
// must take it as kept, and as written through.
static bool jfw_loses_view(const IrInstr *i) {
    const IrType *a = i->n_operands >= 1 && i->operands[0] ? i->operands[0]->type : NULL, *t = i->result ? i->result->type : NULL;
    if (!a || !t) return false;
    if (i->op == IR_CAST) return jfw_carries_view(a, 0) && !jfw_carries_view(t, 0);
    // gg1: another variant's integer read, unchecked, from the storage a pointer variant was put in
    if (i->op == IR_SUM_PAYLOAD) return i->unchecked && jfw_carries_view(a, 0) && !jfw_carries_view(t, 0);
    if (a->kind != IRT_PTR && a->kind != IRT_SLICE && a->kind != IRT_ARRAY) return false;
    const IrType *e = a->elem;                               // what the place holds
    if (i->op == IR_LOAD) return jfw_carries_view(e, 0) && !jfw_carries_view(t, 0);
    if (i->op == IR_FIELD_PTR) e = e && e->kind == IRT_STRUCT && i->aux.field_idx < e->n_fields ? e->fields[i->aux.field_idx] : e;
    else if (i->op != IR_ELEM_PTR) return false;
    return jfw_carries_view(e, 0) && !(t->kind == IRT_PTR ? jfw_carries_view(t->elem, 0) : jfw_carries_view(t, 0));
}
// One type, but for `var` and `*T` against a reference; a struct or a sum is its name.
static bool jfw_same_type(const IrType *a, const IrType *b, int depth) {
    if (a == b) return true;
    if (!a || !b || a->kind != b->kind || depth > 8) return false;
    switch (a->kind) {
        case IRT_INT: return a->bits == b->bits && a->is_signed == b->is_signed;
        case IRT_FLOAT: return a->float_bits == b->float_bits;
        case IRT_BOOL: case IRT_UNIT: return true;
        case IRT_PTR: case IRT_SLICE: return jfw_same_type(a->elem, b->elem, depth + 1);
        case IRT_ARRAY: case IRT_VECTOR: return a->array_len == b->array_len && jfw_same_type(a->elem, b->elem, depth + 1);
        case IRT_STRUCT: case IRT_SUM:
            return a->sname && b->sname && a->sname->length == b->sname->length && a->n_fields == b->n_fields &&
                   !memcmp(a->sname->name, b->sname->name, (size_t)a->sname->length);
        default: return false;
    }
}
// Is a PLACE of type e, named as one of type t, one that holds a view on either side and is not the
// same? An integer in it is then read as an address, or written over one. An array is named by its first.
static bool jfw_place_retyped(const IrType *e, const IrType *t) {
    if (!jfw_carries_view(e, 0) && !jfw_carries_view(t, 0)) return false;
    return !jfw_same_type(e, t, 0) && !(e && e->kind == IRT_ARRAY && jfw_same_type(e->elem, t, 0));
}
// Does a VALUE of type a, used as one of type t, become an address it was not, or one of a place
// retyped? `*u32` as `*u8` does not: neither place holds a view.
static bool jfw_value_retyped(const IrType *a, const IrType *t) {
    if (!a || !t) return true;                               // a type nobody gives
    if (!jfw_carries_view(t, 0)) return false;
    bool pa = a->kind == IRT_PTR || a->kind == IRT_SLICE || a->kind == IRT_ARRAY, pt = t->kind == IRT_PTR || t->kind == IRT_SLICE || t->kind == IRT_ARRAY;
    return pa && pt ? jfw_place_retyped(a->elem, t->elem) : !jfw_same_type(a, t, 0);
}
// Does i let an ADDRESS come out of what is none, or a place that holds a view be named at another
// type? Every step a value or a place takes from one type to another is here; where f has none of them, what it
// reads as an address was stored as one. Any instruction not listed whose result carries a view: yes.
// ASSUMED, not a step: an unchecked index, or pointer arithmetic, that leaves its object. It is undefined
// (an index by the language's own list, a pointer by C17 6.5.6), and could write any place at all.
static bool jfw_forms_view(const IrInstr *i, IrFunc *mod) {
    const IrType *a = i->n_operands >= 1 && i->operands[0] ? i->operands[0]->type : NULL, *t = i->result ? i->result->type : NULL;
    const IrType *e = a && (a->kind == IRT_PTR || a->kind == IRT_SLICE || a->kind == IRT_ARRAY) ? a->elem : NULL;   // what the place holds
    const IrType *te = t && (t->kind == IRT_PTR || t->kind == IRT_SLICE) ? t->elem : t;
    switch (i->op) {
        case IR_CAST: case IR_ADD: case IR_SUB: return jfw_value_retyped(a, t);
        case IR_LOAD: return jfw_value_retyped(e, t);
        case IR_STORE: return i->n_operands < 2 || !i->operands[1] || jfw_value_retyped(i->operands[1]->type, e);
        case IR_ALLOCA: return jfw_place_retyped(i->aux.alloca_ty, te);
        case IR_FIELD_PTR:
            if (e && e->kind == IRT_STRUCT) e = i->aux.field_idx >= 0 && i->aux.field_idx < e->n_fields ? e->fields[i->aux.field_idx] : NULL;
            return jfw_place_retyped(e, te);
        case IR_ELEM_PTR: case IR_SLICE_DATA: case IR_MAKE_SLICE: case IR_SUBSLICE:
            return jfw_place_retyped(e, te);
        case IR_SUM_PAYLOAD: return i->unchecked && jfw_carries_view(t, 0);     // another variant's integer
        case IR_STRUCT_NEW:
            for (int k = 0; k < i->n_operands; k++)
                if (!i->operands[k] || jfw_value_retyped(i->operands[k]->type, t && k < t->n_fields ? t->fields[k] : NULL)) return true;
            return false;
        case IR_ARRAY_NEW: case IR_SUM_NEW: {
            const IrType *v = i->op == IR_SUM_NEW && t && i->aux.sum.variant >= 0 && i->aux.sum.variant < t->n_fields ? t->fields[i->aux.sum.variant] : NULL;
            for (int k = 0; k < i->n_operands; k++) {
                const IrType *to = i->op == IR_ARRAY_NEW ? te && te->kind == IRT_ARRAY ? te->elem : te : v && v->kind == IRT_STRUCT ? k < v->n_fields ? v->fields[k] : NULL : v;
                if (!i->operands[k] || jfw_value_retyped(i->operands[k]->type, to)) return true;
            }
            return false;
        }
        case IR_CALL: {
            IrFunc *h = i->aux.callee ? jfw_find(mod, i->aux.callee) : NULL;
            if (!h) return true;
            IrParam *q = h->params;                              // an extern's own are believed, as is what it returns
            for (int k = 0; !h->is_extern && k < i->n_operands; k++, q = q ? q->next : NULL)
                if (!i->operands[k] || !q || !q->value || jfw_value_retyped(i->operands[k]->type, q->value->type)) return true;
            return !h->is_extern && t && jfw_value_retyped(h->ret_type, t);
        }
        case IR_OPAQUE: return i->aux.opaque.writes || jfw_carries_view(t, 0);   // what it writes, nobody knows
        case IR_STR_CONST: return false;
        case IR_CONST: return jfw_carries_view(t, 0) && i->aux.imm;  // null is no address
        default: return jfw_carries_view(t, 0);
    }
}
// Does f, or a function it reaches by calls, do so? What it then reads or writes there, no argument's
// type says (`func poke(at usize)`, at made from `&x`). An extern's signature and row are believed.
// FAIL CLOSED: an indirect call, a function with no body, more functions than the list holds.
#define JFW_REACH 256
static bool jfw_makes_view(IrFunc *f, IrFunc *mod) {
    IrFunc *seen[JFW_REACH]; int n = 0;
    seen[n++] = f;
    for (int at = 0; at < n; at++) {
        if (!seen[at] || (!seen[at]->is_extern && !seen[at]->entry)) return true;
        if (seen[at]->is_extern) continue;
        for (IrBlock *b = seen[at]->blocks; b; b = b->next) {
            if (b->phis || (b->term.kind == IR_TERM_RET && b->term.cond && jfw_value_retyped(b->term.cond->type, seen[at]->ret_type))) return true;
            for (IrInstr *i = b->instrs; i; i = i->next) {
                if (jfw_forms_view(i, mod)) return true;
                if (i->op != IR_CALL) continue;
                IrFunc *h = i->aux.callee ? jfw_find(mod, i->aux.callee) : NULL;
                int q = 0; while (q < n && seen[q] != h) q++;
                if (q < n) continue;
                if (n == JFW_REACH) return true;
                seen[n++] = h;
            }
        }
    }
    return false;
}
// May f write THROUGH A VIEW its argument k carries (hole 61)? The paths above say where a call
// writes in the place an argument names; this says whether it writes anywhere else by it: through a
// slice it is handed (`func set(var s u8[]) { s[0] = 200 }`), or one kept in a place it is lent, for
// reading too (`func set(v V) { var s = v.s; s[0] = 200 }`). What a view names, the caller cannot
// say, so such a call writes every place a view may name (gen.h, jg_changes).
// Each value of f made from the parameter is a PLACE (an address in the pointee or in a local slot
// a view was put in: a store there writes that place, a load gives what it holds) or a VIEW (what
// such a load gives, a slice argument, and every address and slice made from one: a store there is
// the write asked about). To a fixpoint, over uses that come before their definitions.
// FAIL CLOSED: no body, an indirect call, an extern, a view stored anywhere but in the parameter's
// own place or a local slot, a view made an integer (jfw_loses_view), a view in an instruction not
// listed here, 8 calls deep. A pass already
// on the stack adds nothing its own frame does not read (gen.h's jg_keeps has the argument). A view
// RETURNED writes nothing yet: the caller's stores and calls through the result are its own.
enum { JFW_NONE, JFW_PLACE, JFW_VIEW };
static bool jg_field_writes(IrFunc *f, IrFunc *mod, int k, JFieldWrites *w);
static bool jfw_through(IrFunc *f, IrFunc *mod, int k, IrFunc **stk, const int *sk, int nstk) {
    if (!f || f->is_extern || !f->entry || nstk >= 8) return true;
    for (int q = 0; q < nstk; q++) if (stk[q] == f && sk[q] == k) return false;
    IrParam *pk = f->params; for (int q = 0; pk && q < k; q++) pk = pk->next;
    int nvar = f->next_value_id > 0 ? f->next_value_id : 1;
    if (!pk || !pk->value || pk->value->id < 0 || pk->value->id >= nvar || !pk->value->type) return true;
    const IrType *pt = pk->value->type;
    bool ref = pt->kind == IRT_PTR && !pt->is_raw;
    if (!jfw_carries_view(ref ? pt->elem : pt, 0)) return false;   // nothing in it to write through
    uint8_t *is = calloc((size_t)nvar, 1);
    IrInstr **def = calloc((size_t)nvar, sizeof *def);
    if (!is || !def) { free(is); free(def); return true; }
    IrFunc *st2[8]; int sk2[8];
    for (int q = 0; q < nstk; q++) { st2[q] = stk[q]; sk2[q] = sk[q]; }
    st2[nstk] = f; sk2[nstk] = k;
    bool w = false;
    for (IrBlock *b = f->blocks; b; b = b->next) {
        if (b->phis) w = true;                               // none is built today, and none is read here
        for (IrInstr *i = b->instrs; i; i = i->next)
            if (i->result && i->result->id >= 0 && i->result->id < nvar) def[i->result->id] = i;
    }
    is[pk->value->id] = ref ? JFW_PLACE : JFW_VIEW;
    #define JFW_IS(v) ((v) && (v)->id >= 0 && (v)->id < nvar ? is[(v)->id] : JFW_NONE)
    for (bool grew = true; grew && !w; ) {
        grew = false;
        for (IrBlock *b = f->blocks; b && !w; b = b->next)
            for (IrInstr *i = b->instrs; i && !w; i = i->next) {
                int32_t rid = i->result && i->result->id >= 0 && i->result->id < nvar ? (int32_t)i->result->id : -1;
                uint8_t to = JFW_NONE;
                for (int o = 0; o < i->n_operands && !w; o++) {
                    uint8_t a = JFW_IS(i->operands[o]);
                    if (a == JFW_NONE) continue;
                    if (o == 0 && jfw_loses_view(i)) { w = true; break; }   // an address no type follows
                    bool holds = i->result && jfw_carries_view(i->result->type, 0);
                    switch (i->op) {
                        case IR_LOAD: if (holds) to = JFW_VIEW; break;
                        case IR_STORE:
                            if (o == 0) { if (a == JFW_VIEW) w = true; break; }
                            if (a == JFW_PLACE) { w = true; break; }      // an address kept: not followed
                            if (JFW_IS(i->operands[0]) == JFW_PLACE) break;
                            {                                // into a local slot: the slot holds it from now on
                                IrValue *r = i->operands[0];
                                for (int g = 0; g < 64 && r && r->id >= 0 && r->id < nvar && def[r->id] &&
                                     (def[r->id]->op == IR_FIELD_PTR || def[r->id]->op == IR_ELEM_PTR) && def[r->id]->n_operands >= 1; g++) r = def[r->id]->operands[0];
                                if (r && r->id >= 0 && r->id < nvar && def[r->id] && def[r->id]->op == IR_ALLOCA) {
                                    if (is[r->id] == JFW_NONE) { is[r->id] = JFW_PLACE; grew = true; }
                                } else w = true;
                            }
                            break;
                        case IR_FIELD_PTR: case IR_ELEM_PTR: case IR_SLICE_DATA: case IR_MAKE_SLICE: case IR_SUBSLICE:
                            if (o == 0 && a > to) to = a;
                            break;
                        case IR_CAST: case IR_STRUCT_NEW: case IR_SUM_NEW: case IR_SUM_PAYLOAD: case IR_ARRAY_NEW:
                            if (a == JFW_PLACE) w = true;
                            else if (holds) to = JFW_VIEW;
                            break;
                        case IR_CALL: {
                            IrFunc *h = i->aux.callee ? jfw_find(mod, i->aux.callee) : NULL;
                            if (!h || jfw_through(h, mod, o, st2, sk2, nstk + 1)) { w = true; break; }
                            if (a == JFW_VIEW && i->operands[o]->type && i->operands[o]->type->kind == IRT_PTR) {   // an element lent
                                JFieldWrites hw; jg_field_writes(h, mod, o, &hw);
                                if (hw.n) { w = true; break; }
                            }
                            if (holds) to = JFW_VIEW;
                            break;
                        }
                        case IR_SLICE_LEN: case IR_SEQ_EQ: case IR_SUM_TAG: case IR_ICMP:
                        case IR_INIT: case IR_SHAPE: case IR_BORROW: case IR_BORROW_END: case IR_CONSUME: break;
                        default: w = true; break;
                    }
                }
                if (rid >= 0 && to > is[rid]) { is[rid] = to; grew = true; }
            }
    }
    #undef JFW_IS
    free(is); free(def);
    return w;
}
static bool jg_field_writes(IrFunc *f, IrFunc *mod, int k, JFieldWrites *w) {
    IrFunc *stk[8];
    return jfw_field_writes_v(f, mod, k, w, stk, 0);
}
#endif
