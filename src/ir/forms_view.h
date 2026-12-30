// src/ir/forms_view.h: does a function make an ADDRESS out of what is none, or reach one that does?
//
// ★ THE JUDGE TRUSTS THIS FILE. judge/fieldwrites.h and judge/gen.h take its answer as a fact about what a call
// may write, so a change here needs the review a change to gen.h needs, and cases 106 and 107 of
// tools/test_judge_gen.c must pass. It was part of fieldwrites.h (ad2) and moved with its text unchanged (at1),
// so that the C backend asks the same question of the same code before it writes `const`, `pure` or `restrict`
// (ir/annot.h). What is too weak for an attribute is asked there, beside it, and not here.
#ifndef LAIN_IR_FORMS_VIEW_H
#define LAIN_IR_FORMS_VIEW_H
#include <stdbool.h>
#include <string.h>
#include "ir/ir.h"

static IrFunc *jfw_find(IrFunc *mod, const IrName *name) {
    if (!name) return NULL;
    for (IrFunc *f = mod; f; f = f->next)
        if (f->name && f->name->length == name->length && memcmp(f->name->name, name->name, (size_t)name->length) == 0) return f;
    return NULL;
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
// ASSUMED, not a step: an unchecked index, pointer arithmetic, or a wide store, that leaves its object. It is undefined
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
        case IR_STRUCT_NEW:                                      // a vector has lanes and no fields
            for (int k = 0; k < i->n_operands; k++) {
                const IrType *to = t && t->kind == IRT_VECTOR ? (uint64_t)k < (uint64_t)t->array_len ? t->elem : NULL : t && k < t->n_fields ? t->fields[k] : NULL;
                if (!i->operands[k] || jfw_value_retyped(i->operands[k]->type, to)) return true;
            }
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
            // `panic` has no body here: it writes its text and ends the program (effects.h). Every function that can
            // panic, and every caller of one, was taken to make an address, and lost `restrict` in the C.
            if (!h) return !(i->aux.callee && i->aux.callee->length == 5 && !memcmp(i->aux.callee->name, "panic", 5));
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
                if (!h) continue;                                 // `panic`: any other was answered above
                int q = 0; while (q < n && seen[q] != h) q++;
                if (q < n) continue;
                if (n == JFW_REACH) return true;
                seen[n++] = h;
            }
        }
    }
    return false;
}
#endif // LAIN_IR_FORMS_VIEW_H
