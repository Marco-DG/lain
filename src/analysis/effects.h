// src/analysis/effects.h — Phase 3.3: the effect row as an IR pass (audit finding F1).
//
// Computes each function's effect set (IR_EFFECT_*) from the IR ALONE — no AST — and
// propagates it transitively over the call graph (callee ⊆ caller), memoized on IrFunc.
// This is the general effect LATTICE that replaces the PURE/PROC binary as the semantic
// authority on side effects; a `func` is exactly one whose effects avoid IO and DIVERGE.
//
// Sovereign: reads only ir.h + vra.h (the latter for loop-termination, i.e. DIVERGE). The
// module (IrFunc list, from ir_lower_module) carries extern STUBS so calls to externs are
// classified without the front-end.
#ifndef LAIN_EFFECTS_H
#define LAIN_EFFECTS_H

#include "../ir/ir.h"
#include "footprint.h"
#include "vra.h"
#include <string.h>

static bool ireff_name_is(const IrName *n, const char *s, int len) {
    return n && n->length==len && memcmp(n->name, s, (size_t)len)==0;
}
static IrEffect ir_effects(IrFunc *f, IrFunc *mod);   // fwd (recursion)
static bool ireff_cycle = false;     // a function in progress was met again: ir_effects closes the cycle
static int  ireff_depth = 0;

// A function's DIRECT effects: its own calls, panics, allocations, and (semantic) divergence.
// --judge=authority: DIVERGE from the effect row, with no engine's verdict (see ir_effects_direct)
static bool ir_effects_row_only = false;
// What ONE instruction does, its callee's whole row included. The row below and the check of the
// written row (ir_report_effects) both read it, so they cannot disagree on what a call brings in.
static IrEffect ir_instr_effect(const IrInstr *ins, IrFunc *mod) {
    // B3: an UNMODELLED construct could do anything, so it contributes the
    // conservative observable footprint. Without this, a function whose only
    // unmodelled part was an opaque looked PURE — and the effect row is what gates
    // the `const`/`pure` C annotations, where a wrong answer is a miscompile (gcc
    // eliding a call that must happen). This is the case the gate caught: 4
    // functions the effects pass previously SKIPPED (they were `incomplete`) started
    // being analysed and dropped their observable effects.
    if (ins->op == IR_OPAQUE) {
        // EVERY observable effect: an unmodelled construct may print, may panic, and
        // (per its footprint) may write. Leaving RAISES out was not conservative
        // enough — `else panic` inside an unmodelled expression lost its Raises and
        // the function looked non-panicking, which is exactly the annotation
        // miscompile this row exists to prevent.
        return IR_EFFECT_IO | IR_EFFECT_RAISES | (ins->aux.opaque.writes ? IR_EFFECT_UNMODELLED_WRITE : 0);
    }
    if (ins->op != IR_CALL) return 0;
    const IrName *cn = ins->aux.callee;
    if (ireff_name_is(cn, "panic", 5)) return IR_EFFECT_RAISES;
    // D-42: an INDIRECT call (aux.callee == NULL; operand 0 is the callee VALUE)
    // charged nothing at all, so a function whose only impurity was calling through a
    // pointer came out `{}` — pure and total. W130 then advised downgrading it to
    // `func`, taking that advice was accepted, and the result was a `func` that
    // performs IO. P4 says a `func` is referentially transparent; it was not.
    //
    // It escaped only because no `const` attribute is emitted for a function with a
    // function-pointer parameter, so gcc had nothing to elide. That is an unrelated
    // conservatism, not a defence.
    //
    // The answer is the arrow's effect bound, which the type now carries: a function is
    // verified against the arrow's ROW wherever it becomes a `*func` value (check_conversion
    // in sema/typecheck.h), so a call through it contributes exactly that row — nothing
    // for a bare `*func(...)`, whatever the `effects` clause names otherwise. ★ That
    // premise held only at a `var` initialiser until 2026-10-02 (I.53): an io function
    // stored by a struct constructor made `func run(s S) i32 { return s.cb(0) }` come out
    // `{}`, it was emitted `__attribute__((pure))`, and gcc -O1 deleted a call to it whose
    // result was unused, side effect and all. This is the same rule as IR_OPAQUE above, and it
    // is Nielson & Nielson's latent effect read off the type.
    if (!cn) {
        IrValue *tgt = ins->n_operands >= 1 ? ins->operands[0] : NULL;
        IrType  *tt  = tgt ? tgt->type : NULL;
        // The arrow's ROW is charged, exactly as declared. A type that is not a
        // function type at all (an unresolved indirect target) is ⊤, fail-closed.
        return (tt && tt->kind == IRT_FUNC) ? tt->fn_row : IR_EFFECT_TOP;
    }
    IrFunc *callee = ireff_find(mod, cn);
    return callee ? ir_effects(callee, mod)     // transitive (memoized)
                  : IR_EFFECT_IO;               // unknown callee ⇒ opaque external effect
}
// Does an owned parameter of this type hand over owned STORAGE? An owned pointer, slice or array,
// at any depth: a struct's field, an array's element, a sum's payload. One that holds only a scalar
// resource (`mov fd i32`) holds none.
static bool ireff_holds_storage(const IrType *t, bool owned, int depth) {
    if (!t || depth > 8) return false;
    switch (t->kind) {
        case IRT_PTR: case IRT_SLICE: return owned || t->linear;
        case IRT_ARRAY: return owned || t->linear || ireff_holds_storage(t->elem, false, depth + 1);
        case IRT_STRUCT: case IRT_SUM:
            for (int i = 0; i < t->n_fields; i++)
                if (ireff_holds_storage(t->fields[i], false, depth + 1)) return true;
            return false;
        case IRT_INT: case IRT_BOOL: case IRT_FLOAT: case IRT_FUNC: case IRT_VECTOR: case IRT_UNIT: case IRT_NEVER: case IRT_ZINT:
            return false;
    }
    return false;
}
static IrEffect ir_effects_direct(IrFunc *f, IrFunc *mod) {
    IrEffect e = 0;
    for (IrBlock *b = f->blocks; b; b = b->next)
        for (IrInstr *ins = b->instrs; ins; ins = ins->next) e |= ir_instr_effect(ins, mod);
    // ALLOC: the function PRODUCES owned storage it did not receive: it returns an owned pointer or
    // slice, and no owned parameter held any to hand back. That is what allocation IS in any
    // language, new owned storage at the boundary, and it tells `mem_alloc` from `mem_free` and from
    // a pass-through. A pointer adopted from a borrowed one (`p as mov *u8`) is new. (A function
    // that received storage and allocates too is charged by its call of the allocator.)
    if (f->ret_type && (f->ret_type->kind == IRT_PTR || f->ret_type->kind == IRT_SLICE) && f->ret_type->linear) {
        bool received = false;
        for (IrParam *p = f->params; p && !received; p = p->next)
            received = p->value && p->value->owns && ireff_holds_storage(p->value->type, true, 0);
        if (!received) e |= IR_EFFECT_ALLOC;
    }

    // DIVERGE: any loop the analyzer can't prove terminates. Uses vra_loop_terminates
    // DIRECTLY (not the func-gated VRA_TERMINATION obligation), so it applies to procs too.
    // The answer a top-level analysis already left on the function (vra.h, vra_loops_summary),
    // when there is one — the same analysis, not a second run of it.
    // --judge=authority (PE.10): from the ROW alone. An accepted program has every loop obligation
    // proved, and a loop is owed unless its function declares `diverge` and it carries no written
    // measure (D-44); a refused program emits no C. So a loop ends unless it is one of those.
    if (ir_effects_row_only) {
        if (f->may_diverge)
            for (IrBlock *b = f->blocks; b; b = b->next)
                if (b->is_loop_header && !b->has_measure) { e |= IR_EFFECT_DIVERGE; break; }
        return e;
    }
    if (f->vra_loops_summary) {
        if (f->vra_loops_summary == 2) e |= IR_EFFECT_DIVERGE;
        return e;
    }
    Vra *V = vra_analyze(f);
    for (IrBlock *b=f->blocks; b; b=b->next)
        if (b->is_loop_header && !vra_loop_terminates(V, b)) { e |= IR_EFFECT_DIVERGE; break; }
    vra_free(V);
    return e;
}

// Transitive effects, memoized. An EXTERN's row is BELIEVED (there is no body to infer from)
// and defaults to ⊤ — see below. A recursion cycle yields DIVERGE via the in-progress guard, unless
// a parameter is a well-founded measure (3.4) or, under the judge (ir_effects_row_only), the row says
// no `diverge` or the function carries a written `decreasing` (IrFunc.has_decreasing).
static IrEffect ir_effects(IrFunc *f, IrFunc *mod) {
    if (!f) return 0;
    // ★ E.5 — an extern with no row is ⊤, not ∅. It used to be `kind==PROC ? IO : 0`, i.e. the
    // KEYWORD decided, which made `extern func printf(fmt *u8, ...) i32` a statement that
    // printf is pure and total — believed by the front end and by the annotation pass that
    // gates gcc's `const`/`pure`. Three such declarations were in the corpus. The keyword now
    // decides nothing here (E.4 removed its meaning everywhere else); the ROW is the whole
    // claim, and its absence is the most pessimistic claim rather than the most optimistic one.
    if (f->is_extern)          return f->has_declared_row ? f->declared_row : IR_EFFECT_TOP;
    if (f->effects_done)       return f->effects;
    if (f->effects_in_progress) {
        ireff_cycle = true;
        // --judge=authority: a recursion is owed unless the row says `diverge` and no `decreasing`
        // is written, so in an accepted program it ends unless it is that one (the loop rule above)
        if (ir_effects_row_only) return (f->may_diverge && !f->has_decreasing) ? IR_EFFECT_DIVERGE : 0u;
        // 3.4: a recursion cycle is DIVERGE only if no parameter is a WELL-FOUNDED MEASURE.
        // Ask the octagon: does some parameter strictly shrink at every self-call and stay
        // bounded below? A binary search or a tree walk does, and was being called divergent
        // purely because the cycle rule could not look.
        Vra *V = vra_analyze(f);
        bool total = vra_recursion_terminates(V, f);
        vra_free(V);
        return total ? 0u : IR_EFFECT_DIVERGE;
    }
    f->effects_in_progress = true;
    ireff_depth++;
    IrEffect e = ir_effects_direct(f, mod);
    ireff_depth--;
    f->effects = e; f->effects_done = true; f->effects_in_progress = false;
    // ★ THE MEMBERS OF A CYCLE SHARE THEIR EFFECTS (ef1). A member met while another is in progress
    // read that one's row before it was known, and kept it: with `f` printing and calling `g`, and
    // `g` calling `f`, `g` was `{}`, "pure and total". Once the outermost call is done every function
    // it reached has a row, and they are closed over the calls until none grows.
    if (ireff_depth == 0 && ireff_cycle) {
        for (bool grew = true; grew; ) {
            grew = false;
            for (IrFunc *g = mod; g; g = g->next) {
                if (g->is_extern || !g->effects_done) continue;
                IrEffect ge = g->effects;
                for (IrBlock *b = g->blocks; b; b = b->next)
                    for (IrInstr *i = b->instrs; i; i = i->next) ge |= ir_instr_effect(i, mod);
                if (ge != g->effects) { g->effects = ge; grew = true; }
            }
        }
        ireff_cycle = false;
    }
    return f->effects;
}

// --dump-effects (I.143): one function's row as the IR computes it, the row that decides gcc's
// `pure`/`const` (annot.h) and what static evaluation may run. The front end printed its own
// inference instead, and called every `while A and B` loop {Diverge} that this analysis proves
// ends. An extern prints the row it declares, or every bit when it declares none (E.5).
static void ir_dump_effects_row(IrFunc *f, IrFunc *mod) {
    IrEffect e = ir_effects(f, mod);
    const IrName *n = f->src_name ? f->src_name : f->name;
    fprintf(stderr, "[effects] %s %.*s : {", f->is_extern ? "extern func" : "func",
            n ? (int)n->length : 1, n ? n->name : "?");
    const char *sep = "";
    if (e & IR_EFFECT_UNMODELLED_WRITE) { fprintf(stderr, "%sWrite",   sep); sep = ", "; }
    if (e & IR_EFFECT_DIVERGE)          { fprintf(stderr, "%sDiverge", sep); sep = ", "; }
    if (e & IR_EFFECT_RAISES)           { fprintf(stderr, "%sRaises",  sep); sep = ", "; }
    if (e & IR_EFFECT_IO)               { fprintf(stderr, "%sIO",      sep); sep = ", "; }
    if (e & IR_EFFECT_ALLOC)            { fprintf(stderr, "%sAlloc",   sep); sep = ", "; }
    fprintf(stderr, "}%s\n", e == 0 ? "  (pure & total)" : "");
}

// Compute effects for every function in the module (drives the fixpoint from each root).
static maybe_unused void ir_effects_module(IrFunc *mod) {
    for (IrFunc *f=mod; f; f=f->next) if (!f->is_extern) ir_effects(f, mod);
}

// Contracts plan 4.3 (R5): a LEMMA call never reaches the C. A call is one when its callee is a Lain
// function with no result, an empty effect row (no IO, no allocation, no panic, and it ends) and no
// write its caller can see, PROVED (ir_func_writes_nothing_visible: whatever that proof does not
// understand is a write, and the call stays): the call then has no behaviour anyone can observe, and it is there for
// what the analyses read from it, its `requires` owed at the call and its `ensures` stated after.
// Run after them, before the C is emitted, on every lowering the C is made from (--check-erasure's
// second one too, where ir_effects computes the rows on demand, from the same declarations).
static maybe_unused bool ir_is_lemma_call(const IrInstr *i, IrFunc *mod) {
    if (i->op != IR_CALL || !i->aux.callee) return false;
    if (i->result && i->result->type && i->result->type->kind != IRT_UNIT) return false;
    IrFunc *g = ireff_find(mod, i->aux.callee);
    if (!g || g->is_extern || (g->ret_type && g->ret_type->kind != IRT_UNIT)) return false;
    return ir_effects(g, mod) == 0 && ir_func_writes_nothing_visible(g, mod);
}
static maybe_unused void ir_erase_lemma_calls(IrFunc *mod) {
    for (IrFunc *f = mod; f; f = f->next) {
        if (f->is_extern) continue;
        for (IrBlock *b = f->blocks; b; b = b->next) {
            IrInstr **pp = &b->instrs, *last = NULL;
            while (*pp) {
                if (ir_is_lemma_call(*pp, mod)) { *pp = (*pp)->next; continue; }
                last = *pp; pp = &(*pp)->next;
            }
            b->instrs_tail = last;
        }
    }
}

#endif // LAIN_EFFECTS_H
