// src/analysis/linearity.h — Phase 3.2: linearity / ownership as an IR CFG pass.
//
// Tracks move semantics on the sovereign IR: `mov x` (an IR_CONSUME on x's slot) makes the
// source MOVED-FROM; any later reference to it before it is re-initialized is a use-after-
// move. This is the memory-safety core of linearity — using a moved-from owner is exactly a
// potential use-after-free.
//
//   E001  use of a slot after it was moved
//   E002  a slot moved twice (double consume)
//
// Method: a forward MAY analysis over the CFG (a slot is "maybe moved" at a point if it is
// moved on SOME path reaching it — the sound direction for flagging a use). A STORE to the
// slot re-initializes it (moved → live). Fixpoint over the blocks, then a reporting sweep.
//
// Sovereign: reads only ir.h. No AST. (Leak/consistency checks E003/E016 and linear-type
// tracking are follow-ups; this cut is the use-after-move / double-move core.)
#ifndef LAIN_LINEARITY_H
#define LAIN_LINEARITY_H

#include "../ir/ir.h"
#include "../ir/place.h"
#include <stdlib.h>
#include <string.h>

#define LIN_WHOLE_BIT 63u

#define LIN_MAX_LEAVES 63
#define LIN_MAX_PATH   64   // 8; above LAIN_TYPE_NEST_MAX (ir/nesting.h), so only width can overflow

typedef struct { int8_t n; int16_t step[LIN_MAX_PATH]; } LinPath;


typedef struct { int slot; isize line, col; int code; isize exit; } LinFinding;  // 1=E001, 2=E002, 3=E003 leak, 20=E020 move out of a borrow

typedef struct {
    IrFunc     *f;
    int         nvar, nb;
    uint64_t  **in;         // in[block][slot] = consumption mask (bit63 whole, bits0..62 fields)
    bool       *linsl;      // linsl[slot] = the slot holds a LEAK-relevant resource (owned ptr/slice)
    bool       *movesl;     // movesl[slot] = the slot holds a LINEAR value (move-tracked)
    IrInstr   **def;        // def[value] = the instruction defining it
    bool       *sum_taken;  // sum_taken[value] = a payload is projected out of this sum somewhere
    IrType    **slot_ty;    // element type per tracked slot (for the "all linear fields" rule)
    LinPath   **slot_leaf;  // slot -> its obligation leaves (the location tree, A.2)
    int        *slot_nleaf; // how many; -1 = the type needs more than can be represented
    bool       *ro_view;    // ro_view[alloca] = a VIEW (IrValue.view) of a lent payload, only read from: lin_find_views
    bool       *load_clean; // load_clean[value] = its LOAD read a place nothing had consumed
                            // yet; a CAST carries its operand's, or a tracked value's own state
    // HOLD: leaves that currently HOLD a resource on some path — set by a store, cleared by a
    // consume or an escape, union at joins. It is not derivable from the consumption state:
    // "consumed on some path" and "initialised on some path" may be different paths.
    uint64_t   *hold;       // the running mask while a block is replayed (NULL: not tracked)
    uint64_t  **hold_in;    // per-block entry masks, a MAY fixpoint of their own
    bool       *lent;       // lent[param] = a place lent `var` whose type owns something (lin_lend)
    LinFinding *finds; int nfinds, cap;
} Lin;

// Does a value of this type carry a RELEASE OBLIGATION — i.e. does it (transitively) own a
// resource that someone must hand back? This is the leak question, and it is NOT the same as
// linearity. `Counter{ value i32 }` bound by `mov` is linear (exactly one owner) but owns
// nothing releasable: dropping it leaks no memory, so reporting E003 on it is an
// over-rejection. `Res{ mov h *u8 }` does own one.
//
// Language-neutral: this is "has a non-trivial destructor" (C++) / "impl Drop" (Rust). The
// IR's job is the FACT — an owned value dies unconsumed here. Whether that is an ERROR or a
// site for an implicit drop is the front end's policy, and front ends differ: Rust and C++
// insert the drop, a strict linear discipline rejects. We report only where a resource would
// actually be lost, which is the intersection every front end agrees is a bug.
// ★ PAST THE CAP, THE SAFE ANSWER. A cap's answer past it is the conservative one for its
// own question; an accepted program never reaches a type cap, since types nest at most
// LAIN_TYPE_NEST_MAX levels by value (E100), a quarter of it.
static bool lin_has_release_obligation(const IrType *t, int depth);
// A FIELD written `mov` is owed whatever its type (mf1): `type Lock { mov held State }`, State an enum, was dropped
// without a word, and so was a `mov` field of a plain struct, a sum or an array. The flag is the field's own: the
// lowering copies the type for a `mov` use (ir_lower_type, I.93), so it charges no other value of that type.
static bool lin_field_owed(const IrType *t, int depth) { return t && (t->linear || lin_has_release_obligation(t, depth)); }
static bool lin_has_release_obligation(const IrType *t, int depth) {
    if (!t) return false;
    if (depth > 64) return true;                             // it was `false` past 8 (hole 23)
    if ((t->kind==IRT_PTR || t->kind==IRT_SLICE) && t->linear) return true;
    // ★ A `mov` SCALAR IS A RESOURCE WHATEVER ITS TYPE (I.82, I.92). The rule above charged only
    // pointers and slices, on the premise that an integer is not a resource; but a POSIX file
    // descriptor is an int, and `type H { mov handle i32 }` is the corpus's own spelling. Consuming
    // such a value on one path only was E016, consuming it twice E002, using it after its consume
    // E001, while never consuming it at all was accepted: linear in two directions of three. A
    // linear scalar carries the obligation wherever it sits, a declared `mov` field (I.82) or a
    // `mov` binding or parameter (I.92). A plain struct bound by `mov` (`mov c Counter`, no `mov`
    // field) is not charged here: its type's linear flag is shared with every value of that type
    // in the function (I.93), so charging it would charge them all.
    if (t->linear && (t->kind==IRT_INT || t->kind==IRT_BOOL)) return true;
    if (t->kind==IRT_STRUCT) {
        // An OPAQUE linear struct — no visible fields, because a cross-module type lowers
        // without them — must be assumed to own a resource. Concluding "owns nothing" about a
        // type we cannot SEE is a fail-OPEN, and it silently exempted every std handle:
        // `std/fs.ln`'s `File { mov handle *FILE }` reaches this pass with n_fields == 0, so
        // an unclosed file was not a leak. For a leak check the safe direction is to report.
        if (t->n_fields <= 0 || !t->fields) return t->linear;
        for (int i=0;i<t->n_fields;i++)
            if (lin_field_owed(t->fields[i], depth+1)) return true;
    }
    if (t->kind==IRT_ARRAY) return lin_has_release_obligation(t->elem, depth+1);
    // A sum owns a resource if ANY variant's payload does — `Box{ Full{ptr mov *u8}, Empty }`
    // must be released on the Full arm. Which arm is taken is a runtime fact; the TYPE-level
    // answer is "may own", and the per-path refinement happens where the payload is projected.
    if (t->kind==IRT_SUM) {
        if (t->n_fields <= 0 || !t->fields) return t->linear;
        for (int i=0;i<t->n_fields;i++)
            if (lin_has_release_obligation(t->fields[i], depth+1)) return true;
    }
    return false;
}

static void lin_add(Lin *L, int slot, isize line, isize col, int code) {
    if (L->nfinds==L->cap){ L->cap = L->cap?L->cap*2:8; L->finds=realloc(L->finds,L->cap*sizeof*L->finds); }
    L->finds[L->nfinds++] = (LinFinding){slot,line,col,code,0};
}

// Is a slot's obligation discharged under mask `m`? Either the whole value was consumed, or
// every LINEAR field of it was — `consume(r mov Resource) { return mov r.handle }` discharges
// the struct by consuming its only linear field, which the corpus requires to be accepted.
static bool lin_discharged(const Lin *L, int slot, uint64_t m) {
    if ((m >> LIN_WHOLE_BIT) & 1u) return true;     // an escape marks the whole place gone
    if (slot < 0 || slot >= L->nvar) return false;
    int n = L->slot_nleaf[slot];
    if (n <= 0) return false;                        // unrepresentable, or nothing to discharge
    // ★ ONE RULE. Every obligation leaf of this place has been consumed. The old code had two
    // special cases — "all linear FIELDS of a struct" and, later, "all ELEMENTS of an array" —
    // and neither could express `a[0].h1`, which is a leaf of both kinds at once.
    uint64_t need = (n >= 63) ? ~(1ull<<LIN_WHOLE_BIT) : ((1ull<<n) - 1u);
    return (m & need) == need;
}

// ══ THE LOCATION TREE (plan A.2) ═════════════════════════════════════════════════════════
//
// A place is a root plus a path of steps — `a[0].h1` is "slot a, element 0, field 1". The
// flat mask could name ONE step: bit 63 for the whole value, bits 0..62 for a depth-1 field
// OR a depth-1 element, never both and never deeper. Everything that went wrong with arrays
// came from that: `a[0].h1` had to either claim the whole element (fail-OPEN — a sibling
// obligation lost in silence) or resolve to nothing (fail-closed, and the shape unusable).
//
// ★ THE REPRESENTATION. Rather than carry path SETS through the dataflow — which would mean
// replacing union/intersection over uint64_t with something the fixpoint cannot do cheaply —
// enumerate each type's OBLIGATION LEAVES once and give each leaf a bit. A leaf is a place
// that owns a resource and has no owning parts of its own:
//
//     type R { mov h1 H, mov h2 H }   R[2]  ->  a[0].h1  a[0].h2  a[1].h1  a[1].h2
//                                                 bit 0    bit 1    bit 2    bit 3
//
// Then every operation is a MASK over leaves, and the existing machinery is untouched:
//
//     mov a[0].h1   sets one bit          consume covers the leaves UNDER the named place
//     mov a[0]      sets bits 0 and 1
//     mov a         sets all four
//     discharged    all leaf bits set     — the "all linear fields" rule falls out, and so
//                                           does the array rule, instead of being two cases
//     moved twice   a bit already set     — precise at any depth
//     use-after-move  any leaf under the place being read is set
//
// Depth and width are bounded (64 and 63) and EXCEEDING EITHER FAILS CLOSED, the same way the
// old field bound did: an obligation with no bit is one nobody is tracking, and for a
// memory-safety property that must refuse, not shrug. Depth is above the language's type-nesting
// limit (ir/nesting.h), so only width is reached, and the refusal says it is a limit (E100):
// it was E003, "not consumed", on a `Box[70]` whose every element was released.

// Enumerate the obligation leaves of `t`, appending each one's path. Returns false if the
// type needs more leaves or more depth than can be represented.
static bool lin_leaves(const IrType *t, LinPath *cur, LinPath *out, int *n) {
    if (!t) return true;
    if (cur->n > LIN_MAX_PATH) return false;
    // A sum's payload is projected by IR_SUM_PAYLOAD, which owns its own slot from that point
    // on; the sum itself is one obligation until then. An OPAQUE struct (no visible fields,
    // a cross-module type) is one obligation for the reason lin_has_release_obligation gives:
    // concluding "owns nothing" about a type we cannot see is a fail-open.
    bool opaque_agg = (t->kind==IRT_STRUCT || t->kind==IRT_SUM) && (t->n_fields <= 0 || !t->fields);
    // A linear SCALAR (`mov handle i32`, I.82) is a leaf like a pointer: the obligation rule charges
    // it, so the leaf table must name it, or a struct of two such fields has no leaves and every
    // field move falls back to the whole-value bit (`mov t.a; mov t.b` read as one value moved twice).
    bool lin_scalar = (t->kind==IRT_INT || t->kind==IRT_BOOL) && t->linear;
    if (((t->kind==IRT_PTR || t->kind==IRT_SLICE) && t->linear) || lin_scalar || t->kind==IRT_SUM || opaque_agg) {
        if (!lin_has_release_obligation(t, 0)) return true;
        if (*n >= LIN_MAX_LEAVES) return false;
        out[(*n)++] = *cur;
        return true;
    }
    if (t->kind == IRT_STRUCT) {
        for (int i=0;i<t->n_fields;i++) {
            if (!t->fields[i] || !lin_field_owed(t->fields[i],0)) continue;
            if (cur->n >= LIN_MAX_PATH) return false;
            LinPath sub = *cur; sub.step[sub.n++] = (int16_t)i;
            if (!lin_has_release_obligation(t->fields[i],0)) {         // owed by its `mov` alone: one leaf, the whole field
                if (*n >= LIN_MAX_LEAVES) return false;
                out[(*n)++] = sub;
                continue;
            }
            if (!lin_leaves(t->fields[i], &sub, out, n)) return false;
        }
        return true;
    }
    if (t->kind == IRT_ARRAY) {
        if (!t->elem || !lin_has_release_obligation(t->elem,0)) return true;
        if (t->array_len <= 0 || t->array_len > LIN_MAX_LEAVES) return false;
        for (int64_t k=0;k<t->array_len;k++) {
            if (cur->n >= LIN_MAX_PATH) return false;
            LinPath sub = *cur; sub.step[sub.n++] = (int16_t)k;
            if (!lin_leaves(t->elem, &sub, out, n)) return false;
        }
        return true;
    }
    return true;
}

// The mask of every leaf lying UNDER the path `pre` (a prefix match). An empty prefix is the
// whole value, so `mov a` and "all leaves" are the same statement rather than a special case.
static uint64_t lin_mask_under(const LinPath *leaves, int nleaf, const int16_t *pre, int npre) {
    uint64_t m = 0;
    for (int i=0;i<nleaf;i++) {
        if (leaves[i].n < npre) continue;
        bool pfx = true;
        for (int k=0;k<npre && pfx;k++) if (leaves[i].step[k] != pre[k]) pfx = false;
        if (pfx) m |= (1ull<<i);
    }
    return m;
}

// The place a consume/store names, as (slot, bit). bit = LIN_WHOLE_BIT for the whole value,
// or the field index for a depth-1 field. Returns -1 for anything it cannot resolve.
// Build (once) the leaf table for a slot. A type that cannot be enumerated — too wide, too
// deep — records -1, and lin_place_of then refuses to name any place in it. An obligation
// with no bit is one nobody is tracking, and for a memory-safety property that must refuse.
static void lin_build_leaves(Lin *L, int slot, IrType *t) {
    if (slot < 0 || slot >= L->nvar || L->slot_leaf[slot] || L->slot_nleaf[slot]) return;
    if (!t) return;
    LinPath tmp[LIN_MAX_LEAVES]; LinPath cur; cur.n = 0;
    int n = 0;
    if (!lin_leaves(t, &cur, tmp, &n)) { L->slot_nleaf[slot] = -1; return; }
    if (n <= 0) { L->slot_nleaf[slot] = 0; return; }
    L->slot_leaf[slot] = malloc((size_t)n * sizeof(LinPath));
    if (!L->slot_leaf[slot]) { L->slot_nleaf[slot] = -1; return; }
    memcpy(L->slot_leaf[slot], tmp, (size_t)n * sizeof(LinPath));
    L->slot_nleaf[slot] = n;
}

// Resolve the place an address names to (slot, MASK OF LEAVES it covers). The mask is what
// makes depth work: `a[0]` covers every leaf under element 0, `a[0].h1` covers exactly one,
// `a` covers them all — one rule instead of three special cases.
//
// Returns -1 when the place cannot be named, which leaves the whole obligation outstanding.
// That is the fail-closed direction, and it is what a DEREF base, a variable index, or a type
// too wide or too deep to enumerate all get.
static int lin_place_of(Lin *L, IrValue *addr, uint64_t *mask) {
    IrPlace p = ir_place_of(L->def, L->nvar, addr);
    if (!p.valid || p.base_kind==IRPB_DEREF || p.truncated) return -1;
    int slot = p.base_id;
    if (slot < 0 || slot >= L->nvar) return -1;
    if (L->slot_nleaf[slot] <= 0) {
        // -1 means the type could not be enumerated, and that must not silently become
        // "whole": it is the fail-closed case.
        if (L->slot_nleaf[slot] < 0) return -1;
        // ★ ZERO LEAVES IS NOT "NOTHING TO TRACK". `type Resource { id i32 }` bound by `mov`
        // is LINEAR — exactly one owner, so moving it twice is an error — while owning nothing
        // releasable, so dropping it leaks nothing. Move-tracking and leak-tracking are
        // different questions, and the leaf table only answers the second.
        //
        // Returning an empty mask here made the consume record nothing, and
        // `defer drop(mov r); drop(mov r)` was ACCEPTED. The whole-value bit is the unit for
        // a value whose obligation cannot be subdivided, which is exactly this case.
        *mask = (1ull<<LIN_WHOLE_BIT);
        return slot;
    }
    // Walk the projection into a path of steps. A FIELD step is its index; an INDEX step is
    // its constant value. Anything else — a variable index, a deref partway down — stops the
    // walk and the place is unnameable.
    int16_t pre[LIN_MAX_PATH]; int npre = 0;
    for (int i=0;i<p.nproj;i++) {
        if (npre >= LIN_MAX_PATH) return -1;
        if (p.proj[i].kind == IRPJ_FIELD) {
            if (p.proj[i].field < 0) return -1;
            pre[npre++] = (int16_t)p.proj[i].field;
        } else if (p.proj[i].kind == IRPJ_INDEX && p.proj[i].index) {
            IrValue *iv = p.proj[i].index;
            IrInstr *d = (iv->id >= 0 && iv->id < L->nvar) ? L->def[iv->id] : NULL;
            if (!d || d->op != IR_CONST) return -1;          // a variable index names no leaf
            int64_t k = d->aux.imm;
            if (k < 0 || k > INT16_MAX) return -1;
            pre[npre++] = (int16_t)k;
        } else {
            return -1;                                        // IRPJ_DEREF, or an untracked index
        }
    }
    uint64_t m = lin_mask_under(L->slot_leaf[slot], L->slot_nleaf[slot], pre, npre);
    // A path that covers NO leaf is a place with no obligation under it — reading `r.id` next
    // to a linear `r.h`. That is not unresolvable, it is empty, and treating the two the same
    // made a non-owning field look untrackable.
    *mask = m;
    return slot;
}

// The module, for resolving a call's callee. Set by the caller (as borrow.h does for its
// write-footprint query); NULL simply makes the call rule fall back to the conservative side.
static IrFunc *lin_mod = NULL;
static IrFunc *lin_find_func(const IrName *n) {
    if (!n || !lin_mod) return NULL;
    // By CONTENT: ir_intern allocates a fresh IrName per call despite its name, so comparing
    // pointers silently never matches — and "callee not found" is the permissive branch here.
    for (IrFunc *g=lin_mod; g; g=g->next)
        if (g->name && g->name->length==n->length && memcmp(g->name->name,n->name,(size_t)n->length)==0)
            return g;
    return NULL;
}

// ── ESCAPE = MOVE ─────────────────────────────────────────────────────────────
// Consuming a place is not only `mov`. An owned value READ OUT of its slot and then handed
// somewhere the function can no longer reach it has transferred ownership just as surely,
// and the pass must see that or it reports a leak on correct code. Three escapes:
//
//   return v            ownership goes to the caller          (`return File(raw)`)
//   Struct{ .., v, .. } ownership goes into the aggregate     (`File(raw)`)
//   f(.., v, ..)        ownership goes to the callee, iff that parameter is OWNED
//
// The last one needs the callee, because passing a linear value to a BORROWING parameter is
// not a move — `write_file(f, s)` must leave `f` live. That distinction is the whole reason
// this cannot be a syntactic rule over "appears as an operand".
//
// Reads that do NOT escape (`raw == 0`, `p.x`, arithmetic) are not moves, matching every
// affine system: comparing a value borrows it.
//
// `lin_root_slot` walks back from a value to the slot it was loaded out of. Casts are
// ownership-TRANSPARENT — `libc_free(mov ptr as *void)` loads the owned pointer, casts it,
// and frees the cast; without following the cast the source slot looks unconsumed.
// it stopped after 8 casts and answered "no slot", so a resource escaping behind 9 casts was
// never consumed and could escape twice. A def chain is acyclic: follow every cast.
static int lin_root_slot(Lin *L, IrValue *v, int depth) {
    (void)depth;
    for (int guard = 0; v && v->id>=0 && v->id<L->nvar && L->def[v->id] && L->def[v->id]->op==IR_CAST &&
                        L->def[v->id]->n_operands>=1 && !L->movesl[v->id] && guard <= L->nvar; guard++)
        v = L->def[v->id]->operands[0];
    if (!v || v->id<0 || v->id>=L->nvar) return -1;
    if (L->movesl[v->id]) return v->id;   // the value IS the resource (sum payload, home-less param)
    IrInstr *d = L->def[v->id];
    if (!d) return -1;
    if (d->op==IR_LOAD && d->n_operands>=1 && d->operands[0]) {
        int b = d->operands[0]->id;
        if (b>=0 && b<L->nvar && L->movesl[b]) return b;
    }
    return -1;
}

// Consume the slot `v` was loaded out of, if it is still live. Guarded on !already-consumed
// for the same reason move-on-assign is: `mov p` lowers to load;consume;<escape>, so the slot
// is already marked and re-flagging it would be a spurious E002.
// ⚠ AN ESCAPE MARKS EVERY LEAF, NOT JUST THE WHOLE-VALUE BIT. Once consumes became masks
// over leaves, setting only bit 63 here put the two in different bit spaces: a later
// `release(mov r)` tested `st & leafmask` and found nothing, so a double free through an
// escape was ACCEPTED. Three corpus tests caught it immediately — defer_double_consume,
// defer_double_defer and linear_copy_double_free — which is what they are for.
// ★ E020: IS THIS ADDRESS REACHED THROUGH A BORROW? A place under a pointer this function does
// not OWN — a `var` or shared by-address parameter, a reference binding, a returned borrow — is
// lent, not given: moving out of it leaves the owner holding a resource that is already gone.
// `func steal(x var Res) { rfree(mov x) }` (and the same with `x Res`) was ACCEPTED, and the
// caller's own `rfree(mov x)` then double-freed — a hole in the ownership model itself, older
// than any of the reference work. Lowering marks every such pointer type `borrowed`; walking the
// projections back to it answers the question for a field or element of the borrowed place too.
//
// ★ ONE BORROW GIVES MORE: A PLACE LENT `var` MUST BE WHOLE WHEN IT IS GIVEN BACK, and may be open in
// between. A leaf of it is moved out and refilled as a local's is (`rel(mov q.p)`, then `q.p = mov n`):
// the caller lent it exclusively, and sees it again only at a return, where lin_not_put_back asks that
// nothing is out. Only a leaf the leaf table names (lin_place_of): not through a pointer loaded from
// memory, a reference binding, or a variable index. Those stay borrows.
static bool lin_is_lent(Lin *L, IrValue *addr) {
    IrValue *a = addr;
    for (int g = 0; a && g < 32; g++) {
        IrInstr *d = (a->id >= 0 && a->id < L->nvar) ? L->def[a->id] : NULL;
        if (!d || (d->op != IR_FIELD_PTR && d->op != IR_ELEM_PTR) || d->n_operands < 1) break;
        a = d->operands[0];
    }
    uint64_t m;
    return a && a->id >= 0 && a->id < L->nvar && L->lent[a->id] && lin_place_of(L, addr, &m) == a->id;
}
static void lin_lend(Lin *L, IrValue *v) {
    IrType *t = v ? v->type : NULL;
    if (!t || v->owns || t->kind != IRT_PTR || !t->borrowed || !t->ptr_mut || t->is_raw || !t->elem) return;
    if (t->elem->kind == IRT_ARRAY || !lin_has_release_obligation(t->elem, 0)) return;
    lin_build_leaves(L, v->id, t->elem);
    if (L->slot_nleaf[v->id] <= 0) return;                    // too many to name: a borrow, as before
    L->slot_ty[v->id] = t->elem;
    L->movesl[v->id] = L->lent[v->id] = true;
}
// ★ AN ARRAY OR SLICE PARAMETER THAT DOES NOT OWN IS LENT, though no pointer says so. Lowering
// passes it as itself ("it already shares its data"), so no `borrowed` pointer type marks it, and
// the walk below ended at the parameter with "not a borrow": `rel(mov a[0])` in
// `f(var a Box[2])`, and the caller's own `rel(mov a[0])` after it, freed one block twice (-O0: a
// glibc double-free abort), and so did a shared `f(a Box[2])`, `return mov a[1]` and `mov a[i]`
// (a hole found porting SPARK's ownership tests, 2026-12-21). The parameter's `owns` is the fact.
static bool lin_lent_seq_param(Lin *L, IrValue *v) {
    if (!v || v->owns || !v->type || (v->type->kind != IRT_ARRAY && v->type->kind != IRT_SLICE))
        return false;
    if (v->id >= 0 && v->id < L->nvar && L->def[v->id]) return false;
    for (IrParam *q = L->f ? L->f->params : NULL; q; q = q->next) if (q->value == v) return true;
    return false;
}
static bool lin_through_borrow(Lin *L, IrValue *addr) {
    if (lin_is_lent(L, addr)) return false;
    for (int g = 0; addr && g < 32; g++) {
        IrType *t = addr->type;
        if (t && t->kind == IRT_PTR && t->borrowed) return true;
        if (lin_lent_seq_param(L, addr)) return true;
        IrInstr *d = (addr->id >= 0 && addr->id < L->nvar) ? L->def[addr->id] : NULL;
        if (!d) return false;
        // a slice's data and a subslice name the same elements as the slice
        if ((d->op == IR_FIELD_PTR || d->op == IR_ELEM_PTR || d->op == IR_CAST ||
             d->op == IR_SLICE_DATA || d->op == IR_SUBSLICE) && d->n_operands >= 1) {
            addr = d->operands[0]; continue;
        }
        return false;
    }
    return false;
}
// ★ WHAT A `case` TAKES APART IS OWNED OR LENT BY ITS SCRUTINEE'S ROOT, never by the instruction
// that made the scrutinee (holes 13 and 16, one bug from two sides). The payload was an obligation
// only when the scrutinee value itself OWNED, which only a `mov` parameter used directly does: a
// local is read by a load, and a load owns nothing. So `var o = OptP.Some(libc_malloc(16))` then
// `case o { Some(p): noop() }` leaked, and `Some(p): free2(mov p, mov p)` freed one block twice,
// accepted in safe code; and so for `case mk_opt()`, `case a[0]`, `case mov o`, a local moved from
// a parameter, and `Option(Res)` (Austral's 010-forget-case and 011-consume-twice-case, 2026-12-21).
// LENT: a parameter that does not own, a load through a borrow or through any pointer loaded from
// memory, a load from a borrowed binding's slot. OWNED: everything else, which this function made
// or was given: a call's result, a constructor, an owning parameter, a load from an owning slot
// (a local, an owning parameter's home, an element or field of one). One rule decides both that
// an owned scrutinee's payload must be released (lin_analyze) and that a lent one's may not be
// moved (E020, lin_escape).
static bool lin_place_lent(Lin *L, IrValue *addr) {
    if (lin_through_borrow(L, addr)) return true;
    for (int g = 0; addr && g < 32; g++) {
        if (addr->id < 0 || addr->id >= L->nvar) return false;
        IrInstr *d = L->def[addr->id];
        if (!d) {                                   // a parameter: an array or a slice by value
            if (addr->owns) return false;
            for (IrParam *q = L->f ? L->f->params : NULL; q; q = q->next) if (q->value == addr) return true;
            return false;
        }
        if (d->op == IR_ALLOCA) return !addr->owns || L->ro_view[addr->id];   // a borrowed binding's home, a lent payload's copy
        if ((d->op == IR_FIELD_PTR || d->op == IR_ELEM_PTR || d->op == IR_CAST || d->op == IR_SLICE_DATA ||
             d->op == IR_SUBSLICE || d->op == IR_MAKE_SLICE) && d->n_operands >= 1) { addr = d->operands[0]; continue; }
        if (d->op == IR_LOAD && d->n_operands >= 1) {
            // an array or a slice read out of a binding is that binding's; a pointer read out of
            // memory is a reference (or a raw pointer): what it reaches is not this function's
            IrType *lt = addr->type;
            if (lt && (lt->kind == IRT_ARRAY || lt->kind == IRT_SLICE)) { addr = d->operands[0]; continue; }
            return true;
        }
        return true;                                // a pointer a call returned, or any other
    }
    return false;
}
static bool lin_value_lent(Lin *L, IrValue *v) {
    for (int g = 0; v && g < 32; g++) {
        if (v->id < 0 || v->id >= L->nvar) return false;
        IrInstr *d = L->def[v->id];
        if (!d) {
            if (v->owns) return false;
            for (IrParam *q = L->f ? L->f->params : NULL; q; q = q->next) if (q->value == v) return true;
            return false;
        }
        if (d->op == IR_LOAD && d->lent) return true;   // the scrutinee of `case &x`
        if (d->op == IR_LOAD && d->n_operands >= 1) return lin_place_lent(L, d->operands[0]);
        if ((d->op == IR_SUM_PAYLOAD || d->op == IR_CAST) && d->n_operands >= 1) { v = d->operands[0]; continue; }
        return false;                               // made here: a call's result, a constructor
    }
    return false;
}

static bool lin_value_is_linear(const IrValue *v);
// Is argument k of this call a SHARED reference parameter of a function with a body, which only reads through it (E009)?
static bool lin_call_param_shared(const IrInstr *ins, int k) {
    IrFunc *g = lin_find_func(ins->aux.callee);
    if (!g || g->is_extern) return false;
    IrParam *p = g->params;
    for (int q = 0; p && q < k; q++) p = p->next;
    const IrValue *pv = p ? p->value : NULL;
    return pv && !pv->owns && pv->type && pv->type->kind == IRT_PTR && !pv->type->ptr_mut;
}
// ★ READING A LENT PAYLOAD DOES NOT MOVE IT. `case &u { Value(r): show(r.v) }` gives r an address by storing it into a
// temporary, and that store took r out of u: E020. A slot the lowering marks VIEW holds a copy that is read and dropped where
// its one store is of a LENT value and every other use projects it, loads from it, or lends it as shared. The store then moves
// nothing and the slot owes nothing, and what is loaded from it is as lent as the payload: `free(mov q)` after `q = r.h` is E020.
// Any other use keeps it an owning temporary, as before.
static void lin_find_views(Lin *L, IrFunc *f) {
    int *root = malloc((size_t)L->nvar * sizeof *root), *nst = calloc((size_t)L->nvar, sizeof *nst); bool any = false;
    IrValue **from = calloc((size_t)L->nvar, sizeof *from); bool *bad = calloc((size_t)L->nvar, sizeof *bad);
    if (!root || !nst || !from || !bad) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
#define LIN_IN(v) ((v) && (v)->id >= 0 && (v)->id < L->nvar)
    for (int v = 0; v < L->nvar; v++) root[v] = -1;
    for (IrBlock *b = f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next) {
            if (!LIN_IN(i->result)) continue;
            L->def[i->result->id] = i;
            if (i->op == IR_ALLOCA && i->result->view) { root[i->result->id] = i->result->id; any = true; }
        }
    for (bool more = any; more; ) {                            // an address into the slot, at any depth
        more = false;
        for (IrBlock *b = f->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next)
                if ((i->op == IR_FIELD_PTR || i->op == IR_ELEM_PTR || i->op == IR_CAST) && i->n_operands >= 1 && LIN_IN(i->result) && LIN_IN(i->operands[0]) &&
                    root[i->operands[0]->id] >= 0 && root[i->result->id] < 0) { root[i->result->id] = root[i->operands[0]->id]; more = true; }
    }
    for (IrBlock *b = any ? f->blocks : NULL; b; b = b->next) {
        for (IrInstr *i = b->instrs; i; i = i->next)
            for (int k = 0; k < i->n_operands; k++) {
                IrValue *o = i->operands[k];
                if (!LIN_IN(o) || root[o->id] < 0) continue;
                int r = root[o->id];
                bool fill = i->op == IR_STORE && k == 0 && o->id == r;
                if (fill) { nst[r]++; from[r] = i->operands[1]; }
                if (!(fill || ((i->op == IR_FIELD_PTR || i->op == IR_ELEM_PTR || i->op == IR_CAST) && k == 0) ||
                      (i->op == IR_LOAD && k == 0) || i->op == IR_BORROW || i->op == IR_BORROW_END || (i->op == IR_CALL && lin_call_param_shared(i, k)))) bad[r] = true;
            }
        if (LIN_IN(b->term.cond) && root[b->term.cond->id] >= 0) bad[root[b->term.cond->id]] = true;
    }
    for (int v = 0; any && v < L->nvar; v++) L->ro_view[v] = root[v] == v && !bad[v] && nst[v] == 1 && lin_value_lent(L, from[v]);
#undef LIN_IN
    free(root); free(nst); free(from); free(bad);
}

// The field a sum_payload reads, as its variant declares it: the `mov` is the field's.
static const IrType *lin_payload_field(const IrInstr *x) {
    const IrType *s = x->operands[0] ? x->operands[0]->type : NULL; int v = x->aux.sum.variant, i = x->aux.sum.field;
    const IrType *vt = s && s->kind == IRT_SUM && s->fields && v >= 0 && v < s->n_fields ? s->fields[v] : NULL;
    return vt && vt->kind == IRT_STRUCT && vt->fields && i >= 0 && i < vt->n_fields ? vt->fields[i] : x->result->type;
}

// Is every use of the slice `mk` builds an argument of a direct call, for a parameter that does not
// own? (Uses are looked for in its own block, where the call that lends it sits.)
static bool lin_slice_only_lent(IrBlock *b, IrInstr *mk) {
    IrValue *s = mk ? mk->result : NULL;
    if (!s) return false;
    int uses = 0;
    if (b->term.cond == s) return false;
    for (IrInstr *i = mk->next; i; i = i->next) {
        for (int k = 0; k < i->n_operands; k++) {
            if (i->operands[k] != s) continue;
            if (i->op != IR_CALL || !i->aux.callee) return false;
            IrFunc *callee = lin_find_func(i->aux.callee);
            IrParam *p = callee ? callee->params : NULL;
            for (int j = 0; p && j < k; j++) p = p->next;
            if (!p || !p->value || p->value->owns) return false;
            uses++;
        }
    }
    return uses > 0;
}

// Is `v` the value of the `mov` lowering — a LOAD immediately followed by a CONSUME of the same
// place? Then the consume already accounted for this move and an escape of `v` must not count
// it again.
static bool lin_load_then_consume(Lin *L, IrValue *v) {
    IrInstr *d = (v && v->id>=0 && v->id<L->nvar) ? L->def[v->id] : NULL;
    if (!d || d->op!=IR_LOAD || d->n_operands<1 || !d->operands[0]) return false;
    // `mov a[0]` re-derives the place for its CONSUME (`const 0; elem_ptr a, 0; consume`), so
    // pure address arithmetic may sit between the load and the consume it feeds.
    IrInstr *c = d->next;
    while (c && (c->op==IR_CONST || c->op==IR_ELEM_PTR || c->op==IR_FIELD_PTR || c->op==IR_CAST))
        c = c->next;
    if (!c || c->op!=IR_CONSUME || c->n_operands<1 || !c->operands[0]) return false;
    if (c->operands[0] == d->operands[0]) return true;
    uint64_t lm = 0, cm = 0;
    int ls = lin_place_of(L, d->operands[0], &lm), cs = lin_place_of(L, c->operands[0], &cm);
    return ls >= 0 && ls == cs && lm == cm;
}

static bool lin_value_is_linear(const IrValue *v) {
    return v && v->type && (v->type->linear || lin_has_release_obligation(v->type, 0));
}
// ★ A RESOURCE THAT LANDS WHERE NOTHING OWNS IT IS RELEASED BY NOBODY. A store and a constructor MOVE what they are
// given, and the obligation moved into a place that has none: `x i32 = open()`, the same from a name (`x i32 = h`), into a
// field, an element, a payload or a union, and through a cast, `x = h as i64`. A pointer and a slice are refused by the
// front end, where the types are written; a number, a bool and an enum only here, where the inferred ones are known too.
// Inside `unsafe` a cast is read through, or lets go: `_ = mov x as T`; its other uses the front end refuses (mw_kept).
static const IrType *lin_given_to(const IrInstr *i, int k) {         // the type that receives operand k, or NULL
    const IrType *r = i->result ? i->result->type : NULL;
    if (i->op == IR_STORE) return k == 1 && i->operands[0] && i->operands[0]->type && i->operands[0]->type->kind == IRT_PTR ? i->operands[0]->type->elem : NULL;
    if (i->op == IR_SUM_NEW) r = r && r->kind == IRT_SUM && i->aux.sum.variant >= 0 && i->aux.sum.variant < r->n_fields ? r->fields[i->aux.sum.variant] : NULL;
    else if (i->op != IR_STRUCT_NEW) return NULL;
    return r && r->kind == IRT_STRUCT ? (k < r->n_fields ? r->fields[k] : NULL) : k == 0 ? r : NULL;
}
// Is the place at `a` its owner's: behind a borrow, or in a parameter this function does not own?
static bool lin_not_ours(Lin *L, IrValue *a) {
    if (lin_is_lent(L, a)) return false;
    if (lin_through_borrow(L, a)) return true;
    while (a && a->id >= 0 && a->id < L->nvar && L->def[a->id] && L->def[a->id]->n_operands &&
           (L->def[a->id]->op == IR_FIELD_PTR || L->def[a->id]->op == IR_ELEM_PTR)) a = L->def[a->id]->operands[0];
    return a && a->id >= 0 && a->id < L->nvar && !L->def[a->id] && !a->owns;
}
static void lin_check_dropped(Lin *L, const IrInstr *i) {
    for (int k = i->op == IR_STORE ? 1 : 0; k < i->n_operands; k++) {
        const IrType *to = lin_given_to(i, k);
        if (!to || to->linear || lin_has_release_obligation(to, 0)) continue;
        IrValue *v = i->operands[k]; bool cast = false;
        while (v && v->id >= 0 && v->id < L->nvar && L->def[v->id] && L->def[v->id]->op == IR_CAST && L->def[v->id]->n_operands) {
            v = L->def[v->id]->operands[0]; cast = true;
        }
        const IrType *t = v ? v->type : NULL;
        bool scalar = t && (t->kind == IRT_INT || t->kind == IRT_BOOL || t->kind == IRT_FLOAT || t->kind == IRT_SUM);
        const IrInstr *d = v && v->id >= 0 && v->id < L->nvar ? L->def[v->id] : NULL;
        if (d && d->op == IR_LOAD && lin_not_ours(L, d->operands[0])) continue;             // E020 says so
        if (scalar && t->linear && lin_has_release_obligation(t, 0) && !(cast && i->in_unsafe)) lin_add(L, v->id, i->line, i->col, 41);
    }
}

// ★ ONE VALUE HANDED OVER TWICE BY ONE INSTRUCTION. A payload binding and a parameter with no
// home slot are tracked as the value itself: `mov p` on one emits no CONSUME, so in
// `free2(mov p, mov p)` (or `Two(p, p)`) both operands are the same value, nothing marked it gone
// between them, and the second escape found the first's mark and was dropped as the `mov`
// lowering's own: hole 16's double free survived its fix in this shape. Is operand k the same
// tracked value as an earlier operand the instruction also hands over? (`owned_at(j)` says which
// operands it hands over: every operand of a constructor, a call's owning parameters.)
static bool lin_handed_twice(Lin *L, IrInstr *ins, int k, IrFunc *callee) {
    IrValue *a = ins->operands[k];
    if (!a || a->id < 0 || a->id >= L->nvar || !L->movesl[a->id] || (L->def[a->id] && L->def[a->id]->op == IR_LOAD))
        return false;
    IrParam *p = callee ? callee->params : NULL;
    for (int j = 0; j < k; j++, p = p ? p->next : NULL) {
        bool owned = ins->op != IR_CALL || (callee ? (p && p->value && p->value->owns) : true);
        if (owned && ins->operands[j] == a) return true;
    }
    return false;
}

// Was v loaded from the copy of a lent payload (ro_view), perhaps cast since?
static bool lin_from_view(Lin *L, IrValue *v) {
    bool loaded = false;
    for (int g = 0; v && g < 64 && v->id >= 0 && v->id < L->nvar && L->def[v->id]; g++) {
        IrInstr *d = L->def[v->id];
        if (d->op == IR_ALLOCA) return loaded && L->ro_view[v->id];
        if (d->n_operands < 1 || (d->op != IR_CAST && d->op != IR_FIELD_PTR && d->op != IR_ELEM_PTR && (d->op != IR_LOAD || loaded))) return false;
        loaded |= d->op == IR_LOAD; v = d->operands[0];
    }
    return false;
}
// `dup` asks for a report when the place turns out to be gone ALREADY: an escape into a new
// OWNER (a store, a constructor, an owned argument, a return). A destructure (`case b` escapes
// its scrutinee for the tag and again for the payload) is one move, and passes false.
static void lin_escape(Lin *L, IrValue *v, uint64_t *st, bool dup, bool report, isize line, isize col) {
    // ★ A MOVE OUT OF A LENT VALUE IS E020, whatever the route. Two routes no address walk sees:
    // the WHOLE of a parameter that travels by value and does not own (`relall(mov a)` in
    // `f(var a Box[2])`, `c = o` in `f(o Opt)`: an array, a slice or a sum), and a PAYLOAD bound
    // by a `case` on a lent sum (`case o { Full(p):
    // libc_free(mov p) }` in `f(var o Opt)`: the caller's `rel(mov o)` then freed p again, in
    // safe code). The payload of an OWNED scrutinee is a resource of its own (lin_analyze); a lent
    // one stays the owner's. `dup` is false only for the destructure itself, which moves nothing.
    if (dup && report && v && lin_value_is_linear(v)) {
        IrInstr *pd = (v->id >= 0 && v->id < L->nvar) ? L->def[v->id] : NULL;
        if ((!pd && lin_value_lent(L, v)) ||
            (pd && pd->op == IR_SUM_PAYLOAD && pd->n_operands >= 1 &&
             lin_value_lent(L, pd->operands[0])) || lin_from_view(L, v)) {
            lin_add(L, -1, line, col, 20);
            return;
        }
    }
    // A whole LINEAR value copied out of a borrowed place into a new owner is a move out of the
    // borrow (`var y = r`, `Two(x, ..)` with x a `var` parameter). The `mov` form reports at its
    // CONSUME, so its own load is skipped here.
    if (dup && report && v && v->id >= 0 && v->id < L->nvar) {
        IrInstr *d0 = L->def[v->id];
        if (d0 && d0->op == IR_LOAD && d0->n_operands >= 1 && lin_value_is_linear(v) &&
            lin_through_borrow(L, d0->operands[0]) && !lin_load_then_consume(L, v)) {
            lin_add(L, -1, line, col, 20);
            return;
        }
    }
    int sl = lin_root_slot(L, v, 0);
    if (sl>=0 && sl<L->nvar) {
        if (st[sl]) {
            // ★ THE SAME RESOURCE ESCAPING TWICE. `Two(x, x)` loads x twice BEFORE either
            // operand escapes, so neither load sees a consumed slot, and this guard — there for
            // the `mov` lowering, whose CONSUME has already marked the slot — silently dropped
            // the second escape. The program was accepted and double-freed under ASan (so did
            // `Two(x, mov x)`). The guard is right exactly when this value's own load fed the
            // consume, or when the load itself was already reported as a use after move.
            // ★ KEYED ON THE VALUE, NOT ON ITS BEING A LOAD. `Two8(mov p as *u8, mov p as *u8)` on
            // a `case` payload hands over two CASTS of the payload value: neither is a load, so
            // load_clean said nothing and the second escape was dropped as the `mov` lowering's
            // (accepted, a double free). A cast now carries whether what it converts was read
            // clean, and the `mov` test looks through it to the load.
            IrValue *v0 = v;
            for (int k = 0; k < 8 && v0 && v0->id>=0 && v0->id<L->nvar && L->def[v0->id] &&
                            L->def[v0->id]->op==IR_CAST && L->def[v0->id]->n_operands>=1; k++)
                v0 = L->def[v0->id]->operands[0];
            if (dup && report && L->load_clean && v && v->id>=0 && v->id<L->nvar &&
                L->load_clean[v->id] && !lin_load_then_consume(L, v0))
                lin_add(L, sl, line, col, 2);
            return;
        }
        int n = L->slot_nleaf[sl];
        uint64_t leaves = (n > 0) ? ((n >= 63) ? ~(1ull<<LIN_WHOLE_BIT) : ((1ull<<n) - 1u)) : 0;
        st[sl] = (1ull<<LIN_WHOLE_BIT) | leaves;
        if (L->hold) L->hold[sl] &= ~((1ull<<LIN_WHOLE_BIT) | leaves);
        return;
    }
    // ★ A WHOLE LINEAR VALUE LOADED OUT OF A FIELD MOVES THAT FIELD. `var z = t.a` copies the
    // linear `t.a` into z; nothing marked t.a gone, so `rfree(mov z)` and then `split(mov t)`
    // released the same resource twice (ASan double-free, accepted). The loaded place names its
    // leaves exactly, so the escape consumes those leaves — a later `mov t` is then a second
    // move of t.a, and a later `t.b` is still fine.
    IrInstr *d = (v && v->id>=0 && v->id<L->nvar) ? L->def[v->id] : NULL;
    if (!d || d->op!=IR_LOAD || d->n_operands<1 || !lin_value_is_linear(v)) return;
    uint64_t m = 0;
    sl = lin_place_of(L, d->operands[0], &m);
    if (sl<0 || sl>=L->nvar || !L->movesl[sl] || !m) return;
    if (st[sl] & m) {
        // Nothing reported this yet: a field load is not a use of the slot (the projection
        // rule), so a moved-out field copied out again surfaces only here.
        if (dup && report && !lin_load_then_consume(L, v))
            lin_add(L, sl, line, col, L->load_clean && L->load_clean[v->id] ? 2 : 1);
        return;
    }
    st[sl] |= m;
    if (L->hold) L->hold[sl] &= ~m;
}

// Apply one block's instructions to `st` (consumption masks) — the transfer function. When
// `report`, flag a use/double-move against the running state (used only in the final sweep).
static void lin_run_block(Lin *L, IrBlock *b, uint64_t *st, bool report) {
    IrInstr *prev = NULL;                 // for the `consume %p; call f(%p)` handover, below
    for (IrInstr *ins=b->instrs; ins; prev = ins, ins=ins->next) {
        IrValue *o0 = ins->n_operands>=1 ? ins->operands[0] : NULL;
        if (ins->op==IR_LOAD && ins->result && o0 && L->load_clean &&
            ins->result->id>=0 && ins->result->id<L->nvar) {
            uint64_t m = 0; int sl = -1;
            if (o0->id>=0 && o0->id<L->nvar && L->movesl[o0->id]) { sl = o0->id; m = ~0ull; }
            else sl = lin_place_of(L, o0, &m);
            L->load_clean[ins->result->id] = !(sl>=0 && sl<L->nvar && (st[sl] & m));
            // ★ READING A RESOURCE THAT WAS MOVED IS A USE AFTER MOVE, HOWEVER IT IS USED (li1).
            // `close_f(mov f)` then `fputs("x", f.h)`: the load of the moved leaf f.h was
            // reported only where its value escaped into a new owner (lin_escape), and a borrow
            // is not one, so a closed FILE* reached C from safe code. A load of a LINEAR value
            // from a place a consume has reached is reported here, unless the load is the one a
            // `mov` consumes (that consume reports the double move, E002). Two shapes are reported
            // already and are left to their rule: a load of the slot itself (the operand rule
            // below), and a field of a slot moved WHOLE (the projection rule), which since mw1
            // includes `close_f(mov f)` itself. What is left here is a field moved on its own:
            // `fclose(mov f.h)`, then `fputs("x", f.h)`.
            if (report && !L->load_clean[ins->result->id] && lin_value_is_linear(ins->result) &&
                !(o0->id >= 0 && o0->id < L->nvar && L->movesl[o0->id]) &&
                !((st[sl] >> LIN_WHOLE_BIT) & 1u) &&
                !lin_load_then_consume(L, ins->result))
                lin_add(L, sl, ins->line, ins->col, 1);
        }
        if (report && (ins->op==IR_STORE || ins->op==IR_STRUCT_NEW || ins->op==IR_SUM_NEW)) lin_check_dropped(L, ins);
        if (ins->op==IR_CAST && ins->result && o0 && L->load_clean && ins->result->id>=0 &&
            ins->result->id<L->nvar && o0->id>=0 && o0->id<L->nvar) {
            IrInstr *od = L->def[o0->id];
            if (od && (od->op==IR_LOAD || od->op==IR_CAST))
                L->load_clean[ins->result->id] = L->load_clean[o0->id];
            else if (L->movesl[o0->id])                 // a payload value, an array parameter
                L->load_clean[ins->result->id] = !st[o0->id];
        }
        if (ins->op==IR_STORE) {                         // store re-initializes the target slot
            if (o0) {
                IrValue *o1 = ins->n_operands>=2 ? ins->operands[1] : NULL;
                if (report && o1 && o1->id>=0 && o1->id<L->nvar && st[o1->id])   // value read is a use
                    lin_add(L, o1->id, ins->line, ins->col, 1);
                // MOVE-ON-ASSIGN. `var q = p` where p is LINEAR is a move, not a copy: the
                // resource has one owner, so reading it out of its slot into another slot
                // transfers it. This is an IR-level rule over IrType.linear, not a Lain one —
                // C++ move semantics, Rust affine types and Lain `mov` all agree that copying
                // a non-copyable value moves it. Without it `var q = p; free(p); free(q)` is a
                // double free the pass cannot see (it was a real P0 hole, ASan-confirmed).
                //
                // Guarded on !st[src]: `var q = mov p` lowers to load;consume;store, so the
                // slot is ALREADY moved here and re-flagging it would be a spurious E002. A
                // genuine second read (`var r = p`) is caught at its own LOAD by the moved-use
                // check below, which is the more precise report anyway.
                // ...except into a REFERENCE BINDING's slot, which holds the ADDRESS of a place,
                // not its value: `var r = var x` lends x, it does not move it. Counting it as an
                // escape refused every read-then-release through a reference with E002.
                IrInstr *td = (o0->id>=0 && o0->id<L->nvar) ? L->def[o0->id] : NULL;
                bool into_ref = td && td->op==IR_ALLOCA && td->aux.alloca_ty &&
                                td->aux.alloca_ty->kind==IRT_PTR && td->aux.alloca_ty->borrowed;
                bool into_view = o0->id>=0 && o0->id<L->nvar && L->ro_view[o0->id];     // a copy, read and dropped
                if (!into_ref && !into_view)
                    lin_escape(L, o1, st, true, report, ins->line, ins->col);   // storing it elsewhere is an escape
                { uint64_t m; int sl = lin_place_of(L, o0, &m);          // a store RE-INITIALISES
                  // ★ E021: AN ASSIGNMENT OVER A RESOURCE LOSES IT. `x = Res(acquire())` while x
                  // still held one, `t.a = …` over a live field, and — through a borrow, where
                  // the old value can never have been moved out (E020) — `x = …` on a `var`
                  // parameter or a reference binding: all ACCEPTED, each leaking the previous
                  // resource (LeakSanitizer). The store re-initialised the leaves and nothing
                  // asked what they held. Only a leak-relevant place is judged: overwriting a
                  // linear value that owns nothing releasable loses nothing.
                  // mf1: not a pointer (pv1 judges what may be stored), nor a slice, whose new view replaces the old (view.h)
                  const IrType *pt = o0->type && o0->type->kind==IRT_PTR ? o0->type->elem : NULL;
                  bool owed_place = pt && pt->linear && pt->kind!=IRT_PTR && pt->kind!=IRT_SLICE;
                  if (report && o1 && (lin_value_is_linear(o1) || owed_place) && !into_ref) {
                      if (lin_through_borrow(L, o0)) lin_add(L, -1, ins->line, ins->col, 22);
                      else if (L->hold && sl>=0 && sl<L->nvar && (L->linsl[sl] || L->lent[sl]) && (L->hold[sl] & m))
                          lin_add(L, sl, ins->line, ins->col, L->lent[sl] ? 23 : 21);
                  }
                  if (sl>=0) st[sl] &= ~m;     // every leaf under the written place is live again
                  // ★ A STORE OF THE WHOLE PLACE MAKES THE WHOLE PLACE LIVE (mw1). The leaf mask
                  // left the whole bit an escape had set: after `var g = f`, `f = F(…)` and then
                  // `f.id` was E001, and since a whole bit reads as discharged, the new resource
                  // in f could go out of scope unreleased with no E003 (a leak, accepted).
                  if (sl>=0 && o0->id == sl) st[sl] &= ~(1ull<<LIN_WHOLE_BIT);
                  if (sl>=0 && L->hold && L->movesl[sl]) L->hold[sl] |= m; }
            }
            continue;
        }
        if (ins->op==IR_CONSUME) {                       // `mov` — consume the PLACE it names
            if (report && o0 && lin_through_borrow(L, o0)) {  // E020 — see lin_through_borrow
                lin_add(L, -1, ins->line, ins->col, 20);
                continue;
            }
            uint64_t m; int sl = o0 ? lin_place_of(L, o0, &m) : -1;
            if (sl>=0 && sl<L->nvar && m) {
                // Any leaf under this place that is ALREADY consumed makes this a second move
                // of something — precise at any depth now, so `mov a[0].h1` twice is caught
                // while `mov a[0].h1; mov a[0].h2` is not.
                if (report && (st[sl] & m)) lin_add(L, sl, ins->line, ins->col, 2);
                st[sl] |= m;
                // ★ A `mov` OF THE WHOLE PLACE TAKES ALL OF IT, NOT ONLY ITS RESOURCES (mw1).
                // The leaf mask names the fields that hold a resource, so `close_f(mov f)` marked
                // f.h gone and left f.id readable and writable: `return f.id` after it compiled,
                // while the same read of a struct with no resource (whose mask IS the whole bit)
                // was E001, as the move table says (Consumed, read: ill-formed). The whole bit
                // is what the projection rule asks.
                if (o0 && o0->id == sl) st[sl] |= (1ull<<LIN_WHOLE_BIT);
                if (L->hold) L->hold[sl] &= ~m;
            }
            continue;
        }
        // A `mov` of an already-moved place lowers to `load; consume`, so the LOAD reaches
        // the catch-all below first and reports it as a use-after-move (code 1) before the
        // CONSUME can report it as the double move it is (code 2). Both are true, but E002
        // "this value is moved twice" names what the programmer did; E001 describes the
        // symptom. Let the consume speak.
        bool feeds_consume = false;
        if (ins->op==IR_LOAD && ins->next && ins->next->op==IR_CONSUME &&
            ins->n_operands>=1 && ins->next->n_operands>=1) {
            uint64_t lm, cm;
            int ls = lin_place_of(L, ins->operands[0], &lm);
            int cs = lin_place_of(L, ins->next->operands[0], &cm);
            feeds_consume = (ls>=0 && ls==cs && lm==cm);
        }
        if (report && !feeds_consume)                    // any other reference to a moved slot = use
            for (int k=0;k<ins->n_operands;k++) {
                // Projecting the payload follows the tag test of the SAME destructure, which
                // already moved the resource out. It is one `case`, not a second use — the
                // second `case b` gets its own sum_tag and IS reported there.
                if (k==0 && ins->op==IR_SUM_PAYLOAD) continue;
                IrValue *ok = ins->operands[k];
                if (!ok || ok->id<0 || ok->id>=L->nvar || !st[ok->id]) continue;
                // ── FORMING THE ADDRESS OF A SIBLING IS NOT A USE (D-31) ─────────────────
                // `take(mov a[0]); take(mov a[1])` computes `&a[1]` from the slot `a`, whose
                // mask now has bit 0 set. Reporting any non-zero mask made that a
                // use-after-move, so consuming an array one element at a time — the only
                // correct way to release an array of resources — was refused.
                //
                // A PARTIAL consume says a sibling place is gone, not this one. Whether THIS
                // place is gone is decided where it is actually read or consumed: the consume
                // rule above reports the double move (E002), which is the precise diagnosis.
                // A WHOLE consume still reports here — after `mov a`, `a[1]` really is a use
                // of something that is gone.
                // ── `mov a` ON AN AGGREGATE IS A HANDOVER, NOT A USE (D-35) ──────────
                // An array or struct passed by ADDRESS lowers `f(mov a)` to
                // `consume %a; call f(%a)` — the call's own operand IS the place the consume
                // just marked, so the use check fired on the very instruction the `mov` exists
                // to feed. A by-VALUE argument never hit this: it lowers to `load; consume;
                // call(%loaded)` and the call names the loaded value, whose slot is clean.
                // The distinction was the calling convention, not the language.
                if (ins->op==IR_CALL && prev && prev->op==IR_CONSUME &&
                    prev->n_operands>=1 && prev->operands[0]==ok) continue;
                bool projecting = (ins->op==IR_ELEM_PTR || ins->op==IR_FIELD_PTR) && k==0;
                bool whole_gone = (st[ok->id] >> LIN_WHOLE_BIT) & 1u;
                if (projecting && !whole_gone) continue;
                lin_add(L, ok->id, ins->line, ins->col, 1);
            }
        // ESCAPES (see lin_escape). An aggregate takes ownership of every operand it is built
        // from; a call takes ownership only of the arguments its callee OWNS.
        if (ins->op==IR_STRUCT_NEW || ins->op==IR_SUM_NEW || ins->op==IR_MAKE_SLICE) {
            // ★ A SLICE MADE ONLY TO BE LENT IS A BORROW. `g(var a)` with `g(a var Box[])` builds a
            // slice of the array and passes it to a parameter that does not own: the array was
            // marked MOVED, so `rel(mov a[0])` after it was a false E001, and releasing nothing
            // was accepted (both blocks leaked). Any other slice of a linear array still moves it.
            if (ins->op==IR_MAKE_SLICE && lin_slice_only_lent(b, ins)) continue;
            for (int k=0;k<ins->n_operands;k++) {
                if (lin_handed_twice(L, ins, k, NULL)) { if (report) lin_add(L, ins->operands[k]->id, ins->line, ins->col, 2); continue; }
                lin_escape(L, ins->operands[k], st, true, report, ins->line, ins->col);
            }
        } else if (ins->op==IR_SUM_TAG && o0 && o0->id>=0 && o0->id<L->nvar && !L->sum_taken[o0->id]) {
            // ★ A TEST TAKES NOTHING. `if p { r = 1 }` reads which variant p holds and no payload,
            // and p stays whole: `q = p else d` after it was a false E001. (A parameter escaped it
            // only while it had no slot.) A tag read is still a use: of a payload already moved it
            // is E001 here, and of a moved slot at the slot's load.
            if (report && L->movesl[o0->id] && st[o0->id]) lin_add(L, o0->id, ins->line, ins->col, 1);
        } else if (ins->op==IR_SUM_TAG || ins->op==IR_SUM_PAYLOAD) {
            // DESTRUCTURING an owned sum moves the resource OUT of it: after `case b`, `b` no
            // longer owns anything — each arm's payload binding does, and carries its own
            // obligation (classified above). The corpus warns that discharging the scrutinee
            // on a `case` is unsound, and it was: without payload state the resource simply
            // vanished, accepting both `Full(ptr): noop()` (leak) and a double free. With the
            // payload tracked the transfer is complete rather than a hole — both of those are
            // caught, and the Empty arm, which owns nothing, stops reporting a phantom leak.
            // A sum in a place lent `var` is only looked at: its payload stays the owner's.
            IrValue *sv = ins->operands[0];
            IrInstr *ld = (sv && sv->id >= 0 && sv->id < L->nvar) ? L->def[sv->id] : NULL;
            // `case &u` moves nothing out of u either (IrInstr.lent): it was a move, and `consume(mov u)` after it was E001.
            if (!(ld && ld->op == IR_LOAD && ld->n_operands >= 1 && (ld->lent || lin_is_lent(L, ld->operands[0]))))
                lin_escape(L, sv, st, false, report, ins->line, ins->col);
            // A payload projected again, in a loop, is a new resource: it starts unmoved, as a slot does
            // at the store that fills it. Its mark is by value id, so `for .. { case mk() { Some(p):
            // free(mov p) } }` found the last turn's (a false E001). A payload the last turn left owed
            // is reported at the projection (the reporting sweep), since this forgets it.
            if (ins->op==IR_SUM_PAYLOAD && ins->result && ins->result->id>=0 && ins->result->id<L->nvar) {
                st[ins->result->id] = 0;
                if (L->hold) L->hold[ins->result->id] = 0;
            }
        } else if (ins->op==IR_CALL) {
            IrFunc *callee = lin_find_func(ins->aux.callee);
            IrParam *p = callee ? callee->params : NULL;
            // A call through a function value: the value's type says the mode of each parameter, and a function of
            // other modes is not one of that type (E122), so an argument it is LENT stays with the caller (ol1). A
            // lent one was taken to move: `g(var c)` and then `drop(mov c)` was "moved twice".
            const IrType *ft = !ins->aux.callee && ins->n_operands >= 1 && ins->operands[0] ? ins->operands[0]->type : NULL;
            for (int k=0;k<ins->n_operands;k++) {
                // No callee and no type that says (unresolved): a by-value LINEAR argument is taken to
                // move. That is the strict side for the memory-safety property (use after
                // move) and the permissive side for leaks, which is the right trade when the
                // callee cannot be seen at all.
                bool owned = p ? (p->value && p->value->owns)
                           : ft && ft->kind == IRT_FUNC && k >= 1 ? ir_fn_param_mode(ft, k - 1) == IR_PMODE_MOV : true;
                if (owned && lin_handed_twice(L, ins, k, callee)) {
                    if (report) lin_add(L, ins->operands[k]->id, ins->line, ins->col, 2);
                } else if (owned) lin_escape(L, ins->operands[k], st, true, report, ins->line, ins->col);
                if (p) p = p->next;
            }
        }
    }
    if (b->term.kind==IR_TERM_RET && b->term.cond) {                                 // to the caller
        // ★ E140 (I.95): a value that carries a release obligation goes to the caller only under a
        // `mov` return type, which hands the caller the obligation. Returned as a plain value, the
        // obligation ended here and released nothing: `func launder(mov p *i32) *i32 { return p }`
        // let `q = launder(mov p)` be dropped where dropping p itself is E003.
        if (report && b->term.cond->type && lin_has_release_obligation(b->term.cond->type, 0) &&
            !(L->f->ret_type && lin_has_release_obligation(L->f->ret_type, 0)))
            lin_add(L, b->term.cond->id, b->term.line ? b->term.line : b->term.cond->line, b->term.line ? b->term.col : b->term.cond->col, 40);
        // A value tracked as itself (a payload binding, a parameter with no home slot) reaches the
        // `ret` with no load and no CONSUME, and no instruction's operand rule sees a terminator:
        // `libc_free(mov p); return mov p` handed the caller a freed block, its escape dropped as
        // the `mov` lowering's own (hole 18's p4). Gone already, it is a second move.
        IrValue *rv = b->term.cond;
        if (rv->id >= 0 && rv->id < L->nvar && L->movesl[rv->id] && st[rv->id] &&
            !(L->def[rv->id] && L->def[rv->id]->op == IR_LOAD)) {
            if (report) lin_add(L, rv->id, b->term.line ? b->term.line : rv->line, b->term.line ? b->term.col : rv->col, 2);
            return;
        }
        // A loaded value has no position of its own; the `ret` has the return's (df1: returning
        // what a `defer` releases, `defer close_f(mov f); return f`, was an E002 with no line).
        lin_escape(L, b->term.cond, st, true, report,
                   b->term.cond->line ? b->term.cond->line : b->term.line,
                   b->term.cond->line ? b->term.cond->col : b->term.col);
    }
}

// ── P3: a fixpoint bound must be DERIVED and its exhaustion must be LOUD ───────────────────
// Spec pillar P3 requires verification to be "decidable and polynomial in program size. No SMT
// solver or unbounded fixpoint iteration is required." So a bound here is not a wart — it is
// the pillar. What was wrong is that it was the constant 1000 with no diagnostic: measured over
// the corpus and std, the high-water mark is 114 sweeps, so the headroom was 8.8x, and a
// program an order of magnitude larger would have silently proceeded over a NON-fixpoint.
// Silently, because the loop simply stopped.
//
// These lattices are finite and the transfer functions monotone, so the iteration cannot need
// more sweeps than there are (block, slot) pairs it could still change, plus one to observe
// that nothing did. That is the derived bound below. Reaching it does not mean "the program is
// too big" — it means the monotonicity assumption is false, which is a compiler bug, so it
// aborts rather than reporting a result it cannot stand behind.
#ifndef LAIN_FIXPOINT_BOUND
#define LAIN_FIXPOINT_BOUND(nb, nvar) ((long)(nb) * (long)(nvar) + 2L)
#define LAIN_FIXPOINT_EXHAUSTED(what, nb, nvar) do { \
    fprintf(stderr, "internal error: %s did not reach a fixpoint within the derived bound " \
            "(%ld sweeps for %d blocks x %d slots). This is a compiler bug: the transfer " \
            "function is not monotone. Refusing to report analysis results.\n", \
            (what), LAIN_FIXPOINT_BOUND(nb, nvar), (int)(nb), (int)(nvar)); \
    exit(70); \
} while (0)
#endif

// ★ THE OBLIGATIONS AN INSTRUCTION BEGINS. A projected payload is owned where it is projected; a slot
// from the first instruction that names it, since nothing can be in it before (its fields' and elements'
// addresses are taken from it, so they name it too). It was the alloca: an `else` takes its result cell
// before the test and fills it on the value's path alone, so `q = mk() else return none` and `try mk()`
// reported a leak (E003) on the path where there was no value. An alloca that runs again, in a loop, is a
// new and empty slot; what the last one held is judged there (the reporting sweep).
static void lin_begins(const Lin *L, const IrInstr *ins, bool *on) {
    if (ins->op == IR_SUM_PAYLOAD && ins->result && ins->result->id >= 0 && ins->result->id < L->nvar)
        on[ins->result->id] = true;
    if (ins->op == IR_ALLOCA && ins->result && ins->result->id >= 0 && ins->result->id < L->nvar)
        on[ins->result->id] = false;
    for (int k = 0; k < ins->n_operands; k++) {
        const IrValue *o = ins->operands[k];
        if (o && o->id >= 0 && o->id < L->nvar && L->def[o->id] && L->def[o->id]->op == IR_ALLOCA) on[o->id] = true;
    }
}
// Which leaves of the lent place `s` does `i` take out, or put back? The value of a `mov` is taken by its CONSUME;
// one read without `mov` and handed on (`x = v.p`) by the instruction that receives it.
static uint64_t lin_taken(Lin *L, IrInstr *i, int s) {
    uint64_t *st = calloc((size_t)L->nvar, sizeof *st), m;
    if (!st) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
    IrBlock one = {0}; one.instrs = i; one.term.kind = IR_TERM_UNREACHABLE;
    IrInstr *next = i->next; i->next = NULL;
    lin_run_block(L, &one, st, false);
    i->next = next; m = st[s]; free(st);
    for (int k = 0; i->op != IR_CONSUME && m && k < i->n_operands; k++) {   // the CONSUME before it took this one
        uint64_t took;
        if (lin_load_then_consume(L, i->operands[k]) && lin_place_of(L, L->def[i->operands[k]->id]->operands[0], &took) == s)
            m &= ~(took | (L->def[i->operands[k]->id]->operands[0]->id == s ? ~0ull : 0));
    }
    return m;
}
static uint64_t lin_put(Lin *L, IrInstr *i, int s) {
    uint64_t m = 0;
    return i->op == IR_STORE && i->n_operands >= 1 && i->operands[0] && lin_place_of(L, i->operands[0], &m) == s
           ? (i->operands[0]->id == s ? ~0ull : m) : 0;
}
// Does the leaf taken at `at` reach the return of `to` still out? Every path is followed until a store fills it.
static bool lin_stays_out(Lin *L, IrBlock *from, IrInstr *at, int s, uint64_t m, IrBlock *to) {
    bool *seen = calloc((size_t)L->nb + 1, 1), out = false;
    IrBlock **w = malloc(sizeof *w * ((size_t)L->nb + 1)); int nw = 0;
    if (!seen || !w) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
    IrInstr *i = at->next;
    for (IrBlock *b = from; b && !out; b = nw ? w[--nw] : NULL, i = b ? b->instrs : NULL) {
        uint64_t left = m;
        for (; i && left; i = i->next) left &= ~lin_put(L, i, s);
        if (!left) continue;
        if (b == to) { out = true; break; }
        IrBlock *sc[2] = { b->term.kind == IR_TERM_BR || b->term.kind == IR_TERM_BR_COND ? b->term.a : NULL,
                           b->term.kind == IR_TERM_BR_COND ? b->term.b : NULL };
        for (int k = 0; k < 2; k++) if (sc[k] && !seen[sc[k]->id]) { seen[sc[k]->id] = true; w[nw++] = sc[k]; }
    }
    free(seen); free(w);
    return out;
}
// ★ E020 AT THE MOVE: at the return of `b`, the leaves `gone` of the place `s` are out. The report is at the move, the
// line to look at, and names the return, which is where the caller finds the hole.
static void lin_not_put_back(Lin *L, IrBlock *b, int s, uint64_t gone, isize exit) {   // exit 0: the end of the body
    int n = L->nfinds; isize line = exit, col = b->term.col;
    for (IrBlock *q = L->f->blocks; q; q = q->next)
        for (IrInstr *i = q->instrs; i; i = i->next) {
            uint64_t m = lin_taken(L, i, s) & gone;
            if (!m || !lin_stays_out(L, q, i, s, m, b)) continue;
            bool told = false;
            for (int k = 0; k < L->nfinds; k++) told |= L->finds[k].code == 24 && L->finds[k].line == i->line && L->finds[k].col == i->col;
            if (told) { n = -1; continue; }
            lin_add(L, s, i->line, i->col, 24); L->finds[L->nfinds-1].exit = exit;
        }
    if (L->nfinds == n) { lin_add(L, s, line, col, 24); L->finds[L->nfinds-1].exit = exit; }   // taken by the return itself
}

static Lin *lin_analyze(IrFunc *f) {
    Lin *L = calloc(1,sizeof *L);
    L->f=f; L->nvar = f->next_value_id>0?f->next_value_id:1; L->nb = f->next_block_id;
    L->in = calloc(L->nb,sizeof(uint64_t*));
    for (int i=0;i<L->nb;i++) L->in[i]=calloc(L->nvar,sizeof(uint64_t));
    L->linsl  = calloc(L->nvar,sizeof(bool));
    L->movesl = calloc(L->nvar,sizeof(bool));
    L->load_clean = calloc(L->nvar,sizeof(bool));
    L->ro_view = calloc(L->nvar,sizeof(bool));
    L->lent   = calloc(L->nvar,sizeof(bool));
    L->def    = calloc(L->nvar,sizeof(IrInstr*));
    L->sum_taken = calloc(L->nvar,sizeof(bool));
    L->slot_ty= calloc(L->nvar,sizeof(IrType*));
    L->slot_leaf  = calloc(L->nvar,sizeof(LinPath*));
    L->slot_nleaf = calloc(L->nvar,sizeof(int));
    // Two DISTINCT sets, conflated at first and worth keeping apart:
    //   movesl — every LINEAR slot. Move-tracked: reading it out is a transfer of ownership.
    //   linsl  — the leak-relevant subset: linear AND OWNED by this binding, so this function
    //            is the one obliged to consume it. A borrowed binding of the same linear type
    //            (`get_id(r Resource)`) releases nothing and must not be reported — keying on
    //            the type alone reported a leak in every shared-borrow callee.
    lin_find_views(L, f);
    for (IrBlock *b=f->blocks; b; b=b->next)
        for (IrInstr *ins=b->instrs; ins; ins=ins->next) {
            if (ins->result && ins->result->id>=0 && ins->result->id<L->nvar)
                L->def[ins->result->id] = ins;
            if (ins->op==IR_SUM_PAYLOAD && ins->n_operands>=1 && ins->operands[0] &&
                ins->operands[0]->id>=0 && ins->operands[0]->id<L->nvar)
                L->sum_taken[ins->operands[0]->id] = true;
            if (ins->op==IR_ALLOCA && ins->result && ins->aux.alloca_ty && ins->aux.alloca_ty->linear && !L->ro_view[ins->result->id]) {
                L->movesl[ins->result->id] = true;
                L->slot_ty[ins->result->id] = ins->aux.alloca_ty;
                lin_build_leaves(L, ins->result->id, ins->aux.alloca_ty);
                if (ins->result->owns && lin_has_release_obligation(ins->aux.alloca_ty,0))
                    L->linsl[ins->result->id] = true;
            }
        }
    // A payload PROJECTED OUT of an owned sum is itself an owned resource: the `case` arm that
    // binds it is the only place it can be released. Tracking it here — rather than consuming the
    // scrutinee wholesale, which is unsound (it discharges the obligation with nobody releasing
    // anything) — is what makes `Full(ptr): noop()` a leak and `Full(ptr): free(mov ptr)` clean.
    // The arm is a distinct CFG path, so the created-liveness pass below gives the Empty arm, where
    // no payload exists, no obligation at all. Owned or lent is the scrutinee's ROOT
    // (lin_value_lent), read once every definition is known.
    for (IrBlock *b=f->blocks; b; b=b->next)
        for (IrInstr *ins=b->instrs; ins; ins=ins->next)
            if (ins->op==IR_SUM_PAYLOAD && ins->result && ins->result->id>=0
                && ins->result->id<L->nvar && ins->result->type
                && ins->n_operands>=1 && lin_field_owed(lin_payload_field(ins),0)
                && ins->operands[0] && !lin_value_lent(L, ins->operands[0])) {
                L->movesl[ins->result->id] = true;
                L->linsl [ins->result->id] = true;
                L->slot_ty[ins->result->id] = ins->result->type;
                lin_build_leaves(L, ins->result->id, ins->result->type);
            }
    // An OWNED parameter (`mov r R`) is a resource the callee must consume before returning. Every
    // owned linear parameter but an array is spilled into an owning HOME SLOT in the entry block
    // (lower.h) and `mov r` consumes the slot, which is tracked like any local above. An ARRAY
    // parameter is its own home: the base address its element moves name. A pointer or a sum
    // parameter used to be tracked as its incoming value, and only while no store of it into a
    // slot existed ANYWHERE in the function: `var q = mov p` is such a store, so the parameter was
    // then tracked by nothing, and `libc_free(mov q); libc_free(mov p)` was accepted (hole 17). A
    // parameter reaching no home would be untracked again: it is refused as the compiler bug it
    // is (exit 70), never accepted.
    for (IrParam *p=f->params; p; p=p->next) {
        IrValue *pv = p->value;
        if (!pv || !pv->owns || !pv->type || !pv->type->linear) continue;
        if (!lin_has_release_obligation(pv->type,0)) continue;   // nothing to release ⇒ no leak
        if (pv->id<0 || pv->id>=L->nvar) continue;
        if (p->homed && pv->type->kind == IRT_ARRAY) {
            // an ARRAY parameter is its own home: the base address every element access and every
            // `mov` of it names. Its type gives the discharge rule its elements (an array of two,
            // not one struct: a callee releasing only `a[0]` of `mov a R[2]` must be refused).
            if (!L->slot_ty[pv->id]) L->slot_ty[pv->id] = pv->type;
            lin_build_leaves(L, pv->id, L->slot_ty[pv->id]);
            L->movesl[pv->id] = true;
            L->linsl[pv->id]  = true;
            continue;
        }
        if (!p->homed) {
            fprintf(stderr, "internal error: an owned linear parameter of %.*s has no home slot, "
                    "so linearity cannot track it. This is a compiler bug (lower.h).\n",
                    f->name ? (int)f->name->length : 1, f->name ? f->name->name : "?");
            exit(70);
        }
    }
    for (IrParam *p = f->params; p; p = p->next) if (p->value && p->value->id >= 0 && p->value->id < L->nvar) lin_lend(L, p->value);
    uint64_t *out = malloc(L->nvar*sizeof(uint64_t)), *tmp = malloc(L->nvar*sizeof(uint64_t));

    // forward MAY fixpoint: in[succ] |= transfer(in[pred])
    bool changed=true; int sweeps=0;
    while (changed) {
        if (sweeps++ > LAIN_FIXPOINT_BOUND(L->nb, L->nvar)) LAIN_FIXPOINT_EXHAUSTED("linearity", L->nb, L->nvar);
        changed=false;
        for (IrBlock *b=f->blocks; b; b=b->next) {
            memcpy(tmp, L->in[b->id], L->nvar*sizeof(uint64_t)); lin_run_block(L, b, tmp, false);  // out = transfer(in)
            IrBlock *succ[3]={0,0,0}; int ns=0;
            switch (b->term.kind) {
                case IR_TERM_BR:      succ[ns++]=b->term.a; break;
                case IR_TERM_BR_COND: succ[ns++]=b->term.a; succ[ns++]=b->term.b; break;
                case IR_TERM_SWITCH:                     // never reached: ir_finalize_cfg refuses a switch
                    succ[ns++]=b->term.a;
                    for (IrSwitchCase *c=b->term.cases;c;c=c->next) if(ns<3) succ[ns++]=c->target;
                    break;
                default: break;
            }
            for (int k=0;k<ns;k++){ IrBlock *s=succ[k]; if(!s) continue;
                uint64_t *si=L->in[s->id];
                for (int v=0;v<L->nvar;v++) if ((si[v]|tmp[v]) != si[v]){ si[v]|=tmp[v]; changed=true; }
            }
        }
    }
    // HOLD fixpoint (see Lin.hold): replay each block from its converged MAY in-state with the
    // hold mask threaded through, and union the result into each successor.
    L->hold_in = calloc(L->nb,sizeof(uint64_t*));
    for (int i=0;i<L->nb;i++) L->hold_in[i]=calloc(L->nvar,sizeof(uint64_t));
    for (int v = 0; v < L->nvar && f->entry; v++)               // a lent place is given to us full
        if (L->lent[v]) L->hold_in[f->entry->id][v] = L->slot_nleaf[v] >= 63 ? ~(1ull<<LIN_WHOLE_BIT) : (1ull<<L->slot_nleaf[v]) - 1u;
    { uint64_t *hcur = malloc(L->nvar*sizeof(uint64_t));
      bool hch = true; int hsw = 0;
      while (hch) {
        if (hsw++ > LAIN_FIXPOINT_BOUND(L->nb, L->nvar)) LAIN_FIXPOINT_EXHAUSTED("linearity", L->nb, L->nvar);
        hch = false;
        for (IrBlock *b=f->blocks; b; b=b->next) {
            memcpy(tmp, L->in[b->id], L->nvar*sizeof(uint64_t));
            memcpy(hcur, L->hold_in[b->id], L->nvar*sizeof(uint64_t));
            L->hold = hcur; lin_run_block(L, b, tmp, false); L->hold = NULL;
            IrBlock *succ[3]={0,0,0}; int ns=0;
            switch (b->term.kind) {
                case IR_TERM_BR:      succ[ns++]=b->term.a; break;
                case IR_TERM_BR_COND: succ[ns++]=b->term.a; succ[ns++]=b->term.b; break;
                case IR_TERM_SWITCH:                     // never reached: ir_finalize_cfg refuses a switch
                    succ[ns++]=b->term.a;
                    for (IrSwitchCase *c=b->term.cases;c;c=c->next) if(ns<3) succ[ns++]=c->target;
                    break;
                default: break;
            }
            for (int k=0;k<ns;k++){ IrBlock *sb=succ[k]; if(!sb) continue;
                uint64_t *hi=L->hold_in[sb->id];
                for (int v=0;v<L->nvar;v++) if ((hi[v]|hcur[v]) != hi[v]){ hi[v]|=hcur[v]; hch=true; }
            }
        }
      }
      free(hcur); }

    // A second, MUST fixpoint over the SAME transfer function, differing only in the merge:
    // INTERSECTION instead of union. The two lattices answer different questions and the pass
    // needs both — asking one of them twice is what left conditional consumption invisible.
    //   MAY  (union)        moved on SOME path   ⇒ a later use is a use-after-move (E001/E002)
    //   MUST (intersection) moved on EVERY path  ⇒ the obligation is discharged
    // MAY ∧ ¬MUST is exactly "consumed on some branches but not others" — E016, the
    // inconsistent linear state that a discipline without implicit drop must reject. It was
    // invisible because the leak check asked only ¬MAY ("never consumed anywhere").
    uint64_t **inmust = calloc(L->nb,sizeof(uint64_t*));
    for (int i=0;i<L->nb;i++) inmust[i]=calloc(L->nvar,sizeof(uint64_t));
    bool *seen = calloc(L->nb,sizeof(bool));
    seen[f->entry->id] = true;
    changed=true; sweeps=0;
    while (changed) {
        if (sweeps++ > LAIN_FIXPOINT_BOUND(L->nb, L->nvar)) LAIN_FIXPOINT_EXHAUSTED("linearity", L->nb, L->nvar);
        changed=false;
        for (IrBlock *b=f->blocks; b; b=b->next) {
            if (!seen[b->id]) continue;
            memcpy(tmp, inmust[b->id], L->nvar*sizeof(uint64_t)); lin_run_block(L, b, tmp, false);
            IrBlock *succ[3]={0,0,0}; int ns=0;
            switch (b->term.kind) {
                case IR_TERM_BR:      succ[ns++]=b->term.a; break;
                case IR_TERM_BR_COND: succ[ns++]=b->term.a; succ[ns++]=b->term.b; break;
                case IR_TERM_SWITCH:                     // never reached: ir_finalize_cfg refuses a switch
                    succ[ns++]=b->term.a;
                    for (IrSwitchCase *c=b->term.cases;c;c=c->next) if(ns<3) succ[ns++]=c->target;
                    break;
                default: break;
            }
            for (int k=0;k<ns;k++){ IrBlock *s=succ[k]; if(!s) continue;
                if (!seen[s->id]) { memcpy(inmust[s->id],tmp,L->nvar*sizeof(uint64_t)); seen[s->id]=true; changed=true; continue; }
                uint64_t *si=inmust[s->id];
                for (int v=0;v<L->nvar;v++) if ((si[v]&tmp[v]) != si[v]){ si[v]&=tmp[v]; changed=true; }
            }
        }
    }
    // ── WHERE DOES THE OBLIGATION EXIST? ─────────────────────────────────────────
    // A leak is reported at a RET, but a slot only carries an obligation at a return the
    // resource actually reaches. `main` returning 1 from an early error branch has not yet
    // run the `var ptr = malloc(..)` below it — there is nothing to leak on that path, and
    // reporting one is a false positive on every function that validates its arguments before
    // acquiring anything. MAY-created (union) is the sound side: created on SOME path and
    // never consumed IS a leak.
    bool **crt = calloc(L->nb,sizeof(bool*));
    for (int i=0;i<L->nb;i++) crt[i]=calloc(L->nvar,sizeof(bool));
    for (IrParam *p=f->params; p; p=p->next)          // parameters exist from entry
        if (p->value && p->value->id>=0 && p->value->id<L->nvar) crt[f->entry->id][p->value->id]=true;
    changed=true; sweeps=0;
    while (changed) {
        if (sweeps++ > LAIN_FIXPOINT_BOUND(L->nb, L->nvar)) LAIN_FIXPOINT_EXHAUSTED("linearity", L->nb, L->nvar);
        changed=false;
        for (IrBlock *b=f->blocks; b; b=b->next) {
            bool *cur = calloc(L->nvar,sizeof(bool));
            memcpy(cur, crt[b->id], L->nvar*sizeof(bool));
            for (IrInstr *ins=b->instrs; ins; ins=ins->next)
                lin_begins(L, ins, cur);
            IrBlock *succ[3]={0,0,0}; int ns=0;
            switch (b->term.kind) {
                case IR_TERM_BR:      succ[ns++]=b->term.a; break;
                case IR_TERM_BR_COND: succ[ns++]=b->term.a; succ[ns++]=b->term.b; break;
                case IR_TERM_SWITCH:                     // never reached: ir_finalize_cfg refuses a switch
                    succ[ns++]=b->term.a;
                    for (IrSwitchCase *c=b->term.cases;c;c=c->next) if(ns<3) succ[ns++]=c->target;
                    break;
                default: break;
            }
            for (int k=0;k<ns;k++){ IrBlock *sb=succ[k]; if(!sb) continue;
                for (int v=0;v<L->nvar;v++) if (cur[v] && !crt[sb->id][v]){ crt[sb->id][v]=true; changed=true; }
            }
            free(cur);
        }
    }

    // MUST-created (intersection), the companion to the MAY set above. The two answer
    // different questions and E003/E016 need one each:
    //   MAY-created  ∧ never consumed anywhere        ⇒ E003, a resource is lost
    //   MUST-created ∧ consumed on some paths, not all ⇒ E016, the state is not well-defined
    // Asking MAY for E016 reports a phantom on every `case` arm: a payload projected on the
    // Full arm is not consumed on the Empty arm because it does not EXIST there.
    bool **crtm = calloc(L->nb,sizeof(bool*));
    for (int i=0;i<L->nb;i++) crtm[i]=calloc(L->nvar,sizeof(bool));
    bool *cseen = calloc(L->nb,sizeof(bool)); cseen[f->entry->id]=true;
    for (IrParam *p=f->params; p; p=p->next)
        if (p->value && p->value->id>=0 && p->value->id<L->nvar) crtm[f->entry->id][p->value->id]=true;
    changed=true; sweeps=0;
    while (changed) {
        if (sweeps++ > LAIN_FIXPOINT_BOUND(L->nb, L->nvar)) LAIN_FIXPOINT_EXHAUSTED("linearity", L->nb, L->nvar);
        changed=false;
        for (IrBlock *b=f->blocks; b; b=b->next) {
            if (!cseen[b->id]) continue;
            bool *cur = calloc(L->nvar,sizeof(bool));
            memcpy(cur, crtm[b->id], L->nvar*sizeof(bool));
            for (IrInstr *ins=b->instrs; ins; ins=ins->next)
                if ((ins->op==IR_ALLOCA || ins->op==IR_SUM_PAYLOAD)
                    && ins->result && ins->result->id>=0 && ins->result->id<L->nvar)
                    cur[ins->result->id]=true;
            IrBlock *succ[3]={0,0,0}; int ns=0;
            switch (b->term.kind) {
                case IR_TERM_BR:      succ[ns++]=b->term.a; break;
                case IR_TERM_BR_COND: succ[ns++]=b->term.a; succ[ns++]=b->term.b; break;
                case IR_TERM_SWITCH:                     // never reached: ir_finalize_cfg refuses a switch
                    succ[ns++]=b->term.a;
                    for (IrSwitchCase *c=b->term.cases;c;c=c->next) if(ns<3) succ[ns++]=c->target;
                    break;
                default: break;
            }
            for (int k=0;k<ns;k++){ IrBlock *sb=succ[k]; if(!sb) continue;
                if (!cseen[sb->id]) { memcpy(crtm[sb->id],cur,L->nvar*sizeof(bool)); cseen[sb->id]=true; changed=true; continue; }
                for (int v=0;v<L->nvar;v++) if (crtm[sb->id][v] && !cur[v]){ crtm[sb->id][v]=false; changed=true; }
            }
            free(cur);
        }
    }

    uint64_t *must = malloc(L->nvar*sizeof(uint64_t));
    // reporting sweep: replay each block from its converged in-state
    for (IrBlock *b=f->blocks; b; b=b->next) {
        memcpy(out, L->in[b->id], L->nvar*sizeof(uint64_t));
        uint64_t *hrep = malloc(L->nvar*sizeof(uint64_t));
        memcpy(hrep, L->hold_in[b->id], L->nvar*sizeof(uint64_t));
        L->hold = hrep; lin_run_block(L, b, out, true); L->hold = NULL;
        free(hrep);
        // An alloca reached with its slot in being: the last iteration's is gone, so it is judged as at a
        // return. No instruction before the alloca in this block can name the slot: the in-state is its own.
        for (IrInstr *ins=b->instrs; ins; ins=ins->next) {
            int s = ins->op==IR_ALLOCA && ins->result ? ins->result->id : -1;
            if (s<0 || s>=L->nvar || !crt[b->id][s]) continue;
            if (L->linsl[s] && !lin_discharged(L,s,L->in[b->id][s])) lin_add(L, s, ins->line, ins->col, 3);
            else if (L->movesl[s] && seen[b->id] && crtm[b->id][s] && !lin_discharged(L,s,inmust[b->id][s]))
                lin_add(L, s, ins->line, ins->col, 16);
        }
        // A payload projected while the last turn's is still owed: that one is lost here (E003). Nothing
        // before the projection can name it (it is defined there), so the block's in-state is its own.
        for (IrInstr *ins=b->instrs; ins; ins=ins->next) {
            int s = ins->op==IR_SUM_PAYLOAD && ins->result ? ins->result->id : -1;
            if (s>=0 && s<L->nvar && L->linsl[s] && crt[b->id][s] && !lin_discharged(L,s,L->in[b->id][s]))
                lin_add(L, s, ins->line, ins->col, 3);
        }
        if (b->term.kind==IR_TERM_RET) {
            memcpy(must, inmust[b->id], L->nvar*sizeof(uint64_t));
            if (seen[b->id]) lin_run_block(L, b, must, false);
            // The block's OUT-created set: what reaches this return, including the allocas in
            // this very block (a function whose whole body is one block has all of them here).
            bool *here = calloc(L->nvar,sizeof(bool));
            memcpy(here, crt[b->id], L->nvar*sizeof(bool));
            bool *hered = calloc(L->nvar,sizeof(bool));
            memcpy(hered, crtm[b->id], L->nvar*sizeof(bool));
            for (IrInstr *ins=b->instrs; ins; ins=ins->next)
            { lin_begins(L, ins, here);
                if ((ins->op==IR_ALLOCA || ins->op==IR_SUM_PAYLOAD)
                    && ins->result && ins->result->id>=0 && ins->result->id<L->nvar)
                    hered[ins->result->id]=true; }
            // Where control leaves: the `return`'s own position (a RET terminator carries one),
            // else the last placed instruction of the block. A block with neither (the join after
            // an `if` that falls off the end) left the leak at line 0, so the last resort is the
            // leaked value's own declaration, below (I.68).
            isize bl = b->term.line, bc = b->term.col;
            if (!bl) for (IrInstr *q=b->instrs; q; q=q->next) if (q->line) { bl=q->line; bc=q->col; }
            for (int s=0;s<L->nvar;s++) {
                if (L->lent[s]) { if (out[s]) lin_not_put_back(L, b, s, out[s], b->term.line); continue; }
                if (!here[s]) continue;               // the resource never reaches this return
                isize ln = b->term.cond&&b->term.cond->line?b->term.cond->line:bl;
                isize cl = b->term.cond&&b->term.cond->line?b->term.cond->col:bc;
                if (!ln && L->def[s]) { ln = L->def[s]->line; cl = L->def[s]->col; }
                // E003 leak: never consumed on ANY path, and a resource would be lost.
                // E100 when the slot's leaves could not be listed: nothing in it was tracked
                if (L->linsl[s] && !lin_discharged(L,s,out[s])) { lin_add(L, s, ln, cl, L->slot_nleaf[s] < 0 ? 100 : 3); continue; }
                // E016: consumed on some paths, not others — the state is not well-defined.
                if (L->movesl[s] && lin_discharged(L,s,out[s]) && seen[b->id] && hered[s]
                    && !lin_discharged(L,s,must[s])) lin_add(L, s, ln, cl, 16);
            }
            free(here); free(hered);
        }
    }
    for (int i=0;i<L->nb;i++){ free(inmust[i]); free(crt[i]); free(crtm[i]); }
    free(crt); free(crtm); free(cseen);
    free(inmust); free(seen); free(must);
    free(out); free(tmp);
    return L;
}
static void lin_free(Lin *L){
    if(!L)return;
    for(int i=0;i<L->nb;i++) free(L->in[i]);
    free(L->in);
    for(int i=0;i<L->nvar;i++) free(L->slot_leaf[i]);
    free(L->slot_leaf); free(L->slot_nleaf); free(L->slot_ty);
    if (L->hold_in) { for(int i=0;i<L->nb;i++) free(L->hold_in[i]); free(L->hold_in); }
    free(L->linsl); free(L->movesl); free(L->load_clean); free(L->ro_view); free(L->lent); free(L->def); free(L->sum_taken); free(L->finds); free(L); }

// A finding's diagnostic: its code and its message. report.h prints linearity.h's findings with
// it, and the ownership kernel's enforcement (own_shadow.h) its refusals, so one class of error
// reads the same whichever of the two found it.
static void lin_finding_text(int c, const char **code, const char **msg) {
    *code = c==1 ? "E001" : c==2 ? "E002" : c==16 ? "E016" : (c==20 || c==24) ? "E020"
          : (c==21 || c==22 || c==23) ? "E021" : c==40 ? "E140" : c==41 ? "E012" : c==100 ? "E100" : "E003";
    *msg  = c==1 ? "use of a value that was already moved"
          : c==2 ? "this value is moved twice"
          : c==20 ? "cannot move out of a borrow — this place is lent to the function, not owned by it; its owner still holds it"
          : c==21 ? "this assignment overwrites a linear value that still holds a resource, which is then lost — consume it first (`mov`)"
          : c==22 ? "this assignment overwrites a linear value through a borrow — the resource there is the owner's, it cannot be consumed here, and it would be lost"
          : c==23 ? "this assignment overwrites a linear value that the place lent to this function still holds, and its owner would lose it — move it out first (`mov`)"
          : c==24 ? "moved out of a place lent to this function and not put back: its owner still counts on it"
          : c==16 ? "consumed on some paths but not others"
          : c==40 ? "a value that must be released is returned as a plain one, which releases nothing: declare the return type `mov`, so the caller receives the obligation"
          : c==41 ? "cannot convert a `mov` value to a plain one: nobody would release what it owns. Declare what takes it `mov`, or release it; `as mov T` keeps the duty; inside `unsafe`, `_ = mov x as T` lets it go"
          : c==100 ? "this value holds more than 63 resources that must each be released, more than ownership tracking can follow (a limit of this implementation, not of the program), so none of them is tracked and it is refused: split the value"
          : "a linear value is not consumed before it goes out of scope";
}
#endif // LAIN_LINEARITY_H
