// src/ir/ghost.h — GHOST code: what contracts (spec 12) lower to, kept apart from real code.
//
// A contract is lowered into ordinary IR instructions marked ghost (IrInstr.ghost), over the exact
// integers where it does arithmetic (IRT_ZINT). The analyses read them like any instruction: a
// ghost IR_ASSUME is a fact, a ghost IR_ASSERT an obligation. Two promises make that safe, and
// this file keeps both:
//
//   NON-INTERFERENCE (ir_ghost_verify): real code never depends on ghost code. No real
//   instruction, terminator or phi reads a ghost value; a ghost instruction writes no memory,
//   allocates nothing and calls nothing; an exact integer is only ever ghost. So deleting every
//   ghost instruction cannot change what the program computes.
//
//   ERASURE (ir_strip_ghost): before the C backend, every ghost instruction is removed, and every
//   remaining value is renumbered by subtracting how many ghost values were made below it. The
//   result is exactly the IR of the same function with its contracts deleted from the source, so
//   the emitted C is byte-identical (the erasure gate checks it on every test).
#ifndef LAIN_IR_GHOST_H
#define LAIN_IR_GHOST_H

#include "ir.h"
#include <stdio.h>
#include <stdlib.h>

static bool ir_ghost_op_ok(const IrInstr *i) {
    switch (i->op) {
        case IR_CONST: case IR_CAST: case IR_ADD: case IR_SUB: case IR_MUL: case IR_SDIV: case IR_UDIV:
        case IR_SREM: case IR_UREM: case IR_NEG: case IR_AND: case IR_OR: case IR_XOR: case IR_ICMP:
        case IR_LOAD: case IR_FIELD_PTR: case IR_SLICE_LEN: case IR_ASSUME: case IR_ASSERT:
            return true;
        case IR_SLICE_DATA:                     // the base of a slice a contract indexes
            return true;
        case IR_ELEM_PTR:                       // a contract's index: never checked here (E148 owes it)
            return i->unchecked;
        default:
            return false;
    }
}
static bool ir_ghost_fail(const IrFunc *f, const IrInstr *i, const char *why) {
    fprintf(stderr, "internal error: ghost code in %.*s (line %ld): %s\n",
            f->name ? (int)f->name->length : 1, f->name ? f->name->name : "?", i ? (long)i->line : 0L, why);
    return true;
}
// True (and a message) where a promise is broken: a compiler bug, exit 70 for the caller.
static bool ir_ghost_verify(const IrFunc *f) {
    for (const IrBlock *b = f->blocks; b; b = b->next) {
        for (const IrInstr *i = b->instrs; i; i = i->next) {
            if (i->ghost) {
                if (!ir_ghost_op_ok(i)) return ir_ghost_fail(f, i, "a ghost instruction that writes, allocates or calls");
                if (i->result && !i->result->ghost) return ir_ghost_fail(f, i, "a ghost instruction with a real result");
                continue;
            }
            if (i->result && (i->result->ghost || (i->result->type && i->result->type->kind == IRT_ZINT)))
                return ir_ghost_fail(f, i, "a real instruction with a ghost result");
            for (int k = 0; k < i->n_operands; k++)
                if (i->operands[k] && i->operands[k]->ghost) return ir_ghost_fail(f, i, "a real instruction reads a ghost value");
            for (const IrPhiArg *p = i->phi_args; p; p = p->next)
                if (p->value && p->value->ghost) return ir_ghost_fail(f, i, "a phi reads a ghost value");
        }
        if (b->term.cond && b->term.cond->ghost) return ir_ghost_fail(f, NULL, "a branch, switch or return on a ghost value");
    }
    return false;
}
static bool ir_ghost_verify_module(const IrFunc *mod) {
    for (const IrFunc *f = mod; f; f = f->next) if (!f->is_extern && ir_ghost_verify(f)) return true;
    return false;
}
// How many ghost ids lie strictly below id (ghost_ids is ascending).
static int32_t ir_ghost_below(const IrFunc *f, int32_t id) {
    int32_t lo = 0, hi = f->n_ghost_ids;
    while (lo < hi) { int32_t m = lo + (hi - lo) / 2; if (f->ghost_ids[m] < id) lo = m + 1; else hi = m; }
    return lo;
}
static void ir_ghost_renumber(const IrFunc *f, IrValue *v) {
    if (v && !v->ghost && v->id >= 0) v->id -= ir_ghost_below(f, v->id);
}
static void ir_strip_ghost(IrFunc *mod) {
    for (IrFunc *f = mod; f; f = f->next) {
        if (f->is_extern || f->n_ghost_ids == 0) continue;
        for (IrBlock *b = f->blocks; b; b = b->next) {
            IrInstr **pp = &b->instrs, *last = NULL;
            while (*pp) {
                if ((*pp)->ghost) { *pp = (*pp)->next; continue; }
                last = *pp; pp = &(*pp)->next;
            }
            b->instrs_tail = last;
        }
        // every value still reachable from real code: parameters, results (phis included)
        for (IrParam *p = f->params; p; p = p->next) ir_ghost_renumber(f, p->value);
        for (IrBlock *b = f->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next) ir_ghost_renumber(f, i->result);
        f->next_value_id -= f->n_ghost_ids;
        f->n_ghost_ids = 0;
    }
}
#endif
