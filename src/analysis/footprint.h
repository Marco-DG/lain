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
    if (!v || v->id<0 || v->id>=nvar || depth>64) return 0;
    IrInstr *d = def[v->id];
    if (!d) { int k = ireff_param_index(f, v); return (k>=0 && k<64) ? (IrRetainFootprint)1<<k : 0; }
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
static IrWriteFootprint ireff_write_roots(IrFunc *f, IrInstr **def, int nvar, IrValue *v, int depth) {
    if (depth > 64) return ~(IrWriteFootprint)0;
    if (!v || v->id<0 || v->id>=nvar) return 0;
    IrInstr *d = def[v->id];
    if (!d) { int k = ireff_param_index(f, v); return (k>=0 && k<64) ? (IrWriteFootprint)1<<k : 0; }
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
static IrWriteFootprint ir_param_writes(IrFunc *f, IrFunc *mod) {
    if (!f) return ~(IrWriteFootprint)0;
    if (f->is_extern) return ~(IrWriteFootprint)0;    // no body ⇒ assume it writes everything
    if (f->param_writes_done) return f->param_writes;
    f->param_writes_done = true;                       // recursion: the in-progress value is 0,
    f->param_writes = 0;                               // refined below (a fixpoint would only add)
    int nvar = f->next_value_id>0?f->next_value_id:1;
    IrInstr **def = calloc(nvar, sizeof(IrInstr*));
    if (!def) { f->param_writes = ~(IrWriteFootprint)0; return f->param_writes; }
    for (IrBlock *b=f->blocks;b;b=b->next)
        for (IrInstr *i=b->instrs;i;i=i->next)
            if (i->result && i->result->id>=0 && i->result->id<nvar) def[i->result->id]=i;
    IrWriteFootprint w = 0;
    for (IrBlock *b=f->blocks;b;b=b->next)
        for (IrInstr *i=b->instrs;i;i=i->next) {
            if (i->op == IR_STORE && i->n_operands>=1) {
                w |= ireff_write_roots(f, def, nvar, i->operands[0], 0);
            } else if (i->op == IR_OPAQUE && i->aux.opaque.writes) {
                w = ~(IrWriteFootprint)0;              // unmodelled ⇒ may write anything
            } else if (i->op == IR_CALL) {
                IrFunc *callee = ireff_find(mod, i->aux.callee);
                IrWriteFootprint cw = callee ? ir_param_writes(callee, mod) : ~(IrWriteFootprint)0;
                for (int a=0; a<i->n_operands; a++) {
                    if (a<64 && !((cw>>a)&1u)) continue;      // callee does not write there
                    w |= ireff_write_roots(f, def, nvar, i->operands[a], 0);
                }
            }
        }
    free(def);
    f->param_writes = w;
    return w;
}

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
            } else if (i->op == IR_OPAQUE && i->aux.opaque.writes) {
                ok = false;
            } else if (i->op == IR_CALL) {
                IrFunc *callee = ireff_find(mod, i->aux.callee);
                if (!callee || !ir_func_writes_only_owned_v(callee, mod, seen, nseen)) ok = false;
            }
        }
    free(def);
    return ok;
}
static bool ir_func_writes_only_owned(IrFunc *f, IrFunc *mod) {
    IrFunc *seen[256]; int n = 0;
    return ir_func_writes_only_owned_v(f, mod, seen, &n);
}
// ★ WRITES NOTHING ITS CALLER CAN SEE: no write through a parameter, and every store into its own
// locals or a parameter's place (so, with the first, its own locals only). Both halves are needed.
// ir_param_writes counts a parameter's own place; a raw pointer the function was handed inside a
// value (`pokei(b Box(*var i32)) i32 { unsafe { *b.p = 5 } return 1 }`) writes the caller's
// memory through neither, and was emitted `pure`. Read by gcc's `pure` (ir/annot.h).
static maybe_unused bool ir_func_writes_nothing_visible(IrFunc *f, IrFunc *mod) {
    return ir_param_writes(f, mod) == 0 && ir_func_writes_only_owned(f, mod);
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
static IrRetainFootprint ir_param_retains(IrFunc *f, IrFunc *mod) {
    if (!f) return ~(IrRetainFootprint)0;
    if (f->is_extern) return ~(IrRetainFootprint)0;   // no body ⇒ assume it keeps everything
    if (f->param_retains_done) return f->param_retains;
    f->param_retains_done = true;                     // recursion: 0 in progress, refined below
    f->param_retains = 0;
    int nvar = f->next_value_id>0?f->next_value_id:1;
    IrInstr **def = calloc(nvar, sizeof(IrInstr*));
    if (!def) { f->param_retains = ~(IrRetainFootprint)0; return f->param_retains; }
    for (IrBlock *b=f->blocks;b;b=b->next)
        for (IrInstr *i=b->instrs;i;i=i->next)
            if (i->result && i->result->id>=0 && i->result->id<nvar) def[i->result->id]=i;
    IrRetainFootprint r = 0;
    for (IrBlock *b=f->blocks;b;b=b->next) {
        for (IrInstr *i=b->instrs;i;i=i->next) {
            if (i->op == IR_STORE && i->n_operands>=2) {
                // The VALUE stored. No type filter: the walk itself is the filter — it
                // reaches a parameter only through address-forming ops and casts, so a stored
                // `x + 1` roots nowhere while a stored `&x` (however disguised) roots at x.
                r |= ireff_addr_mask(f, def, nvar, i->operands[1], 0);
            } else if (i->op == IR_OPAQUE) {
                r = ~(IrRetainFootprint)0;             // unmodelled ⇒ assume it keeps everything
            } else if (i->op == IR_CALL) {
                IrFunc *callee = ireff_find(mod, i->aux.callee);
                IrRetainFootprint cr = callee ? ir_param_retains(callee, mod) : ~(IrRetainFootprint)0;
                for (int a=0; a<i->n_operands; a++) {
                    if (a<64 && !((cr>>a)&1u)) continue;
                    r |= ireff_addr_mask(f, def, nvar, i->operands[a], 0);
                }
            }
        }
        // a RETURNED pointer outlives the call by definition
        if (b->term.kind==IR_TERM_RET && b->term.cond)
            r |= ireff_addr_mask(f, def, nvar, b->term.cond, 0);
    }
    free(def);
    f->param_retains = r;
    return r;
}

// ★ AN IMMUTABLE ARRAY HANDED TO A PARAMETER THE CALLEE WRITES. An array parameter is an
// output reference (`func set0(dst i32[3], v i32) { dst[0] = v }` writes the caller's array), so
// passing it an immutable local or a module constant let the callee write what the program
// declared immutable. sema marks such arguments (Expr.ro_root → IrInstr.ro_args); the callee's
// write footprint decides, and an extern, which may write anything, is refused conservatively.
static int ir_check_readonly_args(IrFunc *mod, const char *file) {
    int n = 0;
    for (IrFunc *f = mod; f; f = f->next) {
        if (f->is_extern) continue;
        for (IrBlock *b = f->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next) {
                if (i->op != IR_CALL || !i->ro_args) continue;
                IrFunc *callee = ireff_find(mod, i->aux.callee);
                IrWriteFootprint w = callee ? ir_param_writes(callee, mod) : ~(IrWriteFootprint)0;
                uint64_t bad = w & i->ro_args;
                if (!bad) continue;
                int k = 0; while (k < 64 && !(bad & ((uint64_t)1 << k))) k++;
                const IrName *cn = i->aux.callee;
                fprintf(stderr, "[E009] Error");
                ir_diag_locus(i->line, i->col, f);
                fprintf(stderr, ": argument %d of '%.*s' is an immutable array, and '%.*s' %s that "
                        "parameter: an array parameter is an output reference. Pass a `var` copy.\n",
                        k + 1, cn ? (int)cn->length : 1, cn ? cn->name : "?", cn ? (int)cn->length : 1,
                        cn ? cn->name : "?", (callee && !callee->is_extern) ? "writes" : "may write");
                if (file && i->line)
                    fprintf(stderr, "  --> %s:%lld:%lld\n", file, (long long)i->line, (long long)i->col);
                n++;
            }
    }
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
static const IrType *ir_func_lends_inside(const IrType *t, int d) {   // anywhere in a type
    if (!t || d > 8) return NULL;
    const IrType *s = ir_func_lends(t, NULL);
    if (s) return s;
    if (t->kind == IRT_STRUCT || t->kind == IRT_SUM)
        for (int k = 0; k < t->n_fields && !s; k++) s = ir_func_lends_inside(t->fields[k], d + 1);
    else if (t->kind == IRT_PTR || t->kind == IRT_ARRAY || t->kind == IRT_SLICE) s = ir_func_lends_inside(t->elem, d + 1);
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
        const IrType *s = ir_func_lends_inside(e->ret_type, 0);
        for (IrParam *p = e->params; p && !s; p = p->next) {
            const IrType *pt = p->value ? p->value->type : NULL; bool sl = false;
            const IrType *d = ir_func_lends(pt, &sl);
            if (d ? sl : (s = ir_func_lends_inside(pt, 0)) != NULL) { if (!s) s = d; }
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
