// wide.h — the shape a value wider than 64 bits may take (contracts plan, Phase 7 appendix).
//
// `+ - *` are exact up to 128 bits: `a * b` on two u64 is a u128, and the obligation is on its
// narrowing, never on the operation. Such a value lives only inside the expression that computes
// it. It is DEFINED by a CAST (the widening of a narrower value, or a narrowing between two wide
// types), a CONST, or `+ - *`; it is USED only by `+ - *`, a comparison or a CAST (its narrowing),
// and only in the block that defines it. It is never stored, loaded, passed, returned, joined by a
// phi or branched on, and no parameter, result or slot has a wide type.
//
// The reason is the numeric domain. VRA's bounds are int64, so its answer for a wide value cannot
// say "unbounded": every int64 pair is a false bound for one (the plan's VRA audit, 2026-12-08).
// VRA carries a wide value beside the octagon, exactly, at the few sites this shape lets one reach;
// every other analysis never sees one. A lowering that breaks the shape is a compiler bug: exit 70
// here, never a clamp in an analysis.
#ifndef LAIN_IR_WIDE_H
#define LAIN_IR_WIDE_H
#include "ir.h"
#include <stdio.h>
#include <stdlib.h>

static bool ir_wide_fail(const IrFunc *f, const IrInstr *i, const char *why) {
    fprintf(stderr, "internal error: a value wider than 64 bits in %.*s (line %ld): %s\n",
            f->name ? (int)f->name->length : 1, f->name ? f->name->name : "?", i ? (long)i->line : 0L, why);
    return true;
}
static bool ir_wide_def_ok(IrOp op) {
    return op == IR_CAST || op == IR_CONST || op == IR_ADD || op == IR_SUB || op == IR_MUL;
}
static bool ir_wide_use_ok(IrOp op) {
    return op == IR_ADD || op == IR_SUB || op == IR_MUL || op == IR_ICMP || op == IR_CAST;
}
// True (and a message) where the shape is broken.
static bool ir_wide_verify(const IrFunc *f) {
    if (ir_type_is_wide(f->ret_type)) return ir_wide_fail(f, NULL, "a function returns one");
    for (const IrParam *p = f->params; p; p = p->next)
        if (p->value && ir_type_is_wide(p->value->type)) return ir_wide_fail(f, NULL, "a parameter has a wide type");
    int nv = f->next_value_id > 0 ? f->next_value_id : 1;
    int32_t *in_block = malloc((size_t)nv * sizeof *in_block);   // the block that defined each wide value
    if (!in_block) return ir_wide_fail(f, NULL, "out of memory");
    for (int k = 0; k < nv; k++) in_block[k] = -1;
    bool bad = false;
    for (const IrBlock *b = f->blocks; b && !bad; b = b->next) {
        for (const IrInstr *i = b->instrs; i && !bad; i = i->next) {
            for (int k = 0; k < i->n_operands && !bad; k++) {
                const IrValue *o = i->operands[k];
                if (!o || !ir_type_is_wide(o->type)) continue;
                if (!ir_wide_use_ok(i->op)) bad = ir_wide_fail(f, i, "it is used by an instruction other than + - *, a comparison or a cast");
                else if (o->id < 0 || o->id >= nv || in_block[o->id] != b->id)
                    bad = ir_wide_fail(f, i, "it is used outside the block that computes it, or before it");
            }
            for (const IrPhiArg *p = i->phi_args; p && !bad; p = p->next)
                if (p->value && ir_type_is_wide(p->value->type)) bad = ir_wide_fail(f, i, "a phi joins one");
            if (bad || !i->result || !ir_type_is_wide(i->result->type)) continue;
            if (i->result->type->bits > 128) bad = ir_wide_fail(f, i, "it is wider than 128 bits");
            else if (!ir_wide_def_ok(i->op)) bad = ir_wide_fail(f, i, "it is defined by an instruction other than a cast, a constant or + - *");
            else if (i->op == IR_CAST && (i->n_operands < 1 || !i->operands[0] || !i->operands[0]->type ||
                                          i->operands[0]->type->kind != IRT_INT))
                bad = ir_wide_fail(f, i, "a cast to it from a value that is not an integer");
            // A wide constant's value is its int64 imm, exactly (VRA, the interpreter and the C
            // backend all read it so); a constant past i64 is a u64 constant widened by a cast.
            else if (i->op == IR_CONST && !i->result->type->is_signed && i->aux.imm < 0)
                bad = ir_wide_fail(f, i, "an unsigned constant below zero");
            else if (i->result->id >= 0 && i->result->id < nv) in_block[i->result->id] = b->id;
        }
        if (!bad && b->term.cond && ir_type_is_wide(b->term.cond->type))
            bad = ir_wide_fail(f, NULL, "a branch, switch or return on one");
    }
    free(in_block);
    return bad;
}
static bool ir_wide_verify_module(const IrFunc *mod) {
    for (const IrFunc *f = mod; f; f = f->next) if (!f->is_extern && ir_wide_verify(f)) return true;
    return false;
}
#endif
