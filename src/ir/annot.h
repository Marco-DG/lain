// src/ir/annot.h — Stage IV item 4.1/4.3: THE BACKEND EARNS THE PROOFS.
//
// Everything the analyses established is, at the C boundary, a promise the optimizer cannot
// make for itself. `restrict` is the famous one — it is what lets a vectorizer skip the
// runtime overlap test — and in C it is the PROGRAMMER's word, unchecked, undefined if wrong.
// Here it is a THEOREM: the borrow checker has already refused every program in which two
// reference parameters could name the same object.
//
// The other two come from the EFFECT ROW, which is likewise computed rather than declared:
//   * `pure`        — no side effects; repeated calls may be folded together.
//   * `const`       — pure, and reads nothing but its arguments (no reference parameters).
//
// ★ MEASURED, so it is not overclaimed: in a single translation unit with every body visible,
// `pure`/`const` are INERT — gcc derives the same facts itself and its own IPA overrides the
// attribute (a `const` function that prints still prints at -O3, and one that aborts still
// aborts). The measured win here is entirely `restrict`: on `out[i] = a[i] + b[i]` over 1024
// elements, WITH it gcc emits one vectorized loop in 12 instructions; WITHOUT it, "loop
// versioned for vectorization because of possible aliasing" — two loops plus a runtime overlap
// test, 33 instructions. The attributes are kept because they are correct by construction and
// become live the moment the emission is split across TUs, or under -flto, or on an LLVM
// backend, where they are `readnone`/`readonly`.
//
// ★ The one rule that is not a free win, recorded because getting it wrong already produced a
// MISCOMPILE once in this project: `const`/`pure` license gcc to DELETE a call whose result is
// unused, so a function that can PANIC must never carry them — the abort disappears at -O2 and
// survives at -O0. Hence `effects == 0` (which includes Raises), not "no writes".
//
// Sovereign: reads ir.h plus the two analysis facts, and nothing from the front end. A second
// front end gets every one of these annotations without asking for them.
#ifndef LAIN_IR_ANNOT_H
#define LAIN_IR_ANNOT_H

#include "ir.h"
#include "forms_view.h"
#include "../analysis/footprint.h"
#include "../analysis/effects.h"

#define IR_C_POS_MAX 256        // parameters named by position; past them nothing is said
typedef struct {
    bool const_attr;    // __attribute__((const))  — result depends only on argument VALUES
    bool pure_attr;     // __attribute__((pure))   — no side effects; may read memory
} IrCAnnot;

// Does this parameter list contain anything the function could read memory through?
static bool ir_type_holds(const IrType *t, bool any, int depth);     // below
static bool ir_annot_reads_memory(IrFunc *f) {
    // A parameter that HOLDS a way to memory counts as one that is one (at1): a pointer inside a sum
    // passed by value was not seen, and `const` let gcc keep a result across a write to what it reads.
    for (IrParam *p=f->params; p; p=p->next) {
        IrType *t = p->value ? p->value->type : NULL;
        if (!t || t->kind==IRT_ARRAY || ir_type_holds(t, true, 0)) return true;
    }
    // A function with no reference parameters can still read a global. The IR models globals
    // by folding their values in (there is no load-from-global op), so reaching one means an
    // OPAQUE — and an opaque already forces every effect bit, so `effects == 0` covers it.
    return false;
}

static IrCAnnot ir_c_annot(IrFunc *f, IrFunc *mod) {
    IrCAnnot a = {0};
    if (!f || f->is_extern) return a;                    // no body ⇒ nothing computed to trust
    if (!f->ret_type || f->ret_type->kind==IRT_UNIT) return a;   // both attributes need a value
    if (f->is_variadic) return a;
    // ★ effects == 0, not "no writes". Raises is in there deliberately: `const`/`pure` let gcc
    // drop a call whose result is unused, and dropping a call that ABORTS is a miscompile.
    if (ir_effects(f, mod) != 0) return a;
    // ★★ AND an empty WRITE FOOTPRINT — the effect row alone is NOT enough, and finding out
    // why is the sharpest thing this file taught. `IR_EFFECT_UNMODELLED_WRITE` means "writes mutable
    // GLOBAL state", and says so: a write through a `var` parameter is deliberately excluded,
    // because it is part of the function's INTERFACE, visible to the caller through the
    // argument, not a hidden effect. That is the right lattice. It is the wrong gate for
    // gcc's `pure`, which forbids EVERY memory write. So `proc bump2(p *var i32, q *var i32)`
    // — which mutates both its arguments — had `effects == 0` and was being handed `pure`.
    // The two facts are complementary and both are needed; the footprint is the other half.
    // A write through a raw pointer the function was handed inside a value is neither: the
    // owned-only half of ir_func_writes_nothing_visible refuses it.
    if (mod && !ir_func_writes_nothing_visible(f, mod)) return a;
    // Nor does the footprint see a write a callee makes through a slice this function read out of a
    // struct: `wr(l.src, 9)` was no write of `l`, the function was `pure`, and gcc deleted its calls
    // (9 at -O0, 1 at -O2) or folded two equal ones into one (wl1).
    if (f->writes_loaded) return a;
    // Nor does anything a type says name the memory behind an address made of an integer (at1). `const` on
    // `func peek(at usize) i32` let gcc keep its result across a write to that place.
    if (f->makes_addr) return a;
    a.pure_attr  = true;
    // `const` on a proof too (wo1): no parameter was a reference, but a union passed by value held a slice, and an integer was
    // an address. `first(o)`, t[0] = 9, `first(o)` was one call at -O2.
    a.const_attr = mod && !ir_annot_reads_memory(f) && ir_func_reads_nothing_visible(f, mod);
    return a;
}

// `restrict` on a reference parameter. Justified by the BORROW CHECKER, not by syntax:
//   * a MUTABLE borrow is exclusive — no other live reference names that object, so nothing
//     can reach it except through this parameter;
//   * a SHARED borrow forbids any concurrent mutable borrow, so the object is not MODIFIED
//     during the call — and restrict's requirement only bites on modification (C11 6.7.3.1p4),
//     which is why two shared references to the same array are still fine.
// A RAW pointer (`*T` in `unsafe`) carries no such guarantee and gets nothing.
//
// ★ AND A RAW POINTER BESIDE IT TAKES IT AWAY. The borrow checker makes a borrow exclusive among
// BORROWS; a raw pointer is outside its reach. `p = &b[0]` then `f(var b, p)` hands `f` a
// `restrict` slice and a `*var u8` into the same bytes. E087 refuses `f(var b, &b[0])`, but
// not through the local, and following a pointer's provenance through fields and returns is
// unbounded. So `restrict` on `a` was the compiler's claim and a false one: `a[0] = 1;
// *q = 2; return a[0]` returned 2 at -O0 and 1 at -O2. A parameter keeps `restrict` only when
// no OTHER parameter carries a raw pointer (directly, or in a field or element held by value).
//
// ★ WHATEVER THE RAW POINTER'S POINTEE (al1). This asked whether the pointee type could alias
// the parameter's storage (the same type either way round, or bytes), which is C's strict-aliasing
// rule, and `unsafe` breaks it on purpose: `&x[0] as *var f32` points into an `i32` array. With
// that pointer beside `var a i32[]`, `a[0] = 1; *p = 0.0; return a[0]` returned 1 at -O2 even
// with -fno-strict-aliasing, because `restrict` is not type-based. A raw pointer's type says
// nothing about what it reaches.
static bool ir_is_borrow_ptr(const IrType *t) { return t && t->kind == IRT_PTR && t->borrowed && !t->is_raw; }
// What does a value of type `t` hold, directly or in a field, an element or a lane: a raw pointer (`any` false), or
// any way to memory at all? Every kind is named, so a new one does not compile until it is answered. A type
// whose fields are not visible, or that is too deep, holds both. ★ A SLICE's elements are asked too (at1): `s Item[]`
// with a raw pointer in Item gave the parameter beside it `restrict`, and `x[0]` was not read again after a
// write through `s[0].p` (0 at -O0, 1 at -O2).
static bool ir_type_holds(const IrType *t, bool any, int depth) {
    if (!t) return false;
    if (depth > 16) return true;
    switch (t->kind) {
        case IRT_PTR:
            // A borrow is the checker's business, but what it points AT may hold raw pointers:
            // a struct parameter travels as a borrowed address, and `h.p` is still raw.
            return any || !ir_is_borrow_ptr(t) || ir_type_holds(t->elem, any, depth + 1);
        case IRT_SLICE: return any || ir_type_holds(t->elem, any, depth + 1);
        case IRT_ARRAY: case IRT_VECTOR: return ir_type_holds(t->elem, any, depth + 1);
        case IRT_STRUCT: case IRT_SUM:
            if (t->n_fields > 0 && !t->fields) return true;
            for (int k = 0; k < t->n_fields; k++)
                if (ir_type_holds(t->fields[k], any, depth + 1)) return true;
            return false;
        case IRT_INT: case IRT_BOOL: case IRT_FLOAT: case IRT_FUNC: case IRT_UNIT: case IRT_NEVER: case IRT_ZINT:
            return false;                                 // an address kept in an integer: IrFunc.makes_addr
    }
    return true;
}
static bool ir_carries_raw(const IrType *t, int depth) { return ir_type_holds(t, false, depth); }
// ★ AND SO DOES A WRITE THROUGH A REFERENCE KEPT IN MEMORY (wl1). `clobber(l var Lx, s u8[4])` with
// `src u8[]` in Lx: `l.src[0] = 9` writes through a pointer LOADED from *l. C does not count it as
// based on `l`, and nothing at the call follows what l.src views, so `clobber(var l, text)` with
// l.src a view of text read s[0] twice around that write: 19 at -O0 and 11 at -O2, in safe code.
// The struct may be the parameter itself (`b.src` a view of `b.buf`), or a local built from one
// parameter and handed to a callee that does the write. So a function that may write through a
// loaded address, itself or in a callee, gives none of its parameters `restrict`. This says nothing
// about which parameter such a write reaches; when the footprint does, this can be narrowed.
//
// Does a value of type `t` hold a reference INSIDE it, or inside the memory it points to? A slice or
// a pointer that IS the value is not one: its address is the value's own.
static bool ir_holds_ref(const IrType *t, bool inside, int depth) {
    if (!t) return false;
    if (depth > 16) return true;
    switch (t->kind) {
        case IRT_SLICE: case IRT_PTR: return inside || ir_holds_ref(t->elem, true, depth + 1);
        case IRT_ARRAY: return ir_holds_ref(t->elem, true, depth + 1);
        case IRT_STRUCT: case IRT_SUM:
            for (int k = 0; k < t->n_fields; k++)
                if (ir_holds_ref(t->fields[k], true, depth + 1)) return true;
            return false;
        default: return false;
    }
}
// May the address `v` have been loaded from memory other than the function's own slots? A slot holds
// what was stored in it, so a load of one is as good as the values stored there; a slot whose
// address goes anywhere else may hold anything. Unknown is yes.
// `fields`: a reference read out of a struct or an array the function holds itself counts too (what a
// caller hands on); a plain binding of one does not.
static bool ir_addr_loaded(IrFunc *f, IrInstr **def, int nvar, IrValue *v, bool fields, int depth) {
    if (!v || v->id < 0 || v->id >= nvar || depth > 32) return true;
    IrInstr *d = def[v->id];
    if (!d)                                             // a parameter: its own address, unless it is
        return v->type && v->type->kind != IRT_PTR && v->type->kind != IRT_SLICE &&   // a value that
               ir_holds_ref(v->type, false, 0);                                    // holds references
    switch (d->op) {
        // A slot of its own; a text or a function, which has an address of its own and is never written. `printf("done\n")`
        // took `restrict` from every parameter of the function it stands in, and gcc could not vectorize its loops.
        case IR_ALLOCA: case IR_STR_CONST: case IR_FUNC_REF: return false;
        case IR_CONST: return d->aux.imm != 0;                               // the null pointer
        case IR_ELEM_PTR: case IR_FIELD_PTR: case IR_SLICE_DATA: case IR_MAKE_SLICE:
        case IR_SUBSLICE: case IR_CAST: case IR_SUM_PAYLOAD:
            return ir_addr_loaded(f, def, nvar, d->n_operands >= 1 ? d->operands[0] : NULL, fields, depth + 1);
        case IR_CALL:                                   // a returned reference: into an argument, or
            for (int a = 0; a < d->n_operands; a++)     // read out of what an argument holds
                if (d->operands[a] && ir_holds_ref(d->operands[a]->type, false, 0)) return true;
            /* fall through */
        case IR_STRUCT_NEW: case IR_ARRAY_NEW: case IR_SUM_NEW:
            for (int a = 0; a < d->n_operands; a++) {
                IrValue *o = d->operands[a];
                if (o && o->type && o->type->kind != IRT_INT && o->type->kind != IRT_BOOL &&
                    ir_addr_loaded(f, def, nvar, o, fields, depth + 1)) return true;
            }
            return false;
        case IR_PHI:
            for (IrPhiArg *pa = d->phi_args; pa; pa = pa->next)
                if (ir_addr_loaded(f, def, nvar, pa->value, fields, depth + 1)) return true;
            return false;
        case IR_LOAD: {
            IrInstr *slot = ireff_own_slot(def, nvar, d->n_operands >= 1 ? d->operands[0] : NULL);
            if (!slot || (fields && d->operands[0] != slot->result)) return true;
            for (IrBlock *b = f->blocks; b; b = b->next)
                for (IrInstr *i = b->instrs; i; i = i->next)
                    for (int o = 0; o < i->n_operands; o++) {
                        if (ireff_own_slot(def, nvar, i->operands[o]) != slot) continue;
                        if (!i->result && (i->op == IR_INIT || i->op == IR_SHAPE || i->op == IR_BORROW || i->op == IR_BORROW_END))
                            continue;                                    // says something of the slot, and does nothing
                        if (i->op == IR_LOAD || i->op == IR_CONSUME || i->op == IR_ELEM_PTR || i->op == IR_FIELD_PTR ||
                            i->op == IR_SLICE_DATA || i->op == IR_MAKE_SLICE || i->op == IR_SUBSLICE) continue;
                        if (i->op == IR_STORE && o == 0) {
                            if (i->n_operands >= 2 && ir_addr_loaded(f, def, nvar, i->operands[1], fields, depth + 1)) return true;
                            continue;
                        }
                        return true;
                    }
            return false;
        }
        default: return true;
    }
}
static bool ir_call_hands_refs(const IrInstr *c) {
    for (int a = 0; a < c->n_operands; a++)
        if (c->operands[a] && ir_holds_ref(c->operands[a]->type, false, 0)) return true;
    return false;
}
static int ir_call_refs(const IrInstr *c) {              // how many operands reach memory
    int n = 0;
    for (int a = 0; a < c->n_operands; a++) {
        const IrType *t = c->operands[a] ? c->operands[a]->type : NULL;
        if (t && (t->kind == IRT_PTR || t->kind == IRT_SLICE || t->kind == IRT_ARRAY || ir_holds_ref(t, false, 0))) n++;
    }
    return n;
}
// ★ THE CALLER'S HALF. `wr2(l.src, text)` hands wr2 two references into one array, and nothing at the
// call says what l.src views. wr2 writes only through its own parameter, so its body is innocent:
// 19 at -O0, 11 at -O2 all the same. A function that writes and is handed a loaded reference beside
// another one gives no `restrict` either, nor does what it hands two of its references on to.
//
// Fills IrFunc.writes_loaded and handed_loaded for the module: each body once, then through the call
// graph until nothing changes. A callee with no body, or reached through a pointer, may write through any
// reference it is handed.
// Does f get an address from C, as an extern's result or in a place it is lent? forms_view.h believes an extern's types,
// which is right for its question; here, C may have kept the address of any place it was given as `*T`
// (spec 17), so what comes back may be a parameter's own place. An OWNED result aliases nothing (malloc, fopen).
static bool ir_gets_c_address(IrFunc *f, IrFunc *mod) {
    for (IrBlock *b = f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next) {
            IrFunc *h = i->op == IR_CALL && i->aux.callee ? ireff_find(mod, i->aux.callee) : NULL;
            if (!h || !h->is_extern) continue;
            if (h->ret_type && !h->ret_type->linear && ir_type_holds(h->ret_type, true, 0)) return true;
            for (IrParam *q = h->params; q; q = q->next) {
                const IrType *t = q->value ? q->value->type : NULL;
                if (!t || ((t->kind == IRT_PTR || t->kind == IRT_SLICE || t->kind == IRT_ARRAY) && ir_type_holds(t->elem, true, 0))) return true;
            }
        }
    return false;
}
static void ir_mark_loaded_writes(IrFunc *mod) {
    for (IrFunc *f = mod; f; f = f->next) f->makes_addr = !f->is_extern && (jfw_makes_view(f, mod) || ir_gets_c_address(f, mod));
    for (IrFunc *f = mod; f; f = f->next) f->writes_loaded = f->handed_loaded = false;
    for (IrFunc *f = mod; f; f = f->next) {
        if (f->is_extern) continue;
        int nvar = f->next_value_id > 0 ? f->next_value_id : 1;
        IrInstr **def = calloc((size_t)nvar, sizeof(IrInstr*));
        if (!def) { f->writes_loaded = true; continue; }
        for (IrBlock *b = f->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next)
                if (i->result && i->result->id >= 0 && i->result->id < nvar) def[i->result->id] = i;
        bool w = false;
        for (IrBlock *b = f->blocks; b && !w; b = b->next)
            for (IrInstr *i = b->instrs; i && !w; i = i->next) {
                if (i->op == IR_STORE) w = ir_addr_loaded(f, def, nvar, i->n_operands ? i->operands[0] : NULL, false, 0);
                else if (i->op == IR_OPAQUE) w = i->aux.opaque.writes;
                else if (i->op != IR_CALL) w = !ir_op_writes_nothing(i->op);
                else {
                    IrFunc *g = ireff_find(mod, i->aux.callee);
                    IrWriteFootprint cw = g ? ir_param_writes(g, mod) : ~(IrWriteFootprint)0;
                    if ((!g || g->is_extern) && ir_call_hands_refs(i)) { w = true; break; }
                    for (int a = 0; a < i->n_operands && !w; a++) {
                        const IrType *t = i->operands[a] ? i->operands[a]->type : NULL;
                        if (a < 64 && !((cw >> a) & 1u)) continue;
                        if (t && (t->kind == IRT_PTR || t->kind == IRT_SLICE || t->kind == IRT_ARRAY))
                            w = ir_addr_loaded(f, def, nvar, i->operands[a], false, 0);
                    }
                }
            }
        f->writes_loaded = w;
        for (IrBlock *b = f->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next) {
                if (i->op != IR_CALL || ir_call_refs(i) < 2) continue;
                IrFunc *g = ireff_find(mod, i->aux.callee);
                for (int a = 0; g && !g->handed_loaded && a < i->n_operands; a++) {
                    const IrType *t = i->operands[a] ? i->operands[a]->type : NULL;
                    if (t && (t->kind == IRT_PTR || t->kind == IRT_SLICE || t->kind == IRT_ARRAY))
                        g->handed_loaded = ir_addr_loaded(f, def, nvar, i->operands[a], true, 0);
                }
            }
        free(def);
    }
    for (bool more = true; more; ) {
        more = false;
        for (IrFunc *f = mod; f; f = f->next) {
            if (f->is_extern) continue;
            for (IrBlock *b = f->blocks; b; b = b->next)
                for (IrInstr *i = b->instrs; i; i = i->next) {
                    if (i->op != IR_CALL) continue;
                    IrFunc *g = ireff_find(mod, i->aux.callee);
                    if (!g) continue;
                    if (!f->makes_addr && g->makes_addr) f->makes_addr = more = true;      // what a callee gets from C too
                    if (!f->writes_loaded && g->writes_loaded && ir_call_hands_refs(i)) f->writes_loaded = more = true;
                    if (f->handed_loaded && !g->handed_loaded && ir_call_refs(i) >= 2) g->handed_loaded = more = true;
                }
        }
    }
}
static bool ir_param_c_restrict_alone(IrValue *pv);
static bool ir_param_c_restrict(IrFunc *f, IrValue *pv) {
    if (!ir_param_c_restrict_alone(pv)) return false;
    // an address made of an integer, or got from C, may be the parameter's own place, and no argument says so (at1)
    if (f && f->makes_addr) return false;
    // a function that writes nothing has nothing for `restrict` to be wrong about
    if (f && (f->writes_loaded || (f->handed_loaded && !(f->param_writes_done && !f->param_writes)))) return false;
    for (IrParam *q = f ? f->params : NULL; q; q = q->next)
        if (q->value && q->value != pv && ir_carries_raw(q->value->type, 0)) return false;
    return true;
}
static bool ir_param_c_restrict_alone(IrValue *pv) {
    IrType *t = pv ? pv->type : NULL;
    if (!t) return false;
    if (t->kind == IRT_SLICE) return true;               // fat pointer: its data pointer
    if (t->kind == IRT_ARRAY) return true;               // a DECAYED fixed-array reference
    // ★ POSITIVE EVIDENCE, NOT THE ABSENCE OF EVIDENCE. This read `!t->is_raw`, and `is_raw`
    // defaults to false — so a pointer type built by any code path that did not think about the
    // question got `restrict`, which is UB if wrong. The default was the unsafe one, and chapter
    // 0's gap list has said so since it was written.
    //
    // `borrowed` is the fact stated positively: this pointer is a reference into storage the
    // caller owns, whose exclusivity some checker has discharged. A type nobody marked is now
    // simply not a borrow, and gets nothing. `is_raw` stays as the belt-and-braces half —
    // `&x` and `*T` in `unsafe` set it explicitly — so both a missing mark and an explicit raw
    // pointer fall on the safe side.
    if (t->kind == IRT_PTR)  return t->borrowed && !t->is_raw;
    return false;
}

// ── `nonnull` and `returns_nonnull`: A BORROW CAN NEVER BE NULL ─────────────────────────
// The second-largest thing the old backend says and the new one did not: 358 `nonnull` and 18
// `returns_nonnull` across the corpus, against zero. They are not decoration — gcc uses them
// to delete null tests and to propagate non-nullness into callers — and they are theorems
// here rather than promises, for the same reason `restrict` is: a BORROW is a reference to
// storage that exists, created from a live place by a checker that refused every program
// where it could dangle. Lain has no null borrow to express.
//
// A RAW pointer is exactly the case that must NOT get it. `*T` in `unsafe` may be null by
// construction — `var p *u8 = 0` is an ordinary program — so the test is `borrowed`, the fact
// stated positively, and never the absence of `is_raw`. Same discipline as `restrict` above,
// and for the same reason: a type nobody marked must fall on the safe side.
//
// ★ A SLICE IS NOT ONE (at1). An empty slice may have a null data pointer: C hands (0, NULL), and memory C
// zeroed holds one. `nonnull` with no list speaks of every pointer parameter, a slice's data pointer too, and
// gcc deleted the null test of a function it was handed to. So the borrows are named by position, as
// `nonnull(1, 4)`, and the short form is kept where no other parameter can be a pointer in the C.
// ★ "CAN BE" IS ASKED OF WHAT IT SURELY IS NOT (nn2, hole 155). The others were counted by a list of the kinds that are
// pointers, and the list had no sum: `*P | none` is a plain `P*` in the C, null for `none`, and beside a `var` parameter gcc
// deleted `if o`: 1 for 7, in safe code. An integer, a bool and a float are no pointers; for every other kind, known here or
// not, the borrows are named by position.
// ir_c_positions is the only walk that knows how C numbers them: a slice is two parameters.
typedef struct { int pos; IrParam *p; int k; } IrCPos;               // the C position of parameter k (a slice: of its length)
static int ir_c_positions(IrFunc *f, IrCPos *out, int max) {
    int n = 0, c = 1, k = 0;
    for (IrParam *p = f->params; p; p = p->next, k++) {
        const IrType *t = p->value ? p->value->type : NULL;
        if (n < max) out[n++] = (IrCPos){ c, p, k };
        c += t && t->kind == IRT_SLICE ? 2 : 1;
    }
    return n;
}
// Writes the attribute, or nothing. Returns whether it wrote one.
static bool ir_c_nonnull(IrFunc *f, FILE *o) {
    if (!f || f->is_extern || f->is_variadic) return false;
    IrCPos c[IR_C_POS_MAX]; int n = ir_c_positions(f, c, IR_C_POS_MAX), refs = 0, other = 0;
    bool is[IR_C_POS_MAX];
    for (int q = 0; q < n; q++) {
        const IrType *t = c[q].p->value ? c[q].p->value->type : NULL;
        is[q] = t && ((t->kind == IRT_PTR && t->borrowed && !t->is_raw) || (t->kind == IRT_ARRAY && t->array_len > 0));
        refs += is[q];
        other += !is[q] && !(t && (t->kind == IRT_INT || t->kind == IRT_BOOL || t->kind == IRT_FLOAT));
    }
    int all = 0; for (IrParam *p = f->params; p; p = p->next) all++;
    if (!refs) return false;
    if (!other && all == n) { fputs("__attribute__((nonnull)) ", o); return true; }
    fputs("__attribute__((nonnull(", o);
    for (int q = 0, w = 0; q < n; q++) if (is[q]) fprintf(o, "%s%d", w++ ? ", " : "", c[q].pos);
    fputs("))) ", o);
    return true;
}

// The return is a reference into the caller's storage — so it is a borrow, so it is not null.
// `ir_ret_is_borrow` is the one reader of that fact (it used to be a side flag on IrFunc), and
// this is its second client, which is the point of having moved it onto the type.
static bool ir_func_c_returns_nonnull(IrFunc *f) {
    // Only of a pointer: a `var T[]` result is a borrow too, and C returns it as a struct, on which gcc
    // refuses the attribute. `func f(var s i32[]) var i32[]` did not compile.
    return f && !f->is_extern && f->ret_type && f->ret_type->kind == IRT_PTR && ir_ret_is_borrow(f);
}

// ── `access(read_only|read_write, pointer_pos, size_pos)` ───────────────────────────────
// The last of README §8's five facts, and the only one that needs a CALLING CONVENTION rather
// than just a proof: it names PARAMETER POSITIONS — "parameter p points at `n` elements, and
// the function only reads them" — so the length has to BE a parameter. It became reachable
// the moment a slice started crossing the boundary as (length, pointer) instead of a fat
// struct.
//
// Both halves are already computed and neither is a promise:
//   * the EXTENT is the slice's own length, which the language carries and the analyses use
//     to prove every access in bounds;
//   * read_only vs read_write is the WRITE FOOTPRINT (C5) — `ir_param_writes`, bit k — which
//     is the same fact that decides whether two arguments naming one object is undefined at
//     all. Conservative direction: unknown ⇒ read_write, which claims less.
//
// Positions are 1-based and count C parameters, not IR ones — a slice occupies two — so this
// walks the parameter list the way the emitter does. That coupling is the reason it lives
// beside the emitter's own rule and not somewhere it could drift from it.
typedef struct { int ptr_pos, len_pos; bool read_only; } IrCAccess;

static int ir_c_access_list(IrFunc *f, IrFunc *mod, IrCAccess *out, int max) {
    if (!f || f->is_extern) return 0;
    int n = 0;
    IrWriteFootprint w = mod ? ir_param_writes(f, mod) : (IrWriteFootprint)~0ull;
    IrCPos c[IR_C_POS_MAX]; int nc = ir_c_positions(f, c, IR_C_POS_MAX);
    for (int q = 0; q < nc; q++) {
        IrType *t = c[q].p->value ? c[q].p->value->type : NULL; int cpos = c[q].pos, k = c[q].k;
        if (t && t->kind == IRT_SLICE) {
            // not a SENTINEL slice (PE.16): its pointer also reaches the 0 at index len, which an
            // access size of len would make an overread to gcc and to UBSan's object-size check
            if (n < max && !t->sentinel) {
                out[n].len_pos = cpos;          // the length comes first — see the emitter
                out[n].ptr_pos = cpos + 1;
                out[n].read_only = (k < 64) && !((w >> k) & 1ull) && !f->writes_loaded && !f->makes_addr;
                n++;
            }
        }
    }
    return n;
}

// `const` on the POINTEE, from the computed write footprint rather than the declaration.
//
// NOT currently emitted, and the reason is worth keeping: C's `const` is not an aliasing
// guarantee — it can be cast away, so no optimizer may rely on it — and qualifying a
// parameter cascades into every pointer derived from it (`&p[i]` is not const), which is real
// emitter complexity bought for nothing an optimizer can use. `restrict` is the qualifier
// that carries a fact. Kept because the footprint is the honest source for it the day the
// emitter propagates qualifiers, and because it documents which parameters are read-only.
static maybe_unused bool ir_param_c_const(IrFunc *f, IrFunc *mod, int k, IrValue *pv) {
    IrType *t = pv ? pv->type : NULL;
    if (!t || (t->kind!=IRT_PTR && t->kind!=IRT_SLICE)) return false;
    if (k >= 64) return false;                           // beyond the footprint's width
    IrWriteFootprint w = ir_param_writes(f, mod);
    return ((w >> k) & 1u) == 0;
}

#endif // LAIN_IR_ANNOT_H
