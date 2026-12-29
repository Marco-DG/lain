// src/analysis/footprint.h — PARAMETER FOOTPRINTS: two IR-level facts about what a call
// can reach through its arguments. They sit BELOW both the numeric domain and the effect
// lattice because both need them and neither defines them.
//
//   ir_param_writes  (C5)  — which parameters may this function write THROUGH, during the call
//   ir_param_retains       — which parameters' ADDRESSES may OUTLIVE the call
//
// Together they are the alias oracle: a call can perturb a caller's cell either because it
// was handed the address and writes it (WRITES), or because some earlier call kept the
// address and writes it now (RETAINS). A cell that is neither is untouched by the call, and
// the numeric domain may keep every fact it holds about it across the call — which is the
// whole point. Rooted through the address-forming ops, transitive over the call graph, and
// conservative wherever the body is not visible (extern / opaque ⇒ all ones).
#ifndef LAIN_FOOTPRINT_H
#define LAIN_FOOTPRINT_H

#include "../ir/ir.h"
#include <string.h>
#include <stdlib.h>

static IrFunc *ireff_find(IrFunc *mod, const IrName *name) {
    if (!name) return NULL;
    for (IrFunc *f=mod; f; f=f->next)
        if (f->name && f->name->length==name->length &&
            memcmp(f->name->name, name->name, (size_t)name->length)==0) return f;
    return NULL;
}

// C5: which PARAMETERS may this function write through? Rooted through the address-forming
// ops, so writing `p.field` or `p[i]` counts as writing p. Transitive: handing a parameter to
// a callee that writes its k-th parameter writes ours too.
//
// Conservative wherever it cannot see: an extern (no body) or an opaque may write anything.
static int ireff_param_index(IrFunc *f, IrValue *v) {
    int i = 0;
    for (IrParam *p = f->params; p; p = p->next, i++) if (p->value == v) return i;
    return -1;
}
// Retention needs a MASK, not a single root, and it must root through more than the
// address-forming ops:
//
//   * CASTS — a pointer laundered through an integer (`h.n = usize(var x)`) is still x's
//     address, and a walk that stops at a cast would answer "retains nothing";
//   * AGGREGATE CONSTRUCTORS — `Holder(var x)` carries &x into a struct, and the store that
//     follows stores the STRUCT, not the pointer. A single-chain walk sees an IR_STRUCT_NEW,
//     gives up, and misses the escape entirely. That is why this returns a mask: one value
//     may carry the addresses of several parameters at once.
static IrRetainFootprint ireff_addr_mask(IrFunc *f, IrInstr **def, int nvar, IrValue *v, int depth) {
    if (!v || v->id<0 || v->id>=nvar) return 0;
    if (depth>64) return ~(IrRetainFootprint)0;             // past the cap, it may retain every one
    IrInstr *d = def[v->id];
    if (!d) { int k = ireff_param_index(f, v); return k<0 ? 0 : k<64 ? (IrRetainFootprint)1<<k : ~(IrRetainFootprint)0; }   // no bit for it: all of them
    switch (d->op) {
        case IR_ELEM_PTR: case IR_FIELD_PTR:
        case IR_SLICE_DATA: case IR_MAKE_SLICE: case IR_SUBSLICE: case IR_CAST:
            return ireff_addr_mask(f, def, nvar, d->n_operands>=1?d->operands[0]:NULL, depth+1);
        case IR_STRUCT_NEW: case IR_ARRAY_NEW: case IR_SUM_NEW: {
            IrRetainFootprint m = 0;
            for (int i=0;i<d->n_operands;i++)
                m |= ireff_addr_mask(f, def, nvar, d->operands[i], depth+1);
            return m;
        }
        default: return 0;
    }
}
// ★ WHERE A WRITE LANDS: the parameters an address may point into. Address steps lead to their
// base, and two more sources are followed. An address LOADED from one of
// the function's own slots is whatever was stored there: a reference binding (`var a = var p.x`)
// keeps &p.x in a slot, and `a = 30` stores through a load of it. A walk that stopped at the load
// called that a write to nothing, so `setx(p var P) i32 { var a = var p.x; a = 30; return 1 }`
// was emitted `__attribute__((pure))`, and gcc, not inlining the call, printed the field's old
// value. A returned borrow (`var r = get(var p)`) points into the call's arguments, and a borrow
// kept in a struct (`Holder(var p.x)`) into the constructor's operands. A slot whose
// address is used other than as a load's or a store's address (handed to a call, stored, cast)
// may hold anything: every parameter. An address loaded from anywhere else (a raw pointer in a
// parameter's field) is not a parameter's own place; ir_func_writes_only_owned answers for it.
static IrInstr *ireff_own_slot(IrInstr **def, int nvar, IrValue *v) {
    for (int g = 0; v && v->id>=0 && v->id<nvar && g<10000; g++) {
        IrInstr *d = def[v->id];
        if (!d) return NULL;
        if (d->op == IR_ALLOCA) return d;
        if (d->op==IR_ELEM_PTR || d->op==IR_FIELD_PTR || d->op==IR_SLICE_DATA || d->op==IR_MAKE_SLICE ||
            d->op==IR_SUBSLICE) { v = d->n_operands>=1 ? d->operands[0] : NULL; continue; }
        return NULL;
    }
    return NULL;
}
// ★ ONE ANSWER PER VALUE. The walk follows a load to every store into its slot, and a store's value
// back to loads: in a loop that writes a slot from its own value (`x = x + 1` through a local) it
// revisited the same pair of values down to depth 64, scanning the function at each step, and
// tests/expressions/exact_compare_64bit_pass.ln did not finish in hours once every call argument
// was walked (the summaries above). A value's roots are kept once known (ireff_memo, set up by
// the caller with def); a value met again while its own walk is still running is a cycle, and
// answers every parameter, as the depth cap made the recursion answer for any value that reaches
// one. The answers are the walk's own, found once.
static IrWriteFootprint *ireff_memo;   // per value of the function being summarised
static uint8_t          *ireff_mstate; // 0 not asked, 1 being walked, 2 known
static bool              ireff_union;  // ireff_roots_once: a value met again adds nothing, at any depth
static IrWriteFootprint ireff_write_roots_raw(IrFunc *f, IrInstr **def, int nvar, IrValue *v, int depth);
static IrWriteFootprint ireff_write_roots(IrFunc *f, IrInstr **def, int nvar, IrValue *v, int depth) {
    if (!ireff_memo || !v || v->id<0 || v->id>=nvar) return ireff_write_roots_raw(f, def, nvar, v, depth);
    if (ireff_mstate[v->id] == 2) return ireff_memo[v->id];
    if (ireff_mstate[v->id] == 1) return ireff_union ? 0 : ~(IrWriteFootprint)0;
    ireff_mstate[v->id] = 1;
    IrWriteFootprint r = ireff_write_roots_raw(f, def, nvar, v, ireff_union ? 0 : depth);
    ireff_memo[v->id] = r; ireff_mstate[v->id] = 2;
    return r;
}
static IrWriteFootprint ireff_write_roots_raw(IrFunc *f, IrInstr **def, int nvar, IrValue *v, int depth) {
    if (depth > 64) return ~(IrWriteFootprint)0;
    if (!v || v->id<0 || v->id>=nvar) return 0;
    IrInstr *d = def[v->id];
    if (!d) { int k = ireff_param_index(f, v); return k<0 ? 0 : k<64 ? (IrWriteFootprint)1<<k : ~(IrWriteFootprint)0; }   // no bit for it: all of them
    IrWriteFootprint m = 0;
    switch (d->op) {
        case IR_ELEM_PTR: case IR_FIELD_PTR: case IR_SLICE_DATA: case IR_MAKE_SLICE:
        case IR_SUBSLICE: case IR_CAST: case IR_SUM_PAYLOAD:
            return ireff_write_roots(f, def, nvar, d->n_operands>=1 ? d->operands[0] : NULL, depth+1);
        case IR_STRUCT_NEW: case IR_ARRAY_NEW: case IR_SUM_NEW:   // a borrow kept in a value
        case IR_CALL:                                   // a returned borrow: into the arguments
            for (int a = 0; a < d->n_operands; a++) m |= ireff_write_roots(f, def, nvar, d->operands[a], depth+1);
            return m;
        case IR_PHI:
            for (IrPhiArg *pa = d->phi_args; pa; pa = pa->next) m |= ireff_write_roots(f, def, nvar, pa->value, depth+1);
            return m;
        case IR_LOAD: {
            IrInstr *slot = ireff_own_slot(def, nvar, d->n_operands>=1 ? d->operands[0] : NULL);
            if (!slot) return 0;
            for (IrBlock *b=f->blocks;b;b=b->next)
                for (IrInstr *i=b->instrs;i;i=i->next)
                    for (int o = 0; o < i->n_operands; o++) {
                        if (ireff_own_slot(def, nvar, i->operands[o]) != slot) continue;
                        if (i->op == IR_LOAD && o == 0) continue;
                        if (i->op==IR_ELEM_PTR || i->op==IR_FIELD_PTR || i->op==IR_SLICE_DATA ||
                            i->op==IR_MAKE_SLICE || i->op==IR_SUBSLICE) continue;   // a step: its uses are seen
                        if (i->op == IR_STORE && o == 0) {
                            if (i->n_operands >= 2) m |= ireff_write_roots(f, def, nvar, i->operands[1], depth+1);
                            continue;
                        }
                        return ~(IrWriteFootprint)0;    // the slot's address escapes
                    }
            return m;
        }
        default: return 0;
    }
}
// ★ A SUMMARY IN PROGRESS IS NOT A SUMMARY (ft1). Both footprints were memoised by marking the
// function done with an EMPTY value before its body was read, so a function that recursion reached
// meanwhile read "writes nothing" for its partner and CACHED its own result: with g calling f and
// f writing `x.q`, analysing f first gave g the footprint 0, `g(var a, a, 1)` was accepted (no
// write, so no conflict), g was emitted `pure` with both pointers `restrict`, and -O2 returned 1
// where -O0 returned 0. In the other order the same program was E004. Each footprint is now a
// least fixpoint over the module: a function's own part (its stores, its unmodelled writes, its
// calls to what has no visible body) and, per call to a function with a body, the roots of each
// argument, which count when the callee writes (retains) that parameter. From all-empty, the
// summaries only grow, so the iteration ends, and nothing is marked done before it has.
typedef struct { IrFunc *callee; int arg; uint64_t roots; } IreffEdge;
typedef struct { IrFunc **fs; uint64_t *base; IreffEdge **e; int *ne; int n; } IreffSys;
static void ireff_sys_free(IreffSys *S) {
    for (int k = 0; S->e && k < S->n; k++) free(S->e[k]);
    free(S->fs); free(S->base); free(S->e); free(S->ne);
}
// The functions to solve: those with a body not yet done (`done_of` reads the flag), and `want`.
static bool ireff_sys_init(IreffSys *S, IrFunc *mod, IrFunc *want, bool (*done_of)(IrFunc *)) {
    memset(S, 0, sizeof *S);
    int n = 0; bool in = false;
    for (IrFunc *g = mod; g; g = g->next) { if (g == want) in = true; if (!g->is_extern && !done_of(g)) n++; }
    if (!in) n++;
    S->fs = calloc((size_t)n, sizeof *S->fs); S->base = calloc((size_t)n, sizeof *S->base);
    S->e = calloc((size_t)n, sizeof *S->e); S->ne = calloc((size_t)n, sizeof *S->ne);
    if (!S->fs || !S->base || !S->e || !S->ne) { ireff_sys_free(S); return false; }
    for (IrFunc *g = mod; g; g = g->next) if (!g->is_extern && !done_of(g)) S->fs[S->n++] = g;
    if (!in) S->fs[S->n++] = want;
    return true;
}
static bool ireff_sys_edge(IreffSys *S, int k, IrFunc *callee, int arg, uint64_t roots) {
    IreffEdge *ne = realloc(S->e[k], (size_t)(S->ne[k] + 1) * sizeof *ne);
    if (!ne) return false;
    S->e[k] = ne; ne[S->ne[k]++] = (IreffEdge){ callee, arg, roots };
    return true;
}
static IrInstr **ireff_defs(IrFunc *f, int *nvar) {
    *nvar = f->next_value_id>0?f->next_value_id:1;
    IrInstr **def = calloc((size_t)*nvar, sizeof(IrInstr*));
    if (!def) return NULL;
    for (IrBlock *b=f->blocks;b;b=b->next)
        for (IrInstr *i=b->instrs;i;i=i->next)
            if (i->result && i->result->id>=0 && i->result->id<*nvar) def[i->result->id]=i;
    return def;
}
static bool ireff_writes_done_of(IrFunc *g) { return g->param_writes_done; }
static void ireff_solve_writes(IrFunc *mod, IrFunc *want) {
    IreffSys S;
    if (!ireff_sys_init(&S, mod, want, ireff_writes_done_of)) {
        want->param_writes = ~(IrWriteFootprint)0; want->param_writes_done = true; return;
    }
    bool ok = true;
    for (int k = 0; k < S.n && ok; k++) {
        IrFunc *f = S.fs[k];
        int nvar; IrInstr **def = ireff_defs(f, &nvar);
        if (!def) { ok = false; break; }
        ireff_memo = calloc((size_t)nvar, sizeof *ireff_memo);
        ireff_mstate = calloc((size_t)nvar, 1);
        if (!ireff_memo || !ireff_mstate) {
            free(ireff_memo); free(ireff_mstate); ireff_memo = NULL; ireff_mstate = NULL;
            free(def); ok = false; break;
        }
        IrWriteFootprint w = 0;
        for (IrBlock *b=f->blocks;b;b=b->next)
            for (IrInstr *i=b->instrs;i;i=i->next) {
                if (i->op == IR_STORE && i->n_operands>=1) {
                    w |= ireff_write_roots(f, def, nvar, i->operands[0], 0);
                } else if (i->op == IR_OPAQUE && i->aux.opaque.writes) {
                    w = ~(IrWriteFootprint)0;              // unmodelled ⇒ may write anything
                } else if (i->op == IR_CALL) {
                    IrFunc *callee = ireff_find(mod, i->aux.callee);
                    bool seen = callee && !callee->is_extern;  // no body ⇒ it writes everything
                    for (int a=0; a<i->n_operands; a++) {
                        IrWriteFootprint r = ireff_write_roots(f, def, nvar, i->operands[a], 0);
                        if (!r) continue;
                        if (!seen || a >= 64) w |= r;
                        else if (!ireff_sys_edge(&S, k, callee, a, r)) ok = false;
                    }
                }
            }
        free(ireff_memo); free(ireff_mstate); ireff_memo = NULL; ireff_mstate = NULL;
        free(def);
        S.base[k] = w;
    }
    for (int k = 0; k < S.n; k++) S.fs[k]->param_writes = ok ? S.base[k] : ~(IrWriteFootprint)0;
    for (bool ch = ok; ch; ) {
        ch = false;
        for (int k = 0; k < S.n; k++) {
            IrWriteFootprint w = S.fs[k]->param_writes;
            for (int q = 0; q < S.ne[k]; q++) {
                IreffEdge *e = &S.e[k][q];
                if ((e->callee->param_writes >> e->arg) & 1u) w |= e->roots;
            }
            if (w != S.fs[k]->param_writes) { S.fs[k]->param_writes = w; ch = true; }
        }
    }
    for (int k = 0; k < S.n; k++) S.fs[k]->param_writes_done = true;
    ireff_sys_free(&S);
}
static IrWriteFootprint ir_param_writes(IrFunc *f, IrFunc *mod) {
    if (!f) return ~(IrWriteFootprint)0;
    if (f->is_extern) return ~(IrWriteFootprint)0;    // no body ⇒ assume it writes everything
    if (!f->param_writes_done) ireff_solve_writes(mod, f);
    return f->param_writes;
}

enum { IRQ_NONE, IRQ_PARAMS };
static long irq_work;
static bool irq_own(IrFunc *f, IrInstr **def, int nvar, IrValue *v, int want, bool rd, uint64_t *mask, int depth);   // below

// ── OWNED-ONLY WRITES: can this function write memory it was NOT handed? ──────────────────
// Lain has no mutable globals (spec 12) and no stored references (E126), so a function reaches
// memory only through its parameters and its own locals — UNLESS it stores through a pointer it
// loaded from memory (a stashed raw pointer, unsafe code), writes opaquely, has no visible body
// (extern), or calls something that does. This answers "can a call that was not handed a
// persisting base write it?": for a callee whose every store roots at a parameter or a local
// alloca — transitively — no. That is what keeps `is_space(l.src[i])` from erasing what the
// caller knows about `l.src`, soundly: the persistence it would otherwise have to assume is a
// stash only unsafe code can make, and unsafe code fails this test.
static bool ir_func_writes_only_owned_v(IrFunc *f, IrFunc *mod, IrFunc **seen, int *nseen) {
    if (!f || f->is_extern) return false;
    for (int q = 0; q < *nseen; q++) if (seen[q] == f) return true;   // on the stack: its own
    if (*nseen >= 256) return false;                                   // body is being checked
    seen[(*nseen)++] = f;
    int nvar = f->next_value_id>0?f->next_value_id:1;
    IrInstr **def = calloc(nvar, sizeof(IrInstr*));
    if (!def) return false;
    for (IrBlock *b=f->blocks;b;b=b->next)
        for (IrInstr *i=b->instrs;i;i=i->next)
            if (i->result && i->result->id>=0 && i->result->id<nvar) def[i->result->id]=i;
    bool ok = true;
    for (IrBlock *b=f->blocks; b && ok; b=b->next)
        for (IrInstr *i=b->instrs; i && ok; i=i->next) {
            if (i->op == IR_STORE && i->n_operands>=1) {
                IrValue *v = i->operands[0];
                for (int g=0; v && v->id>=0 && v->id<nvar && g<10000; g++) {
                    IrInstr *d = def[v->id];
                    if (!d) break;                                  // a parameter: handed
                    if (d->op == IR_ALLOCA) break;                  // its own local
                    if (d->op==IR_ELEM_PTR || d->op==IR_FIELD_PTR || d->op==IR_SLICE_DATA ||
                        d->op==IR_MAKE_SLICE) { v = d->n_operands>=1 ? d->operands[0] : NULL; continue; }
                    ok = false; break;                              // loaded / computed address
                }
            } else if (i->op == IR_OPAQUE) {
                ok = !i->aux.opaque.writes;
            } else if (i->op != IR_CALL) {
                ok = ir_op_writes_nothing(i->op);
            } else {
                IrFunc *callee = ireff_find(mod, i->aux.callee);
                if (!callee || !ir_func_writes_only_owned_v(callee, mod, seen, nseen)) { ok = false; break; }
                // What the callee writes through an argument is this function's own only where that address is: a slice or
                // a pointer LOADED from memory (`fill(var l.src)`) names somebody else's storage (wo1).
                IrWriteFootprint cw = ir_param_writes(callee, mod);
                for (int a = 0; a < i->n_operands && ok; a++) {
                    const IrType *t = i->operands[a] ? i->operands[a]->type : NULL;
                    if ((a < 64 && !((cw >> a) & 1u)) || !t || (t->kind != IRT_PTR && t->kind != IRT_SLICE && t->kind != IRT_ARRAY)) continue;
                    ok = irq_own(f, def, nvar, i->operands[a], IRQ_PARAMS, false, NULL, 0);
                }
            }
        }
    free(def);
    return ok;
}
static bool ir_func_writes_only_owned(IrFunc *f, IrFunc *mod) {
    IrFunc *seen[256]; int n = 0; irq_work = 0;
    return ir_func_writes_only_owned_v(f, mod, seen, &n);
}
// ★ WRITES NOTHING ITS CALLER CAN SEE: a PROOF, and not that no write was found (wo1). What rests on it DELETES: a lemma
// call is erased (effects.h), and `pure` lets gcc drop a call (ir/annot.h). The summaries above answer another question, and
// `wr(var l.src)`, a slice kept in a struct handed to a callee that writes it, was charged to nobody: `clob(var l)` that does
// only that vanished from the C, in safe code. Here every instruction must be one this list knows to write nothing, or a
// write whose address is shown to be the function's own. Anything else answers "it writes": an opaque, a call of what has no
// body or is reached through a value, an address loaded from memory or made from an integer, an instruction not listed.
//
// Two things can be shown of f: that it writes only its own locals (IRQ_NONE), or, for a callee, only those and the places its
// parameters name, by address steps alone (IRQ_PARAMS): the parameters it was seen to write (for `const`, to read) are in `mask`, and the caller
// answers for what it hands to those. A function met again while its own proof is running is taken at the same word, with
// every parameter in its mask: the proof is of all the bodies in the cycle at once.
// `reads`: asked for gcc's `const` (ir/annot.h), it must also READ only its own locals, constant tables and string constants.
typedef struct { IrFunc *mod; IrFunc *f[64]; int w[64], n; bool reads; } IrQuiet;
// The instructions looked at in one question, the walks of irq_own included: past the limit the answer is "it writes".
static long irq_work;
enum { IRQ_WORK = 2000000 };
// Is v the address of a local of f, or (IRQ_PARAMS) of a parameter's place? By address steps, and through a slot that only
// ever holds such addresses (`var r = var i`).
static bool irq_own(IrFunc *f, IrInstr **def, int nvar, IrValue *v, int want, bool rd, uint64_t *mask, int depth) {
    if (depth > 16) return false;
    for (int g = 0; v && v->id >= 0 && v->id < nvar && g < 10000; g++) {
        IrInstr *d = def[v->id];
        if (!d) {
            int k = ireff_param_index(f, v);
            if (want != IRQ_PARAMS || k < 0) return false;
            if (mask) *mask |= k < 64 ? (uint64_t)1 << k : ~(uint64_t)0;
            return true;
        }
        switch (d->op) {
            case IR_ALLOCA: return rd || !d->data;                     // a module table is read, never written
            case IR_STR_CONST: return rd;
            case IR_ELEM_PTR: case IR_FIELD_PTR: case IR_SLICE_DATA: case IR_MAKE_SLICE: case IR_SUBSLICE:
                v = d->n_operands >= 1 ? d->operands[0] : NULL; continue;
            case IR_LOAD: {
                IrValue *s = d->n_operands >= 1 ? d->operands[0] : NULL;
                IrInstr *sd = s && s->id >= 0 && s->id < nvar ? def[s->id] : NULL;
                if (!sd || sd->op != IR_ALLOCA || sd->data) return false;
                bool stored = false;
                for (IrBlock *b = f->blocks; b; b = b->next)
                    for (IrInstr *i = b->instrs; i; i = i->next) {
                        if (++irq_work > IRQ_WORK) return false;
                        for (int o = 0; o < i->n_operands; o++) {
                            if (i->operands[o] != s || (i->op == IR_LOAD && o == 0)) continue;
                            if (i->op != IR_STORE || o != 0 || i->n_operands < 2) return false;
                            if (!irq_own(f, def, nvar, i->operands[1], want, rd, mask, depth + 1)) return false;
                            stored = true;
                        }
                    }
                return stored;
            }
            default: return false;
        }
    }
    return false;
}
static bool irq_prove(IrQuiet *Q, IrFunc *f, int want, uint64_t *mask) {
    if (!f || f->is_extern || f->incomplete || !f->entry) return false;
    for (int q = 0; q < Q->n; q++) if (Q->f[q] == f && Q->w[q] == want) { *mask = ~(uint64_t)0; return true; }
    if (Q->n == 64) return false;
    Q->f[Q->n] = f; Q->w[Q->n++] = want;
    int nvar; IrInstr **def = ireff_defs(f, &nvar);
    if (!def) { Q->n--; return false; }
    bool ok = true;
    for (IrBlock *b = f->blocks; b && ok; b = b->next) {
        for (IrInstr *i = b->instrs; i && ok; i = i->next) {
            if (++irq_work > IRQ_WORK) { ok = false; break; }
            switch (i->op) {
                case IR_CONST: case IR_CAST: case IR_ADD: case IR_SUB: case IR_MUL: case IR_SDIV: case IR_UDIV: case IR_SREM:
                case IR_UREM: case IR_NEG: case IR_AND: case IR_OR: case IR_XOR: case IR_SHL: case IR_LSHR: case IR_ASHR:
                case IR_BNOT: case IR_CTZ: case IR_CLZ: case IR_POPCOUNT: case IR_SIZEOF: case IR_ALIGNOF: case IR_ICMP:
                case IR_ALLOCA: case IR_VEC_MOVEMASK: case IR_VEC_SHUFFLE: case IR_FIELD_PTR: case IR_ELEM_PTR:
                case IR_SLICE_LEN: case IR_SLICE_DATA: case IR_MAKE_SLICE: case IR_SUBSLICE: case IR_ARRAY_NEW:
                case IR_STR_CONST: case IR_STRUCT_NEW: case IR_SUM_NEW: case IR_SUM_TAG: case IR_SUM_PAYLOAD: case IR_FUNC_REF:
                case IR_SHAPE: case IR_INIT: case IR_BORROW: case IR_BORROW_END: case IR_ASSUME: case IR_ASSERT:
                case IR_CONSUME: case IR_QVAR: case IR_FORALL: case IR_PHI: break;
                case IR_LOAD: case IR_SEQ_EQ:
                    for (int a = 0; Q->reads && a < i->n_operands && ok; a++) ok = irq_own(f, def, nvar, i->operands[a], want, true, mask, 0);
                    break;
                case IR_STORE: ok = i->n_operands >= 1 && irq_own(f, def, nvar, i->operands[0], want, false, mask, 0); break;
                case IR_CALL: {
                    IrFunc *g = i->aux.callee ? ireff_find(Q->mod, i->aux.callee) : NULL;
                    uint64_t none = 0, gm = 0;
                    if (g && irq_prove(Q, g, IRQ_NONE, &none)) break;
                    ok = g && irq_prove(Q, g, IRQ_PARAMS, &gm);
                    for (int a = 0; a < i->n_operands && ok; a++) {    // what it may write is what it is handed
                        const IrType *t = i->operands[a] ? i->operands[a]->type : NULL;
                        if (a < 64 && !((gm >> a) & 1u)) continue;
                        if (!t) ok = false;
                        else if (t->kind == IRT_PTR || t->kind == IRT_SLICE || t->kind == IRT_ARRAY)
                            ok = irq_own(f, def, nvar, i->operands[a], want, false, mask, 0);
                    }
                    break;
                }
                default: ok = false; break;
            }
        }
    }
    free(def);
    Q->n--;
    return ok;
}
static maybe_unused bool ir_func_writes_nothing_visible(IrFunc *f, IrFunc *mod) {
    if (ir_param_writes(f, mod) != 0 || !ir_func_writes_only_owned(f, mod)) return false;   // the summaries say it writes
    IrQuiet Q; memset(&Q, 0, sizeof Q); Q.mod = mod; irq_work = 0;
    uint64_t m = 0;
    return irq_prove(&Q, f, IRQ_NONE, &m);
}
// ...and reads nothing but its arguments' values: gcc's `const`, by which it folds two calls with a write between them.
static maybe_unused bool ir_func_reads_nothing_visible(IrFunc *f, IrFunc *mod) {
    IrQuiet Q; memset(&Q, 0, sizeof Q); Q.mod = mod; Q.reads = true; irq_work = 0;
    uint64_t m = 0;
    return irq_prove(&Q, f, IRQ_NONE, &m);
}

// ── RETENTION footprint: does a parameter's ADDRESS outlive the call? ────────────────────
// The alias oracle in vra.h wants to stop havocing every escaped cell at every call and havoc
// only what THIS call can reach. That is sound exactly when a callee cannot squirrel an address
// away for someone ELSE to write later — which Lain permits, because a struct field may hold a
// borrow (`type Holder { r var i32 }`), so the question has to be asked rather than assumed.
//
// A parameter is RETAINED if a pointer derived from it is STORED into memory, RETURNED, or
// passed to a callee that retains it. Storing an integer derived from it is not retention:
// `bump(var x) { x = x + 1 }` retains nothing, `stash(var h, var x) { h.r = var x }` retains x.
// Solved as ir_param_writes is (ft1): a least fixpoint over the module, never read in progress.
static bool ireff_retains_done_of(IrFunc *g) { return g->param_retains_done; }
static void ireff_solve_retains(IrFunc *mod, IrFunc *want) {
    IreffSys S;
    if (!ireff_sys_init(&S, mod, want, ireff_retains_done_of)) {
        want->param_retains = ~(IrRetainFootprint)0; want->param_retains_done = true; return;
    }
    bool ok = true;
    for (int k = 0; k < S.n && ok; k++) {
        IrFunc *f = S.fs[k];
        int nvar; IrInstr **def = ireff_defs(f, &nvar);
        if (!def) { ok = false; break; }
        IrRetainFootprint r = 0;
        for (IrBlock *b=f->blocks;b;b=b->next) {
            for (IrInstr *i=b->instrs;i;i=i->next) {
                if (i->op == IR_STORE && i->n_operands>=2) {
                    // The VALUE stored. No type filter: the walk itself is the filter — it
                    // reaches a parameter only through address-forming ops and casts, so a stored
                    // `x + 1` roots nowhere while a stored `&x` (however disguised) roots at x.
                    r |= ireff_addr_mask(f, def, nvar, i->operands[1], 0);
                } else if (i->op == IR_OPAQUE) {
                    r = ~(IrRetainFootprint)0;         // unmodelled ⇒ assume it keeps everything
                } else if (i->op == IR_CALL) {
                    IrFunc *callee = ireff_find(mod, i->aux.callee);
                    bool seen = callee && !callee->is_extern;  // no body ⇒ it keeps everything
                    for (int a=0; a<i->n_operands; a++) {
                        IrRetainFootprint m = ireff_addr_mask(f, def, nvar, i->operands[a], 0);
                        if (!m) continue;
                        if (!seen || a >= 64) r |= m;
                        else if (!ireff_sys_edge(&S, k, callee, a, m)) ok = false;
                    }
                }
            }
            // a RETURNED pointer outlives the call by definition
            if (b->term.kind==IR_TERM_RET && b->term.cond)
                r |= ireff_addr_mask(f, def, nvar, b->term.cond, 0);
        }
        free(def);
        S.base[k] = r;
    }
    for (int k = 0; k < S.n; k++) S.fs[k]->param_retains = ok ? S.base[k] : ~(IrRetainFootprint)0;
    for (bool ch = ok; ch; ) {
        ch = false;
        for (int k = 0; k < S.n; k++) {
            IrRetainFootprint r = S.fs[k]->param_retains;
            for (int q = 0; q < S.ne[k]; q++) {
                IreffEdge *e = &S.e[k][q];
                if ((e->callee->param_retains >> e->arg) & 1u) r |= e->roots;
            }
            if (r != S.fs[k]->param_retains) { S.fs[k]->param_retains = r; ch = true; }
        }
    }
    for (int k = 0; k < S.n; k++) S.fs[k]->param_retains_done = true;
    ireff_sys_free(&S);
}
static IrRetainFootprint ir_param_retains(IrFunc *f, IrFunc *mod) {
    if (!f) return ~(IrRetainFootprint)0;
    if (f->is_extern) return ~(IrRetainFootprint)0;   // no body ⇒ assume it keeps everything
    if (!f->param_retains_done) ireff_solve_retains(mod, f);
    return f->param_retains;
}

// ★ AN IMMUTABLE ARRAY HANDED TO A PARAMETER THE CALLEE WRITES. An immutable local, a module constant
// or a shared parameter, passed to an array or slice parameter: sema marks such arguments
// (Expr.ro_root → IrInstr.ro_args) and has refused every `var` lend of one, so the callee writes it
// only through a raw pointer it makes in `unsafe`.
//
// WHO WRITES HERE IS WHO DECLARES IT. ir_param_writes answers another question, whether a fact about
// the storage survives the call, and there an extern may do anything: `read(fd, buf *u8)` is declared
// with a plain `*u8` in real programs. Whether read-only storage may be PASSED is a matter of what the
// callee is declared to do: an extern, a variadic argument and a call through a pointer write through
// a `*var T` and not through a `*T`, as in Lain. Asked of ir_param_writes, `func put(s u8[:0], f *FILE)
// { fputs(s.data, f) }` "wrote" s, and no caller could pass on its own shared slice.
static bool ireff_grants_write(const IrType *t) {    // does a value of type t carry a writable address?
    if (!t) return true;
    if (t->kind == IRT_PTR) return t->ptr_mut;
    if (t->kind == IRT_STRUCT || t->kind == IRT_SUM)
        for (int k = 0; k < t->n_fields; k++)
            if (t->fields[k] && ireff_grants_write(t->fields[k])) return true;
    return false;                                     // an array or a slice: a `var` one is never lent this
}
// The type the callee declares for operand a: an extern's parameter, a function pointer's (operand 0
// is the pointer), and for a variadic argument the argument's own.
static const IrType *ireff_declared_arg_type(const IrInstr *call, IrFunc *callee, int a) {
    if (callee) {
        IrParam *p = callee->params;
        for (int k = 0; p && k < a; k++) p = p->next;
        if (p) return p->value ? p->value->type : NULL;
    } else if (!call->aux.callee && a >= 1) {
        const IrType *ft = call->operands[0] ? call->operands[0]->type : NULL;
        if (ft && ft->kind == IRT_PTR) ft = ft->elem;
        if (ft && ft->kind == IRT_FUNC && a - 1 < ft->n_fields) return ft->fields[a - 1];
    }
    return call->operands[a] ? call->operands[a]->type : NULL;
}
// The parameters `v` may point into, asked once per question with a fresh visited set.
static IrWriteFootprint ireff_roots_once(IrFunc *f, IrInstr **def, int nvar, IrValue *v) {
    ireff_memo = calloc((size_t)nvar, sizeof *ireff_memo);
    ireff_mstate = calloc((size_t)nvar, 1);
    IrWriteFootprint r = ~(IrWriteFootprint)0;
    if (ireff_memo && ireff_mstate) { ireff_union = true; r = ireff_write_roots(f, def, nvar, v, 0); ireff_union = false; }
    free(ireff_memo); free(ireff_mstate); ireff_memo = NULL; ireff_mstate = NULL;
    return r;
}
typedef struct { int f, g, arg; IrWriteFootprint roots; } IrPermEdge;   // f passes `roots` as g's arg
// w[i] = the parameters function i of the module writes, by its body and by what its callees declare.
// Recursion is a fixpoint: a call inside a cycle is an edge, propagated until nothing is added.
static IrWriteFootprint *ireff_permitted_writes(IrFunc *mod, int *count) {
    int n = 0;
    for (IrFunc *f = mod; f; f = f->next) n++;
    IrFunc **fn = calloc((size_t)n + 1, sizeof *fn);
    IrWriteFootprint *w = calloc((size_t)n + 1, sizeof *w);
    IrPermEdge *e = NULL; int ne = 0, cap = 0;
    if (!fn || !w) { free(fn); free(w); return NULL; }
    n = 0;
    for (IrFunc *f = mod; f; f = f->next) fn[n++] = f;
    for (int x = 0; x < n; x++) {
        IrFunc *f = fn[x];
        if (f->is_extern) continue;
        int nvar = f->next_value_id > 0 ? f->next_value_id : 1;
        IrInstr **def = calloc((size_t)nvar, sizeof *def);
        if (!def) { w[x] = ~(IrWriteFootprint)0; continue; }
        for (IrBlock *b = f->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next)
                if (i->result && i->result->id >= 0 && i->result->id < nvar) def[i->result->id] = i;
        for (IrBlock *b = f->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next) {
                if (i->op == IR_STORE && i->n_operands >= 1)
                    w[x] |= ireff_roots_once(f, def, nvar, i->operands[0]);
                else if (i->op == IR_OPAQUE && i->aux.opaque.writes)
                    w[x] = ~(IrWriteFootprint)0;
                if (i->op != IR_CALL) continue;
                IrFunc *g = ireff_find(mod, i->aux.callee);
                int gi = -1;
                if (g && !g->is_extern) for (gi = 0; fn[gi] != g; gi++) {}
                for (int a = 0; a < i->n_operands; a++) {
                    if (gi < 0 && !ireff_grants_write(ireff_declared_arg_type(i, g, a))) continue;
                    IrWriteFootprint r = ireff_roots_once(f, def, nvar, i->operands[a]);
                    if (!r) continue;
                    if (gi < 0 || a >= 64) { w[x] |= r; continue; }
                    if (ne == cap) {
                        cap = cap ? cap * 2 : 64;
                        IrPermEdge *ne2 = realloc(e, (size_t)cap * sizeof *e);
                        if (!ne2) { free(e); free(def); free(fn); free(w); return NULL; }
                        e = ne2;
                    }
                    e[ne++] = (IrPermEdge){ x, gi, a, r };
                }
            }
        free(def);
    }
    for (bool more = true; more; ) {
        more = false;
        for (int k = 0; k < ne; k++)
            if (((w[e[k].g] >> e[k].arg) & 1u) && (e[k].roots & ~w[e[k].f])) { w[e[k].f] |= e[k].roots; more = true; }
    }
    free(e); free(fn);
    *count = n;
    return w;
}
static int ir_check_readonly_args(IrFunc *mod, const char *file) {
    int n = 0, nw = 0;
    IrWriteFootprint *pw = NULL;                      // made at the first marked argument
    for (IrFunc *f = mod; f; f = f->next) {
        if (f->is_extern) continue;
        for (IrBlock *b = f->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next) {
                if (i->op != IR_CALL || !i->ro_args) continue;
                IrFunc *callee = ireff_find(mod, i->aux.callee);
                if (!callee || callee->is_extern) continue;   // declared without `var`: it only reads
                if (!pw && !(pw = ireff_permitted_writes(mod, &nw))) return 1;
                int ci = 0;
                for (IrFunc *g = mod; g != callee; g = g->next) ci++;
                uint64_t bad = pw[ci] & i->ro_args;
                if (!bad) continue;
                int k = 0; while (k < 64 && !(bad & ((uint64_t)1 << k))) k++;
                const IrName *cn = i->aux.callee;
                fprintf(stderr, "[E009] Error");
                ir_diag_locus(i->line, i->col, f);
                fprintf(stderr, ": argument %d of '%.*s' is an immutable array, and '%.*s' writes that "
                        "parameter through a raw pointer. Pass a `var` copy.\n",
                        k + 1, cn ? (int)cn->length : 1, cn ? cn->name : "?", cn ? (int)cn->length : 1,
                        cn ? cn->name : "?");
                if (file && i->line)
                    fprintf(stderr, "  --> %s:%lld:%lld\n", file, (long long)i->line, (long long)i->col);
                n++;
            }
    }
    free(pw);
    return n;
}

// A FUNCTION THAT CROSSES INTO C with a struct lent in its type: `extern func each(f *func(P) i32)`. C passes
// the struct itself, a Lain function reads an address, and the call back crashed. A function NAMED at the
// call is adapted (emit_c.h, lain_b_NAME). Refused: a value made at run time, which may have either
// convention; such a function inside a struct or a result; and one that also takes a slice. The way out is
// C's own: `*func(*P) i32`.
static const IrType *ir_func_lends(const IrType *t, bool *slice) {
    if (t && t->kind == IRT_PTR) t = t->elem;
    if (!t || t->kind != IRT_FUNC) return NULL;
    const IrType *s = NULL;
    for (int k = 0; k < t->n_fields; k++) {
        if (!s && ir_lent_struct(t->fields[k])) s = t->fields[k]->elem;
        if (slice && t->fields[k] && t->fields[k]->kind == IRT_SLICE) *slice = true;
    }
    return s;
}
// Anywhere in a type, however deep: a pointer may lead back to the type it is in, so each is asked once.
static const IrType *ir_func_lends_inside(const IrType *t) {
    const IrType **v = NULL, *s = NULL; int n = 0, cap = 0;
    for (int i = -1; i < n && !s; i++) {
        const IrType *x = i < 0 ? t : v[i];
        if (!x || (s = ir_func_lends(x, NULL))) continue;
        bool fields = x->kind == IRT_STRUCT || x->kind == IRT_SUM;
        if (!fields && x->kind != IRT_PTR && x->kind != IRT_ARRAY && x->kind != IRT_SLICE) continue;
        for (int k = 0; k < (fields ? x->n_fields : 1); k++) {
            const IrType *y = fields ? x->fields[k] : x->elem;
            bool seen = !y || y == t;
            for (int j = 0; j < n && !seen; j++) seen = v[j] == y;
            if (seen) continue;
            if (n == cap) {
                cap = cap ? 2 * cap : 16; v = realloc(v, sizeof *v * (size_t)cap);
                if (!v) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
            }
            v[n++] = y;
        }
    }
    free(v);
    return s;
}
static void ir_callback_error(const char *file, long long ln, long long co, const IrFunc *e, const IrType *s, const char *what) {
    int nl = s->sname ? (int)s->sname->length : 1; const char *nm = s->sname ? s->sname->name : "?";
    fprintf(stderr, "[E122] Error Ln %lld, Col %lld: %s '%.*s': C passes a '%.*s' itself, and a Lain function is given its "
            "address. Write that parameter of the function type as `*%.*s`.\n", ln, co, what,
            e->name ? (int)e->name->length : 1, e->name ? e->name->name : "?", nl, nm, nl, nm);
    if (file && ln) fprintf(stderr, "  --> %s:%lld:%lld\n", file, ln, co);
}
static int ir_check_extern_callbacks(IrFunc *mod, const char *file) {
    int n = 0;
    for (IrFunc *e = mod; e; e = e->next) {                    // what no call can put right
        if (!e->is_extern) continue;
        const IrType *s = ir_func_lends_inside(e->ret_type);
        for (IrParam *p = e->params; p && !s; p = p->next) {
            const IrType *pt = p->value ? p->value->type : NULL; bool sl = false;
            const IrType *d = ir_func_lends(pt, &sl);
            if (d ? sl : (s = ir_func_lends_inside(pt)) != NULL) { if (!s) s = d; }
        }
        if (!s) continue;
        ir_callback_error(file, (long long)e->src_line, (long long)e->src_col, e, s, "a function lent a struct cannot cross into extern");
        n++;
    }
    for (IrFunc *f = mod; f; f = f->next) {
        if (f->is_extern || n) continue;
        IrInstr **def = calloc((size_t)(f->next_value_id > 0 ? f->next_value_id : 1), sizeof *def);
        if (!def) { fprintf(stderr, "internal error: out of memory checking calls into C\n"); exit(70); }
        for (IrBlock *b = f->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next) if (i->result) def[i->result->id] = i;
        for (IrBlock *b = f->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next) {
                IrFunc *e = (i->op == IR_CALL || i->op == IR_FUNC_REF) && i->aux.callee ? ireff_find(mod, i->aux.callee) : NULL;
                if (!e || !e->is_extern) continue;
                int k = 0;
                for (IrParam *p = e->params; p; p = p->next, k++) {
                    const IrType *s = ir_func_lends(p->value ? p->value->type : NULL, NULL);
                    if (!s) continue;
                    if (i->op == IR_CALL && k < i->n_operands && i->operands[k] && def[i->operands[k]->id] && def[i->operands[k]->id]->op == IR_FUNC_REF) continue;
                    ir_callback_error(file, (long long)i->line, (long long)i->col, e, s,
                                      i->op == IR_CALL ? "name the function here, not a value holding one, for extern" : "this extern is not a function value, as it takes a function lent a struct:");
                    n++;
                }
            }
        free(def);
    }
    return n;
}

#endif // LAIN_FOOTPRINT_H
