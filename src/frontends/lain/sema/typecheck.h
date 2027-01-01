#ifndef SEMA_TYPECHECK_H
#define SEMA_TYPECHECK_H

#include <limits.h>
#include "../ast.h"
#include "resolve.h"
#include "resolve.h"
#include "ranges.h" // Range analysis

extern Arena *sema_arena;
extern DeclList *sema_decls;
extern Type *current_return_type;
static Type *union_lower(Type *u);   // sema/monomorph.h: `T | M` as its synthesized enum
extern Decl *current_function_decl; // Defined in sema.h
extern RangeTable *sema_ranges;     // Defined in sema.h
extern bool sema_in_unsafe_block;   // Defined in sema.h
extern bool sema_walk_phase;        // Defined in sema.h
extern bool sema_addr_of_context;   // Defined in sema.h — set by EXPR_ADDR to relax &arr[len]

// ...



// ...



/*─────────────────────────────────────────────────────────────────╗
│ 1) Helpers to get a builtin “int” Type* only once               │
╚─────────────────────────────────────────────────────────────────*/

// The default for a naked literal is i32 — but a literal whose VALUE does not fit i32 is not
// an i32, and typing it one silently TRUNCATED it: `var x i64 = 5000000000` became 705032704.
// The old back end never noticed because it pastes the literal into a C initializer and lets
// the C compiler pick the type; anything that materialises a typed value sees the lie.
static Type *get_builtin_i64_type(void) {
  static Type *i64_ty = NULL;
  if (!i64_ty) {
    Id *id = arena_push_aligned(sema_arena, Id);
    id->name = "i64";
    id->length = 3;
    i64_ty = type_simple(sema_arena, id);
  }
  return i64_ty;
}
static Type *sa_u64_type(void) {                // a shift of constants that needs all 64 bits
  static Type *u64_ty = NULL;
  if (!u64_ty) {
    Id *id = arena_push_aligned(sema_arena, Id);
    id->name = "u64";
    id->length = 3;
    u64_ty = type_simple(sema_arena, id);
  }
  return u64_ty;
}
Type *get_builtin_i32_type(void) {
  // Q-002 / int-removal: the default integer type for naked literals
  // is i32. The function name is kept for historical reasons but the
  // returned Type is concretely i32.
  static Type *int_ty = NULL;
  if (!int_ty) {
    Id *id = arena_push_aligned(sema_arena, Id);
    id->name = "i32";
    id->length = 3;
    int_ty = type_simple(sema_arena, id);
  }
  return int_ty;
}

// ★ `bool` IS NOT AN INTEGER (spec 07: "an implicit conversion between integer types and bool
// is ill-formed"). The front end typed `true`, `false`, every comparison and every `and`/`or`/`!`
// as i32, so the rule could not be enforced — refusing int→bool would have refused
// `var b bool = false` — and `take(true)` for a usize, `take(1)` for a bool, `return a < b` from
// an i32 function and `n + (a < b)` all compiled. A boolean is now typed `bool` where it is made.
static Type *get_builtin_bool_type(void) {
  static Type *bool_ty = NULL;
  if (!bool_ty) {
    Id *id = arena_push_aligned(sema_arena, Id);
    id->name = "bool";
    id->length = 4;
    bool_ty = type_simple(sema_arena, id);
  }
  return bool_ty;
}

Type *get_builtin_u8_type(void) {
  static Type *u8_ty = NULL;
  if (!u8_ty) {
    // make a fake Id for “u8”
    Id *id = arena_push_aligned(sema_arena, Id);
    id->name = "u8";
    id->length = 2;
    u8_ty = type_simple(sema_arena, id);
  }
  return u8_ty;
}

/*─────────────────────────────────────────────────────────────────╗
│ 1b) Implicit integer widening helpers                          │
╚─────────────────────────────────────────────────────────────────*/

// Q-002 helpers: parse iN / uN. Returns 0 if not an iN/uN type.
// On success, *out_bits is the N (1..64), *out_signed is true for iN.
//
// ★ AN ALIAS IS ITS BASE TO EVERY TYPE TEST (ra1). parse_iN_uN, is_integer_type, is_float_type, is_bool_type,
// type_integer_range and integer_rank look through a type alias themselves. Each caller had to resolve it first,
// and the binary operators did not: an i64 alias was "not an integer", the result fell to the default i32,
// `x >> 1` was truncated, and an index computed from it read out of bounds in safe code.
static Type *resolve_type_alias(Type *t);
static bool is_float_type(Type *t);
static int parse_iN_uN(Type *t, int *out_bits, bool *out_signed) {
    t = resolve_type_alias(t);
    if (!t || t->kind != TYPE_SIMPLE || !t->base_type) return 0;
    // P2/Stage0: width is authoritative — set eagerly in type_simple. The lazy
    // branch remains only as a fallback for any Type built without the
    // constructor (int_width_cache still 0 = uncomputed there).
    if (t->int_width_cache == 0) {
        ast_parse_int_width(t->base_type->name, t->base_type->length,
                            &t->int_width_cache, &t->int_signed_cache);
    }
    if (t->int_width_cache < 0) return 0;
    *out_bits   = t->int_width_cache;
    *out_signed = t->int_signed_cache;
    return 1;
}

static bool is_integer_type(Type *t) {
    t = resolve_type_alias(t);
    if (!t || t->kind != TYPE_SIMPLE || !t->base_type) return false;
    const char *n = t->base_type->name;
    isize len = t->base_type->length;
    // Generic iN / uN (Q-002: N=1..64)
    int bits; bool sgn;
    if (parse_iN_uN(t, &bits, &sgn)) return true;
    // Pointer-sized.
    if (len == 5 && (memcmp(n,"usize",5)==0 || memcmp(n,"isize",5)==0)) return true;
    // `int` documented alias of i32.
    if (len == 3 && memcmp(n, "int", 3) == 0) return true;
    return false;
}

// An integer type's representation, width and signedness: `usize`/`isize` at the target's pointer
// width, `int` as i32, a refinement alias as its base. Two integer types with one shape are one
// type to an operator with an overflow policy (I.56).
static bool sema_int_shape(Type *t, int *bits, bool *sgn) {
    t = resolve_type_alias(t);
    if (!t || !is_integer_type(t)) return false;
    if (parse_iN_uN(t, bits, sgn)) return true;
    const char *n = t->base_type->name;
    if (t->base_type->length == 5) { *bits = (int)target.pointer_size * 8; *sgn = n[0] == 'i'; return true; }
    *bits = 32; *sgn = true;                                    // `int`
    return true;
}
// ★ THE TYPE AN OPERATOR COMPUTES IN (ra1): an alias's base, never the alias. A refinement alias states bounds of
// the OPERAND, and a result typed as the alias claimed them for itself: with `type P = i32 >= 0 and <= 10`,
// `~x`, `5 +% x`, `5 -| x` and `7 *? x else 3` were taken to lie in 0..10, and `t[~x]` read t[-11].
static Type *sema_operand_type(Type *t) {
    Type *b = t;
    while (b && b->kind == TYPE_COMPTIME) b = b->element_type;
    b = resolve_type_alias(b);
    return b && b->kind == TYPE_SIMPLE && (is_integer_type(b) || is_float_type(b)) ? b : t;
}
// A type of size 0 in C: a struct with nothing but such fields, an array of them (hole 59). The fields' types
// are read through find_struct_decl, so an instance of a generic is one by its own fields.
static DeclStruct *find_struct_decl(Id *struct_name);
static bool sema_zero_size(Type *t, int depth) {
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    t = resolve_type_alias(t);
    if (!t || depth > 32) return false;
    if (t->kind == TYPE_ARRAY) return t->array_len == 0 || (t->array_len > 0 && sema_zero_size(t->element_type, depth + 1));
    DeclStruct *sd = t->kind == TYPE_SIMPLE && t->base_type ? find_struct_decl(t->base_type) : NULL;
    if (!sd) return false;
    for (DeclList *f = sd->fields; f; f = f->next)
        if (f->decl && f->decl->kind == DECL_VARIABLE && !sema_zero_size(f->decl->as.variable_decl.type, depth + 1)) return false;
    return true;
}
// An integer literal, negated or not: it has no type of its own to insist on.
static bool sema_int_literal_operand(Expr *x) {
    if (x && x->kind == EXPR_UNARY && x->as.unary_expr.op == TOKEN_MINUS) x = x->as.unary_expr.right;
    return x && x->kind == EXPR_LITERAL && !x->as.literal_expr.is_bool;
}
// Plain arithmetic, `+ - * /`: its type is the one the compiler chose so that it cannot overflow
// (`x + 1` on an i32 is an i33, spec 07 rank), not one the program states.
static bool sema_widened_operand(Expr *x) {
    if (!x || x->kind != EXPR_BINARY) return false;
    TokenKind k = x->as.binary_expr.op;
    return k == TOKEN_PLUS || k == TOKEN_MINUS || k == TOKEN_ASTERISK || k == TOKEN_SLASH;
}
// Every value of an integer type of shape (bb, bs) is one of shape (ab, as).
static bool sema_int_shape_holds(int ab, bool as, int bb, bool bs) {
    if (as == bs) return ab >= bb;
    return as && ab > bb;                                    // a signed type holds a narrower unsigned one
}

static bool is_bool_type(Type *t) {
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    t = resolve_type_alias(t);
    if (!t || t->kind != TYPE_SIMPLE || !t->base_type) return false;
    return t->base_type->length == 4 && memcmp(t->base_type->name, "bool", 4) == 0;
}

static bool is_float_type(Type *t);
// A float literal, negated or not, takes the float type `t` (I.161): the literal node and every
// `-` above it, so the constant is lowered, and rounds, in that type.
static void sema_float_literal_as(Expr *x, Type *t) {
    Expr *leaf = x;
    while (leaf && leaf->kind == EXPR_UNARY && leaf->as.unary_expr.op == TOKEN_MINUS) leaf = leaf->as.unary_expr.right;
    if (!leaf || leaf->kind != EXPR_FLOAT_LITERAL) return;
    for (Expr *q = x; q; q = (q->kind == EXPR_UNARY && q->as.unary_expr.op == TOKEN_MINUS) ? q->as.unary_expr.right : NULL) {
        if (q->kind != EXPR_UNARY && q->kind != EXPR_FLOAT_LITERAL) return;
        q->type = t;
        if (q->kind == EXPR_FLOAT_LITERAL) return;
    }
}
// One of the two is a bool and the other a number: no implicit conversion joins them (spec 7).
static bool sema_bool_is_one_side(Type *a, Type *b) {
    while (a && a->kind == TYPE_COMPTIME) a = a->element_type;
    while (b && b->kind == TYPE_COMPTIME) b = b->element_type;
    a = resolve_type_alias(a); b = resolve_type_alias(b);
    bool ab = is_bool_type(a), bb = is_bool_type(b);
    return (ab && (is_integer_type(b) || is_float_type(b))) || (bb && (is_integer_type(a) || is_float_type(a)));
}
// The one float literal of a comparison takes the other side's type (spec 7: `x == 0.1` on an f32
// asks whether x is the f32 nearest 0.1). Two literals compare in f64.
static void sema_float_literal_operand(Expr *l, Expr *r) {
    Expr *a = l, *b = r;
    while (a && a->kind == EXPR_UNARY && a->as.unary_expr.op == TOKEN_MINUS) a = a->as.unary_expr.right;
    while (b && b->kind == EXPR_UNARY && b->as.unary_expr.op == TOKEN_MINUS) b = b->as.unary_expr.right;
    bool al = a && a->kind == EXPR_FLOAT_LITERAL, bl = b && b->kind == EXPR_FLOAT_LITERAL;
    if (al == bl) return;
    Type *t = al ? r->type : l->type;
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    t = resolve_type_alias(t);
    if (is_float_type(t)) sema_float_literal_as(al ? l : r, t);
}
static bool is_float_type(Type *t) {
    t = resolve_type_alias(t);
    if (!t || t->kind != TYPE_SIMPLE || !t->base_type) return false;
    if (t->base_type->length == 5 && memcmp(t->base_type->name, "float", 5) == 0) return true;
    return t->base_type->length == 3 &&
           (memcmp(t->base_type->name, "f32", 3) == 0 ||
            memcmp(t->base_type->name, "f64", 3) == 0);
}

// P2/S3: reject an implicit float<->int conversion at a boundary (lossy — Lain
// requires an explicit `as` cast). Exits with E012 on violation.
static void reject_float_int_mismatch(Type *from, Type *to, isize line, isize col,
                                      const char *what, const char *label) {
    if ((is_float_type(from) && is_integer_type(to)) ||
        (is_integer_type(from) && is_float_type(to))) {
        fprintf(stderr, "[E012] Error Ln %li, Col %li: implicit conversion between "
            "float and integer in %s '%s' — use an explicit 'as' cast.\n",
            (long)line, (long)col, what, label ? label : "");
        diagnostic_show_line(line, col);
        exit(1);
    }
}

// P2/S2: the refinement interval carried ON a type. Reads the cached `refine`
// field; if empty, derives it from a refinement alias's constraints (`type Small
// = i32 >= 0 and <= 9`) and CACHES it on the node — the type-level home of the
// value-range refinement, dual-written with the alias-constraint machinery. The
// canonical `refine` field is what a later subsumption relation (S3) and the
// LLVM `!range` lowering will read, instead of a name-keyed side lookup.
static ExprList *alias_constraints_for(Type *t);   // defined below (needs sema_lookup)
static Refinement type_refine_interval(Type *t) {
    Refinement none = { false, 0, 0 };
    if (!t) return none;
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    if (!t) return none;
    if (t->refine.known) return t->refine;
    ExprList *cs = alias_constraints_for(t);
    if (cs) {
        Range r = range_from_refinement_constraints(cs);
        if (r.known) {
            t->refine.known = true; t->refine.lo = r.min; t->refine.hi = r.max;
            return t->refine;
        }
    }
    return none;
}

// Q-002 Phase 5 helpers: range of a sized integer type and fit check.
// Returns 1 if t has a known fixed-width integer range; sets *out_lo/*out_hi.
// Handles iN/uN with N ∈ [1, 64] plus legacy `int` (treated as i32).
// Non-static so ranges.h (included earlier) can forward-declare it.
int type_integer_range(Type *t, long long *out_lo, long long *out_hi) {
    t = resolve_type_alias(t);
    if (!t || t->kind != TYPE_SIMPLE || !t->base_type) return 0;
    int bits; bool sgn;
    if (parse_iN_uN(t, &bits, &sgn)) {
        if (bits > 64) return 0;   // a WIDE type (Phase 7) has no long long range, and `1LL << 64` is UB
        if (sgn) {
            // i64: half-bound trick to avoid signed overflow with 1LL<<63.
            if (bits == 64) {
                *out_lo = LLONG_MIN;
                *out_hi = LLONG_MAX;
            } else {
                *out_lo = -(1LL << (bits - 1));
                *out_hi =  (1LL << (bits - 1)) - 1;
            }
        } else {
            *out_lo = 0;
            if (bits >= 63) {
                *out_hi = LLONG_MAX;  // uN with N ∈ [63, 64] approximated
            } else {
                *out_hi = (1LL << bits) - 1;
            }
        }
        return 1;
    }
    // `int` alias → i32 range.
    const char *n = t->base_type->name;
    isize len = t->base_type->length;
    if (len == 3 && memcmp(n, "int", 3) == 0) {
        *out_lo = -2147483648LL;
        *out_hi =  2147483647LL;
        return 1;
    }
    // P2/S2: a refinement alias (`type Small = i32 >= 0 and <= 9`) has no builtin
    // width, but its refinement interval IS its integer range — read it from the
    // type. Additive: this path previously returned 0 (unknown), so callers that
    // fell back to a rank/permissive comparison now get the tighter, sound range
    // that already travels with the type.
    Refinement rf = type_refine_interval(t);
    if (rf.known) {
        *out_lo = rf.lo;
        *out_hi = rf.hi;
        return 1;
    }
    return 0;
}

// ★ `check_value_fits_type` IS DELETED. It was the legacy BOUNDARY-FIT check — "does this value's
// range fit the target type" — at assignment, return, call argument, struct field initialiser, enum
// payload, arithmetic result, negation and cast. With the seam set it returned true immediately, so
// every one of those rejections was already dead, and the sovereign engine answers them as
// VRA_OVERFLOW / vra_check_narrow. Each site was verified with a written violation the engine refuses
// before this came out, which is what closes D-47 (it recorded three of them as UNCOVERED).
//
// Its fail-open WINDOW is worth remembering rather than mourning: a range whose extremum sat within
// 4096 of INT64_MAX was treated as "no info", which is how an unsigned product wrap was missed once.
// A per-site obligation in the IR has no such window.

// P2/S3: true static integer-type subsumption — does EVERY value of `from`
// fit in `to`? Compares the exact [lo,hi] type ranges, so it is correct for
// BOTH width and signedness (unlike rank comparison, which wrongly makes
// i32 <: u32 and i8 <: u8). Returns false if either type has no fixed range
// (usize/isize/unknown) — the caller decides what to do with that.
static bool int_type_subsumes(Type *from, Type *to) {
    long long flo, fhi, tlo, thi;
    if (!type_integer_range(from, &flo, &fhi)) return false;
    if (!type_integer_range(to,   &tlo, &thi)) return false;
    return flo >= tlo && fhi <= thi;
}

// An implicit integer narrowing is the IR's question now (vra_check_narrow, at every narrowing
// site: assignment, return, argument, field, payload). The front end's reject_lossy_int_conversion
// returned on every path once that landed, and was deleted with its two helpers.

// Rank in the implicit widening order (Q-002 extended).
// Rank is essentially the container bit-width category:
//   N=1..8  → 1     (8-bit container)
//   N=9..16 → 2     (16-bit container)
//   N=17..32→ 3     (32-bit container)
//   N=33..64→ 4     (64-bit container)
//   usize/isize → 5 (pointer-sized, may be 32 or 64)
//   int → 3         (default i32 monomorphization)
int integer_rank(Type *t);
int integer_rank(Type *t) {
    t = resolve_type_alias(t);
    if (!t || t->kind != TYPE_SIMPLE || !t->base_type) return 0;
    int bits; bool sgn;
    if (parse_iN_uN(t, &bits, &sgn)) {
        if (bits <= 8) return 1;
        if (bits <= 16) return 2;
        if (bits <= 32) return 3;
        if (bits > 64) return 6;   // a WIDE type (Phase 7) is wider than every named one
        return 4;  // 33..64
    }
    const char *n = t->base_type->name;
    isize len = t->base_type->length;
    if (len == 5 && (memcmp(n,"usize",5)==0 || memcmp(n,"isize",5)==0)) return 5;
    if (len == 3 && memcmp(n, "int", 3) == 0) return 3;  // alias of i32
    return 0;
}

// ★ THE COMMON TYPE OF TWO INTEGERS (wi1), of `& | ^`, and of `+ - *` when the exact result would not fit 64
// bits. f(a, b) and f(b, a) are one type: nothing here asks which operand is on the left. It compared RANKS,
// and a rank is a container: every width from 33 to 64 is one. `(a + b) | y` with an i64 y took the i33 of
// the sum, `|` owes no overflow check, and `z >> 32` was proved to be at most 0 while the C had all of y; and
// at a tie the left type won, so `x & y` with x an i64 and y a u64 was an i64 the proofs took for y's sign.
// Each indexed out of bounds, in safe code.
//
//   - one sign: the wider;
//   - a signed type wider than the unsigned one holds both, and is it;
//   - else, at a width C has, the unsigned type: C converts there;
//   - else no C type wraps at that width (`u5 | i3` with -1 was 255 in the C and 31 in the IR): the signed type
//     of one more bit holds both, or the unsigned one if the signed operand cannot be negative (`nna`, `nnb`),
//     by its type's bounds or as a constant. Never by what a branch proved: an expression has one type wherever
//     it stands. One more bit is at most 64, as 64 is a width C has.
//
// The result carries no bounds: `5 | x` is an i32, not the 5 its left operand is.
static Type *make_int_type(int width, bool is_signed);
static bool sema_int_shape(Type *t, int *bits, bool *sgn);
static Type *sema_unbounded(Type *t) {
    if (!t || !t->refine.known) return t;
    Type *u = arena_push_aligned(sema_arena, Type);
    *u = *t; u->refine.known = false;
    return u;
}
static Type *common_integer_type(Type *a, Type *b, bool nna, bool nnb) {
    int wa, wb; bool sa, sb;
    if (!sema_int_shape(a, &wa, &sa) || !sema_int_shape(b, &wb, &sb))
        return sema_unbounded(integer_rank(a) >= integer_rank(b) ? a : b);
    if (sa == sb) {
        Type *ra = resolve_type_alias(a);                // at one width `usize` beside a u64 is a usize, the higher rank
        bool a_size = ra->base_type->length == 5 && !memcmp(ra->base_type->name + 1, "size", 4);
        return sema_unbounded(wa > wb || (wa == wb && a_size) ? a : b);
    }
    Type *s = sa ? a : b, *u = sa ? b : a;
    int ws = sa ? wa : wb, wu = sa ? wb : wa;
    if (ws > wu) return sema_unbounded(s);
    if (wu == 8 || wu == 16 || wu == 32 || wu >= 64 || (sa ? nna : nnb)) return sema_unbounded(u);
    return make_int_type(wu + 1, true);
}
static bool sema_type_nonneg(Type *t) { return t && t->refine.known && t->refine.lo >= 0; }
// `/` and `%` are not symmetric: a remainder, and a quotient by an unsigned divisor, fit the DIVIDEND's type
// whatever the divisor's sign (-7 % 3 is -1). Of mixed signs they are computed in i64 and land checked in the
// type of the higher rank, the dividend's at a tie (I.198).
static Type *quotient_integer_type(Type *a, Type *b) {
    int wa, wb; bool sa, sb;
    if (sema_int_shape(a, &wa, &sa) && sema_int_shape(b, &wb, &sb) && sa != sb)
        return sema_unbounded(integer_rank(a) >= integer_rank(b) ? a : b);
    return common_integer_type(a, b, false, false);
}
static Type *wider_integer_type(Type *a, Type *b, TokenKind op) {
    if (op == TOKEN_SLASH || op == TOKEN_PERCENT) return quotient_integer_type(a, b);
    return common_integer_type(a, b, sema_type_nonneg(a), sema_type_nonneg(b));
}

// Contracts plan, Phase 7: the operands of a comparison are exact up to 128 bits (sema_exact_operand).
// True only while sema_exact_type asks path_f_result_type for an exact width: the ceiling is 128
// then, and 64 everywhere else.
static bool sema_exact_now = false;
// Nonzero while a parameter's refinement is typed: `i usize <= n - 2` is a comparison, but it states
// the parameter's range in the 64-bit terms the range table and the callers' checks read (n - 2 owed),
// so it keeps the 64-bit rule.
static int sema_exact_off = 0;
// A WIDE type: an integer past 64 bits, which only make_int_type builds.
static bool sema_is_wide(Type *t) {
    return t && t->kind == TYPE_SIMPLE && t->int_width_cache > 64;
}

// F3.5 Path-F: build a fresh iN/uN Lain type by width (the interned constructor
// dedups). `id()` does not copy the name bytes, so the buffer is arena-owned.
// A WIDE width (65..128, Phase 7) is built here and nowhere else: it is not interned, so a source
// `u128` finds the interned name, which is no integer, and names nothing.
static Type *make_int_type(int width, bool is_signed) {
    char buf[8];
    int n = snprintf(buf, sizeof buf, "%c%d", is_signed ? 'i' : 'u', width);
    char *stored = arena_push_many(sema_arena, char, (isize)n);
    memcpy(stored, buf, (size_t)n);
    if (width > 64) {
        Type *t = arena_push_aligned(sema_arena, Type);
        memset(t, 0, sizeof *t);
        t->kind = TYPE_SIMPLE; t->mode = MODE_SHARED;
        t->base_type = id(sema_arena, (isize)n, stored);
        t->int_width_cache = (short)width; t->int_signed_cache = is_signed;
        t->canon = t;
        return t;
    }
    return type_simple(sema_arena, id(sema_arena, (isize)n, stored));
}

// F3.5 Path-F: the result type of `a <op> b` is WIDE ENOUGH to hold every value,
// so `+ - *` cannot overflow at the operation — overflow becomes possible only at
// a *narrowing* (checked there, with the cast tiers as the escape). Widths use a
// closed formula (no range arithmetic, so no long-long overflow): add/sub grow by
// one bit (plus a sign bit when an unsigned operand feeds a signed result);
// multiply sums the operand widths. Beyond 64 bits (the i128 ceiling) we fall
// back to max(operands) and the op-level overflow check still guards it. Platform
// types (usize/isize) and non-fixed-width operands are not widened.
static Type *resolve_type_alias(Type *t);   // fwd
static Type *path_f_result_type(Type *a, Type *b, TokenKind op) {
    int wa, wb; bool sa, sb;
    // A division by an ALIAS of a signed integer (`type NonZero = i32 != 0`) is a division by
    // that integer, and must widen like one — or its TYPE_MIN / -1 case stays at native width.
    if (op == TOKEN_SLASH) { a = resolve_type_alias(a); b = resolve_type_alias(b); }
    if (!parse_iN_uN(a, &wa, &sa) || !parse_iN_uN(b, &wb, &sb))
        return wider_integer_type(a, b, op);
    bool rsigned = (op == TOKEN_MINUS) || sa || sb;
    int w;
    if (op == TOKEN_SLASH) {
        // DECIDE-M: a SIGNED quotient needs one bit more than its operands — only
        // TYPE_MIN / -1 uses it, and that is exactly the case C leaves undefined. Computed in
        // the widened type the operation has no UB; the question moves to the narrowing, where
        // the quotient's range decides it. An unsigned quotient never exceeds its dividend.
        if (!(sa && sb)) return wider_integer_type(a, b, op);
        w = (wa > wb ? wa : wb) + 1;
    } else if (op == TOKEN_ASTERISK) {
        w = wa + wb;                                   // product: sum of widths
    } else { // + or -
        if (rsigned) {
            int ea = sa ? wa : wa + 1;                 // unsigned operand needs +1 bit signed
            int eb = sb ? wb : wb + 1;
            w = (ea > eb ? ea : eb) + 1;               // +1 for carry/borrow
        } else {
            w = (wa > wb ? wa : wb) + 1;
        }
    }
    // The ceiling. Past 64 bits: max(operands), and the op-level check guards it. For an operand of
    // a comparison (Phase 7, sema_exact_now), `+ - *` are exact up to 128 bits, and past 128 there
    // is no type: NULL, and the operand keeps the 64-bit rule. A quotient always keeps the 64.
    if (w > 64 && (!sema_exact_now || op == TOKEN_SLASH)) return wider_integer_type(a, b, op);
    if (w > 128) return NULL;
    if (w < 1) w = 1;
    // Fresh per-occurrence node (not the interned core) so the Path-F marker does
    // not pollute every iN; canon still points to the interned core.
    Type *t = arena_push_aligned(sema_arena, Type);
    *t = *make_int_type(w, rsigned);
    t->arith_widened = true;
    return t;
}

// (Q-002 Phase 4 paradigm_b_result_type was reverted.
//  Rationale: `iN op iM = iK` smallest-container widening was
//  cognitively surprising (i8 + i8 = i9). The result type now
//  follows Sprint 10 widening (`iN op iM = max(iN, iM)`); overflow
//  is caught at the assignment boundary via Phase 5 (E086) when
//  the source VRA range doesn't fit the target type.)

static bool can_widen_to(Type *from, Type *to) {
    if (!is_integer_type(from) || !is_integer_type(to)) return false;
    if (from == to) return true;
    long long a, b, c, d;
    // Platform-width types (usize/isize) have no fixed range: fall back to the
    // conservative rank rule for them.
    if (!type_integer_range(from, &a, &b) || !type_integer_range(to, &c, &d))
        return integer_rank(from) <= integer_rank(to);
    // Fixed-width: true range subsumption (correct for width AND signedness,
    // so i32 does NOT widen to u32, nor i8 to u8).
    return int_type_subsumes(from, to);
}

/* ─────────────────────────────────────────────────────────────────╗
│ Sprint 5 (Q-004 step A): pointer-bearing type detection           │
│ A type is "pointer-bearing" if any of its values can carry a      │
│ raw pointer (and therefore borrow tracking is relevant).          │
╚─────────────────────────────────────────────────────────────────*/

// F-022 support: structural type compatibility for argument-vs-field check.
// Conservative: returns true for same simple type, integer widening,
// pointer-to-same-element, or if either operand has no inferred type.
// Returns false on clear mismatches (int vs bool, struct A vs struct B, etc.).
// P2/S1: sound, TOTAL structural core identity — do two types denote the same
// canonical CORE (mode- and refinement-stripped)? The interned `canon` pointer
// is an O(1) fast-path: it is set only to a structurally-identical representative,
// so canon-equal ⇒ core-identical, soundly (mov i32, var i32, i32 all share it).
// When canon is unset or unequal we fall back to a structural, mode-agnostic
// comparison that reads the CURRENT fields — so it stays correct even after an
// in-place mode change (EXPR_ADDR) or generic substitution (which mutate a node
// after construction and would otherwise leave a dedup'd canon stale). Never
// compares ownership mode; sized arrays are core-identical only by node identity
// (their size is a refinement, discharged separately).
static bool core_identical_depth(Type *a, Type *b, int depth) {
    if (a == b) return true;
    if (!a || !b) return false;
    if (depth > 32) return false;                       // cycle/blowup guard
    while (a && a->kind == TYPE_COMPTIME) a = a->element_type;
    while (b && b->kind == TYPE_COMPTIME) b = b->element_type;
    if (a == b) return true;
    if (!a || !b) return false;
    if (a->canon && b->canon && a->canon == b->canon) return true;   // O(1) sound fast-path
    if (a->kind != b->kind) return false;
    switch (a->kind) {
        case TYPE_SIMPLE: {
            if (!a->base_type || !b->base_type) return false;
            if (!id_bytes_equal(a->base_type, b->base_type)) return false;
            // Generic applications: Vec(i32) and Vec(u8) share a name, differ in args.
            if ((a->type_args == NULL) != (b->type_args == NULL)) return false;
            TypeList *pa = a->type_args, *pb = b->type_args;
            while (pa && pb) {
                if (!core_identical_depth(pa->type, pb->type, depth + 1)) return false;
                pa = pa->next; pb = pb->next;
            }
            return pa == NULL && pb == NULL;
        }
        case TYPE_POINTER:
            return core_identical_depth(a->element_type, b->element_type, depth + 1);
        case TYPE_ARRAY:
            if (a->size_expr || b->size_expr) return false;  // sized cores: same-node identity only
            if (a->array_len != b->array_len) return false;
            return core_identical_depth(a->element_type, b->element_type, depth + 1);
        case TYPE_VECTOR:
            if (a->array_len != b->array_len) return false;  // lane count
            return core_identical_depth(a->element_type, b->element_type, depth + 1);
        case TYPE_SLICE:
            if (a->has_sentinel != b->has_sentinel) return false;
            return core_identical_depth(a->element_type, b->element_type, depth + 1);
        case TYPE_UNION: {
            if (!core_identical_depth(a->element_type, b->element_type, depth + 1)) return false;
            IdList *ma = a->union_markers, *mb = b->union_markers;
            while (ma && mb) {
                if (!id_bytes_equal(ma->id, mb->id)) return false;
                ma = ma->next; mb = mb->next;
            }
            return ma == NULL && mb == NULL;
        }
        case TYPE_FUNC: {
            if (a->func_effects != b->func_effects) return false;   // the arrow's row is part of the type
            if (!core_identical_depth(a->element_type, b->element_type, depth + 1)) return false; // return (NULL=void)
            TypeList *pa = a->func_params, *pb = b->func_params;
            while (pa && pb) {
                if (!core_identical_depth(pa->type, pb->type, depth + 1)) return false;
                pa = pa->next; pb = pb->next;
            }
            return pa == NULL && pb == NULL;
        }
        case TYPE_META:
            return true;                                 // every `type` meta is one core
        case TYPE_VARIANT:
            return a->variant == b->variant;
        default:
            return false;
    }
}
static bool core_identical(Type *a, Type *b) { return core_identical_depth(a, b, 0); }

// A scalar `as`-castable type: integer, float, or bool. `as` converts only
// between these (and raw pointers inside unsafe); casting an aggregate
// (struct/enum/array/slice) to/from a scalar is nonsense and emits broken C.
static bool is_castable_scalar(Type *t) {
    if (!t) return false;
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    if (!t || t->kind != TYPE_SIMPLE || !t->base_type) return false;
    if (is_integer_type(t) || is_float_type(t)) return true;  // iN/uN/int/usize/isize/fN
    if (t->base_type->length == 4 && memcmp(t->base_type->name, "bool", 4) == 0) return true;
    if (t->base_type->length == 5 && memcmp(t->base_type->name, "float", 5) == 0) return true; // alias of f64
    return false;
}

static bool types_compatible(Type *from, Type *to) {
    if (!from || !to) return true;  // missing info → skip
    // Unwrap comptime wrappers
    while (from && from->kind == TYPE_COMPTIME) from = from->element_type;
    while (to && to->kind == TYPE_COMPTIME) to = to->element_type;
    if (!from || !to) return true;
    // P2/Stage0: canonical CORE identity — total across ownership modes, so
    // `mov i32` matches `i32` by pointer instead of falling to strncmp.
    if (core_identical(from, to)) return true;
    // Integer widening
    if (is_integer_type(from) && is_integer_type(to)) {
        return can_widen_to(from, to);
    }
    if (from->kind != to->kind) return false;
    switch (from->kind) {
        case TYPE_SIMPLE: {
            if (!from->base_type || !to->base_type) return true;
            if (from->base_type->length != to->base_type->length) return false;
            return strncmp(from->base_type->name, to->base_type->name,
                           from->base_type->length) == 0;
        }
        case TYPE_POINTER:
            return types_compatible(from->element_type, to->element_type);
        case TYPE_ARRAY:
            // Same element; length must match when both known
            if (!types_compatible(from->element_type, to->element_type)) return false;
            if (from->array_len >= 0 && to->array_len >= 0 &&
                from->array_len != to->array_len) return false;
            return true;
        case TYPE_SLICE:
            return types_compatible(from->element_type, to->element_type);
        default:
            return false; // P2/S3: sound — an unhandled kind is not assumed compatible
    }
}

// ★ A FUNCTION NAMED AS A MEMBER, NOT CALLED: `p.helper` with `func helper(p P)` in scope. UFCS
// makes `p.helper()` the call `helper(p)`; without the parentheses there is nothing to call and no
// field to read. It reached lowering as an unresolved member and was refused as E100 "not
// supported by the code generator yet", which reads like a missing feature.
static bool sema_member_is_callee = false;
// The member expression an assignment STORES to (STMT_ASSIGN sets it while typing its target): its
// write through a raw pointer is E009's to report, with E009's text, not a read (I.125).
static Expr *sema_store_target = NULL;
static void type_describe(Type *t, char *buf, size_t cap);
static void sema_report_function_as_member(Expr *e, Type *t) {
    char tb[128]; type_describe(t, tb, sizeof tb);
    int ml = (int)e->as.member_expr.member->length; const char *mn = e->as.member_expr.member->name;
    fprintf(stderr, "[E128] Error Ln %li, Col %li: '%.*s' is a function, not a member of '%s': call "
            "it, `x.%.*s()`, which is `%.*s(x)`.\n", (long)e->line, (long)e->col, ml, mn, tb, ml, mn,
            ml, mn);
    diagnostic_show_line(e->line, e->col);
    exit(1);
}

// P2/S3: render a Type into `buf` for diagnostics (best-effort, a couple of
// levels of pointer/slice/array nesting; falls back to "?").
// A union `T | m1 | ...`, as written or as the enum it lowers to (I.129: a message about one gave
// advice for a struct or an integer).
static bool type_is_union(Type *t) {
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    if (!t) return false;
    if (t->kind == TYPE_UNION) return true;
    if (t->kind != TYPE_SIMPLE || !t->base_type || t->base_type->length <= 0 || t->base_type->length >= 255) return false;
    char nm[256]; memcpy(nm, t->base_type->name, (size_t)t->base_type->length); nm[t->base_type->length] = '\0';
    Symbol *s = sema_lookup(nm);
    return s && s->decl && s->decl->kind == DECL_ENUM && s->decl->as.enum_decl.is_union;
}

static bool mono_describe_renamed(Id *name, char *buf, size_t cap);   // sema/monomorph.h
static void type_describe_elem(Type *e, char *inner, size_t cap) {
    type_describe(e, inner, cap);
    while (e && e->kind == TYPE_COMPTIME) e = e->element_type;
    if (!e || e->kind != TYPE_SIMPLE || !e->base_type) return;
    const char *bn = e->base_type->name; size_t bl = (size_t)e->base_type->length, n = strlen(inner);
    bool refined = memchr(bn, '<', bl) || memchr(bn, '>', bl) || memchr(bn, '=', bl);   // only an inline one
    if (!refined || n + 3 > cap) return;
    memmove(inner + 1, inner, n + 1); inner[0] = '('; inner[n + 1] = ')'; inner[n + 2] = '\0';
}
static void type_describe(Type *t, char *buf, size_t cap) {
    if (cap == 0) return;
    buf[0] = '\0';
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    if (!t) { snprintf(buf, cap, "?"); return; }
    char inner[96];
    switch (t->kind) {
        case TYPE_SIMPLE:
            // A union's synthesized enum (`__U_i32_NotFound`) is shown as the user wrote it,
            // `i32 | NotFound`: the mangled name is the compiler's, and a message comparing two
            // unions printed both mangled (I.96).
            if (t->base_type && t->base_type->length > 4 && strncmp(t->base_type->name, "__U_", 4) == 0) {
                char nm[256];
                int nl = (int)t->base_type->length < 255 ? (int)t->base_type->length : 255;
                memcpy(nm, t->base_type->name, (size_t)nl); nm[nl] = '\0';
                Symbol *us = sema_lookup(nm);
                Decl *ud = us ? us->decl : NULL;
                if (ud && ud->kind == DECL_ENUM && ud->as.enum_decl.is_union && ud->as.enum_decl.variants &&
                    ud->as.enum_decl.variants->fields && ud->as.enum_decl.variants->fields->decl) {
                    type_describe(ud->as.enum_decl.variants->fields->decl->as.variable_decl.type, inner, sizeof inner);
                    size_t o = (size_t)snprintf(buf, cap, "%s", inner);
                    for (Variant *m = ud->as.enum_decl.variants->next; m && o < cap; m = m->next)
                        o += (size_t)snprintf(buf + o, cap - o, " | %.*s", (int)m->name->length, m->name->name);
                    break;
                }
            }
            // An instance whose name was made unique (`Box_i32_2`, I.168) is shown as written.
            if (t->base_type && !t->type_args && mono_describe_renamed(t->base_type, buf, cap)) break;
            if (t->base_type)
                snprintf(buf, cap, "%.*s", (int)t->base_type->length, t->base_type->name);
            else snprintf(buf, cap, "?");
            break;
        case TYPE_POINTER:
            type_describe_elem(t->element_type, inner, sizeof inner);
            snprintf(buf, cap, "*%s", inner);
            break;
        case TYPE_SLICE:
            type_describe_elem(t->element_type, inner, sizeof inner);
            snprintf(buf, cap, t->has_sentinel ? "%s[:0]" : "%s[]", inner);
            break;
        case TYPE_ARRAY:
            type_describe_elem(t->element_type, inner, sizeof inner);
            if (t->array_len >= 0) snprintf(buf, cap, "%s[%lld]", inner, (long long)t->array_len);
            else snprintf(buf, cap, "%s[]", inner);
            break;
        case TYPE_UNION: {  // `T | m1 | m2`: a message about a union said '?' (I.94)
            type_describe(t->element_type, inner, sizeof inner);
            size_t o = (size_t)snprintf(buf, cap, "%s", inner);
            for (IdList *m = t->union_markers; m && o < cap; m = m->next)
                o += (size_t)snprintf(buf + o, cap - o, " | %.*s", (int)m->id->length, m->id->name);
            break;
        }
        case TYPE_VECTOR:   // a message about a vector said '?' (a SIMD receiver's E128)
            type_describe(t->element_type, inner, sizeof inner);
            snprintf(buf, cap, "Vec(%lld, %s)", (long long)t->array_len, inner);
            break;
        case TYPE_FUNC: {   // the parameter types, then the return type; the row is not shown
            size_t o = (size_t)snprintf(buf, cap, "*func(");
            for (TypeList *pt = t->func_params; pt && o < cap; pt = pt->next) {
                type_describe(pt->type, inner, sizeof inner);
                o += (size_t)snprintf(buf + o, cap - o, "%s%s", inner, pt->next ? ", " : "");
            }
            if (o < cap) {
                if (t->element_type) type_describe(t->element_type, inner, sizeof inner);
                o += (size_t)snprintf(buf + o, cap - o, t->element_type ? ") %s" : ")", inner);
            }
            // The row is part of the type: two arrows that differ only in it were both described
            // as '*func(i32) i32', in a message refusing to convert one into the other.
            const char *sep = " effects ";
            if (t->func_effects & EFFECT_IO)      { if (o < cap) o += (size_t)snprintf(buf + o, cap - o, "%sio", sep); sep = ", "; }
            if (t->func_effects & EFFECT_DIVERGE) { if (o < cap) o += (size_t)snprintf(buf + o, cap - o, "%sdiverge", sep); sep = ", "; }
            if (t->func_effects & EFFECT_RAISES)  { if (o < cap) o += (size_t)snprintf(buf + o, cap - o, "%sraises", sep); sep = ", "; }
            if (t->func_effects & EFFECT_ALLOC)   { if (o < cap) o += (size_t)snprintf(buf + o, cap - o, "%salloc", sep); sep = ", "; }
            break;
        }
        default:
            snprintf(buf, cap, "?");
    }
}

// P2/S3: peel refinement/type-alias layers to the underlying base type. A
// refinement alias (`type SmallPos = i32 >= 1`) is registered as a symbol whose
// ->type is the base type and ->decl is the alias; the alias's own refinement
// is enforced separately (E086), so for kind-compatibility it IS its base.
static Type *resolve_type_alias(Type *t) {
    extern Symbol *sema_lookup(const char *name);
    for (int guard = 0; guard < 8; guard++) {
        if (!t || t->kind != TYPE_SIMPLE || !t->base_type) return t;
        if (t->base_type->length == 5 && memcmp(t->base_type->name, "float", 5) == 0) {
            static Type *f32_ty = NULL;
            if (!f32_ty) f32_ty = type_simple(sema_arena, id(sema_arena, 3, "f32"));
            return f32_ty;
        }
        if ((size_t)t->base_type->length >= 128) return t;
        char buf[128];
        memcpy(buf, t->base_type->name, t->base_type->length);
        buf[t->base_type->length] = '\0';
        Symbol *sym = sema_lookup(buf);
        if (sym && sym->decl && sym->decl->kind == DECL_TYPE_ALIAS &&
            sym->type && sym->type != t) {
            t = sym->type;   // peel one alias layer
            continue;
        }
        return t;
    }
    return t;
}

// ── Canonical-type keystone (K1) ─────────────────────────────────────────────
// The best-known CONSTANT interval for a type — the {lo,hi} of {ν:τ | lo≤ν≤hi}.
// Reads the on-type refinement / a refinement alias's constraints; failing that,
// an integer type is bounded by its own full range. ⊤ (known=false) otherwise.
// It is read in place of the name-keyed range table.
static Refinement type_interval(Type *t) {
    Refinement iv = type_refine_interval(t);         // refine field or alias constraints
    if (iv.known) return iv;
    Type *u = t;
    while (u && u->kind == TYPE_COMPTIME) u = u->element_type;
    long long lo, hi;
    if (u && type_integer_range(u, &lo, &hi)) {
        Refinement r = { true, lo, hi };             // an integer type's own range
        return r;
    }
    return iv;                                        // ⊤ — unknown/unbounded
}

// The unified numeric-boundary relation: integer→integer, does the value provably
// fit the target? Source interval = the SOURCE type's own constraint (alias bounds
// / range, sound since enforced) tightened by the VRA range `r`; target constraint
// = type_integer_range(to) (never a stray refine). No core requirement — this
// decides SAME-core refinement narrowing AND CROSS-core narrowing/widening with the
// one relation. Non-integer either side ⟹ false (falls through to the type/float/
// pointer/aggregate checks). `r ⊆ target` is exactly what the scattered numeric
// checks verify, so a true verdict is behavior-preserving.
static bool value_fits(Type *from, Range r, Type *to) {
    if (!from || !to) return false;
    // Peel comptime wrappers, as type_interval does — otherwise a comptime-wrapped
    // integer (e.g. a literal's `comptime i64`) reads as "not an integer" and the
    // boundary needlessly falls through to the permissive name-keyed path even for
    // a trivially-fitting value like 0.
    while (from && from->kind == TYPE_COMPTIME) from = from->element_type;
    while (to   && to->kind   == TYPE_COMPTIME) to   = to->element_type;
    if (!from || !to) return false;
    long long tlo, thi, flo, fhi;
    if (!type_integer_range(to,   &tlo, &thi)) return false;   // target not an integer type
    if (!type_integer_range(from, &flo, &fhi)) return false;   // source not an integer type
    long long slo = flo, shi = fhi;
    if (r.known) { if (r.min > slo) slo = r.min; if (r.max < shi) shi = r.max; }
    return slo >= tlo && shi <= thi;                           // source interval ⊆ target range
}

// ── Operation-precondition proof predicates (S4-lite) ────────────────────────
// Each operation whose safety depends on its operands' VALUES (division needs a
// nonzero divisor; a shift needs an in-range amount; …) states that precondition
// as ONE reusable predicate over the SAME proven interval the keystone reads —
// rather than an inline snippet re-derived per operation. A new operator's rule
// is then a single call, not a bespoke block, and every precondition of the same
// shape shares one proof path. Call sites keep their own diagnostics.

// ★ THE REFINEMENT A TYPE STATES, read as lowering reads it into the IrType VRA checks against:
// every alias layer's literal clauses (refine_apply_clauses, ast.h, the one reader), innermost
// first, over the base integer type's range. `extra` adds a function's literal return
// constraints. False for a type that is not an integer. Used by type equality (I.190, I.191) and
// by a function's conversion to a pointer type (I.187).
typedef struct { int64_t lo, hi; bool has_ne; int64_t ne; bool open; } SemaRefine;   // open: no upper end (ast.h)
static bool sema_refine_of(Type *t, ExprList *extra, SemaRefine *r) {
    extern Symbol *sema_lookup(const char *name);
    // the alias chain, outermost first; lowering refines the innermost first
    // (ir_resolve_alias_base, then ir_refine_int_type), and a later `!=` replaces an earlier one
    Decl *chain[16]; int n = 0;
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    while (n < 16 && t && t->kind == TYPE_SIMPLE && t->base_type && t->base_type->length < 128) {
        char buf[128];
        memcpy(buf, t->base_type->name, (size_t)t->base_type->length); buf[t->base_type->length] = '\0';
        Symbol *sym = sema_lookup(buf);
        if (!sym || !sym->decl || sym->decl->kind != DECL_TYPE_ALIAS || !sym->type || sym->type == t) break;
        chain[n++] = sym->decl; t = sym->type;
    }
    long long lo, hi;
    if (!type_integer_range(t, &lo, &hi)) return false;
    r->lo = lo; r->hi = hi; r->has_ne = false; r->ne = 0;
    { int bits = 0; bool sgn = false; r->open = parse_iN_uN(resolve_type_alias(t), &bits, &sgn) && bits == 64 && !sgn; }
    for (int i = n - 1; i >= 0; i--)
        refine_apply_clauses(chain[i]->as.type_alias_decl.constraints, &r->lo, &r->hi, &r->open, &r->has_ne, &r->ne);
    if (extra) refine_apply_clauses(extra, &r->lo, &r->hi, &r->open, &r->has_ne, &r->ne);
    return true;
}
// Does every value `strong` admits lie in `weak`: inside its interval, and not its excluded value?
static bool sema_refine_within(const SemaRefine *strong, const SemaRefine *weak) {
    if (strong->lo < weak->lo || (!weak->open && (strong->open || strong->hi > weak->hi))) return false;
    if (weak->has_ne && !(strong->has_ne && strong->ne == weak->ne) &&
        strong->lo <= weak->ne && (strong->open || weak->ne <= strong->hi)) return false;
    return true;
}
// ★ THE SAME SET (rq1, hole 129): what a place that is lent, returned or pointed to must be on both sides. It was written out
// at four places, and the one for a `var` result left out `open`: a plain u64 has hi = INT64_MAX and no upper end, so it was
// `u64 <= 9223372036854775807`, and the caller wrote 2^64 - 1 into a place whose owner read at most 2^63 - 1.
static bool sema_refine_same(const SemaRefine *a, const SemaRefine *b) {
    return a->lo == b->lo && a->hi == b->hi && a->open == b->open && a->has_ne == b->has_ne && (!a->has_ne || a->ne == b->ne);
}
static void sema_refine_text(const SemaRefine *r, char *buf, size_t cap) {
    int o = snprintf(buf, cap, "[%lld, %llu]", (long long)r->lo, r->open ? (unsigned long long)UINT64_MAX : 0ULL);
    if (!r->open) o = snprintf(buf, cap, "[%lld, %lld]", (long long)r->lo, (long long)r->hi);
    if (r->has_ne && o > 0 && (size_t)o < cap) snprintf(buf + o, cap - (size_t)o, " except %lld", (long long)r->ne);
}

static Type *fnptr_ret(Type *t);   // below
static bool types_equal_exact(Type *a, Type *b);
// ★ EQUAL, REFINEMENTS INCLUDED (I.191). types_equal_exact reads an alias as its base (`Pos` as
// i32), which is right at the top of a conversion, where a scalar narrows by range. Behind a
// pointer, a slice or an array it was wrong: the element is not narrowed anywhere, and every
// reader of a `Pos` element assumes [1, 9] (I.59: a cell's load has its type's range). So
// `f(z)` with `z i32[2] = [0, 0]` and `func f(a Pos[2])` divided by zero, and so did a `var Pos[]`
// handed to a `var i32[]` that wrote 0 into it. A type that sits behind a reference, or inside a
// function type, therefore matches only a type refined EXACTLY the same way: invariant, since a
// write through the reference must keep what every reader assumes.
static bool types_equal_refined(Type *a, Type *b) {
    if (!types_equal_exact(a, b)) return false;
    SemaRefine ra, rb;
    bool ia = sema_refine_of(a, NULL, &ra), ib = sema_refine_of(b, NULL, &rb);
    if (!ia || !ib) return ia == ib;
    return sema_refine_same(&ra, &rb);
}

// Strict structural type equality (NO widening, NO decay). Used where variance
// is unsound — the element types behind a pointer/slice/array must match
// invariantly (so *i32 is NOT interchangeable with *u8).
static bool types_equal_exact(Type *a, Type *b) {
    if (a == b) return true;
    if (!a || !b) return true;                    // missing info: don't judge
    while (a && a->kind == TYPE_COMPTIME) a = a->element_type;
    while (b && b->kind == TYPE_COMPTIME) b = b->element_type;
    a = resolve_type_alias(a);
    b = resolve_type_alias(b);
    if (a == b) return true;
    if (!a || !b) return true;
    if (a->kind != b->kind) return false;
    switch (a->kind) {
        case TYPE_SIMPLE:
            if (!a->base_type || !b->base_type) return true;
            if (a->base_type->length != b->base_type->length) return false;
            return strncmp(a->base_type->name, b->base_type->name,
                           a->base_type->length) == 0;
        case TYPE_POINTER:
        case TYPE_SLICE:
            return types_equal_refined(a->element_type, b->element_type);
        case TYPE_ARRAY:
            if (!types_equal_refined(a->element_type, b->element_type)) return false;
            if (a->array_len >= 0 && b->array_len >= 0 &&
                a->array_len != b->array_len) return false;
            return true;
        // ★ TWO FUNCTION TYPES ARE EQUAL BY THEIR SHAPE (I.190). There was no case: two distinct
        // `*func` types never compared equal, even written identically, and an alias cannot name
        // one, so no function taking or returning a callback could become a value. The same
        // arity, the same row, and each parameter and return equal WITH its refinement: a
        // function type inside another is invariant, so `*func(Pos) i32` and `*func(i32) i32`
        // stay apart and a callback that assumes Pos is never handed an i32 (I.187 one level down).
        case TYPE_FUNC: {
            if (a->func_effects != b->func_effects) return false;
            Type *ra = fnptr_ret(a), *rb = fnptr_ret(b);
            if ((ra == NULL) != (rb == NULL)) return false;
            if (ra && !types_equal_refined(ra, rb)) return false;
            if (ra && ra->mode != rb->mode) return false;              // and modes (fm1)
            TypeList *x = a->func_params, *y = b->func_params;
            for (; x && y; x = x->next, y = y->next)
                if (!x->type || !y->type || !types_equal_refined(x->type, y->type)
                    || x->type->mode != y->type->mode) return false;
            return x == NULL && y == NULL;
        }
        default:
            return false;
    }
}

// ★ THE LITERAL `0` IS NOT A POINTER (hole 51). It converted to one and compared with one, in safe code, while
// `*T | none` spends the zero address on `none`: `func f() *T | none { p *T = 0  return p }` returned `none` from
// a value the caller was told is one. A C pointer that may be null is `*T | none`. (A `*T` is never null,
// one from C neither; nothing checks an extern's line, and a false one is undefined behaviour.)
#define NULL_POINTER_HELP ": `0` is not a pointer; one that may be missing is `*T | none`, and `none` is its empty value"
static bool is_zero_int_literal(Expr *e) {
    return e && e->kind == EXPR_LITERAL && e->as.literal_expr.value == 0;
}

// A TYPE_SIMPLE naming a user struct or enum (nominal aggregate), as opposed to
// a builtin scalar (iN/uN/bool/fN). Distinct nominal types never implicitly
// convert to each other or to a scalar.
static bool is_nominal_aggregate(Type *t) {
    if (!t || t->kind != TYPE_SIMPLE || !t->base_type) return false;
    if ((size_t)t->base_type->length >= 128) return false;
    char buf[128];
    memcpy(buf, t->base_type->name, t->base_type->length);
    buf[t->base_type->length] = '\0';
    extern Symbol *sema_lookup(const char *name);
    Symbol *sym = sema_lookup(buf);
    return sym && sym->decl &&
           (sym->decl->kind == DECL_STRUCT || sym->decl->kind == DECL_ENUM);
}

// ★ WHAT A `case` MATCHES ON (spec 15): an integer (a `u8` character too), `bool`, an enum or
// sum, or a string (`u8[]`, matched by bytes and length). Nothing else has patterns, and nothing
// said so: a `case` statement on an f64, a struct or an array was DROPPED by lowering, until it
// was refused as an unmodelled construct. Nor was a pattern checked against its scrutinee:
// `case x { "ab": … }` on an i32 compiled to `x == (Slice_u8){…}`, C that gcc rejects.
static bool sema_is_u8_string(Type *t) {
    t = resolve_type_alias(t);
    if (!t || (t->kind != TYPE_ARRAY && t->kind != TYPE_SLICE)) return false;
    Type *el = resolve_type_alias(t->element_type);
    int b; bool sg;
    return el && parse_iN_uN(el, &b, &sg) && b == 8 && !sg;
}
static void sema_check_case_scrutinee(Expr *val, isize line, isize col) {
    Type *t = val ? resolve_type_alias(val->type) : NULL;
    if (!t) return;
    const char *what = NULL;
    if (is_float_type(t))                                   what = "a float";
    else if (t->kind == TYPE_POINTER)                       what = "a pointer";
    else if (t->kind == TYPE_FUNC)                          what = "a function pointer";
    else if (t->kind == TYPE_VECTOR)                        what = "a vector";
    else if ((t->kind == TYPE_ARRAY || t->kind == TYPE_SLICE) && !sema_is_u8_string(t))
                                                            what = "an array that is not a `u8` string";
    else if (is_nominal_aggregate(t) && !find_enum_decl(t)) what = "a struct";
    if (!what) return;
    fprintf(stderr, "[E012] Error Ln %li, Col %li: a `case` cannot match on %s: the scrutinee "
            "must be an integer, `bool`, an enum or sum, or a `u8[]` string.\n", line, col, what);
    diagnostic_show_line(line, col);
    exit(1);
}
static void sema_check_case_pattern_kinds(Expr *val, ExprList *patterns) {
    bool str = val && sema_is_u8_string(val->type);
    for (ExprList *p = patterns; p; p = p->next) {
        Expr *pe = p->expr;
        if (!pe) continue;
        const char *bad = NULL;
        if (str && pe->kind != EXPR_STRING)       bad = "a pattern on a string scrutinee must be a string literal";
        else if (!str && pe->kind == EXPR_STRING) bad = "a string pattern needs a `u8[]` scrutinee";
        else if (pe->kind == EXPR_FLOAT_LITERAL)  bad = "a float literal is not a pattern";
        if (!bad) continue;
        fprintf(stderr, "[E012] Error Ln %li, Col %li: %s.\n", pe->line, pe->col, bad);
        diagnostic_show_line(pe->line, pe->col);
        exit(1);
    }
}

// P2/S3: reject POINTER type-confusion at a boundary — the memory-unsafe
// conversions with no legitimate implicit counterpart:
//   * two pointers with different pointee types (*i32 <-> *u8) — aliasing lie
//   * pointer <-> non-pointer scalar (int/float/struct <-> *T) — fabricating or
//     reinterpreting an address (so `func f(a i32) *i32 { return a }` is caught)
// Legitimate exceptions preserved: array/slice DECAY to a pointer (u8[] -> *u8,
// T[N] -> *T[N]), explicit `as`
// casts (source type already matches), and anything inside an `unsafe` block.
// Non-pointer mismatches (bool<->int, struct<->struct, array element policy)
// are intentionally deferred to the dedicated checks / the full subsumption
// relation — this pass is scoped to pointer safety only.
// ★ AN OWNED POINTER HAS AN OWNER. `*T` and `mov *T` are distinct types (spec 07's table),
// but the conversion check compared two pointers by pointee only, so a raw pointer passed as an
// owned one: `mem_free(&buf[0])` freed a stack array through std.mem's safe API, `File(n)` with
// `n` null broke std.fs's promise, and `func sneaky(p *u8) { mem_free(mov p) }` freed a block its
// caller still owned and freed again. Whether a source is owned is asked of what it was MADE from,
// not of its type: `mov p` has an owned type whatever `p` is. A source is owned when it is
//   • a binding, field or call whose type is `mov *T` (a `mov` before it changes nothing);
//   • a pointer cast of an owned source (`libc_malloc(n) as *u8`: the cast changes the pointee,
//     and the allocation is still owned), or a cast written `as mov *T`, which only `unsafe` can
//     write (a pointer cast needs it): the explicit conversion, the one way to make an owned
//     pointer from a raw one.
// An address, a raw pointer, a null and an array never are. Scalars (`mov fd i32` from a
// literal) are not asked: they carry no address to forge (I.92).
// A SLICE is asked the same (hole 76): `Sl(a[0..4])` with `mov items u8[]` made the slice of a stack
// array owned, and the library that releases items freed the stack.
// `T[]` is parsed as an array of no length, `T[n]` with n a parameter too; only `T[:0]` has a kind of its own.
static bool sema_is_slice(const Type *t) { return t && (t->kind == TYPE_SLICE || (t->kind == TYPE_ARRAY && t->array_len < 0)); }
static bool sema_owned_source(Expr *e, Type *from) {
    for (int d = 0; e && d < 64; d++) {
        if (e->kind == EXPR_MOVE) { e = e->as.move_expr.expr; continue; }
        if (e->kind == EXPR_CAST) {
            Type *ct = e->as.cast_expr.target_type;
            while (ct && ct->kind == TYPE_COMPTIME) ct = ct->element_type;
            if (ct && (ct->kind == TYPE_POINTER || sema_is_slice(ct)) && ct->mode == MODE_OWNED) return true;
            e = e->as.cast_expr.expr; continue;
        }
        if (e->kind == EXPR_ADDR || e->kind == EXPR_LITERAL || e->kind == EXPR_ARRAY_LITERAL || e->kind == EXPR_STRING ||
            e->kind == EXPR_ARRAY_COMPREHENSION) return false;
        Type *t = e->type;
        while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
        return t && t->mode == MODE_OWNED;
    }
    return from && from->mode == MODE_OWNED;
}
// ★ AN OWNED NUMBER IS NOT LENT `var`. `func over(var k i32) { k = 3 }` takes its argument for a plain number, and
// no `var` type says otherwise (`var k mov i32` is no type). So `over(var h)` on a `mov i32` left 3 where the
// descriptor was: `close_fd(mov h)` closed 3, and nobody closed h's. The same through a reference
// (`var r = var h`), and for an array or a slice of them whose taker sees plain elements. A struct with a
// `mov` field can be lent: its type says what it owns, and a store over what the field still holds is E021.
static bool sema_is_bare_resource(Type *t) { return t && (is_integer_type(t) || is_bool_type(t)); }   // what `mov` makes a resource by itself
static Type *sema_leaf_type(Type *t) {
    for (int d = 0; t && d < 64 && (t->kind == TYPE_COMPTIME || t->kind == TYPE_ARRAY || t->kind == TYPE_SLICE); d++) t = t->element_type;
    return t;
}
static bool sema_owned_scalar_leaf(Type *t) {
    t = sema_leaf_type(t);
    return t && t->mode == MODE_OWNED && sema_is_bare_resource(resolve_type_alias(t));
}
static void reject_lent_scalar_owner(Type *from, Type *to, Expr *lent, isize line, isize col) {
    if (sema_in_unsafe_block || !lent || !sema_owned_scalar_leaf(from) || (to && sema_owned_scalar_leaf(to))) return;
    Type *f = from; while (f && f->kind == TYPE_COMPTIME) f = f->element_type;
    char tb[128]; type_describe(sema_leaf_type(from), tb, sizeof tb);
    bool many = f && (f->kind == TYPE_ARRAY || f->kind == TYPE_SLICE);
    fprintf(stderr, "[E012] Error Ln %li, Col %li: this lends %s of `mov %s` as `var`, and what takes it sees %s: "
            "a value stored there would replace the resource. Keep it in a struct with a `mov` field, and lend the struct.\n",
            (long)line, (long)col, many ? "an array" : "a place", tb, many ? "plain elements" : "a plain one");
    diagnostic_show_line(line, col);
    exit(1);
}
static void reject_forged_owned_pointer(Type *f, Type *t, Expr *src_expr, isize line, isize col,
                                        const char *ctx, const char *label) {
    if (!t || (t->kind != TYPE_POINTER && !sema_is_slice(t)) || t->mode != MODE_OWNED) return;
    if (sema_owned_source(src_expr, f)) return;
    Expr *s = src_expr;
    while (s && s->kind == EXPR_MOVE) s = s->as.move_expr.expr;
    char fb[128], tb[128];
    type_describe(f, fb, sizeof fb);
    type_describe(t, tb, sizeof tb);
    if (sema_is_slice(t)) {
        fprintf(stderr,
            "[E012] Error Ln %li, Col %li: %s '%s' has incompatible type: cannot convert '%s' to 'mov %s': "
            "%s, and only an owned slice converts to one. An owned slice comes only from a function that returns "
            "`mov %s`, or inside `unsafe` from an explicit `as mov %s`.\n",
            (long)line, (long)col, ctx, label ? label : "", fb, tb,
            f && f->kind == TYPE_ARRAY && !sema_is_slice(f) ? "an array's storage belongs to the array" : "a slice borrows what it views", tb, tb);
        diagnostic_show_line(line, col);
        exit(1);
    }
    const char *what = s && s->kind == EXPR_LITERAL ? "a null (`0`) points to nothing"
                     : s && s->kind == EXPR_ADDR ? "an address (`&`) borrows what it points to"
                     : (f && (f->kind == TYPE_ARRAY || f->kind == TYPE_SLICE)) ? "an array's storage belongs to the array"
                     : "a raw pointer borrows what it points to";
    fprintf(stderr,
        "[E012] Error Ln %li, Col %li: %s '%s' has incompatible type: cannot convert '%s' to 'mov %s': "
        "%s, and only an owned pointer converts to one. An owned pointer comes only from a function that returns "
        "`mov *T` (e.g. mem_alloc), or inside `unsafe` from an explicit `as mov %s`.\n",
        (long)line, (long)col, ctx, label ? label : "", fb, tb, what, tb);
    diagnostic_show_line(line, col);
    exit(1);
}
// ★ AND THE WAY BACK (ov2): an owned value that lands in a plain pointer or slice is released by nobody. `p *u8 = mk()`,
// with mk returning `mov *u8`, lost the block in safe code without a word. What hands an owner over is a `mov`, a call,
// an `else`, a `case`, and a bare read too: a binding, a field, a payload and an assignment MOVE what they are given
// (`p *u8 = s` left s moved and p owing nothing). Only an argument lends: `f(s)`. The destination is the WHOLE one: the
// member of an owned optional is written plain (`mov o *u8 | none`), so this is asked in check_conversion, not per member.
static bool sema_union_is_owned(Type *t);
// A pointer type as a program writes it: type_describe shows `*var T` as `*T`, and advice to write `as mov *T` would
// take away the right to write through it.
static void type_describe_written(Type *t, char *buf, size_t cap) {
    char in[128];
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    if (!t || t->kind != TYPE_POINTER || !t->element_type) { type_describe(t, buf, cap); return; }
    type_describe_written(t->element_type, in, sizeof in);
    snprintf(buf, cap, t->pointee_mutable ? "*var %s" : "*%s", in);
}
static bool sema_hands_owner_over(Expr *e, bool lends) {
    bool moved = false;
    for (int d = 0; e && e->kind == EXPR_MOVE && d < 64; d++) { e = e->as.move_expr.expr; moved = true; }
    if (!e) return false;
    // by what it is, not by its type alone: `m.slots + i` has the type of m.slots, `mov` included, and owns nothing
    bool place = e->kind == EXPR_IDENTIFIER || e->kind == EXPR_MEMBER || e->kind == EXPR_INDEX;
    if (place ? lends && !moved : e->kind != EXPR_CALL && e->kind != EXPR_ELSE && e->kind != EXPR_TRY && e->kind != EXPR_MATCH &&
                                  e->kind != EXPR_CAST) return false;
    Type *t = e->type;
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    return t && (t->mode == MODE_OWNED || sema_union_is_owned(t));
}
// ★ AN OWNED UNION IS GIVEN WHAT IS OWNED (ouv1, holes 150 and 151). `mov T | M` and `T | M` are one enum, so to every check that
// compares types they are the same, and `relp(pl(q))`, pl giving back `*T | M`, handed over a pointer that q still owns:
// released twice, in safe code. Asked of what may be forged, a pointer and a slice. What is written in place is asked
// where it is made (sema_union_coerce): a marker owns nothing, and the value behind it was asked there.
static Id *union_match_marker(Decl *U, Expr *e);
static bool sema_never_yields(Expr *x);
static Decl *find_union_enum(Type *t);
static Type *union_payload_type(Type *t);
static bool sema_owned_union_value(Expr *e, Type *from, Decl *U) {
    while (e && e->kind == EXPR_MOVE) e = e->as.move_expr.expr;
    if (!e) return sema_union_is_owned(from);
    if (union_match_marker(U, e)) return true;
    const Expr *h = e->kind == EXPR_CALL ? e->as.call_expr.callee : e;
    if (h && h->kind == EXPR_MEMBER && h->as.member_expr.target && h->as.member_expr.target->kind == EXPR_TYPE) return true;
    if (h && h != e && h->kind == EXPR_IDENTIFIER && h->as.identifier_expr.variant) return true;       // `Bad(2)`, not rebuilt yet
    if (e->kind == EXPR_MATCH) {
        for (ExprMatchCase *k = e->as.match_expr.cases; k; k = k->next)
            if (k->body && !sema_never_yields(k->body) && !sema_owned_union_value(k->body, k->body->type, U)) return false;
        return true;
    }
    return sema_union_is_owned(e->type ? e->type : from);
}
static void reject_forged_owned_union(Type *f, Type *t, Expr *src_expr, isize line, isize col, const char *ctx, const char *label) {
    Type *pay = sema_union_is_owned(t) && union_payload_type(f) ? union_payload_type(t) : NULL;
    pay = pay ? resolve_type_alias(pay) : NULL;
    if (!pay || (pay->kind != TYPE_POINTER && !sema_is_slice(pay)) || sema_owned_union_value(src_expr, f, find_union_enum(t))) return;
    char tb[128]; type_describe(t, tb, sizeof tb);
    fprintf(stderr, "[E012] Error Ln %li, Col %li: %s '%s' has incompatible type: cannot convert '%s' to 'mov %s': this value only borrows "
            "what is in it, and whoever takes an owned one releases it. An owned one is given by `mov`, or comes from a function "
            "that returns `mov %s`.\n", (long)line, (long)col, ctx ? ctx : "this conversion", label ? label : "", tb, tb, tb);
    diagnostic_show_line(line, col);
    exit(1);
}
static void reject_dropped_owner(Type *from, Type *to, Expr *src_expr, isize line, isize col,
                                 const char *ctx, const char *label) {
    Type *f = from, *t = to;
    while (f && f->kind == TYPE_COMPTIME) f = f->element_type;
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    if (!f || !t) return;
    f = resolve_type_alias(f); t = resolve_type_alias(t);
    if (!t || t->mode == MODE_OWNED || (t->kind != TYPE_POINTER && !sema_is_slice(t))) return;
    if (!f || (f->kind != TYPE_POINTER && !sema_is_slice(f)) || 
        !sema_hands_owner_over(src_expr, ctx && strstr(ctx, "argument"))) return;
    if (ctx && strncmp(ctx, "return", 6) == 0) return;          // E140 says it, with the function's result type
    if (label && strcmp(label, "__payload") == 0) return;       // the constructor of `T | none`, asked with its union (sema.h)
    char tb[128]; type_describe(t, tb, sizeof tb);
    char wb[128]; type_describe_written(t, wb, sizeof wb);
    bool arg = ctx && strstr(ctx, "argument");                  // by name or through a function value
    bool view = !arg && sema_is_slice(t) && src_expr->kind == EXPR_IDENTIFIER;
    fprintf(stderr,
        "[E012] Error Ln %li, Col %li: %s '%s' has incompatible type: cannot convert 'mov %s' to '%s': nobody would release "
        "what it owns. %s%s; `as mov %s` keeps the duty; inside `unsafe`, `_ = mov x as %s` lets it go.\n",
        (long)line, (long)col, ctx ? ctx : "this conversion", label ? label : "", tb, tb,
        arg ? "Give the value a name, lend that, and release it afterwards" : "Declare what takes it `mov`, or release it",
        view ? " (a part, `x[0..x.len]`, only views it)" : "", wb, wb);
    diagnostic_show_line(line, col);
    exit(1);
}
static void reject_incompatible_conversion(Type *from, Type *to, Expr *src_expr,
                                           isize line, isize col,
                                           const char *ctx, const char *label) {
    // Not waived by `unsafe`, which licenses memory operations, not conversions between
    // incompatible types: `unsafe { return s }` with `s u8[]` returned as an i32 was accepted.
    if (!from || !to) return;
    Type *f = from, *t = to;
    while (f && f->kind == TYPE_COMPTIME) f = f->element_type;
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    if (!f || !t) return;
    f = resolve_type_alias(f);
    t = resolve_type_alias(t);
    reject_forged_owned_pointer(f, t, src_expr, line, col, ctx, label);
    reject_forged_owned_union(f, t, src_expr, line, col, ctx, label);
    // ★ ONE UNION, TWO REPRESENTATIONS (I.96). A union-returning CALL still has the raw `T | M` type
    // here, while a written-out union (a parameter's, a binding's) was already lowered to its
    // synthesized niche-optimized enum, so `show(find())` was refused as converting a union into
    // itself. Lower the raw side the same way: union_lower deduplicates by the mangled name, so it
    // yields the very type the other side has, and two different unions still differ.
    if (f->kind == TYPE_UNION && t->kind != TYPE_UNION) f = union_lower(f);
    if (t->kind == TYPE_UNION && f->kind != TYPE_UNION) t = union_lower(t);
    if (f == t) return;
    bool f_ptr = (f->kind == TYPE_POINTER);
    bool t_ptr = (t->kind == TYPE_POINTER);
    bool ok = false;
    if (f_ptr && t_ptr) {
        ok = types_equal_refined(f->element_type, t->element_type);      // same pointee (I.191)
    } else if (f_ptr || t_ptr) {
        Type *ptr   = f_ptr ? f : t;
        Type *other = f_ptr ? t : f;
        if (other->kind == TYPE_ARRAY || other->kind == TYPE_SLICE)
            ok = types_equal_refined(other->element_type, ptr->element_type)  // T[] -> *T
              || types_equal_refined(other, ptr->element_type);               // T[N] -> *T[N]
    } else {
        // Neither is a pointer. Every boundary goes through here — argument, construction,
        // declaration, assignment, return — so this is where "these two types have no
        // representation in common" is decided, ONCE. It used to stop at nominal confusion
        // and let the rest through: `take(5)` for a `u8[]` parameter compiled to C that gcc
        // rejects, and `take(buf)` for a `usize` passed a POINTER as the integer and ran. (`take(1)`
        // for a `bool` contradicts the spec too — 07-types: an implicit integer/bool
        // conversion is ill-formed.) The struct constructor had a stricter check of its own —
        // stricter in the right places, and wrong about `W("abcd", 1)`. One relation now.
        //
        // AND the integer/bool half of that rule, now that booleans are typed `bool` where they
        // are made: `take(true)` for a usize and `take(1)` for a bool are refused, as spec 07
        // says; `as` converts explicitly.
        bool f_seq = (f->kind == TYPE_ARRAY || f->kind == TYPE_SLICE);
        bool t_seq = (t->kind == TYPE_ARRAY || t->kind == TYPE_SLICE);
        // (A vector type is neither a sequence nor a scalar here — an array literal initialises
        // one — so the sequence rule is asked only against a scalar or a nominal type.)
        bool f_scal = is_castable_scalar(f) || is_nominal_aggregate(f);
        bool t_scal = is_castable_scalar(t) || is_nominal_aggregate(t);
        if (sema_bool_is_one_side(f, t)) {
            ok = false;
        } else if ((f_seq && (t_seq || t_scal)) || (t_seq && (f_seq || f_scal))) {
            // a sequence flows only into a sequence of the SAME element type: an array decays
            // to a slice, a `u8[:0]` is a `u8[]` (the sentinel is dropped, never gained — see
            // reject_sentinel_fabrication), and an element type never converts.
            // An array literal and a comprehension have the destination's element type by now: each
            // element was converted to it (check_conversion).
            ok = f_seq && t_seq && types_equal_refined(f->element_type, t->element_type);
        } else {
            if (!is_nominal_aggregate(f) && !is_nominal_aggregate(t)) return;
            ok = types_compatible(f, t);   // same struct/enum name (mode-agnostic) is fine
        }
    }
    if (ok) return;
    char fb[128], tb[128];
    // A bare marker the target union does not declare (I.97). Its type is the tag of a union that
    // does declare it, which printed as 'i32'; name the marker and the union it belongs to.
    Decl *O = (src_expr && src_expr->kind == EXPR_IDENTIFIER) ? src_expr->decl : NULL;
    if (O && O->kind == DECL_ENUM && O->as.enum_decl.is_union && src_expr->as.identifier_expr.variant) {
        Variant *v = src_expr->as.identifier_expr.variant;
        isize vl = v->name->length;
        {
            type_describe(type_simple(sema_arena, O->as.enum_decl.type_name), fb, sizeof fb);
            type_describe(t, tb, sizeof tb);
            fprintf(stderr,
                "[E012] Error Ln %li, Col %li: %s '%s' has incompatible type: '%.*s' is a marker of "
                "'%s', and '%s' declares no marker by that name.\n",
                (long)line, (long)col, ctx, label ? label : "", (int)vl, v->name->name, fb, tb);
            diagnostic_show_line(line, col);
            exit(1);
        }
    }
    type_describe(f, fb, sizeof fb);
    type_describe(t, tb, sizeof tb);
    // the element types agree but for their refinement (I.191): say so, or `i32[2]` to `Pos[2]`
    // reads as an arbitrary refusal
    bool refine_only = f->element_type && t->element_type &&
        (f->kind == TYPE_POINTER || f->kind == TYPE_ARRAY || f->kind == TYPE_SLICE) &&
        (t->kind == TYPE_POINTER || t->kind == TYPE_ARRAY || t->kind == TYPE_SLICE) &&
        types_equal_exact(resolve_type_alias(f->element_type), resolve_type_alias(t->element_type));
    fprintf(stderr,
        "[E012] Error Ln %li, Col %li: %s '%s' has incompatible type: cannot implicitly "
        "convert '%s' to '%s'%s.\n",
        (long)line, (long)col, ctx, label ? label : "", fb, tb,
        refine_only ? ": the elements are refined differently, and every reader of an element "
                      "assumes its type's range, so they must be refined the same way (an array "
                      "literal is checked element by element)"
        : t_ptr && !f_ptr && is_zero_int_literal(src_expr) ? NULL_POINTER_HELP : "");
    diagnostic_show_line(line, col);
    exit(1);
}

// ── DECIDE-O: A MODULE-SCOPE `assert` ────────────────────────────────────────────────────────
// The predicate must be a CONSTANT: literals, arithmetic, comparisons, `and`/`or`/`!`, `as`, and
// @sizeof/@alignof. A predicate with no layout in it is decided here (E134 when false). One that
// measures a type is decided by the C compiler, the only party that knows the number; the
// lowering hands it to the emitter as a `_Static_assert` carrying the same code.
// A NAMED constant — an immutable module-level `N i32 = 64` — is a constant expression too:
// `assert BUF % 16 == 0` is the commonest layout claim there is. Its initialiser stands in for it
// (a C `static const` is not a C constant expression, so the emitter substitutes it as well).
static Expr *sa_named_constant(Expr *e) {
    if (!e || e->kind != EXPR_IDENTIFIER || !e->decl || e->decl->kind != DECL_VARIABLE) return NULL;
    if (e->decl->as.variable_decl.is_mutable) return NULL;
    return e->decl->as.variable_decl.init;
}
static int sa_depth = 0;
// I.8: a comprehension's index, bound while its body is evaluated at compile time.
static Id *sa_bound_idx = NULL; static __int128 sa_bound_val = 0;
static bool sa_is_bound(Expr *e) {
    Id *n = e->as.identifier_expr.id;
    return sa_bound_idx && n && n->length == sa_bound_idx->length &&
           strncmp(n->name, sa_bound_idx->name, (size_t)n->length) == 0;
}
// ── I.140: A WRAPPING OPERATION IS A CONSTANT EXPRESSION, wrapped at its type ──────────────────
// Spec 10's closed list had `as` and no wrapping operator, so a table written `[300 as% u8, 1]` or
// `[250 +% 10, 1]` was not static data: it lost its hull and its exact values (`assert T[0] == 44`
// was E012), and a module assert could not use one. A wrapping operation's value is fixed by its
// TYPE, which sema decided (a literal-only operation takes the destination's since I.141), so it is
// evaluated over the integers and wrapped to that type's width: two's complement for a signed one.
// Computed unsigned on 128 bits, whose wrap agrees with any narrower one. No type, no constant.
static bool sa_wrap_to(Type *t, __int128 *v) {
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    Type *ta = t ? resolve_type_alias(t) : NULL;
    int bits = 0; bool sgn = false;
    if (!ta || !parse_iN_uN(ta, &bits, &sgn) || bits < 1 || bits > 64) return false;
    unsigned __int128 m = (((unsigned __int128)1) << bits) - 1, u = ((unsigned __int128)*v) & m;
    *v = (sgn && ((u >> (bits - 1)) & 1)) ? (__int128)u - ((__int128)1 << bits) : (__int128)u;
    return true;
}
static bool sa_is_wrap_binop(TokenKind op) {
    return op == TOKEN_PLUS_PERCENT || op == TOKEN_MINUS_PERCENT || op == TOKEN_ASTERISK_PERCENT;
}
static bool sa_is_const(Expr *e, bool *layout) {
    if (!e) return false;
    switch (e->kind) {
        case EXPR_LITERAL: case EXPR_CHAR: return true;
        case EXPR_IDENTIFIER: {
            if (sa_is_bound(e)) return true;
            Expr *init = sa_named_constant(e);
            if (!init || sa_depth > 16) return false;      // a cycle is not a constant
            sa_depth++; bool ok = sa_is_const(init, layout); sa_depth--;
            return ok;
        }
        case EXPR_BUILTIN:
            if (e->as.builtin_expr.builtin_kind == BUILTIN_SIZEOF ||
                e->as.builtin_expr.builtin_kind == BUILTIN_ALIGNOF) { *layout = true; return true; }
            return false;
        case EXPR_UNARY: {
            TokenKind op = e->as.unary_expr.op;
            return (op == TOKEN_MINUS || op == TOKEN_BANG || op == TOKEN_TILDE) &&
                   sa_is_const(e->as.unary_expr.right, layout);
        }
        case EXPR_BINARY: {
            switch (e->as.binary_expr.op) {
                case TOKEN_PLUS: case TOKEN_MINUS: case TOKEN_ASTERISK: case TOKEN_SLASH:
                case TOKEN_PERCENT: case TOKEN_AMPERSAND: case TOKEN_PIPE: case TOKEN_CARET:
                case TOKEN_EQUAL_EQUAL: case TOKEN_BANG_EQUAL:
                case TOKEN_ANGLE_BRACKET_LEFT: case TOKEN_ANGLE_BRACKET_LEFT_EQUAL:
                case TOKEN_ANGLE_BRACKET_RIGHT: case TOKEN_ANGLE_BRACKET_RIGHT_EQUAL:
                case TOKEN_KEYWORD_AND: case TOKEN_KEYWORD_OR:
                case TOKEN_SHIFT_LEFT: case TOKEN_SHIFT_RIGHT:
                    return sa_is_const(e->as.binary_expr.left, layout) &&
                           sa_is_const(e->as.binary_expr.right, layout);
                case TOKEN_PLUS_PERCENT: case TOKEN_MINUS_PERCENT: case TOKEN_ASTERISK_PERCENT: {
                    __int128 probe = 0;                       // wrapped at a type it must have
                    return sa_wrap_to(e->type, &probe) &&
                           sa_is_const(e->as.binary_expr.left, layout) &&
                           sa_is_const(e->as.binary_expr.right, layout);
                }
                default: return false;
            }
        }
        case EXPR_CAST: {
            if (e->as.cast_expr.kind == CAST_WRAPPING) {          // `as%` (I.140): wrapped at its target
                __int128 probe = 0;
                return sa_wrap_to(e->type, &probe) && sa_is_const(e->as.cast_expr.expr, layout);
            }
            return e->as.cast_expr.kind == CAST_PROVEN && sa_is_const(e->as.cast_expr.expr, layout);
        }
        default: return false;
    }
}
// Evaluate a layout-free constant over the integers (a comparison is 0/1). False on a division
// by zero or a value past 128 bits, which the caller reports as not constant.
static bool sa_eval(Expr *e, __int128 *v) {
    __int128 a, b;
    switch (e->kind) {
        case EXPR_LITERAL: *v = e->as.literal_expr.value; return true;
        case EXPR_CHAR:    *v = (unsigned char)e->as.char_expr.value; return true;
        case EXPR_CAST:
            if (!sa_eval(e->as.cast_expr.expr, v)) return false;
            return e->as.cast_expr.kind == CAST_WRAPPING ? sa_wrap_to(e->type, v) : true;
        case EXPR_IDENTIFIER: {
            if (sa_is_bound(e)) { *v = sa_bound_val; return true; }
            Expr *init = sa_named_constant(e);
            if (!init || sa_depth > 16) return false;
            sa_depth++; bool ok = sa_eval(init, v); sa_depth--;
            return ok;
        }
        case EXPR_UNARY:
            if (!sa_eval(e->as.unary_expr.right, &a)) return false;
            // ★ `~` IS THE ONE OPERATOR WITH NO MEANING OVER THE INTEGERS. `+`, `-`, `*` agree with
            // the language wherever it does not refuse an overflow (Path F); `~` of an UNSIGNED
            // value is fixed by its width, 2^N - 1 - a. Evaluated as -a - 1, `~(0 as u32)` was -1,
            // so `assert ~(0 as u32) < 0` COMPILED, a false claim decided true (the same comparison
            // in a function is false), and `MAX u64 = ~(0 as u64)` was refused as "-1 does not fit
            // u64". A signed operand keeps -a - 1, which is two's complement at every width.
            if (e->as.unary_expr.op == TOKEN_TILDE) {
                Type *ot = e->as.unary_expr.right->type;
                while (ot && ot->kind == TYPE_COMPTIME) ot = ot->element_type;
                int bits = 0; bool sgn = true;
                if (ot && parse_iN_uN(ot, &bits, &sgn) && !sgn && bits >= 1 && bits <= 64) {
                    __int128 mask = ((__int128)1 << bits) - 1;
                    if (a < 0 || a > mask) return false;   // not a value of that type
                    *v = mask - a;
                    return true;
                }
                *v = ~a;
                return true;
            }
            *v = e->as.unary_expr.op == TOKEN_MINUS ? -a : !a;
            return true;
        case EXPR_BINARY: {
            TokenKind op = e->as.binary_expr.op;
            if (!sa_eval(e->as.binary_expr.left, &a)) return false;
            if (op == TOKEN_KEYWORD_AND && !a) { *v = 0; return true; }
            if (op == TOKEN_KEYWORD_OR  &&  a) { *v = 1; return true; }
            if (!sa_eval(e->as.binary_expr.right, &b)) return false;
            if (sa_is_wrap_binop(op)) {                   // I.140: over 128 bits, then wrapped
                unsigned __int128 ua = (unsigned __int128)a, ub = (unsigned __int128)b;
                unsigned __int128 r = op == TOKEN_PLUS_PERCENT ? ua + ub : op == TOKEN_MINUS_PERCENT ? ua - ub : ua * ub;
                *v = (__int128)r;
                return sa_wrap_to(e->type, v);
            }
            switch (op) {
                case TOKEN_PLUS: *v = a + b; return true;
                case TOKEN_MINUS: *v = a - b; return true;
                case TOKEN_ASTERISK: *v = a * b; return true;
                case TOKEN_SLASH: if (!b) return false; *v = a / b; return true;
                case TOKEN_PERCENT: if (!b) return false; *v = a % b; return true;
                case TOKEN_AMPERSAND: *v = a & b; return true;
                case TOKEN_PIPE: *v = a | b; return true;
                case TOKEN_CARET: *v = a ^ b; return true;
                case TOKEN_EQUAL_EQUAL: *v = a == b; return true;
                case TOKEN_BANG_EQUAL: *v = a != b; return true;
                case TOKEN_ANGLE_BRACKET_LEFT: *v = a < b; return true;
                case TOKEN_ANGLE_BRACKET_LEFT_EQUAL: *v = a <= b; return true;
                case TOKEN_ANGLE_BRACKET_RIGHT: *v = a > b; return true;
                case TOKEN_ANGLE_BRACKET_RIGHT_EQUAL: *v = a >= b; return true;
                case TOKEN_KEYWORD_AND: case TOKEN_KEYWORD_OR: *v = (b != 0); return true;
                // A shift over the integers: `(1 << 32) - 1` is 4294967295, whatever width the
                // operands would have in a function. Refused (not constant) where C's would be
                // undefined: a negative operand, a count past 126, a result past 127 bits.
                case TOKEN_SHIFT_LEFT: {
                    if (a < 0 || b < 0 || b > 126) return false;
                    unsigned __int128 r = (unsigned __int128)a << (int)b;
                    if ((r >> (int)b) != (unsigned __int128)a || (r >> 127)) return false;
                    *v = (__int128)r; return true;
                }
                case TOKEN_SHIFT_RIGHT:
                    if (a < 0 || b < 0 || b > 126) return false;
                    *v = a >> (int)b; return true;
                default: return false;
            }
        }
        default: return false;
    }
}
// A module constant's VALUE against its integer type, and an array constant's elements against
// theirs. A narrowing is the IR's obligation where a value lands in a slot (a local's store, an
// argument, a return), and a module constant never lands in one: it is folded into each use. So
// `X u8 = 300` compiled with X == 44. It is a compile-time constant, so it is checked here, exactly.
// ...and against its refinement (kt1): `G Small[3] = [1, 90000, 3]` is wrong where it is written, read or not.
static void sema_const_outside(Expr *e, Decl *d, const char *what, const char *name, __int128 v, const SemaRefine *r) {
    char rb[96]; sema_refine_text(r, rb, sizeof rb);
    isize ln = e->line ? e->line : d->line, cl = e->line ? e->col : d->col;
    char vb[32]; if (v > (__int128)INT64_MAX) snprintf(vb, sizeof vb, "%llu", (unsigned long long)v); else snprintf(vb, sizeof vb, "%lld", (long long)v);
    fprintf(stderr, "[E086] Error Ln %li, Col %li: %s '%s' is %s, outside the refinement of its type, %s.\n",
            (long)ln, (long)cl, what, name, vb, rb);
    diagnostic_show_line(ln, cl);
    exit(1);
}
static void sema_check_one_const_fits(Type *ty, Expr *e, Decl *d, const char *what, const char *name) {
    { __int128 k; bool ly = false; SemaRefine r;
      if (ty && e && sa_is_const(e, &ly) && !ly && sa_eval(e, &k) && k >= (__int128)INT64_MIN && k <= (__int128)UINT64_MAX &&
          alias_constraints_for(ty) && sema_refine_of(ty, NULL, &r) &&
          (k < r.lo || (k > r.hi && !r.open) || (r.has_ne && k == r.ne))) sema_const_outside(e, d, what, name, k, &r); }
    int bits = 0; bool sgn = false, lay = false; __int128 v;
    Type *t = ty; while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    if (!t || !e || !parse_iN_uN(t, &bits, &sgn) || bits < 1 || bits > 64) return;
    if (!sa_is_const(e, &lay) || lay || !sa_eval(e, &v)) return;
    __int128 lo = sgn ? -((__int128)1 << (bits - 1)) : 0;
    __int128 hi = sgn ? ((__int128)1 << (bits - 1)) - 1 : (((__int128)1 << bits) - 1);
    if (v >= lo && v <= hi) return;
    char tb[64]; type_describe(t, tb, sizeof tb);
    isize ln = e->line ? e->line : d->line, cl = e->line ? e->col : d->col;
    if (v >= (__int128)INT64_MIN && v <= (__int128)INT64_MAX)
        fprintf(stderr, "[E086] Error Ln %li, Col %li: %s '%s' is %lld, which does not fit %s.\n",
                (long)ln, (long)cl, what, name, (long long)v, tb);
    else
        fprintf(stderr, "[E086] Error Ln %li, Col %li: %s '%s' is outside the 64-bit range, so it "
                "does not fit %s.\n", (long)ln, (long)cl, what, name, tb);
    diagnostic_show_line(ln, cl);
    exit(1);
}
static void sema_check_const_fits(Type *ty, Expr *init, Decl *d, const char *name) {
    Type *t = ty; while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    if (t && t->kind == TYPE_ARRAY && init && init->kind == EXPR_ARRAY_LITERAL) {
        for (ExprList *el = init->as.array_literal_expr.elements; el; el = el->next)
            sema_check_one_const_fits(t->element_type, el->expr, d, "an element of constant", name);
        return;
    }
    sema_check_one_const_fits(ty, init, d, "constant", name);
}
// I.8: `CTYPE u8[256] = [f(i) for i in 0..256]` at module scope. A module constant is folded
// into each use as its initialiser, and a comprehension there was never modelled: it lowered to
// an opaque (refused since G, before that the cause of E086/E011 on unrelated loops). When the
// range and the body are CONSTANT expressions of the index — the evaluator module asserts use,
// with the index bound — it IS an explicit list, and becomes one before it is typed, so the
// element-fits checks and everything downstream see exactly what a hand-written table gives
// them. Anything else is left alone and refused where it stands. Integer elements only: a
// value is a number here, and a bool or a float element would need its own literal.
#define SA_COMPREHENSION_MAX 65536
static Expr *sema_expand_const_comprehension(Expr *e, Type *decl_ty) {
    if (!e || e->kind != EXPR_ARRAY_COMPREHENSION) return NULL;
    Type *at = decl_ty; while (at && at->kind == TYPE_COMPTIME) at = at->element_type;
    if (!at || at->kind != TYPE_ARRAY || !is_integer_type(at->element_type)) return NULL;
    Expr *rg = e->as.array_comprehension_expr.range, *body = e->as.array_comprehension_expr.body;
    Id *idx = e->as.array_comprehension_expr.idx;
    if (!rg || rg->kind != EXPR_RANGE || !body || !idx) return NULL;
    bool lay = false; __int128 lo, hi;
    if (!sa_is_const(rg->as.range_expr.start, &lay) || !sa_is_const(rg->as.range_expr.end, &lay) || lay ||
        !sa_eval(rg->as.range_expr.start, &lo) || !sa_eval(rg->as.range_expr.end, &hi)) return NULL;
    if (rg->as.range_expr.inclusive) hi += 1;
    if (hi < lo || hi - lo > SA_COMPREHENSION_MAX) return NULL;
    sa_bound_idx = idx;
    bool ok = sa_is_const(body, &lay) && !lay;
    ExprList *head = NULL, **tail = &head;
    for (__int128 k = lo; ok && k < hi; k++) {
        __int128 v; sa_bound_val = k;
        if (!sa_eval(body, &v) || v < (__int128)INT64_MIN || v > (__int128)INT64_MAX) { ok = false; break; }
        Expr *lit = expr_literal(sema_arena, (int64_t)v);
        lit->line = body->line; lit->col = body->col;
        *tail = expr_list(sema_arena, lit); tail = &(*tail)->next;
    }
    sa_bound_idx = NULL;
    if (!ok) return NULL;
    Expr *arr = expr_array_literal(sema_arena, head);
    arr->line = e->line; arr->col = e->col;
    return arr;
}
static void sema_check_static_assert(Decl *d) {
    Expr *c = d->as.static_assert_decl.cond;
    bool layout = false;
    if (!c || !c->type || !is_bool_type(c->type) || !sa_is_const(c, &layout)) {
        // The reason names what IS evaluated, and what is not (I.107): it said a table element "exists
        // only at run time", which is false for a module constant table, and omitted named constants.
        fprintf(stderr, "[E133] Error Ln %li, Col %li: a module-scope `assert` takes a `bool` CONSTANT "
                "expression: literals, named integer constants, operators, `as` and `as%%`, `@sizeof(T)` and "
                "`@alignof(T)`. An element of a constant table and a function call are not evaluated "
                "here. A fact about a run-time value is an `assert(...)` inside a function.\n",
                (long)d->line, (long)d->col);
        diagnostic_show_line(d->line, d->col);
        exit(1);
    }
    if (layout) return;                       // the C compiler decides it (_Static_assert)
    __int128 v;
    if (!sa_eval(c, &v)) {
        fprintf(stderr, "[E133] Error Ln %li, Col %li: this module-scope `assert` cannot be evaluated "
                "(a division by zero?).\n", (long)d->line, (long)d->col);
        diagnostic_show_line(d->line, d->col);
        exit(1);
    }
    if (!v) {
        fprintf(stderr, "[E134] Error Ln %li, Col %li: module-scope assertion is false.\n",
                (long)d->line, (long)d->col);
        diagnostic_show_line(d->line, d->col);
        exit(1);
    }
}

// Return a refinement type alias's constraint list if `t` names one, else NULL.
// (Constraints live on the DECL_TYPE_ALIAS, not on the using declaration.)
static ExprList *alias_constraints_for(Type *t) {
    if (!t || t->kind != TYPE_SIMPLE || !t->base_type) return NULL;
    if ((size_t)t->base_type->length >= 256) return NULL;
    char nm[256];
    memcpy(nm, t->base_type->name, t->base_type->length);
    nm[t->base_type->length] = '\0';
    extern Symbol *sema_lookup(const char *name);
    Symbol *sym = sema_lookup(nm);
    if (sym && sym->decl && sym->decl->kind == DECL_TYPE_ALIAS)
        return sym->decl->as.type_alias_decl.constraints;
    return NULL;
}


// P2/S3: THE scalar/pointer boundary conversion check — one call for "a value
// of static type `from` (VRA range r, source expr src_expr) flows into a slot
// of type `to`". Consolidates the boundary policy, in call order:
//   1. VRA range / overflow fit (literals, arithmetic)        [E086]
//   2. float <-> int rejection                                [E012]
//   3. integer narrowing / signedness soundness               [E086]
//   4. pointer & nominal (struct/enum) type-kind confusion    [E012]
//   5. refinement-type-alias constraints                      [E086]
// Each sub-check exits on violation. This is the boundary-level precursor to
// the full `subsumes(from, to, range)` relation (P2/S2). Callers pass the
// Zig-style sentinel discipline. A sentinel-terminated type `u8[:0]` promises its
// `.data` ends in the sentinel, which is what makes `.data` safe to hand to a
// NUL-scanning C API (`printf "%s"`, `open`, `strlen`). A value may LOSE that
// guarantee (a `u8[:0]` used as a plain `u8[]`) but may never GAIN one it lacks:
// coercing a non-terminated value — a general fixed `u8[N]`, a plain slice `u8[]`
// — into `u8[:0]` fabricates a terminator that is not in the backing storage, a
// buffer OVERREAD (potentially leaking memory) the moment `.data` reaches such an
// API. Reject it. Exempt: a source already carrying the SAME sentinel (string
// literals and string-literal-derived values ARE sentinel-terminated — Zig's
// `[N:0]u8`) and a string/char LITERAL (terminated into a fresh buffer by the
// emitter). Not `unsafe` (uw1): the terminator is a fact every C API the value reaches relies
// on, and copying into a `u8[:0]` is the safe spelling.
static void reject_sentinel_fabrication(Type *from, Type *to, Expr *src_expr,
                                        isize line, isize col, const char *ctx) {
    if (!from || !to) return;
    Type *f = resolve_type_alias(from);
    Type *t = resolve_type_alias(to);
    if (!f || !t) return;
    bool to_sentinel = (t->kind == TYPE_ARRAY || t->kind == TYPE_SLICE) && t->has_sentinel;
    if (!to_sentinel) return;
    // Source already carries the SAME sentinel → safe (sentinel → sentinel). String
    // literals and string-literal-derived values are sentinel-terminated, so they
    // pass here; a plain `u8[]` slice or a general fixed `u8[N]` does not.
    if ((f->kind == TYPE_ARRAY || f->kind == TYPE_SLICE) && f->has_sentinel)
        return;
    // A string/char literal is terminated into a fresh buffer by the emitter.
    if (src_expr && src_expr->kind == EXPR_STRING) return;
    char tb[128]; type_describe(t, tb, sizeof tb);
    fprintf(stderr, "[E089] Error Ln %li, Col %li: cannot use a non-terminated value as the "
            "sentinel-terminated type '%s'%s%s: its trailing sentinel is not guaranteed present, "
            "so a C API that scans for one (printf \"%%s\", open, strlen, …) would read past the "
            "buffer. Pass a string literal or a value already of a matching sentinel-terminated "
            "type.\n",
            (long)line, (long)col, tb, ctx ? " for " : "", ctx ? ctx : "");
    diagnostic_show_line(line, col);
    exit(1);
}

// A string literal is a FIXED-length sentinel type `[N:0]u8` (Zig): its length N
// lives in the TYPE (array_len), and bounds proofs trust it (`s[2]`, `i < s.len`).
// So an inferred `var s = "abcd"` is length-4 and may only be reassigned another
// length-4 string — assigning a different length would make the type's array_len
// diverge from the runtime value, an OOB (`var s="abcd"; s="xy"; s[3]`). Reject the
// mismatch (matching the old fixed-array behaviour). Coercion INTO a DYNAMIC slice
// (`u8[:0]`, array_len 0 — declared explicitly for a variable-length string) is
// unaffected: the target keeps no compile-time length, so bounds use the runtime
// `.len` instead.
static void reject_fixed_string_length_mismatch(Type *from, Type *to,
                                                isize line, isize col) {
    if (!from || !to) return;
    Type *f = resolve_type_alias(from);
    Type *t = resolve_type_alias(to);
    if (!f || !t) return;
    if (t->kind == TYPE_SLICE && t->array_len > 0 &&
        f->kind == TYPE_SLICE && f->array_len > 0 &&
        f->array_len != t->array_len) {
        fprintf(stderr, "[E090] Error Ln %li, Col %li: cannot assign a length-%ld string to a "
                "length-%ld string. An inferred string binding is fixed-length; declare it "
                "`u8[:0]` for a variable-length string.\n",
                (long)line, (long)col, (long)f->array_len, (long)t->array_len);
        diagnostic_show_line(line, col);
        exit(1);
    }
}

// source expr where available (enables the null-literal idiom, 0 -> *T); NULL
// is fine (that sub-check simply won't fire).
// ★ `*T` IS READ-ONLY, `*var T` IS WRITABLE (4b08e44), and since the C is emitted from the IR
// nothing enforced it: the old emitter wrote `const T*` and gcc refused a write, the IR one writes
// `T*`. So `*p = 1` through a `*u8` compiled and wrote, and a `*u8` passed to a `*var u8`
// parameter was accepted — every read-only pointer could be laundered into a writable one with
// no `unsafe` in sight. The distinction is checked here, in the language, as it should have been.
// ★ A TYPE IS NOT A FUNCTION (the call case of sema_infer_expr). `u32(i)` parsed, its callee a type
// expression no check judged (E127 reads an identifier), and lowering called the ARGUMENT: `v0()`,
// C that gcc refuses. `K(i)` on an enum did the same, and `S(i)` on `type S = u32` crashed the
// compiler.
static void sema_type_call_refuse(Expr *e, Expr *cx, Decl *cd) {
    char nm[128] = "this type";
    if (cd && cd->kind == DECL_TYPE_ALIAS) snprintf(nm, sizeof nm, "this type alias");   // its name is module-qualified here
    else if (cx->kind == EXPR_IDENTIFIER && cx->as.identifier_expr.id && cx->as.identifier_expr.id->length < 120)
        snprintf(nm, sizeof nm, "`%.*s`", (int)cx->as.identifier_expr.id->length, cx->as.identifier_expr.id->name);
    else if (cd && cd->kind == DECL_ENUM && cd->as.enum_decl.type_name && cd->as.enum_decl.type_name->length < 120)
        snprintf(nm, sizeof nm, "`%.*s`", (int)cd->as.enum_decl.type_name->length, cd->as.enum_decl.type_name->name);
    else if (cx->kind == EXPR_TYPE && cx->as.type_expr.type_value && cx->as.type_expr.type_value->base_type &&
             cx->as.type_expr.type_value->base_type->length < 120)
        snprintf(nm, sizeof nm, "`%.*s`", (int)cx->as.type_expr.type_value->base_type->length,
                 cx->as.type_expr.type_value->base_type->name);
    fprintf(stderr, "[E012] Error Ln %li, Col %li: %s is a type, not a function, so it cannot be called. "
            "Convert a number with `as` (`x as u32`, or `as?`, `as%%` or `as|` where it may not fit); "
            "name an enum's value by its variant (`K.A`); a struct is built by calling its name.\n",
            (long)e->line, (long)e->col, nm);
    diagnostic_show_line(e->line, e->col);
    exit(1);
}
// ★ A VOLATILE PLACE is one reached through a `*volatile T`: `*p`, `p.f`, `(*p).f`, `p.regs[i]`,
// at any depth. Each read and each write of it is one access the C compiler keeps, in program
// order: lowering makes it a call to a compiler-provided intrinsic with the row `effects io`
// (lower.h, ir_volatile_access), so every analysis already treats it as what it is, a value
// nothing can predict and a write nothing can see. An array's `.len` is a constant, not a read.
static bool sema_ptr_volatile(Type *t) {
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    return t && t->kind == TYPE_POINTER && t->pointee_volatile;
}
static bool sema_place_volatile(Expr *e) {
    if (!e) return false;
    switch (e->kind) {
        case EXPR_DEREF: return sema_ptr_volatile(e->as.deref_expr.expr ? e->as.deref_expr.expr->type : NULL);
        case EXPR_MEMBER: {
            Expr *b = e->as.member_expr.target;
            Type *bt = b ? b->type : NULL; while (bt && bt->kind == TYPE_COMPTIME) bt = bt->element_type;
            if (bt && bt->kind == TYPE_ARRAY) return false;
            return b && (sema_ptr_volatile(b->type) || sema_place_volatile(b));
        }
        case EXPR_INDEX: {
            Expr *b = e->as.index_expr.target;
            return b && (sema_ptr_volatile(b->type) || sema_place_volatile(b));
        }
        default: return false;
    }
}
static void sema_volatile_refuse(Expr *e, const char *what) {
    fprintf(stderr, "[E012] Error Ln %li, Col %li: %s a volatile place: through a `*volatile` pointer "
            "each access is one read or one write of an integer, a bool, a float, a pointer or an "
            "enum without payloads. Read "
            "or write the fields one at a time, through the pointer.\n", (long)e->line, (long)e->col, what);
    diagnostic_show_line(e->line, e->col);
    exit(1);
}
static bool sema_is_readonly_ptr(Type *t) {
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    return t && t->kind == TYPE_POINTER && !t->pointee_mutable;
}
// A write to `target` that reaches its place THROUGH a read-only pointer: `*p`, `p.f`, `p[i]`
// (a pointer to an array), at any depth (`(*p).a.b`, `p.arr[i]`). E009 inside `unsafe` too:
// `unsafe` permits a raw dereference, not a write the pointer's type forbids.
// May the program write the place `e` names? A `var` binding or a `var` parameter; an element
// or a field of a writable place (or of a `var` slice parameter); what a `*var T` points to.
static bool sema_place_writable(Expr *e) {
    if (!e) return false;
    switch (e->kind) {
        case EXPR_IDENTIFIER: {
            if (e->local_writable) return e->local_writable == 1;   // resolve's answer (resolve.h)
            Id *id = e->as.identifier_expr.id;
            if (!id || id->length >= 256) return false;
            char buf[256]; memcpy(buf, id->name, (size_t)id->length); buf[id->length] = 0;
            extern Symbol *sema_lookup(const char *name);
            Symbol *sym = sema_lookup(buf);
            if (!sym) return false;
            if (sym->is_mutable) return true;
            return sym->decl && sym->decl->kind == DECL_VARIABLE &&
                   sym->decl->as.variable_decl.is_parameter && sym->decl->as.variable_decl.type &&
                   sym->decl->as.variable_decl.type->mode == MODE_MUTABLE;
        }
        case EXPR_INDEX: {
            Expr *b = e->as.index_expr.target;
            Type *bt = b ? b->type : NULL; while (bt && bt->kind == TYPE_COMPTIME) bt = bt->element_type;
            if (bt && bt->kind == TYPE_POINTER) return bt->pointee_mutable;
            return sema_place_writable(b) || (bt && bt->mode == MODE_MUTABLE);
        }
        case EXPR_MEMBER: {
            Expr *b = e->as.member_expr.target;
            Type *bt = b ? b->type : NULL; while (bt && bt->kind == TYPE_COMPTIME) bt = bt->element_type;
            if (bt && bt->kind == TYPE_POINTER) return bt->pointee_mutable;
            return sema_place_writable(b);
        }
        case EXPR_DEREF: {
            Type *pt = e->as.deref_expr.expr ? e->as.deref_expr.expr->type : NULL;
            while (pt && pt->kind == TYPE_COMPTIME) pt = pt->element_type;
            return pt && pt->kind == TYPE_POINTER && pt->pointee_mutable;
        }
        default: return false;
    }
}
static void sema_check_write_through_readonly(Expr *target, isize line, isize col) {
    for (Expr *e = target; e; ) {
        Expr *base = NULL;
        if (e->kind == EXPR_DEREF)       base = e->as.deref_expr.expr;
        else if (e->kind == EXPR_MEMBER) base = e->as.member_expr.target;
        else if (e->kind == EXPR_INDEX)  base = e->as.index_expr.target;
        else break;
        if (base && sema_is_readonly_ptr(base->type)) {
            Id *bid = base->kind == EXPR_IDENTIFIER ? base->as.identifier_expr.id : NULL;
            fprintf(stderr, "[E009] Error Ln %li, Col %li: cannot write through the read-only pointer%s%.*s%s: "
                    "a `*T` may be read, not written, inside `unsafe` too. Declare it `*var T` to "
                    "write through it.\n", (long)line, (long)col,
                    bid ? " `" : "", bid ? (int)bid->length : 0, bid ? bid->name : "", bid ? "`" : "");
            diagnostic_show_line(line, col);
            exit(1);
        }
        e = base;
    }
}
// ★ AN IMMUTABLE BINDING'S ELEMENTS AND FIELDS ARE IMMUTABLE TOO, and so is a module constant.
// Spec 07 ("writing to an immutable binding's field is ill-formed") and 09 ("the left-hand side
// shall be a mutable lvalue") said so, and only a write to the NAME was refused: `a[0] = 9` and
// `s.v = 9` on immutable bindings compiled, `f(var a)` lent an immutable array to be written,
// `var r = var x` made a writable view of an immutable `x`, and every one of them wrote a module
// constant table too, which is read-only static data. The place must be one the program may write
// (sema_place_writable), whatever the route, and inside `unsafe` as well.
// The immutable BINDING whose storage `place` is, or NULL: an immutable local, a shared parameter
// or a module constant (`*global` says which), never an owned (`mov`) parameter of array type (the
// callee's own copy) and never anything reached through a pointer.
static bool sema_owned_array_param(Decl *rd) {
    if (!rd || rd->kind != DECL_VARIABLE || !rd->as.variable_decl.is_parameter) return false;
    Type *pt = rd->as.variable_decl.type;
    while (pt && pt->kind == TYPE_COMPTIME) pt = pt->element_type;
    return pt && pt->mode == MODE_OWNED && (pt->kind == TYPE_ARRAY || pt->kind == TYPE_SLICE);
}
static Expr *sema_readonly_root(Expr *place, bool *global, Id **shown) {
    *global = false; *shown = NULL;
    if (!place || sema_place_writable(place)) return NULL;
    Expr *root = place;
    while (root && (root->kind == EXPR_INDEX || root->kind == EXPR_MEMBER)) {
        Expr *b = root->kind == EXPR_INDEX ? root->as.index_expr.target : root->as.member_expr.target;
        Type *bt = b ? b->type : NULL; while (bt && bt->kind == TYPE_COMPTIME) bt = bt->element_type;
        if (bt && bt->kind == TYPE_POINTER) return NULL;
        root = b;
    }
    if (!root || root->kind != EXPR_IDENTIFIER || !root->as.identifier_expr.id) return NULL;
    Decl *rd = root->decl;
    *shown = root->as.identifier_expr.id;
    if (sema_owned_array_param(rd)) return NULL;
    if (rd && rd->kind == DECL_VARIABLE && !rd->as.variable_decl.is_parameter) {
        extern DeclList *sema_decls;
        for (DeclList *dl = sema_decls; dl && !*global; dl = dl->next) if (dl->decl == rd) *global = true;
        if (rd->as.variable_decl.name) *shown = rd->as.variable_decl.name;
    }
    return root;
}
// ★ A SLICE IS WRITTEN THROUGH ONLY WHERE `var` WAS WRITTEN WHEN IT WAS MADE (hole 83). A slice does not
// say what it views: text, a module constant and an immutable array are views like any other. A `var`
// binding or a `var` struct lets the program replace the slice, and it was taken to allow a write through
// it too: `var l = Lexer("abc")  l.src[0] = 9` stored into read-only memory. The slice's own type says it:
// `var a[0..4]` and a `var u8[]` parameter or result are `var` slices; an owned (`mov`) one is written by
// whoever may write its owner. A field cannot hold a `var` slice (E126), so one kept in a field is read.
static Type *sema_bare_type(Expr *e) {
    Type *t = e ? e->type : NULL;
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    return t;
}
// Is t a slice, and how is it held? `T[]` is an array of unknown length here; a `var b T[n]` with a
// run-time length is storage of its own, not a view.
static bool sema_slice_mode(Type *t, OwnershipMode *mode) {
    if (!t) return false;
    Type *u = resolve_type_alias(t);
    if (!u) u = t;
    if (u->kind != TYPE_SLICE && !(u->kind == TYPE_ARRAY && u->array_len < 0 && !u->is_vla)) return false;
    *mode = t->mode != MODE_SHARED ? t->mode : u->mode;
    return true;
}
static bool sema_slice_writable(Expr *s, long line) {
    OwnershipMode m;
    if (!sema_slice_mode(sema_bare_type(s), &m) || m != MODE_SHARED) return true;
    if (s->kind != EXPR_IDENTIFIER || !s->text_copy) return false;
    if (s->text_copy->rebound) return false;
    if (!s->text_copy->written) s->text_copy->written = line;
    return true;
}
// The slice made without `var` that a write to `place` goes through, or NULL. What a pointer reaches is
// the pointer's to say, and a write through a `var` slice changes what it views, whatever held the slice.
static bool sema_is_part(Expr *e) {
    return e->kind == EXPR_INDEX && e->as.index_expr.index && e->as.index_expr.index->kind == EXPR_RANGE;
}
static Expr *sema_readonly_slice_in(Expr *place, long line) {
    for (Expr *e = place; e && (e->kind == EXPR_INDEX || e->kind == EXPR_MEMBER); ) {
        Expr *b = e->kind == EXPR_INDEX ? e->as.index_expr.target : e->as.member_expr.target;
        Type *bt = sema_bare_type(b);
        if (!bt || bt->kind == TYPE_POINTER) return NULL;
        if (sema_is_part(b)) { e = b; continue; }      // `a[2..6][0]`: a part made here, asked of what it is cut from
        OwnershipMode m;
        if (e->kind == EXPR_INDEX && sema_slice_mode(bt, &m)) {
            if (!sema_slice_writable(b, line)) return b;
            if (m == MODE_MUTABLE) return NULL;
        }
        e = b;
    }
    return NULL;
}
static void sema_refuse_readonly_slice(Expr *s, isize line, isize col, const char *how) {
    Expr *r = s; bool kept = false;
    while (r->kind == EXPR_INDEX || r->kind == EXPR_MEMBER) {
        if (r->kind == EXPR_MEMBER || !r->as.index_expr.index || r->as.index_expr.index->kind != EXPR_RANGE) kept = true;
        r = r->kind == EXPR_INDEX ? r->as.index_expr.target : r->as.member_expr.target;
    }
    Id *id = r->kind == EXPR_IDENTIFIER ? r->as.identifier_expr.id : NULL;
    int n = id ? (int)id->length : 0; const char *nm = id ? id->name : "";
    fprintf(stderr, "[E009] Error Ln %li, Col %li: cannot %s ", (long)line, (long)col, how);
    if (id && s->text_copy)
        fprintf(stderr, "'%.*s', which is given another text at line %ld: it is then a view of that text, not its own copy. "
                "Write one name and give the other the new text.\n", n, nm, s->text_copy->rebound);
    else if (kept && id)
        fprintf(stderr, "a slice kept inside '%.*s': a slice held by a struct, a variant or an array is read-only, since it may "
                "view text or a constant. Write the array it views, or keep an array there.\n", n, nm);
    else if (id && r->made_line && r->made_how == 't')
        fprintf(stderr, "the slice '%.*s', which line %ld declares as `T[]`, a read-only slice: leave the type out there and write `var` "
                "before the value, as in `var %.*s = var a[0..4]`.\n", n, nm, r->made_line, n, nm);
    else if (id && r->made_line && r->made_how == 'c')
        fprintf(stderr, "the slice '%.*s', which was made without `var`: line %ld takes it from a call whose result is not `var T[]`, so it is "
                "read-only.\n", n, nm, r->made_line);
    else if (id && r->made_line)
        fprintf(stderr, "the slice '%.*s', which was made without `var` before its value at line %ld, so it is read-only: write "
                "`var %.*s = var ...` there.\n", n, nm, r->made_line, n, nm);
    else if (id)
        fprintf(stderr, "the slice '%.*s', which was made without `var`, so it is read-only.\n", n, nm);
    else
        fprintf(stderr, "a slice made without `var`: a function gives a slice to write through as `var T[]`.\n");
    diagnostic_show_line(line, col);
    exit(1);
}
// `s = X` on a name that has its own copy of a text.
static void sema_check_text_rebound(Expr *target, isize line, isize col) {
    TextCopy *tc = target && target->kind == EXPR_IDENTIFIER ? target->text_copy : NULL;
    if (!tc) return;
    if (!tc->rebound) tc->rebound = (long)line;
    if (!tc->written) return;
    Id *id = target->as.identifier_expr.id;
    fprintf(stderr, "[E009] Error Ln %li, Col %li: cannot give '%.*s' another text: it is its own copy of the first, and line %ld "
            "writes into it. Write one name and give the other the new text.\n", (long)line, (long)col, (int)id->length, id->name, tc->written);
    diagnostic_show_line(line, col);
    exit(1);
}
static void sema_check_place_writable(Expr *place, isize line, isize col, const char *how) {
    if (!place) return;
    if (sema_place_writable(place)) {
        Expr *s = sema_readonly_slice_in(place, (long)line);
        if (s) sema_refuse_readonly_slice(s, line, col, how);
        return;
    }
    Expr *root = place;
    while (root && (root->kind == EXPR_INDEX || root->kind == EXPR_MEMBER)) {
        Expr *b = root->kind == EXPR_INDEX ? root->as.index_expr.target : root->as.member_expr.target;
        Type *bt = b ? b->type : NULL; while (bt && bt->kind == TYPE_COMPTIME) bt = bt->element_type;
        if (bt && bt->kind == TYPE_POINTER) return;     // through a pointer: the read-only check's case
        root = b;
    }
    if (!root || root->kind != EXPR_IDENTIFIER || !root->as.identifier_expr.id) return;
    Id *id = root->as.identifier_expr.id;
    Decl *rd = root->decl;
    // ★ A SHARED PARAMETER'S ELEMENTS ARE READ-ONLY TOO. An array or slice parameter was
    // taken as an output reference, so `func f(b u8[16]) { b[0] = 4 }` wrote the caller's array
    // through a parameter the spec makes an immutable borrow (LANGUAGE 4.1, `p T`), and so did
    // `@store(b, ...)`, `var r = var b[0]`, `var b[0..4]` and `set(var b[0])` (hole 30); a struct
    // parameter's field write was already refused. A parameter the callee writes is declared
    // `var`. An owned (`mov`) array parameter is the callee's own copy, and stays writable.
    if (sema_owned_array_param(rd)) return;
    bool global = false;
    if (rd && rd->kind == DECL_VARIABLE && !rd->as.variable_decl.is_parameter) {
        extern DeclList *sema_decls;
        for (DeclList *dl = sema_decls; dl && !global; dl = dl->next) if (dl->decl == rd) global = true;
        if (rd->as.variable_decl.name) id = rd->as.variable_decl.name;   // the name as written
    }
    char buf[256]; int l = id->length < 255 ? (int)id->length : 255; memcpy(buf, id->name, (size_t)l); buf[l] = 0;
    if (global)
        fprintf(stderr, "[E009] Error Ln %li, Col %li: cannot %s the module constant '%s': a module "
                "constant is read-only. Copy it into a `var` to change the copy.\n", (long)line, (long)col, how, buf);
    else
        fprintf(stderr, "[E009] Error Ln %li, Col %li: cannot %s '%s', an immutable binding: its "
                "elements and fields are immutable too. Declare it `var`.\n", (long)line, (long)col, how, buf);
    diagnostic_show_line(line, col);
    exit(1);
}
static void fnptr_assign_check(Type *target, Expr *rhs, isize line, isize col);
// ── I.141: A WRAPPING OPERATION ON LITERALS WRAPS AT THE TYPE IT IS GIVEN ──────────────────────
// `x u8 = 250 +% 10` was E086 "arithmetic is not provably free of overflow", a contradictory
// message for a wrapping operator: the two literals are i32, so the operation was an i32 260, and
// the narrowing to u8 failed. A module constant `K u8 = 250 +% 10` was accepted at its declaration
// and E086 at every use, the use's materialization typing it the same way. With every leaf a
// literal there is no operand type to wrap at, and the type the program means is the destination's:
// the boundary retypes such a tree (the literals and every wrapping node) to it, so it wraps there
// and evaluates to 4 in the declaration and at every use alike. Only when every literal is itself a
// value of the destination type: `300 +% 10` in a u8 keeps its refusal, 300 being no u8.
static bool sema_is_wrap_op(TokenKind op) {
    return op == TOKEN_PLUS_PERCENT || op == TOKEN_MINUS_PERCENT || op == TOKEN_ASTERISK_PERCENT ||
           op == TOKEN_SLASH_PERCENT || op == TOKEN_SHIFT_LEFT_PERCENT;
}
static bool sema_wrap_literal_leaf(Expr *e, int bits, bool sgn, int depth) {
    if (!e || depth > 32) return false;
    if (e->kind == EXPR_LITERAL && !e->as.literal_expr.is_bool) {
        int64_t v = (int64_t)e->as.literal_expr.value;
        __int128 lo = sgn ? -((__int128)1 << (bits - 1)) : 0;
        __int128 hi = sgn ? ((__int128)1 << (bits - 1)) - 1 : (((__int128)1) << bits) - 1;
        return (__int128)v >= lo && (__int128)v <= hi;
    }
    return e->kind == EXPR_BINARY && sema_is_wrap_op(e->as.binary_expr.op) &&
           sema_wrap_literal_leaf(e->as.binary_expr.left, bits, sgn, depth + 1) &&
           (e->as.binary_expr.op == TOKEN_SHIFT_LEFT_PERCENT ||   // a shift's amount only counts
            sema_wrap_literal_leaf(e->as.binary_expr.right, bits, sgn, depth + 1));
}
static void sema_retype_wrap_tree(Expr *e, Type *t) {
    if (!e) return;
    if (e->kind == EXPR_LITERAL) {
        Type *lt = arena_push_aligned(sema_arena, Type); *lt = *t;
        lt->refine.known = true; lt->refine.lo = lt->refine.hi = (int64_t)e->as.literal_expr.value;
        e->type = lt;
        return;
    }
    Type *bt = arena_push_aligned(sema_arena, Type); *bt = *t; bt->refine.known = false;
    sema_retype_wrap_tree(e->as.binary_expr.left, t);
    if (e->as.binary_expr.op != TOKEN_SHIFT_LEFT_PERCENT) sema_retype_wrap_tree(e->as.binary_expr.right, t);
    e->type = bt;
}

// ★ A FIXED ARRAY SHORTER THAN ITS DESTINATION IS REFUSED WHERE THE TYPES MEET (fa1). Only a direct
// call's argument was checked, after lowering, by its length obligation. A call through a pointer,
// a struct constructor and a variant constructor owed nothing: `f(b)` with `b i32[1]` and
// `f *func(i32[8]) i32`, `Box(b)` and `O.Some(b)` with a field `d i32[4]` and `b i32[2]` read past b.
// An argument keeps the code its obligation had, E087; a field is E012.
// (An array literal never reaches this: check_conversion checks its length itself.)
static void reject_shorter_fixed_array(Type *from, Type *to, isize line, isize col,
                                       const char *ctx, const char *label) {
    Type *f = from, *t = to;
    while (f && f->kind == TYPE_COMPTIME) f = f->element_type;
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    f = resolve_type_alias(f); t = resolve_type_alias(t);
    if (!f || !t || (f->kind != TYPE_ARRAY && f->kind != TYPE_SLICE) || t->kind != TYPE_ARRAY || t->array_len < 0) return;
    bool arg = ctx && strstr(ctx, "argument");
    bool field = ctx && strstr(ctx, "field");
    // A slice's length is not in its type. An argument's is proven by the analyses (E087); a field has
    // no such obligation, and its constructor was C that gcc refuses.
    if (f->kind == TYPE_SLICE || f->array_len < 0) {
        if (!field) return;
        char sb[128], ab[128];
        type_describe(f, sb, sizeof sb); type_describe(t, ab, sizeof ab);
        fprintf(stderr, "[E012] Error Ln %li, Col %li: %s '%s' has incompatible type: a slice ('%s') does "
                "not convert to the fixed array '%s'.\n", (long)line, (long)col, ctx, label ? label : "", sb, ab);
        diagnostic_show_line(line, col);
        exit(1);
    }
    if (f->array_len == t->array_len) return;
    bool longer = f->array_len > t->array_len;
    if (!arg && !field && !longer) return; // a declaration or an assignment is E085, in the analyses
    char fb[128], tb[128];
    type_describe(f, fb, sizeof fb); type_describe(t, tb, sizeof tb);
    if (arg) fprintf(stderr, "[E087] Error Ln %li, Col %li: argument does not satisfy the parameter's "
                     "sized-slice constraint: it is '%s', and the parameter is '%s'\n",
                     (long)line, (long)col, fb, tb);
    else fprintf(stderr, "[E012] Error Ln %li, Col %li: %s '%s' has incompatible type: '%s' has %s "
                 "elements than '%s'.\n", (long)line, (long)col, ctx, label ? label : "", fb,
                 longer ? "more" : "fewer", tb);
    diagnostic_show_line(line, col);
    // `T[N]` is a length, not a bound (spec 7): the part that is meant is written
    if (longer && arg && f->mode != MODE_OWNED)
        fprintf(stderr, "   = help: pass the %lld elements it takes: `b[0..%lld]` for an array `b`\n",
                (long long)t->array_len, (long long)t->array_len);
    else if (longer)
        fprintf(stderr, "   = help: copy the elements it takes first, for an array `b`: `c = [b[i] for i in 0..%lld]`\n",
                (long long)t->array_len);
    exit(1);
}

static bool sema_yields_array_literal(Expr *e) {
    if (!e) return false;
    if (e->kind == EXPR_ARRAY_LITERAL) return true;
    if (e->kind != EXPR_MATCH) return false;
    for (ExprMatchCase *k = e->as.match_expr.cases; k; k = k->next) if (sema_yields_array_literal(k->body)) return true;
    return false;
}
// A literal has no type of its own to insist on: one that may land in a place of type `to` (a union's value).
static bool sema_literal_lands(Expr *e, Type *to) {
    while (to && to->kind == TYPE_COMPTIME) to = to->element_type;
    to = to ? resolve_type_alias(to) : NULL;
    if (!e || !to) return false;
    if (to->kind == TYPE_ARRAY || to->kind == TYPE_VECTOR) return sema_yields_array_literal(e);
    while (e->kind == EXPR_UNARY && e->as.unary_expr.op == TOKEN_MINUS) e = e->as.unary_expr.right;
    return e && e->kind == EXPR_FLOAT_LITERAL && is_float_type(to);
}
static void check_conversion(Type *from, Type *to, Range r, Expr *src_expr,
                             isize line, isize col,
                             const char *ctx, const char *label);
// ★ A LANE VALUE IS AN INITIALISER OF THE LANE TYPE (uw1e, hole 44). `@splat(V, x)`, each element
// of an array literal where a vector is expected, and a scalar beside a vector all become lanes,
// and only a lane COUNT was checked: `@splat(u8x16, 2.75)` held 2, `@splat(u64x2, &x)` and `v
// u64x2 = [&x, &x]` put an address into integer lanes in safe code, and `@splat(u32x4, S(3))` or
// `v + true` gave C that gcc refuses. Each is checked here as a declaration of the lane type
// checks its value: a wrong kind is E012, a float literal takes the lane type, and lowering
// converts the value with its narrowing owed (ir_coerce_lane: E086 where it may not fit).
static void sema_check_lane(Expr *x, Type *vt) {
    if (!x || !x->type || !vt || !vt->element_type) return;
    Range er = (x->kind == EXPR_LITERAL)
        ? (Range){ x->as.literal_expr.value, x->as.literal_expr.value, true }
        : (sema_ranges ? sema_eval_range(x, sema_ranges) : range_unknown());
    char vb[96] = "?";
    type_describe(vt, vb, sizeof vb);
    check_conversion(x->type, vt->element_type, er, x, x->line, x->col, "a lane of", vb);
}
static void check_conversion(Type *from, Type *to, Range r, Expr *src_expr,
                             isize line, isize col,
                             const char *ctx, const char *label) {
    // ★ A FUNCTION BECOMES A FUNCTION-POINTER VALUE AT EVERY BOUNDARY, not only at a variable's
    // initialiser. fnptr_assign_check (row containment: the function may do no more than the arrow
    // admits) had ONE caller, the `var` initialiser, so an `effects io` function passed as an
    // argument, returned, stored in a struct field or a sum payload, or assigned later into a pure
    // `*func` slot was accepted: a `func` declared pure performed io through it, and a function
    // with `effects diverge` handed to a total function's callback made that function hang. Every
    // boundary already comes through here.
    { Type *tt = to; while (tt && tt->kind == TYPE_COMPTIME) tt = tt->element_type;
      if (tt && tt->kind == TYPE_FUNC && src_expr) fnptr_assign_check(tt, src_expr, line, col); }
    reject_dropped_owner(from, to, src_expr, line, col, ctx, label);
    if (src_expr && src_expr->kind == EXPR_MUT) reject_lent_scalar_owner(from, to, src_expr->as.mut_expr.expr, line, col);
    // I.141: a wrapping operation whose every leaf is a literal takes the destination's type
    if (src_expr && src_expr->kind == EXPR_BINARY && sema_is_wrap_op(src_expr->as.binary_expr.op) && to) {
        Type *tt = to; while (tt && tt->kind == TYPE_COMPTIME) tt = tt->element_type;
        Type *ta = tt ? resolve_type_alias(tt) : NULL;
        int bits = 0; bool sgn = false;
        if (ta && is_integer_type(ta) && parse_iN_uN(ta, &bits, &sgn) && bits >= 1 && bits <= 64 &&
            sema_wrap_literal_leaf(src_expr, bits, sgn, 0)) {
            sema_retype_wrap_tree(src_expr, ta);
            from = src_expr->type;
            r = range_unknown();
        }
    }
    if (sema_ptr_volatile(from)) {
        Type *tt = to; while (tt && tt->kind == TYPE_COMPTIME) tt = tt->element_type;
        if (tt && tt->kind == TYPE_POINTER && !tt->pointee_volatile) {
            fprintf(stderr, "[E012] Error Ln %li, Col %li: a `*volatile` pointer cannot become a plain "
                    "pointer in %s '%s': every access through it would stop being kept. Keep the "
                    "pointer `*volatile`, or cast it inside `unsafe`.\n",
                    (long)line, (long)col, ctx ? ctx : "this conversion", label ? label : "");
            diagnostic_show_line(line, col);
            exit(1);
        }
    }
    if (sema_is_readonly_ptr(from)) {
        Type *tt = to; while (tt && tt->kind == TYPE_COMPTIME) tt = tt->element_type;
        if (tt && tt->kind == TYPE_POINTER && tt->pointee_mutable) {
            fprintf(stderr, "[E012] Error Ln %li, Col %li: a read-only pointer `*T` cannot become a "
                    "writable `*var T` in %s '%s'. Take a `*var T` where the pointer is made.\n",
                    (long)line, (long)col, ctx ? ctx : "this conversion", label ? label : "");
            diagnostic_show_line(line, col);
            exit(1);
        }
    }
    // ★ A COMPREHENSION'S BODY IS EVERY ELEMENT (hole 45): it converts to the destination's element
    // type as a written element does. It was exempt from the element rule and checked nowhere, so an
    // address went into a u64, a bool or a float into a u8, and an f64 into an f32 cell unrounded.
    if (src_expr && src_expr->kind == EXPR_ARRAY_COMPREHENSION && to) {
        Type *tt = to;
        while (tt && tt->kind == TYPE_COMPTIME) tt = tt->element_type;
        tt = tt ? resolve_type_alias(tt) : NULL;
        Expr *body = src_expr->as.array_comprehension_expr.body;
        if (tt && (tt->kind == TYPE_ARRAY || tt->kind == TYPE_SLICE) && tt->element_type && body && body->type) {
            check_conversion(body->type, tt->element_type,
                             sema_ranges ? sema_eval_range(body, sema_ranges) : range_unknown(),
                             body, body->line, body->col, "array element", label);
            if (src_expr->type && src_expr->type->kind == TYPE_ARRAY) {
                Type *nt = arena_push_aligned(sema_arena, Type);
                *nt = *src_expr->type;
                nt->element_type = tt->element_type;
                src_expr->type = from = nt;
            }
        }
    }
    // ★ AN ARRAY LITERAL TAKES THE DESTINATION'S ELEMENT TYPE. `[1, 2, 3, 4]` types as i32[4]
    // (its elements are literals), and outside a declaration nothing retyped it: lowering then
    // materialised an int32_t[4], and a `u8[4]` parameter, a `u8[]` slice or a struct's `u8[4]`
    // field received its BYTES — `third([1, 2, 3, 4])` read 0 where it meant 3, accepted and
    // silently wrong. Here the destination is known, so each element is checked against the
    // element type (a value that does not fit is refused, as in a declaration) and the literal
    // is retyped to it, which is what lowering reads.
    // A `case` that yields such literals is each of its arms (vz1): its type was the first arm's, f64[4] or
    // i32[4], and landing in a vector the C had an array's address for its lanes.
    if (src_expr && src_expr->kind == EXPR_MATCH && to && sema_yields_array_literal(src_expr)) {
        Type *tt = to; while (tt && tt->kind == TYPE_COMPTIME) tt = tt->element_type;
        tt = tt ? resolve_type_alias(tt) : NULL;
        if (tt && (tt->kind == TYPE_ARRAY || tt->kind == TYPE_VECTOR)) {
            for (ExprMatchCase *k = src_expr->as.match_expr.cases; k; k = k->next)
                if (k->body) check_conversion(k->body->type, to, range_unknown(), k->body, k->body->line ? k->body->line : line,
                                              k->body->line ? k->body->col : col, ctx, label);
            src_expr->type = tt;
            return;
        }
    }
    // A TEXT given to a fixed array has its length, as an array literal has (tl2): `g u8[4] = "abcdefgh"` kept
    // four bytes and `= "ab"` was padded with zeros, both in silence. An argument that is too short is E087.
    if (src_expr && src_expr->kind == EXPR_STRING && src_expr->type && to) {
        Type *tt = to; while (tt && tt->kind == TYPE_COMPTIME) tt = tt->element_type;
        tt = tt ? resolve_type_alias(tt) : NULL;
        long long n = (long long)src_expr->type->array_len, want = tt && tt->kind == TYPE_ARRAY ? (long long)tt->array_len : -1;
        bool arg = ctx && !strncmp(ctx, "argument", 8);
        if (want >= 0 && n != want && !(arg && n < want)) {
            fprintf(stderr, "[E012] Error Ln %li, Col %li: the text has %lld byte%s but the %s%s%s has fixed length %lld. ", (long)line, (long)col,
                    n, n == 1 ? "" : "s", ctx ? ctx : "destination", label && *label ? " " : "", label ? label : "", want);
            if (n < want) fprintf(stderr, "Write the zeros that fill it: `\\0`, %lld time%s, at the end of the text.\n", want - n, want - n == 1 ? "" : "s");
            else fprintf(stderr, "Give it %lld bytes, or let it view the text: `u8[]`.\n", want);
            diagnostic_show_line(line, col);
            exit(1);
        }
    }
    if (src_expr && src_expr->kind == EXPR_ARRAY_LITERAL && to) {
        Type *tt = to;
        while (tt && tt->kind == TYPE_COMPTIME) tt = tt->element_type;
        tt = tt ? resolve_type_alias(tt) : NULL;
        // A VECTOR's lanes too (vz1). Only its float literals were retyped, not the literal: it was built as an
        // f64[4], or an int32_t[4], and read back lane by lane. `[1, 2, 70000, 4]` into a `Vec(4, u8)` compiled, an
        // i64 lane past 2^31 was refused, and a literal of three lanes went to gcc.
        if (tt && (tt->kind == TYPE_ARRAY || tt->kind == TYPE_SLICE || tt->kind == TYPE_VECTOR) && tt->element_type) {
            reject_forged_owned_pointer(from, tt, src_expr, line, col, ctx, label);
            int n = 0;
            for (ExprList *el = src_expr->as.array_literal_expr.elements; el; el = el->next, n++) {
                Expr *x = el->expr;
                if (!x || !x->type) continue;
                Range er = (x->kind == EXPR_LITERAL)
                    ? (Range){ x->as.literal_expr.value, x->as.literal_expr.value, true }
                    : (sema_ranges ? sema_eval_range(x, sema_ranges) : range_unknown());
                if (tt->kind == TYPE_VECTOR) { sema_check_lane(x, tt); continue; }
                check_conversion(x->type, tt->element_type, er, x, x->line, x->col,
                                 "array element", label);
            }
            // A FIXED destination needs exactly its length, as a declaration does: a shorter
            // literal handed to a `u8[4]` parameter is a 3-element temporary the callee may read
            // at index 3.
            if (tt->kind == TYPE_VECTOR && n != tt->array_len) {
                fprintf(stderr, "[E012] Error Ln %li, Col %li: Vec(%ld, ...) needs %ld lane values, got %d.\n", (long)line, (long)col,
                        (long)tt->array_len, (long)tt->array_len, n);
                diagnostic_show_line(line, col);
                exit(1);
            }
            if (tt->kind == TYPE_VECTOR) { src_expr->type = tt; return; }
            if (tt->kind == TYPE_ARRAY && tt->array_len >= 0 && n != tt->array_len) {
                fprintf(stderr, "[E012] Error Ln %li, Col %li: array literal has %d element(s) but "
                        "the %s%s%s has fixed length %lld.\n", (long)line, (long)col, n,
                        ctx ? ctx : "destination", label && *label ? " " : "", label ? label : "",
                        (long long)tt->array_len);
                diagnostic_show_line(line, col);
                exit(1);
            }
            if (src_expr->type && src_expr->type->kind == TYPE_ARRAY) {
                Type *nt = arena_push_aligned(sema_arena, Type);
                *nt = *src_expr->type;
                nt->element_type = tt->element_type;
                nt->array_len = n;
                src_expr->type = nt;
            }
            return;          // the element checks ARE this conversion
        }
    }
    // An array is no vector, whatever its element (vz1): `v Vec(4, f32) = a` with a an f64[4] copied 32 bytes, or
    // with a generic's result 64, into the 16 of the vector, in safe code. Only a literal takes a vector's type.
    {
        Type *vt = to, *vf = from;
        while (vt && vt->kind == TYPE_COMPTIME) vt = vt->element_type;
        while (vf && vf->kind == TYPE_COMPTIME) vf = vf->element_type;
        vt = vt ? resolve_type_alias(vt) : NULL; vf = vf ? resolve_type_alias(vf) : NULL;
        bool av = vt && vf && ((vt->kind == TYPE_VECTOR && (vf->kind == TYPE_ARRAY || vf->kind == TYPE_SLICE)) ||
                               (vf->kind == TYPE_VECTOR && (vt->kind == TYPE_ARRAY || vt->kind == TYPE_SLICE)));
        if (av) {
            char fb[128], tb[128]; type_describe(vf, fb, sizeof fb); type_describe(vt, tb, sizeof tb);
            fprintf(stderr, "[E012] Error Ln %li, Col %li: %s '%s' has type '%s', and '%s' is wanted: an array and a vector do "
                    "not convert. Read one with `@load(Vec(N, T), &a[0])`, or write its lanes out.\n", (long)line, (long)col,
                    ctx ? ctx : "this", label ? label : "", fb, tb);
            diagnostic_show_line(line, col);
            exit(1);
        }
    }
    // `T | markers` coercion: a union proven present (narrowed by `if r`) is used
    // as its payload T; using it unnarrowed where a non-union is expected is
    // rejected (it may be a marker). Construction (value/marker -> union) is done
    // earlier by sema_union_coerce at each boundary.
    {
        Type *tu = to;   while (tu && tu->kind == TYPE_COMPTIME) tu = tu->element_type;
        Type *fu = from; while (fu && fu->kind == TYPE_COMPTIME) fu = fu->element_type;
        Type *fpay = union_payload_type(fu);
        if (fpay && !union_payload_type(tu)) {
            // A bare marker IS a marker (I.103): there is no payload to test for or to read, under
            // `unsafe` or not, so name it rather than ask for a test.
            Variant *mv = (src_expr && src_expr->kind == EXPR_IDENTIFIER) ? src_expr->as.identifier_expr.variant : NULL;
            if (mv) {
                char fb[128], tb[128]; type_describe(fu, fb, sizeof fb); type_describe(to, tb, sizeof tb);
                fprintf(stderr, "[E063] Error Ln %li, Col %li: %s '%s': '%.*s' is a marker of '%s', not "
                        "a value of '%s'.\n", (long)line, (long)col, ctx ? ctx : "this", label ? label : "",
                        (int)mv->name->length, mv->name->name, fb, tb);
                diagnostic_show_line(line, col); exit(1);
            }
            // Not waived by `unsafe` (uw1): `if r` is the safe spelling, and safe code after the
            // block would reason from a marker's niche as from a value.
            if (sema_is_narrowed(src_expr)) {
                check_conversion(fpay, to, r, src_expr, line, col, ctx, label);
                return;
            }
            // Name the use (its context and, where there is one, the variable, parameter or function
            // it is for) and the union, and suggest the test on THAT name (dg1). It said "initialization
            // of variable value may be a marker; test it (`if r { … }`)" for `q *u8 = h`.
            char tb[128]; type_describe(to, tb, sizeof tb);
            char where[256];
            if (label && *label) snprintf(where, sizeof where, "%s '%s'", ctx ? ctx : "this use", label);
            else snprintf(where, sizeof where, "%s", ctx ? ctx : "this use");
            Id *un = (src_expr && src_expr->kind == EXPR_IDENTIFIER) ? src_expr->as.identifier_expr.id : NULL;
            if (un) {
                int n = (int)un->length;
                fprintf(stderr, "[E063] Error Ln %li, Col %li: %s: '%.*s' may be a marker; test it "
                        "(`if %.*s { … }`) or match it (`case %.*s { … }`) before using it as '%s'.\n",
                        (long)line, (long)col, where, n, un->name, n, un->name, n, un->name, tb);
            } else {
                fprintf(stderr, "[E063] Error Ln %li, Col %li: %s: the value may be a marker; bind it to a "
                        "name, then test it (`if r { … }`) or match it (`case r { … }`) before using it "
                        "as '%s'.\n", (long)line, (long)col, where, tb);
            }
            diagnostic_show_line(line, col); exit(1);
        }
    }
    // Keystone flip: EVERY integer numeric boundary — same-core refinement narrowing
    // AND cross-core narrowing/widening — is decided by ONE relation. When the value
    // provably fits the target (source interval ⊆ target range), the scattered checks
    // (fits / lossy / float-int / incompatible) would all accept, so route through
    // `value_fits` and only discharge the disequality residual (`!= k`, not an
    // interval). Behavior-preserving: a false verdict (non-integer, unknown/unfitting
    // range) falls through to the full checks below.
    if (sema_bool_is_one_side(from, to)) {
        reject_incompatible_conversion(from, to, src_expr, line, col, ctx, label);
        return;
    }
    if (value_fits(from, r, to)) return;

    reject_float_int_mismatch(from, to, line, col, ctx, label);
    // ★ f64 TO f32 IS WRITTEN (I.161, Marco's decision): it ROUNDS, and every other narrowing in
    // Lain is explicit. `x f32 = y` with y an f64 compiled. A float literal still takes an f32
    // destination's type (`x f32 = 1.5`), negated or not; anything computed needs `as f32`.
    {
        Type *fu = from, *tu = to;
        while (fu && fu->kind == TYPE_COMPTIME) fu = fu->element_type;
        while (tu && tu->kind == TYPE_COMPTIME) tu = tu->element_type;
        fu = resolve_type_alias(fu); tu = resolve_type_alias(tu);
        Expr *lit = src_expr;
        while (lit && lit->kind == EXPR_UNARY && lit->as.unary_expr.op == TOKEN_MINUS) lit = lit->as.unary_expr.right;
        bool narrows = fu && tu && is_float_type(fu) && is_float_type(tu) &&
                       memcmp(fu->base_type->name, "f64", 3) == 0 && memcmp(tu->base_type->name, "f32", 3) == 0;
        // ★ THE LITERAL IS RETYPED, NOT ONLY LET THROUGH (hole 43). It stayed an f64 constant, stored
        // into the f32 cell with no conversion: C rounded 3.99999999 to 4 and every reader of the IR
        // believed 3.99999999, so an index was proved from a value the program never has.
        if (narrows && lit && lit->kind == EXPR_FLOAT_LITERAL) sema_float_literal_as(src_expr, tu);
        else if (narrows) {
            fprintf(stderr, "[E012] Error Ln %li, Col %li: implicit conversion from 'f64' to 'f32' in %s '%s' "
                    "rounds the value: write `as f32`.\n", (long)line, (long)col,
                    ctx ? ctx : "this conversion", label ? label : "");
            diagnostic_show_line(line, col);
            exit(1);
        }
    }
    reject_incompatible_conversion(from, to, src_expr, line, col, ctx, label);
    reject_shorter_fixed_array(from, to, line, col, ctx, label);
    reject_sentinel_fabrication(from, to, src_expr, line, col, ctx);
    reject_fixed_string_length_mismatch(from, to, line, col);
    // (A refinement ALIAS's own constraint is the IR's obligation: the alias lowers to a refined
    // type — an interval, plus an excluded value for `!=` — enforced where a value narrows into it.)

    // Dual-run (measurement only, behind LAIN_KEYSTONE_DUALRUN — zero behavior
    // change). Reaching here means the scattered checks ACCEPTED an integer→integer
    // conversion that `value_fits` could NOT prove — a fall-through where the value's
    // range is unknown (a permissive accept) rather than proven. The count is the
    // residual reliance on the name table's permissiveness (the type-based-VRA gap).
    if (getenv("LAIN_KEYSTONE_DUALRUN")) {
        long long a, b, c, d;
        if (type_integer_range(from, &a, &b) && type_integer_range(to, &c, &d) &&
            !value_fits(from, r, to)) {
            char fb[96], tb[96];
            type_describe(from, fb, sizeof fb); type_describe(to, tb, sizeof tb);
            // Audit 2026-08-27: the whole residual is the arith-widened narrowing
            // path (i33/i34/i64 result of +/* narrowed to the declared type) with
            // an UNKNOWN result range — the deliberate overflow-ergonomics accept
            // (`x = x + 1` must compile). Sound (no UB/mem-unsafety; the KNOWN-range
            // overflow still rejects). Report range accurately so it is not mistaken
            // for a proven-small accept.
            bool eff_unbounded = !r.known ||
                r.min <= LLONG_MIN + 4096 || r.max >= LLONG_MAX - 4096;
            if (!eff_unbounded)
                fprintf(stderr, "[keystone-fallthrough] %s -> %s (r=[%lld,%lld] BOUNDED) — "
                        "a genuinely-bounded value the permissive path accepted but "
                        "value_fits could not prove — INVESTIGATE\n",
                        fb, tb, (long long)r.min, (long long)r.max);
            else
                fprintf(stderr, "[keystone-fallthrough] %s -> %s (range effectively unbounded) — "
                        "arith-widened narrowing, permissive accept (overflow-ergonomics)\n",
                        fb, tb);
        }
    }
}

// Phase 7: an operand of a comparison is exact. `off + n > a.len` compares
// the true sum, `w * h <= cap` the true product, `x - 1 < y` at x = 0 compares -1: the operand's
// `+ - *` tree is typed with the 128-bit ceiling, so its values past 64 bits are WIDE and live only
// in this comparison. Everywhere else (a store, an argument, an index, a quotient) the 64-bit rule
// stands, and an operation past 64 bits owes that it fits. When the tree needs more than 128 bits,
// or the target's C compiler has no 128-bit integer (cortex-m4, MSVC), the operand keeps the 64-bit
// rule too: a guard is then refused where it could overflow, as before, and never computed wrong.
//
// sema_exact_type returns the exact type of x (its own type when x is no integer `+ - *`), or NULL
// past 128 bits; with commit it also stores each wide type. A width only grows toward the root, so a
// root that fits means every node does, and the first pass decides before the second changes a node.
// A non-negative literal beside an unsigned operand counts as the narrowest unsigned type holding it
// where the result would be wide and signed only because of the literal's i32: `i + 1` on a usize is
// a u65, not an i66, so `i + 1 < a.len` compares two unsigned values (no sign test, no i128 casts).

// The exact type of x = `l op r` (an integer `+ - *`) from its operands' types: NULL past 128 bits.
static Type *sema_exact_binop(Expr *x, Type *lt, Type *rt) {
    TokenKind op = x->as.binary_expr.op;
    sema_exact_now = true;
    Type *t = path_f_result_type(lt, rt, op);
    if (t && sema_is_wide(t) && t->int_signed_cache && op != TOKEN_MINUS) {
        Type *plt = lt, *prt = rt;
        for (int side = 0; side < 2; side++) {
            Expr *lit = side ? x->as.binary_expr.right : x->as.binary_expr.left;
            Type *other = side ? lt : rt;
            int ob = 0; bool os = true; __int128 lv = 0;
            if (!lit || lit->kind != EXPR_LITERAL || lit->as.literal_expr.is_bool || !sa_eval(lit, &lv) ||
                lv < 0 || !parse_iN_uN(other, &ob, &os) || os) continue;
            int w = 1;
            while (w < 64 && (lv >> w) != 0) w++;
            if (side) prt = make_int_type(w, false); else plt = make_int_type(w, false);
        }
        t = path_f_result_type(plt, prt, op);
    }
    sema_exact_now = false;
    return t;
}
// A committed node is marked `exact`, so a later typing of it alone (a pass that types `n - 1` of
// `i < n - 1` again) keeps its exact type instead of the 64-bit one.
static Type *sema_exact_type(Expr *x, bool commit) {
    if (!x || x->kind != EXPR_BINARY) return x ? x->type : NULL;
    TokenKind op = x->as.binary_expr.op;
    Expr *l = x->as.binary_expr.left, *r = x->as.binary_expr.right;
    if ((op != TOKEN_PLUS && op != TOKEN_MINUS && op != TOKEN_ASTERISK) || !l || !r || !x->type ||
        !l->type || !r->type || !is_integer_type(l->type) || !is_integer_type(r->type))
        return x->type;
    Type *lt = sema_exact_type(l, commit), *rt = sema_exact_type(r, commit);
    if (!lt || !rt) return NULL;
    Type *t = sema_exact_binop(x, lt, rt);
    if (!t || !sema_is_wide(t)) return t ? x->type : NULL;   // at most 64 bits: the type it has
    if (commit) { x->type = t; x->exact = true; }
    return t;
}
static bool sema_target_has_int128(void) {
    return target.pointer_size == 8 && !(target.triple && strstr(target.triple, "msvc"));
}
static void sema_exact_operand(Expr *x) {
    if (sema_exact_off || !sema_target_has_int128()) return;
    if (sema_exact_type(x, false)) (void)sema_exact_type(x, true);
}

// P2/S3: reject a type-confused comparison (==, !=, <, <=, >, >=). Comparing a
// pointer to a non-pointer (`p == 0` too: `0` is not a pointer), two pointers with
// different pointee types, or a float to an integer are confusions that emit
// broken/mis-evaluated C. Integer signedness is intentionally NOT policed here
// — i32-vs-usize comparisons (`i < xs.len`) are idiomatic; struct/enum '==' is
// handled separately. `unsafe` does not bypass it: it licenses memory operations, not
// comparing an f64 with an i32 (accepted inside `unsafe` until 2026-10-01).
// The bitwise operators, `%` and the forms with an overflow policy take INTEGERS, scalars or lanes (spec 07, 08).
// io1: only the scalar bitwise ones and `%` were asked. `x *% y` of an i32 and an f64 converted y to an i32 first:
// undefined out of its range, and 5 *% 2.5 was 10. A mix with the float on the left was already E012.
static void sema_check_integer_operator(Expr *e, Type *lt, Type *rt) {
    TokenKind k = e->as.binary_expr.op; const char *os = token_kind_to_str(k); char why[160];
    switch (k) {
        case TOKEN_AMPERSAND: case TOKEN_PIPE: case TOKEN_CARET:
        case TOKEN_SHIFT_LEFT: case TOKEN_SHIFT_RIGHT: case TOKEN_SHIFT_LEFT_PERCENT:
            snprintf(why, sizeof why, "bitwise operators take integers (spec 08)"); break;
        case TOKEN_PERCENT: snprintf(why, sizeof why, "`%%` is defined on integers only (spec 08)"); break;
        case TOKEN_PLUS_PERCENT: case TOKEN_MINUS_PERCENT: case TOKEN_ASTERISK_PERCENT: case TOKEN_SLASH_PERCENT:
        case TOKEN_PLUS_PIPE: case TOKEN_MINUS_PIPE: case TOKEN_ASTERISK_PIPE: case TOKEN_SLASH_PIPE:
        case TOKEN_PLUS_QUESTION: case TOKEN_MINUS_QUESTION: case TOKEN_ASTERISK_QUESTION:
            snprintf(why, sizeof why, "it says what an integer does when it overflows (spec 07); floats take `%c`", os[0]); break;
        default: return;
    }
    for (int side = 0; side < 2; side++) {
        Type *t = side ? rt : lt, *n = t ? resolve_type_alias(t) : NULL;
        if (n && n->kind == TYPE_VECTOR) n = n->element_type ? resolve_type_alias(n->element_type) : NULL;
        if (!n || !is_float_type(n)) continue;
        char tb[128]; type_describe(t, tb, sizeof tb);
        fprintf(stderr, "[E012] Error Ln %li, Col %li: `%s` on a `%s` operand: %s.\n", (long)e->line, (long)e->col, os, tb, why);
        diagnostic_show_line(e->line, e->col);
        exit(1);
    }
}
static void check_comparison_operands(Type *lt, Type *rt, Expr *le, Expr *re,
                                      const char *op, isize line, isize col) {
    if (!lt || !rt) return;
    Type *l = lt, *r = rt;
    while (l && l->kind == TYPE_COMPTIME) l = l->element_type;
    while (r && r->kind == TYPE_COMPTIME) r = r->element_type;
    if (!l || !r) return;
    l = resolve_type_alias(l);
    r = resolve_type_alias(r);
    if (l == r) return;
    bool l_ptr = (l->kind == TYPE_POINTER), r_ptr = (r->kind == TYPE_POINTER);
    bool bad = false;
    if ((is_float_type(l) && is_integer_type(r)) || (is_integer_type(l) && is_float_type(r))) {
        bad = true;                                          // float vs int
    } else if (sema_bool_is_one_side(l, r)) {
        bad = true;                                          // bool vs a number: `flag == 1`
    } else if (l_ptr || r_ptr) {
        if (l_ptr && r_ptr) {
            if (types_equal_exact(l->element_type, r->element_type)) return;  // same pointee
        }
        bad = true;
    }
    if (!bad) return;
    char lb[128], rb[128];
    type_describe(l, lb, sizeof lb);
    type_describe(r, rb, sizeof rb);
    fprintf(stderr,
        "[E012] Error Ln %li, Col %li: incompatible operand types for '%s': '%s' and '%s'%s.\n",
        (long)line, (long)col, op, lb, rb,
        l_ptr != r_ptr && is_zero_int_literal(l_ptr ? re : le) ? NULL_POINTER_HELP : "");
    diagnostic_show_line(line, col);
    exit(1);
}

/*─────────────────────────────────────────────────────────────────╗
│ 2) Keep the top-level DeclList for struct lookups              │
╚─────────────────────────────────────────────────────────────────*/

/* lookup a struct Decl node by its name Id */
static DeclStruct *find_struct_decl(Id *struct_name) {
  if (!struct_name)
    return NULL;
  for (DeclList *dl = sema_decls; dl; dl = dl->next) {
    Decl *d = dl->decl;
    if (d && d->kind == DECL_STRUCT &&
        d->as.struct_decl.name->length == struct_name->length &&
        strncmp(d->as.struct_decl.name->name, struct_name->name,
                struct_name->length) == 0) {
      return &d->as.struct_decl;
    }
  }
  return NULL;
}

// The refinement constraints of struct field `field` on a value of `struct_type`
// (forward-declared in ranges.h so sema_eval_range can seed a refined field read).
static ExprList *sema_member_field_constraints(Type *struct_type, Id *field) {
    if (!struct_type || struct_type->kind != TYPE_SIMPLE || !struct_type->base_type || !field)
        return NULL;
    DeclStruct *sd = find_struct_decl(struct_type->base_type);
    if (!sd) return NULL;
    for (DeclList *f = sd->fields; f; f = f->next) {
        if (!f->decl || f->decl->kind != DECL_VARIABLE) continue;
        Id *fn = f->decl->as.variable_decl.name;
        if (fn && fn->length == field->length &&
            strncmp(fn->name, field->name, fn->length) == 0)
            return f->decl->as.variable_decl.constraints;
    }
    return NULL;
}

/* lookup a field’s Type* given a struct and field Id */
static Type *lookup_struct_field_type(Id *struct_name, Id *field) {
  if (!struct_name) {
    fprintf(stderr, "internal error: lookup_struct_field_type called "
                    "with NULL struct_name\n");
    exit(70);                                   // an internal error, not a refused program
  }

  DeclStruct *sd = find_struct_decl(struct_name);
  if (!sd) {   // the only caller looked the struct up first
    fprintf(stderr, "internal error: lookup_struct_field_type: '%.*s' is not a struct\n",
            (int)struct_name->length, struct_name->name);
    exit(70);
  }
  for (DeclList *fld = sd->fields; fld; fld = fld->next) {
    Decl *vd = fld->decl;
    if (vd->kind == DECL_VARIABLE) {
      Id *fname = vd->as.variable_decl.name;
      if (fname->length == field->length &&
          strncmp(fname->name, field->name, fname->length) == 0) {
        return vd->as.variable_decl.type;
      }
    }
  }
  return NULL;
}

/*
    type inference/checking logic
*/

/* Unwrap wrapper types to get the underlying type (struct/array/slice) */
static Type *resolve_type_alias(Type *t);
static Type *sema_unwrap_type(Type *t);
// ★ `==` ON A STRUCT, AN ARRAY, A PLAIN ENUM (eq1). They were E012 ("Implement an 'equals'
// method"), so comparing two points was a helper per type. Two values compare equal when every
// field (every element) does: integers, bools and plain enums by value, floats as floats (a NaN
// field is unequal to itself, -0.0 equals 0.0), raw pointers by address, structs field by field.
// An array compares element by element when its elements are integers or bools (equal exactly
// when their bytes are, so one comparison of the bytes does it). A plain enum compares by tag. Not defined: a
// slice (its elements or its view? `s == "lit"` is the one slice comparison), an enum with
// fields and a union (matched with `case`), a vector (its `==` is a lane mask), an array of floats,
// pointers, enums or structs. The answer names the field that has none.
static Decl *sema_eq_decl(Type *t) {
    if (!t || t->kind != TYPE_SIMPLE || !t->base_type) return NULL;
    char b[256]; int l = t->base_type->length < 255 ? (int)t->base_type->length : 255;
    memcpy(b, t->base_type->name, (size_t)l); b[l] = 0;
    Symbol *s = sema_lookup(b);
    return s ? s->decl : NULL;
}
static bool sema_eq_plain_enum(Decl *d) {
    if (!d || d->kind != DECL_ENUM || d->as.enum_decl.is_union || d->as.enum_decl.type_params) return false;
    for (Variant *v = d->as.enum_decl.variants; v; v = v->next) if (v->fields) return false;
    return true;
}
static const char *sema_eq_why_not(Type *t, char *path, size_t pn, int depth) {
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    Type *u = t ? sema_unwrap_type(t) : NULL;
    if (u) t = u;
    if (!t || depth > 32) return "its type is not known here";
    if (is_integer_type(t) || is_bool_type(t) || is_float_type(t) || t->kind == TYPE_POINTER) return NULL;
    if (t->kind == TYPE_SLICE || (t->kind == TYPE_ARRAY && t->array_len < 0))
        return "a slice, which has no `==`: compare it with a string literal, or element by element";
    if (t->kind == TYPE_ARRAY) {
        Type *el = t->element_type; while (el && el->kind == TYPE_COMPTIME) el = el->element_type;
        Type *ue = el ? sema_unwrap_type(el) : NULL; if (ue) el = ue;
        if (el && (is_integer_type(el) || is_bool_type(el))) return NULL;
        return "an array whose elements are not integers or bools: compare the elements";
    }
    if (t->kind == TYPE_VECTOR) return "a vector, whose `==` is a mask of lanes, not one answer";
    Decl *d = sema_eq_decl(t);
    if (sema_eq_plain_enum(d)) return NULL;
    if (d && d->kind == DECL_ENUM)
        return d->as.enum_decl.is_union ? "a union: test it (`if x`) or match it with `case`"
                                        : "an enum with fields: match it with `case`";
    if (d && d->kind == DECL_STRUCT && !d->as.struct_decl.type_params) {
        for (DeclList *f = d->as.struct_decl.fields; f; f = f->next) {
            if (!f->decl || f->decl->kind != DECL_VARIABLE) continue;
            const char *w = sema_eq_why_not(f->decl->as.variable_decl.type, path, pn, depth + 1);
            if (w) {
                Id *fn = f->decl->as.variable_decl.name;
                char tmp[256]; snprintf(tmp, sizeof tmp, "%.*s%s%s", fn ? (int)fn->length : 1, fn ? fn->name : "?",
                                        path[0] ? "." : "", path);
                snprintf(path, pn, "%s", tmp);
                return w;
            }
        }
        return NULL;
    }
    return "a type with no `==`";
}
// Is `L op R` an `==`/`!=` on two values of one struct, array or plain enum type that has one?
// Refuses (E012) when the type is such an aggregate and has none, naming why.
static bool sema_agg_eq(Expr *e) {
    TokenKind op = e->as.binary_expr.op;
    if (op != TOKEN_EQUAL_EQUAL && op != TOKEN_BANG_EQUAL) return false;
    Expr *L = e->as.binary_expr.left, *R = e->as.binary_expr.right;
    if (!L || !R || L->kind == EXPR_STRING || R->kind == EXPR_STRING) return false;
    Type *lt = L->type, *rt = R->type;
    while (lt && lt->kind == TYPE_COMPTIME) lt = lt->element_type;
    while (rt && rt->kind == TYPE_COMPTIME) rt = rt->element_type;
    Type *ul = lt ? sema_unwrap_type(lt) : NULL;
    Decl *d = sema_eq_decl(ul ? ul : lt);
    bool agg = (ul && ul->kind == TYPE_ARRAY && ul->array_len >= 0) ||
               (d && d->kind == DECL_STRUCT) || (d && d->kind == DECL_ENUM && !d->as.enum_decl.is_union);
    if (!agg) return false;
    char tb[128]; type_describe(lt, tb, sizeof tb);
    char path[256]; path[0] = 0;
    const char *why = sema_eq_why_not(lt, path, sizeof path, 0);
    if (why) {
        if (path[0])
            fprintf(stderr, "[E012] Error Ln %li, Col %li: '%s' has no `%s`: its field '%s' is %s.\n",
                    (long)e->line, (long)e->col, tb, op == TOKEN_EQUAL_EQUAL ? "==" : "!=", path, why);
        else
            fprintf(stderr, "[E012] Error Ln %li, Col %li: '%s' has no `%s`: it is %s.\n",
                    (long)e->line, (long)e->col, tb, op == TOKEN_EQUAL_EQUAL ? "==" : "!=", why);
        diagnostic_show_line(e->line, e->col); exit(1);
    }
    char rb[128]; type_describe(rt, rb, sizeof rb);
    if (!rt || strcmp(tb, rb) != 0) {
        fprintf(stderr, "[E012] Error Ln %li, Col %li: `%s` compares two values of one type; these are '%s' "
                "and '%s'.\n", (long)e->line, (long)e->col, op == TOKEN_EQUAL_EQUAL ? "==" : "!=", tb, rb);
        diagnostic_show_line(e->line, e->col); exit(1);
    }
    return true;
}

static Type *sema_unwrap_type(Type *t) {
    while (t) {
        // With the new OwnershipMode system, we only unwrap pointer/comptime
        // The mode is just a field on the type, not a wrapper
        if (t->kind == TYPE_POINTER) t = t->element_type;
        else if (t->kind == TYPE_COMPTIME) t = t->element_type;
        // An alias of an ARRAY type (`type Buf4 = u8[K]`) is the array: indexing, `.len` and a
        // literal's length all read it through here. A scalar alias stays itself, since its
        // refinement is enforced on the name.
        else if (t->kind == TYPE_SIMPLE) { Type *a = resolve_type_alias(t); if (a && a != t && a->kind == TYPE_ARRAY) t = a; else break; }
        else break;
    }
    return t;
}



/* lookup an ADT Decl node by its name Id */
static DeclEnum *find_adt_decl(Id *adt_name) {
  if (!adt_name) return NULL;
  for (DeclList *dl = sema_decls; dl; dl = dl->next) {
    Decl *d = dl->decl;
    if (d) {
        if (d->kind == DECL_ENUM &&
            d->as.enum_decl.type_name->length == adt_name->length &&
            strncmp(d->as.enum_decl.type_name->name, adt_name->name, adt_name->length) == 0) {
          return &d->as.enum_decl;
        }
    }
  }
  return NULL;
}

/* lookup a variant in an ADT */
static Variant *lookup_adt_variant(DeclEnum *adt, Id *variant_name);
// ★ NAMED CONSTRUCTION (nc1). `Point(y: 20, x: 10)`: every argument names a field, or none does;
// each field is named exactly once. The arguments are moved to their fields' positions here, so
// every later reader of a construction (the checks, lowering) reads them positionally as before;
// each keeps where it was written (ExprList.order), and lowering evaluates them in that order.
// Idempotent: a placed argument is not moved twice. Only a construction takes names: a call of a
// function or through a pointer is refused. A union's marker (`ParseErr(line: 9)`) is placed when
// sema_union_coerce rebuilds it as `U.Marker(args)`; lowering refuses anything left unplaced.
static void sema_named_args(Expr *e) {
    ExprList *first = NULL; int n = 0;
    for (ExprList *a = e->as.call_expr.args; a; a = a->next, n++) if (a->name && !first) first = a;
    if (!first) return;
    Expr *cx = e->as.call_expr.callee;
    Decl *cd = cx ? cx->decl : NULL;
    DeclList *fields = NULL; Id *tname = NULL; const char *kind = NULL;
    if (cx && cd && cd->kind == DECL_STRUCT && (cx->kind == EXPR_TYPE || cx->kind == EXPR_IDENTIFIER)) {
        fields = cd->as.struct_decl.fields; tname = cd->as.struct_decl.name; kind = "struct";
    } else if (cx && cx->kind == EXPR_MEMBER) {
        Expr *t = cx->as.member_expr.target;
        DeclEnum *adt = (t && t->decl && t->decl->kind == DECL_ENUM) ? &t->decl->as.enum_decl
                      : (t && t->kind == EXPR_IDENTIFIER) ? find_adt_decl(t->as.identifier_expr.id) : NULL;
        Variant *v = adt ? lookup_adt_variant(adt, cx->as.member_expr.member) : NULL;
        if (v) { fields = v->fields; tname = v->name; kind = "variant"; }
    } else if (cx && cx->kind == EXPR_IDENTIFIER && cx->as.identifier_expr.variant) {
        Variant *v = cx->as.identifier_expr.variant;        // a union's marker, before its rebuild
        fields = v->fields; tname = v->name; kind = "marker";
    } else if (cx && cx->kind == EXPR_TYPE && cd && cd->kind == DECL_ENUM) {
        return;     // a marker typed as its enum: placed when sema_union_coerce rebuilds the call
    }
    long fl = first->expr ? (long)first->expr->line : (long)e->line;
    long fc = first->expr ? (long)first->expr->col : (long)e->col;
    if (!kind) {
        fprintf(stderr, "[E100] Error Ln %li, Col %li: a call's arguments are positional: `%.*s:` names a "
                "field, and only a struct or a variant is built by field name.\n",
                fl, fc, (int)first->name->length, first->name->name);
        diagnostic_show_line(fl, fc); exit(1);
    }
    int nf = 0; for (DeclList *f = fields; f; f = f->next) nf++;
    ExprList **at = arena_push_many_aligned(sema_arena, ExprList *, nf > 0 ? nf : 1);
    for (int k = 0; k < nf; k++) at[k] = NULL;
    int w = 0;
    for (ExprList *a = e->as.call_expr.args; a; a = a->next, w++) {
        long al = a->expr ? (long)a->expr->line : (long)e->line, ac = a->expr ? (long)a->expr->col : (long)e->col;
        if (!a->name) {
            fprintf(stderr, "[E100] Error Ln %li, Col %li: every argument of a construction names its field, or "
                    "none does: this one names none, and `%.*s:` does.\n",
                    al, ac, (int)first->name->length, first->name->name);
            diagnostic_show_line(al, ac); exit(1);
        }
        int k = 0; DeclList *f = fields;
        for (; f; f = f->next, k++)
            if (f->decl && f->decl->kind == DECL_VARIABLE && f->decl->as.variable_decl.name &&
                id_bytes_equal(f->decl->as.variable_decl.name, a->name)) break;
        if (!f) {
            fprintf(stderr, "[E128] Error Ln %li, Col %li: %s '%.*s' has no field '%.*s'\n", al, ac, kind,
                    (int)tname->length, tname->name, (int)a->name->length, a->name->name);
            diagnostic_show_line(al, ac); exit(1);
        }
        if (at[k]) {
            fprintf(stderr, "[E013] Error Ln %li, Col %li: the field '%.*s' is named twice in this "
                    "construction.\n", al, ac, (int)a->name->length, a->name->name);
            diagnostic_show_line(al, ac); exit(1);
        }
        at[k] = a;
        if (a->order < 0) a->order = w;
    }
    int k = 0; DeclList *f = fields;
    for (; f; f = f->next, k++) if (!at[k]) {
        Id *fn = (f->decl && f->decl->kind == DECL_VARIABLE) ? f->decl->as.variable_decl.name : NULL;
        fprintf(stderr, "[E012] Error Ln %li, Col %li: this construction of %s '%.*s' does not name the "
                "field '%.*s': every field is given a value.\n", (long)e->line, (long)e->col, kind,
                (int)tname->length, tname->name, fn ? (int)fn->length : 1, fn ? fn->name : "?");
        diagnostic_show_line(e->line, e->col); exit(1);
    }
    for (k = 0; k < nf; k++) at[k]->next = (k + 1 < nf) ? at[k + 1] : NULL;
    e->as.call_expr.args = nf > 0 ? at[0] : NULL;
}

static Variant *lookup_adt_variant(DeclEnum *adt, Id *variant_name) {
    for (Variant *v = adt->variants; v; v = v->next) {
        if (v->name->length == variant_name->length &&
            strncmp(v->name->name, variant_name->name, variant_name->length) == 0) {
            return v;
        }
    }
    return NULL;
}

/*──────────────────────────────────────────────────────────────────╗
│ Function-pointer typing (non-capturing `*func`/`*proc`)            │
╚──────────────────────────────────────────────────────────────────*/

// Synthesize the function-pointer type of a function decl.
static Type *fnptr_type_of_decl(Decl *d) {
    if (!d) return NULL;
    if (d->kind != DECL_FUNCTION && d->kind != DECL_EXTERN_FUNCTION) return NULL;
    TypeList *pts = NULL, *tail = NULL;
    for (DeclList *p = d->as.function_decl.params; p; p = p->next) {
        Type *pt = p->decl && p->decl->kind == DECL_VARIABLE ? p->decl->as.variable_decl.type
                 : p->decl && p->decl->kind == DECL_DESTRUCT ? p->decl->as.destruct_decl.type : NULL;      // ol1
        TypeList *node = type_list(sema_arena, pt);
        if (!pts) pts = node; else tail->next = node;
        tail = node;
    }
    // The source function's own row is what the assignment is checked against. A declared row
    // is believed on an extern and checked on a definition, so reading it here is reading the
    // same fact either way; where none was written the row is ∅, which is what silence means.
    EffectSet srow = d->as.function_decl.effects_declared
                   ? d->as.function_decl.effects_bound : 0;
    return type_func(sema_arena, pts, d->as.function_decl.return_type, srow);
}

// Is a function-pointer value of type `from` assignable to target `to`?
// Equal arity, structurally-equal parameter/return types, and ROW CONTAINMENT: the source may
// do no more than the arrow admits. This subsumes the old two-point `func <: proc` subtyping
// (∅ ⊆ ⊤ holds, ⊤ ⊆ ∅ does not) and extends it to every intermediate row, so an arrow can now
// say "may print, but terminates" — a bound the boolean could not express.
// A written `void` is no return type, in an arrow as on a declaration (I.151): `*func(i32) void`
// did not match a function declared with nothing written after its parameters.
static Type *fnptr_ret(Type *t) {
    Type *r = t ? t->element_type : NULL;
    if (r && r->kind == TYPE_SIMPLE && r->base_type && r->base_type->length == 4 &&
        memcmp(r->base_type->name, "void", 4) == 0) return NULL;
    return r;
}
// ★ A FUNCTION-POINTER TYPE CARRIES ITS REFINEMENTS, WITH VARIANCE (I.187). The structural match
// below compares types by their base (types_equal_exact reads `Pos` as i32), so the refinements
// fell away at the conversion while both sides went on believing them:
//   - a PARAMETER: `func inv(s Pos) i32` into `*func(i32) i32`, then `g(0)`. The callee assumes
//     s in [1, 9] at its entry, and nothing at a call through the pointer can check it: SIGFPE;
//   - a RETURN: `func zero() i32` into `*func() Pos`, then `100 / g()`. The call's result is
//     typed by the pointer, so `g() != 0` was "proven": a division by zero.
// So a parameter is CONTRAVARIANT: the pointer's parameter must state at least what the function
// assumes. A return is COVARIANT: the function must guarantee at least what the pointer promises,
// by its own refined return type or its literal return constraints (`from_ret`), which its
// code-86 ASSERT proves. Only an INTEGER parameter or return needs this: a parameter or return
// that is itself a function type, or an aggregate, must already be EQUAL with its refinements
// (types_equal_exact, I.190 and I.191), so a callback taking `Pos` and one taking `i32` do not
// convert either way. The refinement is read as lowering reads it into the IrType that VRA checks
// against (sema_refine_of), so the two cannot disagree.
// Can a value of function-pointer type `from` stand where `to` is expected, refinements included?
// The structure (arity, base types, row) is fnptr_types_assignable's; this reads only what it
// cannot see. On failure, `why` says which parameter or return, and what each side states.
static bool fnptr_refines_ok(Type *to, Type *from, ExprList *from_ret, char *why, size_t cap) {
    char ts[96], fs[96], d1[64], d2[64];   // a refinement's text is at most 56 bytes
    TypeList *a = to->func_params, *b = from->func_params;
    for (int k = 1; a && b; a = a->next, b = b->next, k++) {
        SemaRefine rt, rf;
        if (!sema_refine_of(a->type, NULL, &rt) || !sema_refine_of(b->type, NULL, &rf)) continue;
        bool lent = a->type->mode == MODE_MUTABLE || b->type->mode == MODE_MUTABLE;
        if (sema_refine_within(&rt, &rf) && (!lent || sema_refine_within(&rf, &rt))) continue;
        type_describe(b->type, fs, sizeof fs); type_describe(a->type, ts, sizeof ts);
        sema_refine_text(&rf, d1, sizeof d1); sema_refine_text(&rt, d2, sizeof d2);
        if (lent && sema_refine_within(&rt, &rf)) {          // `h *func(var K) = set`, with set(var k i32) (vi1)
            snprintf(why, cap, "its `var` parameter %d (`%s`) may be left holding any of %s, and the pointer's `%s` holds only %s: "
                     "a place lent is written as well as read, so the two are refined alike", k, fs, d1, ts, d2);
            return false;
        }
        snprintf(why, cap, "its parameter %d (`%s`) assumes %s, and the pointer's `%s` states only %s, "
                 "so a call through the pointer would not establish it", k, fs, d1, ts, d2);
        return false;
    }
    Type *tr = fnptr_ret(to), *fr = fnptr_ret(from);
    SemaRefine rt, rf;
    if (tr && fr && sema_refine_of(tr, NULL, &rt) && sema_refine_of(fr, from_ret, &rf) &&
        !sema_refine_within(&rf, &rt)) {
        type_describe(tr, ts, sizeof ts); type_describe(fr, fs, sizeof fs);
        sema_refine_text(&rt, d1, sizeof d1); sema_refine_text(&rf, d2, sizeof d2);
        snprintf(why, cap, "the pointer's return (`%s`) promises %s, and the function's (`%s`) "
                 "guarantees only %s", ts, d1, fs, d2);
        return false;
    }
    return true;
}

// ★ A `var` INTEGER PARAMETER IS A REFERENCE, so its refinement is INVARIANT, as an element's
// behind a pointer is (types_equal_refined, I.191). check_conversion reads the argument as a VALUE
// narrowing into the parameter, which is the wrong question for a place: the callee READS it under
// the parameter's refinement and WRITES it under the same, and the caller then reads it under its
// own. Both must be the same set. `var y Small` lent to `var x i32` came back -5; `var y i32 = 50`
// lent to `var x Small` was read as at most 10 and indexed past an array's end (both accepted).
// A call through a pointer owes it too (vi1, hole 69): `f(var z)` through `*func(var Small) i32` lent an
// i32 holding 0 to a function dividing by it. `label` names the parameter in the message.
// ★ ONE TYPE ON BOTH SIDES OF A LEND, WHATEVER KIND OF TYPE (lt2, hole 109). The rule above stood for integers alone. A
// function value converts to a type that asks less of it, which is right for a value and wrong for a place: `f *func(u8) i32`
// was lent to `var f *func(Small) i32`, the callee stored a function that needs <= 3, and the caller called it with 5. So the
// two types are compared as they are: base, refinement, row, mode, result, whether a pointer is written through, at every
// depth. A type neither side can name is not the same. Two differences are allowed, and lent_differs names them.
static bool lent_same(Type *a, Type *b, int depth) {
    while (a && a->kind == TYPE_COMPTIME) a = a->element_type;
    while (b && b->kind == TYPE_COMPTIME) b = b->element_type;
    if (!a || !b || depth > 64) return !a && !b;
    SemaRefine ra, rb; bool ia = sema_refine_of(a, NULL, &ra), ib = sema_refine_of(b, NULL, &rb);
    if (ia != ib || (ia && !sema_refine_same(&ra, &rb))) return false;
    a = resolve_type_alias(a); b = resolve_type_alias(b);
    if (!a || !b) return false;
    if (a->kind == TYPE_UNION) a = union_lower(a);                    // `T | m`, written out or by the name it was given
    if (b->kind == TYPE_UNION) b = union_lower(b);
    if (a == b) return true;
    bool sa = a->kind == TYPE_ARRAY || a->kind == TYPE_SLICE, sb = b->kind == TYPE_ARRAY || b->kind == TYPE_SLICE;
    if (sa && sb) {
        isize la = a->kind == TYPE_SLICE ? -1 : a->array_len, lb = b->kind == TYPE_SLICE ? -1 : b->array_len;
        return la == lb && a->has_sentinel == b->has_sentinel && lent_same(a->element_type, b->element_type, depth + 1);
    }
    if (a->kind != b->kind) return false;
    switch (a->kind) {
        case TYPE_SIMPLE:
            return a->base_type && b->base_type && a->base_type->length == b->base_type->length &&
                   strncmp(a->base_type->name, b->base_type->name, (size_t)a->base_type->length) == 0;
        case TYPE_POINTER:
            return a->pointee_mutable == b->pointee_mutable && a->pointee_volatile == b->pointee_volatile &&
                   lent_same(a->element_type, b->element_type, depth + 1);
        case TYPE_VECTOR: return a->array_len == b->array_len && lent_same(a->element_type, b->element_type, depth + 1);
        case TYPE_FUNC: {
            if (a->func_effects != b->func_effects) return false;
            Type *qa = fnptr_ret(a), *qb = fnptr_ret(b);
            if ((qa && qb && qa->mode != qb->mode) || !lent_same(qa, qb, depth + 1)) return false;
            TypeList *x = a->func_params, *y = b->func_params;
            for (; x && y; x = x->next, y = y->next)
                if (!x->type || !y->type || x->type->mode != y->type->mode || !lent_same(x->type, y->type, depth + 1)) return false;
            return !x && !y;
        }
        default: return false;
    }
}
// Does the place's type differ from the one it is lent as? The two exceptions:
//   1. an array or a text lent as a slice: what is lent is its elements, whose types are the same. The length is owed where it is asked.
//   2. an integer: compared by the caller of this, which also has the clauses written on the parameter or the result itself.
static bool lent_differs(Type *place, Type *as) {
    while (place && place->kind == TYPE_COMPTIME) place = place->element_type;
    while (as && as->kind == TYPE_COMPTIME) as = as->element_type;
    Type *p = place ? resolve_type_alias(place) : NULL, *q = as ? resolve_type_alias(as) : NULL;
    if (!p || !q || is_integer_type(q)) return false;
    bool sp = p->kind == TYPE_ARRAY || p->kind == TYPE_SLICE, sq = q->kind == TYPE_ARRAY || q->kind == TYPE_SLICE;
    if (sp && sq) return !lent_same(p->element_type, q->element_type, 1);
    return !lent_same(p, q, 0);
}
static void lent_refuse(Type *place, Type *as, const char *what, const char *holds, long line, long col) {
    char pb[192], qb[192]; type_describe(place, pb, sizeof pb); type_describe(as, qb, sizeof qb);
    fprintf(stderr, "[E012] Error Ln %li, Col %li: %s has another type than the place: %s holds `%s` and the place holds `%s`. The "
            "place is read and written as both, so what is stored through one would be used as the other; declare it with the "
            "same type.\n", line, col, what, holds, qb, pb);
    diagnostic_show_line(line, col);
    exit(1);
}
static void sema_check_var_refined_arg(Type *ptype, ExprList *constraints, Expr *parg, const char *label) {
    Type *pr = ptype; while (pr && pr->kind == TYPE_COMPTIME) pr = pr->element_type;
    if (pr && parg && pr->mode == MODE_MUTABLE && parg->type && lent_differs(parg->type, pr)) {
        char what[208]; snprintf(what, sizeof what, "`var` parameter %s", label);
        lent_refuse(parg->type, pr, what, "the parameter", (long)parg->line, (long)parg->col);
    }
    if (!(pr && parg && pr->mode == MODE_MUTABLE && is_integer_type(resolve_type_alias(pr)) && parg->type)) return;
    SemaRefine rp, ra;
    bool ip = sema_refine_of(pr, constraints, &rp);
    bool ia = sema_refine_of(parg->type, NULL, &ra);
    if (ip && ia && !sema_refine_same(&rp, &ra)) {
        char pb[96], ab[96];
        sema_refine_text(&rp, pb, sizeof pb); sema_refine_text(&ra, ab, sizeof ab);
        fprintf(stderr,
            "[E012] Error Ln %li, Col %li: argument to `var` parameter %s is refined "
            "differently: the parameter holds %s and the place lent holds %s. The callee "
            "reads and writes the place under its parameter's refinement and the caller "
            "under its own, so they must be the same set; declare the place with the "
            "parameter's type.\n",
            (long)parg->line, (long)parg->col, label, pb, ab);
        diagnostic_show_line(parg->line, parg->col);
        exit(1);
    }
}

// All that `@load(V, buf, i)` and `@store(buf, i, v)` owe of their types (wr1). The bounds, and that a load reads
// elements that were written, are owed in the IR.
static void sema_check_wide_access(Expr *e, int bk) {
    // The DECLARED type: sema_unwrap_type strips a pointer, so a raw `*u8` — the one
    // buffer the spec allows inside `unsafe` — read as a `u8` and was refused (506f825).
    Type *bt = e->as.builtin_expr.arg->type;
    while (bt && bt->kind == TYPE_COMPTIME) bt = bt->element_type;
    if (bt && bt->kind == TYPE_POINTER && bt->pointee_volatile) {
        fprintf(stderr, "[E012] Error Ln %li, Col %li: @%s through a `*volatile` pointer: a vector "
                "load or store is not one access a device sees. Read or write one element at a "
                "time.\n", (long)e->line, (long)e->col, bk == BUILTIN_LOAD ? "load" : "store");
        diagnostic_show_line(e->line, e->col);
        exit(1);
    }
    // ★ A LANE KEEPS NO REFINEMENT (wr1, hole 70). Every reader of a `K` element assumes K's range, and a store of
    // one owes it (E086); a wide store owed its bounds only, and `@store(a, 0, @splat(Vec(4, i32), 100000))` into
    // a `K[4]` left an index that was proved in range and was not. A vector's lanes wrap, and nothing is known
    // of them, so there is no proof to ask for: such elements are written one at a time. In `unsafe` too, as for one.
    if (bk == BUILTIN_STORE && bt && (bt->kind == TYPE_ARRAY || bt->kind == TYPE_SLICE || bt->kind == TYPE_POINTER)) {
        Type *el = bt->element_type; while (el && el->kind == TYPE_COMPTIME) el = el->element_type;
        Type *base = el ? resolve_type_alias(el) : NULL;
        SemaRefine re, rb;
        if (el && base && is_integer_type(base) && sema_refine_of(el, NULL, &re) && sema_refine_of(base, NULL, &rb) &&
            !sema_refine_within(&rb, &re)) {
            char eb[96], rt[96]; type_describe(el, eb, sizeof eb); sema_refine_text(&re, rt, sizeof rt);
            fprintf(stderr, "[E012] Error Ln %li, Col %li: @store into elements of type '%s': each holds only %s, and nothing "
                    "is known of a vector's lanes. Store the elements one at a time, or into a buffer of '%.*s'.\n",
                    (long)e->line, (long)e->col, eb, rt, (int)base->base_type->length, base->base_type->name);
            diagnostic_show_line(e->line, e->col);
            exit(1);
        }
    }
    if (bk == BUILTIN_STORE && bt && bt->kind == TYPE_POINTER && !bt->pointee_mutable) {
        fprintf(stderr, "[E009] Error Ln %li, Col %li: @store: cannot write through a read-only "
                "pointer `*T`. Declare it `*var T` to write through it.\n", (long)e->line, (long)e->col);
        diagnostic_show_line(e->line, e->col);
        exit(1);
    }
    // @store writes elements of `b`, so `b` must be writable as `b[i] = v` requires: a
    // shared parameter's or an immutable binding's elements are not (E009).
    if (bk == BUILTIN_STORE && sema_walk_phase && bt && (bt->kind == TYPE_ARRAY || bt->kind == TYPE_SLICE)) {
        Expr at = *e->as.builtin_expr.arg;
        at.kind = EXPR_INDEX; at.as.index_expr.target = e->as.builtin_expr.arg;
        at.as.index_expr.index = e->as.builtin_expr.arg2; at.type = bt->element_type;
        sema_check_place_writable(&at, e->line, e->col, "@store into the elements of");
    }
    if (bt && bt->kind != TYPE_ARRAY && bt->kind != TYPE_SLICE && bt->kind != TYPE_POINTER) {
        fprintf(stderr, "[E100] Error Ln %li, Col %li: @%s: the buffer must be an array, a "
                "slice or a raw pointer. A struct's bytes are not an array: its storage order "
                "is the compiler's (spec 7, struct types).\n", (long)e->line, (long)e->col,
                bk == BUILTIN_LOAD ? "load" : "store");
        diagnostic_show_line(e->line, e->col);
        exit(1);
    }
    // ★ ONE LANE IS ONE ELEMENT. The spec reads lane k as element i + k of the buffer
    // (07, vector types), and the bounds obligation counts lanes in elements; the C copies
    // the vector's bytes. With a lane wider than the element they disagree: `@store(buf, 12,
    // @splat(u32x4, 7))` into a `u8[16]` proved 12 + 4 <= 16 and wrote 16 bytes from byte
    // 12, a stack overflow in safe code, and a load read past the array the same way
    // (hole 29). So the lane type is the element type.
    {
        Type *vt = bk == BUILTIN_LOAD ? e->as.builtin_expr.vec_type
                 : (e->as.builtin_expr.arg3 ? e->as.builtin_expr.arg3->type : NULL);
        while (vt && vt->kind == TYPE_COMPTIME) vt = vt->element_type;
        vt = resolve_type_alias(vt);
        Type *lane = vt && vt->kind == TYPE_VECTOR ? vt->element_type : NULL;
        Type *el = bt ? bt->element_type : NULL;
        while (el && el->kind == TYPE_COMPTIME) el = el->element_type;
        el = resolve_type_alias(el);
        lane = resolve_type_alias(lane);
        if (lane && el && !core_identical_depth(lane, el, 0)) {
            char lb[96], eb[96];
            type_describe(lane, lb, sizeof lb);
            type_describe(el, eb, sizeof eb);
            const char *what = bt->kind == TYPE_ARRAY ? "an array" : bt->kind == TYPE_SLICE ? "a slice"
                             : "memory through a pointer";
            fprintf(stderr, "[E012] Error Ln %li, Col %li: a vector of %s lanes cannot be %s %s of %s: "
                    "lanes and elements must have the same type\n", (long)e->line, (long)e->col, lb,
                    bk == BUILTIN_LOAD ? "loaded from" : "stored into", what, eb);
            diagnostic_show_line(e->line, e->col);
            exit(1);
        }
    }
}

// ★ A PRECONDITION A POINTER TYPE CANNOT STATE (I.187). A parameter refined where it is declared
// (`b i32 > 0`, `i usize < a.len`) or a slice whose length is (`a u8[>= 4]`) is ASSUMED at the
// callee's entry, and only a DIRECT call asserts it (ir_lower_call_requires,
// ir_lower_call_slice_len_requires). A pointer type has no syntax for either (`*func(i32 > 0)` is
// E100), so a call through one checks nothing: `safe_div` through `*func(i32, i32) i32` divided
// by zero, and `last(a u8[>= 4])` read past a 2-element slice. Such a function never becomes a
// value; a function with an unrefined parameter that checks and then calls it can. Called where
// a function's NAME becomes a value (resolve.h), the one point every route passes: a `var`
// initialiser written or inferred, an argument, a module constant, an array, a field, a later
// assignment.
static void fnptr_clause_text(Expr *rhs, int op, char *buf, size_t cap) {
    const char *os = op == TOKEN_ANGLE_BRACKET_LEFT ? "<" : op == TOKEN_ANGLE_BRACKET_LEFT_EQUAL ? "<="
                   : op == TOKEN_ANGLE_BRACKET_RIGHT ? ">" : op == TOKEN_ANGLE_BRACKET_RIGHT_EQUAL ? ">="
                   : op == TOKEN_EQUAL_EQUAL ? "==" : op == TOKEN_BANG_EQUAL ? "!=" : "?";
    if (rhs && rhs->kind == EXPR_LITERAL)
        snprintf(buf, cap, "%s %lld", os, (long long)rhs->as.literal_expr.value);
    else if (rhs && rhs->kind == EXPR_IDENTIFIER && rhs->as.identifier_expr.id)
        snprintf(buf, cap, "%s %.*s", os, (int)rhs->as.identifier_expr.id->length, rhs->as.identifier_expr.id->name);
    else snprintf(buf, cap, "%s ...", os);
}
static void fnptr_refuse_unstatable(Decl *d, Expr *at) {
    if (!d || !at || (d->kind != DECL_FUNCTION && d->kind != DECL_EXTERN_FUNCTION)) return;
    if (d->as.function_decl.pre_contracts) {         // spec 12: a `requires` is a precondition too
        Id *fn = d->as.function_decl.name;
        fprintf(stderr, "[E122] Error Ln %li, Col %li: function '%.*s' cannot become a `*func` value: its "
                "`requires` is a precondition a function pointer cannot state, and a call through the "
                "pointer would not check it. A function without one can check the values and then call '%.*s'.\n",
                (long)at->line, (long)at->col, (int)fn->length, fn->name, (int)fn->length, fn->name);
        diagnostic_show_line(at->line, at->col); exit(1);
    }
    // A `var` result is an ADDRESS, and a call through a pointer returns a value (fv2): lowered as an
    // i32, the low half of the address was then dereferenced, in safe code.
    if (d->as.function_decl.return_type && d->as.function_decl.return_type->mode == MODE_MUTABLE) {
        Id *fn = d->as.function_decl.name;
        char tb[96]; type_describe(d->as.function_decl.return_type, tb, sizeof tb);
        fprintf(stderr, "[E122] Error Ln %li, Col %li: function '%.*s' cannot become a `*func` value: it returns a "
                "borrow (`var %s`), an address, and a call through a function pointer returns a value. A function "
                "that calls '%.*s' directly can become one.\n",
                (long)at->line, (long)at->col, (int)fn->length, fn->name, tb, (int)fn->length, fn->name);
        diagnostic_show_line(at->line, at->col); exit(1);
    }
    // ★ C TAKES A TEXT AS ITS ADDRESS, A LAIN FUNCTION AS ITS LENGTH AND ADDRESS (hole 90). A call by name knows which it
    // calls; through a value it cannot (one `*func(u8[:0]) usize` holds strlen and a Lain function), so it passed the
    // length where `puts` read an address: a crash in safe code. A Lain function between the two has one way.
    for (DeclList *p = d->kind == DECL_EXTERN_FUNCTION ? d->as.function_decl.params : NULL; p; p = p->next) {
        Type *pt = p->decl && p->decl->kind == DECL_VARIABLE ? p->decl->as.variable_decl.type : NULL;
        if (!sema_holds_slice(pt)) continue;
        Id *pn = p->decl->as.variable_decl.name, *fn = d->as.function_decl.name;
        char tb[96]; type_describe(pt, tb, sizeof tb);
        fprintf(stderr, "[E122] Error Ln %li, Col %li: the C function '%.*s' cannot become a `*func` value: C takes its parameter "
                "`%.*s %s` as an address alone, and a call through a value passes the length too. A Lain function that calls "
                "'%.*s' can become one.\n", (long)at->line, (long)at->col, (int)fn->length, fn->name,
                pn ? (int)pn->length : 1, pn ? pn->name : "?", tb, (int)fn->length, fn->name);
        diagnostic_show_line(at->line, at->col); exit(1);
    }
    for (DeclList *p = d->as.function_decl.params; p; p = p->next) {
        if (!p->decl || p->decl->kind != DECL_VARIABLE) continue;
        Type *pt = p->decl->as.variable_decl.type;
        ExprList *cs = p->decl->as.variable_decl.constraints;
        bool slice_len = pt && pt->kind == TYPE_ARRAY && pt->array_len < 0 && pt->size_expr;
        if (!cs && !slice_len) continue;
        // an identifier is at most 224 bytes (the lexer's limit) and a type's text 96, so these
        // hold any parameter whole: a diagnostic is never cut
        char tb[96], cl[1024] = "", one[256];
        Id *pn = p->decl->as.variable_decl.name, *fn = d->as.function_decl.name;
        if (slice_len) {
            Type *et = pt->element_type; type_describe(et, tb, sizeof tb);
            fnptr_clause_text(pt->size_expr, pt->size_relop, one, sizeof one);
            snprintf(cl, sizeof cl, "%.*s %s[%s]", (int)pn->length, pn->name, tb, one);
        } else {
            type_describe(pt, tb, sizeof tb);
            int o = snprintf(cl, sizeof cl, "%.*s %s", (int)pn->length, pn->name, tb);
            for (ExprList *c = cs; c && o > 0 && (size_t)o < sizeof cl; c = c->next) {
                if (!c->expr || c->expr->kind != EXPR_BINARY) continue;
                fnptr_clause_text(c->expr->as.binary_expr.right, c->expr->as.binary_expr.op, one, sizeof one);
                o += snprintf(cl + o, sizeof cl - (size_t)o, "%s%s", c == cs ? " " : " and ", one);
            }
        }
        fprintf(stderr, "[E122] Error Ln %li, Col %li: function '%.*s' cannot become a `*func` value: "
                "its parameter `%s` is a precondition a function pointer cannot state, and a call "
                "through the pointer would not check it. A function whose parameter is unrefined can "
                "check the value and then call '%.*s'.\n",
                (long)at->line, (long)at->col, (int)fn->length, fn->name, cl, (int)fn->length, fn->name);
        diagnostic_show_line(at->line, at->col); exit(1);
    }
}

// ★ A PARAMETER'S MODE IS PART OF THE ARROW (fm1). A `var` parameter, and a borrowed struct,
// cross as an ADDRESS, a `mov` one hands over ownership, and a call through a pointer passes each
// argument as the POINTER's type says. The modes were not compared, so `*func(i32)` held
// `func bump(var a i32)` and its call passed 1 where bump wrote through an address, and
// `*func(var i32)` held `func pick(a i32)` and passed an address where pick read an integer.
// The same mode on each parameter and on the return, or the types differ. Which one differs:
// a parameter's number from 1, -1 for the return, 0 for none.
static int fnptr_mode_mismatch(Type *to, Type *from) {
    TypeList *a = to->func_params, *b = from->func_params;
    for (int k = 1; a && b; a = a->next, b = b->next, k++)
        if (a->type && b->type && a->type->mode != b->type->mode) return k;
    Type *tr = fnptr_ret(to), *fr = fnptr_ret(from);
    if (tr && fr && tr->mode != fr->mode) return -1;
    return 0;
}
static const char *fnptr_mode_word(Type *t) {
    OwnershipMode m = t ? t->mode : MODE_SHARED;
    return m == MODE_MUTABLE ? "`var`" : m == MODE_OWNED ? "`mov`" : "plain (neither `var` nor `mov`)";
}
static bool fnptr_types_assignable(Type *to, Type *from) {
    if (!to || !from || to->kind != TYPE_FUNC || from->kind != TYPE_FUNC) return false;
    if (fnptr_mode_mismatch(to, from)) return false;
    if (from->func_effects & ~to->func_effects) return false;
    Type *tr = fnptr_ret(to), *fr = fnptr_ret(from);
    if ((tr == NULL) != (fr == NULL)) return false;
    if (tr && !types_equal_exact(tr, fr)) return false;
    if (tr && (tr->mode == MODE_MUTABLE) != (fr->mode == MODE_MUTABLE)) return false;   // a reference is no value (fv2)
    TypeList *a = to->func_params, *b = from->func_params;
    while (a && b) {
        if (!a->type || !b->type || !types_equal_exact(a->type, b->type)) return false;
        a = a->next; b = b->next;
    }
    return a == NULL && b == NULL;   // same arity
}

// Boundary check for initialising/assigning a function-pointer target.
static void fnptr_assign_check(Type *target, Expr *rhs, isize line, isize col) {
    if (!target || target->kind != TYPE_FUNC || !rhs) return;
    Type *from = (rhs->type && rhs->type->kind == TYPE_FUNC)
                 ? rhs->type                       // another fn-ptr value
                 : fnptr_type_of_decl(rhs->decl);  // a bare function name
    if (!from) {
        fprintf(stderr, "[E122] Error Ln %li, Col %li: a function-pointer must be initialised with "
                "a matching function or function-pointer.\n", (long)line, (long)col);
        diagnostic_show_line(line, col); exit(1);
    }
    { int k = fnptr_mode_mismatch(target, from);
      if (k) {
        Type *ft = NULL, *tt = NULL;
        if (k < 0) { ft = fnptr_ret(from); tt = fnptr_ret(target); }
        else { TypeList *a = target->func_params, *b = from->func_params;
               for (int j = 1; j < k && a && b; j++) { a = a->next; b = b->next; }
               tt = a ? a->type : NULL; ft = b ? b->type : NULL; }
        char what[32]; if (k < 0) snprintf(what, sizeof what, "return"); else snprintf(what, sizeof what, "parameter %d", k);
        fprintf(stderr, "[E122] Error Ln %li, Col %li: function does not match the function-pointer type: "
                "its %s is %s and the pointer type's is %s. A `var` parameter is passed by address and "
                "written through, a `mov` one is handed over, and a call through the pointer passes "
                "each argument as the pointer type says.\n",
                (long)line, (long)col, what, fnptr_mode_word(ft), fnptr_mode_word(tt));
        diagnostic_show_line(line, col); exit(1);
      } }
    if (!fnptr_types_assignable(target, from)) {
        fprintf(stderr, "[E122] Error Ln %li, Col %li: function does not match the function-pointer "
                "type — arity, parameter/return types, or the effect row differ (the function may "
                "do more than the arrow admits).\n",
                (long)line, (long)col);
        diagnostic_show_line(line, col); exit(1);
    }
    // a function NAMED here guarantees its literal return constraints too (I.187); its name
    // already has its `*func` type (resolve.h, I.137), so the expression's kind decides
    bool named = rhs->kind == EXPR_IDENTIFIER && rhs->decl &&
                 (rhs->decl->kind == DECL_FUNCTION || rhs->decl->kind == DECL_EXTERN_FUNCTION);
    char why[1024];
    if (!fnptr_refines_ok(target, from, named ? rhs->decl->as.function_decl.return_constraints : NULL,
                          why, sizeof why)) {
        fprintf(stderr, "[E122] Error Ln %li, Col %li: function does not match the function-pointer "
                "type's refinements: %s.\n", (long)line, (long)col, why);
        diagnostic_show_line(line, col); exit(1);
    }
}

// ── Call-site aliasing check (soundness of emitted `restrict`) ───────────────
// A reference parameter (array/slice/pointer) is lowered to C with `restrict`,
// which promises it does not alias. That promise is UNSOUND unless enforced at the
// call site: if the same array is passed to two parameters and at least one MUTATES
// it, a store through one restrict pointer aliases the other → undefined behaviour
// (and, under -O3, a real miscompile). This reinstates the exclusive-borrow the
// codegen assumes: reject such calls. (Two read-only references may alias — no
// write, no hazard — e.g. `dot(a, a)`.)
static bool sema_expr_rooted_at(Expr *e, Id *pn) {
    while (e) {
        if (e->kind == EXPR_IDENTIFIER)
            return e->as.identifier_expr.id && e->as.identifier_expr.id->length == pn->length &&
                   memcmp(e->as.identifier_expr.id->name, pn->name, (size_t)pn->length) == 0;
        else if (e->kind == EXPR_INDEX)  e = e->as.index_expr.target;
        else if (e->kind == EXPR_MEMBER) e = e->as.member_expr.target;
        else if (e->kind == EXPR_DEREF)  e = e->as.deref_expr.expr;
        else return false;
    }
    return false;
}

static bool sema_body_writes_id(StmtList *body, Id *pn) {
    for (StmtList *b = body; b; b = b->next) {
        Stmt *s = b->stmt; if (!s) continue;
        switch (s->kind) {
            case STMT_ASSIGN: if (sema_expr_rooted_at(s->as.assign_stmt.target, pn)) return true; break;
            case STMT_IF:
                if (sema_body_writes_id(s->as.if_stmt.then_body, pn) ||
                    sema_body_writes_id(s->as.if_stmt.else_branch, pn)) return true;
                break;
            case STMT_WHILE:  if (sema_body_writes_id(s->as.while_stmt.body, pn)) return true; break;
            case STMT_FOR:    if (sema_body_writes_id(s->as.for_stmt.body, pn)) return true; break;
            default: break;
        }
    }
    return false;
}

// ★ `check_call_aliasing` IS DELETED WHOLE. Every path through it now ends in `continue` — the
// sovereign borrow pass owns co-argument aliasing, correctly as of 2026-09-26. What is worth keeping
// from it is written down where the replacement lives: the SPAN test it did with
// `sema_arg_const_span` (disjoint iff `ihi <= jlo || jhi <= ilo`) is the reasoning the IR version had
// lost, and recovering it is what fixed the overlapping-sub-slice miscompile. A check that moves does
// not inherit the reasoning that was never written down as its own rule.


// Fail-closed check for a value-fallback `else` arm: it must convert to the
// result type (the payload T, or a checked op's value type). A `panic` arm
// aborts and an `else return` arm targets the enclosing return type, so both are
// exempt — they're validated elsewhere.
static void sema_join(Type **joined, ExprList **lits, Expr *x, const char *ctx, const char *label);   // below
static void check_else_arm(Expr *e, Type *result_ty) {
    if (!sema_walk_phase) return;
    if (sema_never_yields(e->as.else_expr.arm) || e->as.else_expr.arm_is_return) return;
    Expr *arm = e->as.else_expr.arm;
    if (!arm || !arm->type || !result_ty) return;
    sema_join(&result_ty, NULL, arm, "else fallback value", "else");
}

// ── Recursion-measure INFERENCE ─────────────────────────────────────────────
// Collect every self-call (a call whose callee resolves to `fn`) reachable in the
// body, so the inference can require a candidate parameter to descend in ALL of
// them. Completeness is not a soundness requirement — check_recursion_measure still
// verifies each self-call at walk time — but a thorough scan avoids proposing a
// parameter that some unscanned call would violate.
#define MAX_SELF_CALLS 64
static void collect_self_calls_e(Expr *e, Decl *fn, Expr **out, int *n);
static void collect_self_calls_s(Stmt *s, Decl *fn, Expr **out, int *n);
static void collect_self_calls_list(StmtList *b, Decl *fn, Expr **out, int *n) {
    for (; b; b = b->next) collect_self_calls_s(b->stmt, fn, out, n);
}
static void collect_self_calls_e(Expr *e, Decl *fn, Expr **out, int *n) {
    if (!e || *n >= MAX_SELF_CALLS) return;
    switch (e->kind) {
    case EXPR_CALL:
        if (e->as.call_expr.callee && e->as.call_expr.callee->decl == fn && *n < MAX_SELF_CALLS)
            out[(*n)++] = e;
        for (ExprList *a = e->as.call_expr.args; a; a = a->next)
            collect_self_calls_e(a->expr, fn, out, n);
        break;
    case EXPR_BINARY:
        collect_self_calls_e(e->as.binary_expr.left, fn, out, n);
        collect_self_calls_e(e->as.binary_expr.right, fn, out, n); break;
    case EXPR_UNARY:  collect_self_calls_e(e->as.unary_expr.right, fn, out, n); break;
    case EXPR_INDEX:
        collect_self_calls_e(e->as.index_expr.target, fn, out, n);
        collect_self_calls_e(e->as.index_expr.index, fn, out, n); break;
    case EXPR_MEMBER: collect_self_calls_e(e->as.member_expr.target, fn, out, n); break;
    case EXPR_CAST:   collect_self_calls_e(e->as.cast_expr.expr, fn, out, n); break;
    case EXPR_ADDR:   collect_self_calls_e(e->as.addr_expr.expr, fn, out, n); break;
    case EXPR_MATCH:
        collect_self_calls_e(e->as.match_expr.value, fn, out, n);
        for (ExprMatchCase *c = e->as.match_expr.cases; c; c = c->next)
            collect_self_calls_e(c->body, fn, out, n);
        break;
    case EXPR_ARRAY_LITERAL:
        for (ExprList *el = e->as.array_literal_expr.elements; el; el = el->next)
            collect_self_calls_e(el->expr, fn, out, n);
        break;
    default: break;
    }
}
static void collect_self_calls_s(Stmt *s, Decl *fn, Expr **out, int *n) {
    if (!s || *n >= MAX_SELF_CALLS) return;
    switch (s->kind) {
    case STMT_RETURN: collect_self_calls_e(s->as.return_stmt.value, fn, out, n); break;
    case STMT_VAR:    collect_self_calls_e(s->as.var_stmt.expr, fn, out, n); break;
    case STMT_ASSIGN: collect_self_calls_e(s->as.assign_stmt.target, fn, out, n);
                      collect_self_calls_e(s->as.assign_stmt.expr, fn, out, n); break;
    case STMT_EXPR:   collect_self_calls_e(s->as.expr_stmt.expr, fn, out, n); break;
    case STMT_IF:     collect_self_calls_e(s->as.if_stmt.cond, fn, out, n);
                      collect_self_calls_list(s->as.if_stmt.then_body, fn, out, n);
                      collect_self_calls_list(s->as.if_stmt.else_branch, fn, out, n); break;
    case STMT_WHILE:  collect_self_calls_e(s->as.while_stmt.cond, fn, out, n);
                      collect_self_calls_list(s->as.while_stmt.body, fn, out, n); break;
    case STMT_FOR:    collect_self_calls_list(s->as.for_stmt.body, fn, out, n); break;
    case STMT_MATCH:
        collect_self_calls_e(s->as.match_stmt.value, fn, out, n);
        for (StmtMatchCase *c = s->as.match_stmt.cases; c; c = c->next)
            collect_self_calls_list(c->body, fn, out, n);
        break;
    case STMT_UNSAFE: collect_self_calls_list(s->as.unsafe_stmt.body, fn, out, n); break;
    default: break;
    }
}

// Propose a single-parameter termination measure for a recursive `func` that has no
// explicit `decreasing` clause: an integer parameter `p` is a candidate iff EVERY
// self-call passes a SYNTACTICALLY strictly-smaller argument in p's position
// (`p - K` with K>=1, or `p / D` with D>=2). Returns a synthesized identifier Expr
// naming that parameter, or NULL. This only PROPOSES the measure the user could have
// written — check_recursion_measure still fully verifies strict descent AND
// well-foundedness (>= 0, i.e. a real base case) at each self-call, so inference
// never relaxes the totality proof; it only removes the ceremony for the common case.
static Expr *infer_recursion_measure(Decl *fn) {
    Expr *calls[MAX_SELF_CALLS]; int ncalls = 0;
    collect_self_calls_list(fn->as.function_decl.body, fn, calls, &ncalls);
    if (ncalls == 0) return NULL;
    int idx = 0;
    for (DeclList *p = fn->as.function_decl.params; p; p = p->next, idx++) {
        Decl *pd = p->decl;
        if (!pd || pd->kind != DECL_VARIABLE || !pd->as.variable_decl.name) continue;
        if (!pd->as.variable_decl.type || !is_integer_type(pd->as.variable_decl.type)) continue;
        bool all_descend = true;
        for (int c = 0; c < ncalls && all_descend; c++) {
            Expr *arg = NULL; int i = 0;
            for (ExprList *a = calls[c]->as.call_expr.args; a; a = a->next, i++)
                if (i == idx) { arg = a->expr; break; }
            bool ok = false;
            if (arg && arg->kind == EXPR_BINARY && arg->as.binary_expr.left &&
                arg->as.binary_expr.left->kind == EXPR_IDENTIFIER &&
                arg->as.binary_expr.left->decl == pd) {
                TokenKind op = arg->as.binary_expr.op;
                Expr *r = arg->as.binary_expr.right;
                if (r && r->kind == EXPR_LITERAL) {
                    if (op == TOKEN_MINUS && r->as.literal_expr.value >= 1) ok = true;
                    else if (op == TOKEN_SLASH && r->as.literal_expr.value >= 2) ok = true;
                }
            }
            if (!ok) all_descend = false;
        }
        if (all_descend) {
            Expr *m = arena_push_aligned(sema_arena, Expr);
            memset(m, 0, sizeof(Expr));
            m->kind = EXPR_IDENTIFIER;
            m->as.identifier_expr.id = pd->as.variable_decl.name;
            m->line = fn->line; m->col = fn->col;
            return m;
        }
    }
    return NULL;
}

// Is `id` a parameter of fn?
static bool sema_measure_param(Decl *fn, Id *id) {
    for (DeclList *p = fn->as.function_decl.params; p; p = p->next)
        if (p->decl && p->decl->kind == DECL_VARIABLE && p->decl->as.variable_decl.name &&
            p->decl->as.variable_decl.name->length == id->length &&
            memcmp(p->decl->as.variable_decl.name->name, id->name, (size_t)id->length) == 0) return true;
    return false;
}

// `func f(...) decreasing m` permits recursion iff every self-call strictly
// decreases the well-founded measure m. For a single-parameter measure, prove at
// the call site (a) the matching argument < m (strict descent) and (b) m >= 0
// (well-founded, so descent bottoms out) via VRA. A non-decreasing or
// unbounded-below call is rejected, keeping `func` total. Runs after the call's
// args are inferred so their ranges (from enclosing guards) are available.
static void check_recursion_measure(Decl *fn, Expr *call) {
    if (!sema_walk_phase || !sema_ranges) return;
    Expr *m = fn->as.function_decl.decreasing_measure;
    if (!m) return;
    if (m->kind != EXPR_IDENTIFIER) {
        // ★ A DIFFERENCE `hi - lo` IS THE JUDGE'S TOO. It was decided here, by linearizing the
        // call's new difference after substituting `var` locals, with this pass's own ranges for
        // the bound: `mid = lo + (hi - lo) / 2` (an immutable binding, not a `var`) was never
        // substituted, and `lo != hi` with `hi >= lo` gives `hi - lo >= 1` only relationally, so
        // a correct measure was refused (E082) where the same function with no measure, ranked
        // by the engine, compiled. The written measure is lowered as IrFunc.measure_val (I.206)
        // and the judge owes its descent, bound and definedness at every recursive call, the
        // way it owes `decreasing n`'s (rec.fall, rec.bound, rec.def). Only the shape stays here.
        Expr *ml = m->kind == EXPR_BINARY ? m->as.binary_expr.left : NULL, *mr = m->kind == EXPR_BINARY ? m->as.binary_expr.right : NULL;
        if (ml && mr && m->as.binary_expr.op == TOKEN_MINUS && ml->kind == EXPR_IDENTIFIER && mr->kind == EXPR_IDENTIFIER &&
            sema_measure_param(fn, ml->as.identifier_expr.id) && sema_measure_param(fn, mr->as.identifier_expr.id))
            return;
        fprintf(stderr, "[E091] Error Ln %li, Col %li: a `decreasing` measure on a recursive "
                "`func` must be a single parameter (e.g. `decreasing n`) or a difference of two "
                "parameters (e.g. `decreasing hi - lo`).\n",
                (long)call->line, (long)call->col);
        diagnostic_show_line(call->line, call->col); exit(1);
    }
    Id *mvar = m->as.identifier_expr.id;
    int idx = 0, found = -1;
    for (DeclList *p = fn->as.function_decl.params; p; p = p->next, idx++) {
        if (p->decl && p->decl->kind == DECL_VARIABLE && p->decl->as.variable_decl.name &&
            p->decl->as.variable_decl.name->length == mvar->length &&
            memcmp(p->decl->as.variable_decl.name->name, mvar->name, (size_t)mvar->length) == 0) {
            found = idx; break;
        }
    }
    if (found < 0) {
        fprintf(stderr, "[E091] Error Ln %li, Col %li: `decreasing` measure '%.*s' must be a "
                "parameter of the function.\n", (long)call->line, (long)call->col,
                (int)mvar->length, mvar->name);
        diagnostic_show_line(call->line, call->col); exit(1);
    }
    // The measure's DESCENT and BOUND are not checked here. This used to compute both from the
    // front end's ranges and return without reporting them, the legacy E082 having been deleted on
    // the understanding that the engine read the measure; it never did (I.206: `decreasing k` with
    // k unchanged was accepted). The written measure is lowered as IrFunc.measure_val, a ghost over
    // the parameters, for the judge to owe at every call into the recursion component (E082 under
    // --judge=authority, once the generator reads it; until then the judge ranks a recursion by the
    // finder's measure). The default mode's VRA ranks it by a parameter it finds and never reads the
    // written one. Only the SHAPE (E091) is front-end policy.
}

// A field of a [packed] struct is BITS inside one integer: it has no address, so a `var` reference
// (`f(var r.pin1)`, `var x = var r.pin1`) or an `&r.pin1` has nothing to point at — in `unsafe`
// too, because this is representation, not a safety policy (the C would be `&` of a bitfield).
static void sema_check_packed_field_addr(Expr *m, isize line, isize col, const char *what) {
    if (!m || m->kind != EXPR_MEMBER || !m->as.member_expr.target || !m->as.member_expr.member) return;
    Type *ot = m->as.member_expr.target->type;
    while (ot && ot->kind == TYPE_COMPTIME) ot = ot->element_type;
    if (!ot || ot->kind != TYPE_SIMPLE || !ot->base_type) return;
    char sn[256]; int snl = (int)ot->base_type->length;
    if (snl >= (int)sizeof(sn)) return;
    memcpy(sn, ot->base_type->name, snl); sn[snl] = '\0';
    Symbol *ss = sema_lookup(sn);
    if (!ss || !ss->decl || ss->decl->kind != DECL_STRUCT || !ss->decl->as.struct_decl.is_packed) return;
    Id *fld = m->as.member_expr.member;
    fprintf(stderr, "[E121] Error Ln %li, Col %li: %s to `%.*s`, a field of [packed] struct `%s` — it is bits "
            "inside one integer and has no address. Read it, assign it, or pass the whole struct.\n",
            (long)line, (long)col, what, (int)fld->length, fld->name, sn);
    diagnostic_show_line(line, col);
    exit(1);
}

// A `var` reference to a field that takes part in an `in` invariant is refused. The invariant is
// kept by checking every WRITE to the field or its container at the write (E121 in the IR), and a
// write through a reference is not a write to the field as far as that check can see: the callee,
// or the binding, stores to a bare `var usize`. `bump(var c.pos)` with `x = 4` in `bump` read four
// bytes past a four-byte slice under ASan, and was accepted. Passing the whole struct (`var c`)
// keeps every write where the check sees it.
static void sema_check_mut_invariant_field(Expr *e) {
    Expr *m = e ? e->as.mut_expr.expr : NULL;
    if (!m || m->kind != EXPR_MEMBER || !m->as.member_expr.target || !m->as.member_expr.member) return;
    Type *ot = m->as.member_expr.target->type;
    if (!ot || ot->kind != TYPE_SIMPLE || !ot->base_type) return;
    char sn[256]; int snl = (int)ot->base_type->length;
    if (snl >= (int)sizeof(sn)) return;
    memcpy(sn, ot->base_type->name, snl); sn[snl] = '\0';
    Symbol *ss = sema_lookup(sn);
    if (!ss || !ss->decl || ss->decl->kind != DECL_STRUCT) return;
    Id *fld = m->as.member_expr.member;
    // A RELATIONAL field invariant (`pos usize <= src.len`, `len usize <= cap`) is kept the same
    // way, so a reference to either of its fields escapes it the same way.
    for (DeclList *sf = ss->decl->as.struct_decl.fields; sf; sf = sf->next) {
        if (!sf->decl || sf->decl->kind != DECL_VARIABLE) continue;
        Id *fn = sf->decl->as.variable_decl.name;
        if (!fn) continue;
        for (ExprList *cn = sf->decl->as.variable_decl.constraints; cn; cn = cn->next) {
            Expr *con = cn->expr;
            if (!con || con->kind != EXPR_BINARY) continue;
            Expr *rhs = con->as.binary_expr.right;
            if (rhs && rhs->kind == EXPR_MEMBER) rhs = rhs->as.member_expr.target;
            if (!rhs || rhs->kind != EXPR_IDENTIFIER || !rhs->as.identifier_expr.id) continue;
            Id *gn = rhs->as.identifier_expr.id;
            bool is_f = fn->length == fld->length && strncmp(fn->name, fld->name, fn->length) == 0;
            bool is_g = gn->length == fld->length && strncmp(gn->name, fld->name, gn->length) == 0;
            if (!is_f && !is_g) continue;
            fprintf(stderr, "[E121] Error Ln %li, Col %li: a `var` reference to `%.*s` can break the struct's "
                    "invariant on `%.*s` (it relates `%.*s` to `%.*s`) — a write through the reference is "
                    "not checked against it. Pass the whole struct as `var` instead; its field writes "
                    "are checked.\n", (long)e->line, (long)e->col, (int)fld->length, fld->name,
                    (int)fn->length, fn->name, (int)fn->length, fn->name, (int)gn->length, gn->name);
            diagnostic_show_line(e->line, e->col);
            exit(1);
        }
    }
}


// A CLOSED constant: built only from number and character literals with unary and binary arithmetic,
// so its value is fixed when the program is compiled (`-3`, `0 - 3`, `'a' + 1`). Names are not
// followed: a membership list is a set written out (I.79).
static bool tc_closed_const(Expr *e, int depth) {
    if (!e || depth > 16) return false;
    switch (e->kind) {
    case EXPR_LITERAL: case EXPR_CHAR: return true;
    case EXPR_UNARY:
        return (e->as.unary_expr.op == TOKEN_MINUS || e->as.unary_expr.op == TOKEN_TILDE) &&
               tc_closed_const(e->as.unary_expr.right, depth + 1);
    case EXPR_BINARY: {
        TokenKind op = e->as.binary_expr.op;
        bool arith = op == TOKEN_PLUS || op == TOKEN_MINUS || op == TOKEN_ASTERISK || op == TOKEN_SLASH ||
                     op == TOKEN_PERCENT || op == TOKEN_AMPERSAND || op == TOKEN_PIPE || op == TOKEN_CARET;
        return arith && tc_closed_const(e->as.binary_expr.left, depth + 1) &&
               tc_closed_const(e->as.binary_expr.right, depth + 1);
    }
    default: return false;
    }
}

// `a.b.c` into buf when e is a name or a member chain (for a message that quotes the program);
// buf is left as it was otherwise.
static void tc_dotted_path(Expr *e, char *buf, size_t cap) {
    char tmp[96]; size_t n = 0;
    Expr *parts[8]; int np = 0;
    while (e && e->kind == EXPR_MEMBER && np < 7) { parts[np++] = e; e = e->as.member_expr.target; }
    if (!e || e->kind != EXPR_IDENTIFIER) return;
    Id *root = e->as.identifier_expr.id;
    if ((size_t)root->length >= sizeof tmp) return;
    memcpy(tmp, root->name, (size_t)root->length); n = (size_t)root->length;
    for (int k = np - 1; k >= 0; k--) {
        Id *m = parts[k]->as.member_expr.member;
        if (n + 1 + (size_t)m->length >= sizeof tmp) return;
        tmp[n++] = '.'; memcpy(tmp + n, m->name, (size_t)m->length); n += (size_t)m->length;
    }
    tmp[n] = '\0';
    if (n < cap) memcpy(buf, tmp, n + 1);
}

// An expression that never yields: a `panic(...)`, or a call of a [noreturn] function. It has no
// value to compare with another branch's (its type is a placeholder).
static bool sema_never_yields(Expr *x) {
    if (!x || x->kind != EXPR_CALL || !x->as.call_expr.callee) return false;
    Expr *cal = x->as.call_expr.callee;
    if (cal->decl) return (cal->decl->kind == DECL_FUNCTION || cal->decl->kind == DECL_EXTERN_FUNCTION) &&
                          cal->decl->as.function_decl.is_noreturn;
    Id *n = cal->kind == EXPR_IDENTIFIER ? cal->as.identifier_expr.id : NULL;
    return n && n->length == 5 && memcmp(n->name, "panic", 5) == 0;
}
// ★ WHERE BRANCHES MEET THERE IS ONE RELATION, THE INITIALISER'S (ca1, hole 40). The value of a
// `case` expression has its first arm's type, and an array literal its first element's. The arms
// were compared by a function of their own, which knew bool, integer and float and answered "they
// agree" for every other pair: `case c { true: b  false: a }` with `b u8[8]` and `a u8[2]` was a
// u8[8] and s[7] read past a; two enums, two structs, two pointees and two functions (an `effects
// io` one called from a function with no row) met the same way. `*joined` is the type so far, and
// each later branch converts to it as an initialiser written with that type would.
//
// A branch that must be released meets only one that must be too: joined with a borrow, either the
// borrow was released or the owned one never was. (`0` is no pointer at all, and meets both.)
static bool sema_type_is_linear(Type *t);   // ownership_spelling.h
// ★ A LITERAL HAS NO SAY IN THE TYPE OF THE WHOLE (cj1). `case n { 77: 3  else: n }` on an i64 took the i32
// of its first arm and refused the second (E086), and the same arms the other way round were accepted. While
// every branch so far is an integer literal (*lits), the first branch with a type that an i32 does not hold
// gives its own, if each of those literals is a value of it.
static bool sema_int_literal(Expr *x, int64_t *v) {
    bool neg = false;
    if (x && x->kind == EXPR_UNARY && x->as.unary_expr.op == TOKEN_MINUS) { neg = true; x = x->as.unary_expr.right; }
    if (!x || x->kind != EXPR_LITERAL || (neg && x->as.literal_expr.value == INT64_MIN)) return false;
    *v = neg ? -x->as.literal_expr.value : x->as.literal_expr.value;
    return true;
}
static void sema_join_literals(Type **joined, ExprList **lits, Expr *x) {
    int64_t v; int jb = 0, tb = 0; bool js = true, ts = true;
    Expr *fx = x->kind == EXPR_UNARY && x->as.unary_expr.op == TOKEN_MINUS ? x->as.unary_expr.right : x;
    bool flit = fx && fx->kind == EXPR_FLOAT_LITERAL;
    if ((sema_int_literal(x, &v) || flit) && (*lits || !*joined)) {
        ExprList *n = arena_push_aligned(sema_arena, ExprList); memset(n, 0, sizeof *n);
        n->expr = x; n->next = *lits; *lits = n;
        return;
    }
    Type *t = x->type; while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    Type *j = *joined; while (j && j->kind == TYPE_COMPTIME) j = j->element_type;
    t = t ? resolve_type_alias(t) : NULL; j = j ? resolve_type_alias(j) : NULL;
    ExprList *had = *lits; *lits = NULL;
    if (had && t && j && is_float_type(t) && is_float_type(j)) {         // `1: 0.5` beside an f32: each literal is one
        for (ExprList *l = had; l; l = l->next) if (sema_int_literal(l->expr, &v)) return;
        Type *w = arena_push_aligned(sema_arena, Type); *w = *t; w->mode = MODE_SHARED;
        *joined = w;
        if (sema_walk_phase || !current_function_decl)
            for (ExprList *l = had; l; l = l->next)
                check_conversion(l->expr->type, w, range_unknown(), l->expr, l->expr->line, l->expr->col, "case arm", "1");
        return;
    }
    if (!had || !t || !j || !parse_iN_uN(j, &jb, &js) || !parse_iN_uN(t, &tb, &ts)) return;
    if (js ? tb < jb || (tb == jb && ts) : !ts && tb <= jb) return;      // the literals' type holds every value of t
    for (ExprList *l = had; l; l = l->next)
        if (sema_int_literal(l->expr, &v) && (ts ? tb < 64 && (v < -((int64_t)1 << (tb-1)) || v > ((int64_t)1 << (tb-1)) - 1)
                                                 : v < 0 || (tb < 63 && v >= (int64_t)1 << tb))) return;
    Type *w = arena_push_aligned(sema_arena, Type); *w = *t;
    w->refine.known = false; w->mode = MODE_SHARED;
    *joined = w;
}
static void sema_join(Type **joined, ExprList **lits, Expr *x, const char *ctx, const char *label) {
    if (!x || !x->type || sema_never_yields(x)) return;
    if (lits) sema_join_literals(joined, lits, x);
    if (!*joined) {
        // a literal's own value is not the type of the whole
        Type *t = x->type;
        if (t->refine.known) {
            t = arena_push_aligned(sema_arena, Type);
            *t = *x->type; t->refine.known = false;
        }
        *joined = t;
        return;
    }
    Type *j = *joined, *t = x->type;
    while (j && j->kind == TYPE_COMPTIME) j = j->element_type;
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    j = resolve_type_alias(j); t = resolve_type_alias(t);
    // `"abcd"` and `"a"` are both `u8[:0]`; a literal's own length is not the type of the whole
    if (j && t && j->kind == TYPE_SLICE && t->kind == TYPE_SLICE && j->has_sentinel && j->array_len > 0 &&
        j->array_len != t->array_len) {
        Type *g = arena_push_aligned(sema_arena, Type);
        *g = *j; g->array_len = 0;
        *joined = j = g;
    }
    if (!sema_walk_phase && current_function_decl) return;     // the ranges are built in the walk
    Range r = (x->kind == EXPR_LITERAL)
              ? (Range){ x->as.literal_expr.value, x->as.literal_expr.value, true }
              : (sema_ranges ? sema_eval_range(x, sema_ranges) : range_unknown());
    bool ptrs = j && t && t->kind == TYPE_POINTER && j->kind == TYPE_POINTER, slices = sema_is_slice(j) && sema_is_slice(t);
    bool arm_owns = (ptrs || slices) && t->mode == MODE_OWNED && j->mode != MODE_OWNED;
    if (!arm_owns) check_conversion(x->type, *joined, r, x, x->line, x->col, ctx, label);
    if (arm_owns || (ptrs && sema_type_is_linear(t) != sema_type_is_linear(j))) {
        bool own = arm_owns || sema_type_is_linear(t);
        fprintf(stderr, "[E012] Error Ln %li, Col %li: %s '%s' is %s, and the value it joins is %s: a value "
                "must be released on every path or on none.\n", (long)x->line, (long)x->col, ctx, label,
                own ? "owned (`mov`)" : "borrowed", own ? "borrowed" : "owned (`mov`)");
        diagnostic_show_line(x->line, x->col);
        exit(1);
    }
    if (j && t && j->kind == TYPE_ARRAY && j->array_len >= 0 &&
        (t->kind == TYPE_SLICE || (t->kind == TYPE_ARRAY && t->array_len != j->array_len))) {
        char tb[128], jb[128]; type_describe(t, tb, sizeof tb); type_describe(j, jb, sizeof jb);
        fprintf(stderr, "[E012] Error Ln %li, Col %li: %s '%s' has incompatible type: '%s' is not '%s', and "
                "every branch gives one type.\n", (long)x->line, (long)x->col, ctx, label, tb, jb);
        diagnostic_show_line(x->line, x->col);
        exit(1);
    }
}

// ★ A CALL WITH NO RESULT IS NOT A VALUE (vc1). `func nothing() { }` and `var z i32 = nothing()`
// compiled: the call's type was NULL, the type checker's "not known", so every conversion check
// skipped it, and lowering made up a 0 (or, for a struct or a slice, C that gcc refused). The call's
// type is TYPE_NONE now, and sema_infer_expr, which types every operand, initialiser, argument,
// condition and arm, refuses it. Only an expression STATEMENT may be such a call
// (sema_infer_stmt_expr). A [noreturn] callee stands for any value: it never yields one, and the
// path ends there.
static Type *type_none(void) {
    static Type none;
    none.kind = TYPE_NONE; none.mode = MODE_SHARED;
    return &none;
}
static Type *sema_no_result_type(Decl *callee) {
    return callee && callee->as.function_decl.is_noreturn ? NULL : type_none();
}
static void sema_infer_expr_kind(Expr *e);
void sema_infer_expr(Expr *e) {
    sema_infer_expr_kind(e);
    // What an operator computes from an owned number is a plain one: `n = h +% 1` had h's type, `mov i32`, and was a
    // resource of its own, to be released (and `h & 7` was not).
    if (e && e->type && e->type->mode == MODE_OWNED && (e->kind == EXPR_BINARY || (e->kind == EXPR_UNARY && e->as.unary_expr.op != TOKEN_ASTERISK)) &&
        sema_is_bare_resource(resolve_type_alias(e->type))) {
        Type *plain = arena_push_aligned(sema_arena, Type);
        *plain = *e->type; plain->mode = MODE_SHARED; e->type = plain;
    }
    // What a `*void` points to has no type, so there is nothing to read or write through it: `r = *p`,
    // `*p + 1` and `id(*p)` lowered a load of `void`, which gcc refused (hole 49).
    if (e && e->kind == EXPR_DEREF && e->type && e->type->kind == TYPE_SIMPLE &&
        e->type->base_type && e->type->base_type->length == 4 && !memcmp(e->type->base_type->name, "void", 4)) {
        fprintf(stderr, "[E012] Error Ln %li, Col %li: a `*void` points to no value: cast it to the type it "
                "points to first, `p as *T`\n", (long)e->line, (long)e->col);
        diagnostic_show_line(e->line, e->col);
        exit(1);
    }
    if (!e || !e->type || e->type->kind != TYPE_NONE) return;
    Expr *callee = e->kind == EXPR_CALL ? e->as.call_expr.callee : NULL;
    Decl *cd = callee ? callee->decl : NULL;
    Id *n = cd && (cd->kind == DECL_FUNCTION || cd->kind == DECL_EXTERN_FUNCTION) ? cd->as.function_decl.name : NULL;
    if (n) fprintf(stderr, "[E012] Error Ln %li, Col %li: '%.*s' returns no value, so its call cannot be used as one\n",
                   (long)e->line, (long)e->col, (int)n->length, n->name);
    else fprintf(stderr, "[E012] Error Ln %li, Col %li: this call returns no value, so it cannot be used as one\n",
                 (long)e->line, (long)e->col);
    diagnostic_show_line(e->line, e->col);
    exit(1);
}
// ★ WHAT AN `if` OR A `while` TESTS (vc1): a bool, an integer (true when not 0) or a union (true when it
// holds a value). Nothing asked, so a float, a fixed array and a pointer went to C as they were, and a
// struct or a slice gave C that gcc refuses; the interpreter ran none of them.
static bool is_bool_type(Type *t);
static bool type_is_union(Type *t);
static void sema_infer_stmt_expr(Expr *e);
// A sum with one variant that holds something and one that does not (`Option(T)`) is true when it holds
// something: ir_sum_optional_shape is the lowering's half.
static bool type_is_optional_sum(Type *t) {
    if (!t || t->kind != TYPE_SIMPLE || !t->base_type || t->base_type->length <= 0 || t->base_type->length >= 255) return false;
    char nm[256]; memcpy(nm, t->base_type->name, (size_t)t->base_type->length); nm[t->base_type->length] = '\0';
    Symbol *s = sema_lookup(nm);
    if (!s || !s->decl || s->decl->kind != DECL_ENUM) return false;
    Variant *a = s->decl->as.enum_decl.variants, *b = a ? a->next : NULL;
    return b && !b->next && !a->fields != !b->fields;
}
// A pattern of a sum names a variant: `Full(v)` beside a `func Full(..)` that returns nothing is no value,
// and no call. Over an integer or a string it is a value to compare with.
static void sema_infer_pattern(Expr *scrutinee, Expr *p) {
    Type *t = scrutinee ? scrutinee->type : NULL;
    if (t && (type_is_union(t) || find_enum_decl(t))) sema_infer_stmt_expr(p); else sema_infer_expr(p);
}
static void sema_infer_condition(Expr *e) {
    sema_infer_expr(e);
    Type *t = e ? e->type : NULL;
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    t = t ? resolve_type_alias(t) : NULL;
    if (!t || is_bool_type(t) || is_integer_type(t) || type_is_union(t) || type_is_optional_sum(t)) return;
    char tb[128]; type_describe(e->type, tb, sizeof tb);
    const char *say = t->kind == TYPE_POINTER ? "a pointer is not a condition; one that may be missing is `*T | none`"
                    : t->kind == TYPE_SLICE || t->kind == TYPE_ARRAY ? "test its length: `s.len != 0`"
                    : is_float_type(t) ? "compare it: `x != 0.0`" : "use `case`, or test one of its fields";
    fprintf(stderr, "[E012] Error Ln %li, Col %li: a condition is a `bool`, an integer or a union, and this is '%s': "
            "%s\n", (long)e->line, (long)e->col, tb, say);
    diagnostic_show_line(e->line, e->col);
    exit(1);
}
// An expression statement: the one place a call with no result may stand. Nothing reads its type.
static void sema_infer_stmt_expr(Expr *e) {
    sema_infer_expr_kind(e);
    if (e && e->type && e->type->kind == TYPE_NONE) e->type = NULL;
}
static void sema_infer_expr_kind(Expr *e) {
  if (!e) return;
// (removed debug print)
  switch (e->kind) {
  case EXPR_IDENTIFIER:
    // already set in resolve
    if (current_function_decl && current_function_decl->kind == DECL_FUNCTION) {
        if (e->is_global && e->decl && e->decl->kind == DECL_VARIABLE && e->decl->as.variable_decl.is_mutable) {
            fprintf(stderr, "[E011] Error Ln %li, Col %li: pure function '%.*s' cannot read "
                    "mutable global variable '%.*s' (its result would depend on hidden state).\n",
                    (long)e->line, (long)e->col,
                    (int)current_function_decl->as.function_decl.name->length, current_function_decl->as.function_decl.name->name,
                    (int)e->as.identifier_expr.id->length, e->as.identifier_expr.id->name);
            diagnostic_show_line(e->line, e->col);
            exit(1);
        }
    }
    // ★ A NARROWED UNION IS ITS VALUE (spec 7: "inside its true branch, u has the value type").
    // Only a conversion read the payload before (check_conversion), so `*x`, `x.f` and `p = x` saw
    // the union inside `if x`. Lowering binds x to the payload there already (STMT_IF, I.163); the
    // type now says the same. A write in the branch ends it (nr1, sema_narrow_end_at).
    if (sema_is_narrowed(e)) {
        Type *ut = e->type; while (ut && ut->kind == TYPE_COMPTIME) ut = ut->element_type;
        Type *pt = union_payload_type(ut);
        if (pt) e->type = pt;
    }
    // Keystone rung 1: a use of a variable/param whose declared constraints have a
    // CONSTANT bound (`x i32 < 9`, `>= 0 and <= 100`) carries that interval on its
    // type, so a boundary proves `x <: Digit` by subsumption. Relational bounds
    // (`x < k`) yield no constant interval and stay in the range table. Sound: the
    // declared constraint is enforced at every assignment, so it always holds. A
    // fresh copy — never mutate the decl's stored type.
    if (e->decl && e->decl->kind == DECL_VARIABLE && e->type && !e->type->refine.known &&
        e->decl->as.variable_decl.constraints) {
        Range cr = range_from_refinement_constraints(e->decl->as.variable_decl.constraints);
        if (cr.known) {
            Type *rt = arena_push_aligned(sema_arena, Type);
            *rt = *e->type;
            rt->refine.known = true; rt->refine.lo = cr.min; rt->refine.hi = cr.max;
            e->type = rt;
        }
    }
    break;

// ...

  case EXPR_MEMBER: {
    // Whether this member is the callee of a call (set by EXPR_CALL for its callee only, and
    // consumed here before the target is inferred, so `a.b.c()` makes only `.c` a callee).
    bool is_callee = sema_member_is_callee;
    sema_member_is_callee = false;
    sema_infer_expr(e->as.member_expr.target);
    Type *t = e->as.member_expr.target->type;
    // ★ A FIELD READ THROUGH A RAW POINTER IS A DEREFERENCE (I.125). `p.v` dereferences `p`
    // automatically, so it did not look like one: with `var p *S = 0`, `return p.v` compiled in
    // safe code and segfaulted, while `*p` was E060 and the write `p.v = 5` E009 (Documentation).
    // A borrow (`var s S`) is not a raw pointer, and stays safe.
    {   Type *bt = t; while (bt && bt->kind == TYPE_COMPTIME && bt->element_type) bt = bt->element_type;
        if (bt) bt = resolve_type_alias(bt);
        if (sema_walk_phase && !sema_in_unsafe_block && !is_callee && e != sema_store_target &&
            bt && bt->kind == TYPE_POINTER) {
            fprintf(stderr, "[E060] Error Ln %li, Col %li: reading a field through a raw pointer outside "
                    "'unsafe': `.` dereferences it. Read it inside 'unsafe { }', or take the struct as a "
                    "borrow (`func f(s S)` or `func f(var s S)`), which the compiler checks.\n",
                    (long)e->line, (long)e->col);
            diagnostic_show_line(e->line, e->col);
            exit(1);
        } }
    
    // Case 1: Accessing ADT Variant Constructor (e.g. Shape.Circle)
    // ONLY valid if the target resolves to the Enum declaration itself!
    if (e->as.member_expr.target->kind == EXPR_IDENTIFIER || e->as.member_expr.target->kind == EXPR_TYPE) {
        if (e->as.member_expr.target->decl && e->as.member_expr.target->decl->kind == DECL_ENUM) {
            DeclEnum *adt = &e->as.member_expr.target->decl->as.enum_decl;
            Variant *v = lookup_adt_variant(adt, e->as.member_expr.member);
            if (!v) {
                fprintf(stderr, "[E106] Error Ln %li, Col %li: ADT has no variant '%.*s'\n",
                        e->line, e->col,
                        (int)e->as.member_expr.member->length, e->as.member_expr.member->name);
                diagnostic_show_line(e->line, e->col);
                exit(1);
            }
            // ADT variant evaluates to the ADT instance type
            e->type = e->as.member_expr.target->as.type_expr.type_value;
            e->decl = e->as.member_expr.target->decl;
            return;
        }
        // If it's EXPR_IDENTIFIER but NOT an enum, it's a variable instance (e.g. `s.Circle`). Falls down.
    }

    if (!t) {
        // The target of a member access has no value. A module is qualified by the last segment
        // of its path or by the alias it is imported under (`math.max`, `m.max`), so when the
        // target is a module named another way the message says which qualifier works. It was
        // E102 (the Annex's code for an attribute name) at Ln 0, and it advised "imports share
        // a flat namespace: call 'math' directly": false since qualified access landed, and for
        // `std.math.max` an instruction to call a module.
        Expr *tgt = e->as.member_expr.target;
        int ml = (int)e->as.member_expr.member->length;
        const char *mn = e->as.member_expr.member->name;
        if (tgt && tgt->kind == EXPR_IDENTIFIER && tgt->as.identifier_expr.id && !tgt->decl) {
            int tl = (int)tgt->as.identifier_expr.id->length;
            const char *tn = tgt->as.identifier_expr.id->name;
            const char *mod; const char *q = NULL; size_t ql = 0;
            if ((mod = module_with_path_head(tn, (size_t)tl, mn, (size_t)ml)) &&
                (q = module_qualifier_of(current_module_path, mod, &ql)))
                fprintf(stderr, "[E106] Error Ln %li, Col %li: '%.*s' is not a value. A module is "
                        "named by the last segment of its path or by its alias, so '%s' is `%.*s` "
                        "here: write `%.*s.` and the name, not the whole path.\n",
                        e->line, e->col, tl, tn, mod, (int)ql, q, (int)ql, q);
            else if (mod)
                fprintf(stderr, "[E106] Error Ln %li, Col %li: '%.*s' is not a value, and module "
                        "'%s' is not imported here: import it, then qualify a name by the last "
                        "segment of its path.\n", e->line, e->col, tl, tn, mod);
            else if ((mod = module_with_last_segment(tn, (size_t)tl)) &&
                     (q = module_qualifier_of(current_module_path, mod, &ql)) &&
                     !(ql == (size_t)tl && strncmp(q, tn, ql) == 0))
                fprintf(stderr, "[E106] Error Ln %li, Col %li: '%.*s' is not a value. Module '%s' "
                        "is imported as '%.*s': write `%.*s.%.*s`.\n",
                        e->line, e->col, tl, tn, mod, (int)ql, q, (int)ql, q, ml, mn);
            else if (mod && !q)
                fprintf(stderr, "[E106] Error Ln %li, Col %li: '%.*s' is not a value, and module "
                        "'%s' is not imported here: `import %s` makes `%.*s.%.*s` available.\n",
                        e->line, e->col, tl, tn, mod, mod, tl, tn, ml, mn);
            else
                fprintf(stderr, "[E106] Error Ln %li, Col %li: cannot access member '%.*s' of "
                        "'%.*s': '%.*s' is neither a value nor an imported module.\n",
                        e->line, e->col, ml, mn, tl, tn, tl, tn);
        } else if (tgt && tgt->kind == EXPR_TYPE) {
            char tb[128]; type_describe(tgt->as.type_expr.type_value, tb, sizeof tb);
            fprintf(stderr, "[E128] Error Ln %li, Col %li: cannot access member '%.*s' of the "
                    "type '%s': a member is read from a value of the type.\n",
                    e->line, e->col, ml, mn, tb);
        } else {
            fprintf(stderr, "[E128] Error Ln %li, Col %li: cannot access member '%.*s': the "
                    "expression before the '.' has no value.\n", e->line, e->col, ml, mn);
        }
        diagnostic_show_line(e->line, e->col);
        exit(1);
    }

    // Unwrap wrappers (mut, mov, ptr)
    t = sema_unwrap_type(t);

    if (t->kind == TYPE_VARIANT) {
        // We are accessing a field of an ADT variant payload (e.g. radius in shape.Circle.radius)
        Variant *v = t->variant;
        for (DeclList *f = v->fields; f; f = f->next) {
            Id *fname = f->decl->as.variable_decl.name;
            if (fname->length == e->as.member_expr.member->length &&
                strncmp(fname->name, e->as.member_expr.member->name, fname->length) == 0) {
                e->type = f->decl->as.variable_decl.type;
                return;
            }
        }
        fprintf(stderr, "[E128] Error Ln %li, Col %li: variant '%.*s' has no field '%.*s'\n",
                e->line, e->col,
                (int)v->name->length, v->name->name,
                (int)e->as.member_expr.member->length, e->as.member_expr.member->name);
        diagnostic_show_line(e->line, e->col);
        exit(1);
    }
    
    // ADT Direct Unsafe Unpacking
    DeclEnum *adt_decl = NULL;
    if (t->kind == TYPE_SIMPLE && (adt_decl = find_adt_decl(t->base_type)) != NULL) {
        Variant *v = lookup_adt_variant(adt_decl, e->as.member_expr.member);
        if (v) {
            if (!sema_in_unsafe_block) {
                fprintf(stderr, "[E125] Error Ln %li, Col %li: direct ADT field access ('%.*s.%.*s') is only allowed inside an 'unsafe' block — destructure with `case` instead.\n",
                        e->line, e->col,
                        (int)t->base_type->length, t->base_type->name,
                        (int)e->as.member_expr.member->length, e->as.member_expr.member->name);
                diagnostic_show_line(e->line, e->col);
                exit(1);
            }
            
            Type *var_type = arena_push_aligned(sema_arena, Type);
            var_type->kind = TYPE_VARIANT;
            var_type->variant = v;
            e->type = var_type;
            return;
        }
    }

    // If target is a slice or array, handle the common fields: .len and .data
    if (t->kind == TYPE_ARRAY || t->kind == TYPE_SLICE) {
      Id *mem = e->as.member_expr.member;
      if (mem && mem->length == 3 && strncmp(mem->name, "len", 3) == 0) {
        // ★ .len is a usize, not an i32.
        //
        // It was an i32, and that one line propagated everywhere: `for i in 0..arr.len` typed
        // its counter from the range and got an i32, `while i < arr.len` compared an i32
        // against a length, and `i + 1` then had to be proved to fit in i32 — which it cannot,
        // because nothing bounds a length below INT32_MAX. The overflow check refused the most
        // ordinary loop in the language, CORRECTLY, for a reason the programmer could not see.
        //
        // The A1 precision survey attributed 12% of every unproven obligation in the corpus to
        // that shape. A length is a count of elements in memory; usize is what it has always
        // been in the emitted C (`size_t`), so this makes the type say what the value is.
        e->type = type_simple(sema_arena, id(sema_arena, 5, "usize"));
        break;
      }
      if (mem && mem->length == 4 && strncmp(mem->name, "data", 4) == 0) {
        // .data → pointer to element_type
        e->type = type_pointer(sema_arena, t->element_type);
        break;
      }
    }

    // ★ UFCS ON A NON-STRUCT. `x.is_even()` where x is an i32 is `is_even(x)` — the whole
    // point of universal call syntax — but the field lookup below EXITS when the receiver's
    // type names no struct, so it never reached the UFCS fallback and the user got a raw
    // internal message ("sema error: unknown struct 'i32'") with no code and no line. Ask
    // whether the member names a FUNCTION first; the call site rewrites it.
    if (!find_struct_decl(t->base_type)) {
        char ubuf[256];
        int ulen = e->as.member_expr.member->length < 255 ? e->as.member_expr.member->length : 255;
        memcpy(ubuf, e->as.member_expr.member->name, ulen); ubuf[ulen] = '\0';
        Symbol *usym = sema_lookup(ubuf);
        if (usym && usym->decl && (usym->decl->kind == DECL_FUNCTION
                                || usym->decl->kind == DECL_EXTERN_FUNCTION)) {
            if (!is_callee) sema_report_function_as_member(e, t);
            e->type = NULL;   // the parent EXPR_CALL turns this into `member(target, …)`
            return;
        }
        // Neither a field (the type is not a struct) nor a function. This used to fall into
        // `lookup_struct_field_type`, which exits with a raw internal line — no code, no
        // position, no suggestion. A user-facing failure deserves a user-facing diagnostic.
        // The type is DESCRIBED, not read as a name: an array or a slice has no base name, and
        // `a.zz` on `var a = [1, 2]` crashed the compiler printing one.
        char tb[128]; type_describe(t, tb, sizeof tb);
        fprintf(stderr, "[E128] Error Ln %li, Col %li: '%s' has no member '%.*s', and no "
                "function of that name is in scope to call as `%.*s(x, ...)`.\n",
                (long)e->line, (long)e->col, tb,
                (int)e->as.member_expr.member->length, e->as.member_expr.member->name,
                (int)e->as.member_expr.member->length, e->as.member_expr.member->name);
        diagnostic_show_line(e->line, e->col);
        exit(1);
    }
    // fall back to struct field lookup (existing behavior)
    e->type = lookup_struct_field_type(t->base_type, e->as.member_expr.member);
    
    if (!e->type) {
        // UFCS Fallback check: does a function exist?
        char mbuf[256];
        int mlen = e->as.member_expr.member->length < 255 ? e->as.member_expr.member->length : 255;
        memcpy(mbuf, e->as.member_expr.member->name, mlen);
        mbuf[mlen] = '\0';
        Symbol *sym = sema_lookup(mbuf);
        if (sym && sym->decl && (sym->decl->kind == DECL_FUNCTION || sym->decl->kind == DECL_EXTERN_FUNCTION)) {
            // It might be a UFCS method call (e.g., `l.consume()`).
            // We leave `e->type = NULL`. The parent `EXPR_CALL` will detect this
            // and rewrite the AST to `consume(l)`.
            if (!is_callee) sema_report_function_as_member(e, t);
        } else {
            fprintf(stderr, "[E128] Error Ln %li, Col %li: struct '%.*s' has no field '%.*s'\n",
                (long)e->line, (long)e->col, (int)t->base_type->length, t->base_type->name, 
                (int)e->as.member_expr.member->length, e->as.member_expr.member->name);
            diagnostic_show_line(e->line, e->col);
            exit(1);
        }
    }
    break;
  }

// ...

  case EXPR_CALL: {
    // ★ A TYPE IS NOT A FUNCTION. `u32(i)` parsed, its callee a type expression no check judged
    // (E127 reads an identifier), and lowering called the ARGUMENT: `v0()`, C that gcc refuses.
    // `K(i)` on an enum did the same, and `S(i)` on `type S = u32` crashed the compiler. A struct,
    // or an alias of one, constructs, as does a union's marker; a generic enum applied to types
    // (`Option(i32).Some(42)`) is a type, read by the member that follows.
    { Expr *cx = e->as.call_expr.callee;
      Decl *cd = cx ? cx->decl : NULL;
      if (cx && cx->kind == EXPR_IDENTIFIER && cd && (cd->kind == DECL_TYPE_ALIAS || cd->kind == DECL_EXTERN_TYPE))
          sema_type_call_refuse(e, cx, cd); }
    // ensure callee resolved & infer args
    sema_member_is_callee = true;   // a member callee may be a UFCS function (EXPR_MEMBER)
    sema_infer_expr(e->as.call_expr.callee); // Changed from resolve to infer to handle Shape.Circle
    sema_member_is_callee = false;
    sema_named_args(e);             // `Point(y: 20, x: 10)`: each argument to its field (nc1)
    // After inference a type callee is a type expression. It constructs (a struct, an alias of one,
    // a variant's payload, a union's marker like `ParseErr(42)`, a generic applied to types),
    // except a built-in number or bool, `u32(i)`, and a plain enum named whole, `K(i)`: a
    // variant's payload carries its enum's declaration too, so what tells `K(i)` apart is that
    // its type IS the enum.
    { Expr *cx = e->as.call_expr.callee;
      Decl *cd = cx ? cx->decl : NULL;
      Type *tv = (cx && cx->kind == EXPR_TYPE) ? cx->as.type_expr.type_value : NULL;
      if (sema_walk_phase && cx && cx->kind == EXPR_TYPE &&
          (is_castable_scalar(tv) ||
           (cd && cd->kind == DECL_ENUM && !cd->as.enum_decl.type_params && tv && tv->base_type &&
            cd->as.enum_decl.type_name && id_bytes_equal(tv->base_type, cd->as.enum_decl.type_name))))
          sema_type_call_refuse(e, cx, cd); }
    // ...nor is a value that is not a function pointer: `x(2)` on an `i32` parameter emitted a call
    // through the integer. A variable, a parameter or any computed callee must be a `*func(...)`.
    { Expr *cx = e->as.call_expr.callee;
      Type *ct = cx ? cx->type : NULL; while (ct && ct->kind == TYPE_COMPTIME) ct = ct->element_type;
      bool value = cx && ((cx->kind == EXPR_IDENTIFIER && cx->decl && cx->decl->kind == DECL_VARIABLE) ||
                          (cx->kind != EXPR_IDENTIFIER && cx->kind != EXPR_MEMBER && cx->kind != EXPR_TYPE));
      if (sema_walk_phase && value && ct && ct->kind != TYPE_FUNC) {
          char tb[256]; type_describe(ct, tb, sizeof tb);
          fprintf(stderr, "[E012] Error Ln %li, Col %li: this is a value of type '%s', not a function, so it "
                  "cannot be called. Only a function, or a value of a function-pointer type `*func(...)`, "
                  "is called.\n", (long)e->line, (long)e->col, tb);
          diagnostic_show_line(e->line, e->col);
          exit(1);
      } }

    // Call THROUGH a function pointer: the callee is a VALUE of TYPE_FUNC (a
    // variable/param/field), not a direct function reference. Check args
    // against the pointer's parameter types (same discipline as a direct call)
    // and take the result type from the pointer's return type.
    {
      Decl *cd = e->as.call_expr.callee->decl;
      bool callee_is_direct_fn = cd && (cd->kind == DECL_FUNCTION ||
                                        cd->kind == DECL_EXTERN_FUNCTION);
      // Soundness of the emitted `restrict` — a mutated reference parameter must not be aliased by
      // another argument — is the sovereign borrow pass's obligation now (analysis/borrow.h, phase A).
      Type *fnty = e->as.call_expr.callee->type;
      if (!callee_is_direct_fn && fnty && fnty->kind == TYPE_FUNC) {
        TypeList *pt = fnty->func_params;
        ExprList *arg = e->as.call_expr.args;
        int nth = 0;
        while (pt && arg) {
          sema_infer_expr(arg->expr);
          sema_union_coerce(&arg->expr, pt->type);   // `T | markers` construction
          Range r = (arg->expr->kind == EXPR_LITERAL)
                    ? (Range){ arg->expr->as.literal_expr.value, arg->expr->as.literal_expr.value, true }
                    : (sema_ranges ? sema_eval_range(arg->expr, sema_ranges) : range_unknown());
          char pos[16]; snprintf(pos, sizeof pos, "%d", ++nth);
          check_conversion(arg->expr->type, pt->type, r, arg->expr, arg->expr->line, arg->expr->col,
                           "function-pointer argument", pos);
          if (sema_walk_phase) {                     // where the direct call checks it (vi1)
            char lbl[48]; snprintf(lbl, sizeof lbl, "%d of the function pointer", nth);
            sema_check_var_refined_arg(pt->type, NULL, arg->expr, lbl); }
          pt = pt->next; arg = arg->next;
        }
        if (pt || arg) {
          fprintf(stderr, "[E123] Error Ln %li, Col %li: wrong number of arguments in call through "
                  "a function pointer.\n", (long)e->line, (long)e->col);
          diagnostic_show_line(e->line, e->col); exit(1);
        }
        e->type = fnty->element_type ? fnty->element_type : type_none();
        break;
      }
    }

    // Check if this is an ADT constructor call
    if (e->as.call_expr.callee->kind == EXPR_MEMBER) {
        Expr *target = e->as.call_expr.callee->as.member_expr.target;
        // The target of the ctor (`Shape` in `Shape.Circle(...)`) resolves to
        // either an identifier or — after type resolution — an EXPR_TYPE. Both
        // carry the enum decl in ->decl; only identifiers also support the
        // find_adt_decl fallback. Mirror the EXPR_MEMBER handler above.
        if (target->kind == EXPR_IDENTIFIER || target->kind == EXPR_TYPE) {
             DeclEnum *adt = NULL;
             if (target->decl && target->decl->kind == DECL_ENUM) {
                 adt = &target->decl->as.enum_decl;
             } else if (target->kind == EXPR_IDENTIFIER) {
                 adt = find_adt_decl(target->as.identifier_expr.id);
             }
             if (adt) {
                 // It IS an ADT constructor call: Shape.Circle(...)
                 // Verify arguments match fields
                 Variant *v = lookup_adt_variant(adt, e->as.call_expr.callee->as.member_expr.member);
                 assert(v && "Variant should have been found in EXPR_MEMBER");
                 
                 ExprList *arg = e->as.call_expr.args;
                 DeclList *field = v->fields;
                 
                 int arg_idx = 0;
                 while (arg && field) {
                     sema_infer_expr(arg->expr);
                     // Check the payload argument against the variant field's type,
                     // same as a struct constructor — was a TODO, so `Circle(3.9)`
                     // truncated float->int and `Circle(300)` overflowed a u8 field
                     // silently (and other mismatches emitted broken C).
                     Type *field_ty = (field->decl && field->decl->kind == DECL_VARIABLE)
                                      ? field->decl->as.variable_decl.type : NULL;
                     if (field_ty) sema_field_union_coerce(&arg->expr, field_ty);
                     if (field_ty && arg->expr) {
                         Range r;
                         if (arg->expr->kind == EXPR_LITERAL)
                             r = (Range){ arg->expr->as.literal_expr.value,
                                          arg->expr->as.literal_expr.value, true };
                         else if (sema_ranges)
                             r = sema_eval_range(arg->expr, sema_ranges);
                         else
                             r = range_unknown();
                         char vlbl[64];
                         int vn = v->name ? (int)v->name->length : 0;
                         if (vn > 63) vn = 63;
                         if (vn) memcpy(vlbl, v->name->name, vn);
                         vlbl[vn] = '\0';
                         check_conversion(arg->expr->type, field_ty, r, arg->expr,
                             arg->expr->line, arg->expr->col, "enum variant field", vlbl);
                     }
                     arg = arg->next;
                     field = field->next;
                     arg_idx++;
                 }
                 
                 if (arg || field) {
                     fprintf(stderr, "[E012] Error Ln %li, Col %li: wrong number of arguments for variant constructor '%.*s'\n",
                             (long)e->line, (long)e->col, (int)v->name->length, v->name->name);
                     exit(1);
                 }
                 
                 e->type = e->as.call_expr.callee->type; // The ADT type
                 break;
             }
        }
    }
    
    // Check for UFCS: `a.method(b)` -> `method(a, b)`
    // If the callee is EXPR_MEMBER and it failed to find a field (type is NULL),
    // we assume it's a UFCS call. ★ So is a member that IS a field, unless the field holds a
    // function (handled above as a call through a pointer): a value is not callable, and the
    // check used to run only when the member had no type, so `p.x()` on an i32 field went on as
    // a direct call of a member and emitted C gcc rejects ("expected expression before ')'").
    if (e->as.call_expr.callee->kind == EXPR_MEMBER &&
        (!e->as.call_expr.callee->type || e->as.call_expr.callee->type->kind != TYPE_FUNC)) {
        Expr *target = e->as.call_expr.callee->as.member_expr.target;
        Id *method_name = e->as.call_expr.callee->as.member_expr.member;
        
        char mbuf[256];
        int mlen = method_name->length < 255 ? method_name->length : 255;
        memcpy(mbuf, method_name->name, mlen);
        mbuf[mlen] = '\0';
        
        Symbol *sym = sema_lookup(mbuf);
        if (sym && sym->decl && (sym->decl->kind == DECL_FUNCTION || sym->decl->kind == DECL_EXTERN_FUNCTION)) {
            // It is a valid function! We convert the AST node to represent a UFCS call.
            // 1. Change the callee to simply be the function identifier
            Expr *new_callee = arena_push(sema_arena, Expr);
            new_callee->kind = EXPR_IDENTIFIER;
            new_callee->as.identifier_expr.id = method_name;
            new_callee->line = e->as.call_expr.callee->line;
            new_callee->col = e->as.call_expr.callee->col;
            
            // 2. Prepend the target as the first argument.
            // F-021: UFCS auto-wraps the target to match the first param's
            // ownership mode (var/mov). Auto-wrapping was previously only
            // applied for MUTABLE, leaving OWNED to fail silently. Now both
            // are handled symmetrically.
            ExprList *new_arg = arena_push(sema_arena, ExprList);
            DeclList *params = sym->decl->as.function_decl.params;
            OwnershipMode first_mode = MODE_SHARED;
            if (params && params->decl->kind == DECL_VARIABLE &&
                params->decl->as.variable_decl.type) {
                first_mode = params->decl->as.variable_decl.type->mode;
            }
            if (first_mode == MODE_MUTABLE && target->kind != EXPR_MUT) {
                Expr *mut_target = arena_push(sema_arena, Expr);
                mut_target->kind = EXPR_MUT;
                mut_target->as.mut_expr.expr = target;
                mut_target->line = target->line;
                mut_target->col = target->col;
                new_arg->expr = mut_target;
            } else if (first_mode == MODE_OWNED && target->kind != EXPR_MOVE) {
                Expr *mov_target = arena_push(sema_arena, Expr);
                mov_target->kind = EXPR_MOVE;
                mov_target->as.move_expr.expr = target;
                mov_target->line = target->line;
                mov_target->col = target->col;
                new_arg->expr = mov_target;
            } else {
                new_arg->expr = target;
            }
            
            new_arg->next = e->as.call_expr.args;
            
            // 3. Update the call expression
            e->as.call_expr.callee = new_callee;
            e->as.call_expr.args = new_arg;
            
            // Now proceed with normal call logic
            sema_infer_expr(e->as.call_expr.callee);
        } else if (e->as.call_expr.callee->type) {
            char tb[128], fb[128];
            type_describe(target->type, tb, sizeof tb);
            type_describe(e->as.call_expr.callee->type, fb, sizeof fb);
            fprintf(stderr, "[E128] Error Ln %li, Col %li: '%.*s' is a member of '%s' of type '%s', "
                    "not a function, and no function '%.*s' is in scope to call as `%.*s(x, ...)`.\n",
                    (long)e->line, (long)e->col, (int)method_name->length, method_name->name, tb, fb,
                    (int)method_name->length, method_name->name,
                    (int)method_name->length, method_name->name);
            diagnostic_show_line(e->line, e->col);
            exit(1);
        } else {
            char tb[128]; type_describe(target->type, tb, sizeof tb);
            fprintf(stderr, "[E128] Error Ln %li, Col %li: struct field or UFCS method '%.*s' not found on type '%s'\n",
                    (long)e->line, (long)e->col, (int)method_name->length, method_name->name, tb);
            diagnostic_show_line(e->line, e->col);
            exit(1);
        }
    }
    
    // Normal function call logic...
    { bool callee_saved = sema_resolving_callee;   // I.137: the callee keeps its return type
      sema_resolving_callee = true;
      sema_resolve_expr(e->as.call_expr.callee);
      sema_resolving_callee = callee_saved; }
    
    // Purity check: func cannot call proc
    if (current_function_decl && current_function_decl->kind == DECL_FUNCTION) {
        Expr *callee = e->as.call_expr.callee;
        if (callee->decl) {
            // ★ The keyword-keyed purity check WAS DUPLICATED HERE, and the duplicate is
            // deleted with the original (see the note in resolve.h at the same rule). The two
            // copies had already drifted — this one carried a doubled comment, a residue of the
            // last time someone tried to reconcile them. One rule, one place: the effect row.
            // Termination Analysis: recursion in `func` is banned UNLESS the
            // function carries a `decreasing <measure>` clause — then it is allowed
            // and each self-call is verified to strictly decrease the measure
            // (check_recursion_measure, after the args below are inferred).
            if (callee->decl == current_function_decl &&
                !current_function_decl->as.function_decl.decreasing_measure) {
                // Try to INFER the measure from the self-calls (a parameter that
                // strictly descends in all of them). If found, install it and let
                // check_recursion_measure verify it fully below; if not, the loop
                // truly can't be shown total → E011 (add explicit `decreasing`).
                Expr *inferred = infer_recursion_measure(current_function_decl);
                if (inferred) {
                    current_function_decl->as.function_decl.decreasing_measure = inferred;
                }
                // No `else`: the sovereign engine raises the recursion obligation
                // (`vra_self_call_site` + `vra_recursion_terminates`, reported by
                // analysis/report.h) and says it with a position and the three ways out. The
                // legacy message here had none of that — "recursion is not allowed in pure
                // function 'f'" with no line — and it is deleted. Inference still runs above,
                // because a measure it can synthesise is what keeps ordinary recursion clause-free.
            }
        }
    }

    for (ExprList *a = e->as.call_expr.args; a; a = a->next) {
      sema_infer_expr(a->expr);
    }

    // Recursion in a `func` with a `decreasing` measure: verify this self-call
    // strictly decreases the (well-founded) measure. Args are inferred above so
    // their VRA ranges (from enclosing guards) are available.
    if (sema_walk_phase && current_function_decl &&
        current_function_decl->kind == DECL_FUNCTION &&
        e->as.call_expr.callee && e->as.call_expr.callee->decl == current_function_decl &&
        current_function_decl->as.function_decl.decreasing_measure) {
        check_recursion_measure(current_function_decl, e);
    }

    // Argument count check. An extern that takes `...` takes any more; the others were not asked, and
    // `libc_abs(1, 2)` was C that gcc refuses (vi1).
    {
        Decl *cd = e->as.call_expr.callee->decl;
        if (cd && (cd->kind == DECL_FUNCTION || cd->kind == DECL_EXTERN_FUNCTION)) {
            int n_params = 0, n_args = 0;
            for (DeclList *p = cd->as.function_decl.params; p; p = p->next) n_params++;
            for (ExprList *a = e->as.call_expr.args; a; a = a->next) n_args++;
            bool more = cd->kind == DECL_EXTERN_FUNCTION && cd->as.function_decl.is_variadic;
            if (more ? n_args < n_params : n_args != n_params) {
                Id *fn_name = cd->as.function_decl.name;
                fprintf(stderr, more ? "[E012] Error Ln %li, Col %li: function '%.*s' expects at least %d argument(s), got %d.\n"
                                     : "[E012] Error Ln %li, Col %li: function '%.*s' expects %d argument(s), got %d.\n",
                        (long)e->line, (long)e->col,
                        (int)fn_name->length, fn_name->name,
                        n_params, n_args);
                diagnostic_show_line(e->line, e->col);
                exit(1);
            }
        }
    }
    
    // Verify equation-style constraints at call site
    Decl *callee_decl = e->as.call_expr.callee->decl;
    // ★ D-16: a call to a name NOTHING declares. The emitted C leaned on C's implicit
    // declaration rule — removed as an error in C23 — so a TYPO compiled: `totally_made_up_fn(42)`
    // produced a call to a function that does not exist, and every analysis resolved that name
    // to nothing and treated the call as opaque, i.e. as permissively as possible. For a
    // compiler whose whole claim is prove-or-reject, accepting an unresolved call is the hole.
    //
    // Only a BARE IDENTIFIER callee is judged here: a call through a function POINTER has a
    // TYPE_FUNC and returned above, a variant/method callee is an EXPR_MEMBER, and `panic` is a
    // declless builtin the language defines itself.
    if (sema_walk_phase && !callee_decl) {
        Expr *cx = e->as.call_expr.callee;
        Type *cty = cx ? cx->type : NULL;
        Id   *cn  = (cx && cx->kind == EXPR_IDENTIFIER) ? cx->as.identifier_expr.id : NULL;
        bool is_panic = cn && cn->length == 5 && strncmp(cn->name, "panic", 5) == 0;
        if (cn && !is_panic && !(cty && cty->kind == TYPE_FUNC)) {
            fprintf(stderr, "[E127] Error Ln %li, Col %li: call to undeclared function '%.*s' — "
                    "nothing in scope declares it. Add an `extern func %.*s(...)` declaration, "
                    "import the module that defines it, or fix the spelling.\n",
                    (long)e->line, (long)e->col, (int)cn->length, cn->name,
                    (int)cn->length, cn->name);
            diagnostic_show_line(e->line, e->col);
            exit(1);
        }
    }
    if (callee_decl && (callee_decl->kind == DECL_FUNCTION ||
                        callee_decl->kind == DECL_EXTERN_FUNCTION)) {
        
        int param_idx = 0;
        DeclList *params = callee_decl->as.function_decl.params;
        
        for (DeclList *p = params; p; p = p->next) {
            


            // (A parameter's refinement is the IR's obligation: asserted at the call — ir_lower_call_requires.)

            // Q-002 Phase 5: overflow-at-boundary check (call argument).
            // Skip integer literals (polymorphic across iN/uN — trusted to fit).
            // Only fire during walk phase: during resolve, VRA hasn't yet
            // built up local variable ranges so we'd hit false positives.
            if (sema_walk_phase && p->decl->kind == DECL_VARIABLE && sema_ranges) {
                Type *ptype = p->decl->as.variable_decl.type;
                Expr *parg = NULL;
                int a_idx = 0;
                for (ExprList *a = e->as.call_expr.args; a; a = a->next) {
                    // ★ A VALUE PASSED TO A UNION PARAMETER CONVERTS (spec 7: "passed to a parameter
                    // of it"). Only a call through a pointer constructed the union; a direct call
                    // refused `pick(&x, &y)` for `b *u8 | none` with E012 (nr1).
                    if (a_idx == param_idx) { if (ptype) sema_union_coerce(&a->expr, ptype); parg = a->expr; break; }
                    a_idx++;
                }
                if (parg && ptype) {
                    // P2/S3: also range-check LITERAL arguments (previously skipped
                    // — same overflow gap as struct-field-init: take(300) with a u8
                    // parameter compiled silently).
                    Range r;
                    if (parg->kind == EXPR_LITERAL) {
                        // Resolve refinement aliases to their integer base so a
                        // literal arg gets its point range (needed for the alias
                        // constraint check inside check_conversion — fixes f(200)
                        // where p is a `type Pct = i32 >= 0 and <= 100`).
                        r = is_integer_type(resolve_type_alias(ptype))
                            ? (Range){ parg->as.literal_expr.value,
                                       parg->as.literal_expr.value, true }
                            : range_unknown();
                    } else {
                        r = sema_eval_range(parg, sema_ranges);
                    }
                    Id *pname = p->decl->as.variable_decl.name;
                    char buf[160];
                    int n = pname ? (int)pname->length : 0;
                    if (n > 159) n = 159;
                    if (n) memcpy(buf, pname->name, n);
                    buf[n] = '\0';
                    check_conversion(parg->type, ptype, r, parg, parg->line, parg->col,
                        "argument to parameter", buf);
                    // ★ A `var` INTEGER PARAMETER IS A REFERENCE, so its refinement is
                    // INVARIANT, as an element's behind a pointer is (types_equal_refined, I.191).
                    // check_conversion reads the argument as a VALUE narrowing into the
                    // parameter, which is the wrong question for a place: the callee READS it
                    // under the parameter's refinement and WRITES it under the same, and the
                    // caller then reads it under its own. Both must be the same set. `var y Small`
                    // lent to `var x i32` came back -5; `var y i32 = 50` lent to `var x Small` was
                    // read as at most 10 and indexed past an array's end (both accepted).
                    { char lbl[176]; snprintf(lbl, sizeof lbl, "'%s'", buf);
                      sema_check_var_refined_arg(ptype, p->decl->as.variable_decl.constraints, parg, lbl); }
                    // An immutable array handed to an ARRAY parameter: the callee may write it
                    // through a raw pointer it makes in `unsafe`. The IR decides, from the callee's
                    // body (ir_check_readonly_args).
                    Type *pt0 = ptype; while (pt0 && pt0->kind == TYPE_COMPTIME) pt0 = pt0->element_type;
                    if (pt0 && (pt0->kind == TYPE_ARRAY || pt0->kind == TYPE_SLICE) && pt0->mode != MODE_MUTABLE &&
                        parg->kind != EXPR_MUT) {
                        bool gl; Id *sh;
                        if (sema_readonly_root(parg, &gl, &sh)) parg->ro_root = true;
                    }
                }
            }
            param_idx++;
        }
    } else if (callee_decl && callee_decl->kind == DECL_STRUCT) {
        // Validate struct constructor arguments
        DeclList *fields = callee_decl->as.struct_decl.fields;
        ExprList *args = e->as.call_expr.args;
        int field_count = 0;
        int arg_count = 0;
        
        DeclList *f = fields;
        ExprList *a = args;
        
        while (f && a) {
            // F-022 fix: verify argument type matches field type.
            if (f->decl && f->decl->kind == DECL_VARIABLE && a->expr) {
                Type *field_ty = f->decl->as.variable_decl.type;
                if (field_ty && sema_walk_phase) sema_field_union_coerce(&a->expr, field_ty);
                Type *arg_ty = a->expr->type;
                if (field_ty && arg_ty && sema_walk_phase) {
                    // THE BOUNDARY RELATION every other boundary uses (check_conversion). A
                    // private `types_compatible` test here refused `Lexer(text, 0)` for a
                    // `u8[:0]` text and a `u8[]` field — a conversion every argument, declaration
                    // and assignment accepts — while the IR then mis-built the array case it
                    // did accept. Walk phase only, as for arguments: ranges are not built yet
                    // during resolve.
                    Id *fname = f->decl->as.variable_decl.name;
                    char fl[160]; int fln = fname ? (int)fname->length : 0;
                    if (fln > 159) fln = 159;
                    if (fln) memcpy(fl, fname->name, fln);
                    fl[fln] = '\0';
                    Range r = sema_ranges ? sema_eval_range(a->expr, sema_ranges) : range_unknown();
                    check_conversion(arg_ty, field_ty, r, a->expr, a->expr->line, a->expr->col,
                                     "struct field", fl);
                }
                // Q-002 Phase 5: overflow-at-boundary (struct field init).
                if (sema_walk_phase && sema_ranges && field_ty
                    && a->expr->kind != EXPR_LITERAL) {
                    Id *fname = f->decl->as.variable_decl.name;
                    char buf[160];
                    int n = fname ? (int)fname->length : 0;
                    if (n > 159) n = 159;
                    if (n) memcpy(buf, fname->name, n);
                    buf[n] = '\0';
                }
            }
            f = f->next;
            a = a->next;
            field_count++;
            arg_count++;
        }
        
        while (f) { field_count++; f = f->next; }
        while (a) { arg_count++; a = a->next; }
        
        if (arg_count < field_count) {
            fprintf(stderr, "[E012] Error Ln %li, Col %li: Partial initialization of struct '%.*s'. Expected %d arguments, got %d.\n",
                    e->line, e->col,
                    (int)callee_decl->as.struct_decl.name->length, callee_decl->as.struct_decl.name->name,
                    field_count, arg_count);
            diagnostic_show_line(e->line, e->col);
            exit(1);
        } else if (arg_count > field_count) {
            fprintf(stderr, "[E012] Error Ln %li, Col %li: Too many arguments for struct '%.*s'. Expected %d, got %d.\n",
                    e->line, e->col,
                    (int)callee_decl->as.struct_decl.name->length, callee_decl->as.struct_decl.name->name,
                    field_count, arg_count);
            diagnostic_show_line(e->line, e->col);
            exit(1);
        }
    }
    // function-call expression type is the callee's type (return type)
    if (callee_decl && callee_decl->kind == DECL_STRUCT) {
        e->type = e->as.call_expr.callee->as.type_expr.type_value;
    } else if (callee_decl && callee_decl->kind == DECL_ENUM) {
        if (e->as.call_expr.callee->kind == EXPR_MEMBER) {
            e->type = e->as.call_expr.callee->as.member_expr.target->as.type_expr.type_value;
        } else {
            e->type = e->as.call_expr.callee->type;
        }
    } else {
        // A function's symbol type is its RETURN type as declared, captured before the
        // declaration's type applications were resolved: `func f() Option(i32)` reached the
        // caller as the GENERIC `Option`, so `var o = f()` declared an `Option` and assigned it an
        // `Option_i32` — C that gcc rejects. Only annotated bindings ever worked. Resolve here.
        Type *rt = e->as.call_expr.callee->type;
        e->type = (rt && rt->kind == TYPE_SIMPLE && rt->type_args) ? mono_resolve_type_apps_at(rt, e->line, e->col) : rt;
        if (callee_decl && (callee_decl->kind == DECL_FUNCTION || callee_decl->kind == DECL_EXTERN_FUNCTION) &&
            !callee_decl->as.function_decl.return_type)
            e->type = sema_no_result_type(callee_decl);
    }
    break;
  }

  case EXPR_BINARY:
    sema_infer_expr(e->as.binary_expr.left);

    // For 'and' chains: if LHS is/contains 'in', push in-guard before evaluating RHS
    // This allows: while l.pos in l.src and l.src[l.pos] != '"'
    if (e->as.binary_expr.op == TOKEN_KEYWORD_AND) {
        InGuardEntry *old_guards = sema_in_guards;
        sema_push_in_guards(e->as.binary_expr.left);
        // Within-`&&` flow: also apply the LHS's relational constraints (e.g. the
        // `j < n` in `j < n and src[j]`) before proving the RHS. Short-circuit &&
        // guarantees the LHS holds whenever the RHS is evaluated, so the bounds
        // prover may chain `j < n` with n's range to prove `src[j]` — no in-guard
        // needed. SCOPED: the constraints/ranges the LHS adds are restored right
        // after, so they never leak past this condition (soundness — a stale
        // `j < n` outside the `&&` must not keep proving anything).
        ConstraintEntry *old_cons = sema_ranges ? sema_ranges->constraints : NULL;
        RangeEntry      *old_head = sema_ranges ? sema_ranges->head        : NULL;
        // Enable member-path length keys ONLY here: they're created for the LHS
        // (`i < l.src.len`), used to prove the RHS read (`l.src[i]`), then dropped
        // with the constraint-list restore below — so a struct-field slice length
        // can never persist past this read and go stale (sound by construction).
        bool old_mk = sema_mk_scoped; sema_mk_scoped = true;
        if (sema_ranges) sema_apply_constraint(e->as.binary_expr.left, sema_ranges);
        sema_infer_expr(e->as.binary_expr.right);
        sema_mk_scoped = old_mk;
        if (sema_ranges) {
            sema_ranges->constraints = old_cons;
            sema_ranges->head        = old_head;
        }
        sema_in_guards = old_guards;
    } else {
        sema_infer_expr(e->as.binary_expr.right);
    }

    // `i in c` is an INDEX test, `0 <= i < c.len` (lowering compares against the length), and it
    // had no typing rule at all (I.75, Handwriting): `x in [1, 3, 5]` compiled and meant `x < 3`,
    // the literal's length, not membership (wrong for every member but 1); `x in n` with an
    // integer `n` and `"x" in a` emitted C gcc rejects; `true in a` compiled. The left side is an
    // integer and the right a container whose length bounds it; an array LITERAL on the right is
    // refused with what it would have meant.
    if (e->as.binary_expr.op == TOKEN_KEYWORD_IN) {
        e->type = get_builtin_bool_type();
        Expr *L = e->as.binary_expr.left, *R = e->as.binary_expr.right;
        Type *lt = L ? L->type : NULL, *rt = R ? R->type : NULL;
        if (lt && lt->kind == TYPE_SIMPLE) { Type *a = resolve_type_alias(lt); if (a) lt = a; }
        if (rt && rt->kind == TYPE_SIMPLE) {
            Type *a = resolve_type_alias(rt);
            if (a && (a->kind == TYPE_ARRAY || a->kind == TYPE_SLICE)) rt = a;
        }
        long ln = (long)(R && R->line ? R->line : e->line), cl = (long)(R && R->line ? R->col : e->col);
        // `x in lo..hi`: membership in a range of integers (I.77). Its bounds are integers.
        if (R && R->kind == EXPR_RANGE) {
            Expr *ends[2] = { R->as.range_expr.start, R->as.range_expr.end };
            for (int k = 0; k < 2; k++) {
                Expr *b = ends[k];
                if (!b) continue;
                sema_infer_expr(b);
                Type *bt = b->type;
                if (bt && bt->kind == TYPE_SIMPLE) { Type *a = resolve_type_alias(bt); if (a) bt = a; }
                if (bt && !is_integer_type(bt)) {
                    char tb[128]; type_describe(bt, tb, sizeof tb);
                    long bl = (long)(b->line ? b->line : ln), bc = (long)(b->line ? b->col : cl);
                    fprintf(stderr, "[E012] Error Ln %li, Col %li: a range's bounds are integers; this "
                            "one is '%s'.\n", bl, bc, tb);
                    diagnostic_show_line(bl, bc);
                    exit(1);
                }
            }
            if (lt && !is_integer_type(lt)) {
                char tb[128]; type_describe(lt, tb, sizeof tb);
                long l2 = (long)(L->line ? L->line : e->line), c2 = (long)(L->line ? L->col : e->col);
                fprintf(stderr, "[E012] Error Ln %li, Col %li: `x in lo..hi` tests an integer against a "
                        "range of integers; the left side is '%s'.\n", l2, c2, tb);
                diagnostic_show_line(l2, c2);
                exit(1);
            }
            break;
        }
        // ★ MEMBERSHIP IN A LIST OF CONSTANTS (DECIDE-X, I.79): `c in [' ', 9, 10, 13]`. The set is
        // known when the program is compiled, so the test is a chain of comparisons (gcc turns it
        // into one bitmask test) and needs no table and no scan. A list built at run time would be
        // an O(n) scan behind an operator; that is a function the program writes, so it is refused.
        if (R && R->kind == EXPR_ARRAY_COMPREHENSION) {
            fprintf(stderr, "[E012] Error Ln %li, Col %li: membership is tested against a list of "
                    "constants written out, `x in [a, b, c]`; a comprehension is built at run time.\n", ln, cl);
            diagnostic_show_line(ln, cl);
            exit(1);
        }
        if (R && R->kind == EXPR_ARRAY_LITERAL) {
            if (lt && !is_integer_type(lt)) {
                char tb[128]; type_describe(lt, tb, sizeof tb);
                long l2 = (long)(L->line ? L->line : e->line), c2 = (long)(L->line ? L->col : e->col);
                fprintf(stderr, "[E012] Error Ln %li, Col %li: `x in [a, b, c]` tests an integer against a "
                        "list of integers; the left side is '%s'.\n", l2, c2, tb);
                diagnostic_show_line(l2, c2);
                exit(1);
            }
            for (ExprList *el = R->as.array_literal_expr.elements; el; el = el->next) {
                Expr *x = el->expr;
                long l3 = (long)(x && x->line ? x->line : ln), c3 = (long)(x && x->line ? x->col : cl);
                if (!tc_closed_const(x, 0)) {
                    fprintf(stderr, "[E012] Error Ln %li, Col %li: each element of a membership list is a "
                            "constant (numbers and characters, and arithmetic on them); for a value known "
                            "only at run time, compare: `x == a or x == b`.\n", l3, c3);
                    diagnostic_show_line(l3, c3);
                    exit(1);
                }
                sema_infer_expr(x);
            }
            break;
        }
        // ★ `i in a` AS AN INDEX TEST IS RETIRED (DECIDE-X, I.78). `in` means membership in a set, and
        // `i in a` read as `i < a.len` while every other language reads it as "i is one of a's
        // elements". Both meanings compile, so the index test could not simply change meaning: it is
        // refused, with the replacement, and only after the corpus has migrated does `x in a` become
        // element membership (I.79). A container's indices are the range `0..a.len`.
        if (rt && (rt->kind == TYPE_ARRAY || rt->kind == TYPE_SLICE)) {
            char ln_s[96] = "i", rn_s[96] = "a";     // the program's own names when they are paths
            tc_dotted_path(L, ln_s, sizeof ln_s);
            tc_dotted_path(R, rn_s, sizeof rn_s);
            long l2 = (long)(e->line ? e->line : ln), c2 = (long)(e->line ? e->col : cl);
            fprintf(stderr, "[E100] Error Ln %li, Col %li: `%s in %s` as an index test was retired: `in` "
                    "means membership in a set, and %s's indices are the range `0..%s.len`. Write "
                    "`%s in 0..%s.len` (or `%s < %s.len`). Membership in a container's ELEMENTS is "
                    "a scan, which is a function you write; `in` takes a list of constants "
                    "(`x in [a, b]`).\n", l2, c2, ln_s, rn_s, rn_s, rn_s, ln_s, rn_s, ln_s, rn_s);
            diagnostic_show_line(l2, c2);
            exit(1);
        }
        {
            char tb[128] = "?"; if (rt) type_describe(rt, tb, sizeof tb);
            fprintf(stderr, "[E012] Error Ln %li, Col %li: `in` tests membership in a range `lo..hi`; "
                    "the right side here is '%s'.\n", ln, cl, tb);
            diagnostic_show_line(ln, cl);
            exit(1);
        }
    }

    // Pointer arithmetic (pd1): `p + n`, `n + p` and `p - n` with an integer n give p's type, and `q - p` is an
    // isize, the elements between them. Any other operand was let through as the pointer's type: `p + 1.5` was C
    // that gcc refuses, `p + true` compiled.
    {
        Type *lt = e->as.binary_expr.left  ? e->as.binary_expr.left->type  : NULL;
        Type *rt = e->as.binary_expr.right ? e->as.binary_expr.right->type : NULL;
        TokenKind op = e->as.binary_expr.op;
        while (lt && lt->kind == TYPE_COMPTIME) lt = lt->element_type;
        while (rt && rt->kind == TYPE_COMPTIME) rt = rt->element_type;
        bool lp = lt && lt->kind == TYPE_POINTER, rp = rt && rt->kind == TYPE_POINTER;
        if ((op == TOKEN_PLUS || op == TOKEN_MINUS) && lt && rt && (lp || rp) && !(op == TOKEN_PLUS && lp && rp)) {
            const char *why = NULL; char tb[128] = "", ob[128] = "";
            Type *pt = lp ? lt : rt, *other = lp ? rt : lt, *el = resolve_type_alias(pt->element_type);
            type_describe(pt, tb, sizeof tb); type_describe(other, ob, sizeof ob);
            if (el && el->kind == TYPE_ARRAY) why = "steps over whole arrays: step from an element, `&a[0] + n`";
            else if (lp && rp && !types_equal_exact(lt->element_type, rt->element_type)) why = "is subtracted only from a pointer of its own type";
            else if (lp && rp && sema_zero_size(el, 0)) why = "points to a type of size 0, so no number of elements lies between two of them";
            else if (!(lp && rp) && !is_integer_type(other)) why = "moves by an integer";
            else if (!lp && op == TOKEN_MINUS) why = "is not subtracted from a number";
            if (why) {
                fprintf(stderr, "[E012] Error Ln %li, Col %li: `%s` of '%s' and '%s': a pointer %s.\n", (long)e->line, (long)e->col,
                        token_kind_to_str(op), lp ? tb : ob, lp ? ob : tb, why);
                diagnostic_show_line(e->line, e->col);
                exit(1);
            }
            if (lp && rp && !sema_in_unsafe_block && sema_walk_phase) {
                fprintf(stderr, "[E060] Error Ln %li, Col %li: the difference of two pointers outside an `unsafe` block: it is a number "
                        "of elements only where both point into one object, which nothing here shows.\n", (long)e->line, (long)e->col);
                diagnostic_show_line(e->line, e->col);
                exit(1);
            }
            e->type = lp && rp ? type_simple(sema_arena, id(sema_arena, 5, "isize")) : pt;
            break;
        }
        // SIMD: an elementwise op on vectors yields a vector of the same shape (a
        // comparison yields a same-width lane mask). Take the vector operand's
        // type so an inline `d == s` is itself a Vec(N,u8) that can feed
        // @movemask. Vector arithmetic is inherently lane-wise wrapping, so this
        // also (correctly) bypasses the scalar overflow check below.
        {
            Type *ltv = lt, *rtv = rt;
            while (ltv && ltv->kind == TYPE_COMPTIME) ltv = ltv->element_type;
            while (rtv && rtv->kind == TYPE_COMPTIME) rtv = rtv->element_type;
            Type *vt = (ltv && ltv->kind == TYPE_VECTOR) ? ltv
                     : (rtv && rtv->kind == TYPE_VECTOR) ? rtv : NULL;
            // ★ TWO VECTOR OPERANDS HAVE ONE TYPE (uw1). The result is typed as one of them and
            // the C applies the operator to both as they are: `@splat(i32x4, 7) / @splat(u32x4,
            // 3)` gave C that gcc refuses, as does every mix of lane widths, and the mixes it
            // takes (one width, the other signedness) are not all the same operation: `u32x4 /
            // @splat(i32x4, -1)` gave 0 natively and 4294967290 interpreted. A shift's amount is
            // not a lane value (spec 07): it may have the other signedness, as many lanes of the
            // same width, which gcc takes and whose amounts [0, w-1] are the same values in both.
            // A comparison's operands too (uw1c): `u8x16 == u32x16` gave C that gcc refuses, and
            // `i32x4 < u32x4` compared -1 with 1 as unsigned natively, by value interpreted. Its
            // result is the lanes' mask (below).
            if (ltv && rtv && ltv->kind == TYPE_VECTOR && rtv->kind == TYPE_VECTOR) {
                bool shift = op == TOKEN_SHIFT_LEFT || op == TOKEN_SHIFT_LEFT_PERCENT || op == TOKEN_SHIFT_RIGHT;
                int lb = 0, rb = 0; bool ls = false, rs = false;
                bool li = parse_iN_uN(ltv->element_type, &lb, &ls), ri = parse_iN_uN(rtv->element_type, &rb, &rs);
                bool same = ltv->array_len == rtv->array_len &&
                            (li && ri ? lb == rb && (shift || ls == rs)
                                      : !li && !ri && types_equal_exact(ltv->element_type, rtv->element_type));
                if (!same) {
                    char ld[128] = "?", rd[128] = "?";
                    type_describe(ltv, ld, sizeof ld); type_describe(rtv, rd, sizeof rd);
                    fprintf(stderr, "[E012] Error Ln %li, Col %li: %s, and here they are '%s' and '%s'.\n",
                            (long)e->line, (long)e->col,
                            shift ? "a shift's amount vector must have as many lanes as the vector it shifts, "
                                    "of the same width"
                          : is_comparison_op(op) ? "the two vector operands of a comparison must have the same "
                                                   "vector type"
                                  : "the two vector operands of an arithmetic or bitwise operator must have the "
                                    "same vector type", ld, rd);
                    diagnostic_show_line(e->line, e->col);
                    exit(1);
                }
            }
            if (vt) {
                sema_check_integer_operator(e, vt, NULL);
                if (vt->element_type && is_float_type(vt->element_type))     // `v * 2.0`, `v < 2.5`
                    sema_float_literal_as(vt == ltv ? e->as.binary_expr.right : e->as.binary_expr.left, vt->element_type);
                // The other operand, when it is not a vector, becomes lanes of vt (uw1e): a scalar
                // is in every lane.
                Expr *oe = vt == ltv ? e->as.binary_expr.right : e->as.binary_expr.left;
                Type *ot = vt == ltv ? rtv : ltv;
                if (oe && ot && ot->kind != TYPE_VECTOR) {
                    if (oe->kind != EXPR_ARRAY_LITERAL) sema_check_lane(oe, vt);     // a literal's: below (vz1)
                }
                { Expr *lit = vt == ltv ? e->as.binary_expr.right : e->as.binary_expr.left;      // `v + [1, 1, 1, 1]` (vz1)
                  if (sema_walk_phase && lit && lit->kind == EXPR_ARRAY_LITERAL)
                      check_conversion(lit->type, vt, range_unknown(), lit, lit->line ? lit->line : e->line,
                                       lit->line ? lit->col : e->col, "operand of", token_kind_to_str(op)); }
                // A comparison of FLOAT lanes is a mask of INTEGER lanes of the same width
                // (an f32x4 comparison is an i32x4, all ones where it held): a float with every
                // bit set is a NaN, not a mask. Typed as the float vector, the mask's slot was
                // `float` lanes while the comparison produced `int` ones, and gcc refused the C.
                if (is_comparison_op(op) && vt->element_type && is_float_type(vt->element_type)) {
                    bool wide = memcmp(vt->element_type->base_type->name, "f64", 3) == 0;
                    e->type = type_vector(sema_arena, vt->array_len,
                                          type_simple(sema_arena, id(sema_arena, 3, wide ? "i64" : "i32")));
                    break;
                }
                e->type = vt; break;
            }
        }
    }




    // `==` / `!=` on a struct, an array or a plain enum (eq1): defined where every field is
    // comparable, refused with the field that is not; the result is a bool.
    if (sema_agg_eq(e)) { e->type = get_builtin_bool_type(); break; }
    // A union is not compared (below), and is told how to ask what it holds.
    {
        TokenKind op = e->as.binary_expr.op;
        if (op == TOKEN_EQUAL_EQUAL || op == TOKEN_BANG_EQUAL) {
            Type *lt = e->as.binary_expr.left->type;
            // Check if either side is a struct type
            if (lt && lt->kind == TYPE_SIMPLE && lt->base_type) {
                char lbuf[256];
                int ll = lt->base_type->length < 255 ? lt->base_type->length : 255;
                memcpy(lbuf, lt->base_type->name, ll);
                lbuf[ll] = '\0';
                Symbol *lsym = sema_lookup(lbuf);
                if (lsym && lsym->decl && lsym->decl->kind == DECL_ENUM && lsym->decl->as.enum_decl.is_union) {
                    // A union, as written (its synthesized name is the compiler's), and the test that
                    // applies to it (I.103: `NotFound == 0` compared the niche).
                    char ub[256]; type_describe(lt, ub, sizeof ub);
                    fprintf(stderr, "[E012] Error Ln %li, Col %li: cannot use '%s' on the union '%s'. "
                            "Match it with `case` instead.\n", (long)e->line, (long)e->col,
                            op == TOKEN_EQUAL_EQUAL ? "==" : "!=", ub);
                    diagnostic_show_line(e->line, e->col);
                    exit(1);
                }
                if (lsym && lsym->decl && (lsym->decl->kind == DECL_STRUCT || lsym->decl->kind == DECL_ENUM)) {
                    fprintf(stderr, "[E012] Error Ln %li, Col %li: cannot use '%s' on struct/enum type '%s'. "
                            "Implement an 'equals' method and use it instead.\n",
                            (long)e->line, (long)e->col,
                            op == TOKEN_EQUAL_EQUAL ? "==" : "!=", lbuf);
                    diagnostic_show_line(e->line, e->col);
                    exit(1);
                }
            }
        }
    }

    {
        TokenKind bop = e->as.binary_expr.op;
        // Reject any operator on nominal aggregates (struct/enum). The ==/!=
        // case is handled just above with a tailored message; everything else
        // (arithmetic, bitwise, shift, relational) has no meaning on an
        // aggregate and would silently default the result to i32 and emit
        // broken C (`a + b` on two structs). Users must implement a method.
        {
            Type *alt = e->as.binary_expr.left->type;
            Type *art = e->as.binary_expr.right->type;
            bool l_agg = is_nominal_aggregate(alt) ||
                         (alt && (alt->kind == TYPE_ARRAY || alt->kind == TYPE_SLICE));
            bool r_agg = is_nominal_aggregate(art) ||
                         (art && (art->kind == TYPE_ARRAY || art->kind == TYPE_SLICE));
            if (l_agg || r_agg) {
                // Exception: slice/string ==/!= against a string LITERAL is a
                // content comparison lowered to a length check + memcmp in codegen.
                bool eqop = (bop == TOKEN_EQUAL_EQUAL || bop == TOKEN_BANG_EQUAL);
                bool str_lit_cmp = eqop &&
                    (e->as.binary_expr.left->kind == EXPR_STRING ||
                     e->as.binary_expr.right->kind == EXPR_STRING);
                // A UNION is not compared and has no arithmetic: what it holds is asked by testing
                // it (I.129). A union on the LEFT of `==` is refused above with this wording; on the
                // right (`none == r`) it was told to write an `equals` helper.
                if (!str_lit_cmp && (type_is_union(alt) || type_is_union(art))) {
                    char tb[128]; type_describe(type_is_union(alt) ? alt : art, tb, sizeof tb);
                    if (eqop)
                        fprintf(stderr, "[E012] Error Ln %li, Col %li: cannot use '%s' on the union '%s'. "
                                "Match it with `case` instead.\n",
                                (long)e->line, (long)e->col, token_kind_to_str(bop), tb);
                    else
                        fprintf(stderr, "[E012] Error Ln %li, Col %li: operator '%s' is not defined on the "
                                "union '%s': it may hold a marker. Test it (`if x { ... }`) or match it "
                                "(`case x { ... }`), and use the value there.\n",
                                (long)e->line, (long)e->col, token_kind_to_str(bop), tb);
                    diagnostic_show_line(e->line, e->col);
                    exit(1);
                }
                if (!str_lit_cmp) {
                    const char *what = (is_nominal_aggregate(alt) || is_nominal_aggregate(art))
                                       ? "struct/enum" : "array/slice";
                    // ★ TELL THE TRUTH ABOUT THE SHAPE IN FRONT OF YOU. `a i32[4] >= 0 and <= 1000`
                    // reaches here as an ordinary comparison, and "implement a method instead" is
                    // advice for a different mistake entirely — the programmer is trying to bound the
                    // ELEMENTS, which the language cannot express. Saying so is worth more than a
                    // hint that cannot be followed.
                    bool elem_refine_attempt =
                        !eqop && (alt && (alt->kind == TYPE_ARRAY || alt->kind == TYPE_SLICE)) &&
                        e->as.binary_expr.right &&
                        e->as.binary_expr.right->kind == EXPR_LITERAL;
                    fprintf(stderr, "[E012] Error Ln %li, Col %li: operator '%s' is not "
                        "defined on %s types%s.%s\n",
                        (long)e->line, (long)e->col, token_kind_to_str(bop), what,
                        eqop ? " (compare a slice against a string literal, or write a helper)" : "",
                        elem_refine_attempt
                          ? "\n       A refinement here would bound the ARRAY, and there is no element"
                            "\n       refinement: write the bound on the element TYPE (`a u8[64]`, or a"
                            "\n       refined alias) or check the values where they are produced."
                          : " Implement a method instead.");
                    diagnostic_show_line(e->line, e->col);
                    exit(1);
                }
            }
        }
        bool is_cmp = (bop == TOKEN_EQUAL_EQUAL || bop == TOKEN_BANG_EQUAL ||
            bop == TOKEN_ANGLE_BRACKET_LEFT || bop == TOKEN_ANGLE_BRACKET_LEFT_EQUAL ||
            bop == TOKEN_ANGLE_BRACKET_RIGHT || bop == TOKEN_ANGLE_BRACKET_RIGHT_EQUAL);
        if (is_cmp) {
            sema_exact_operand(e->as.binary_expr.left);      // Phase 7: the operands are exact
            sema_exact_operand(e->as.binary_expr.right);
            sema_float_literal_operand(e->as.binary_expr.left, e->as.binary_expr.right);
            check_comparison_operands(e->as.binary_expr.left->type,
                e->as.binary_expr.right->type, e->as.binary_expr.left,
                e->as.binary_expr.right, token_kind_to_str(bop), e->line, e->col);
        }
        if (bop == TOKEN_KEYWORD_AND || bop == TOKEN_KEYWORD_OR) {
            // spec 08: the operands of `and` and `or` shall have type bool, inside `unsafe` too
            // (it licenses memory operations, not implicit conversions; no corpus program used it).
            for (int side = 0; side < 2; side++) {
                Expr *o = side ? e->as.binary_expr.right : e->as.binary_expr.left;
                if (o && o->type && !is_bool_type(o->type)) {
                    char tb[128]; type_describe(o->type, tb, sizeof tb);
                    fprintf(stderr, "[E012] Error Ln %li, Col %li: an operand of `%s` has type '%s', not `bool` "
                            "(spec 08) — compare it: `n != 0`.\n", (long)o->line, (long)o->col,
                            bop == TOKEN_KEYWORD_AND ? "and" : "or", tb);
                    diagnostic_show_line(o->line, o->col);
                    exit(1);
                }
            }
        }
        if (is_cmp || bop == TOKEN_KEYWORD_AND || bop == TOKEN_KEYWORD_OR) {
            e->type = get_builtin_bool_type();
        } else if (is_bool_type(e->as.binary_expr.left->type) || is_bool_type(e->as.binary_expr.right->type)) {
            // Arithmetic — and bitwise, whose operands spec 08 requires to be integers — on a
            // boolean is an implicit bool→integer conversion (spec 07). `and` / `or` are the
            // boolean operators. Inside `unsafe` this silently TYPED the bool as an i32: the
            // type checker performing the conversion spec 07 forbids, in a block whose licence
            // is memory. No corpus program relied on it (Handwriting, M11).
            {
                fprintf(stderr, "[E012] Error Ln %li, Col %li: `%s` on a `bool` operand — a boolean is not an "
                        "integer (spec 07); use `and` / `or`, or convert explicitly: `(a < b) as i32`.\n",
                        (long)e->line, (long)e->col, token_kind_to_str(bop));
                diagnostic_show_line(e->line, e->col);
                exit(1);
            }
        } else {
            Type *lat = e->as.binary_expr.left->type, *rat = e->as.binary_expr.right->type;   // as written: with bounds
            Type *lt = sema_operand_type(lat), *rt = sema_operand_type(rat);
            // spec 08: bitwise operators take integers, and `%` is defined on integers only. On
            // an f64 both were accepted: `a & a` emitted C that gcc rejects, and `a % b` was
            // refused only as a division whose divisor might be zero (E015), not for what it is.
            sema_check_integer_operator(e, lt, rt);
            // Q-002 simplified (post Phase 4 rollback): result type follows
            // Sprint 10 widening — max(rank(lt), rank(rt)). Wrap/sat ops
            // keep the LHS type unchanged (the operation bounds the result
            // to that type). Overflow on plain ops is caught at the
            // assignment boundary by Phase 5 (E086).
            TokenKind aop = e->as.binary_expr.op;
            // Ops with an EXPLICIT overflow policy keep the operand type (they do
            // not Path-F-widen): wrapping (%), saturating (|), and checked (?).
            bool is_wrap_or_sat = (aop == TOKEN_PLUS_PERCENT  || aop == TOKEN_MINUS_PERCENT
                                || aop == TOKEN_ASTERISK_PERCENT || aop == TOKEN_PLUS_PIPE
                                || aop == TOKEN_MINUS_PIPE || aop == TOKEN_ASTERISK_PIPE
                                || aop == TOKEN_PLUS_QUESTION || aop == TOKEN_MINUS_QUESTION
                                || aop == TOKEN_ASTERISK_QUESTION
                                || aop == TOKEN_SLASH_PERCENT || aop == TOKEN_SLASH_PIPE
                                || aop == TOKEN_SHIFT_LEFT_PERCENT);
            if (is_wrap_or_sat && lt && is_integer_type(lt)) {
                // I.56: the operation has ONE integer type, the operands'. It took the LEFT one, so
                // a literal on the left made it an i32: `100 +% x` on an i64 wrapped at 2^32 (79,
                // not -9223372036854775729) and `100 +| x` on a u32 clamped at 2147483647, while the
                // C and the interpreter agreed (the IR was typed wrong, so no oracle over it could
                // see it). And of two typed operands the left won and the right was truncated in
                // silence, so `a +| b` and `b +| a` differed. Now (spec 07): a literal or plain
                // arithmetic takes the other operand's type, on either side; of two stated types,
                // the one that holds every value of the other; neither is E012. A shift's amount is
                // a count, not an operand.
                Expr *le = e->as.binary_expr.left, *re = e->as.binary_expr.right;
                Type *opty = lt;
                if (aop != TOKEN_SHIFT_LEFT_PERCENT && rt && is_integer_type(resolve_type_alias(rt))) {
                    // A literal, or plain arithmetic whose wide type the compiler chose, takes the
                    // other operand's type, and the policy applies to its exact value: `s +% x * y`
                    // on i32s wraps in i32 although `x * y` is an i64. Of two stated types, the one
                    // that holds every value of the other; neither is E012.
                    bool lfree = sema_int_literal_operand(le), rfree = sema_int_literal_operand(re);
                    if (!lfree && !rfree) { lfree = sema_widened_operand(le); rfree = sema_widened_operand(re); }
                    int lb = 0, rb = 0; bool ls = false, rs = false;
                    if (lfree && !rfree) opty = rt;
                    else if (!lfree && !rfree && sema_int_shape(lt, &lb, &ls) && sema_int_shape(rt, &rb, &rs) &&
                             (lb != rb || ls != rs)) {
                        if (sema_int_shape_holds(lb, ls, rb, rs)) opty = lt;
                        else if (sema_int_shape_holds(rb, rs, lb, ls)) opty = rt;
                        else {
                            char ta[128], tb[128]; type_describe(lt, ta, sizeof ta); type_describe(rt, tb, sizeof tb);
                            const char *os = token_kind_to_str(aop);
                            fprintf(stderr, "[E012] Error Ln %li, Col %li: `%s` takes its operands in one integer type, "
                                    "and of `%s` and `%s` neither holds every value of the other: convert one, e.g. "
                                    "`(a as %s) %s b`.\n", (long)e->line, (long)e->col, os, ta, tb, tb, os);
                            diagnostic_show_line(e->line, e->col);
                            exit(1);
                        }
                    }
                }
                e->type = sema_unbounded(opty);                   // `x -% 7` is not in x's bounds (wi1)
                // Q1: a checked op (`+?`/`-?`/`*?`) must be handled inline by `else`
                // — a bare one would abort implicitly, and abort is explicit-only.
                // The enclosing `else` sets checked_ok before this runs.
                if (sema_walk_phase && !e->checked_ok &&
                    (aop == TOKEN_PLUS_QUESTION || aop == TOKEN_MINUS_QUESTION || aop == TOKEN_ASTERISK_QUESTION)) {
                    fprintf(stderr, "[E067] Error Ln %li, Col %li: a checked operator (`+?`/`-?`/`*?`) must be "
                            "handled with `else` — e.g. `a +? b else panic(\"overflow\")` or `else <fallback>`. "
                            "A bare checked op has no overflow policy.\n", (long)e->line, (long)e->col);
                    diagnostic_show_line(e->line, e->col);
                    exit(1);
                }
            } else if (lt && rt && is_integer_type(lt) && is_integer_type(rt)) {
                // F3.5 Path-F: +,-,* widen to a type that holds the result (no
                // op-level overflow); other ops (/, %, &, |, ^, <<, >>) keep the
                // max-operand rule (their result already fits the wider operand).
                if (aop == TOKEN_SLASH) {
                    e->type = path_f_result_type(lt, rt, aop);   // signed: one bit wider
                } else if (aop == TOKEN_PLUS || aop == TOKEN_MINUS || aop == TOKEN_ASTERISK) {
                    e->type = path_f_result_type(lt, rt, aop);
                    if (e->exact) {      // a comparison's operand made this exact (sema_exact_type)
                        Type *xt = sema_exact_binop(e, lt, rt);
                        if (xt && sema_is_wide(xt)) e->type = xt;
                    }
                    // Keystone rung 2: propagate the interval through +,-,* by
                    // interval arithmetic on the operands' intervals, so the result
                    // carries a tight on-type range for the next boundary. On a copy: past 64
                    // bits Path-F returns an OPERAND's type, the interned `u64` itself, and
                    // `y * 0` wrote the interval [0, 0] on every u64 of the program (mg1).
                    // Not for a WIDE result (Phase 7): Range is int64 and saturates, so `u64 * u64`
                    // would be stated as at most i64::MAX, a false bound on its u128.
                    Refinement li = type_interval(lat), ri = type_interval(rat);
                    if (li.known && ri.known && e->type && !e->type->refine.known && !sema_is_wide(e->type)) {
                        Range a = range_make(li.lo, li.hi), b = range_make(ri.lo, ri.hi);
                        Range res = (aop == TOKEN_PLUS)  ? range_add(a, b)
                                  : (aop == TOKEN_MINUS) ? range_sub(a, b)
                                                         : range_mul(a, b);
                        if (res.known) {
                            Type *iv = arena_push_aligned(sema_arena, Type);
                            *iv = *e->type;
                            iv->refine.known = true; iv->refine.lo = res.min; iv->refine.hi = res.max;
                            e->type = iv;
                        }
                    }
                } else if (aop == TOKEN_SHIFT_LEFT || aop == TOKEN_SHIFT_RIGHT) {
                    // ★ A SHIFT HAS ITS LEFT OPERAND'S TYPE (spec 08, bitwise operators), whatever
                    // the amount's. It took the WIDER operand's, the rule for & | ^, so an i8 `x`
                    // shifted by a u32 `k` was computed as a u32: -3 << 3 was 4294967272, not
                    // -24, and the interpreter and the C agreed on the wrong value. The amount
                    // only counts positions.
                    e->type = sema_unbounded(lt);
                    // ★ ...and a LITERAL shifted left by a constant is typed by its VALUE, as a
                    // constant sum already is (`200 + 100` is an i33). `1 << 40` shifted an i32
                    // literal by 40 and was refused wherever it was a value (E086), while a module
                    // assert, whose evaluator computes over the integers, accepted
                    // `(1 << 40) == 1099511627776`: one expression, two meanings (Handwriting's M1,
                    // plan I.20). The literal and the shift take the narrowest of i64 and u64 that
                    // holds the value, so `1 << 40` is an i64 2^40 in an assert and in code alike.
                    Expr *L = e->as.binary_expr.left, *R = e->as.binary_expr.right;
                    bool lay = false; __int128 lv = 0, rv = 0; int lbits = 0; bool lsgn = false;
                    if (aop == TOKEN_SHIFT_LEFT && L && L->kind == EXPR_LITERAL && !L->as.literal_expr.is_bool
                        && R && sa_is_const(R, &lay) && !lay && sa_eval(R, &rv) && rv >= 0 && rv < 64
                        && sa_eval(L, &lv) && lv >= 0 && parse_iN_uN(lt, &lbits, &lsgn) && lbits >= 1 && lbits <= 64) {
                        __int128 v = lv << (int)rv;
                        __int128 tmax = lsgn ? (((__int128)1 << (lbits - 1)) - 1) : ((((__int128)1) << lbits) - 1);
                        if (v > tmax && v <= (__int128)UINT64_MAX) {
                            Type *base = v <= (__int128)INT64_MAX ? get_builtin_i64_type() : sa_u64_type();
                            Type *lt2 = arena_push_aligned(sema_arena, Type); *lt2 = *base;
                            lt2->refine.known = true; lt2->refine.lo = (int64_t)lv; lt2->refine.hi = (int64_t)lv;
                            L->type = lt2;
                            Type *et = arena_push_aligned(sema_arena, Type); *et = *base;
                            if (v <= (__int128)INT64_MAX) { et->refine.known = true; et->refine.lo = et->refine.hi = (int64_t)v; }
                            e->type = et;
                        }
                    }
                } else if (aop == TOKEN_PERCENT) {
                    e->type = quotient_integer_type(lt, rt);
                } else {
                    // the bounds of the types as written (an alias's too), or a constant's value (wi1)
                    bool nn[2];
                    for (int k = 0; k < 2; k++) {
                        Expr *o = k ? e->as.binary_expr.right : e->as.binary_expr.left;
                        Refinement iv = type_interval(k ? rat : lat);
                        bool lay = false; __int128 cv = -1;
                        nn[k] = (iv.known && iv.lo >= 0) || (sa_is_const(o, &lay) && !lay && sa_eval(o, &cv) && cv >= 0);
                    }
                    e->type = common_integer_type(lt, rt, nn[0], nn[1]);
                }
            } else {
                bool l_flt = lt && is_float_type(lt), r_flt = rt && is_float_type(rt);
                bool l_int = lt && is_integer_type(lt), r_int = rt && is_integer_type(rt);
                if ((l_flt && r_int) || (l_int && r_flt)) {
                    // float <op> int: the integer side must be a literal (which
                    // promotes to the float type); a typed integer operand needs
                    // an explicit `as` cast. Without this the result mis-typed as
                    // the integer, silently truncating (e.g. `x += f` desugars to
                    // `x = x + f`, hiding the float->int loss at the boundary).
                    Expr *int_side = l_int ? e->as.binary_expr.left : e->as.binary_expr.right;
                    if (int_side && int_side->kind == EXPR_LITERAL) {
                        e->type = l_flt ? lt : rt;
                    } else {
                        fprintf(stderr, "[E012] Error Ln %li, Col %li: mixed float/integer "
                            "arithmetic requires an explicit 'as' cast.\n",
                            (long)e->line, (long)e->col);
                        diagnostic_show_line(e->line, e->col);
                        exit(1);
                    }
                } else if (l_flt && r_flt) {
                    // ★ BOTH FLOATS (I.161). The result took the LEFT operand's type, so `x * 2.0` on
                    // an f32 was f32 and `2.0 * x` was f64, and `a * b` with a an f32 and b an f64
                    // was typed f32: the f64 narrowed silently. A float literal takes the other
                    // side's type, as an integer literal does (and is retyped, so an f32 constant
                    // rounds as one); otherwise f32 meets f64 in f64, which holds every f32.
                    Expr *le = e->as.binary_expr.left, *re = e->as.binary_expr.right;
                    while (le && le->kind == EXPR_UNARY && le->as.unary_expr.op == TOKEN_MINUS) le = le->as.unary_expr.right;
                    while (re && re->kind == EXPR_UNARY && re->as.unary_expr.op == TOKEN_MINUS) re = re->as.unary_expr.right;
                    bool llit = le && le->kind == EXPR_FLOAT_LITERAL, rlit = re && re->kind == EXPR_FLOAT_LITERAL;
                    bool l32 = memcmp(resolve_type_alias(lt)->base_type->name, "f32", 3) == 0;
                    bool r32 = memcmp(resolve_type_alias(rt)->base_type->name, "f32", 3) == 0;
                    if (llit && !rlit)      { e->type = rt; sema_float_literal_as(e->as.binary_expr.left, rt); }
                    else if (rlit && !llit) { e->type = lt; sema_float_literal_as(e->as.binary_expr.right, lt); }
                    else if (l32 && !r32)   e->type = rt;
                    else                    e->type = lt;
                } else if (l_flt || r_flt) {
                    e->type = l_flt ? lt : rt;
                } else {
                    // An operand that is no number has no arithmetic. `1 + p` on a pointer was typed i32 here, a
                    // guess that cut the value, and `g + 1` on a function was one too.
                    Type *no = lt && !l_int ? lat : rt && !r_int ? rat : NULL;
                    if (no) {
                        Expr *oe = no == lat ? e->as.binary_expr.left : e->as.binary_expr.right;
                        char tb[128]; type_describe(no, tb, sizeof tb);
                        fprintf(stderr, "[E012] Error Ln %li, Col %li: `%s` takes numbers, and this operand is '%s'.\n",
                                (long)(oe->line ? oe->line : e->line), (long)(oe->line ? oe->col : e->col),
                                token_kind_to_str(aop), tb);
                        diagnostic_show_line(oe->line ? oe->line : e->line, oe->line ? oe->col : e->col);
                        exit(1);
                    }
                    e->type = l_int ? lt : (r_int ? rt : get_builtin_i32_type());
                }
            }
        }
    }
    // Overflow prove-or-reject: a plain +, -, * on integers must have a result
    // that provably fits its own type. Wrapping (+%,-%,*%) and saturating
    // (+|,-|,*|) ops define their overflow (their range is already clamped to
    // the type), so they are exempt; `unsafe` does not (uw1). This makes "no silent
    // overflow" the default instead of only checking assignment boundaries —
    // `if a + b > 0` is caught here even with no assignment.
    {
        TokenKind aop2 = e->as.binary_expr.op;
        if ((aop2 == TOKEN_PLUS || aop2 == TOKEN_MINUS || aop2 == TOKEN_ASTERISK) &&
            sema_walk_phase && sema_ranges &&
            e->type && is_integer_type(e->type)) {
            // C integer promotion: operands narrower than int (i8/i16/u8/u16) are
            // promoted to int for the operation. So the op is computed in `int`,
            // and it must be checked against the INT range — NOT skipped. u16*u16
            // (65535*65535 = 4.29e9) overflows int and is UB even though nothing
            // is stored back to a u16 (the store, if any, is caught separately at
            // the boundary). Checking narrow results against i32 both catches that
            // UB and stays a no-op for u8+u8 (fits int; its narrow store is caught
            // at the assignment boundary). i32/u32 and wider check against self.
            // Wide multiplication soundness: range_mul saturates the i64 product,
            // so a genuinely-overflowing wide multiply (u32*u32 up to ~1.8e19)
            // saturates into check_value_fits_type's fail-open window and is
            // MISSED (silent unsigned wrap). Compute the exact product range in
            // 128-bit and check it directly. (i32*i32 is already caught by the
            // i64 range, so this only adds the wide/unsigned cases.)
            if (aop2 == TOKEN_ASTERISK && !e->idx2d_ovf_ok) {
                Range lrg = sema_eval_range(e->as.binary_expr.left, sema_ranges);
                Range rrg = sema_eval_range(e->as.binary_expr.right, sema_ranges);
                // The legacy wide/unsigned product check is DELETED: the sovereign engine refuses
                // both shapes (`u32` 1e5*1e5 and the `u64` 5e9*5e9 case this block was added for),
                // verified with each before removal.
                (void)lrg; (void)rrg;
            }
        }
    }
    break;

  case EXPR_UNARY:
    sema_infer_expr(e->as.unary_expr.right);
    if (e->as.unary_expr.op == TOKEN_ASTERISK) {
        // Dereference
        if (!e->as.unary_expr.right || !e->as.unary_expr.right->type) {
             // If operands are broken, we can't check
             // sema_resolve should have caught typical errors, but to be safe:
             // e->type = get_builtin_i32_type(); // fallback
             // return;
             // Actually let's exit to be consistent with previous panic
             fprintf(stderr, "internal error: deref operand untyped\n");
             exit(70);                          // an internal error, not a refused program
        }
        
        Type *t = e->as.unary_expr.right->type;
        while (t && t->kind == TYPE_COMPTIME) {
            t = t->element_type;
        }
        
        if (t->kind == TYPE_POINTER) {
            e->type = t->element_type;
            if (!sema_in_unsafe_block) {
                fprintf(stderr, "[E060] Error Ln %li, Col %li: dereference of a raw pointer outside an `unsafe` block.\n",
                        (long)e->line, (long)e->col);
                exit(1);
            }
        } else {
            // ★ ONLY A POINTER IS DEREFERENCED (I.123). This typed any other operand `i32` and went
            // on: inside `unsafe`, `x = *true` compiled to a `void` C variable that gcc refused,
            // and so did `*[1, 2]`, `*main`, `**5` and `*"ab"` (Secondary Compiler Worker).
            // `unsafe` licenses memory operations, not a dereference of something that is not an
            // address.
            char tb[128]; type_describe(e->as.unary_expr.right->type, tb, sizeof tb);
            fprintf(stderr, "[E012] Error Ln %li, Col %li: `*` dereferences a pointer, and its operand "
                    "is '%s'.\n", (long)e->line, (long)e->col, tb);
            diagnostic_show_line(e->line, e->col);
            exit(1);
        }
    } else {
        e->type = get_builtin_i32_type();
        if (e->as.unary_expr.op == TOKEN_CONTRACT_OLD) {          // `old e` has e's type: `old c.n +% 1` wraps in c.n's
            if (e->as.unary_expr.right && e->as.unary_expr.right->type) e->type = sema_unwrap_type(e->as.unary_expr.right->type);
            break;
        }
        if (e->as.unary_expr.op == TOKEN_BANG) {                                      // logical not
            e->type = get_builtin_bool_type();
            Expr *o = e->as.unary_expr.right;                  // spec 08: its operand is a bool
            // Inside `unsafe` too: `unsafe` licenses memory operations, not implicit conversions.
            if (o && o->type && !is_bool_type(o->type)) {
                char tb[128]; type_describe(o->type, tb, sizeof tb);
                if (type_is_union(o->type))      // `if !r` was told `n == 0`, itself refused (I.129)
                    fprintf(stderr, "[E012] Error Ln %li, Col %li: `!` applied to the union '%s', not "
                            "`bool` (spec 08): a union is tested by itself, so its absence is the "
                            "`else` of `if x { ... } else { ... }`, or a `case x { ... }` arm.\n",
                            (long)e->line, (long)e->col, tb);
                else
                fprintf(stderr, "[E012] Error Ln %li, Col %li: `!` applied to '%s', not `bool` (spec 08) — "
                        "compare it: `n == 0`.\n", (long)e->line, (long)e->col, tb);
                diagnostic_show_line(e->line, e->col);
                exit(1);
            }
        }
        // ★ BITWISE COMPLEMENT KEEPS ITS OPERAND'S TYPE. Every non-deref unary landed on
        // i32 here, which is wrong for `~` on any other integer type and wrong in a way
        // that only bites the UNSIGNED ones: `~x` on a uN is (2^N−1)−x, a value of that
        // same uN, but typing it i32 made the range come back NEGATIVE ([−2^31, −1] for a
        // u64 operand), so the narrowing check refused it:
        //     func f(a u64) u64 { return ~a }      // [E086] not provably free of overflow
        // while the identical expression on an iN compiled, because a negative i32 range
        // does fit an i64 slot. The corpus never caught it: bitwise_pass.ln inverts
        // `var a = 12` (signed `int`), and simd_lexer_pass.ln writes
        // `(~@movemask(ws)) & 65535`, where the AND re-bounds the result before anything
        // narrows it. `~` is width-defined, so the operand's type IS the result type.
        //
        // ★ AND SO DOES UNARY MINUS, where the same i32 default was not a false rejection
        // but a silent MISCOMPILE. `func neg(a i64) i64 { return -a }` emitted
        //     int32_t v1;  v1 = -v0;  return v1;
        // so the 64-bit negation was TRUNCATED to 32 bits and sign-extended back:
        // neg(5000000000) returned -705032704 instead of -5000000000, with no diagnostic.
        // The narrow types escaped it only by accident, because the negation-overflow
        // check below refuses `-x` on an iN with N < 32 before codegen ever runs.
        //
        // ★ A FLOAT TOO, for minus (I.154). The float operand fell to the same i32 default, so
        // `x f64 = -y` was E012 "implicit conversion between float and integer" and `y * -1.5`
        // was E012 "mixed float/integer arithmetic", while `0.0 - y` compiled: negating a float
        // could only be spelled as a subtraction.
        //
        // ★ AND ANY OTHER OPERAND IS REFUSED, as `*` refuses a non-pointer. It was typed i32 and
        // went on: `-b` and `~b` on a bool compiled, `~y` on an f64 or an f32x4 emitted C that gcc
        // refused ("wrong type argument to bit-complement"), and so did `-p` on a pointer inside
        // `unsafe`; outside it, `-p`, `-s` on a slice and `-c` on an enum met E086 only because
        // their ranges happened not to fit the i32. `~` complements an integer (spec 08: the
        // operands of the bitwise operators are integers); `-` negates a number.
        if (e->as.unary_expr.op == TOKEN_TILDE || e->as.unary_expr.op == TOKEN_MINUS) {
            bool tilde = e->as.unary_expr.op == TOKEN_TILDE;
            Type *ot = e->as.unary_expr.right ? e->as.unary_expr.right->type : NULL;
            while (ot && ot->kind == TYPE_COMPTIME) ot = ot->element_type;
            Type *rt = resolve_type_alias(ot), *el = rt && rt->kind == TYPE_VECTOR ? rt->element_type : rt;
            if (ot) {
                if (is_integer_type(el) || (!tilde && is_float_type(el))) e->type = sema_unbounded(sema_operand_type(ot));   // `~x` is not in x's bounds, nor `-2` in 2's
                else {
                    char tb[128]; type_describe(e->as.unary_expr.right->type, tb, sizeof tb);
                    fprintf(stderr, "[E012] Error Ln %li, Col %li: %s, and its operand is '%s'.\n",
                            (long)e->line, (long)e->col,
                            tilde ? "`~` complements an integer" : "`-` negates a number", tb);
                    diagnostic_show_line(e->line, e->col);
                    exit(1);
                }
            }
        }
        // Unary negation overflow (`-x` at the type minimum) is the IR analyses' obligation, as
        // every overflow is since the front end's analysis was deleted: nothing is checked here.
    }
    break;

  case EXPR_STRING: {
    // A compile-time fixed-length slice (string literal)
    size_t L = (size_t)e->as.string_expr.length;

    // element type = u8
    Type *elem = get_builtin_u8_type();

    // carve out the slice-type in the arena
    Type *slice_ty = arena_push_aligned(sema_arena, Type);
    slice_ty->kind = TYPE_SLICE;
    slice_ty->mode = MODE_SHARED;  // string literals are shared by default
    slice_ty->element_type = elem;

    // A string literal is a SENTINEL-TERMINATED slice of KNOWN length (Zig's
    // `[N:0]u8`): its backing buffer carries a trailing NUL, so `.data` is safe to
    // hand to a C API that scans for it. The compile-time length L lives in
    // array_len.
    slice_ty->has_sentinel       = true;
    slice_ty->array_len          = (isize)L;

    e->type = slice_ty;
    break;
  }

  case EXPR_ARRAY_LITERAL: {
    ExprList *elems = e->as.array_literal_expr.elements;
    if (!elems) {
        fprintf(stderr, "[E100] Error Ln %li, Col %li: empty array literal\n", e->line, e->col);
        diagnostic_show_line(e->line, e->col);
        exit(1);
    }
    Type *elem_type = NULL; ExprList *elem_lits = NULL;
    isize count = 0;
    for (ExprList *el = elems; el; el = el->next) {
        sema_infer_expr(el->expr);
        char nel[24]; snprintf(nel, sizeof nel, "%ld", (long)count + 1);
        sema_join(&elem_type, &elem_lits, el->expr, "array element", nel);
        count++;
    }
    if (sema_is_fixed_array(elem_type)) sema_nested_array_error(e->line, e->col);
    if (sema_is_vector(elem_type)) sema_array_of_vectors_error(e->line, e->col);
    e->type = type_array(sema_arena, elem_type, count);
    break;
  }

  case EXPR_FORALL:
    // a quantifier is a bool; its range and body were typed by resolve, with its variable in scope
    e->type = get_builtin_bool_type();
    break;
  case EXPR_ARRAY_COMPREHENSION: {
    // [ body for idx in start..end ] : T[end-start], T = type of body.
    Expr *body  = e->as.array_comprehension_expr.body;
    Expr *range = e->as.array_comprehension_expr.range;
    sema_infer_expr(body);
    sema_infer_expr(range);
    if (!range || range->kind != EXPR_RANGE) {
        fprintf(stderr, "[E100] Error Ln %li, Col %li: array comprehension requires a range `start..end`\n", e->line, e->col);
        diagnostic_show_line(e->line, e->col); exit(1);
    }
    Expr *lo = range->as.range_expr.start, *hi = range->as.range_expr.end;
    // The bounds give the array its LENGTH, so they are compile-time constants: a literal, or a
    // constant expression (`0..N` with `N usize = 64`), folded to its literal here so that
    // everything downstream reads a literal. Anything else is E137; this was an uncoded
    // "sema error" that a harness grepping for codes could not see (Handwriting's M6).
    {
        bool lay = false; __int128 lv = 0, hv = 0;
        bool ok = lo && hi && sa_is_const(lo, &lay) && sa_is_const(hi, &lay) && !lay
                  && sa_eval(lo, &lv) && sa_eval(hi, &hv)
                  && lv >= INT32_MIN && lv <= INT32_MAX && hv >= INT32_MIN && hv <= INT32_MAX;
        if (!ok) {
            fprintf(stderr, "[E137] Error Ln %li, Col %li: an array comprehension's range bounds give the "
                    "array its length, so they must be compile-time constants\n", e->line, e->col);
            diagnostic_show_line(e->line, e->col); exit(1);
        }
        if (lo->kind != EXPR_LITERAL) { Expr *l = expr_literal(sema_arena, (int64_t)lv); l->type = lo->type; l->line = lo->line; l->col = lo->col; range->as.range_expr.start = lo = l; }
        if (hi->kind != EXPR_LITERAL) { Expr *h = expr_literal(sema_arena, (int64_t)hv); h->type = hi->type; h->line = hi->line; h->col = hi->col; range->as.range_expr.end = hi = h; }
    }
    isize n = (isize)hi->as.literal_expr.value - (isize)lo->as.literal_expr.value;
    if (range->as.range_expr.inclusive) n += 1;
    if (n <= 0) {
        fprintf(stderr, "[E100] Error Ln %li, Col %li: array comprehension length must be positive\n", e->line, e->col);
        diagnostic_show_line(e->line, e->col); exit(1);
    }
    if (sema_is_fixed_array(body->type)) sema_nested_array_error(e->line, e->col);
    if (sema_is_vector(body->type)) sema_array_of_vectors_error(e->line, e->col);
    e->type = type_array(sema_arena, body->type, n);
    break;
  }

  case EXPR_LITERAL: {
    if (e->as.literal_expr.is_bool) { e->type = get_builtin_bool_type(); break; }
    // Keystone: an integer literal carries its exact value as its type's interval
    // ({ν:i32 | ν=k}), so a boundary can prove `k <: Digit` by subsumption without
    // consulting the name-keyed range table. A fresh copy — never mutate the shared
    // builtin. core_identical still sees plain i32 (refinement stripped).
    int64_t lv = (int64_t)e->as.literal_expr.value;
    // ...and the base is chosen by the value, not assumed: a literal outside i32's range is
    // an i64. Without this the refinement below recorded a value its own type cannot hold.
    Type *base = (lv < INT32_MIN || lv > INT32_MAX) ? get_builtin_i64_type()
                                                    : get_builtin_i32_type();
    Type *lt = arena_push_aligned(sema_arena, Type);
    *lt = *base;
    lt->refine.known = true;
    lt->refine.lo = lt->refine.hi = lv;
    e->type = lt;
    break;
  }

  case EXPR_CHAR:
    e->type = get_builtin_u8_type();
    break;

  case EXPR_FLOAT_LITERAL: {
    // Float literals infer to f64
    static Type *f64_ty = NULL;
    if (!f64_ty) {
      Id *id = arena_push_aligned(sema_arena, Id);
      id->name = "f64";
      id->length = 3;
      f64_ty = type_simple(sema_arena, id);
    }
    e->type = f64_ty;
    break;
  }

  case EXPR_RANGE:
    sema_infer_expr(e->as.range_expr.start);
    sema_infer_expr(e->as.range_expr.end);
    // leave e->type NULL if never used
    break;

  case EXPR_INDEX: {
    sema_infer_expr(e->as.index_expr.target);
    // The 2D flat-index overflow exemption (`a[i*w+j]` over `a[h*w]`) lived here to keep the
    // LEGACY overflow check from firing on `i*w`. That check is the IR's now, and it models
    // the same fact itself — so the exemption went with src/sema/bounds.h.
    // Capture and clear the addr-of flag before inferring the index sub-expression
    // so that nested array accesses within the index are NOT treated as addr-of.
    sema_addr_of_context = false;
    sema_infer_expr(e->as.index_expr.index);

    // ★ AN INDEX IS AN INTEGER (xi1), and so is each end of `a[lo..hi]`. Nothing asked: `t[true]` compiled, and a
    // float, an enum, a pointer or a union not yet tested was refused only because its bounds had no proof.
    if (sema_walk_phase && e->as.index_expr.index) {
        Expr *ix = e->as.index_expr.index;
        Expr *ends[2] = { ix->kind == EXPR_RANGE ? ix->as.range_expr.start : ix, ix->kind == EXPR_RANGE ? ix->as.range_expr.end : NULL };
        for (int k = 0; k < 2; k++) {
            Type *xt = ends[k] ? ends[k]->type : NULL;
            while (xt && xt->kind == TYPE_COMPTIME) xt = xt->element_type;
            if (!xt || is_integer_type(xt)) continue;
            char tb[128]; type_describe(xt, tb, sizeof tb);
            long l = (long)(ends[k]->line ? ends[k]->line : e->line), cc = (long)(ends[k]->line ? ends[k]->col : e->col);
            fprintf(stderr, "[E012] Error Ln %li, Col %li: %s is an integer, and this is '%s'%s.\n", l, cc,
                    ix->kind == EXPR_RANGE ? "a slice's bound" : "an index", tb,
                    type_is_union(xt) ? ": it may hold a marker, so test it first (`if x { ... }`)" : "");
            diagnostic_show_line(l, cc);
            exit(1);
        }
    }

    Type *t = sema_unwrap_type(e->as.index_expr.target->type);
    if (!t) {
         // Error or just return?
         break;
    }

    if (t->kind == TYPE_ARRAY || t->kind == TYPE_SLICE) {
        if (e->as.index_expr.index->kind == EXPR_RANGE) {
            // Q-003.B: result type carries size_expr = end - start so that
            // subsequent accesses can be VRA-proven without unsafe.
            Expr *rs = e->as.index_expr.index->as.range_expr.start;
            Expr *re = e->as.index_expr.index->as.range_expr.end;
            Expr *len_expr = expr_binary(sema_arena, TOKEN_MINUS, re, rs);
            e->type = type_sized_array(sema_arena, t->element_type, len_expr, TOKEN_EQUAL_EQUAL);
            if (rs && re &&                        // syntactic (Annex B E087 (1)): stays in the front end; not waived (uw1)
                rs->kind == EXPR_LITERAL && re->kind == EXPR_LITERAL) {
                long long sv = (long long)rs->as.literal_expr.value;
                long long ev = (long long)re->as.literal_expr.value;
                if (sv > ev) {
                    fprintf(stderr,
                        "[E087] Error Ln %li, Col %li: sub-slice start (%lld) is "
                        "greater than end (%lld). Range must satisfy start <= end.\n",
                        (long)e->line, (long)e->col, sv, ev);
                    diagnostic_show_line(e->line, e->col);
                    exit(1);
                }
            }
        } else {
            e->type = t->element_type;
        }
        // STATIC BOUNDS CHECK (only during walk phase)
        if (sema_ranges && sema_walk_phase) {
            // Bounds are the IR's obligation (src/analysis/vra.h). The legacy check that
            // stood here was stood down by `g_vra_suppress_bounds` from 2026-09-17 and its
            // implementation was deleted with src/sema/bounds.h on 2026-09-23.
        }
    } else if (t->kind == TYPE_VECTOR) {
        // SIMD lane access v[i]: result is the element type. The vector has a
        // fixed lane count (array_len); a constant lane outside [0, N) is UB in
        // C, so reject it at compile time.
        e->type = t->element_type;
        Expr *ix = e->as.index_expr.index;
        if (ix && ix->kind == EXPR_LITERAL) {    // inside `unsafe` too (uw1)
            long long li = (long long)ix->as.literal_expr.value;
            if (li < 0 || li >= t->array_len) {
                fprintf(stderr, "[E085] Error Ln %li, Col %li: vector lane %lld is out of "
                        "range for Vec(%ld, ...).\n",
                        (long)e->line, (long)e->col, li, (long)t->array_len);
                diagnostic_show_line(e->line, e->col);
                exit(1);
            }
        }
    } else if (t->kind == TYPE_POINTER) {
        // Pointer indexing syntax `ptr[i]` (unsafe or restricted?)
        // Lain spec says pointers are unsafe. But let's allow indexing if it mimics C.
        // But we have no bounds info.
        e->type = t->element_type;
    } else {
        // ★ This was a printed "sema error" that did NOT stop the compile — the `exit` was commented
        // out — and lowering then indexed a `void*`, C that gcc refuses. (The pointer branch above
        // is unreachable: sema_unwrap_type strips pointers, so `p[i]` on a `*u8` landed here.)
        Type *ot = e->as.index_expr.target->type;
        char tb[96]; type_describe(ot, tb, sizeof tb);
        bool rawp = ot && ot->kind == TYPE_POINTER;
        fprintf(stderr, "[E012] Error Ln %li, Col %li: cannot index a value of type '%s'%s.\n",
                (long)e->line, (long)e->col, tb,
                rawp ? ": a raw pointer has no length. Index an array or a slice, or read through the "
                       "pointer with `*p` (or `@load` inside `unsafe`)" : "");
        diagnostic_show_line(e->line, e->col);
        exit(1);
    }
    break;
  }


  case EXPR_MATCH: {
    sema_infer_expr(e->as.match_expr.value);
    sema_check_case_scrutinee(e->as.match_expr.value, e->line, e->col);
    Type *inferred_type = NULL; ExprList *arm_lits = NULL;
    int n_arm = 0;
    // A union scrutinee's `else` arm holds its value when every marker has an arm, as in a case
    // statement (I.129: here it did not narrow, so `else: r` was a union among integer arms).
    bool else_narrows = union_else_covers_payload_expr(e->as.match_expr.value, e->as.match_expr.cases);
    for (ExprMatchCase *c = e->as.match_expr.cases; c; c = c->next) {
        sema_push_scope();
        NarrowEntry *old_narrows = sema_narrows;
        Expr *mv = e->as.match_expr.value;
        if (else_narrows && c->patterns == NULL &&
            (mv->kind != EXPR_IDENTIFIER ||
             (nr_narrowable(mv) && !nr_expr_writes(c->body, mv->as.identifier_expr.id)))) {   // nr1
            NarrowEntry *ne = arena_push_aligned(sema_arena, NarrowEntry);
            ne->var = mv; ne->kill = false; ne->next = sema_narrows; sema_narrows = ne;
        }
        for (ExprList *p = c->patterns; p; p = p->next) {
            sema_infer_pattern(e->as.match_expr.value, p->expr);
        }
        sema_check_variant_patterns(e->as.match_expr.value ? e->as.match_expr.value->type : NULL,
                                    c->patterns);
        sema_check_case_pattern_kinds(e->as.match_expr.value, c->patterns);
        sema_infer_expr(c->body);
        // The arm that IS the narrowed scrutinee yields its value: lowering binds the name to the
        // payload in that arm, so the arm's type is the payload's.
        if (else_narrows && c->patterns == NULL && c->body && sema_is_narrowed(c->body)) {
            Type *pt = union_payload_type(c->body->type);
            if (pt) c->body->type = pt;
        }
        // The `else` arm yields the scrutinee while a marker is left to it (I.129): say that, not
        // that the arms disagree.
        if (inferred_type && c->body && c->patterns == NULL && type_is_union(c->body->type) &&
            !type_is_union(inferred_type) && expr_struct_equal(c->body, e->as.match_expr.value)) {
            fprintf(stderr, "[E063] Error Ln %li, Col %li: the `else` arm yields '%.*s', which may "
                    "still be a marker here: an `else` arm holds the value only when every marker "
                    "has an arm of its own.\n", (long)c->body->line, (long)c->body->col,
                    c->body->kind == EXPR_IDENTIFIER ? (int)c->body->as.identifier_expr.id->length : 1,
                    c->body->kind == EXPR_IDENTIFIER ? c->body->as.identifier_expr.id->name : "?");
            diagnostic_show_line(c->body->line, c->body->col);
            exit(1);
        }
        char narm[24]; snprintf(narm, sizeof narm, "%d", ++n_arm);
        sema_join(&inferred_type, &arm_lits, c->body, "case arm", narm);
        sema_narrows = old_narrows;
        sema_pop_scope();
    }

    { ExprList *arms[256]; int n = 0;
      for (ExprMatchCase *c = e->as.match_expr.cases; c && n < 256; c = c->next) arms[n++] = c->patterns;
      sema_check_arms_once(arms, n, e->line, e->col); }
    if (!sema_check_expr_match_exhaustive(e)) {
        sema_report_nonexhaustive_match_expr(e);
        exit(1);
    }
    
    e->type = inferred_type ? inferred_type : get_builtin_i32_type();
    break;
  }

  case EXPR_MOVE:
    sema_infer_expr(e->as.move_expr.expr);
    if (!e->as.move_expr.expr->type) {
        fprintf(stderr, "[E012] Error Ln %li, Col %li: `mov` expects an owned value, but its operand "
                "has no value type.\n", (long)e->line, (long)e->col);
        diagnostic_show_line(e->line, e->col); exit(1);
    }
    e->type = type_move(sema_arena, e->as.move_expr.expr->type);
    break;

  case EXPR_MUT:
    sema_infer_expr(e->as.mut_expr.expr);
    if (!e->as.mut_expr.expr->type) {
        fprintf(stderr, "[E012] Error Ln %li, Col %li: `var` lends a place, but its operand "
                "has no value type.\n", (long)e->line, (long)e->col);
        diagnostic_show_line(e->line, e->col); exit(1);
    }
    e->type = type_mut(sema_arena, e->as.mut_expr.expr->type);
    // `f(var s)` of a NAME that holds a slice lends the slice's elements: a `var T[]` parameter cannot give s another
    // slice (E009). So it is the slice that is asked, below, and not the name's `var`: `s = var a[0..4]` may be lent, as
    // `var s[0..2]` is. A text is asked for the name's: declared `var`, it is a copy that may be written.
    Expr *named = e->as.mut_expr.expr; OwnershipMode held;
    bool elements = named->kind == EXPR_IDENTIFIER && named->made_line && sema_slice_mode(sema_bare_type(named), &held) &&
                    held != MODE_OWNED && !(held == MODE_SHARED && resolve_type_alias(sema_bare_type(named))->kind == TYPE_SLICE);
    if (sema_walk_phase && !elements) sema_check_place_writable(e->as.mut_expr.expr, e->line, e->col, "lend as `var`");
    // `var a[0..4]` makes the slice here, with `var`: only what it is taken from is asked about, above.
    Expr *lent = e->as.mut_expr.expr;
    if (sema_walk_phase && !sema_is_part(lent) && !sema_slice_writable(lent, (long)e->line))
        sema_refuse_readonly_slice(e->as.mut_expr.expr, e->line, e->col, "lend as `var`");
    // A `var` reference is written and read as plain memory by whoever holds it.
    if (sema_walk_phase && sema_place_volatile(e->as.mut_expr.expr)) sema_volatile_refuse(e, "a `var` reference to");
    if (sema_walk_phase) sema_check_packed_field_addr(e->as.mut_expr.expr, e->line, e->col, "a `var` reference");
    if (sema_walk_phase) sema_check_mut_invariant_field(e);   // an invariant holds in `unsafe` too
    { Type *lt = e->as.mut_expr.expr->type; while (lt && lt->kind == TYPE_COMPTIME) lt = lt->element_type;
      if (sema_walk_phase && lt && lt->kind != TYPE_ARRAY && lt->kind != TYPE_SLICE) reject_lent_scalar_owner(lt, NULL, e->as.mut_expr.expr, e->line, e->col); }
    break;

  case EXPR_CAST: {
    sema_infer_expr(e->as.cast_expr.expr);
    // Q1: a checked cast (`as?`) must be handled inline by `else` — a bare one
    // aborts implicitly on out-of-range, and abort is explicit-only.
    if (sema_walk_phase && !e->checked_ok && e->as.cast_expr.kind == CAST_CHECKED) {
        fprintf(stderr, "[E067] Error Ln %li, Col %li: a checked cast (`as?`) must be handled with "
                "`else` — e.g. `x as? u8 else panic(\"out of range\")` or `else <fallback>`.\n",
                (long)e->line, (long)e->col);
        diagnostic_show_line(e->line, e->col);
        exit(1);
    }
    // F-028: basic cast validity — pointer-related casts require `unsafe`.
    Type *src = e->as.cast_expr.expr ? e->as.cast_expr.expr->type : NULL;
    Type *tgt = e->as.cast_expr.target_type;

    // ★ THE PROVEN TIER MUST ACTUALLY BE PROVEN.
    // spec/chapters/08-expressions.tex, on the four cast tiers:
    //     proven  `as`   narrows only if VRA proves it fits, else E086
    // It did not. `var x i32 = 500; x as u8` compiled and produced 244 — a silent
    // truncation, in a language whose entire claim is that narrowing cannot lose
    // information without saying so. The other three tiers are total and owe nothing:
    // `as?` traps, `as%` wraps, `as|` clamps.
    if (sema_walk_phase && e->as.cast_expr.kind == CAST_PROVEN &&
        src && tgt && sema_ranges) {
        int sb = 0, tb = 0; bool ss = false, ts = false;
        if (parse_iN_uN(src, &sb, &ss) && parse_iN_uN(tgt, &tb, &ts) && sb > tb) {
        }
    }
    Type *src_u = src, *tgt_u = tgt;
    while (src_u && src_u->kind == TYPE_COMPTIME) src_u = src_u->element_type;
    while (tgt_u && tgt_u->kind == TYPE_COMPTIME) tgt_u = tgt_u->element_type;
    bool src_is_ptr = src_u && src_u->kind == TYPE_POINTER;
    bool tgt_is_ptr = tgt_u && tgt_u->kind == TYPE_POINTER;
    if ((src_is_ptr || tgt_is_ptr) && !sema_in_unsafe_block) {
        fprintf(stderr, "[E012] Error Ln %li, Col %li: cast involving a raw pointer requires an 'unsafe' block.\n",
                (long)e->line, (long)e->col);
        diagnostic_show_line(e->line, e->col);
        exit(1);
    }
    // An owned slice is made of a plain one, and a plain one of an owned one, only in `unsafe`, as a pointer: the first
    // promises that the storage is this value's to release, the second that somebody else releases it. Reading an
    // owned slice through a cast (`v.items as u8[]`, no `mov`) gives nothing away.
    if (tgt_u && tgt_u->kind == TYPE_ARRAY && tgt_u->array_len >= 0 && tgt_u->mode == MODE_OWNED) {
        fprintf(stderr, "[E012] Error Ln %li, Col %li: `as mov` makes an owned value of a raw pointer, of a slice or of a scalar: "
                "an array owns what its elements own.\n", (long)e->line, (long)e->col);
        diagnostic_show_line(e->line, e->col);
        exit(1);
    }
    if (!sema_in_unsafe_block && src_u && sema_is_slice(tgt_u)) {
        Expr *ce = e->as.cast_expr.expr;
        bool place = ce && (ce->kind == EXPR_IDENTIFIER || ce->kind == EXPR_MEMBER || ce->kind == EXPR_INDEX);
        bool to_owned = tgt_u->mode == MODE_OWNED, from_owned = sema_is_slice(src_u) && src_u->mode == MODE_OWNED;
        if (to_owned ? !sema_owned_source(ce, src_u) : from_owned && !place) {
            fprintf(stderr, to_owned
                    ? "[E012] Error Ln %li, Col %li: making a slice owned with `as mov` requires an 'unsafe' block: nothing shows "
                      "that its storage may be given away.\n"
                    : "[E012] Error Ln %li, Col %li: making an owned slice plain with `as` requires an 'unsafe' block: nobody "
                      "releases its storage afterwards.\n", (long)e->line, (long)e->col);
            diagnostic_show_line(e->line, e->col);
            exit(1);
        }
    }
    // Reject incompatible `as` casts between an aggregate (struct/enum/array/
    // slice) and a scalar, or between distinct aggregates — they emit broken C
    // ("aggregate value used where an integer was expected"). `as` is for
    // numeric<->numeric only (raw-pointer casts handled above; same core is a
    // no-op). Refinement aliases resolve to their scalar base first.
    if (!src_is_ptr && !tgt_is_ptr) {
        Type *src_r = resolve_type_alias(src_u);
        Type *tgt_r = resolve_type_alias(tgt_u);
        // Two function types are cast on the terms of an assignment (ca4): a core holds no parameter mode, so
        // `set as *func(S) i32`, `set` taking `var s S`, was accepted outside `unsafe` and wrote an immutable `s`.
        if (src_r && tgt_r && src_r->kind == TYPE_FUNC && tgt_r->kind == TYPE_FUNC && core_identical(src_r, tgt_r))
            fnptr_assign_check(tgt_r, e->as.cast_expr.expr, e->line, e->col);
        bool same_slice = sema_is_slice(src_r) && sema_is_slice(tgt_r) && !tgt_r->size_expr &&
                          (src_r->has_sentinel || !tgt_r->has_sentinel) && types_equal_refined(src_r->element_type, tgt_r->element_type);
        if (src_r && tgt_r && !same_slice && sema_is_slice(src_r) && sema_is_slice(tgt_r) && !core_identical(src_r, tgt_r) &&
            types_equal_refined(src_r->element_type, tgt_r->element_type)) {
            fprintf(stderr, "[E012] Error Ln %li, Col %li: `as` between two slices changes only who owns the storage: it cannot "
                    "give one a %s it is not known to have.\n", (long)e->line, (long)e->col,
                    tgt_r->has_sentinel ? "terminator" : "length");
            diagnostic_show_line(e->line, e->col);
            exit(1);
        }
        if (src_r && tgt_r && !same_slice && !core_identical(src_r, tgt_r) &&
            (!is_castable_scalar(src_r) || !is_castable_scalar(tgt_r))) {
            char sb[128], tb[128];
            type_describe(src_r, sb, sizeof sb);
            type_describe(tgt_r, tb, sizeof tb);
            fprintf(stderr, "[E012] Error Ln %li, Col %li: cannot cast '%s' to '%s' with 'as' — "
                "'as' converts between numeric types only.\n",
                (long)e->line, (long)e->col, sb, tb);
            diagnostic_show_line(e->line, e->col);
            exit(1);
        }
    }
    // ★ `as%` WRAPS AN INTEGER'S BITS, and a float has none to wrap (I.157): the conversion
    // truncates the VALUE, undefined in C past the target's ends, and the wrapping tier owes no
    // proof, so `x as% i16` on 40000.0 was `(int16_t)v0`. Nothing about a float says which
    // integer it should wrap to; `as|` and `as?` say what happens at the ends.
    if (e->as.cast_expr.kind == CAST_WRAPPING && !src_is_ptr && !tgt_is_ptr) {
        Type *src_r = resolve_type_alias(src_u), *tgt_r = resolve_type_alias(tgt_u);
        if (src_r && tgt_r && is_float_type(src_r) && is_integer_type(tgt_r)) {
            char sb[128]; type_describe(src_r, sb, sizeof sb);
            fprintf(stderr, "[E012] Error Ln %li, Col %li: `as%%` wraps an integer, and this operand is "
                    "'%s': write `as` (proven to fit), `as|` (clamps; a NaN is 0) or `as?` with `else`.\n",
                    (long)e->line, (long)e->col, sb);
            diagnostic_show_line(e->line, e->col);
            exit(1);
        }
    }
    // ★ A TIER GIVES A VALUE OF THE TARGET, REFINEMENT INCLUDED (hole 52). `x as% Small` and `x as| Small`
    // with Small = u8 <= 3 worked at u8 and owed nothing, so 6 stayed 6 at the type Small, and `t[s]`
    // was proved from the type and read past t. `as|` clamps to the refinement (ir_clamp_refined); a
    // wrap is modulo a width, which no refinement respects, and a clamp has no way round a hole.
    if ((e->as.cast_expr.kind == CAST_WRAPPING || e->as.cast_expr.kind == CAST_SATURATING) && !src_is_ptr && !tgt_is_ptr) {
        SemaRefine rr;
        Type *base = resolve_type_alias(tgt_u);
        long long blo, bhi;
        if (sema_refine_of(tgt_u, NULL, &rr) && type_integer_range(base, &blo, &bhi)) {
            bool hole = rr.has_ne && rr.lo <= rr.ne && (rr.open || rr.ne <= rr.hi);
            SemaRefine rb; bool own = sema_refine_of(base, NULL, &rb) && rb.open == rr.open;      // the base's own upper end
            bool narrow = hole || rr.lo != blo || rr.hi != bhi || !own;
            char tb[128], bb[128]; type_describe(tgt_u, tb, sizeof tb); type_describe(base, bb, sizeof bb);
            if (narrow && e->as.cast_expr.kind == CAST_WRAPPING) {
                fprintf(stderr, "[E012] Error Ln %li, Col %li: `as%%` wraps to a width, and '%s' is a refined type: "
                        "wrap into the base type, then convert: `(x as%% %s) as %s`, which owes the fit.\n",
                        (long)e->line, (long)e->col, tb, bb, tb);
                diagnostic_show_line(e->line, e->col);
                exit(1);
            }
            if (hole) {
                fprintf(stderr, "[E012] Error Ln %li, Col %li: `as|` clamps to the ends of a range, and '%s' excludes "
                        "%lld inside it: write `as` (proven to fit) or `as?` with `else`.\n",
                        (long)e->line, (long)e->col, tb, (long long)rr.ne);
                diagnostic_show_line(e->line, e->col);
                exit(1);
            }
        }
    }
    // ★ A TIER SAYS WHAT HAPPENS AT AN INTEGER TYPE'S ENDS (I.161), and a float has none to
    // name: IEEE 754 defines every conversion to a float (an infinity past its range). `as|`,
    // `as?` and `as%` to f32 or f64 emitted the plain conversion and promised nothing.
    if (e->as.cast_expr.kind != CAST_PROVEN && !src_is_ptr && !tgt_is_ptr) {
        Type *tgt_r = resolve_type_alias(tgt_u);
        if (tgt_r && is_float_type(tgt_r)) {
            char tb[128]; type_describe(tgt_r, tb, sizeof tb);
            const char *tier = e->as.cast_expr.kind == CAST_SATURATING ? "as|"
                             : e->as.cast_expr.kind == CAST_CHECKED ? "as?" : "as%";
            fprintf(stderr, "[E012] Error Ln %li, Col %li: `%s` says what happens at an integer type's "
                    "ends, and '%s' is a float: write `as`.\n", (long)e->line, (long)e->col, tier, tb);
            diagnostic_show_line(e->line, e->col);
            exit(1);
        }
    }
    // type already set at parse time (target_type)
    break;
  }

  case EXPR_ADDR: {
    // &arr[k] — address of an element.
    // Type: TYPE_POINTER(elem_type).
    // Mutability: if arr is mutable (var), the pointer is writable (no const).
    bool _prev_addr_of = sema_addr_of_context;
    sema_addr_of_context = true;
    sema_infer_expr(e->as.addr_expr.expr);
    sema_addr_of_context = _prev_addr_of;
    if (sema_walk_phase) sema_check_packed_field_addr(e->as.addr_expr.expr, e->line, e->col, "`&`");
    Type *inner = e->as.addr_expr.expr ? e->as.addr_expr.expr->type : NULL;
    if (inner) {
        e->type = type_pointer(sema_arena, inner);
        // The address of a place the program may WRITE is a writable `*var T`; of any other
        // place, a read-only `*T`. `&x` was always `*T`, which no check read until `*T` stopped
        // converting to `*var T` silently.
        if (sema_place_writable(e->as.addr_expr.expr) && !sema_readonly_slice_in(e->as.addr_expr.expr, (long)e->line))
            e->type->pointee_mutable = true;
        // The address of a volatile place keeps it volatile: `&regs.ctrl` is a `*volatile var u32`.
        if (sema_place_volatile(e->as.addr_expr.expr)) e->type->pointee_volatile = true;
        // ★ NOT `mode = MODE_MUTABLE`. That was how a writable `&arr[k]` was spelled before
        // `pointee_mutable` (4b08e44), and it outlived it: on a POINTER the mode means "a mutable
        // BORROW" to lowering (ir_lower_borrow_binding_type), so once 1694f66 made `&a[0]` of a
        // `var` slice a `*var u8`, `p = &a[0]` became a reference binding, every read of `p`
        // went one level further, and `*p = 77` was `*(*p) = 77`: C that gcc refuses. A raw
        // pointer value is not a borrow; its writability is `pointee_mutable`, set above.
    }
    break;
  }

  case EXPR_DEREF: {
    // *ptr — dereference a pointer.
    // Safe without unsafe ONLY when ptr is associated with an array via
    // `var p *T in arr` and the in-guard `p in arr` has been pushed.
    // Otherwise requires an unsafe block (same as before).
    sema_infer_expr(e->as.deref_expr.expr);
    Type *ptr_ty = e->as.deref_expr.expr ? e->as.deref_expr.expr->type : NULL;
    if (ptr_ty && ptr_ty->kind == TYPE_POINTER && ptr_ty->element_type) {
        e->type = ptr_ty->element_type;
    }
    // ★ ONLY A POINTER IS DEREFERENCED (I.123). Any other operand left the result untyped and
    // went on: inside `unsafe`, `x = *true` compiled to a `void` C variable that gcc refused, and
    // so did `*[1, 2]`, `*main`, `**5` and `*"ab"` (Secondary Compiler Worker). Outside `unsafe`
    // E060 came first and hid it. `unsafe` licenses memory operations, not a dereference of
    // something that is not an address.
    {   Type *pt = ptr_ty;
        while (pt && pt->kind == TYPE_COMPTIME && pt->element_type) pt = pt->element_type;
        if (pt) pt = resolve_type_alias(pt);
        if (pt && pt->kind != TYPE_POINTER) {
            char tb[128]; type_describe(ptr_ty, tb, sizeof tb);
            fprintf(stderr, "[E012] Error Ln %li, Col %li: `*` dereferences a pointer, and its operand "
                    "is '%s'.\n", (long)e->line, (long)e->col, tb);
            diagnostic_show_line(e->line, e->col);
            exit(1);
        }
    }
    // Safety check only during walk phase (when in-guards are active).
    // During resolve phase, in-guards aren't pushed yet — skip the check.
    if (sema_walk_phase && !sema_in_unsafe_block) {
        bool guarded = false;
        Expr *deref_ptr = e->as.deref_expr.expr;
        // Forward in-guard: `p in arr` or `p in arr` pointer guard
        for (InGuardEntry *ig = sema_in_guards; ig && !guarded; ig = ig->next) {
            if (ig->is_ptr_guard && !ig->is_backward_guard &&
                expr_struct_equal(ig->index, deref_ptr))
                guarded = true;
        }
        // Backward in-guard: `*(p - k)` where k >= 1 and `p > arr` guard exists.
        // Proves p > arr → p >= arr+1 → p-k >= arr (for k=1), so access is safe.
        if (!guarded && deref_ptr && deref_ptr->kind == EXPR_BINARY &&
            deref_ptr->as.binary_expr.op == TOKEN_MINUS) {
            Expr *base   = deref_ptr->as.binary_expr.left;
            Expr *offset = deref_ptr->as.binary_expr.right;
            bool offset_pos = (offset && offset->kind == EXPR_LITERAL &&
                               offset->as.literal_expr.value >= 1);
            if (offset_pos) {
                for (InGuardEntry *ig = sema_in_guards; ig && !guarded; ig = ig->next) {
                    if (ig->is_backward_guard && expr_struct_equal(ig->index, base))
                        guarded = true;
                }
            }
        }
        if (!guarded) {
            fprintf(stderr,
                "[E060] Error Ln %li, Col %li: pointer dereference outside 'unsafe' block. "
                "Dereference it inside 'unsafe { }', or use a slice and an index (`a[i]`), whose bounds "
                "the compiler proves.\n",
                e->line, e->col);
            diagnostic_show_line(e->line, e->col);
            exit(1);
        }
    }
    break;
  }

  case EXPR_TRY: {
    // `try op` — op must be a `T | markers` union. The expression's value is the
    // payload T; on a marker, the enclosing function returns that marker. F3.4.
    Expr *op = e->as.try_expr.operand;
    sema_infer_expr(op);
    Type *pay = op ? union_payload_type(op->type) : NULL;
    if (!pay) {
        fprintf(stderr, "[E066] Error Ln %li, Col %li: `try` requires a `T | markers` union value "
                "(nothing to propagate otherwise).\n", (long)e->line, (long)e->col);
        diagnostic_show_line(e->line, e->col);
        exit(1);
    }
    e->type = pay;
    // The ⊆ propagation law is checked in the walk phase, where the enclosing
    // function's return type (current_return_type) is established. Every marker
    // `op` can produce must be a member of the return union — else fail-closed.
    if (sema_walk_phase) {
        Decl *opU  = find_union_enum(op->type);
        Decl *retU = find_union_enum(current_return_type);
        e->as.try_expr.operand_enum = opU;
        e->as.try_expr.return_enum  = retU;
        // ★ EVERY MARKER, PAYLOAD OR NOT (I.122). The loops skipped any variant with fields, meant
        // for the `__payload` variant, so every PAYLOAD marker was skipped: `try` of a
        // `ParseErr(99)` into `i32 | Other(code i32)` was accepted, and the marker had nowhere to
        // go. Its block returned the zero value, so the error became the success value 0 in
        // silence. The payload variant is skipped by its name, and a payload marker must be in
        // the return union with a payload of the same shape.
        #define TC_IS_PAYLOAD_VARIANT(x) ((x)->name && (x)->name->length == 9 && memcmp((x)->name->name, "__payload", 9) == 0)
        if (opU) for (Variant *v = opU->as.enum_decl.variants; v; v = v->next) {
            if (TC_IS_PAYLOAD_VARIANT(v)) continue;
            bool in_ret = false; Variant *match = NULL;
            if (retU) for (Variant *w = retU->as.enum_decl.variants; w; w = w->next) {
                if (TC_IS_PAYLOAD_VARIANT(w)) continue;
                if (w->name->length == v->name->length &&
                    memcmp(w->name->name, v->name->name, (size_t)v->name->length) == 0) { in_ret = true; match = w; break; }
            }
            if (in_ret) {
                int nv = 0, nw = 0;
                for (DeclList *f = v->fields; f; f = f->next) nv++;
                for (DeclList *f = match->fields; f; f = f->next) nw++;
                if (nv != nw) {
                    fprintf(stderr, "[E065] Error Ln %li, Col %li: `try` may propagate marker `%.*s` with a "
                            "payload of %d field%s, and the enclosing function's return union declares `%.*s` "
                            "with %d. A marker keeps its payload; give both the same fields, or handle it "
                            "with `case`.\n", (long)e->line, (long)e->col,
                            (int)v->name->length, v->name->name, nv, nv == 1 ? "" : "s",
                            (int)v->name->length, v->name->name, nw);
                    diagnostic_show_line(e->line, e->col);
                    exit(1);
                }
            }
            if (!in_ret && !retU && !current_return_type) {      // er2: it read "returns '?', not a union"
                fprintf(stderr, "[E065] Error Ln %li, Col %li: `try` may propagate marker `%.*s`, but the enclosing "
                        "function has no result to return it in. Handle it: `else return` leaves the function, "
                        "`else` gives a value, `case` tells the markers apart.\n", (long)e->line, (long)e->col,
                        (int)v->name->length, v->name->name);
                diagnostic_show_line(e->line, e->col);
                exit(1);
            }
            if (!in_ret && !retU) {
                // A function that returns no union has nowhere to send a marker (Handwriting: it read
                // "not in the enclosing function's return union" of a function returning i32).
                char rb[128]; type_describe(current_return_type, rb, sizeof rb);
                fprintf(stderr, "[E065] Error Ln %li, Col %li: `try` may propagate marker `%.*s`, but the "
                        "enclosing function returns '%s', not a union. Return a union that has `%.*s`, or "
                        "handle it with `case`.\n", (long)e->line, (long)e->col,
                        (int)v->name->length, v->name->name, rb, (int)v->name->length, v->name->name);
                diagnostic_show_line(e->line, e->col);
                exit(1);
            }
            if (!in_ret) {
                fprintf(stderr, "[E065] Error Ln %li, Col %li: `try` may propagate marker `%.*s`, "
                        "but it is not in the enclosing function's return union. Add `| %.*s` to the "
                        "return type, or handle it with `case`.\n",
                        (long)e->line, (long)e->col,
                        (int)v->name->length, v->name->name, (int)v->name->length, v->name->name);
                diagnostic_show_line(e->line, e->col);
                exit(1);
            }
        }
        #undef TC_IS_PAYLOAD_VARIANT
    }
    break;
  }

  case EXPR_ELSE: {
    // `op else arm` — op must be a union; on a marker, the value is `arm` (a
    // fallback of type T, or `panic`); otherwise the payload T. F3.4.
    Expr *op = e->as.else_expr.operand;
    if (op) op->checked_ok = true;   // this `else` handles it (if it is a checked op)
    sema_infer_expr(op);
    if (e->as.else_expr.arm) sema_infer_expr(e->as.else_expr.arm);
    // `else return X`: X is a return value — coerce it to the enclosing return type
    // (a bare marker → the return union's constructor) and check it, exactly as a `return` does.
    if (e->as.else_expr.arm_is_return && sema_walk_phase) {
        Expr *rv = e->as.else_expr.arm;            // NULL: a bare `else return` (er2)
        bool at = rv && rv->line;
        sema_check_returned(&e->as.else_expr.arm, (long)(at ? rv->line : e->line), (long)(at ? rv->col : e->col));
        if (rv) sema_infer_expr(e->as.else_expr.arm);
    }
    // Q1 inline-checked recovery: `a +? b else X` / `x as? T else X`. The operand
    // is a checked op (value type T, never a union); on overflow/out-of-range the
    // value is the arm. Result type is T — no union is materialized.
    if (expr_is_checked_op(op)) {
        e->type = op->type;
        check_else_arm(e, op->type);
        break;
    }
    Type *pay = op ? union_payload_type(op->type) : NULL;
    if (!pay) {
        fprintf(stderr, "[E066] Error Ln %li, Col %li: `else` requires a `T | markers` union value "
                "or a checked op (`+?`/`as?`) on its left (nothing to fall back from otherwise).\n",
                (long)e->line, (long)e->col);
        diagnostic_show_line(e->line, e->col);
        exit(1);
    }
    e->type = pay;
    if (sema_walk_phase) e->as.else_expr.operand_enum = find_union_enum(op->type);
    check_else_arm(e, pay);
    break;
  }

  case EXPR_BUILTIN: {
    BuiltinKind bk = e->as.builtin_expr.builtin_kind;
    if ((bk == BUILTIN_LIKELY || bk == BUILTIN_UNLIKELY) && e->as.builtin_expr.arg) {
        sema_infer_expr(e->as.builtin_expr.arg);
        // Propagate inner type; @likely/@unlikely are transparent wrappers
        e->type = e->as.builtin_expr.arg->type;
    } else if ((bk == BUILTIN_CTZ || bk == BUILTIN_CLZ || bk == BUILTIN_POPCOUNT ||
                bk == BUILTIN_MOVEMASK) && e->as.builtin_expr.arg) {
        sema_infer_expr(e->as.builtin_expr.arg);
        // @ctz/@clz/@popcount take an integer; @movemask takes a Vec(N,u8). All
        // yield a u32 (a bit count, or a lane bitmask).
        // ★ @movemask READS BYTES. Its lane test is a byte's top bit, and on `u32x4 == 2` it
        // read the first four BYTES (lane 0 alone): [1,2,3,4] == 2 gave 0, not 0b0010, silently.
        // A u8x64 would need 64 bits in a u32. So: 8-bit lanes, at most 32 of them.
        if (bk != BUILTIN_MOVEMASK) {
            Type *vt = sema_unwrap_type(e->as.builtin_expr.arg->type);
            if (vt && vt->kind == TYPE_VECTOR) {
                const char *nm = bk == BUILTIN_CTZ ? "ctz" : bk == BUILTIN_CLZ ? "clz" : "popcount";
                fprintf(stderr, "[E012] Error Ln %li, Col %li: @%s takes an integer; a vector's lanes are "
                        "counted one by one: per-lane bit counts are not supported yet\n",
                        (long)e->line, (long)e->col, nm);
                diagnostic_show_line(e->line, e->col);
                exit(1);
            }
        }
        if (bk == BUILTIN_MOVEMASK) {
            Type *mt = sema_unwrap_type(e->as.builtin_expr.arg->type);
            int mb = 0; bool ms = false;
            if (mt && (mt->kind != TYPE_VECTOR || !parse_iN_uN(mt->element_type, &mb, &ms) ||
                       mb != 8 || mt->array_len > 32)) {
                fprintf(stderr, "[E100] Error Ln %li, Col %li: @movemask takes a vector of at most 32 "
                        "8-bit lanes (u8x16, u8x32): its bits are the lanes' top bits.\n",
                        (long)e->line, (long)e->col);
                diagnostic_show_line(e->line, e->col);
                exit(1);
            }
        }
        static Type *u32_ty = NULL;
        if (!u32_ty) {
            Id *uid = arena_push_aligned(sema_arena, Id);
            uid->name = "u32"; uid->length = 3;
            u32_ty = type_simple(sema_arena, uid);
        }
        e->type = u32_ty;
    } else if (bk == BUILTIN_SIZEOF || bk == BUILTIN_ALIGNOF) {
        // ★ THE TYPE ASKED ABOUT IS THE INSTANCE. `@sizeof(Pair(u64))` kept its type application
        // unresolved, so lowering found the TEMPLATE `Pair` (T erased to `void*`, never reordered)
        // and every instance answered with the template's size: `assert @sizeof(Pair(u8)) == 16`
        // passed. Every other type position resolves applications; this one did not.
        if (e->as.builtin_expr.vec_type)
            e->as.builtin_expr.vec_type = mono_resolve_type_apps_at(e->as.builtin_expr.vec_type, e->line, e->col);
        static Type *usize_ty = NULL;
        if (!usize_ty) {
            Id *uid = arena_push_aligned(sema_arena, Id);
            uid->name = "usize"; uid->length = 5;
            usize_ty = type_simple(sema_arena, uid);
        }
        e->type = usize_ty;
    } else if (bk == BUILTIN_LOAD || bk == BUILTIN_SPLAT || bk == BUILTIN_STORE ||
               bk == BUILTIN_SHUFFLE) {
        if (e->as.builtin_expr.arg)  sema_infer_expr(e->as.builtin_expr.arg);
        if (e->as.builtin_expr.arg2) sema_infer_expr(e->as.builtin_expr.arg2);
        if (e->as.builtin_expr.arg3) sema_infer_expr(e->as.builtin_expr.arg3);
        // @shuffle(t, idx) (DECIDE-Q): `t` a vector of integer lanes, `idx` as many lanes of the
        // UNSIGNED type of the same width — u8x16 for a u8x16 or i8x16 table, u32x4 for u32x4.
        // The result is t's type. An index lane >= N gives 0, so there is no obligation to state.
        if (bk == BUILTIN_SHUFFLE && e->as.builtin_expr.arg && e->as.builtin_expr.arg2) {
            Type *tt = sema_unwrap_type(e->as.builtin_expr.arg->type);
            Type *it = sema_unwrap_type(e->as.builtin_expr.arg2->type);
            if (tt && it) {
                int tb = 0, ib = 0; bool ts = false, is = false; const char *why = NULL;
                if (tt->kind != TYPE_VECTOR || !parse_iN_uN(tt->element_type, &tb, &ts))
                    why = "the table must be a vector of integer lanes";
                else if (it->kind != TYPE_VECTOR || !parse_iN_uN(it->element_type, &ib, &is))
                    why = "the index must be a vector of unsigned integer lanes";
                else if (it->array_len != tt->array_len)
                    why = "the index must have as many lanes as the table";
                else if (is || ib != tb)
                    why = "the index lanes must be the unsigned type of the table's lane width "
                          "(u8 lanes for an 8-bit table, u32 lanes for a 32-bit one)";
                if (why) {
                    fprintf(stderr, "[E100] Error Ln %li, Col %li: @shuffle: %s.\n",
                            (long)e->line, (long)e->col, why);
                    diagnostic_show_line(e->line, e->col);
                    exit(1);
                }
            }
        }
        // @load(V, b, i) / @store(b, i, v): `b` is an array, a slice or a raw pointer — memory
        // whose element order the program defines. A STRUCT was accepted (inside `unsafe`) and
        // emitted `&t[i]`, C that gcc refuses; it would also read the struct's storage order,
        // which is the compiler's (DECIDE-U), not the program's.
        if ((bk == BUILTIN_LOAD || bk == BUILTIN_STORE) && e->as.builtin_expr.arg) sema_check_wide_access(e, bk);
        if (bk == BUILTIN_SPLAT && e->as.builtin_expr.arg) {        // x is every lane (uw1e)
            Type *vt = e->as.builtin_expr.vec_type;
            while (vt && vt->kind == TYPE_COMPTIME) vt = vt->element_type;
            vt = vt ? resolve_type_alias(vt) : NULL;
            if (vt && vt->kind == TYPE_VECTOR) sema_check_lane(e->as.builtin_expr.arg, vt);
        }
        if (bk == BUILTIN_LOAD || bk == BUILTIN_SPLAT)
            e->type = e->as.builtin_expr.vec_type;                 // result is the vector T
        else if (bk == BUILTIN_SHUFFLE)
            e->type = e->as.builtin_expr.arg ? e->as.builtin_expr.arg->type : NULL; // table's vector
        else
            e->type = NULL;                                        // @store: void statement

        // P2: a @load from a SIZED u8 buffer (a `u8[N]` / `u8[]` array) is
        // bounds-CHECKED — reading [off, off+L) must lie inside it. A @load from
        // a raw `*u8` stays the unchecked unsafe primitive. For a u8 buffer the
        // byte offset IS the element index, so the existing bounds machinery
        // proves it directly (never invent a proof): off ∈ [0,len) and
        // off+L-1 ∈ [0,len)  ⟹  [off, off+L) ⊆ [0,len). Unproven ⟹ hard [VRA].
        if (bk == BUILTIN_LOAD && sema_ranges && sema_walk_phase) {
            Type *bt = e->as.builtin_expr.arg ? sema_unwrap_type(e->as.builtin_expr.arg->type) : NULL;
            Type *vt = e->as.builtin_expr.vec_type;
            bool u8_buf = bt && bt->kind == TYPE_ARRAY &&
                          bt->element_type && bt->element_type->base_type &&
                          bt->element_type->base_type->length == 2 &&
                          strncmp(bt->element_type->base_type->name, "u8", 2) == 0;
            if (u8_buf && vt && vt->kind == TYPE_VECTOR && e->as.builtin_expr.arg2) {
                Expr *off  = e->as.builtin_expr.arg2;
                // P2b: a wide load is ALSO proven if its LAST byte is in-guarded —
                // `(off + L-1) in buf`. For an UNSIGNED offset (off >= 0 by type),
                // the last-byte guard plus contiguity proves the whole [off, off+L)
                // in bounds with NO runtime check. So a SIMD scan loop
                // `while (i + L-1) in buf { @load(...) ; i += L }` is proven safe,
                // and its `unsafe` goes away.
                extern int type_integer_range(Type *ty, long long *lo, long long *hi);
                long long tlo, thi;
                bool off_unsigned = off->type &&
                                    type_integer_range(off->type, &tlo, &thi) && tlo >= 0;
                (void)off_unsigned;   // bounds are the IR's: see the note at the index case
            }
        }
    }
    break;
  }

  default:
    break;
  }
}

#endif /* SEMA_TYPECHECK_H */
