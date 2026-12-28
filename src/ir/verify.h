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
    // stand where one is required, while a sentinel slice may fill a plain slot (strict mode, av2).
    if (tv_agg && want->kind == IRT_SLICE && want->sentinel && t->kind == IRT_SLICE && !t->sentinel) return false;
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

// Today's slot convention (until the aggregate lowering, TV_ON_AGG): an array local's slot is typed
// as a pointer to its first element. Read whole, it gives the array the alloca holds.
static bool tv_slot_array(const TvCtx *T, const IrValue *a, const IrType *t) {
    const IrInstr *d = tv_def(T, a);
    return t && t->kind == IRT_ARRAY && d && d->op == IR_ALLOCA && d->aux.alloca_ty &&
           tv_same(d->aux.alloca_ty, t, 0) && a->type && tv_same(a->type->elem, t->elem, 0);
}
// ── the judgement, one instruction ─────────────────────────────────────────────────────────────
static void tv_rule(TvCtx *T, const IrInstr *x) {
    const IrValue *r = x->result;
    const IrValue *a = x->n_operands >= 1 ? x->operands[0] : NULL, *b = x->n_operands >= 2 ? x->operands[1] : NULL;
    for (int k = 0; k < x->n_operands; k++)
        TV_NEED(x->operands[k] && x->operands[k]->type, "TV-OPERAND", "an operand with no value or no type", NULL, NULL);
    switch (x->op) {
        case IR_LOAD:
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
            TV_NEED(tv_kind(a, IRT_PTR), "TV-STORE", "the place is not a pointer", NULL, tv_t(a));
            TV_NEED(b && (tv_voidptr(a->type) || tv_fits(T, x, a->type->elem, b) ||
                          (b->type->kind == IRT_VECTOR && tv_same(a->type->elem, b->type->elem, 0))),   // a wide store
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
            }
            return;
        case IR_SHL: case IR_LSHR: case IR_ASHR:
            TV_NEED(x->n_operands == 2 && r && tv_same(a->type, r->type, 0), "TV-SHIFT", "the shifted value is not the result's type", tv_t(r), tv_t(a));
            TV_NEED(tv_int(b) || tv_kind(b, IRT_VECTOR), "TV-SHIFT", "the shift count is not an integer", NULL, tv_t(b));
            return;
        case IR_NEG: case IR_BNOT: case IR_CTZ: case IR_CLZ: case IR_POPCOUNT:
            TV_NEED(x->n_operands == 1 && r && tv_numeric(a->type), "TV-UNARY", "one numeric operand and a result", NULL, tv_t(a));
            if (x->op == IR_NEG || x->op == IR_BNOT)
                TV_NEED(tv_fits(T, x, r->type, a), "TV-UNARY", "the operand is not the result's type", r->type, a->type);
            return;
        case IR_ICMP:
            TV_NEED(x->n_operands == 2 && r, "TV-ICMP", "two operands and a result", NULL, NULL);
            TV_NEED(tv_same(a->type, b->type, 0) || tv_fits(T, x, a->type, b) || tv_fits(T, x, b->type, a) ||
                    (a->type->kind == IRT_VECTOR && tv_fits(T, x, a->type->elem, b)) ||
                    (b->type->kind == IRT_VECTOR && tv_fits(T, x, b->type->elem, a)), "TV-ICMP", "the two sides differ", a->type, b->type);
            TV_NEED(tv_kind(r, IRT_BOOL) || tv_kind(r, IRT_VECTOR), "TV-ICMP", "the result is not a bool", NULL, r->type);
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
                case IR_CAST_FTOI: TV_NEED(s->kind == IRT_FLOAT && t->kind == IRT_INT, "TV-CAST", "float to int from a non-float", t, s); return;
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
        for (const IrInstr *x = b->instrs; x; x = x->next) tv_rule(&T, x);
        tv_term(&T, b, b->id >= 0 && b->id < nb && seen[b->id]);
    }
    free(T.def); free(seen); free(work);
    return T.nbad;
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
    if (off) return false;
    int n = 0;
    for (const IrFunc *f = mod; f; f = f->next) if (!f->is_extern) n += ir_type_verify(f, mod, report);
    return n > 0 && !report;
}
#endif
