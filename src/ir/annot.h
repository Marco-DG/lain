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
#include "../analysis/footprint.h"
#include "../analysis/effects.h"

typedef struct {
    bool const_attr;    // __attribute__((const))  — result depends only on argument VALUES
    bool pure_attr;     // __attribute__((pure))   — no side effects; may read memory
} IrCAnnot;

// Does this parameter list contain anything the function could read memory through?
static bool ir_annot_reads_memory(IrFunc *f) {
    for (IrParam *p=f->params; p; p=p->next) {
        IrType *t = p->value ? p->value->type : NULL;
        if (t && (t->kind==IRT_PTR || t->kind==IRT_SLICE || t->kind==IRT_ARRAY)) return true;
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
    a.pure_attr  = true;
    a.const_attr = !ir_annot_reads_memory(f);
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
// no OTHER parameter carries a raw pointer (directly, or in a field or element held by value)
// whose pointee could alias its storage: the same type held either way round, or a byte or
// opaque pointee, which C lets alias anything.
static bool ir_same_type(const IrType *a, const IrType *b, int depth) {
    if (a == b) return true;
    if (!a || !b || a->kind != b->kind || depth > 16) return false;
    switch (a->kind) {
        case IRT_INT:   return a->bits == b->bits && a->is_signed == b->is_signed;
        case IRT_FLOAT: return a->float_bits == b->float_bits;
        case IRT_BOOL:  return true;
        case IRT_STRUCT: case IRT_SUM:
            return a->sname && b->sname && a->sname->length == b->sname->length &&
                   memcmp(a->sname->name, b->sname->name, (size_t)a->sname->length) == 0;
        case IRT_ARRAY: return a->array_len == b->array_len && ir_same_type(a->elem, b->elem, depth + 1);
        case IRT_PTR: case IRT_SLICE: case IRT_VECTOR: return ir_same_type(a->elem, b->elem, depth + 1);
        default: return false;
    }
}
// Does storage of type `t` hold a `u` (itself, or by value in a field, element or payload)?
static bool ir_type_holds(const IrType *t, const IrType *u, int depth) {
    if (!t || !u || depth > 16) return false;
    if (ir_same_type(t, u, 0)) return true;
    if (t->kind == IRT_ARRAY || t->kind == IRT_VECTOR) return ir_type_holds(t->elem, u, depth + 1);
    if (t->kind == IRT_STRUCT)
        for (int k = 0; k < t->n_fields; k++) if (ir_type_holds(t->fields[k], u, depth + 1)) return true;
    if (t->kind == IRT_SUM)
        for (int k = 0; k < t->n_fields; k++) if (ir_type_holds(t->fields[k], u, depth + 1)) return true;
    return false;
}
static bool ir_is_borrow_ptr(const IrType *t) { return t && t->kind == IRT_PTR && t->borrowed && !t->is_raw; }
// Could a raw pointer reachable from a value of type `t` alias storage of type `mine`?
static bool ir_raw_may_alias(const IrType *t, const IrType *mine, int depth) {
    if (!t || depth > 16) return false;
    switch (t->kind) {
        case IRT_PTR: {
            // A borrow is the checker's business, but what it points AT may hold raw pointers:
            // a struct parameter travels as a borrowed address, and `h.p` is still raw.
            if (ir_is_borrow_ptr(t)) return ir_raw_may_alias(t->elem, mine, depth + 1);
            const IrType *r = t->elem;
            if (!r || (r->kind == IRT_INT && r->bits <= 8)) return true;   // bytes alias anything
            return ir_type_holds(mine, r, 0) || ir_type_holds(r, mine, 0);
        }
        case IRT_ARRAY: return ir_raw_may_alias(t->elem, mine, depth + 1);
        case IRT_STRUCT: case IRT_SUM:
            for (int k = 0; k < t->n_fields; k++)
                if (ir_raw_may_alias(t->fields[k], mine, depth + 1)) return true;
            return false;
        default: return false;
    }
}
static bool ir_param_c_restrict_alone(IrValue *pv);
static bool ir_param_c_restrict(IrFunc *f, IrValue *pv) {
    if (!ir_param_c_restrict_alone(pv)) return false;
    IrType *mine = pv->type->elem;                       // the storage the qualifier speaks for
    for (IrParam *q = f ? f->params : NULL; q; q = q->next)
        if (q->value && q->value != pv && ir_raw_may_alias(q->value->type, mine, 0)) return false;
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
// Emitted as ONE `nonnull` with no argument list, which in gcc means "every pointer parameter
// of this function". That is only correct when EVERY pointer parameter is a borrow, so the
// predicate below requires exactly that and says nothing otherwise — the alternative
// (`nonnull(1,3)`, listing positions) is more precise and needs the emitter to agree with the
// analysis about C parameter numbering, which is where a slice that becomes two parameters
// would quietly desynchronise them.
static bool ir_func_c_nonnull(IrFunc *f) {
    if (!f || f->is_extern || f->is_variadic) return false;
    bool any = false;
    for (IrParam *p=f->params; p; p=p->next) {
        IrType *t = p->value ? p->value->type : NULL;
        if (!t) return false;
        bool is_ref = (t->kind==IRT_PTR || t->kind==IRT_SLICE || t->kind==IRT_ARRAY);
        if (!is_ref) continue;                       // a scalar parameter is not our business
        if (t->kind==IRT_PTR && !(t->borrowed && !t->is_raw)) return false;   // a raw pointer
        any = true;
    }
    return any;
}

// The return is a reference into the caller's storage — so it is a borrow, so it is not null.
// `ir_ret_is_borrow` is the one reader of that fact (it used to be a side flag on IrFunc), and
// this is its second client, which is the point of having moved it onto the type.
static bool ir_func_c_returns_nonnull(IrFunc *f) {
    return f && !f->is_extern && ir_ret_is_borrow(f);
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
    int n = 0, cpos = 1, k = 0;
    IrWriteFootprint w = mod ? ir_param_writes(f, mod) : (IrWriteFootprint)~0ull;
    for (IrParam *p=f->params; p; p=p->next, k++) {
        IrType *t = p->value ? p->value->type : NULL;
        if (t && t->kind == IRT_SLICE) {
            // not a SENTINEL slice (PE.16): its pointer also reaches the 0 at index len, which an
            // access size of len would make an overread to gcc and to UBSan's object-size check
            if (n < max && !t->sentinel) {
                out[n].len_pos = cpos;          // the length comes first — see the emitter
                out[n].ptr_pos = cpos + 1;
                out[n].read_only = (k < 64) && !((w >> k) & 1ull);
                n++;
            }
            cpos += 2;
        } else {
            cpos += 1;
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
