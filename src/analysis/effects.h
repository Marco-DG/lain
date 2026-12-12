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

// A function's DIRECT effects: its own calls, panics, allocations, and (semantic) divergence.
// --judge=authority: DIVERGE from the effect row, with no engine's verdict (see ir_effects_direct)
static bool ir_effects_row_only = false;
static IrEffect ir_effects_direct(IrFunc *f, IrFunc *mod) {
    IrEffect e = 0;
    for (IrBlock *b=f->blocks; b; b=b->next)
        for (IrInstr *ins=b->instrs; ins; ins=ins->next) {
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
                e |= IR_EFFECT_IO | IR_EFFECT_RAISES;
                if (ins->aux.opaque.writes) e |= IR_EFFECT_UNMODELLED_WRITE;
                continue;
            }
            if (ins->op != IR_CALL) continue;
            const IrName *cn = ins->aux.callee;
            if (ireff_name_is(cn, "panic", 5)) { e |= IR_EFFECT_RAISES; continue; }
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
                IrEffect arrow = (tt && tt->kind == IRT_FUNC) ? tt->fn_row : IR_EFFECT_TOP;
                e |= arrow;
                continue;
            }
            IrFunc *callee = ireff_find(mod, cn);
            if (callee) e |= ir_effects(callee, mod);   // transitive (memoized)
            else       e |= IR_EFFECT_IO;               // unknown callee ⇒ opaque external effect
        }
    // ALLOC: the function PRODUCES owned storage it did not receive.
    //
    // The bit existed in the lattice from the start and NOTHING EVER SET IT (D-14), so a real
    // allocator and a `printf` had the same row — `{IO}` — and `mem_alloc` was indistinguishable
    // from `mem_free`. Computing it needs a definition that is not Lain-shaped, and this is it:
    // a function allocates iff it RETURNS an owned pointer/slice whose provenance does not root
    // in one of its own parameters. That is what allocation IS in any language — new owned
    // storage appearing at the boundary — and it is decided from the IR alone.
    //
    // It also draws the distinction the row could not: `mem_alloc` returns owned storage rooted
    // in a call ⇒ ALLOC; `mem_free` consumes and returns nothing ⇒ not; a pass-through that
    // returns a parameter's own storage ⇒ not.
    if (f->ret_type && (f->ret_type->kind==IRT_PTR || f->ret_type->kind==IRT_SLICE)
        && f->ret_type->linear) {
        for (IrBlock *b=f->blocks; b && !(e & IR_EFFECT_ALLOC); b=b->next) {
            if (b->term.kind != IR_TERM_RET || !b->term.cond) continue;
            // walk the returned value back to its root through the address-forming ops
            IrValue *v = b->term.cond; bool from_param = false;
            for (int guard=0; v && guard<64; guard++) {
                IrInstr *d = NULL;
                for (IrBlock *bb=f->blocks; bb && !d; bb=bb->next)
                    for (IrInstr *i=bb->instrs; i; i=i->next)
                        if (i->result == v) { d = i; break; }
                if (!d) { from_param = true; break; }          // no defining instr ⇒ a parameter
                if (d->op==IR_CAST || d->op==IR_SLICE_DATA || d->op==IR_MAKE_SLICE
                    || d->op==IR_FIELD_PTR || d->op==IR_ELEM_PTR) { v = d->operands[0]; continue; }
                if (d->op==IR_LOAD && d->n_operands>=1) { v = d->operands[0]; continue; }
                break;                                          // a call/alloca/opaque root
            }
            if (!from_param) e |= IR_EFFECT_ALLOC;
        }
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
    IrEffect e = ir_effects_direct(f, mod);
    f->effects = e; f->effects_done = true; f->effects_in_progress = false;
    return e;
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
// write its caller can see (ir_func_writes_nothing_visible: none through a parameter, a binding to
// one, or a raw pointer it was handed): the call then has no behaviour anyone can observe, and it is there for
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
