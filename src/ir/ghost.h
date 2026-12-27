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
        case IR_SIZEOF: case IR_ALIGNOF:        // a constant of the type
        case IR_BNOT: case IR_SHL: case IR_LSHR: case IR_ASHR:   // an assert's operators that compute at a type
            return true;
        case IR_SLICE_DATA:                     // the base of a slice a contract indexes
        case IR_QVAR: case IR_FORALL:           // a contract's quantifier (ir_ghost_verify_quant)
            return true;
        case IR_ELEM_PTR:                       // a contract's index: never checked here (E148 owes it)
            return i->unchecked;
        case IR_ALLOCA:                         // a module constant's table: read-only static data
            return i->data != NULL;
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
        const IrInstr *before = NULL;
        for (const IrInstr *i = b->instrs; i; before = i, i = i->next) {
            if (i->ghost) {
                bool table_init = i->op == IR_INIT && before && before->ghost && before->op == IR_ALLOCA && before->data &&
                                  i->n_operands >= 1 && i->operands[0] == before->result;
                if (!table_init && !ir_ghost_op_ok(i)) return ir_ghost_fail(f, i, "a ghost instruction that writes, allocates or calls");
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
// A QUANTIFIER (contracts plan, phase 3 appendix). Each IR_QVAR is bound by one IR_FORALL later in
// its block, pairs properly nested. Between them only ghost operations occur, never an assert or
// an assume. A value that depends on the pair's own %k (through its operands) is defined in the
// slice and used only there, or as the FORALL's P; the pair's lo and hi do not depend on it and are
// defined before the QVAR. An inner pair's lo and hi may depend on an outer %k.
static bool ir_ghost_verify_quant(const IrFunc *f) {
    int32_t nv = f->next_value_id;
    if (nv <= 0) return false;
    int32_t *last = calloc((size_t)nv, sizeof *last), *pos = calloc((size_t)nv, sizeof *pos);
    const IrBlock **ub = calloc((size_t)nv, sizeof *ub), **db = calloc((size_t)nv, sizeof *db);
    unsigned char *dq = calloc((size_t)nv, 1);
    const IrInstr **at = NULL; int cap = 0;
    bool bad = false;
    if (!last || !pos || !ub || !db || !dq) { bad = ir_ghost_fail(f, NULL, "out of memory checking a quantifier"); goto done; }
    #define QV_IN(v) ((v) && (v)->id >= 0 && (v)->id < nv)
    #define QV_USE(v, b, i) do { if (QV_IN(v)) { int32_t id_ = (v)->id; \
        if (!ub[id_]) { ub[id_] = (b); last[id_] = (i); } else if (ub[id_] != (b)) last[id_] = INT32_MAX; \
        else if ((i) > last[id_]) last[id_] = (i); } } while (0)
    for (const IrBlock *b = f->blocks; b; b = b->next) {
        int i = 0;
        for (const IrInstr *x = b->instrs; x; x = x->next, i++) {
            if (x->result && QV_IN(x->result)) { pos[x->result->id] = i; db[x->result->id] = b; }
            for (int k = 0; k < x->n_operands; k++) QV_USE(x->operands[k], b, i);
            for (const IrPhiArg *p = x->phi_args; p; p = p->next) if (QV_IN(p->value)) last[p->value->id] = INT32_MAX;
        }
        if (QV_IN(b->term.cond)) last[b->term.cond->id] = INT32_MAX;
    }
    for (const IrBlock *b = f->blocks; b && !bad; b = b->next) {
        int n = 0;
        for (const IrInstr *x = b->instrs; x; x = x->next) n++;
        if (n > cap) { cap = n; at = realloc(at, (size_t)cap * sizeof *at); if (!at) { bad = ir_ghost_fail(f, NULL, "out of memory"); break; } }
        int i = 0;
        for (const IrInstr *x = b->instrs; x; x = x->next) at[i++] = x;
        int stack[64], sp = 0;
        for (i = 0; i < n && !bad; i++) {
            const IrInstr *x = at[i];
            if (x->op == IR_QVAR) {
                if (sp == 64) { bad = ir_ghost_fail(f, x, "quantifiers nested more than 64 deep"); break; }
                if (!x->ghost || x->n_operands != 0 || !x->result) { bad = ir_ghost_fail(f, x, "a malformed qvar"); break; }
                stack[sp++] = i;
                continue;
            }
            if (sp > 0 && (x->op == IR_ASSERT || x->op == IR_ASSUME || !x->ghost)) {
                bad = ir_ghost_fail(f, x, "an assert, an assume or real code inside a quantifier's slice"); break;
            }
            if (x->op != IR_FORALL) continue;
            if (sp == 0 || x->n_operands != 4 || !x->ghost || !x->result || x->operands[0] != at[stack[sp - 1]]->result) {
                bad = ir_ghost_fail(f, x, "a forall that does not close the innermost qvar"); break;
            }
            int iq = stack[--sp];
            const IrValue *q = at[iq]->result;
            for (int j = iq; j < i; j++) if (at[j]->result && QV_IN(at[j]->result)) dq[at[j]->result->id] = 0;
            dq[q->id] = 1;
            for (int j = iq + 1; j < i; j++) {
                const IrInstr *y = at[j];
                bool d = false;
                for (int k = 0; k < y->n_operands; k++) if (QV_IN(y->operands[k]) && dq[y->operands[k]->id]) d = true;
                if (y->result && QV_IN(y->result)) dq[y->result->id] = d;
            }
            for (int k = 1; k <= 2; k++) {
                const IrValue *r = x->operands[k];
                if (!QV_IN(r) || dq[r->id] || (db[r->id] == b && pos[r->id] > iq && pos[r->id] < i)) {
                    bad = ir_ghost_fail(f, x, "a forall's range depends on its own variable or is computed after its qvar"); break;
                }
            }
            for (int j = iq; j < i && !bad; j++) {
                const IrValue *r = at[j]->result;
                if (!r || !QV_IN(r) || !dq[r->id] || ub[r->id] == NULL) continue;
                if (ub[r->id] != b || last[r->id] > i || (last[r->id] == i && r != x->operands[0] && r != x->operands[3]))
                    bad = ir_ghost_fail(f, at[j], "a value that depends on a quantifier's variable is used outside its slice");
            }
        }
        if (!bad && sp != 0) bad = ir_ghost_fail(f, at[stack[sp - 1]], "a qvar no forall binds");
    }
    #undef QV_USE
    #undef QV_IN
done:
    free(last); free(pos); free(ub); free(db); free(dq); free(at);
    return bad;
}
static bool ir_ghost_verify_module(const IrFunc *mod) {
    for (const IrFunc *f = mod; f; f = f->next) if (!f->is_extern && (ir_ghost_verify(f) || ir_ghost_verify_quant(f))) return true;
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
        if (f->is_extern) continue;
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
