// src/ir/build.h — Lain IR construction API (builders + convenience emitters).
//
// Phase 1.1/1.2 of the clean-core rebuild. Defines the prototypes declared in ir.h
// plus small helpers used by the lowering (lower.h) and tests. Everything is arena-
// allocated. Not wired into main.c.
#ifndef LAIN_IR_BUILD_H
#define LAIN_IR_BUILD_H

#include <string.h>
#include <limits.h>
#include "ir.h"

// Intern a name into the IR arena (copies the bytes — the AST is then freeable).
IrName *ir_intern(Arena *a, const char *s, isize len) {
    IrName *n = arena_push_aligned(a, IrName);
    char *buf = arena_push_many(a, char, len+1);
    if (len>0) memcpy(buf, s, (size_t)len);
    buf[len] = 0;
    n->name = buf; n->length = len;
    return n;
}

// ── types ────────────────────────────────────────────────────────────────────
static IrType *ir_type_new(Arena *a, IrTypeKind k) {
    IrType *t = arena_push_aligned(a, IrType);
    memset(t, 0, sizeof *t);
    t->kind = k;
    return t;
}
IrType *ir_type_int(Arena *a, int bits, bool is_signed) {
    IrType *t = ir_type_new(a, IRT_INT);
    t->bits = bits; t->is_signed = is_signed;
    return t;
}
IrType *ir_type_bool(Arena *a) { IrType *t = ir_type_new(a, IRT_BOOL); t->bits = 1; return t; }

bool irtype_int_range(const IrType *t, int64_t *lo, int64_t *hi) {
    if (!t) return false;
    if (t->kind == IRT_BOOL) { *lo = 0; *hi = 1; return true; }
    if (t->kind != IRT_INT)  return false;
    int b = t->bits;
    // ★ A WIDE TYPE HAS NO RANGE HERE. The answer is int64, and for a type past 64 bits every
    // int64 pair is a false bound: i128 read as [INT64_MIN, INT64_MAX] made `x as i64` "cannot
    // lose" and its narrowing owe nothing (the plan's VRA audit). The u64 clamp below is read as
    // "may be larger" at every site that meets it; nothing reads a wide clamp that way.
    if (b > 64) return false;
    if (t->is_signed) {
        if (b >= 64) { *lo = INT64_MIN;             *hi = INT64_MAX; }
        else         { *lo = -(1LL << (b - 1));     *hi = (1LL << (b - 1)) - 1; }
    } else {
        *lo = 0;
        *hi = (b >= 64) ? INT64_MAX : (int64_t)((1ULL << b) - 1);   // domain is i64; u64 clamps to i64 max (1LL << 63 was undefined: I.170)
    }
    // B4: a static refinement on the TYPE tightens the interval for EVERY consumer at once —
    // bounds, overflow, div-by-zero — because they all seed from here.
    __int128 rlo, rhi;
    if (t->has_refine && ir_int_ends(t, &rlo, &rhi)) { *lo = (int64_t)rlo; if (rhi < *hi) *hi = (int64_t)rhi; }
    return true;
}

// ── values, blocks, instructions ─────────────────────────────────────────────
// Ghost lowering (contracts, spec 12): while positive, every value made and every instruction
// emitted is GHOST (IrValue.ghost, IrInstr.ghost), and each ghost value's id is recorded.
static int ir_ghost_mode = 0;
IrValue *ir_new_value(IrFunc *f, IrType *t) {
    IrValue *v = arena_push_aligned(f->arena, IrValue);
    memset(v, 0, sizeof *v);
    v->id = f->next_value_id++;
    v->type = t;
    if (ir_ghost_mode > 0) {
        v->ghost = true;
        if (f->n_ghost_ids == f->cap_ghost_ids) {
            int32_t nc = f->cap_ghost_ids ? f->cap_ghost_ids * 2 : 64;
            int32_t *x = realloc(f->ghost_ids, sizeof *x * (size_t)nc);
            if (!x) { fprintf(stderr, "internal error: out of memory recording ghost values\n"); exit(70); }
            f->ghost_ids = x; f->cap_ghost_ids = nc;
        }
        f->ghost_ids[f->n_ghost_ids++] = v->id;
    }
    return v;
}
// A parameter of a function type that LENDS a struct: written `P`, it travels as an address (fa2). `*P`
// (raw) and `var P` (mut) are addresses in C too, and are not this.
static maybe_unused bool ir_lent_struct(const IrType *p) {
    return p && p->kind == IRT_PTR && p->borrowed && !p->ptr_mut && !p->is_raw && p->elem && p->elem->kind == IRT_STRUCT;
}
// The exact-integer type of contract arithmetic (IRT_ZINT, ghost-only).
static IrType *ir_type_zint(Arena *a);
IrBlock *ir_new_block(IrFunc *f) {
    IrBlock *b = arena_push_aligned(f->arena, IrBlock);
    memset(b, 0, sizeof *b);
    b->id = f->next_block_id++;
    if (!f->blocks) f->blocks = f->blocks_tail = b;
    else { f->blocks_tail->next = b; f->blocks_tail = b; }
    return b;
}
// A block outside the function's CFG (I.206's ghost measure): no id of the CFG's (-1), not in
// `blocks`, so no analysis, emitter or interpreter walks it. Only its owner's reader does.
IrBlock *ir_new_ghost_block(IrFunc *f) {
    IrBlock *b = arena_push_aligned(f->arena, IrBlock);
    memset(b, 0, sizeof *b);
    b->id = -1;
    return b;
}
// The source position instructions are stamped with. Exactly ONE instruction in the whole
// lowering used to carry a location (the elem_ptr in ir_lower_addr), so every diagnostic the
// new engine could produce — a leak, a use-after-move, an uninitialised read, an overflow —
// pointed at line 0. That is not a cosmetic gap: an engine that cannot say WHERE cannot be
// the one a user runs, whatever it can prove. Lowering keeps this current; ir_emit stamps it.
static isize ir_cur_line = 0, ir_cur_col = 0;
static bool ir_cur_unsafe = false;      // the statement being lowered is written inside `unsafe` (IrInstr.in_unsafe)

IrInstr *ir_emit(IrBlock *b, IrInstr *ins) {
    if (!ins->line) { ins->line = ir_cur_line; ins->col = ir_cur_col; }
    if (ir_ghost_mode > 0) ins->ghost = true;
    ins->in_unsafe = ir_cur_unsafe;
    ins->next = NULL;
    if (!b->instrs) b->instrs = b->instrs_tail = ins;
    else { b->instrs_tail->next = ins; b->instrs_tail = ins; }
    return ins;
}

// allocate an instruction with `nops` operand slots; a result value of type `rt`
// (NULL ⇒ no result). Does NOT append — caller appends via ir_emit.
static IrInstr *ir_instr(IrFunc *f, IrOp op, IrType *rt, int nops) {
    IrInstr *ins = arena_push_aligned(f->arena, IrInstr);
    memset(ins, 0, sizeof *ins);
    ins->op   = op;
    ins->wrap = IR_WRAP_CHECK;
    ins->n_operands = nops;
    if (nops > 0) ins->operands = arena_push_many_aligned(f->arena, IrValue *, nops);
    if (rt) ins->result = ir_new_value(f, rt);
    return ins;
}

// ── convenience emitters (build value-producing instrs into block b) ─────────
// ★ AN INTEGER CONSTANT LIES IN ITS TYPE'S RANGE (I.113). A character literal at or above 0x80
// reached here as -1 typed u8 (I.110), the analysis reasoned about -1, and a wrapping `c + 1` was
// discharged as safe; the C ran right only because the slot was uint8_t. The value a constant
// states is a FACT every analysis consumes, so one that its own type cannot hold stops the build
// here, at its source. A 64-bit type is exempt: every int64 pattern is one of its values (a u64
// above INT64_MAX is stored negative). Measured before it was made fatal: 0 constants out of range
// across tests/, std/ and bench/, and the I.110 program caught.
static bool ir_int_const_fits(int64_t v, const IrType *t) {
    if (!t || t->kind != IRT_INT || t->bits < 1 || t->bits >= 64) return true;
    __int128 lo = t->is_signed ? -((__int128)1 << (t->bits - 1)) : 0;
    __int128 hi = t->is_signed ? ((__int128)1 << (t->bits - 1)) - 1 : ((__int128)1 << t->bits) - 1;
    return (__int128)v >= lo && (__int128)v <= hi;
}
IrValue *ir_const_int(IrFunc *f, IrBlock *b, int64_t v, IrType *t) {
    if (!ir_int_const_fits(v, t)) {
        fprintf(stderr, "internal error: the integer constant %lld does not fit its type %s%d (in '%.*s'); "
                "the analysis would reason about a value the program cannot hold. Please report it.\n",
                (long long)v, t->is_signed ? "i" : "u", t->bits,
                f && f->name ? (int)f->name->length : 1, f && f->name ? f->name->name : "?");
        exit(1);
    }
    IrInstr *ins = ir_instr(f, IR_CONST, t, 0);
    ins->aux.imm = v;
    ir_emit(b, ins);
    return ins->result;
}
// A FLOAT constant. `aux.fimm` existed from the start but nothing ever wrote it: float
// literals had no lowering, so every one of them silently became zero.
static IrType *ir_type_zint(Arena *a) {
    return ir_type_new(a, IRT_ZINT);    // it carries no width or name; one per use is cheap
}
static IrType *ir_type_float(Arena *a, int bits) {
    IrType *t = ir_type_new(a, IRT_FLOAT); t->float_bits = bits; return t;
}
IrValue *ir_const_float(IrFunc *f, IrBlock *b, double v, IrType *t) {
    IrInstr *ins = ir_instr(f, IR_CONST, t, 0);
    ins->aux.fimm = t && t->kind == IRT_FLOAT && t->float_bits == 32 ? (double)(float)v : v;
    ir_emit(b, ins);
    return ins->result;
}
IrValue *ir_func_ref(IrFunc *f, IrBlock *b, IrName *name, IrType *ft) {
    IrInstr *ins = ir_instr(f, IR_FUNC_REF, ft, 0);
    ins->aux.callee = name;
    ir_emit(b, ins);
    return ins->result;
}
IrValue *ir_binop(IrFunc *f, IrBlock *b, IrOp op, IrValue *x, IrValue *y, IrType *t) {
    IrInstr *ins = ir_instr(f, op, t, 2);
    ins->operands[0] = x; ins->operands[1] = y;
    ir_emit(b, ins);
    return ins->result;
}
// `assume(cond)` — cond (a bool) holds from here on. No result. The verification
// substrate: guards, param refinements, and callee ensures all become assumes, so
// analyses read facts from the IR, never from the AST.
// The contract statement being emitted (ck1, IrInstr.ct): set by the lowering around one
// conjunct's ASSERT or ASSUME, stamped by the three builders below, 0 otherwise.
static int32_t ir_ct_mark;
static IrInstr *ir_ct_mark_call;
void ir_assume(IrFunc *f, IrBlock *b, IrValue *cond) {
    IrInstr *ins = ir_instr(f, IR_ASSUME, NULL, 1);
    ins->operands[0] = cond;
    ins->ct = ir_ct_mark; ins->ct_call = ir_ct_mark_call;
    ir_emit(b, ins);
}
// A TRUSTED assume: a fact the PROGRAMMER states (`assume` in `unsafe`, an extern's declared
// return range) rather than one the compiler establishes. The analyses read both alike; only the
// C emission differs: an established fact is handed to gcc, a trusted one is not (emit_c.h).
void ir_assume_trusted(IrFunc *f, IrBlock *b, IrValue *cond) {
    IrInstr *ins = ir_instr(f, IR_ASSUME, NULL, 1);
    ins->operands[0] = cond;
    ins->aux.imm = 1;
    ins->ct = ir_ct_mark; ins->ct_call = ir_ct_mark_call;
    ir_emit(b, ins);
}
// `assert(cond)` — cond (a bool) is an OBLIGATION the analysis must discharge here
// (a precondition, a user assert). No result.
void ir_assert(IrFunc *f, IrBlock *b, IrValue *cond) {
    IrInstr *ins = ir_instr(f, IR_ASSERT, NULL, 1);
    ins->operands[0] = cond;
    ins->aux.imm = 0;                 // the obligation's diagnostic class; 0 = a precondition (E012)
    ins->ct = ir_ct_mark; ins->ct_call = ir_ct_mark_call;
    ir_emit(b, ins);
}
// An assert that states a SPECIFIC obligation the spec gives its own code: an index bound (85),
// a return refinement (86), a sized-slice argument (87). The obligation is the same `assert`; the
// code is what the user is told it WAS, and Annex B fixes those codes by meaning.
void ir_assert_coded(IrFunc *f, IrBlock *b, IrValue *cond, int code) {
    ir_assert(f, b, cond);
    if (b && b->instrs_tail) b->instrs_tail->aux.imm = code;
}
// `consume(slot)` — Phase 3.2: `mov x` invalidates x's storage; op[0] is the moved-from
// slot. The linearity pass reads it; codegen ignores it. No result.
void ir_consume(IrFunc *f, IrBlock *b, IrValue *slot) {
    IrInstr *ins = ir_instr(f, IR_CONSUME, NULL, 1);
    ins->operands[0] = slot;
    ir_emit(b, ins);
}
// A scoped borrow of `place`: live until the matching ir_borrow_end. No runtime effect.
void ir_borrow_begin(IrFunc *f, IrBlock *b, IrValue *place) {
    IrInstr *ins = ir_instr(f, IR_BORROW, NULL, 1); ins->operands[0] = place; ir_emit(b, ins);
}
// `arg` is lent from `after` (NULL: the start of b) until `call` takes it.
void ir_borrow_arg(IrFunc *f, IrBlock *b, IrInstr *after, IrValue *arg, IrInstr *call) {
    IrInstr *ins = ir_instr(f, IR_BORROW, NULL, 1);
    ins->operands[0] = arg; ins->until = call; ins->line = call->line; ins->col = call->col;
    ins->next = after ? after->next : b->instrs;
    if (after) after->next = ins; else b->instrs = ins;
    if (!ins->next) b->instrs_tail = ins;
}
void ir_borrow_end(IrFunc *f, IrBlock *b, IrValue *place) {
    IrInstr *ins = ir_instr(f, IR_BORROW_END, NULL, 1); ins->operands[0] = place; ir_emit(b, ins);
}

// Declare that `place` is wholly initialised from here (no runtime effect).
void ir_init_fact(IrFunc *f, IrBlock *b, IrValue *place) {
    IrInstr *ins = ir_instr(f, IR_INIT, NULL, 1);
    ins->operands[0] = place;
    ir_emit(b, ins);
}

// S2: declare a rank-N shape for a flat region. op[0]=base, op[1..n]=extents (outermost
// first). No result — it states a fact about the base, like an assume.
void ir_shape(IrFunc *f, IrBlock *b, IrValue *base, IrValue **extents, int rank) {
    IrInstr *ins = ir_instr(f, IR_SHAPE, NULL, rank+1);
    ins->operands[0] = base;
    for (int i=0;i<rank;i++) ins->operands[1+i] = extents[i];
    ir_emit(b, ins);
}

// An UNMODELLED construct (B3). Result type may be NULL (a statement); `writes` declares
// whether it may write tracked memory. Operands are the values it may read.
IrValue *ir_opaque(IrFunc *f, IrBlock *b, IrType *rt, bool writes, const char *why,
                   IrValue **reads, int nreads) {
    IrInstr *ins = ir_instr(f, IR_OPAQUE, rt, nreads);
    for (int i=0;i<nreads;i++) ins->operands[i] = reads[i];
    ins->aux.opaque.writes = writes;
    ins->aux.opaque.why    = why;
    ir_emit(b, ins);
    return ins->result;
}

// A bit intrinsic (ctz/clz/popcount): one integer operand, an integer result.
// @sizeof / @alignof: the value is the C backend's own answer (`sizeof`, `_Alignof`), so the
// layout it reports is the layout the program has, by construction.
IrValue *ir_sizeof(IrFunc *f, IrBlock *b, IrType *of, bool align) {
    IrInstr *ins = ir_instr(f, align ? IR_ALIGNOF : IR_SIZEOF, ir_type_int(f->arena, 64, false), 0);
    ins->aux.alloca_ty = of;
    ir_emit(b, ins);
    return ins->result;
}
IrValue *ir_bitcount(IrFunc *f, IrBlock *b, IrOp op, IrValue *x, IrType *t) {
    IrInstr *ins = ir_instr(f, op, t, 1);
    ins->operands[0] = x;
    ir_emit(b, ins);
    return ins->result;
}
IrValue *ir_icmp(IrFunc *f, IrBlock *b, IrCmp c, IrValue *x, IrValue *y) {
    // A comparison of VECTORS is lane-wise: its result is a vector of per-lane predicates,
    // not a scalar bool. Typing it bool made `d == s` assign a 16-lane value to a `_Bool`.
    // The lane type is the ISA's own convention — a signed integer of the operand's width.
    // A float lane's width is in `float_bits` (`bits` is 0 there): an f32x4 comparison was
    // typed as a vector of 0-bit integers, emitted `Vec_4_i0`, and gcc refused the C.
    IrType *rt = ir_type_bool(f->arena);
    if (x && x->type && x->type->kind == IRT_VECTOR) {
        IrType *v = ir_type_new(f->arena, IRT_VECTOR);
        const IrType *le = x->type->elem;
        v->array_len = x->type->array_len;
        v->elem = ir_type_int(f->arena, !le ? 8 : le->kind == IRT_FLOAT ? le->float_bits : le->bits, true);
        rt = v;
    }
    IrInstr *ins = ir_instr(f, IR_ICMP, rt, 2);
    ins->aux.cmp = c; ins->operands[0] = x; ins->operands[1] = y;
    ir_emit(b, ins);
    return ins->result;
}
IrValue *ir_alloca(IrFunc *f, IrBlock *b, IrType *slot_ty) {
    IrType *pt = ir_type_new(f->arena, IRT_PTR); pt->elem = slot_ty; pt->ptr_mut = true;
    IrInstr *ins = ir_instr(f, IR_ALLOCA, pt, 0);
    ins->aux.alloca_ty = slot_ty;
    ins->result->owns = true;    // a local slot OWNS its contents by default; the borrow
    ir_emit(b, ins);             // bindings (param home slots) clear it explicitly
    return ins->result;
}
// A fixed-array local: the alloca decays to an element pointer (result type *elem),
// while aux.alloca_ty records the ARRAY type so the backend declares `elem slot[N]`.
IrValue *ir_alloca_array(IrFunc *f, IrBlock *b, IrType *arr_ty) {
    IrType *pt = ir_type_new(f->arena, IRT_PTR); pt->elem = arr_ty->elem;
    IrInstr *ins = ir_instr(f, IR_ALLOCA, pt, 0);
    ins->aux.alloca_ty = arr_ty;   // IRT_ARRAY(elem, N)
    // An array local owns its elements exactly as a scalar local owns its contents — `[T; N]`
    // is linear iff T is. Omitting this made the leak check skip every array-typed local,
    // because linearity.h gates the release obligation on `owns`: an array of resources could
    // be dropped with no diagnostic, which the LEGACY engine still caught (defect D-31).
    ins->result->owns = true;
    ir_emit(b, ins);
    return ins->result;
}
IrValue *ir_load(IrFunc *f, IrBlock *b, IrValue *addr, IrType *t) {
    IrInstr *ins = ir_instr(f, IR_LOAD, t, 1);
    ins->operands[0] = addr;
    ir_emit(b, ins);
    return ins->result;
}
void ir_store(IrFunc *f, IrBlock *b, IrValue *addr, IrValue *val) {
    IrInstr *ins = ir_instr(f, IR_STORE, NULL, 2);
    ins->operands[0] = addr; ins->operands[1] = val;
    ir_emit(b, ins);
}
IrValue *ir_slice_len(IrFunc *f, IrBlock *b, IrValue *slice) {
    IrInstr *ins = ir_instr(f, IR_SLICE_LEN, ir_type_int(f->arena, 64, false), 1);
    ins->operands[0] = slice;
    ir_emit(b, ins);
    return ins->result;
}
// Extract the data pointer from a slice (result type *elem).
IrValue *ir_slice_data(IrFunc *f, IrBlock *b, IrValue *slice, IrType *elem) {
    IrType *pt = ir_type_new(f->arena, IRT_PTR); pt->elem = elem;
    IrInstr *ins = ir_instr(f, IR_SLICE_DATA, pt, 1);
    ins->operands[0] = slice;
    ir_emit(b, ins);
    return ins->result;
}
// A string literal's bytes — result is *u8 pointing at static storage.
// The array a module constant table IS: an IR_ALLOCA of its type that names the static object,
// so it is an array of known length to every analysis, owns nothing, and is never stored to.
IrValue *ir_data_array(IrFunc *f, IrBlock *b, IrData *d) {
    IrType *pt = ir_type_new(f->arena, IRT_PTR); pt->elem = d->type->elem;
    IrInstr *ins = ir_instr(f, IR_ALLOCA, pt, 0);
    ins->aux.alloca_ty = d->type;
    ins->data = d;
    ins->result->owns = false;
    ir_emit(b, ins);
    return ins->result;
}
IrValue *ir_str_const(IrFunc *f, IrBlock *b, const char *bytes, int32_t len) {
    IrType *pt = ir_type_new(f->arena, IRT_PTR); pt->elem = ir_type_int(f->arena, 8, false);
    IrInstr *ins = ir_instr(f, IR_STR_CONST, pt, 0);
    ins->aux.str.bytes = bytes; ins->aux.str.len = len;
    ir_emit(b, ins);
    return ins->result;
}
// Build a slice value {data, len} — for array→slice decay and sub-slicing.
IrValue *ir_make_slice(IrFunc *f, IrBlock *b, IrValue *data, IrValue *len, IrType *elem) {
    IrType *st = ir_type_new(f->arena, IRT_SLICE); st->elem = elem;
    IrInstr *ins = ir_instr(f, IR_MAKE_SLICE, st, 2);
    ins->operands[0] = data; ins->operands[1] = len;
    ir_emit(b, ins);
    return ins->result;
}
// Construct a struct value from its fields, in declaration order.
IrValue *ir_struct_new(IrFunc *f, IrBlock *b, IrType *sty, IrValue **fields, int n) {
    IrInstr *ins = ir_instr(f, IR_STRUCT_NEW, sty, n);
    for (int i=0;i<n;i++) ins->operands[i] = fields[i];
    ir_emit(b, ins);   // the struct's name lives on the result type (sty->sname)
    return ins->result;
}
// ── sum types (local/internal/design/ir_sum_types.md) ────────────────────────
// Construct variant `k` of `sty` from its payload fields (n may be 0).
IrValue *ir_sum_new(IrFunc *f, IrBlock *b, IrType *sty, int k, IrValue **payload, int n) {
    IrInstr *ins = ir_instr(f, IR_SUM_NEW, sty, n);
    for (int i=0;i<n;i++) ins->operands[i] = payload[i];
    ins->aux.sum.variant = k; ins->aux.sum.field = 0;
    ir_emit(b, ins);
    return ins->result;
}
// The discriminant of a sum VALUE, as a plain integer the numeric domain can track.
IrValue *ir_seq_eq(IrFunc *f, IrBlock *b, IrValue *x, IrValue *y, IrType *boolt) {
    IrInstr *ins = ir_instr(f, IR_SEQ_EQ, boolt, 2);
    ins->operands[0]=x; ins->operands[1]=y; ir_emit(b, ins); return ins->result;
}
IrValue *ir_sum_tag(IrFunc *f, IrBlock *b, IrValue *sum) {
    IrInstr *ins = ir_instr(f, IR_SUM_TAG, ir_type_int(f->arena, 32, true), 1);
    ins->operands[0] = sum;
    ir_emit(b, ins);
    return ins->result;
}
// Payload field `fi` of variant `k`. Well-defined only where the tag is known to be k —
// the CFG establishes that, so this carries no check of its own.
IrValue *ir_sum_payload(IrFunc *f, IrBlock *b, IrValue *sum, int k, int fi, IrType *fty) {
    IrInstr *ins = ir_instr(f, IR_SUM_PAYLOAD, fty, 1);
    ins->operands[0] = sum;
    ins->aux.sum.variant = k; ins->aux.sum.field = fi;
    ir_emit(b, ins);
    return ins->result;
}

// Address of struct field #idx (base is the struct's address).
// A DYNAMIC frame allocation: `count` elements of `elem`. The result is the base pointer,
// typed like every other array base in this model.
IrValue *ir_alloca_dyn(IrFunc *f, IrBlock *b, IrType *elem, IrValue *count) {
    IrType *pt = ir_type_new(f->arena, IRT_PTR); pt->elem = elem;
    IrInstr *ins = ir_instr(f, IR_ALLOCA, pt, 1);
    ins->operands[0] = count; ins->aux.alloca_ty = elem;
    ir_emit(b, ins);
    return ins->result;
}
IrValue *ir_field_ptr(IrFunc *f, IrBlock *b, IrValue *base, int idx, IrType *fty) {
    // An ARRAY field DECAYS, exactly as an array alloca does — the uniform pointer model this
    // IR uses everywhere else. Typing it `*[N]T` instead produced `int32_t**` in the emitted C
    // for a value that is really `int32_t[4]` inside the struct, and the load that followed
    // read a pointer out of the array's first two elements: a segfault, not a type error.
    if (fty && fty->kind == IRT_ARRAY) {
        IrInstr *ai = ir_instr(f, IR_FIELD_PTR, fty, 1);
        ai->operands[0] = base; ai->aux.field_idx = idx;
        ir_emit(b, ai);
        return ai->result;
    }
    IrType *pt = ir_type_new(f->arena, IRT_PTR); pt->elem = fty;
    IrInstr *ins = ir_instr(f, IR_FIELD_PTR, pt, 1);
    ins->operands[0] = base; ins->aux.field_idx = idx;
    ir_emit(b, ins);
    return ins->result;
}
IrValue *ir_vec_movemask(IrFunc *f, IrBlock *b, IrValue *v, IrType *t) {
    IrInstr *ins = ir_instr(f, IR_VEC_MOVEMASK, t, 1);
    ins->operands[0] = v;
    ir_emit(b, ins);
    return ins->result;
}
IrValue *ir_vec_shuffle(IrFunc *f, IrBlock *b, IrValue *tbl, IrValue *idx) {
    IrInstr *ins = ir_instr(f, IR_VEC_SHUFFLE, tbl->type, 2);
    ins->operands[0] = tbl; ins->operands[1] = idx;
    ir_emit(b, ins);
    return ins->result;
}
IrValue *ir_elem_ptr(IrFunc *f, IrBlock *b, IrValue *base, IrValue *idx, IrType *elem) {
    IrType *pt = ir_type_new(f->arena, IRT_PTR); pt->elem = elem;
    IrInstr *ins = ir_instr(f, IR_ELEM_PTR, pt, 2);
    ins->operands[0] = base; ins->operands[1] = idx;
    ins->aux.elem_width = 1;                 // an ordinary single-element access
    ir_emit(b, ins);
    return ins->result;
}
// A WIDE element access: the address is used for a read/write spanning `w` elements, so the
// obligation is `idx + w <= len`. A vector load is the motivating case; nothing about it is
// SIMD-specific (a memcpy-shaped bulk access is the same fact).
IrValue *ir_elem_ptr_wide(IrFunc *f, IrBlock *b, IrValue *base, IrValue *idx, IrType *elem, int w) {
    IrValue *p = ir_elem_ptr(f, b, base, idx, elem);
    if (b->instrs_tail) b->instrs_tail->aux.elem_width = w > 0 ? w : 1;
    return p;
}

// ── terminators ──────────────────────────────────────────────────────────────
void ir_set_br(IrBlock *b, IrBlock *target) {
    b->term.kind = IR_TERM_BR; b->term.a = target;
}
void ir_set_br_cond(IrBlock *b, IrValue *cond, IrBlock *t, IrBlock *e) {
    b->term.kind = IR_TERM_BR_COND; b->term.cond = cond; b->term.a = t; b->term.b = e; b->term.hint = 0;
    // A loop's header ends here, and a finding about the loop (E011, E082) is placed at it when
    // its condition has no placed instruction (`while 1`: a constant), I.68.
    b->term.line = ir_cur_line; b->term.col = ir_cur_col;
}
void ir_set_ret(IrBlock *b, IrValue *v /*NULL for unit*/) {
    b->term.kind = IR_TERM_RET; b->term.cond = v;
    b->term.line = ir_cur_line; b->term.col = ir_cur_col;
}
void ir_set_unreachable(IrBlock *b) { b->term.kind = IR_TERM_UNREACHABLE; }
// No arm of an exhaustive `case` matched: unreachable, unless C may have made the value (ir_settle_strays).
void ir_set_no_arm(IrBlock *b, IrBlock *last, const IrType *ty) { ir_set_unreachable(b); b->stray = last; b->stray_ty = ty; }

// ── functions ────────────────────────────────────────────────────────────────
IrFunc *ir_func_new(Arena *a, IrName *name, IrType *ret, IrFuncKind kind) {
    IrFunc *f = arena_push_aligned(a, IrFunc);
    memset(f, 0, sizeof *f);
    f->arena = a; f->name = name; f->ret_type = ret; f->kind = kind;
    f->entry = ir_new_block(f);
    return f;
}
IrValue *ir_add_param(IrFunc *f, IrType *t, IrName *src_name) {
    IrValue *v = ir_new_value(f, t);
    v->src_name = src_name;
    IrParam *p = arena_push_aligned(f->arena, IrParam);
    p->value = v; p->is_var = false; p->next = NULL;
    if (!f->params) f->params = p;
    else { IrParam *q = f->params; while (q->next) q = q->next; q->next = p; }
    return v;
}
static void ir_param_set_var(IrFunc *f, const IrValue *v) {
    for (IrParam *p = f->params; p; p = p->next) if (p->value == v) p->is_var = true;
}

// ── CFG finalize: fill each block's predecessor edges + loop-header flags ─────
static void ir_add_pred(IrFunc *f, IrBlock *to, IrBlock *from) {
    if (!to) return;
    IrEdge *e = arena_push_aligned(f->arena, IrEdge);
    e->block = from; e->next = to->preds; to->preds = e;
}
void ir_finalize_cfg(IrFunc *f) {
    for (IrBlock *b = f->blocks; b; b = b->next) {
        switch (b->term.kind) {
            case IR_TERM_BR:      ir_add_pred(f, b->term.a, b); break;
            case IR_TERM_BR_COND: ir_add_pred(f, b->term.a, b); ir_add_pred(f, b->term.b, b); break;
            case IR_TERM_SWITCH:
                // ★ THE CFG HAS NO SWITCH, AND THAT IS CHECKED HERE (I.207). Lowering never builds
                // one, and the analyses rely on it without saying so: definite_init, linearity and
                // borrow keep three successors (a default and two cases), so a third case's block
                // would never be visited and its errors never reported; vra_succs has no switch arm
                // at all. Every function passes here, so a lowering that starts emitting switches
                // stops at this line, not in a silently weakened analysis.
                fprintf(stderr, "internal error: a switch terminator in '%.*s' (bb%d): the analyses "
                        "assume the CFG has none\n", (int)f->name->length, f->name->name, (int)b->id);
                exit(70);
            case IR_TERM_RET:
            case IR_TERM_UNREACHABLE:
                break;
        }
    }
    // ★ A loop header is the target of a DFS BACK EDGE — an edge into a block that is still
    // on the search stack. It used to be "a later block branches to it", justified as
    // "sufficient for the structured CFGs lowering produces", and that stopped being true the
    // moment `case` and `try` began allocating their JOIN block before their arm blocks: the
    // arms have higher ids, so every match join looked like a loop header. Two consequences,
    // both silent — the numeric domain WIDENED at every match join, throwing away everything
    // it knew there, and the termination consumer demanded a decreasing measure for a loop
    // that does not exist (sixteen corpus programs with no loop in them at all were rejected
    // as non-terminating). Block ids are an ALLOCATION order, not a control-flow one; only
    // the traversal knows which edges go backwards.
    int nb = f->next_block_id > 0 ? f->next_block_id : 1;
    unsigned char *colour = calloc((size_t)nb, 1);      // 0 white, 1 grey (on the stack), 2 done
    IrBlock **stack = malloc((size_t)nb * sizeof(IrBlock*));
    int *succ_i = calloc((size_t)nb, sizeof(int));
    if (colour && stack && succ_i && f->entry) {
        int sp = 0;
        stack[sp++] = f->entry; colour[f->entry->id] = 1;
        while (sp > 0) {
            IrBlock *u = stack[sp-1];
            IrBlock *sv[2 + 64]; int ns = 0;            // this block's successors, in order
            switch (u->term.kind) {
                case IR_TERM_BR:      if (u->term.a) sv[ns++] = u->term.a; break;
                case IR_TERM_BR_COND:
                    if (u->term.a) sv[ns++] = u->term.a;
                    if (u->term.b) sv[ns++] = u->term.b;
                    break;
                case IR_TERM_SWITCH:
                    if (u->term.a) sv[ns++] = u->term.a;
                    for (IrSwitchCase *c = u->term.cases; c && ns < 66; c = c->next)
                        if (c->target) sv[ns++] = c->target;
                    break;
                default: break;
            }
            int k = succ_i[u->id]++;
            if (k >= ns) { colour[u->id] = 2; sp--; continue; }
            IrBlock *nx = sv[k];
            if (nx->id < 0 || nx->id >= nb) continue;
            if      (colour[nx->id] == 1) nx->is_loop_header = true;      // ← the back edge
            else if (colour[nx->id] == 0) { colour[nx->id] = 1; stack[sp++] = nx; }
        }
    }
    free(colour); free(stack); free(succ_i);
}

#endif // LAIN_IR_BUILD_H
