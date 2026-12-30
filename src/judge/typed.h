// src/judge/typed.h: may two integer objects of DIFFERENT types share a byte in this program? The
// judge's own reading of the whole module list (every function lowered, std's and every import's).
#ifndef LAIN_JUDGE_TYPED_H
#define LAIN_JUDGE_TYPED_H
#include "judge/fieldwrites.h"
// `p.pos = p.pos + 1` between two reads of `p.text[k]`: does the write change what the slice reads?
// The language does not say no. A slice may name a place that is also written by name (hole 61), and
// inside `unsafe` a `u8[]` over the bytes of a `usize` is defined (spec 18: no rule of effective type
// applies). But such a view has to be MADE by some instruction. So follow the type of every address
// and slice of the program from the storage it was formed over: a slot, a field, an element within
// its bounds, a slice of those, and from there through every store, load, constructor, call and
// return. Where a step gives a view another type than the one it had, or may leave its object, every
// integer type an object reached through the new type holds, at any depth, is MARKED. Two integer
// types neither of which is marked have no view of one over the other anywhere: a store of one misses
// every load of the other. The store's type and the load's are their ADDRESSES' (gen.h checks that
// the load's result is it), so a wide access, a vector's, a struct's or an array's makes no claim:
// its type is no integer.
// WHAT IS MARKED. A view that changes its type, by a cast, a store, a load, an argument, a return or a
// constructor, marks what the NEW type reaches and every view the OLD type's storage holds: a write
// at the new type may replace a pointer there, whose own type then lies for ever after (`&p` cast to
// `*var *var void`, or to an integer). What a callee outside the program returns, and every view held
// in storage it is handed; a function of the program named as a value (an extern may call it back,
// with any arguments), or an extern so named; a sum's every variant where its payload is reached at
// another type or unchecked (they share storage).
// EVERYTHING is marked by an address made from an integer (it may be any address); by an index or a
// slice that is unchecked, from a raw pointer or at another type (it may run past its object, over
// the pointer beside it); by an opaque, a phi, a type too deep or too wide to read; and by any
// instruction not listed in jty_instr whose result carries a view, pointer arithmetic among them.
// PROVED of these marks over a memory of typed cells (store_misses_load): a store of one unmarked
// integer type misses every load of another. The proof takes two things from the program, ASSUMED:
// 1. FREED STORAGE. No address of storage that is gone is used again (E-codes and spec 18 refuse or
//    exclude it): storage reused at another type would put two types on one place.
// 2. OVERLAPPING ARGUMENTS FROM C. C lends no two overlapping places of different types to a function
//    of the program it calls BY NAME. One it is given as a value is marked, above.
// An extern may keep a view it is handed and use it in a later call: what it then returns is marked
// there, the views it may change are those of storage it was handed, marked at that call wherever it
// is in the program (the marks have no order), and what it WRITES is a call's effect, not a store's:
// no call is said to miss a load here. It does not reach from an address into the object around it.
// TO REMOVE this file: its include and the field `typed` in gen.h, and the block that reads it in
// jg_store_misses, with typed_view_apart_pass.ln. Nothing else rests on it, and every fact only it
// gives is lost, never made false. The fail tests stay.
typedef struct { uint64_t w[2]; bool all; } JTyped;         // [signed]: bit b-1 for the b-bit type
static void jty_mark(const IrType *t, const IrType **up, int n, int *room, JTyped *m) {
    if (!t || m->all) return;                                // `*void` reaches nothing until it is cast, and that is marked
    if (n >= 16 || --*room < 0) { m->all = true; return; }
    for (int q = 0; q < n; q++) if (up[q] == t) return;      // a recursive type: its frame reads it
    up[n] = t;
    switch (t->kind) {
        case IRT_INT:
            if (t->bits < 1 || t->bits > 64) m->all = true; else m->w[t->is_signed ? 1 : 0] |= (uint64_t)1 << (t->bits - 1);
            return;
        case IRT_PTR: case IRT_SLICE: case IRT_ARRAY: case IRT_VECTOR: jty_mark(t->elem, up, n + 1, room, m); return;
        case IRT_STRUCT: case IRT_SUM:
            for (int k = 0; k < t->n_fields; k++) jty_mark(t->fields[k], up, n + 1, room, m);
            return;
        case IRT_BOOL: case IRT_FLOAT: case IRT_FUNC: case IRT_UNIT: case IRT_NEVER: return;
        default: m->all = true;
    }
}
static void jty_add(const IrType *t, JTyped *m) { const IrType *up[16]; int room = 4096; jty_mark(t, up, 0, &room, m); }
// One type, but for `var`, `*volatile` and `*T` against a reference: a view that goes from one to the
// other is at the type it had. A struct is its name and its fields' kinds.
static bool jty_same(const IrType *a, const IrType *b, int depth) {
    if (a == b) return true;
    if (!a || !b || a->kind != b->kind || depth > 8) return false;
    switch (a->kind) {
        case IRT_INT: return a->bits == b->bits && a->is_signed == b->is_signed;
        case IRT_FLOAT: return a->float_bits == b->float_bits;
        case IRT_BOOL: case IRT_UNIT: case IRT_NEVER: case IRT_FUNC: return true;   // no integer is reached through it
        case IRT_PTR: case IRT_SLICE: return jty_same(a->elem, b->elem, depth + 1);
        case IRT_ARRAY: case IRT_VECTOR: return a->array_len == b->array_len && jty_same(a->elem, b->elem, depth + 1);
        case IRT_STRUCT: case IRT_SUM:
            if (!a->sname || !b->sname || a->sname->length != b->sname->length || a->n_fields != b->n_fields ||
                memcmp(a->sname->name, b->sname->name, (size_t)a->sname->length)) return false;
            for (int k = 0; k < a->n_fields; k++) {
                const IrType *x = a->fields[k], *y = b->fields[k];
                if (x != y && (!x || !y || x->kind != y->kind || (x->kind == IRT_INT && !jty_same(x, y, 0)))) return false;
            }
            return true;
        default: return false;
    }
}
static const IrType *jty_pointee(const IrType *a) { return a && a->kind == IRT_PTR ? a->elem : a; }   // an array's address may be typed as the array
static const IrType *jty_elem(const IrType *a) {             // what one element of base a is
    if (!a) return NULL;
    if (a->kind == IRT_PTR && a->elem && (a->elem->kind == IRT_ARRAY || a->elem->kind == IRT_VECTOR)) return a->elem->elem;
    return a->kind == IRT_PTR || a->kind == IRT_SLICE || a->kind == IRT_ARRAY ? a->elem : NULL;
}
static const IrType *jty_field(const IrType *t, int k) { return t && k >= 0 && k < t->n_fields && t->fields ? t->fields[k] : NULL; }
// what a callee outside the program may put in storage it is handed: every view that storage holds
static void jty_filled(const IrType *t, int depth, JTyped *m) {
    if (!t) return;
    if (depth > 8) { m->all = true; return; }
    if (t->kind == IRT_PTR || t->kind == IRT_SLICE) { if (jfw_carries_view(t->elem, 0)) jty_add(t->elem, m); return; }
    if (t->kind == IRT_ARRAY || t->kind == IRT_VECTOR) { jty_filled(t->elem, depth + 1, m); return; }
    if (t->kind == IRT_STRUCT || t->kind == IRT_SUM) for (int k = 0; k < t->n_fields; k++) jty_filled(t->fields[k], depth + 1, m);
}
// A value of type `from` becomes one of type `to`. A view that changes its type marks the new one, and
// every view HELD in the storage it came from. A cast to an integer too: the address may come back.
static void jty_flow(const IrType *from, const IrType *to, JTyped *m) {
    if (jty_same(from, to, 0)) return;
    if (jfw_carries_view(to, 0)) jty_add(to, m);
    if (jfw_carries_view(from, 0)) jty_filled(from, 0, m);
}
static void jty_foreign(const IrFunc *h, JTyped *m) {        // called from outside the program, or a callee there
    if (jfw_carries_view(h->ret_type, 0)) jty_add(h->ret_type, m);
    for (const IrParam *p = h->params; p; p = p->next) {
        const IrType *t = p->value ? p->value->type : NULL;
        if (h->is_extern || !h->entry) jty_filled(t, 0, m); else if (jfw_carries_view(t, 0)) jty_add(t, m);
    }
}
static void jty_instr(IrFunc *f, IrFunc *mod, IrInstr *i, JTyped *m) {
    const IrType *t = i->result ? i->result->type : NULL;
    const IrType *a = i->n_operands >= 1 && i->operands[0] ? i->operands[0]->type : NULL;
    switch (i->op) {
        case IR_ALLOCA: {
            const IrType *s = i->aux.alloca_ty, *p = jty_pointee(t);
            if (!(s && s->kind == IRT_ARRAY && jty_same(s->elem, p, 0)) && !jty_same(s, p, 0)) jty_add(t, m);
            break;
        }
        case IR_LOAD: jty_flow(jty_pointee(a), t, m); break;
        case IR_STORE: jty_flow(i->n_operands >= 2 && i->operands[1] ? i->operands[1]->type : NULL, jty_pointee(a), m); break;
        case IR_STR_CONST: { static const IrType u8 = { .kind = IRT_INT, .bits = 8 }; if (!jty_same(jty_pointee(t), &u8, 0)) jty_add(t, m); break; }
        case IR_STRUCT_NEW: case IR_SUM_NEW: case IR_ARRAY_NEW: {
            const IrType *s = i->op == IR_SUM_NEW ? jty_field(t, i->aux.sum.variant) : t;
            for (int k = 0; k < i->n_operands; k++) {
                const IrType *to = i->op == IR_ARRAY_NEW ? (t ? t->elem : NULL) : s && s->kind == IRT_STRUCT ? jty_field(s, k) : s;
                const IrType *o = i->operands[k] ? i->operands[k]->type : NULL;
                if (to && to->kind == IRT_ARRAY && o && o->kind == IRT_PTR && jty_same(o->elem, to->elem, 0)) continue;   // copied from its first element's address
                jty_flow(o, to, m);
            }
            break;
        }
        case IR_SUM_PAYLOAD: {
            const IrType *v = a && a->kind == IRT_SUM ? jty_field(a, i->aux.sum.variant) : NULL;
            const IrType *e = v && v->kind == IRT_STRUCT && !jty_same(v, t, 0) ? jty_field(v, i->aux.sum.field) : v;
            if (jfw_carries_view(t, 0) && (i->unchecked || !e || !jty_same(e, t, 0))) { jty_add(t, m); jty_add(a, m); }
            break;
        }
        case IR_FIELD_PTR: {
            const IrType *s = a && a->kind == IRT_PTR ? a->elem : NULL, *e = s && s->kind == IRT_STRUCT ? jty_field(s, (int)i->aux.field_idx) : NULL;
            const IrType *p = jty_pointee(t);
            if (!e || !(jty_same(e, p, 0) || (e->kind == IRT_ARRAY && jty_same(e->elem, p, 0)))) { jty_add(t, m); if (s) jty_add(s, m); }   // a sum's variants share storage
            break;
        }
        case IR_SLICE_DATA: if (!a || a->kind != IRT_SLICE || !jty_same(a->elem, jty_pointee(t), 0)) jty_add(t, m); break;
        case IR_ELEM_PTR: case IR_MAKE_SLICE: case IR_SUBSLICE: {
            const IrType *e = jty_elem(a), *p = i->op == IR_ELEM_PTR ? jty_pointee(t) : t && t->kind == IRT_SLICE ? t->elem : NULL;
            bool typed = e && p && (jty_same(e, p, 0) || (p->kind == IRT_VECTOR && jty_same(e, p->elem, 0)));   // one element, or a run of them
            // a raw base is typed only where it is the address of a place formed here: an array's
            IrInstr *d = NULL;
            if (a && a->kind == IRT_PTR && a->is_raw)
                for (IrBlock *c = f->blocks; c && !d; c = c->next)
                    for (IrInstr *j = c->instrs; j; j = j->next) if (j->result == i->operands[0]) { d = j; break; }
            bool place = a && (a->kind != IRT_PTR || !a->is_raw || (d && (d->op == IR_ALLOCA || d->op == IR_SLICE_DATA || d->op == IR_STR_CONST)));
            if (!typed) jty_flow(a, t, m);
            // past its object: a write through it may replace any view beside it, of any type
            if (!typed || i->unchecked || !place) m->all = true;
            break;
        }
        case IR_CAST:
            jty_flow(a, t, m);
            // an integer made an address may be any address, a neighbour's of the one it came from included
            if (a && a->kind == IRT_INT && jfw_carries_view(t, 0)) m->all = true;
            break;
        case IR_FUNC_REF: {
            IrFunc *h = i->aux.callee ? jfw_find(mod, i->aux.callee) : NULL;
            if (h) jty_foreign(h, m); else m->all = true;
            break;
        }
        case IR_CALL: {
            IrFunc *h = i->aux.callee ? jfw_find(mod, i->aux.callee) : NULL;
            if (h && !h->is_extern && h->entry) {            // its body is read here too
                const IrParam *p = h->params;
                for (int k = 0; k < i->n_operands; k++, p = p->next) {
                    if (!p) { m->all = true; break; }
                    jty_flow(i->operands[k] ? i->operands[k]->type : NULL, p->value ? p->value->type : NULL, m);
                }
                if (t) jty_flow(h->ret_type, t, m);
                break;
            }
            if (jfw_carries_view(t, 0)) jty_add(t, m);
            for (int k = 0; k < i->n_operands; k++) jty_filled(i->operands[k] ? i->operands[k]->type : NULL, 0, m);
            break;
        }
        case IR_OPAQUE: m->all = true; break;
        case IR_CONST: if (jfw_carries_view(t, 0) && i->aux.imm) m->all = true; break;   // null names no storage
        default: if (jfw_carries_view(t, 0)) m->all = true; break;                        // not listed: it may be any address
    }
}
static void jty_module(IrFunc *mod, JTyped *m) {
    memset(m, 0, sizeof *m);
    if (!mod) { m->all = true; return; }
    for (IrFunc *f = mod; f && !m->all; f = f->next)
        for (IrBlock *b = f->blocks; b && !m->all; b = b->next) {
            if (b->phis) { m->all = true; return; }
            for (IrInstr *i = b->instrs; i && !m->all; i = i->next) jty_instr(f, mod, i, m);
            if (b->term.kind == IR_TERM_RET && b->term.cond) jty_flow(b->term.cond->type, f->ret_type, m);
        }
}
static bool jty_unmarked(const JTyped *m, const IrType *t) {
    return !m->all && t && t->kind == IRT_INT && t->bits >= 1 && t->bits <= 64 && !(m->w[t->is_signed ? 1 : 0] >> (t->bits - 1) & 1);
}
#endif
