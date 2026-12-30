// verify.h — the TYPING judgement of the IR, checked after lowering and before the C backend (tv1).
//
// Every instruction's operands must have the IrTypes its opcode requires, and its result the type
// the opcode gives: an address operand is a pointer to the type accessed through it, a store's
// value is the place's type, a call's arguments are its callee's parameter types (a `var` or shared
// aggregate parameter is a pointer, so the argument must be one), a return carries a value exactly
// when the function has a result, of that type; a branch condition is a bool or an integer.
// Nothing else in the compiler checks this: the front end's types are checked on the AST, and
// lowering is trusted to carry them over. Holes 31, 32, 34 and 35 (2026-12-21) were lowering
// emitting a value of the wrong type (an address for an integer, an integer for an address, no
// value for a result); each reached C as one gcc warning. A violation here is a compiler bug: an
// internal error, exit 70, naming the function, the instruction and both types.
//
// The rules are written once, as the typing half of the IR model (local/internal/design/
// ownership_certificates.md, the IR model the Lean development will state): tv_rule() is the
// judgement, instruction by instruction; tv_same() is type equality. Refinements, linearity and
// ownership marks are not types here (other checks own them); a pointer's pointee is.
#ifndef LAIN_IR_VERIFY_H
#define LAIN_IR_VERIFY_H
#include "ir.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ── types: printing and equality ─────────────────────────────────────────────────────────────
static void tv_put(char *b, size_t cap, size_t *n, const char *s) {
    while (*s && *n + 1 < cap) b[(*n)++] = *s++;
    b[*n < cap ? *n : cap - 1] = 0;
}
static void tv_fmt(const IrType *t, char *b, size_t cap, size_t *n, int d) {
    char tmp[48];
    if (!t) { tv_put(b, cap, n, "void"); return; }
    if (d > 4) { tv_put(b, cap, n, "…"); return; }
    switch (t->kind) {
        case IRT_INT: snprintf(tmp, sizeof tmp, "%c%d", t->is_signed ? 'i' : 'u', t->bits); tv_put(b, cap, n, tmp); return;
        case IRT_BOOL: tv_put(b, cap, n, "bool"); return;
        case IRT_FLOAT: snprintf(tmp, sizeof tmp, "f%d", t->float_bits); tv_put(b, cap, n, tmp); return;
        case IRT_ZINT: tv_put(b, cap, n, "zint"); return;
        case IRT_UNIT: tv_put(b, cap, n, "unit"); return;
        case IRT_NEVER: tv_put(b, cap, n, "never"); return;
        case IRT_FUNC: tv_put(b, cap, n, "func -> "); tv_fmt(t->elem, b, cap, n, d + 1); return;
        case IRT_PTR: tv_put(b, cap, n, t->ptr_mut ? "*var " : "*"); tv_fmt(t->elem, b, cap, n, d + 1); return;
        case IRT_SLICE: tv_fmt(t->elem, b, cap, n, d + 1); tv_put(b, cap, n, t->sentinel ? "[:0]" : "[]"); return;
        case IRT_ARRAY: tv_fmt(t->elem, b, cap, n, d + 1); snprintf(tmp, sizeof tmp, "[%lld]", (long long)t->array_len); tv_put(b, cap, n, tmp); return;
        case IRT_VECTOR: snprintf(tmp, sizeof tmp, "vec%lld<", (long long)t->array_len); tv_put(b, cap, n, tmp);
                         tv_fmt(t->elem, b, cap, n, d + 1); tv_put(b, cap, n, ">"); return;
        case IRT_STRUCT: case IRT_SUM:
            tv_put(b, cap, n, t->kind == IRT_SUM ? "sum " : "struct ");
            if (t->sname) { snprintf(tmp, sizeof tmp, "%.*s", (int)(t->sname->length < 40 ? t->sname->length : 40), t->sname->name); tv_put(b, cap, n, tmp); }
            else { snprintf(tmp, sizeof tmp, "{%d}", t->n_fields); tv_put(b, cap, n, tmp); }
            return;
    }
    tv_put(b, cap, n, "?");
}
static const char *tv_str(const IrType *t, char *b, size_t cap) { size_t n = 0; b[0] = 0; tv_fmt(t, b, cap, &n, 0); return b; }

// `*void`: lowering spells it a pointer with no pointee, or with a unit one. It converts to and
// from any pointer, as in C (an extern's `ptr *void` takes any address).
static bool tv_voidptr(const IrType *t) { return t && t->kind == IRT_PTR && (!t->elem || t->elem->kind == IRT_UNIT); }

// Type equality: the same kind, the same pointee, element and length, the same named aggregate. A
// refinement is a fact about the value, not its type. INTEGER WIDTH is not compared (yet): lowering
// leaves integer conversions to C (an i32 literal stored into a u8, `a + b` of an i32 and an i33,
// measured over the corpus), so at the top level any integer matches any integer, as C converts
// them. Below a pointer or inside an aggregate the widths must agree: C converts no pointee.
// LAIN_TV=report-width also compares widths at the top level (a measurement of those sites).
static bool tv_width;
// ── PENDING CLASSES ─────────────────────────────────────────────────────────────
// A class of violation that the lowering still produces, while the fix that removes it has not
// landed, is not checked: its rule is off until that fix's link turns it on here (0 -> 1), and so
// makes it fatal. LAIN_TV_<CLASS>=1 turns a class on before (a census), =0 turns it off after.
#define TV_ON_AGG  0      // aggregates are values, addresses are pointers: the aggregate lowering
#define TV_ON_NULL 0      // a `*T` is never null: the front end's null idiom removed
#define TV_ON_COND 0      // a branch on a bool or an integer only: the condition checks
#define TV_ON_OPW  0      // an integer operation's operands reach its type unchanged
static bool tv_class(const char *env, bool dflt) {
    const char *v = getenv(env);
    return v && *v ? strcmp(v, "0") != 0 : dflt;
}
// AGGREGATES ARE VALUES, ADDRESSES ARE POINTERS (av2, lean_model 1.1c). LAIN_TV_AGG=1
// checks the strict rules: no exception lets an aggregate value stand for its address, an array
// slot is a pointer to the array, and a Lain function's aggregate parameter is an address. Until
// av2's lowering lands these flag today's conventions, so they run only on request (a census).
static bool tv_agg;
// NON-NULL POINTERS (hole 51, decided 12-22): a `*T` is never null. Only `*T | none` holds zero, as
// its niche, and a zero pointer exists only where an unchecked cast (inside `unsafe`) made one.
// LAIN_TV_NULL=1, or TV_ON_NULL once the front end stops lowering the safe-code null idiom
// (`var p *T = 0`) to an integer 0 stored as a pointer.
static bool tv_null;
// CONDITIONS (spec 07): a branch is on a bool, or on an integer (non-zero is true). A float, a
// pointer, a slice or a struct as a condition is the front end's to refuse; LAIN_TV_COND=1, or
// TV_ON_COND, checks it here.
static bool tv_cond;
// OPERATIONS COMPUTE AT THEIR OWN TYPE (hole 55). An integer operation's operands, and the two
// sides of a comparison, reach its type with their values unchanged: the same type, a constant
// that fits it, or a widening that holds every value of the operand's type (the C backend casts
// a narrower operand up, ir_arith_operand_c). Any other change is a conversion nobody states: C's
// arithmetic conversions decide it, and the analyses read another number. `x >> 1` with x an i64
// alias was typed i32, and C truncated. This constrains the OPERATION, not a slot: any integer
// still meets any integer slot (the store, argument, return, field, lane or conversion owes the
// fit). The shift count is any integer, as in C. LAIN_TV_OPW=1, or TV_ON_OPW.
static bool tv_opw;
static bool tv_aggregate(const IrType *t) {
    return t && (t->kind == IRT_ARRAY || t->kind == IRT_STRUCT || t->kind == IRT_SUM);
}
static bool tv_same(const IrType *a, const IrType *b, int d) {
    if (a == b) return true;
    if (!a || !b || d > 8) return !a && !b;
    if (a->kind != b->kind) return false;
    switch (a->kind) {
        case IRT_INT: return (d == 0 && !tv_width) || (a->bits == b->bits && a->is_signed == b->is_signed);
        case IRT_FLOAT: return a->float_bits == b->float_bits;   // exact at every depth (hole 43)
        case IRT_BOOL: case IRT_UNIT: case IRT_NEVER: case IRT_ZINT: return true;
        case IRT_PTR: return tv_voidptr(a) || tv_voidptr(b) || tv_same(a->elem, b->elem, d + 1);
        case IRT_SLICE: return tv_same(a->elem, b->elem, d + 1);
        case IRT_ARRAY: return a->array_len == b->array_len && tv_same(a->elem, b->elem, d + 1);
        // a vector's lanes are values: compared as a top-level number (C converts lane-wise)
        case IRT_VECTOR: return a->array_len == b->array_len && tv_same(a->elem, b->elem, 0);
        case IRT_FUNC: {                   // a function returning nothing: no type, or unit
            const IrType *ra = a->elem && a->elem->kind == IRT_UNIT ? NULL : a->elem, *rb = b->elem && b->elem->kind == IRT_UNIT ? NULL : b->elem;
            return tv_same(ra, rb, d + 1);
        }
        case IRT_STRUCT: case IRT_SUM:
            if (a->sname && b->sname)
                return a->sname->length == b->sname->length && memcmp(a->sname->name, b->sname->name, (size_t)a->sname->length) == 0;
            if (a->n_fields != b->n_fields) return false;
            for (int i = 0; i < a->n_fields; i++)
                if (!tv_same(a->fields ? a->fields[i] : NULL, b->fields ? b->fields[i] : NULL, d + 1)) return false;
            return true;
    }
    return false;
}
static bool tv_kind(const IrValue *v, IrTypeKind k) { return v && v->type && v->type->kind == k; }
static bool tv_int(const IrValue *v) { return v && v->type && (v->type->kind == IRT_INT || v->type->kind == IRT_ZINT); }
static bool tv_numeric(const IrType *t) {
    return t && (t->kind == IRT_INT || t->kind == IRT_FLOAT || t->kind == IRT_ZINT || t->kind == IRT_BOOL || t->kind == IRT_VECTOR);
}

// ── the report ─────────────────────────────────────────────────────────────────────────────────
typedef struct {
    const IrFunc *f, *mod;
    int nbad;                 // violations found
    bool report_only;         // LAIN_TV=report: print every violation, refuse nothing (measurement)
    const IrInstr **def;      // each value's defining instruction (NULL: a parameter)
    int32_t nv;
    int nnarrow;              // LAIN_TV=report-width: implicit narrowings seen
} TvCtx;
static const char *tv_opname(IrOp op);
static const char *tv_last_rule;     // the last rule broken (src/tools/test_ir_verify.c reads it)
static void tv_fail(TvCtx *T, const IrInstr *x, isize line, const char *rule, const char *what, const IrType *want, const IrType *got) {
    T->nbad++;
    tv_last_rule = rule;
    if (T->nbad > 20 && !T->report_only) return;
    char w[160], g[160];
    const IrFunc *f = T->f;
    fprintf(stderr, "%s: %s in %.*s, %s%s at line %ld: %s (expected %s, got %s)\n",
            T->report_only ? "ir-verify" : "internal error: ir type check", rule,
            f->name ? (int)f->name->length : 1, f->name ? f->name->name : "?",
            x ? tv_opname(x->op) : strcmp(rule, "TV-AGG-PARAM") == 0 ? "a parameter"
              : strcmp(rule, "TV-BRANCH") == 0 ? "branch" : strcmp(rule, "TV-SWITCH") == 0 ? "switch" : "return",
            x && x->result ? "" : "",
            (long)(x ? x->line : line), what,
            tv_str(want, w, sizeof w), tv_str(got, g, sizeof g));
}
#define TV_NEED(cond, rule, what, want, got) do { if (!(cond)) { tv_fail(T, x, 0, rule, what, want, got); return; } } while (0)
static const IrType *tv_t(const IrValue *v) { return v ? v->type : NULL; }
static const IrInstr *tv_def(const TvCtx *T, const IrValue *v) {
    return (v && v->id >= 0 && v->id < T->nv) ? T->def[v->id] : NULL;
}
static bool tv_const(const TvCtx *T, const IrValue *v, int64_t *imm) {
    const IrInstr *d = tv_def(T, v);
    if (!d || d->op != IR_CONST || !v->type || (v->type->kind != IRT_INT && v->type->kind != IRT_BOOL)) return false;
    *imm = d->aux.imm; return true;
}
// Does integer type w hold every value of integer type v (a WIDENING: lossless, always accepted)?
static bool tv_widens(const IrType *v, const IrType *w) {
    if (v->is_signed == w->is_signed) return w->bits >= v->bits;
    return !v->is_signed && w->bits > v->bits;            // unsigned into a wider signed
}
// The value judgement: may value v stand where type `want` is required? Its type is `want`
// (tv_same), or one of the conversions lowering leaves to C, each named here:
//   NULL       the integer constant 0 where a pointer is required (`var p *T = 0`);
//   WIDENING   an integer into an integer type that holds all its values, a float into a wider
//              float, an integer constant into a float that represents it exactly (`x * 2` on
//              f32): lossless, accepted;
//   INTEGERS   any integer value meets any integer slot: the fit is an OBLIGATION, not a typing
//              fact. Values keep their own width; the store, argument, return, field,
//              lane or conversion into a narrower or differently signed slot owes the proof that
//              it fits (E086). LAIN_TV=report-width prints each such site, with whether it is a
//              constant that fits, a constant that does not, or a computed value.
// A FLOAT is never narrowed implicitly: an f64 where an f32 is required is ill-typed, because C
// rounds at the conversion and every reader of the IR keeps the unrounded value (hole 43: an f64
// literal stored into an f32 cell made the judge prove an index from 3.99999999 where C held
// 4.0). The same holds for an integer constant a float does not represent (16777217 into f32).
static bool tv_int_exact_in(int64_t k, int bits) {
    if (bits == 32) { float f = (float)k; return f >= -9.2e18f && f <= 9.2e18f && (int64_t)f == k; }
    double g = (double)k; return g >= -9.2e18 && g <= 9.2e18 && (int64_t)g == k;
}
static bool tv_fits(TvCtx *T, const IrInstr *x, const IrType *want, const IrValue *v) {
    if (!v || !v->type || !want) return false;
    const IrType *t = v->type;
    int64_t k;
    const IrInstr *dv = tv_def(T, v);
    if (dv && dv->op == IR_OPAQUE) return true;     // an unmodelled value: its type is a placeholder, refused before C
    // A SENTINEL slice is a claim the judge reads (index len holds 0, PE.16): a plain slice may not
    // stand where one is required, while a sentinel slice may fill a plain slot.
    if (want->kind == IRT_SLICE && want->sentinel && t->kind == IRT_SLICE && !t->sentinel) return false;
    if (!tv_null && want->kind == IRT_PTR && tv_const(T, v, &k) && k == 0) return true;   // NULL (until nl1)
    if (want->kind == IRT_FLOAT && t->kind == IRT_INT && tv_const(T, v, &k))     // a literal promoted, if exact
        return tv_int_exact_in(k, want->float_bits);
    if (want->kind == IRT_FLOAT && t->kind == IRT_FLOAT) return want->float_bits >= t->float_bits;
    bool ints = want->kind == IRT_INT && t->kind == IRT_INT;
    if (ints) {
        bool widen = tv_widens(t, want);
        if (!widen && tv_width) {
            T->nnarrow++;
            char w[64], g[64];
            const char *cls = "a computed value";
            if (ints && tv_const(T, v, &k)) {
                int64_t lo, hi;
                bool fit = want->bits >= 64 ? (want->is_signed || k >= 0)
                         : want->is_signed ? (k >= -((int64_t)1 << (want->bits - 1)) && k < ((int64_t)1 << (want->bits - 1)))
                         : (k >= 0 && k < ((int64_t)1 << want->bits));
                (void)lo; (void)hi;
                cls = fit ? "a constant that fits" : "a CONSTANT THAT DOES NOT FIT";
            }
            const IrFunc *f = T->f;
            fprintf(stderr, "ir-verify: TV-NARROW in %.*s, %s at line %ld: %s (to %s, from %s)\n",
                    f->name ? (int)f->name->length : 1, f->name ? f->name->name : "?", x ? tv_opname(x->op) : "return",
                    (long)(x ? x->line : 0), cls, tv_str(want, w, sizeof w), tv_str(t, g, sizeof g));
        }
        return true;
    }
    return tv_same(want, t, 0);
}

static const IrFunc *tv_callee(const TvCtx *T, const IrName *n) {
    if (!n) return NULL;
    for (const IrFunc *g = T->mod; g; g = g->next)
        if (g->name && g->name->length == n->length && memcmp(g->name->name, n->name, (size_t)n->length) == 0) return g;
    return NULL;
}

static bool tv_int_fits_const(int64_t k, const IrType *t) {
    if (t->bits >= 64) return t->is_signed || k >= 0;
    if (t->is_signed) return k >= -((int64_t)1 << (t->bits - 1)) && k < ((int64_t)1 << (t->bits - 1));
    return k >= 0 && k < ((int64_t)1 << t->bits);
}
// Operand `o` of an operation of type `t` (a vector's lane type for a scalar splat).
static bool tv_opw_ok(const TvCtx *T, const IrType *t, const IrValue *o) {
    if (!tv_opw || !t || !o || !o->type) return true;
    const IrType *ot = o->type;
    if (t->kind == IRT_VECTOR && ot->kind == IRT_VECTOR) { t = t->elem; ot = ot->elem; }
    else if (t->kind == IRT_VECTOR) t = t->elem;
    if (!t || !ot || t->kind != IRT_INT || ot->kind != IRT_INT) return true;
    if (ot->bits == t->bits && ot->is_signed == t->is_signed) return true;
    int64_t k;
    if (tv_const(T, o, &k)) return tv_int_fits_const(k, t);
    return tv_widens(ot, t);
}
// Today's slot convention (until the aggregate lowering, TV_ON_AGG): an array local's slot is typed
// as a pointer to its first element. Read whole, it gives the array the alloca holds. A field's address
// and a parameter's have the array's own type: a whole one is read and written there too.
static bool tv_array_place(const TvCtx *T, const IrValue *a, const IrType *t) {
    if (!t || t->kind != IRT_ARRAY || !a || !a->type || a->type->kind != IRT_ARRAY || !tv_same(a->type, t, 0)) return false;
    const IrInstr *d = tv_def(T, a);
    if (d) return d->op == IR_FIELD_PTR;
    for (const IrParam *pp = T->f->params; pp; pp = pp->next) if (pp->value == a) return true;
    return false;
}
static bool tv_slot_array(const TvCtx *T, const IrValue *a, const IrType *t) {
    const IrInstr *d = tv_def(T, a);
    return t && t->kind == IRT_ARRAY && d && d->op == IR_ALLOCA && d->aux.alloca_ty &&
           tv_same(d->aux.alloca_ty, t, 0) && a->type && tv_same(a->type->elem, t->elem, 0);
}
// ── the judgement, one instruction ─────────────────────────────────────────────────────────────
// ── TV-REFINED (rf2): who may give a value of a REFINED integer type ─────────────────────────────
// The generator states of every value that it is in its type, ends and excluded value (gen.h, jb_type). So whatever gives such a
// value must establish it, and only four instructions do: a CHECKED cast from an integer, which owes both ends and the excluded value;
// a load of a place of that very refinement, since every store into it owed them; a call of a function that returns it, since each
// `return` did; and a payload of a field of it, since the constructor did. A constant is read by its value and nothing is stated of
// its type (a `!= 0` owed of a `Pos` writes the 0 as a Pos). Arithmetic, a wrapping or a saturating cast, a bit count owe a WIDTH, or nothing: a refined result there would be a fact nobody proved. A vector's
// lanes have no refinement, and no vector is stored over refined elements: nothing is known of a lane.
static void tv_refined_rule(TvCtx *T, const IrInstr *x) {
    const IrValue *a = x->n_operands >= 1 ? x->operands[0] : NULL;
    const IrType *t = tv_t(x->result), *from = NULL;
    if (x->op == IR_STORE && x->n_operands >= 2 && a && a->type && a->type->kind == IRT_PTR) {
        const IrType *vt = tv_t(x->operands[1]);
        TV_NEED(!(vt && vt->kind == IRT_VECTOR && ir_is_refined(a->type->elem)), "TV-REFINED", "a vector stored over elements of a refined type", a->type->elem, vt);
    }
    TV_NEED(!(t && t->kind == IRT_VECTOR && ir_is_refined(t->elem)), "TV-REFINED", "a vector whose lanes are of a refined type", NULL, t);
    if (!ir_is_refined(t)) return;
    switch (x->op) {
        case IR_CONST: return;                                 // read by its value: nothing is stated of its type
        case IR_OPAQUE: return;                                // an unmodelled value: refused before C, with its own message
        case IR_CAST:
            TV_NEED(x->wrap == IR_WRAP_CHECK && a && a->type && (a->type->kind == IRT_INT || a->type->kind == IRT_BOOL), "TV-REFINED",
                    "a cast to a refined type that is not a checked one from an integer", t, tv_t(a));
            return;
        case IR_LOAD: from = a && a->type && a->type->kind == IRT_PTR ? a->type->elem : NULL; break;
        case IR_CALL:
            if (x->aux.callee) { const IrFunc *g = tv_callee(T, x->aux.callee); from = g ? g->ret_type : NULL; }
            else {
                const IrType *ft = tv_t(a); if (ft && ft->kind == IRT_PTR) ft = ft->elem;
                from = ft && ft->kind == IRT_FUNC ? ft->elem : NULL;
            }
            break;
        case IR_SUM_PAYLOAD: {
            const IrType *s = tv_t(a); int v = x->aux.sum.variant, fi = x->aux.sum.field;
            const IrType *pt = s && s->kind == IRT_SUM && s->fields && v >= 0 && v < s->n_fields ? s->fields[v] : NULL;
            from = pt && pt->kind == IRT_STRUCT ? (fi >= 0 && fi < pt->n_fields && pt->fields ? pt->fields[fi] : NULL) : pt;
            break;
        }
        default: tv_fail(T, x, 0, "TV-REFINED", "a result of a refined type that nothing establishes", t, NULL); return;
    }
    TV_NEED(ir_same_refinement(from, t), "TV-REFINED", "a value read at a refinement its source does not have", t, from);
}
// ── TV-SENTINEL (ts1): who may give a slice of type `T[:0]` ───────────────────────────────────────
// The generator states of an element of such a slice that at index len it is 0 (gen.h, jg_sentinel_elem). So the 0 is put there by
// what MAKES the slice, and tv_fits lets no plain slice stand where one is required. Two instructions' operands show it: the bytes of
// a string literal, whole (its C literal ends in a 0), and the writable copy of one, an array of exactly len + 1 whose last element
// this block set to a constant 0 before. A load, a call and a payload read it at the type their source has.
static bool tv_sent_made(const TvCtx *T, const IrInstr *x) {
    const IrInstr *d = tv_def(T, x->operands[0]);
    int64_t n, k, z;
    if (!d || !tv_const(T, x->operands[1], &n) || n < 0) return false;
    if (d->op == IR_STR_CONST) return n == d->aux.str.len;
    if (d->op != IR_ALLOCA || d->data || d->n_operands || !d->aux.alloca_ty || d->aux.alloca_ty->kind != IRT_ARRAY ||
        (int64_t)d->aux.alloca_ty->array_len != n + 1) return false;
    for (const IrInstr *s = d->next; s && s != x; s = s->next) {
        const IrInstr *e = s->op == IR_STORE && s->n_operands >= 2 ? tv_def(T, s->operands[0]) : NULL;
        if (e && e->op == IR_ELEM_PTR && e->n_operands >= 2 && e->operands[0] == d->result &&
            tv_const(T, e->operands[1], &k) && k == n) return s->next == x || (s->next && s->next->op == IR_CONST && s->next->next == x) ? tv_const(T, s->operands[1], &z) && z == 0 : false;
    }
    return false;
}
static void tv_sentinel_rule(TvCtx *T, const IrInstr *x) {
    const IrValue *a = x->n_operands >= 1 ? x->operands[0] : NULL;
    const IrType *t = tv_t(x->result), *from = NULL;
    if (!t || t->kind != IRT_SLICE || !t->sentinel) return;
    switch (x->op) {
        case IR_OPAQUE: return;                                // refused before C
        case IR_MAKE_SLICE:
            TV_NEED(x->n_operands == 2 && tv_sent_made(T, x), "TV-SENTINEL", "a slice said to end in a 0 that nothing here puts there", NULL, t);
            return;
        case IR_LOAD: from = a && a->type && a->type->kind == IRT_PTR ? a->type->elem : NULL; break;
        case IR_CALL:
            if (x->aux.callee) { const IrFunc *g = tv_callee(T, x->aux.callee); from = g ? g->ret_type : NULL; }
            else {
                const IrType *ft = tv_t(a); if (ft && ft->kind == IRT_PTR) ft = ft->elem;
                from = ft && ft->kind == IRT_FUNC ? ft->elem : NULL;
            }
            break;
        case IR_SUM_PAYLOAD: {
            const IrType *s = tv_t(a); int v = x->aux.sum.variant, fi = x->aux.sum.field;
            const IrType *pt = s && s->kind == IRT_SUM && s->fields && v >= 0 && v < s->n_fields ? s->fields[v] : NULL;
            from = pt && pt->kind == IRT_STRUCT ? (fi >= 0 && fi < pt->n_fields && pt->fields ? pt->fields[fi] : NULL) : pt;
            break;
        }
        default: break;
    }
    TV_NEED(from && from->kind == IRT_SLICE && from->sentinel, "TV-SENTINEL", "a slice said to end in a 0 whose source does not say it", t, from);
}
// ── TV-FIELD (fi1): the relations of a struct's fields ─────────────────────────────────────────────
// `len <= cap` holds of every value of a struct: it is ASSUMED at a read of len, and that is safe only if every write that could break it was
// ASSERTED. Lowering does both; this reads the IR alone, against the relations written on the struct's type:
//   an ASSUME of the compiler's own says which contract states it (IrInstr.ct), and one of fields is a relation of that type between two fields
//     read from ONE place (`a[f()].len` was compared with another element's cap, h87);
//   a STRUCT_NEW is preceded, in its block, by the assert of each relation over its operands;
//   a STORE into a field by the assert of each relation the field is part of, over the value stored and the other field of the same place,
//     read with no write since;
//   the address of such a field goes to no `var` parameter.
static bool tvf_field(const TvCtx *T, const IrValue *v, const IrValue **base, int *f, const IrInstr **ld) {   // v is what a field of a place held
    const IrInstr *l = tv_def(T, v), *p = l && l->op == IR_LOAD && l->n_operands >= 1 ? tv_def(T, l->operands[0]) : NULL;
    if (!p || p->op != IR_FIELD_PTR || p->n_operands < 1) return false;
    *base = p->operands[0]; *f = p->aux.field_idx; *ld = l; return true;
}
static const IrType *tvf_struct(const IrValue *base) {
    const IrType *t = tv_t(base);
    if (t && t->kind == IRT_PTR) t = t->elem;
    return t && t->kind == IRT_STRUCT ? t : NULL;
}
// Is v the right-hand side of fact q, where field q->other has the value `whole` (from base when NULL)?
static bool tvf_side(const TvCtx *T, const IrType *st, const IrFieldFact *q, const IrValue *v, const IrValue *whole, const IrValue *base, const IrInstr **ld) {
    int64_t k; const IrValue *b; int f; const IrType *ot = q->other >= 0 && q->other < st->n_fields ? st->fields[q->other] : NULL;
    if (q->other < 0) return tv_const(T, v, &k) && k == q->k;
    if (q->len && ot && ot->kind == IRT_ARRAY) return tv_const(T, v, &k) && k == (int64_t)ot->array_len;
    if (q->len) { const IrInstr *l = tv_def(T, v); if (!l || l->op != IR_SLICE_LEN || l->n_operands < 1) return false; v = l->operands[0]; }
    if (whole) return v == whole;
    return tvf_field(T, v, &b, &f, ld) && b == base && f == q->other;
}
static bool tvf_left(const TvCtx *T, const IrFieldFact *q, const IrValue *v, const IrValue *whole, const IrValue *base, const IrInstr **ld) {
    const IrValue *b; int f;
    if (q->other < 0) { const IrInstr *l = tv_def(T, v); if (!l || l->op != IR_SLICE_LEN || l->n_operands < 1) return false; v = l->operands[0]; }
    if (whole) return v == whole;
    return tvf_field(T, v, &b, &f, ld) && b == base && f == q->f;
}
static bool tvf_quiet(const IrInstr *from, const IrInstr *to) {          // no write between: from's block, to included in it
    for (const IrInstr *i = from; i != to; i = i->next) if (!i || !ir_op_writes_nothing(i->op)) return false;
    return true;
}
// Does the block of x assert fact q before x, field q->f being `lv` and q->other `rv` (each NULL: what base holds)?
static bool tvf_asserted(const TvCtx *T, const IrBlock *b, const IrInstr *x, const IrType *st, const IrFieldFact *q, const IrValue *lv, const IrValue *rv, const IrValue *base) {
    for (const IrInstr *i = b->instrs; i && i != x; i = i->next) {
        const IrInstr *c = i->op == IR_ASSERT && i->n_operands >= 1 ? tv_def(T, i->operands[0]) : NULL, *l1 = NULL, *l2 = NULL;
        if (c && c->op == IR_ICMP && c->n_operands == 2 && (int)c->aux.cmp == q->cmp && tvf_left(T, q, c->operands[0], lv, base, &l1) &&
            tvf_side(T, st, q, c->operands[1], rv, base, &l2) && (!l1 || tvf_quiet(l1, x)) && (!l2 || tvf_quiet(l2, x))) return true;
    }
    return false;
}
static void tv_field_rule(TvCtx *T, const IrBlock *b, const IrInstr *x) {
    if (x->op == IR_ASSUME && x->aux.imm == 0) {
        TV_NEED(x->ct, "TV-FIELD", "an assumption of the compiler's own that names no contract", NULL, NULL);
        if (x->ct >> 24 != 7) return;
        const IrInstr *c = x->n_operands >= 1 ? tv_def(T, x->operands[0]) : NULL, *l1 = NULL, *l2 = NULL; const IrValue *base = NULL, *v; int f = -1;
        TV_NEED(c && c->op == IR_ICMP && c->n_operands == 2, "TV-FIELD", "a relation of fields that is no comparison", NULL, NULL);
        v = c->operands[0];
        const IrInstr *l = tv_def(T, v); if (l && l->op == IR_SLICE_LEN && l->n_operands >= 1) v = l->operands[0];
        TV_NEED(tvf_field(T, v, &base, &f, &l1), "TV-FIELD", "a relation of fields assumed of what no field held", NULL, NULL);
        const IrType *st = tvf_struct(base);
        for (int q = 0; st && q < st->n_facts; q++)
            if (st->facts[q].f == f && st->facts[q].cmp == (int)c->aux.cmp && tvf_left(T, &st->facts[q], c->operands[0], NULL, base, &l1) &&
                tvf_side(T, st, &st->facts[q], c->operands[1], NULL, base, &l2) && tvf_quiet(l1, x) && (!l2 || tvf_quiet(l2, x))) return;
        tv_fail(T, x, 0, "TV-FIELD", "a relation assumed that the struct's type does not state of this one place", st, NULL); return;
    }
    if (x->op == IR_STRUCT_NEW && x->result && x->result->type && x->result->type->kind == IRT_STRUCT) {
        const IrType *st = x->result->type;
        for (int q = 0; q < st->n_facts; q++) {
            const IrFieldFact *a = &st->facts[q];
            TV_NEED(a->f < x->n_operands && a->other < x->n_operands, "TV-FIELD", "a struct made without a field one of its relations names", st, NULL);
            TV_NEED(tvf_asserted(T, b, x, st, a, x->operands[a->f], a->other >= 0 ? x->operands[a->other] : NULL, NULL), "TV-FIELD",
                    "a struct made without the assert of a relation of its fields", st, NULL);
        }
        return;
    }
    if (x->op == IR_STORE && x->n_operands >= 2) {
        const IrInstr *p = tv_def(T, x->operands[0]); const IrType *st = p && p->op == IR_FIELD_PTR && p->n_operands >= 1 ? tvf_struct(p->operands[0]) : NULL;
        for (int q = 0; st && q < st->n_facts; q++) {
            const IrFieldFact *a = &st->facts[q]; int fi = p->aux.field_idx;
            if (a->f != fi && a->other != fi) continue;
            TV_NEED(tvf_asserted(T, b, x, st, a, a->f == fi ? x->operands[1] : NULL, a->other == fi ? x->operands[1] : NULL, p->operands[0]), "TV-FIELD",
                    "a field stored without the assert of a relation it is part of", st, NULL);
        }
        return;
    }
    if (x->op != IR_CALL) return;
    const IrFunc *g = x->aux.callee ? tv_callee(T, x->aux.callee) : NULL; const IrParam *pp = g ? g->params : NULL;
    const IrType *ft = !x->aux.callee && x->n_operands >= 1 ? tv_t(x->operands[0]) : NULL;
    if (ft && ft->kind == IRT_PTR) ft = ft->elem;
    for (int k = x->aux.callee ? 0 : 1; k < x->n_operands; k++, pp = pp ? pp->next : NULL) {
        const IrInstr *p = tv_def(T, x->operands[k]); const IrType *st = p && p->op == IR_FIELD_PTR && p->n_operands >= 1 ? tvf_struct(p->operands[0]) : NULL;
        bool var = g ? pp && pp->is_var : !ft || ft->kind != IRT_FUNC || ir_fn_param_mode(ft, k - 1) == IR_PMODE_VAR;
        for (int q = 0; var && st && q < st->n_facts; q++) {
            const IrFieldFact *a = &st->facts[q]; int fi = p->aux.field_idx; const IrType *t = fi >= 0 && fi < st->n_fields ? st->fields[fi] : NULL;
            TV_NEED(!((a->f == fi || a->other == fi) && t && t->kind == IRT_INT), "TV-FIELD", "a field of a relation lent as `var`", st, NULL);
        }
    }
}
static void tv_rule(TvCtx *T, const IrInstr *x) {
    const IrValue *r = x->result;
    const IrValue *a = x->n_operands >= 1 ? x->operands[0] : NULL, *b = x->n_operands >= 2 ? x->operands[1] : NULL;
    for (int k = 0; k < x->n_operands; k++)
        TV_NEED(x->operands[k] && x->operands[k]->type, "TV-OPERAND", "an operand with no value or no type", NULL, NULL);
    switch (x->op) {
        case IR_LOAD:
            if (!tv_agg && r && tv_array_place(T, a, r->type)) return;
            TV_NEED(tv_kind(a, IRT_PTR), "TV-LOAD", "the address is not a pointer", NULL, tv_t(a));
            TV_NEED(r && (tv_voidptr(a->type) || tv_same(a->type->elem, r->type, 0) ||
                          (r->type->kind == IRT_VECTOR && tv_same(a->type->elem, r->type->elem, 0)) ||  // a wide load
                          (!tv_agg && tv_slot_array(T, a, r->type))),
                    "TV-LOAD", "the value loaded is not the pointee", a->type->elem, tv_t(r));
            return;
        case IR_STORE:
            if (tv_agg) {                       // the place's root: a parameter the callee may not write?
                const IrValue *w = a;
                for (int d = 0; w && d < 64; d++) {
                    const IrInstr *dw = tv_def(T, w);
                    if (!dw) break;
                    if ((dw->op == IR_FIELD_PTR || dw->op == IR_ELEM_PTR || dw->op == IR_CAST) && dw->n_operands >= 1) w = dw->operands[0];
                    else { w = NULL; break; }
                }
                bool par = false;
                for (const IrParam *pp = T->f->params; w && pp; pp = pp->next) par |= pp->value == w;
                TV_NEED(!(par && w->type && w->type->borrowed && !w->type->ptr_mut && !w->owns), "TV-AGG-RO",
                        "a store through a shared (read-only) parameter", NULL, w ? w->type : NULL);
            }
            if (!tv_agg && b && tv_array_place(T, a, b->type)) return;
            TV_NEED(tv_kind(a, IRT_PTR), "TV-STORE", "the place is not a pointer", NULL, tv_t(a));
            TV_NEED(b && (tv_voidptr(a->type) || tv_fits(T, x, a->type->elem, b) ||
                          (b->type->kind == IRT_VECTOR && tv_same(a->type->elem, b->type->elem, 0)) ||   // a wide store
                          (!tv_agg && tv_slot_array(T, a, b->type))),
                    "TV-STORE", "the value stored is not the place's type", a->type->elem, tv_t(b));
            return;
        case IR_ADD: case IR_SUB: case IR_MUL: case IR_SDIV: case IR_UDIV: case IR_SREM: case IR_UREM:
        case IR_AND: case IR_OR: case IR_XOR:
            TV_NEED(x->n_operands == 2 && r, "TV-ARITH", "two operands and a result", NULL, NULL);
            if (r->type && r->type->kind == IRT_PTR && (x->op == IR_ADD || x->op == IR_SUB)) {   // pointer arithmetic (unsafe)
                TV_NEED(tv_same(a->type, r->type, 0) && tv_int(b), "TV-ARITH", "pointer arithmetic is a pointer and an integer", r->type, a->type);
                return;
            }
            TV_NEED(tv_numeric(r->type), "TV-ARITH", "the result is not a number", NULL, r->type);
            for (int k = 0; k < 2; k++) {        // a vector operation takes a lane scalar as a splat
                const IrValue *o = x->operands[k];
                bool splat = r->type->kind == IRT_VECTOR && o->type->kind != IRT_VECTOR && tv_fits(T, x, r->type->elem, o);
                TV_NEED(splat || tv_fits(T, x, r->type, o), "TV-ARITH", k ? "the right operand is not the result's type" : "the left operand is not the result's type", r->type, o->type);
                TV_NEED(tv_opw_ok(T, r->type, o), "TV-OPW", k ? "the right operand does not reach the operation's type unchanged" : "the left operand does not reach the operation's type unchanged", r->type, o->type);
            }
            return;
        case IR_SHL: case IR_LSHR: case IR_ASHR:
            TV_NEED(x->n_operands == 2 && r && tv_same(a->type, r->type, 0), "TV-SHIFT", "the shifted value is not the result's type", tv_t(r), tv_t(a));
            TV_NEED(tv_int(b) || tv_kind(b, IRT_VECTOR), "TV-SHIFT", "the shift count is not an integer", NULL, tv_t(b));
            TV_NEED(tv_opw_ok(T, r->type, a), "TV-OPW", "the shifted value does not reach the operation's type unchanged", r->type, a->type);
            return;
        case IR_NEG: case IR_BNOT: case IR_CTZ: case IR_CLZ: case IR_POPCOUNT:
            TV_NEED(x->n_operands == 1 && r && tv_numeric(a->type), "TV-UNARY", "one numeric operand and a result", NULL, tv_t(a));
            if (x->op == IR_NEG || x->op == IR_BNOT) {
                TV_NEED(tv_fits(T, x, r->type, a), "TV-UNARY", "the operand is not the result's type", r->type, a->type);
                TV_NEED(tv_opw_ok(T, r->type, a), "TV-OPW", "the operand does not reach the operation's type unchanged", r->type, a->type);
            }
            return;
        case IR_ICMP:
            TV_NEED(x->n_operands == 2 && r, "TV-ICMP", "two operands and a result", NULL, NULL);
            TV_NEED(tv_same(a->type, b->type, 0) || tv_fits(T, x, a->type, b) || tv_fits(T, x, b->type, a) ||
                    (a->type->kind == IRT_VECTOR && tv_fits(T, x, a->type->elem, b)) ||
                    (b->type->kind == IRT_VECTOR && tv_fits(T, x, b->type->elem, a)), "TV-ICMP", "the two sides differ", a->type, b->type);
            TV_NEED(tv_kind(r, IRT_BOOL) || tv_kind(r, IRT_VECTOR), "TV-ICMP", "the result is not a bool", NULL, r->type);
            TV_NEED(tv_opw_ok(T, a->type, b) || tv_opw_ok(T, b->type, a), "TV-OPW", "neither side of a comparison reaches the other's type unchanged", a->type, b->type);
            return;
        case IR_ASSUME: case IR_ASSERT:
            TV_NEED(x->n_operands >= 1 && tv_kind(a, IRT_BOOL), "TV-COND", "a fact that is not a bool", NULL, tv_t(a));
            return;
        case IR_FIELD_PTR: {
            TV_NEED(tv_kind(a, IRT_PTR) && a->type->elem, "TV-FIELD", "the base is not a pointer", NULL, tv_t(a));
            const IrType *s = a->type->elem;
            TV_NEED(s->kind == IRT_STRUCT && s->fields && x->aux.field_idx >= 0 && x->aux.field_idx < s->n_fields,
                    "TV-FIELD", "the base does not point to a struct with that field", NULL, s);
            const IrType *ftp = s->fields[x->aux.field_idx];
            if (ftp && ftp->kind == IRT_ARRAY && r && tv_same(r->type, ftp, 0)) {          // an array field: its address, typed as the array
                TV_NEED(!tv_agg, "TV-AGG-FIELD", "a field's address typed as the field's value", NULL, ftp);
                return;
            }
            TV_NEED(tv_kind(r, IRT_PTR), "TV-FIELD", "the result is not a pointer", NULL, tv_t(r));
            TV_NEED(tv_voidptr(r->type) || tv_same(r->type->elem, s->fields[x->aux.field_idx], 0), "TV-FIELD",
                    "the result does not point to the field's type", s->fields[x->aux.field_idx], r->type->elem);
            return;
        }
        case IR_ELEM_PTR:
            // the base is an element pointer (a local array decays to one), a slice, or an array
            // parameter's value (passed by address, typed as the array)
            TV_NEED(x->n_operands == 2 && (tv_kind(a, IRT_PTR) || tv_kind(a, IRT_SLICE) || tv_kind(a, IRT_ARRAY)), "TV-ELEM", "the base is not a pointer, a slice or an array", NULL, tv_t(a));
            TV_NEED(tv_int(b), "TV-ELEM", "the index is not an integer", NULL, tv_t(b));
            TV_NEED(tv_kind(r, IRT_PTR), "TV-ELEM", "the result is not a pointer", NULL, tv_t(r));
            TV_NEED(!tv_agg || !tv_kind(a, IRT_ARRAY), "TV-AGG-ELEM", "an element's address taken from an array VALUE", NULL, a->type);
            if (tv_kind(a, IRT_PTR) && a->type->elem && a->type->elem->kind == IRT_ARRAY) {    // ptr T[N] -> ptr T (av2's form)
                TV_NEED(tv_same(a->type->elem->elem, r->type->elem, 0) ||
                        (x->aux.elem_width > 1 && r->type->elem && r->type->elem->kind == IRT_VECTOR),
                        "TV-ELEM", "the result does not point to the array's element", a->type->elem->elem, r->type->elem);
                return;
            }
            TV_NEED(tv_voidptr(a->type) || tv_voidptr(r->type) || tv_same(a->type->elem, r->type->elem, 0) ||
                    (a->type->elem && a->type->elem->kind == IRT_VECTOR && tv_same(a->type->elem->elem, r->type->elem, 0)) ||   // a lane
                    (x->aux.elem_width > 1 && r->type->elem && r->type->elem->kind == IRT_VECTOR),
                    "TV-ELEM", "the result does not point to the base's element", a->type->elem, r->type->elem);
            return;
        case IR_SLICE_LEN:
            TV_NEED(tv_kind(a, IRT_SLICE) && r && tv_int(r), "TV-SLICE", "the length of something that is not a slice", NULL, tv_t(a));
            return;
        case IR_SLICE_DATA:
            TV_NEED(tv_kind(a, IRT_SLICE), "TV-SLICE", "the data of something that is not a slice", NULL, tv_t(a));
            TV_NEED(tv_kind(r, IRT_PTR) && (tv_voidptr(r->type) || tv_same(r->type->elem, a->type->elem, 0)), "TV-SLICE",
                    "the data pointer does not point to the slice's element", a->type->elem, r ? r->type : NULL);
            return;
        case IR_MAKE_SLICE:
            TV_NEED(x->n_operands == 2 && tv_kind(a, IRT_PTR) && tv_int(b), "TV-SLICE", "a slice from something that is not a pointer and a length", NULL, tv_t(a));
            TV_NEED(tv_kind(r, IRT_SLICE) && (tv_voidptr(a->type) || tv_same(a->type->elem, r->type->elem, 0)), "TV-SLICE",
                    "the slice's element is not the pointee", a->type->elem, r ? r->type : NULL);
            return;
        case IR_SUBSLICE:
            TV_NEED(x->n_operands == 3 && tv_kind(a, IRT_SLICE) && tv_int(b) && tv_int(x->operands[2]), "TV-SLICE", "a subslice of something that is not a slice", NULL, tv_t(a));
            TV_NEED(r && tv_same(a->type, r->type, 0), "TV-SLICE", "the subslice is not the slice's type", a->type, tv_t(r));
            return;
        case IR_SEQ_EQ:
            TV_NEED(x->n_operands == 2 && tv_kind(a, IRT_SLICE) && tv_kind(b, IRT_SLICE) && tv_kind(r, IRT_BOOL), "TV-SLICE", "a sequence comparison of non-slices", NULL, tv_t(a));
            return;
        case IR_STRUCT_NEW: {
            if (r && r->type && r->type->kind == IRT_VECTOR) {          // a vector literal: one value per lane
                for (int k = 0; k < x->n_operands; k++)
                    TV_NEED(tv_fits(T, x, r->type->elem, x->operands[k]), "TV-VECTOR", "a lane is not the vector's lane type", r->type->elem, x->operands[k]->type);
                return;
            }
            TV_NEED(r && r->type && r->type->kind == IRT_STRUCT, "TV-STRUCT", "the result is not a struct", NULL, tv_t(r));
            const IrType *s = r->type;
            TV_NEED(x->n_operands == s->n_fields, "TV-STRUCT", "the field count differs", s, NULL);
            for (int k = 0; k < x->n_operands; k++) {
                const IrType *ft = s->fields ? s->fields[k] : NULL;
                // an ARRAY field is filled from its first element's address (lowering's convention)
                bool arr = ft && ft->kind == IRT_ARRAY && tv_kind(x->operands[k], IRT_PTR) && tv_same(x->operands[k]->type->elem, ft->elem, 0);
                TV_NEED(!(tv_agg && arr), "TV-AGG-NEW", "an array field given its first element's address", ft, x->operands[k]->type);
                TV_NEED(arr || tv_fits(T, x, ft, x->operands[k]), "TV-STRUCT", "a field's value is not the field's type", ft, x->operands[k]->type);
            }
            return;
        }
        case IR_SUM_NEW: {
            TV_NEED(r && r->type && r->type->kind == IRT_SUM, "TV-SUM", "the result is not a sum", NULL, tv_t(r));
            int v = x->aux.sum.variant;
            TV_NEED(v >= 0 && v < r->type->n_fields, "TV-SUM", "no such variant", r->type, NULL);
            const IrType *pt = r->type->fields ? r->type->fields[v] : NULL;
            int np = pt ? (pt->kind == IRT_STRUCT ? pt->n_fields : 1) : 0;
            TV_NEED(x->n_operands == np, "TV-SUM", "the payload count differs", pt, NULL);
            for (int k = 0; k < x->n_operands; k++) {
                const IrType *ft = pt->kind == IRT_STRUCT ? (pt->fields ? pt->fields[k] : NULL) : pt;
                bool arr = ft && ft->kind == IRT_ARRAY && tv_kind(x->operands[k], IRT_PTR) && tv_same(x->operands[k]->type->elem, ft->elem, 0);
                TV_NEED(!(tv_agg && arr), "TV-AGG-NEW", "an array payload given its first element's address", ft, x->operands[k]->type);
                TV_NEED(arr || tv_fits(T, x, ft, x->operands[k]), "TV-SUM", "a payload value is not its field's type", ft, x->operands[k]->type);
            }
            return;
        }
        case IR_SUM_TAG:
            TV_NEED(tv_kind(a, IRT_SUM) && r && (tv_int(r) || tv_kind(r, IRT_BOOL)), "TV-SUM", "the tag of something that is not a sum", NULL, tv_t(a));
            return;
        case IR_SUM_PAYLOAD: {
            TV_NEED(tv_kind(a, IRT_SUM), "TV-SUM", "a payload of something that is not a sum", NULL, tv_t(a));
            int v = x->aux.sum.variant, fi = x->aux.sum.field;
            TV_NEED(v >= 0 && v < a->type->n_fields && a->type->fields && a->type->fields[v], "TV-SUM", "no such variant", a->type, NULL);
            const IrType *pt = a->type->fields[v];
            const IrType *ft = pt->kind == IRT_STRUCT ? (fi >= 0 && fi < pt->n_fields && pt->fields ? pt->fields[fi] : NULL) : pt;
            TV_NEED(ft && r && tv_same(ft, r->type, 0), "TV-SUM", "the payload is not its field's type", ft, tv_t(r));
            return;
        }
        case IR_ARRAY_NEW:
            TV_NEED(r && r->type && (r->type->kind == IRT_ARRAY || r->type->kind == IRT_PTR || r->type->kind == IRT_VECTOR), "TV-ARRAY", "the result is not an array", NULL, tv_t(r));
            for (int k = 0; k < x->n_operands; k++)
                TV_NEED(tv_fits(T, x, r->type->elem, x->operands[k]), "TV-ARRAY", "an element is not the array's element type", r->type->elem, x->operands[k]->type);
            return;
        case IR_CALL: {
            const IrFunc *g = x->aux.callee ? tv_callee(T, x->aux.callee) : NULL;
            int k0 = x->aux.callee ? 0 : 1;
            if (!x->aux.callee) {
                TV_NEED(tv_kind(a, IRT_FUNC) || (tv_kind(a, IRT_PTR) && a->type->elem && a->type->elem->kind == IRT_FUNC),
                        "TV-CALL", "an indirect call through something that is not a function", NULL, tv_t(a));
                return;                    // IRT_FUNC carries no parameter types (hole 26's fp2 adds modes)
            }
            if (!g) return;                // a builtin or runtime name the module does not declare
            const IrParam *p = g->params;
            int k = k0;
            for (; k < x->n_operands && p; k++, p = p->next) {
                const IrType *pt = p->value ? p->value->type : NULL;
                const IrValue *o = x->operands[k];
                // an array argument goes by its first element's address
                bool arr = pt && pt->kind == IRT_ARRAY && tv_kind(o, IRT_PTR) && tv_same(o->type->elem, pt->elem, 0);
                if (tv_agg && arr) { tv_fail(T, x, 0, "TV-AGG-ARG", "an array argument given its first element's address", pt, o->type); return; }
                if (!arr && !tv_fits(T, x, pt, o)) { tv_fail(T, x, 0, "TV-CALL-ARG", "an argument is not its parameter's type", pt, o->type); return; }
            }
            TV_NEED(!p, "TV-CALL-ARITY", "fewer arguments than parameters", NULL, NULL);
            TV_NEED(k == x->n_operands || g->is_variadic, "TV-CALL-ARITY", "more arguments than parameters", NULL, NULL);
            const IrType *rt = g->ret_type;
            bool none = !rt || rt->kind == IRT_UNIT || rt->kind == IRT_NEVER;
            if (r) TV_NEED(!none && tv_same(rt, r->type, 0), "TV-CALL-RESULT", "the call's value is not the callee's result type", rt, r->type);
            return;
        }
        case IR_CAST: {
            TV_NEED(x->n_operands == 1 && r, "TV-CAST", "one operand and a result", NULL, NULL);
            const IrType *s = a->type, *t = r->type;
            switch (x->aux.cast_kind) {
                case IR_CAST_ZEXT: case IR_CAST_SEXT: case IR_CAST_TRUNC:
                    TV_NEED((s->kind == IRT_INT || s->kind == IRT_BOOL || s->kind == IRT_SUM) && (t->kind == IRT_INT || t->kind == IRT_BOOL || t->kind == IRT_SUM),
                            "TV-CAST", "an integer cast between non-integers", t, s);
                    return;
                case IR_CAST_ITOF: TV_NEED((s->kind == IRT_INT || s->kind == IRT_BOOL) && t->kind == IRT_FLOAT, "TV-CAST", "int to float from a non-integer", t, s); return;
                case IR_CAST_FTOI: TV_NEED(s->kind == IRT_FLOAT && t->kind == IRT_INT, "TV-CAST", "float to int from a non-float", t, s);
                    TV_NEED(!t->has_refine && !t->has_ne, "TV-CAST", "a float converted straight into a refined type: the base type first", t, s); return;
                case IR_CAST_EXACT: TV_NEED(t->kind == IRT_ZINT, "TV-CAST", "an exact cast to a non-exact type", t, s); return;
                case IR_CAST_PTR: case IR_CAST_BITCAST:          // reinterpretations: the source's own rules
                    // ...but an integer becomes a pointer only inside `unsafe` (a `*T` is never null)
                    if (tv_null) TV_NEED(!(t->kind == IRT_PTR && (s->kind == IRT_INT || s->kind == IRT_BOOL)) || x->unchecked,
                                         "TV-NULL", "an integer made a pointer outside `unsafe`", t, s);
                    return;
            }
            return;
        }
        case IR_ALLOCA:
            if (tv_agg) TV_NEED(tv_kind(r, IRT_PTR) && x->aux.alloca_ty && (tv_voidptr(r->type) || tv_same(r->type->elem, x->aux.alloca_ty, 0)),
                                "TV-AGG-ALLOCA", "a slot is not addressed by a pointer to its own type", x->aux.alloca_ty, tv_t(r));
            return;
        case IR_CONST:
            if (tv_null) TV_NEED(!(r && r->type && r->type->kind == IRT_PTR) || x->unchecked,
                                 "TV-NULL", "a pointer constant outside `unsafe`", NULL, tv_t(r));
            return;
        default:
            return;     // IR_CONST, IR_ALLOCA, IR_STR_CONST, IR_FUNC_REF, IR_SHAPE, IR_INIT, IR_BORROW*, IR_OPAQUE, IR_CONSUME, ...
    }
}
static const char *tv_opname(IrOp op) {
    switch (op) {
        case IR_ALLOCA: return "alloca";
        case IR_LOAD: return "load"; case IR_STORE: return "store"; case IR_CALL: return "call"; case IR_CAST: return "cast";
        case IR_FIELD_PTR: return "field_ptr"; case IR_ELEM_PTR: return "elem_ptr"; case IR_ICMP: return "icmp";
        case IR_STRUCT_NEW: return "struct_new"; case IR_SUM_NEW: return "sum_new"; case IR_SUM_PAYLOAD: return "sum_payload";
        case IR_SUM_TAG: return "sum_tag"; case IR_ARRAY_NEW: return "array_new"; case IR_MAKE_SLICE: return "make_slice";
        case IR_SLICE_DATA: return "slice_data"; case IR_SLICE_LEN: return "slice_len"; case IR_SUBSLICE: return "subslice";
        case IR_ASSUME: return "assume"; case IR_ASSERT: return "assert";
        default: return (op >= IR_ADD && op <= IR_POPCOUNT) ? "arith" : "instr";
    }
}
static const IrType tv_bool_t = { .kind = IRT_BOOL, .bits = 1 };   // what a branch expects, in a report
static void tv_term(TvCtx *T, const IrBlock *b, bool reached) {
    const IrTerm *t = &b->term;
    const IrInstr *x = NULL;
    char w[160], g[160];
    (void)w; (void)g;
    // an integer is a condition too: non-zero is true (spec 07's one relaxation, `while 1`)
    if (t->kind == IR_TERM_BR_COND && !(t->cond && t->cond->type && (t->cond->type->kind == IRT_BOOL || t->cond->type->kind == IRT_INT)) &&
        (tv_cond || !t->cond || !t->cond->type))
        tv_fail(T, NULL, t->line, "TV-BRANCH", "a branch on something that is neither a bool nor an integer", &tv_bool_t, t->cond ? t->cond->type : NULL);
    else if (t->kind == IR_TERM_SWITCH && !(t->cond && t->cond->type && (t->cond->type->kind == IRT_INT || t->cond->type->kind == IRT_BOOL)))
        tv_fail(T, NULL, t->line, "TV-SWITCH", "a switch on something that is not an integer", NULL, t->cond ? t->cond->type : NULL);
    else if (t->kind == IR_TERM_RET) {
        const IrType *rt = T->f->ret_type;
        bool none = !rt || rt->kind == IRT_UNIT || rt->kind == IRT_NEVER;
        if (none && t->cond) tv_fail(T, NULL, t->line, "TV-RET", "a value returned from a function with no result", rt, t->cond->type);
        // lowering ends a body whose every path returned with a valueless return nothing reaches
        // `main`'s valueless return is C's implicit `return 0` (C99 5.1.2.2.3), which the backend writes
        else if (!none && !t->cond) {
            const IrName *fn = T->f->name;
            bool is_main = fn && fn->length == 4 && strncmp(fn->name, "main", 4) == 0;
            if (reached && !is_main) tv_fail(T, NULL, t->line, "TV-RET", "no value returned from a function with a result", rt, NULL);
        }
        else if (!none && !tv_fits(T, NULL, rt, t->cond))
            tv_fail(T, NULL, t->line, "TV-RET", "the value returned is not the function's result type", rt, t->cond->type);
    }
    (void)x;
}
// The judgement over one function; returns its violation count.
// ── TV-DOM (tvd1): a value is made before it is used, on EVERY way ──────────────────────────────
// Every rule here and every analysis reads an operand as the value its instruction made. A comprehension put the store of an element into the
// block before the one that made it (hole 111): the C read a variable never set, the judge reasoned about the value it would have had later, and
// nothing said so. In its own block the definition stands above the use. From another block D, D is on every way from the entry to the use: take
// D away, and the use cannot be reached. That is the meaning of "dominates", asked as it stands; no dominator tree is built or believed. A use
// in a block no way reaches is no use. A phi's argument is used at the end of the block it comes from.
typedef struct { const IrValue *v; const IrInstr *x; int32_t b, line, next; } TvUse;
static void *tvd_grow(void *p, size_t n) {
    void *r = realloc(p, n ? n : 1);
    if (!r) { fprintf(stderr, "internal error: ir type check: out of memory asking which value is made first\n"); exit(70); }
    return r;
}
static void *tvd_mem(size_t n) { return memset(tvd_grow(NULL, n), 0, n ? n : 1); }
static void tv_dom(TvCtx *T, const uint8_t *seen, int nb) {
    const IrFunc *f = T->f; int32_t nv = T->nv, nu = 0, cu = 0; TvUse *u = NULL;
    int32_t *at = tvd_mem(sizeof *at * (size_t)nv), *pos = tvd_mem(sizeof *pos * (size_t)nv), *first = tvd_mem(sizeof *first * (size_t)nb);
    uint8_t *way = tvd_mem((size_t)nb); const IrBlock **work = tvd_mem(sizeof *work * ((size_t)nb + 1));
    for (int32_t i = 0; i < nv; i++) at[i] = -1;                    // -1: nobody makes it; -2: a parameter
    for (int i = 0; i < nb; i++) first[i] = -1;
    for (const IrParam *p = f->params; p; p = p->next) if (p->value && p->value->id >= 0 && p->value->id < nv) at[p->value->id] = -2;
    for (const IrBlock *b = f->blocks; b; b = b->next) {
        int32_t k = 0;
        for (const IrInstr *x = b->phis; x; x = x->next) if (x->result && x->result->id >= 0 && x->result->id < nv) { at[x->result->id] = b->id; pos[x->result->id] = -1; }
        for (const IrInstr *x = b->instrs; x; x = x->next, k++) if (x->result && x->result->id >= 0 && x->result->id < nv) { at[x->result->id] = b->id; pos[x->result->id] = k; }
    }
    #define TVD_USE(V, X, B, K, LINE) do { const IrValue *v_ = (V); int32_t b_ = (B); \
        if (!v_ || b_ < 0 || b_ >= nb || !seen[b_]) break; \
        int32_t d_ = v_->id >= 0 && v_->id < nv ? at[v_->id] : -1; \
        if (d_ == -2) break; \
        if (d_ < 0 || d_ >= nb) { tv_fail(T, (X), (LINE), "TV-DOM", "a value that nothing makes", NULL, v_->type); break; } \
        if (d_ == b_) { if (pos[v_->id] >= (K)) tv_fail(T, (X), (LINE), "TV-DOM", "a value used before it is made", NULL, v_->type); break; } \
        if (nu == cu) { cu = cu ? 2 * cu : 64; u = tvd_grow(u, sizeof *u * (size_t)cu); } \
        u[nu] = (TvUse){ v_, (X), b_, (int32_t)(LINE), first[d_] }; first[d_] = nu++; } while (0)
    for (const IrBlock *b = f->blocks; b; b = b->next) {
        int32_t k = 0;
        for (const IrInstr *x = b->phis; x; x = x->next)
            for (const IrPhiArg *a = x->phi_args; a; a = a->next) if (a->pred) TVD_USE(a->value, x, a->pred->id, INT32_MAX, x->line);
        for (const IrInstr *x = b->instrs; x; x = x->next, k++) for (int o = 0; o < x->n_operands; o++) TVD_USE(x->operands[o], x, b->id, k, x->line);
        TVD_USE(b->term.cond, NULL, b->id, k, b->term.line);
    }
    #undef TVD_USE
    for (int32_t d = 0; d < nb; d++) {
        if (first[d] < 0 || !f->entry || f->entry->id == d) continue;           // every way starts in the entry
        memset(way, 0, (size_t)nb); int nw = 0; way[f->entry->id] = 1; work[nw++] = f->entry;
        while (nw > 0) {                                                         // the blocks a way reaches that does not pass d
            const IrBlock *b = work[--nw];
            #define TVD_GO(S) do { const IrBlock *s_ = (S); if (s_ && s_->id >= 0 && s_->id < nb && s_->id != d && !way[s_->id]) { way[s_->id] = 1; work[nw++] = s_; } } while (0)
            TVD_GO(b->term.a); TVD_GO(b->term.b); for (const IrSwitchCase *c = b->term.cases; c; c = c->next) TVD_GO(c->target);
            #undef TVD_GO
        }
        for (int32_t i = first[d]; i >= 0; i = u[i].next)
            if (way[u[i].b]) tv_fail(T, u[i].x, u[i].line, "TV-DOM", "a value used where a way comes that did not make it", NULL, u[i].v->type);
    }
    free(at); free(pos); free(first); free(way); free(work); free(u);
}
static int ir_type_verify(const IrFunc *f, const IrFunc *mod, bool report_only) {
    // an incomplete function (an unlowered construct) is refused before emission (E100) anyway
    if (f->incomplete) return 0;
    TvCtx T = { f, mod, 0, report_only, NULL, f->next_value_id > 0 ? f->next_value_id : 1, 0 };
    int nb = f->next_block_id > 0 ? f->next_block_id : 1;
    T.def = calloc((size_t)T.nv, sizeof *T.def);
    uint8_t *seen = calloc((size_t)nb, 1);
    const IrBlock **work = calloc((size_t)nb + 1, sizeof *work);
    if (!T.def || !seen || !work) { free(T.def); free(seen); free(work); return 0; }
    for (const IrBlock *b = f->blocks; b; b = b->next)
        for (const IrInstr *x = b->instrs; x; x = x->next)
            if (x->result && x->result->id >= 0 && x->result->id < T.nv) T.def[x->result->id] = x;
    int nw = 0;                                         // the blocks reachable from the entry
    if (f->entry && f->entry->id >= 0 && f->entry->id < nb) { seen[f->entry->id] = 1; work[nw++] = f->entry; }
    while (nw > 0) {
        const IrBlock *b = work[--nw];
        const IrBlock *sc[2] = { b->term.a, b->term.b };
        for (int k = 0; k < 2; k++) if (sc[k] && sc[k]->id >= 0 && sc[k]->id < nb && !seen[sc[k]->id]) { seen[sc[k]->id] = 1; work[nw++] = sc[k]; }
        for (const IrSwitchCase *c = b->term.cases; c; c = c->next)
            if (c->target && c->target->id >= 0 && c->target->id < nb && !seen[c->target->id]) { seen[c->target->id] = 1; work[nw++] = c->target; }
    }
    for (const IrParam *pp = f->params; tv_agg && pp; pp = pp->next)
        if (pp->value && tv_aggregate(pp->value->type))
            tv_fail(&T, NULL, f->blocks && f->blocks->instrs ? f->blocks->instrs->line : 0, "TV-AGG-PARAM",
                    "an aggregate parameter is a value, not an address", NULL, pp->value->type);
    for (const IrBlock *b = f->blocks; b; b = b->next) {
        for (const IrInstr *x = b->instrs; x; x = x->next) { tv_rule(&T, x); tv_refined_rule(&T, x); tv_sentinel_rule(&T, x); tv_field_rule(&T, b, x); }
        tv_term(&T, b, b->id >= 0 && b->id < nb && seen[b->id]);
    }
    tv_dom(&T, seen, nb);
    free(T.def); free(seen); free(work);
    return T.nbad;
}
// ── TV-CONTRACT (ck1): each caller's statement of a contract is the function's own ─────────────
// A function contract is stated twice in the IR: by the function (it assumes a `requires` at entry,
// asserts an `ensures` or a result bound at each return) and by each caller (it asserts the
// `requires` before the call, assumes the rest after it). The lowering marks both (IrInstr.ct,
// .ct_call). Each instance is written in a canonical form that names a parameter by its POSITION,
// read here from the IR alone: the function's parameter k, or a slot whose one store, in the entry
// block, holds a canonical value; the call's operand k at a call. `R` is the returned value, the
// call's result at a call. A value of the body (a case arm's binding, a local) stays itself, so it
// matches nothing. Each caller's instance must be the function's, and an `ensures` or a result
// bound a caller assumes must be one the function asserts. This check shares nothing with the
// lowering's name resolution (hole 53: the function compared a case arm's `v` with itself while
// every caller assumed the result <= its argument).
typedef struct { char *s; size_t cap; } TvText;
typedef struct {
    const IrFunc *f; const IrInstr *call; const IrFunc *g;   // g: the contract's function
    const IrValue *ret;                                      // R in the function's own instance
    const IrInstr **def; int32_t nv;
    const IrValue **q; int nq;                               // the quantifiers met, outermost first
    TvText *b; size_t n;
} TvCt;
// A form is written whole, however long and however deep (ck2b): it had 1,024 bytes, and a longer one counted as different; past
// 24 levels, or 8 quantifiers, both sides wrote `?`, and a difference there was not seen.
static void *tvc_grow(void *p, size_t n) {
    void *r = realloc(p, n);
    if (!r) { fprintf(stderr, "internal error: ir type check: out of memory comparing two contracts\n"); exit(70); }
    return r;
}
static void tvc_put(TvCt *C, const char *s) {
    size_t l = strlen(s);
    if (C->n + l + 1 >= C->b->cap) C->b->s = tvc_grow(C->b->s, C->b->cap = 2 * (C->n + l + 256));
    memcpy(C->b->s + C->n, s, l); C->n += l; C->b->s[C->n] = 0;
}
// The one store into an entry-block slot that nothing else writes (a parameter's home), or NULL.
static const IrValue *tvc_home(const TvCt *C, const IrValue *slot) {
    const IrValue *v = NULL; int n = 0;
    for (const IrBlock *b = C->f->blocks; b; b = b->next)
        for (const IrInstr *x = b->instrs; x; x = x->next) {
            if (x->op == IR_STORE && x->n_operands >= 2 && x->operands[0] == slot) {
                if (b != C->f->entry) return NULL;
                v = x->operands[1]; n++;
            } else if (x->op == IR_CALL || x->op == IR_CONSUME)
                for (int k = 0; k < x->n_operands; k++) if (x->operands[k] == slot) return NULL;   // may write it
        }
    return n == 1 ? v : NULL;
}
// Can v be negative? Not by its type, as a constant, or as a wider copy of one that cannot.
static bool tvc_nonneg(const TvCt *C, const IrValue *v, int d) {
    if (!v || !v->type || v->type->kind != IRT_INT || d > 8) return false;
    if (!v->type->is_signed) return true;
    const IrInstr *x = v->id >= 0 && v->id < C->nv ? C->def[v->id] : NULL;
    if (x && x->op == IR_CONST) return x->aux.imm >= 0;
    const IrType *st = x && x->op == IR_CAST && x->n_operands == 1 ? tv_t(x->operands[0]) : NULL;
    return st && st->kind == IRT_INT && tv_widens(st, v->type) && tvc_nonneg(C, x->operands[0], d + 1);
}
static void tvc_val(TvCt *C, const IrValue *v, int d) {
    char t[64];
    if (d > 10000) { fprintf(stderr, "internal error: ir type check: a contract nested more than 10000 deep is not compared\n"); exit(70); }
    if (!v) { tvc_put(C, C->call ? "?call" : "?own"); return; }     // no value: equal to nothing
    if (C->call) {                                             // a caller's instance
        if (v == C->call->result) { tvc_put(C, "R"); return; }
        for (int k = 0; k < C->call->n_operands; k++)
            if (C->call->operands[k] == v) { snprintf(t, sizeof t, "P%d", k); tvc_put(C, t); return; }
    } else {
        int k = 0;                                             // `return n` of a parameter: either
        for (const IrParam *p = C->f->params; p; p = p->next, k++)
            if (p->value == v) { snprintf(t, sizeof t, v == C->ret ? "@%d" : "P%d", k); tvc_put(C, t); return; }
        if (v == C->ret) { tvc_put(C, "R"); return; }
    }
    const IrInstr *x = (v->id >= 0 && v->id < C->nv) ? C->def[v->id] : NULL;
    if (!x) { snprintf(t, sizeof t, C->call ? "Y%d" : "X%d", v->id); tvc_put(C, t); return; }
    switch (x->op) {
        case IR_CONST: snprintf(t, sizeof t, "#%lld", (long long)x->aux.imm); tvc_put(C, t); return;
        case IR_QVAR:
            for (int i = 0; i < C->nq; i++) if (C->q[i] == v) { snprintf(t, sizeof t, "Q%d", i); tvc_put(C, t); return; }
            C->q = tvc_grow(C->q, sizeof *C->q * (size_t)(C->nq + 1));
            C->q[C->nq] = v; snprintf(t, sizeof t, "Q%d", C->nq++); tvc_put(C, t); return;
        case IR_LOAD: {                                        // a parameter's home reads as the parameter
            const IrInstr *a = x->n_operands >= 1 && x->operands[0] && x->operands[0]->id >= 0 && x->operands[0]->id < C->nv
                             ? C->def[x->operands[0]->id] : NULL;
            const IrValue *h = a && a->op == IR_ALLOCA ? tvc_home(C, x->operands[0]) : NULL;
            if (h) { tvc_val(C, h, d + 1); return; }
            break;
        }
        case IR_CAST: {
            // AN INTEGER INTO AN INTEGER TYPE, BY WHAT IT MEANS (ck2d). An argument counts at its parameter's type: it lands there,
            // checked, whatever type it has here. A conversion into a type that holds every value of its source is the value. Any
            // other says into what and how, `as% u8` of a u32, and not by which machine cast: `7 as% u32` is one from an i32 and from
            // an i64. Until ck2d any integer cast of an argument was written as the parameter: `a as% u8` at the call was `a`.
            const IrType *si = x->n_operands == 1 ? tv_t(x->operands[0]) : NULL, *ri = tv_t(x->result);
            if (si && ri && si->kind == IRT_INT && ri->kind == IRT_INT && x->aux.cast_kind != IR_CAST_EXACT) {
                char w = x->wrap == IR_WRAP_EXACT ? 'x' : x->wrap == IR_WRAP_MODULAR ? 'm' : x->wrap == IR_WRAP_SATURATE ? 's' : 'c';
                // at a call: `<m8u:k>`, argument k converted so. Which parameter is meant, where one value is given for two of two types,
                // only the function's form says: tvc_match reads the conversion from that parameter's type.
                for (int k = 0; C->call && k < C->call->n_operands; k++)
                    if (C->call->operands[k] == x->operands[0]) { snprintf(t, sizeof t, "<%c%d%c:%d>", w, ri->bits, ri->is_signed ? 'i' : 'u', k); tvc_put(C, t); return; }
                if (tv_widens(si, ri)) { tvc_val(C, x->operands[0], d + 1); return; }
                snprintf(t, sizeof t, "into~%c%d%c(", w, ri->bits, ri->is_signed ? 'i' : 'u');
                tvc_put(C, t); tvc_val(C, x->operands[0], d + 1); tvc_put(C, ")");
                return;
            }
            // a value-preserving cast is the value: into the exact integers, or widened by its own sign
            const IrType *st = x->n_operands == 1 && x->operands[0] ? x->operands[0]->type : NULL;
            bool keep = x->aux.cast_kind == IR_CAST_EXACT ||
                        (st && st->kind == IRT_INT && ((x->aux.cast_kind == IR_CAST_ZEXT && !st->is_signed) ||
                                                       (x->aux.cast_kind == IR_CAST_SEXT && st->is_signed))) ||
                        (st && st->kind == IRT_BOOL && x->aux.cast_kind == IR_CAST_ZEXT);
            if (keep) { tvc_val(C, x->operands[0], d + 1); return; }
            // a caller's argument cast to the parameter's type
            if (C->call && x->n_operands == 1 && C->g) {
                int k = 0;
                for (const IrParam *p = C->g->params; p; p = p->next, k++)
                    if (k < C->call->n_operands && C->call->operands[k] == x->operands[0] && p->value &&
                        tv_same(p->value->type, x->result->type, 0)) { snprintf(t, sizeof t, "P%d", k); tvc_put(C, t); return; }
            }
            break;
        }
        case IR_ALLOCA:
            if (x->data && x->data->name) {                    // a module's table: one storage, by its name, in both
                tvc_put(C, "T:"); for (int i = 0; i < (int)x->data->name->length; i++) { t[0] = x->data->name->name[i]; t[1] = 0; tvc_put(C, t); }
                return;
            }
            snprintf(t, sizeof t, C->call ? "Y%d" : "X%d", v->id); tvc_put(C, t); return;   // a slot of the body
        default: break;
    }
    if (!x->ghost && x->op != IR_LOAD && x->op != IR_CAST && x->op != IR_FIELD_PTR && x->op != IR_ELEM_PTR &&
        x->op != IR_SLICE_LEN && x->op != IR_SLICE_DATA && x->op != IR_ICMP && x->op != IR_SUM_PAYLOAD && x->op != IR_SUM_TAG &&
        !(x->op >= IR_ADD && x->op <= IR_BNOT)) {
        snprintf(t, sizeof t, C->call ? "Y%d" : "X%d", v->id); tvc_put(C, t); return;                  // computed by the body
    }
    // a comparison whose predicate's sign is its operands' own is the mathematical relation (an
    // unsigned `<` of two u64 and a `<` of their exact values are one statement)
    // The returned value is read at the function's result type: the return converts it, and the
    // fit is owed there (E086).
    if (x->op == IR_ICMP && x->n_operands == 2 && x->operands[0] && x->operands[1]) {
        IrCmp c = x->aux.cmp;
        bool sp = c >= IR_CMP_SLT && c <= IR_CMP_SGE, up = c >= IR_CMP_ULT && c <= IR_CMP_UGE;
        bool math = sp || up, maybe_neg = false;
        for (int k = 0; k < 2; k++) {
            const IrValue *o = x->operands[k];
            const IrType *ot = (!C->call && o == C->ret && C->f->ret_type) ? C->f->ret_type
                             : (C->call && o == C->call->result && C->g && C->g->ret_type) ? C->g->ret_type : o->type;
            if (C->call && C->g) {                             // an argument, at its parameter's type
                int pk = 0;
                for (const IrParam *p = C->g->params; p; p = p->next, pk++)
                    if (pk < C->call->n_operands && C->call->operands[pk] == o && p->value) ot = p->value->type;
            }
            if (!ot) { math = false; break; }
            const IrInstr *od = (o->id >= 0 && o->id < C->nv) ? C->def[o->id] : NULL;
            if (od && od->op == IR_CONST && od->aux.imm >= 0 && ot->kind == IRT_INT &&
                (ot->bits >= 64 || od->aux.imm < ((int64_t)1 << (ot->bits - 1)))) continue;   // the same either way
            // a SIGNED order compares each side's own value, whatever its type's sign (interp.h: only an
            // unsigned one reads its operands again): `r <= n`, r i32 and n u16, is the exact relation
            if (sp) math = math && (ot->kind == IRT_ZINT || ot->kind == IRT_INT || ot->kind == IRT_BOOL);
            // not negative where either type says so: a u16 argument of an i32 parameter, or the reverse,
            // is one value of both (its landing is owed)
            if (up && ot->kind == IRT_INT && ot->is_signed && !(o->type && o->type->kind == IRT_INT && !o->type->is_signed)) maybe_neg = true;
            else if (up) math = math && (ot->kind == IRT_BOOL || ot->kind == IRT_INT);
        }
        if (math || c == IR_CMP_EQ || c == IR_CMP_NE) {
            static const char *rel[] = { "eq", "ne", "lt", "le", "gt", "ge", "lt", "le", "gt", "ge" };
            // how the order is read: ^s signed, ^u of values that cannot be negative, ^? an unsigned
            // order of a signed operand, the exact one only where that operand is not negative
            snprintf(t, sizeof t, "%s%s(", rel[c], sp ? "^s" : !up ? "" : maybe_neg ? "^?" : "^u"); tvc_put(C, t);
            tvc_val(C, x->operands[0], d + 1); tvc_put(C, ","); tvc_val(C, x->operands[1], d + 1); tvc_put(C, ")");
            return;
        }
    }
    int64_t aux = x->op == IR_ICMP ? (int64_t)x->aux.cmp : x->op == IR_CAST ? (int64_t)x->aux.cast_kind
                : x->op == IR_FIELD_PTR ? (int64_t)x->aux.field_idx
                : (x->op == IR_SUM_PAYLOAD) ? (int64_t)x->aux.sum.variant * 256 + x->aux.sum.field
                : x->op == IR_FORALL ? (int64_t)x->aux.imm : 0;                   // `..=`
    // Which operation it is (ck2c). The name alone is a class, "arith" from `+` to a bit count: `a * b` was `a + b`.
    char on[200];
    // Division, remainder and right shift, signed or not, are one operation on values that are not negative, and only there. A caller
    // whose operands show that (`!n`) states the function's, whichever it is: `7 / 2` is unsigned at the call and signed in it.
    bool dv = x->op == IR_SDIV || x->op == IR_UDIV, rm = x->op == IR_SREM || x->op == IR_UREM, sr = x->op == IR_ASHR || x->op == IR_LSHR;
    if (dv || rm || sr) {
        bool sg = x->op == IR_SDIV || x->op == IR_SREM || x->op == IR_ASHR;
        bool nn = C->call && x->n_operands == 2 && tvc_nonneg(C, x->operands[0], 0) && (sr || tvc_nonneg(C, x->operands[1], 0));
        snprintf(on, sizeof on, "%s!%c", dv ? "div" : rm ? "rem" : "shr", nn ? 'n' : sg ? 's' : 'u');
    } else snprintf(on, sizeof on, "%s%d", tv_opname(x->op), (int)x->op);
    if (x->op == IR_SIZEOF || x->op == IR_ALIGNOF) { size_t l = strlen(on); on[l++] = ':'; tv_str(x->aux.alloca_ty, on + l, sizeof on - l); }
    // Arithmetic (and a narrowing cast) by its overflow mode: a CHECKED operation is read as its
    // mathematical value (overflow is an obligation; the judge reads it so), and so is an EXACT one,
    // so their width is not part of the statement: `~c` / `~x`. A MODULAR or SATURATING one wraps
    // at its width: `~m32`. tvc_match relates the two (one width, the function checking).
    bool ar = (x->op >= IR_ADD && x->op <= IR_BNOT) || (x->op == IR_CAST && x->aux.cast_kind == IR_CAST_TRUNC);
    int bits = x->result && x->result->type ? x->result->type->bits : 0;
    if (ar) {
        char w = x->wrap == IR_WRAP_EXACT ? 'x' : x->wrap == IR_WRAP_MODULAR ? 'm' : x->wrap == IR_WRAP_SATURATE ? 's' : 'c';
        {
            // its sign too: `a -% b` wrapped at u32 and at i32 are two numbers (compared where one side wraps, as a conversion's is)
            const IrType *rt = tv_t(x->result);
            if (x->op == IR_BNOT) w = 'm';                    // `~a` turns every bit over the width has: another number at each
            tvc_put(C, on); snprintf(t, sizeof t, ".%lld~%c%d%s(", (long long)aux, w, bits, !rt || rt->kind != IRT_INT ? "" : rt->is_signed ? "i" : "u");
        }
    } else
        { tvc_put(C, on); snprintf(t, sizeof t, ".%lld.%d(", (long long)aux,
                 x->result && x->result->type ? (int)x->result->type->kind * 1000 + bits : 0); }
    tvc_put(C, t);
    for (int k = 0; k < x->n_operands; k++) { if (k) tvc_put(C, ","); tvc_val(C, x->operands[k], d + 1); }
    tvc_put(C, ")");
}
// The value a return in block b gives: the RET it reaches through unconditional branches.
// Do the operands of the order at s (`^s(`...) hold no arithmetic, which each side may do at its own width?
static bool tvc_plain(const char *s) {
    int d = 0;
    for (s += 2; *s; s++) {
        if (*s == '(') d++;
        else if (*s == ')') { if (--d == 0) return true; }
        else if (*s == '~') return false;
    }
    return false;
}
// The function's form f against a caller's c: equal, but where f has `@k` (the returned value,
// which is parameter k) c may have `R` or `Pk`.
// `~` tokens: checked (c) or exact (x) meet each other at any width; a caller's modular (m) meets
// the function's checked at one width, and only where the function owes each read's definedness
// (E148: a `requires` at entry, an `ensures` at a return), so that its value cannot wrap there.
// One value given for two parameters, `mx(n, n)`, is written by the first of them in the caller's form (tvc_val), and the function
// names the one it means: the two are one there (ck2b).
static bool tvc_one_arg(const IrInstr *call, long j, long k) {
    return j == k || (call && j >= 0 && k >= 0 && j < call->n_operands && k < call->n_operands && call->operands[j] && call->operands[j] == call->operands[k]);
}
static bool tvc_modes(char fw, long fb, char fs, char cw, long cb, char cs, int kind) {     // a mode, width and sign against a caller's
    bool fm = fw == 'c' || fw == 'x', cm = cw == 'c' || cw == 'x';
    if (fm && cm) return true;
    return fs == cs && fb == cb && (fw == cw || (fw == 'c' && cw == 'm' && (kind == 1 || kind == 2)));
}
static const IrType *tvc_param_type(const IrFunc *g, long j) {
    const IrParam *p = g ? g->params : NULL;
    for (; p && j > 0; j--) p = p->next;
    return p && p->value && j == 0 ? p->value->type : NULL;
}
// The caller's `<m8u:k>`, argument k converted, against the function's form at *f: parameter j where j's type loses nothing in that
// type, or that very conversion of j where it may.
static bool tvc_conv_arg(const char **f, const char **c, int kind, const IrInstr *call, const IrFunc *g) {
    char *e; const char *q = *c + 1, *r = *f; char cw = *q; long cb = strtol(q + 1, &e, 10); char cs = *e; long k = strtol(e + 2, &e, 10);
    if (*e != '>') return false;
    *c = e + 1;
    bool conv = strncmp(r, "into~", 5) == 0; char fw = 0, fs = 0; long fb = 0;
    if (conv) { fw = r[5]; fb = strtol(r + 6, &e, 10); fs = *e; if (e[1] != '(') return false; r = e + 2; }
    if (*r != 'P' && *r != '@') return false;
    long j = strtol(r + 1, &e, 10);
    if (e == r + 1 || (conv && *e != ')')) return false;
    *f = conv ? e + 1 : e;
    const IrType *pt = tvc_param_type(g, j); IrType to; memset(&to, 0, sizeof to); to.kind = IRT_INT; to.bits = (int)cb; to.is_signed = cs == 'i';
    if (!tvc_one_arg(call, j, k) || !pt || pt->kind != IRT_INT) return false;
    bool keeps = tv_widens(pt, &to);
    return conv ? !keeps && tvc_modes(fw, fb, fs, cw, cb, cs, kind) : keeps;
}
static bool tvc_match(const char *f, const char *c, int kind, const IrInstr *call, const IrFunc *g) {
    while (*f && *c) {
        if (*c == '<') { if (!tvc_conv_arg(&f, &c, kind, call, g)) return false; continue; }
        // An order: signed and unsigned readings of exact values are one relation. `b <= 65535 - a`
        // on u16 is `^?` in the function (its bound is an i33) and `^u` at the call (a checked u16):
        // the caller's values are not negative, so both orders are the exact one. Only for what the
        // caller proves (requires, refinement, length): there its reading is the one established.
        if (*f == '^' && *c == '^') {
            // Between operands without arithmetic, `^?` and `^u` are one unsigned order of the same
            // values, for what the caller assumes too: `Al >= n` (Al a u16, n an i32), called with 4.
            bool ok = f[1] == c[1] || (f[1] != '?' && c[1] != '?') ||
                      (f[1] == '?' && c[1] == 'u' && (kind == 1 || kind == 4 || kind == 5 || (tvc_plain(f) && tvc_plain(c))));
            if (!ok) return false;
            f += 2; c += 2; continue;
        }
        if (*f == '!' && *c == '!') {                          // a division's sign (ck2c)
            if (f[1] != c[1] && c[1] != 'n') return false;
            f += 2; c += 2; continue;
        }
        if (*f == '~' && *c == '~') {
            char fw = f[1], cw = c[1];
            char *fe, *ce; long fb = strtol(f + 2, &fe, 10), cb = strtol(c + 2, &ce, 10);
            bool fm = fw == 'c' || fw == 'x', cm = cw == 'c' || cw == 'x';
            char fs = *fe == 'u' || *fe == 'i' ? *fe++ : 0, cs = *ce == 'u' || *ce == 'i' ? *ce++ : 0;    // a conversion's sign (ck2d)
            if (fs != cs && !(fm && cm)) return false;
            bool ok = (fm && cm) || (fw == cw && fb == cb) ||
                      (fw == 'c' && cw == 'm' && fb == cb && (kind == 1 || kind == 2));
            if (!ok) return false;
            f = fe; c = ce; continue;
        }
        if (*f == '@') {
            char *e; long k = strtol(f + 1, &e, 10);
            if (*c == 'R') { c++; f = e; continue; }
            if (*c == 'P') { char *e2; long k2 = strtol(c + 1, &e2, 10); if (e2 == c + 1 || !tvc_one_arg(call, k, k2)) return false; c = e2; f = e; continue; }
            return false;
        }
        if (*f == 'P' && *c == 'P') {
            char *e, *e2; long k = strtol(f + 1, &e, 10), k2 = strtol(c + 1, &e2, 10);
            if (e == f + 1 || e2 == c + 1 || !tvc_one_arg(call, k, k2)) return false;
            f = e; c = e2; continue;
        }
        if (*f != *c) return false;
        f++; c++;
    }
    return *f == *c;
}
static const IrValue *tvc_ret_of(const IrBlock *b) {
    for (int i = 0; b && i < 16; i++, b = b->term.a) {
        if (b->term.kind == IR_TERM_RET) return b->term.cond;
        if (b->term.kind != IR_TERM_BR) return NULL;
    }
    return NULL;
}
static const IrFunc *tvc_func(const IrFunc *mod, const IrName *n) {
    for (const IrFunc *g = mod; n && g; g = g->next)
        if (g->name && g->name->length == n->length && memcmp(g->name->name, n->name, (size_t)n->length) == 0) return g;
    return NULL;
}
static const IrInstr **tvc_defs(const IrFunc *f, int32_t *nv) {
    *nv = f->next_value_id > 0 ? f->next_value_id : 1;
    const IrInstr **d = calloc((size_t)*nv, sizeof *d);
    if (!d) return NULL;
    for (const IrBlock *b = f->blocks; b; b = b->next)
        for (const IrInstr *x = b->instrs; x; x = x->next)
            if (x->result && x->result->id >= 0 && x->result->id < *nv) d[x->result->id] = x;
    return d;
}
static bool tvc_form(const IrFunc *f, const IrInstr **def, int32_t nv, const IrFunc *g, const IrInstr *call,
                     const IrBlock *at, const IrInstr *x, TvText *b) {
    TvCt C; memset(&C, 0, sizeof C);
    C.f = f; C.call = call; C.g = g; C.def = def; C.nv = nv; C.b = b;
    if (!call) C.ret = tvc_ret_of(at);
    tvc_put(&C, x->op == IR_ASSERT ? "A:" : "S:");
    tvc_val(&C, x->n_operands >= 1 ? x->operands[0] : NULL, 0);
    free(C.q);
    return true;
}
static int tv_contracts(const IrFunc *mod, bool report_only) {
    int bad = 0, seen = 0, matched = 0;
    TvText fb = {0}, cb = {0};
    for (const IrFunc *f = mod; f; f = f->next) {                          // f: a caller
        if (f->is_extern || f->incomplete) continue;
        int32_t nv; const IrInstr **def = NULL;
        for (const IrBlock *b = f->blocks; b; b = b->next)
            for (const IrInstr *x = b->instrs; x; x = x->next) {
                if (!x->ct || !x->ct_call || (x->op != IR_ASSERT && x->op != IR_ASSUME)) continue;
                const IrFunc *g = tvc_func(mod, x->ct_call->aux.callee);
                if (!g || g->is_extern || g->incomplete) continue;           // an extern's contract is believed
                if (!def && !(def = tvc_defs(f, &nv))) return bad;
                tvc_form(f, def, nv, g, x->ct_call, b, x, &cb);
                // the function's own instances of the same contract position
                int32_t gnv; const IrInstr **gdef = tvc_defs(g, &gnv);
                int own = 0, same = 0;
                char *want = NULL;
                for (const IrBlock *gb = g->blocks; gdef && gb; gb = gb->next)
                    for (const IrInstr *y = gb->instrs; y; y = y->next) {
                        if (y->ct != x->ct || y->ct_call || (y->op != IR_ASSERT && y->op != IR_ASSUME)) continue;
                        own++;
                        if (tvc_form(g, gdef, gnv, g, NULL, gb, y, &fb) &&
                            tvc_match(fb.s + 2, cb.s + 2, x->ct >> 24, x->ct_call, g)) same++;
                        else if (!want) { want = tvc_grow(NULL, strlen(fb.s) + 1); strcpy(want, fb.s); }
                    }
                free(gdef);
                // a `requires` the function does not assume is safe (it assumes less); an `ensures` or
                // a result bound a caller assumes must be asserted by the function, at every return
                bool assumes = x->op == IR_ASSUME;
                bool ok = own == 0 ? !assumes : same == own;
                seen++; matched += own > 0 && same == own;
                if (!ok) {
                    bad++;
                    if (bad <= 20 || report_only)
                        fprintf(stderr, "%s: TV-CONTRACT in %.*s, %s at line %ld: contract %d.%d.%d of %.*s is not "
                                "the function's own (caller %s, function %s)\n",
                                report_only ? "ir-verify" : "internal error: ir type check",
                                f->name ? (int)f->name->length : 1, f->name ? f->name->name : "?",
                                tv_opname(x->op), (long)x->line, x->ct >> 24, (x->ct >> 8) & 0xffff, x->ct & 0xff,
                                (int)g->name->length, g->name->name, cb.s,
                                own == 0 ? "(none)" : want ? want : "?");
                }
                free(want);
            }
        free(def);
    }
    free(fb.s); free(cb.s);
    if (getenv("LAIN_TV_CT_STATS") && seen)        // a measurement: how many instances were compared
        fprintf(stderr, "ir-verify: contracts: %d caller instances, %d matched the function's own, %d refused\n", seen, matched, bad);
    return bad;
}
// After lowering, and after the last pass that rewrites instructions (before the C backend): true
// when any function breaks the judgement (exit 70). LAIN_TV=report prints every violation and
// refuses nothing (the measurement mode).
static bool ir_type_verify_module(const IrFunc *mod) {
    const char *e = getenv("LAIN_TV");
    bool report = e && strncmp(e, "report", 6) == 0, off = e && strcmp(e, "off") == 0;
    tv_width = e && strcmp(e, "report-width") == 0;
    tv_agg = tv_class("LAIN_TV_AGG", TV_ON_AGG);
    tv_null = tv_class("LAIN_TV_NULL", TV_ON_NULL);      // each class alone: its fix's link turns it on
    tv_cond = tv_class("LAIN_TV_COND", TV_ON_COND);
    tv_opw = tv_class("LAIN_TV_OPW", TV_ON_OPW);
    if (off) return false;
    int n = 0;
    for (const IrFunc *f = mod; f; f = f->next) if (!f->is_extern) n += ir_type_verify(f, mod, report);
    n += tv_contracts(mod, report);
    return n > 0 && !report;
}
#endif
