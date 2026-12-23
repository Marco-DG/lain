#ifndef SEMA_H
#define SEMA_H

// Diagnostic globals (defined before sub-header includes so they can call diagnostic_show_line)
const char *sema_source_text = NULL;
const char *sema_source_file = NULL;

static void diagnostic_show_line(isize line, isize col) {
    if (!sema_source_text || !sema_source_file) return;
    if (line <= 0) return;

    const char *p = sema_source_text;
    isize cur_line = 1;
    while (*p && cur_line < line) {
        if (*p == '\n') cur_line++;
        p++;
    }
    if (!*p && cur_line < line) return;

    const char *line_start = p;
    const char *line_end = line_start;
    while (*line_end && *line_end != '\n') line_end++;

    int line_len = (int)(line_end - line_start);
    int line_num_width = 1;
    { isize tmp = line; while (tmp >= 10) { line_num_width++; tmp /= 10; } }

    fprintf(stderr, "  --> %s:%li:%li\n", sema_source_file, (long)line, (long)col);
    fprintf(stderr, " %*s |\n", line_num_width, "");
    fprintf(stderr, " %li | %.*s\n", (long)line, line_len, line_start);
    fprintf(stderr, " %*s | ", line_num_width, "");
    isize caret_pos = (col > 0) ? col - 1 : 0;
    for (isize i = 0; i < caret_pos; i++) {
        if (i < line_len && line_start[i] == '\t')
            fputc('\t', stderr);
        else
            fputc(' ', stderr);
    }
    fprintf(stderr, "^\n");
}

// One test on a path, for E011 (I.200): its source line, unless the previous mark showed the same
// line, then a caret under the test with what it decided (`^ true`), in a gutter of width w.
static void diagnostic_show_mark(isize line, isize col, const char *label, int w, bool show_line) {
    if (!sema_source_text || line <= 0) return;
    const char *p = sema_source_text;
    isize cur_line = 1;
    while (*p && cur_line < line) { if (*p == '\n') cur_line++; p++; }
    if (!*p && cur_line < line) return;
    const char *line_end = p;
    while (*line_end && *line_end != '\n') line_end++;
    int line_len = (int)(line_end - p);
    if (show_line) fprintf(stderr, " %*li | %.*s\n", w, (long)line, line_len, p);
    fprintf(stderr, " %*s | ", w, "");
    for (isize i = 0; i < (col > 0 ? col - 1 : 0); i++) fputc(i < line_len && p[i] == '\t' ? '\t' : ' ', stderr);
    fprintf(stderr, "^ %s\n", label);
}

// In-guard table (declared before sub-header includes so typecheck.h can use them)
typedef struct InGuardEntry {
    Expr *index;
    Expr *container;
    bool is_ptr_guard;      // true when index is a pointer and container is its array
    bool is_backward_guard; // true when guard is `p > arr` (backward iteration)
    struct InGuardEntry *next;
} InGuardEntry;

static InGuardEntry *sema_in_guards = NULL;

static bool expr_struct_equal(Expr *a, Expr *b); // defined later in sema.h
static bool sema_is_affine_assign(Stmt *s, Id **out_var, long long *out_step); // defined below
static void sema_push_in_guards(Expr *cond);

// Nullable narrowing: `if x { … }` / `if x != nil { … }` proves x non-nil inside
// the branch, so ?T narrows to T there (deref/pass/return-safe). Mirrors the
// in-guard mechanism — a scoped stack of variables proven present. Declared here
// (before the sub-header includes) so check_conversion in typecheck.h can query it.
// `kill`: the narrowing of `var` has ENDED here (a statement of the narrowed body writes it, nr1).
// The first entry naming a variable decides: a narrowing pushed later (a new `if r`) is in front.
typedef struct NarrowEntry { Expr *var; bool kill; struct NarrowEntry *next; } NarrowEntry;
// nr1's write predicate and narrowing end, defined below by nn_is_union_var: resolve.h and
// typecheck.h, included before it, read them.
static void sema_named_args(Expr *e);     // nc1, typecheck.h
static bool nr_expr_writes(Expr *e, Id *v);
static bool nr_stmt_writes(Stmt *s, Id *v);
static bool nr_narrowable(Expr *e);
static void sema_narrow_end_at(Stmt *s, Expr *var);
static NarrowEntry *sema_narrows = NULL;
static void sema_push_narrows(Expr *cond, bool negated);
static bool sema_is_narrowed(Expr *e);

// Union (`T | markers`) construction coercion — defined below (after the includes);
// forward-declared here so the call-argument check in typecheck.h can reach it.
static void sema_union_coerce(Expr **slot, Type *target);

// If `t` is a union enum (`T | markers`), the payload type T (the `some`
// variant's field); else NULL. Forward-declared so check_conversion (typecheck.h)
// can narrow a proven-present union to its value type.
static Type *union_payload_type(Type *t);

// The lowered anonymous enum backing a `T | markers` union type (or NULL).
// Forward-declared so the `try`/`else` inference in typecheck.h can enumerate a
// union's markers for the ⊆ propagation check and stash the enum for emit.
static Decl *find_union_enum(Type *t);
static bool union_else_covers_payload_expr(Expr *value, ExprMatchCase *cases);   // below

// L3: pointer monotone table — pointers whose upper bound is dead inside while loops.
// When p is monotone non-increasing and was initialized at a valid index into arr,
// the upper-bound check `p < arr + arr_len` is always true → dead code in emit.
typedef struct PtrMonotoneEntry {
    Id *ptr_id;           // the pointer variable (p1, p2, out)
    Expr *arr_expr;       // the array it belongs to
    Expr *init_idx;       // the index k in `var p in arr = &arr[k]` (for lower bound proof)
    bool unconditional;   // true if p = p-1 only at top level (not in if/else)
    struct PtrMonotoneEntry *next;
} PtrMonotoneEntry;
static PtrMonotoneEntry *sema_ptr_monotone = NULL;

// L3 init-index table: records the initialization index for ptr in arr variables.
typedef struct PtrInitIdxEntry {
    Id *ptr_id;       // mangled name
    Expr *init_idx;   // the k in &arr[k]
    struct PtrInitIdxEntry *next;
} PtrInitIdxEntry;
static PtrInitIdxEntry *sema_ptr_init_idx = NULL;

// Recursive-func DIFFERENCE measure (`decreasing hi - lo`): defined in sema.h below
// (after the term-linearization machinery), forward-declared here so typecheck.h's
// check_recursion_measure can call it. Returns true if it PROVED termination for an
// `A - B` measure (or exited with E082 when it is `A - B` but unproven); returns
// false when the measure is not a two-identifier difference (caller emits E091).



#include "sema/scope.h"
#include "sema/resolve.h"
#include "sema/typecheck.h"
#include "sema/monomorph.h"
#include "sema/ownership_spelling.h"
#include "sema/undeclared.h"
#include "sema/unused.h"

Type *current_return_type = NULL;
Decl *current_function_decl = NULL;
const char *current_module_path = NULL;
DeclList *sema_decls = NULL;
Arena *sema_arena = NULL;
RangeTable *sema_ranges = NULL;
bool sema_in_unsafe_block = false;
bool sema_walk_phase = false;
bool sema_addr_of_context = false; // set by EXPR_ADDR to relax &arr[len] in bounds check

/*─────────────────────────────────────────────────────────────────╗
│ Union (`T | markers`) construction coercion                      │
│ At a boundary whose target is a union enum, rewrite the value    │
│ into normal enum construction — a bare marker → `U.marker`, a    │
│ payload value → `U.__payload(value)` — so sema + emit handle it  │
│ via the existing enum path (the constructors are niche-optimized).│
╚─────────────────────────────────────────────────────────────────*/
static Decl *find_union_enum(Type *t) {
    if (!t) return NULL;
    while (t->kind == TYPE_COMPTIME && t->element_type) t = t->element_type;
    if (t->kind == TYPE_UNION) t = mono_resolve_type_apps(t);  // lower a raw union → its enum
    if (t->kind != TYPE_SIMPLE || !t->base_type) return NULL;
    const char *n = t->base_type->name; isize nl = t->base_type->length;
    for (DeclList *dl = sema_decls; dl; dl = dl->next) {
        Decl *d = dl->decl;
        if (!d || d->kind != DECL_ENUM || !d->as.enum_decl.is_union) continue;
        Id *en = d->as.enum_decl.type_name;
        if (en && en->length == nl && memcmp(en->name, n, (size_t)nl) == 0) return d;
    }
    return NULL;
}

static Type *union_payload_type(Type *t) {
    Decl *U = find_union_enum(t);
    if (!U) return NULL;
    Variant *sv = U->as.enum_decl.variants;   // `some` payload variant is first
    if (sv && sv->fields && sv->fields->decl && sv->fields->decl->kind == DECL_VARIABLE)
        return sv->fields->decl->as.variable_decl.type;
    return NULL;
}

// If `e` (post-resolve) refers to one of union U's markers, return that marker variant's name.
// ★ A MARKER NAME MAY BELONG TO SEVERAL UNIONS (I.97). The resolver binds a bare `NotFound` to the
// first union that declares it, so in a module with `*u8 | NotFound` and `Small | NotFound` the
// second function's `return NotFound` was bound to the first union and refused. What the marker
// means is decided by the union it is coerced INTO: the marker's own name, looked up in U.
// The own name is the variant the resolver recorded (I.105), not a suffix of the mangled name:
// in `*u8 | Found | Not_Found`, `<mod>_<U>_Not_Found` also ends in `_Found`, and `return Not_Found`
// returned Found.
static Id *union_match_marker(Decl *U, Expr *e) {
    if (!U || !e || e->kind != EXPR_IDENTIFIER || !e->as.identifier_expr.variant) return NULL;
    Decl *O = e->decl;
    if (!O || O->kind != DECL_ENUM || !O->as.enum_decl.is_union) return NULL;
    Id *own = e->as.identifier_expr.variant->name;
    if (!own || e->as.identifier_expr.variant->fields) return NULL;
    for (Variant *v = U->as.enum_decl.variants; v; v = v->next)
        if (!v->fields && v->name->length == own->length &&
            memcmp(v->name->name, own->name, (size_t)own->length) == 0) return v->name;
    return NULL;
}

// The value of a `T | markers` union is reached through the `else` arm of a
// `case`: when EVERY marker is explicitly matched by a non-`else` arm, the
// `else` arm provably covers only the payload, so the scrutinee narrows to the
// value type T there. Returns true when that narrowing is sound. (If a marker
// is left to `else`, narrowing would be unsound — `else` could be that marker —
// so we return false and the value stays a union, i.e. E063 on bare use.)
static bool union_else_covers_payload(Expr *value, StmtMatchCase *cases) {
    if (!value || value->kind != EXPR_IDENTIFIER || !value->type) return false;
    Type *t = value->type;
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    Decl *U = find_union_enum(t);
    if (!U) return false;
    // ★ THE PAYLOAD IS VARIANT 0, and only it is skipped. Every variant with fields was skipped
    // here as "the payload variant", and a payload MARKER (`ParseErr(line i32)`, F3.4) has fields
    // too: `case r { NotFound: ... else: return r }` narrowed the `else` past an unmatched
    // ParseErr, the C returned the union where its value was expected (gcc refused it) and
    // --interpret returned 0 for it.
    for (Variant *v = U->as.enum_decl.variants ? U->as.enum_decl.variants->next : NULL; v; v = v->next) {
        if (!v->name) continue;
        bool covered = false;
        for (StmtMatchCase *c = cases; c && !covered; c = c->next) {
            if (!c->patterns) continue;              // the `else` arm itself doesn't cover markers
            for (ExprList *p = c->patterns; p; p = p->next)
                if (pattern_matches_variant(p->expr, v->name)) { covered = true; break; }
        }
        if (!covered) return false;
    }
    return true;
}

// The same for a case EXPRESSION's arms (I.129: its `else` did not narrow).
static bool union_else_covers_payload_expr(Expr *value, ExprMatchCase *cases) {
    if (!value || value->kind != EXPR_IDENTIFIER || !value->type) return false;
    Type *t = value->type;
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    Decl *U = find_union_enum(t);
    if (!U) return false;
    for (Variant *v = U->as.enum_decl.variants ? U->as.enum_decl.variants->next : NULL; v; v = v->next) {
        if (!v->name) continue;
        bool covered = false;
        for (ExprMatchCase *c = cases; c && !covered; c = c->next) {
            if (!c->patterns) continue;
            for (ExprList *p = c->patterns; p; p = p->next)
                if (pattern_matches_variant(p->expr, v->name)) { covered = true; break; }
        }
        if (!covered) return false;
    }
    return true;
}

static void sema_union_coerce(Expr **slot, Type *target) {
    if (!slot || !*slot || !target) return;
    // A union-returning call's result type may still be a raw TYPE_UNION (its
    // type_func was cached before signature lowering) — lower both sides so a
    // same-union assignment matches instead of mis-firing the `some` wrap.
    if (target->kind == TYPE_UNION) target = mono_resolve_type_apps(target);
    if ((*slot)->type && (*slot)->type->kind == TYPE_UNION)
        (*slot)->type = mono_resolve_type_apps((*slot)->type);
    Decl *U = find_union_enum(target);
    if (!U) return;
    Expr *e = *slot;
    Type *uty = type_simple(sema_arena, U->as.enum_decl.type_name);
    // Payload-marker construction: `Marker(args)` where Marker is a fielded variant
    // of U (not the internal `__payload`) → rewrite to U.Marker(args). Placed before
    // the guards so a bare-marker call, however it resolved, is normalized to the
    // canonical constructor (consistent naming with the enum's own definition).
    if (e->kind == EXPR_CALL && e->as.call_expr.callee &&
        e->as.call_expr.callee->kind == EXPR_IDENTIFIER) {
        // The resolver has already mangled the callee to `<module>_<enum>_<Marker>`
        // (module-prefixed), which mismatches the synthetic enum's unprefixed
        // constructor def. Match a fielded marker by the `_<Marker>` suffix and
        // re-build the call as U.Marker(args) — the same expr_member path the
        // nullary markers use, which emits the unprefixed, def-consistent name.
        // The marker is the variant the resolver recorded on the callee (I.105), by its own name.
        Variant *cv = e->as.call_expr.callee->as.identifier_expr.variant;
        Id *cn = cv ? cv->name : NULL;
        for (Variant *v = U->as.enum_decl.variants; v && cn; v = v->next) {
            if (!v->fields) continue;
            if (v->name->length == 9 && memcmp(v->name->name, "__payload", 9) == 0) continue;
            isize vl = v->name->length;
            if (cn->length == vl && memcmp(cn->name, v->name->name, (size_t)vl) == 0) {
                Expr *tgt = expr_type(sema_arena, uty); tgt->decl = U;
                Expr *pw = expr_member(sema_arena, tgt, v->name);
                Expr *call = expr_call(sema_arena, pw, e->as.call_expr.args);
                sema_infer_expr(call);
                *slot = call;
                return;
            }
        }
    }
    if (e->type && core_identical(e->type, target)) return;   // already exactly this union
    // A bare marker is matched against the union it is coerced into before the guard below, which
    // would otherwise keep a marker the resolver bound to ANOTHER union that declares the same name
    // (I.97).
    Id *marker = union_match_marker(U, e);
    if (marker) {                                             // bare marker → U.marker
        Expr *tgt = expr_type(sema_arena, uty); tgt->decl = U;   // member handler keys on target->decl
        Expr *m = expr_member(sema_arena, tgt, marker);
        sema_infer_expr(m);
        *slot = m;
        return;
    }
    if (e->type && find_union_enum(e->type)) return;          // already SOME union value — don't re-wrap
    // payload value → U.__payload(value) — ONLY when e is exactly the payload
    // type. Anything else (a union value, a type mismatch, or untyped) is left to
    // check_conversion so it can pass a same-union assignment or report the error.
    Variant *sv = U->as.enum_decl.variants;   // the payload variant is first
    Type *payload = (sv && sv->fields && sv->fields->decl && sv->fields->decl->kind == DECL_VARIABLE)
                    ? sv->fields->decl->as.variable_decl.type : NULL;
    if (!e->type || !payload || !types_equal_exact(e->type, payload)) return;
    Expr *tgt = expr_type(sema_arena, uty); tgt->decl = U;
    Expr *pw = expr_member(sema_arena, tgt, sv->name);   // the payload variant, by its own name
    Expr *call = expr_call(sema_arena, pw, expr_list(sema_arena, e));
    sema_infer_expr(call);
    *slot = call;
}

/*─────────────────────────────────────────────────────────────────╗
│ Public entry: call this before emit                             │
╚─────────────────────────────────────────────────────────────────*/

// L3: recursive body scanner for affine assignments.
// Collects x = x ± c patterns across nested if/else branches.
// If a variable has updates with DIFFERENT signs (both + and -) it is not monotone
// and is excluded. Variables with SAME-sign updates only are registered.
#define MAX_AFFINE_L3 32
static void l3_scan_affine(StmtList *body, Id **vars, long long *steps,
                            Range *inits, int *n, int max, RangeTable *ranges) {
    for (StmtList *b = body; b; b = b->next) {
        Stmt *s = b->stmt;
        if (!s) continue;
        Id *v = NULL; long long step = 0;
        if (sema_is_affine_assign(s, &v, &step)) {
            // Check for conflict: same var with opposite sign
            bool conflict = false;
            for (int i = 0; i < *n; i++) {
                if (vars[i] && vars[i]->length == v->length &&
                    memcmp(vars[i]->name, v->name, v->length) == 0) {
                    // Same var seen before — conflict if sign differs
                    if ((steps[i] > 0) != (step > 0)) {
                        vars[i] = NULL; // mark as conflicted (not monotone)
                    }
                    conflict = true; break;
                }
            }
            if (!conflict && *n < max) {
                vars[*n] = v; steps[*n] = step;
                inits[*n] = ranges ? range_get(ranges, v) : range_unknown();
                (*n)++;
            }
        } else if (s->kind == STMT_IF) {
            l3_scan_affine(s->as.if_stmt.then_body, vars, steps, inits, n, max, ranges);
            l3_scan_affine(s->as.if_stmt.else_branch, vars, steps, inits, n, max, ranges);
        }
    }
}

// L3 MASK invariant: a variable whose EVERY assignment in the loop body is
// `v = X & C` (C a non-negative literal mask) is invariantly in [0, C] after any
// assignment — the masked ring-index / open-addressing idiom (`h = (h + 1) & 63`).
// A var with ANY non-masked assignment is EXCLUDED (excl[i]=true): the invariant
// can no longer be guaranteed. caps[i] holds the max mask seen.
static void l3_scan_masked(StmtList *body, Id **vars, int64_t *caps, bool *excl,
                           int *n, int max) {
    for (StmtList *b = body; b; b = b->next) {
        Stmt *s = b->stmt; if (!s) continue;
        if (s->kind == STMT_ASSIGN && s->as.assign_stmt.target &&
            s->as.assign_stmt.target->kind == EXPR_IDENTIFIER) {
            Id *v = s->as.assign_stmt.target->as.identifier_expr.id;
            Expr *rhs = s->as.assign_stmt.expr;
            int64_t cap = -1;   // -1 = this assignment is NOT a `& const` mask
            if (rhs && rhs->kind == EXPR_BINARY && rhs->as.binary_expr.op == TOKEN_AMPERSAND) {
                Expr *l = rhs->as.binary_expr.left, *r = rhs->as.binary_expr.right;
                if (r && r->kind == EXPR_LITERAL && r->as.literal_expr.value >= 0)
                    cap = r->as.literal_expr.value;
                else if (l && l->kind == EXPR_LITERAL && l->as.literal_expr.value >= 0)
                    cap = l->as.literal_expr.value;
            }
            int idx = -1;
            for (int i = 0; i < *n; i++)
                if (vars[i] && vars[i]->length == v->length &&
                    memcmp(vars[i]->name, v->name, v->length) == 0) { idx = i; break; }
            if (idx < 0) {
                if (*n < max) { idx = (*n)++; vars[idx] = v; caps[idx] = cap; excl[idx] = (cap < 0); }
            } else if (cap < 0) {
                excl[idx] = true;                        // a non-masked assignment
            } else if (cap > caps[idx]) {
                caps[idx] = cap;                         // widen to the largest mask
            }
        } else if (s->kind == STMT_IF) {
            l3_scan_masked(s->as.if_stmt.then_body, vars, caps, excl, n, max);
            l3_scan_masked(s->as.if_stmt.else_branch, vars, caps, excl, n, max);
        } else if (s->kind == STMT_WHILE) {
            l3_scan_masked(s->as.while_stmt.body, vars, caps, excl, n, max);
        }
    }
}

// L3: check if ptr_id is ONLY decremented at the top level of body (not in if/else).
// Unconditionally decremented pointers decrement every iteration, not conditionally.
static bool l3_is_unconditional_decrement(StmtList *body, Id *pid) {
    bool found_top = false, found_nested = false;
    for (StmtList *b = body; b; b = b->next) {
        Stmt *s = b->stmt;
        if (!s) continue;
        Id *v = NULL; long long step = 0;
        if (sema_is_affine_assign(s, &v, &step) && step < 0 &&
            v && v->length == pid->length && memcmp(v->name, pid->name, v->length) == 0) {
            found_top = true;
        } else if (s->kind == STMT_IF) {
            // Scan then + else branches for nested decrements
            for (StmtList *tb = s->as.if_stmt.then_body; tb; tb = tb->next) {
                Id *v2 = NULL; long long s2 = 0;
                if (sema_is_affine_assign(tb->stmt, &v2, &s2) && s2 < 0 &&
                    v2 && v2->length == pid->length && memcmp(v2->name, pid->name, v2->length) == 0)
                    found_nested = true;
            }
            for (StmtList *eb = s->as.if_stmt.else_branch; eb; eb = eb->next) {
                Id *v2 = NULL; long long s2 = 0;
                if (sema_is_affine_assign(eb->stmt, &v2, &s2) && s2 < 0 &&
                    v2 && v2->length == pid->length && memcmp(v2->name, pid->name, v2->length) == 0)
                    found_nested = true;
            }
        }
    }
    return found_top && !found_nested;
}

// Auto-measure: check if body contains p = p - k (ptr decrement) for a given ptr id.
static bool body_has_ptr_decrement(StmtList *body, Id *pid) {
    for (StmtList *l = body; l; l = l->next) {
        Stmt *s = l->stmt;
        if (!s) continue;
        if (s->kind == STMT_ASSIGN) {
            Expr *tgt = s->as.assign_stmt.target;
            Expr *val = s->as.assign_stmt.expr;
            if (tgt && tgt->kind == EXPR_IDENTIFIER) {
                Id *tid = tgt->as.identifier_expr.id;
                if (tid->length == pid->length && memcmp(tid->name, pid->name, pid->length) == 0) {
                    if (val && val->kind == EXPR_BINARY && val->as.binary_expr.op == TOKEN_MINUS) {
                        Expr *vlhs = val->as.binary_expr.left;
                        if (vlhs && vlhs->kind == EXPR_IDENTIFIER) {
                            Id *vid = vlhs->as.identifier_expr.id;
                            if (vid->length == pid->length && memcmp(vid->name, pid->name, pid->length) == 0)
                                return true;
                        }
                    }
                }
            }
        }
        if (s->kind == STMT_IF) {
            if (body_has_ptr_decrement(s->as.if_stmt.then_body, pid)) return true;
            if (body_has_ptr_decrement(s->as.if_stmt.else_branch, pid)) return true;
        }
    }
    return false;
}

// P0 (memory safety): the affine post-loop recap assumes the loop runs EXACTLY
// `end-start` times and steps each affine var once per iteration. That is false
// when the body can exit early or skip iterations: `break`/`continue`/`return`
// invalidate the iteration count (a var reaches a SMALLER final value than the
// recap computes → the compiler then "proves" an out-of-bounds index safe —
// ASan-confirmed). Return true if the recap must be discarded (fall back to the
// sound widened range). Recursing into nested loops is a safe over-approximation.
static bool loop_body_defeats_affine_recap(StmtList *body) {
    for (StmtList *b = body; b; b = b->next) {
        Stmt *s = b->stmt;
        if (!s) continue;
        switch (s->kind) {
            case STMT_BREAK: case STMT_CONTINUE: case STMT_RETURN: return true;
            case STMT_IF:
                if (loop_body_defeats_affine_recap(s->as.if_stmt.then_body)) return true;
                if (loop_body_defeats_affine_recap(s->as.if_stmt.else_branch)) return true;
                break;
            case STMT_MATCH:
                for (StmtMatchCase *c = s->as.match_stmt.cases; c; c = c->next)
                    if (loop_body_defeats_affine_recap(c->body)) return true;
                break;
            case STMT_UNSAFE:
                if (loop_body_defeats_affine_recap(s->as.unsafe_stmt.body)) return true;
                break;
            case STMT_FOR:
                if (loop_body_defeats_affine_recap(s->as.for_stmt.body)) return true;
                break;
            case STMT_WHILE:
                if (loop_body_defeats_affine_recap(s->as.while_stmt.body)) return true;
                break;
            default: break;
        }
    }
    return false;
}

// L3 lower bound: mark `l3_lower_dead` on pointer in-guards where the lower-bound
// check `ptr >= arr_base` is provably always true, enabling GCC memcpy detection.
//
// Strategy A (algebraic): for ptr P with init index k_P and others with sum k_others:
//   eval(k_P - k_others, ranges).min >= 0 → lower bound dead.
//   Covers: out.init = (m+n-1) vs p1.init+p2.init = (m-1)+(n-1) → diff = 1 >= 0 ✓
//
// Strategy B (co-decrement): if ALL monotone ptrs in condition decrement unconditionally
//   (every iteration) → they stay in sync → lower bounds are mutually implied → dead.
//   Covers second loop: p2 and out both unconditionally decrement together.
static void l3_mark_dead_lower_bounds(Expr *cond, StmtList *body) {
    if (!cond) return;

    // Collect all `p in arr` pointer in-guards in this condition
    #define MAX_PTR_CONDS 8
    Expr *cond_ptrs[MAX_PTR_CONDS]; int n_conds = 0;
    // Recursive collection from AND chain
    Expr *stack[32]; int top = 0; stack[top++] = cond;
    while (top > 0) {
        Expr *e = stack[--top];
        if (!e || e->kind != EXPR_BINARY) continue;
        if (e->as.binary_expr.op == TOKEN_KEYWORD_AND) {
            if (top < 30) { stack[top++] = e->as.binary_expr.left; stack[top++] = e->as.binary_expr.right; }
        } else if (e->as.binary_expr.op == TOKEN_KEYWORD_IN) {
            Expr *lhs = e->as.binary_expr.left;
            if (lhs && lhs->type && lhs->type->kind == TYPE_POINTER && n_conds < MAX_PTR_CONDS)
                cond_ptrs[n_conds++] = e; // the whole `p in arr` expr
        }
    }
    if (n_conds == 0) return;

    // Strategy B: co-decrement — all ptrs unconditionally decremented
    bool all_unconditional = true;
    for (int i = 0; i < n_conds; i++) {
        Expr *lhs = cond_ptrs[i]->as.binary_expr.left;
        if (lhs->kind != EXPR_IDENTIFIER) { all_unconditional = false; break; }
        Id *pid = lhs->as.identifier_expr.id;
        if (!l3_is_unconditional_decrement(body, pid)) { all_unconditional = false; break; }
    }
    if (all_unconditional && n_conds >= 2) {
        // All pointers decrement every iteration → they stay in sync.
        // Mark lower bounds dead ONLY for pointers in MUTABLE arrays (output pointers).
        // Read-only input pointers (const arr) retain their lower-bound check as the
        // true termination condition — eliminating them would cause infinite loops.
        for (int i = 0; i < n_conds; i++) {
            Expr *rhs = cond_ptrs[i]->as.binary_expr.right;
            if (!rhs) continue;
            Type *arr_ty = rhs->type ? sema_unwrap_type(rhs->type) : NULL;
            // Mutable array param (var *T[]): its associated pointer is "output"
            // and its lower bound is implied by the input pointer's condition.
            bool is_mutable_arr = arr_ty && arr_ty->mode == MODE_MUTABLE;
            if (is_mutable_arr)
                cond_ptrs[i]->as.binary_expr.l3_lower_dead = true;
        }
        return;
    }

    // Strategy A: algebraic — for each ptr P, check k_P - sum(k_others) >= 0
    for (int i = 0; i < n_conds; i++) {
        Expr *lhs = cond_ptrs[i]->as.binary_expr.left;
        if (lhs->kind != EXPR_IDENTIFIER) continue;
        Id *pid = lhs->as.identifier_expr.id;

        // Find init_idx for this pointer
        Expr *my_idx = NULL;
        for (PtrInitIdxEntry *pie = sema_ptr_init_idx; pie; pie = pie->next) {
            if (pie->ptr_id->length == pid->length &&
                memcmp(pie->ptr_id->name, pid->name, pid->length) == 0) {
                my_idx = pie->init_idx; break;
            }
        }
        if (!my_idx) continue;

        // Build sum of OTHER ptrs' init indices
        Expr *sum_others = NULL;
        for (int j = 0; j < n_conds; j++) {
            if (j == i) continue;
            Expr *other_lhs = cond_ptrs[j]->as.binary_expr.left;
            if (other_lhs->kind != EXPR_IDENTIFIER) continue;
            Id *opid = other_lhs->as.identifier_expr.id;
            Expr *other_idx = NULL;
            for (PtrInitIdxEntry *pie = sema_ptr_init_idx; pie; pie = pie->next) {
                if (pie->ptr_id->length == opid->length &&
                    memcmp(pie->ptr_id->name, opid->name, opid->length) == 0) {
                    other_idx = pie->init_idx; break;
                }
            }
            if (!other_idx) { sum_others = NULL; break; } // can't build sum
            if (!sum_others) sum_others = other_idx;
            else sum_others = expr_binary(sema_arena, TOKEN_PLUS, sum_others, other_idx);
        }
        // Single-pointer loop: the lower bound is the termination condition itself — never dead.
        // Multi-pointer: skip if we couldn't build sum_others for this pointer.
        if (!sum_others) continue;

        // Evaluate diff = my_idx - sum_others
        Expr *diff_expr = expr_binary(sema_arena, TOKEN_MINUS, my_idx, sum_others);
        Range diff = sema_eval_range(diff_expr, sema_ranges);
        if (diff.known && diff.min >= 0) {
            // Lower bound provably dead: ptr.offset >= other_offsets_sum >= 0
            cond_ptrs[i]->as.binary_expr.l3_lower_dead = true;
        }
    }
}

// L3: walk the while condition and mark `l3_upper_dead` on pointer in-guards
// where L3 proves the upper bound (ptr < arr + arr_len) is always true.
static void l3_mark_dead_upper_bounds(Expr *cond, PtrMonotoneEntry *monotone) {
    if (!cond || cond->kind != EXPR_BINARY) return;
    if (cond->as.binary_expr.op == TOKEN_KEYWORD_AND) {
        l3_mark_dead_upper_bounds(cond->as.binary_expr.left, monotone);
        l3_mark_dead_upper_bounds(cond->as.binary_expr.right, monotone);
    } else if (cond->as.binary_expr.op == TOKEN_KEYWORD_IN) {
        Expr *lhs = cond->as.binary_expr.left;
        Expr *rhs = cond->as.binary_expr.right;
        if (lhs && lhs->type && lhs->type->kind == TYPE_POINTER &&
            lhs->kind == EXPR_IDENTIFIER) {
            Id *pid = lhs->as.identifier_expr.id;
            for (PtrMonotoneEntry *e = monotone; e; e = e->next) {
                if (e->ptr_id->length == pid->length &&
                    memcmp(e->ptr_id->name, pid->name, pid->length) == 0 &&
                    expr_struct_equal(e->arr_expr, rhs)) {
                    cond->as.binary_expr.l3_upper_dead = true;
                    break;
                }
            }
        }
    }
}

// L3 pointer monotone analysis: detect `p = p - 1` for pointer vars.
// Registers p in sema_ptr_monotone so the emit can skip the upper-bound check.
static void l3_register_ptr_monotone(StmtList *body) {
    for (StmtList *b = body; b; b = b->next) {
        Stmt *s = b->stmt;
        if (!s) continue;
        if (s->kind == STMT_ASSIGN) {
            Expr *tgt = s->as.assign_stmt.target;
            Expr *rhs = s->as.assign_stmt.expr;
            // Pattern: p = p - 1 where p is TYPE_POINTER
            if (tgt && tgt->kind == EXPR_IDENTIFIER &&
                tgt->type && tgt->type->kind == TYPE_POINTER &&
                rhs && rhs->kind == EXPR_BINARY &&
                rhs->as.binary_expr.op == TOKEN_MINUS) {
                Expr *l = rhs->as.binary_expr.left;
                Expr *r = rhs->as.binary_expr.right;
                // l must be same identifier as tgt, r must be literal 1
                if (l && l->kind == EXPR_IDENTIFIER && r && r->kind == EXPR_LITERAL &&
                    r->as.literal_expr.value > 0) {
                    Id *pid = tgt->as.identifier_expr.id;
                    Id *lid = l->as.identifier_expr.id;
                    if (pid->length == lid->length &&
                        memcmp(pid->name, lid->name, pid->length) == 0) {
                        // Find this pointer's associated array from active in-guards
                        for (InGuardEntry *ig = sema_in_guards; ig; ig = ig->next) {
                            if (!ig->is_ptr_guard) continue;
                            if (ig->index && ig->index->kind == EXPR_IDENTIFIER) {
                                Id *gid = ig->index->as.identifier_expr.id;
                                if (gid->length == pid->length &&
                                    memcmp(gid->name, pid->name, pid->length) == 0) {
                                    // Found: p is monotone non-increasing in arr
                                    // Check not already registered
                                    bool dup = false;
                                    for (PtrMonotoneEntry *e = sema_ptr_monotone; e; e = e->next) {
                                        if (e->ptr_id->length == pid->length &&
                                            memcmp(e->ptr_id->name, pid->name, pid->length) == 0) {
                                            dup = true; break;
                                        }
                                    }
                                    if (!dup) {
                                        PtrMonotoneEntry *entry = arena_push_aligned(sema_arena, PtrMonotoneEntry);
                                        entry->ptr_id = pid;
                                        entry->arr_expr = ig->container;
                                        // init_idx: look up from sema_ptr_init_idx
                                        entry->init_idx = NULL;
                                        for (PtrInitIdxEntry *pie = sema_ptr_init_idx; pie; pie = pie->next) {
                                            if (pie->ptr_id->length == pid->length &&
                                                memcmp(pie->ptr_id->name, pid->name, pid->length) == 0) {
                                                entry->init_idx = pie->init_idx; break;
                                            }
                                        }
                                        // unconditional: decrement only at top level?
                                        entry->unconditional = l3_is_unconditional_decrement(body, pid);
                                        entry->next = sema_ptr_monotone;
                                        sema_ptr_monotone = entry;
                                    }
                                    break;
                                }
                            }
                        }
                    }
                }
            }
        } else if (s->kind == STMT_IF) {
            l3_register_ptr_monotone(s->as.if_stmt.then_body);
            l3_register_ptr_monotone(s->as.if_stmt.else_branch);
        }
    }
}

// Helper to widen variables modified in a loop to unknown
// S15 (VRA L3): affine pattern detection.
// Returns true if the statement is `x = x + c` or `x = x - c` (literal c),
// setting *out_var, *out_step (positive for +, negative for -).
static bool sema_is_affine_assign(Stmt *s, Id **out_var, long long *out_step) {
    if (!s || s->kind != STMT_ASSIGN) return false;
    Expr *t = s->as.assign_stmt.target;
    Expr *e = s->as.assign_stmt.expr;
    if (!t || !e || t->kind != EXPR_IDENTIFIER || e->kind != EXPR_BINARY) return false;
    TokenKind op = e->as.binary_expr.op;
    if (op != TOKEN_PLUS && op != TOKEN_MINUS) return false;
    Expr *l = e->as.binary_expr.left;
    Expr *r = e->as.binary_expr.right;
    if (!l || !r) return false;
    // Pattern: x = x +/- LIT, or x = LIT + x (commutative for +).
    Id *vt = t->as.identifier_expr.id;
    bool match_xc = (l->kind == EXPR_IDENTIFIER
        && l->as.identifier_expr.id->length == vt->length
        && memcmp(l->as.identifier_expr.id->name, vt->name, vt->length) == 0
        && r->kind == EXPR_LITERAL);
    bool match_cx = (op == TOKEN_PLUS
        && r->kind == EXPR_IDENTIFIER
        && r->as.identifier_expr.id->length == vt->length
        && memcmp(r->as.identifier_expr.id->name, vt->name, vt->length) == 0
        && l->kind == EXPR_LITERAL);
    if (!match_xc && !match_cx) return false;
    long long c = match_xc ? l->as.literal_expr.value /* but we want r */ : 0;
    if (match_xc) c = r->as.literal_expr.value;
    else c = l->as.literal_expr.value;
    *out_var = vt;
    *out_step = (op == TOKEN_MINUS) ? -c : c;
    return true;
}

static void sema_widen_loop(StmtList *body, RangeTable *t) {
    for (StmtList *l = body; l; l = l->next) {
        Stmt *s = l->stmt;
        if (!s) continue;
        switch (s->kind) {
            case STMT_ASSIGN:
                if (s->as.assign_stmt.target->kind == EXPR_IDENTIFIER) {
                     range_set(t, s->as.assign_stmt.target->as.identifier_expr.id, range_unknown());
                }
                break;
            case STMT_IF:
                sema_widen_loop(s->as.if_stmt.then_body, t);
                sema_widen_loop(s->as.if_stmt.else_branch, t);
                break;
            case STMT_FOR:
                sema_widen_loop(s->as.for_stmt.body, t);
                break;
            case STMT_WHILE:
                sema_widen_loop(s->as.while_stmt.body, t);
                break;
            case STMT_MATCH:
                 for (StmtMatchCase *c = s->as.match_stmt.cases; c; c = c->next) {
                     sema_widen_loop(c->body, t);
                 }
                 break;
            default: break;
        }
    }
}

// Does `body` contain a `break` that targets the CURRENT loop level? A break inside
// a nested while/for breaks that inner loop, so it does not affect this loop's exit
// condition — those are skipped. (A `continue` re-checks the condition, so it is
// harmless too.) Used to decide whether the negated loop condition may be assumed
// after the loop: with no such break, the loop exits only when the condition is false.
static bool stmts_have_toplevel_break(StmtList *body);
static bool stmt_has_toplevel_break(Stmt *s) {
    if (!s) return false;
    switch (s->kind) {
        case STMT_BREAK: return true;
        case STMT_IF:
            return stmts_have_toplevel_break(s->as.if_stmt.then_body) ||
                   stmts_have_toplevel_break(s->as.if_stmt.else_branch);
        case STMT_MATCH:
            for (StmtMatchCase *c = s->as.match_stmt.cases; c; c = c->next)
                if (stmts_have_toplevel_break(c->body)) return true;
            return false;
        case STMT_UNSAFE: return stmts_have_toplevel_break(s->as.unsafe_stmt.body);
        // Nested loops capture their own break — do not descend.
        case STMT_WHILE: case STMT_FOR: return false;
        default: return false;
    }
}
static bool stmts_have_toplevel_break(StmtList *body) {
    for (; body; body = body->next)
        if (stmt_has_toplevel_break(body->stmt)) return true;
    return false;
}

/*─────────────────────────────────────────────────────────────────────────────╗
│ Inductive loop-invariant bounds (VRA)                                         │
│                                                                               │
│ The blanket widen-to-unknown (sema_widen_loop) discards the range of every    │
│ variable a loop body assigns. For a var whose bound is actually an INDUCTIVE  │
│ INVARIANT — preserved by every path through the body under the guard — that   │
│ is needlessly imprecise. Binary search is the canonical case: `hi` starts at  │
│ `len` and every `hi = mid` keeps `hi <= len`; `lo` starts at 0 and stays      │
│ `>= 0`; the guard keeps `lo < hi`. Recovering `0 <= lo < hi <= len` is what   │
│ lets the midpoint index `a[lo+(hi-lo)/2]` prove in bounds inside the loop.    │
│                                                                               │
│ Method (sound, fail-closed): abstract-interpret the body over intervals from  │
│ a candidate invariant, widen the candidate by joining the one-step image, and │
│ VERIFY it is inductive (body(C ∧ guard) ⊆ C). Only a verified invariant is    │
│ applied (intersected with the widened range); anything unproven stays widened │
│ to unknown. Bounded iterations. The executor models only assignment, local    │
│ var-decls, and if/else joins; ANY other statement bails the whole var set, so │
│ no unmodeled mutation can silently over-tighten a range.                      │
╚─────────────────────────────────────────────────────────────────────────────*/
#define LIV_MAX_VARS 16

// Collect (dedup) the identifiers a body assigns — top-level + nested branches.
static void liv_collect(StmtList *body, Id **vars, int *n, int max) {
    for (StmtList *l = body; l; l = l->next) {
        Stmt *s = l->stmt; if (!s) continue;
        switch (s->kind) {
            case STMT_ASSIGN:
                if (s->as.assign_stmt.target->kind == EXPR_IDENTIFIER) {
                    Id *v = s->as.assign_stmt.target->as.identifier_expr.id;
                    bool seen = false;
                    for (int i = 0; i < *n; i++) if (vars[i] == v) seen = true;
                    if (!seen && *n < max) vars[(*n)++] = v;
                }
                break;
            case STMT_IF:
                liv_collect(s->as.if_stmt.then_body, vars, n, max);
                liv_collect(s->as.if_stmt.else_branch, vars, n, max);
                break;
            case STMT_FOR:   liv_collect(s->as.for_stmt.body, vars, n, max); break;
            case STMT_WHILE: liv_collect(s->as.while_stmt.body, vars, n, max); break;
            case STMT_MATCH:
                for (StmtMatchCase *c = s->as.match_stmt.cases; c; c = c->next)
                    liv_collect(c->body, vars, n, max);
                break;
            default: break;
        }
    }
}

static bool liv_exec(StmtList *body, RangeTable *t, Id **vars, int nv);

// The executor models arithmetic over SIGNED intervals, but loop-index vars are
// unsigned (usize). An unsigned SUBTRACTION that underflows (`mid - 1` at
// mid = 0) wraps to a huge value — yet the signed model shows a small negative
// range `[-1, …]`, which would fool the invariant into thinking the var stays
// bounded (a real stack-buffer-underflow was fuzzed out this way). Any computed
// range that dips below 0 signals a possible unsigned wrap: abstract it to
// unknown. This can only make the invariant HARDER to prove (bail → stay
// widened → the index reject stands), never over-tighten — so it is sound for
// signed vars too (at worst a precision loss). Overflow ABOVE (wrap of an
// addition) makes the model show a LARGE max, which rejects the index anyway.
static Range liv_clamp(Range r) {
    if (!r.known || r.min < 0) return range_unknown();
    return r;
}

// Execute one if/else, joining the two branch outcomes for each tracked var.
// The range table is push-based: saving/restoring head+constraints pops every
// change since, so each branch runs from the same clean prestate.
static bool liv_exec_if(Stmt *s, RangeTable *t, Id **vars, int nv) {
    Range pre[LIV_MAX_VARS];
    for (int i = 0; i < nv; i++) pre[i] = range_get(t, vars[i]);
    RangeEntry *h0 = t->head; ConstraintEntry *c0 = t->constraints;

    // THEN branch (guard refines).
    sema_apply_constraint(s->as.if_stmt.cond, t);
    if (!liv_exec(s->as.if_stmt.then_body, t, vars, nv)) return false;
    Range thenR[LIV_MAX_VARS];
    for (int i = 0; i < nv; i++) thenR[i] = range_get(t, vars[i]);
    t->head = h0; t->constraints = c0;   // reset to prestate

    // ELSE branch (negated guard); absent else = vars unchanged (prestate).
    Range elseR[LIV_MAX_VARS];
    if (s->as.if_stmt.else_branch) {
        sema_apply_negated_constraint(s->as.if_stmt.cond, t);
        if (!liv_exec(s->as.if_stmt.else_branch, t, vars, nv)) return false;
        for (int i = 0; i < nv; i++) elseR[i] = range_get(t, vars[i]);
        t->head = h0; t->constraints = c0;
    } else {
        for (int i = 0; i < nv; i++) elseR[i] = pre[i];
    }

    for (int i = 0; i < nv; i++)
        range_set(t, vars[i], range_join(thenR[i], elseR[i]));
    return true;
}

// Abstract-interpret a body over intervals. Returns false (bail) on any
// statement the executor does not model, so an unmodeled mutation of a tracked
// var can never be silently ignored.
static bool liv_exec(StmtList *body, RangeTable *t, Id **vars, int nv) {
    for (StmtList *l = body; l; l = l->next) {
        Stmt *s = l->stmt; if (!s) continue;
        switch (s->kind) {
            case STMT_ASSIGN: {
                Expr *tg = s->as.assign_stmt.target;
                if (tg->kind != EXPR_IDENTIFIER) return false; // unmodeled target
                range_set(t, tg->as.identifier_expr.id,
                          liv_clamp(sema_eval_range(s->as.assign_stmt.expr, t)));
                break;
            }
            case STMT_VAR:
                if (s->as.var_stmt.name && s->as.var_stmt.expr)
                    range_set(t, s->as.var_stmt.name,
                              liv_clamp(sema_eval_range(s->as.var_stmt.expr, t)));
                break;
            case STMT_IF:
                if (!liv_exec_if(s, t, vars, nv)) return false;
                break;
            default:
                return false; // any other construct → bail (sound)
        }
    }
    return true;
}

// Compute a verified inductive invariant for the loop vars and TIGHTEN their
// (already-widened) ranges in `t`. No-op unless every tracked var's invariant
// is proven inductive; only tightens, never loosens.
static void sema_apply_loop_invariant(StmtList *body, Expr *cond, RangeTable *t,
                                      Id **vars, Range *entry, int nv) {
    if (nv <= 0 || nv > LIV_MAX_VARS) return;
    Range C[LIV_MAX_VARS];
    for (int i = 0; i < nv; i++) {
        if (!entry[i].known) return;   // no seed → give up (stay widened)
        C[i] = entry[i];
    }

    const int K = 6;
    bool inductive = false;
    for (int iter = 0; iter < K && !inductive; iter++) {
        RangeEntry *h0 = t->head; ConstraintEntry *c0 = t->constraints;
        for (int i = 0; i < nv; i++) range_set(t, vars[i], C[i]);
        if (cond) sema_apply_constraint(cond, t);
        bool ok = liv_exec(body, t, vars, nv);
        Range R[LIV_MAX_VARS];
        if (ok) for (int i = 0; i < nv; i++) R[i] = range_get(t, vars[i]);
        t->head = h0; t->constraints = c0;   // restore
        if (!ok) return;

        bool sub = true;
        for (int i = 0; i < nv; i++) {
            if (!R[i].known || R[i].min < C[i].min || R[i].max > C[i].max) { sub = false; break; }
        }
        if (sub) { inductive = true; break; }
        for (int i = 0; i < nv; i++) {
            if (!R[i].known) return;         // widened to unknown → useless, bail
            C[i] = range_join(C[i], R[i]);
        }
    }
    if (!inductive) return;

    for (int i = 0; i < nv; i++) {
        Range cur = range_get(t, vars[i]);
        Range nw = C[i];
        if (cur.known) {
            if (cur.min > nw.min) nw.min = cur.min;
            if (cur.max < nw.max) nw.max = cur.max;
        }
        if (nw.min <= nw.max) range_set(t, vars[i], nw);
    }
}

/*─────────────────────────────────────────────────────────────────────────────╗
│ Bounded-while termination verification                                       │
│ Self-contained: does NOT use VRA range table (which can't track struct fields)│
╚─────────────────────────────────────────────────────────────────────────────*/

// Structural equality for expressions (IDENTIFIER, MEMBER, LITERAL)
static bool expr_struct_equal(Expr *a, Expr *b) {
    if (!a || !b) return false;
    if (a->kind != b->kind) return false;
    switch (a->kind) {
        case EXPR_IDENTIFIER:
            return a->as.identifier_expr.id->length == b->as.identifier_expr.id->length &&
                   strncmp(a->as.identifier_expr.id->name,
                           b->as.identifier_expr.id->name,
                           a->as.identifier_expr.id->length) == 0;
        case EXPR_MEMBER:
            return expr_struct_equal(a->as.member_expr.target, b->as.member_expr.target) &&
                   a->as.member_expr.member->length == b->as.member_expr.member->length &&
                   strncmp(a->as.member_expr.member->name,
                           b->as.member_expr.member->name,
                           a->as.member_expr.member->length) == 0;
        case EXPR_LITERAL:
            return a->as.literal_expr.value == b->as.literal_expr.value;
        case EXPR_BINARY:
            // Structural equality of compound expressions (e.g. `i + 15`), so an
            // in-guard `(i + 15) in arr` matches the access `arr[i + 15]`.
            return a->as.binary_expr.op == b->as.binary_expr.op &&
                   expr_struct_equal(a->as.binary_expr.left,  b->as.binary_expr.left) &&
                   expr_struct_equal(a->as.binary_expr.right, b->as.binary_expr.right);
        default:
            return false;
    }
}

// --- Non-negativity: condition implies measure >= 0 ---

// Extract a comparison (a < b, a > b, etc.) from a possibly conjunctive condition.
// Tries both sides of `and`. Returns true if a relevant comparison was found.
typedef struct { Expr *lo; Expr *hi; bool strict; } MeasureCmp;

static bool measure_extract_cmp(Expr *cond, Expr *measure, MeasureCmp *out) {
    if (!cond) return false;
    if (cond->kind == EXPR_BINARY) {
        TokenKind op = cond->as.binary_expr.op;
        Expr *lhs = cond->as.binary_expr.left;
        Expr *rhs = cond->as.binary_expr.right;

        // Handle `and` conjunctions — try both sides
        if (op == TOKEN_KEYWORD_AND) {
            if (measure_extract_cmp(lhs, measure, out)) return true;
            if (measure_extract_cmp(rhs, measure, out)) return true;
            return false;
        }

        // Normalize to lo < hi or lo <= hi
        switch (op) {
            case TOKEN_ANGLE_BRACKET_LEFT:         // a < b
                out->lo = lhs; out->hi = rhs; out->strict = true; return true;
            case TOKEN_ANGLE_BRACKET_LEFT_EQUAL:   // a <= b
                out->lo = lhs; out->hi = rhs; out->strict = false; return true;
            case TOKEN_ANGLE_BRACKET_RIGHT:        // a > b => b < a
                out->lo = rhs; out->hi = lhs; out->strict = true; return true;
            case TOKEN_ANGLE_BRACKET_RIGHT_EQUAL:  // a >= b => b <= a
                out->lo = rhs; out->hi = lhs; out->strict = false; return true;
            default: break;
        }
    }
    return false;
}

static bool sema_verify_measure_nonneg(Expr *cond, Expr *measure) {
    if (!measure) return false;

    // Handle 'and' conjunctions — try each part of the condition
    if (cond && cond->kind == EXPR_BINARY && cond->as.binary_expr.op == TOKEN_KEYWORD_AND) {
        if (sema_verify_measure_nonneg(cond->as.binary_expr.left, measure)) return true;
        if (sema_verify_measure_nonneg(cond->as.binary_expr.right, measure)) return true;
    }

    // Sum measure: prove each addend >= 0 independently using the full condition.
    // Handles: (p1 - &arr1[0]) + (p2 - &arr2[0]) with condition (p1 in arr1) and (p2 in arr2)
    if (measure->kind == EXPR_BINARY && measure->as.binary_expr.op == TOKEN_PLUS) {
        if (sema_verify_measure_nonneg(cond, measure->as.binary_expr.left) &&
            sema_verify_measure_nonneg(cond, measure->as.binary_expr.right)) {
            return true;
        }
    }

    // Handle 'in' condition: idx in arr, measure = arr.len - idx
    // idx in arr => idx < arr.len => arr.len - idx >= 1 > 0
    if (cond && cond->kind == EXPR_BINARY && cond->as.binary_expr.op == TOKEN_KEYWORD_IN) {
        Expr *idx = cond->as.binary_expr.left;
        Expr *arr = cond->as.binary_expr.right;
        if (measure->kind == EXPR_BINARY && measure->as.binary_expr.op == TOKEN_MINUS) {
            Expr *m_hi = measure->as.binary_expr.left;
            Expr *m_lo = measure->as.binary_expr.right;
            // Index in-guard: arr.len - idx
            if (expr_struct_equal(m_lo, idx) &&
                m_hi->kind == EXPR_MEMBER &&
                m_hi->as.member_expr.member->length == 3 &&
                strncmp(m_hi->as.member_expr.member->name, "len", 3) == 0 &&
                expr_struct_equal(m_hi->as.member_expr.target, arr)) {
                return true;
            }
            // Pointer in-guard: ptr in arr, measure = ptr - &arr[0]
            // ptr - &arr[0] >= 0 when ptr in arr (ptr >= arr base)
            if (idx && idx->type && idx->type->kind == TYPE_POINTER) {
                if (expr_struct_equal(m_hi, idx)) {
                    // m_lo should be &arr[0] (EXPR_ADDR of arr[0])
                    if (m_lo->kind == EXPR_ADDR &&
                        m_lo->as.addr_expr.expr &&
                        m_lo->as.addr_expr.expr->kind == EXPR_INDEX) {
                        Expr *base = m_lo->as.addr_expr.expr->as.index_expr.target;
                        if (expr_struct_equal(base, arr)) return true;
                    }
                }
            }
        }
    }

    MeasureCmp cmp;
    if (!measure_extract_cmp(cond, measure, &cmp)) return false;

    // Pattern: measure == hi - lo  (condition gives lo < hi => hi - lo > 0)
    if (measure->kind == EXPR_BINARY && measure->as.binary_expr.op == TOKEN_MINUS) {
        if (expr_struct_equal(measure->as.binary_expr.left, cmp.hi) &&
            expr_struct_equal(measure->as.binary_expr.right, cmp.lo)) {
            return true;
        }
        // Offset condition: measure = hi - base, cond = (base + K) < hi (K literal).
        // Then hi - base > K, so hi - base >= K + 1 >= 0 when K >= -1. Covers the
        // common `while i + 1 < n decreasing n - i` (n - i >= 2 > 0).
        if (cmp.strict && cmp.lo && cmp.lo->kind == EXPR_BINARY &&
            (cmp.lo->as.binary_expr.op == TOKEN_PLUS || cmp.lo->as.binary_expr.op == TOKEN_MINUS) &&
            cmp.lo->as.binary_expr.right && cmp.lo->as.binary_expr.right->kind == EXPR_LITERAL &&
            expr_struct_equal(measure->as.binary_expr.left, cmp.hi) &&
            expr_struct_equal(measure->as.binary_expr.right, cmp.lo->as.binary_expr.left)) {
            int64_t K = cmp.lo->as.binary_expr.right->as.literal_expr.value;
            if (cmp.lo->as.binary_expr.op == TOKEN_MINUS) K = -K;   // cond lo == base + K
            if (K >= -1) return true;                              // hi - base >= K+1 >= 0
        }
    }

    // Pattern: measure is a single variable/expr that equals hi, and lo is literal >= 0
    // e.g.  while n > 0 : n   =>  lo=0, hi=n, strict, measure=n
    if (expr_struct_equal(measure, cmp.hi) && cmp.strict) {
        if (cmp.lo->kind == EXPR_LITERAL && cmp.lo->as.literal_expr.value >= 0) return true;
    }
    if (expr_struct_equal(measure, cmp.hi) && !cmp.strict) {
        if (cmp.lo->kind == EXPR_LITERAL && cmp.lo->as.literal_expr.value >= 0) return true;
    }

    return false;
}

// --- Strict decrease: body assignments decrease the measure ---

typedef struct { Expr *var; int polarity; } MeasureVar;
#define MAX_MEASURE_VARS 8

// Extract variables and their polarities from a measure expression.
// b - a  =>  b(+1), a(-1).     x  =>  x(+1).
// p - &arr[0]  =>  p(+1) only (addr term treated as constant base).
static int measure_extract_vars(Expr *m, MeasureVar *out, int max) {
    if (!m || max <= 0) return 0;

    if (m->kind == EXPR_IDENTIFIER || m->kind == EXPR_MEMBER) {
        out[0].var = m;
        out[0].polarity = +1;
        return 1;
    }

    if (m->kind == EXPR_BINARY) {
        if (m->as.binary_expr.op == TOKEN_MINUS) {
            // Special case: ptr - &arr[0] — treat the EXPR_ADDR as a constant.
            // Only the pointer variable (left side) is tracked in the measure.
            Expr *rhs_m = m->as.binary_expr.right;
            if (rhs_m && rhs_m->kind == EXPR_ADDR) {
                // ptr - &arr[0]: only ptr contributes, addr is constant
                return measure_extract_vars(m->as.binary_expr.left, out, max);
            }
            int n = measure_extract_vars(m->as.binary_expr.left, out, max);
            int old_n = n;
            n += measure_extract_vars(m->as.binary_expr.right, out + n, max - n);
            for (int i = old_n; i < n; i++) out[i].polarity *= -1;
            return n;
        }
        if (m->as.binary_expr.op == TOKEN_PLUS) {
            int n = measure_extract_vars(m->as.binary_expr.left, out, max);
            n += measure_extract_vars(m->as.binary_expr.right, out + n, max - n);
            return n;
        }
    }

    return 0;
}

static int measure_find_var(Expr *target, MeasureVar *vars, int nvar) {
    for (int i = 0; i < nvar; i++) {
        if (expr_struct_equal(target, vars[i].var)) return i;
    }
    return -1;
}

// Determine direction: does `target = rhs` increase (+1) or decrease (-1) target?
// Only handles: target = target + K, target = target - K, K + target  (K literal > 0)
// The while body + condition currently under termination analysis — set by
// sema_verify_bounded_while so assignment_direction can ask "is this step
// expression loop-invariant?" and "does the loop guard keep v >= 1?".
static StmtList *g_term_loop_body = NULL;
static Expr     *g_term_loop_cond = NULL;

// For a difference measure `A - B` (e.g. `hi - lo`), the two variables and the
// loop's body-local single-assignment defs (e.g. `var mid = lo + (hi-lo)/2`), so a
// measure-var assignment `hi = mid` / `lo = mid+1` can be understood by
// substituting mid. Set by sema_verify_bounded_while.
static Id *g_term_measure_a = NULL;   // the `+` variable of `A - B`
static Id *g_term_measure_b = NULL;   // the `-` variable
static Expr *g_term_measure_expr = NULL;
#define MAX_TERM_DEFS 16
static struct { Id *var; Expr *def; } g_term_defs[MAX_TERM_DEFS];
static int g_term_ndefs = 0;

// Substitute the recorded body-local defs into e (one level). Returns e unchanged
// when nothing applies. Uses sema_arena for rebuilt binary nodes.
static Expr *term_subst_locals(Expr *e) {
    if (!e) return e;
    if (e->kind == EXPR_IDENTIFIER) {
        Id *id = e->as.identifier_expr.id;
        for (int i = 0; i < g_term_ndefs; i++)
            if (g_term_defs[i].var->length == id->length &&
                memcmp(g_term_defs[i].var->name, id->name, (size_t)id->length) == 0)
                return g_term_defs[i].def;
        return e;
    }
    if (e->kind == EXPR_BINARY) {
        Expr *l = term_subst_locals(e->as.binary_expr.left);
        Expr *r = term_subst_locals(e->as.binary_expr.right);
        if (l == e->as.binary_expr.left && r == e->as.binary_expr.right) return e;
        return expr_binary(sema_arena, e->as.binary_expr.op, l, r);
    }
    return e;
}

// A linear form over the measure vars A, B plus a single `(A-B)/D` div-atom and a
// constant: value = ca*A + cb*B + cdiv*((A-B)/D) + k.  ok=false if e contains any
// term outside this shape (a different variable, a non-(A-B) division, a product…).
typedef struct { bool ok; int64_t ca, cb, cdiv, d, k; } TermLin;
static bool term_id_is(Expr *e, Id *v) {
    return e && e->kind == EXPR_IDENTIFIER &&
           e->as.identifier_expr.id->length == v->length &&
           memcmp(e->as.identifier_expr.id->name, v->name, (size_t)v->length) == 0;
}
static TermLin term_lin(Expr *e, Id *A, Id *B) {
    TermLin z = { true, 0,0,0,0,0 };
    if (!e) { z.ok = false; return z; }
    switch (e->kind) {
        case EXPR_LITERAL: z.k = (int64_t)e->as.literal_expr.value; return z;
        case EXPR_IDENTIFIER:
            if (term_id_is(e, A)) { z.ca = 1; return z; }
            if (term_id_is(e, B)) { z.cb = 1; return z; }
            z.ok = false; return z;
        case EXPR_BINARY: {
            TokenKind op = e->as.binary_expr.op;
            if (op == TOKEN_PLUS || op == TOKEN_MINUS) {
                TermLin l = term_lin(e->as.binary_expr.left, A, B);
                TermLin r = term_lin(e->as.binary_expr.right, A, B);
                if (!l.ok || !r.ok) { z.ok = false; return z; }
                int64_t s = (op == TOKEN_MINUS) ? -1 : 1;
                if (l.d && r.d && l.d != r.d) { z.ok = false; return z; }  // 2 different div-atoms
                z.d = l.d ? l.d : r.d;
                z.ca = l.ca + s*r.ca; z.cb = l.cb + s*r.cb;
                z.cdiv = l.cdiv + s*r.cdiv; z.k = l.k + s*r.k;
                return z;
            }
            if (op == TOKEN_SLASH && e->as.binary_expr.right &&
                e->as.binary_expr.right->kind == EXPR_LITERAL &&
                e->as.binary_expr.right->as.literal_expr.value >= 2) {
                Expr *num = e->as.binary_expr.left;
                if (num && num->kind == EXPR_BINARY && num->as.binary_expr.op == TOKEN_MINUS &&
                    term_id_is(num->as.binary_expr.left, A) &&
                    term_id_is(num->as.binary_expr.right, B)) {
                    z.cdiv = 1; z.d = (int64_t)e->as.binary_expr.right->as.literal_expr.value;
                    return z;
                }
            }
            z.ok = false; return z;
        }
        default: z.ok = false; return z;
    }
}

// Direction (`+1` up / `-1` down / `0` unknown) that the measure variable `target`
// moves on `target = rhs`, for a DIFFERENCE measure A-B, via body-local
// substitution + linear normalization. `rhs - target` is linearized to
// g(M) = ca*M + cdiv*(M/D) + k  (only when ca == -cb, i.e. the A/B part collapses to
// a multiple of M = A-B). g is monotone in M for the shapes that arise; evaluate it
// over M's proven range and, if strictly signed, that IS target's direction. This
// is what proves binary search: `hi=mid` (mid=lo+(hi-lo)/2) → g = M/2 - M <= -1;
// `lo=mid+1` → g = M/2 + 1 >= 1. SOUND & FAIL-CLOSED: any mismatch returns 0.
static int measure_diff_direction(Expr *target, Expr *rhs) {
    if (!g_term_measure_a || !g_term_measure_b || !g_term_measure_expr || !sema_ranges) return 0;
    if (!(term_id_is(target, g_term_measure_a) || term_id_is(target, g_term_measure_b))) return 0;
    Expr *rs = term_subst_locals(rhs);
    Expr *diff = expr_binary(sema_arena, TOKEN_MINUS, rs, target);  // change in target
    TermLin lf = term_lin(diff, g_term_measure_a, g_term_measure_b);
    if (!lf.ok || lf.ca != -lf.cb) return 0;      // must collapse to a function of M
    // M = A - B ranges over [1, M_max] WHILE the loop runs: the loop must have a
    // STRICT cond `B < A` (so M >= 1) — and M DESCENDS to 1 before exit, where a
    // division-based step is smallest. Evaluating at the entry M would be UNSOUND
    // (it accepts `lo = mid`, which makes no progress at M=1). So M=1 is the binding
    // case; require the strict-cond guarantee, then check g there.
    {
        MeasureCmp c;
        if (!measure_extract_cmp(g_term_loop_cond, g_term_measure_expr, &c) || !c.strict ||
            !term_id_is(c.lo, g_term_measure_b) || !term_id_is(c.hi, g_term_measure_a))
            return 0;   // cannot justify M >= 1 during the loop
    }
    Range Me = sema_eval_range(g_term_measure_expr, sema_ranges);
    int64_t Mmax = (Me.known && Me.max >= 1) ? Me.max : (int64_t)1 << 40;
    int64_t D = lf.d ? lf.d : 1;
    int64_t g1 = lf.ca*1    + lf.cdiv*(1 / D)    + lf.k;   // g at the binding M=1
    int64_t gM = lf.ca*Mmax + lf.cdiv*(Mmax / D) + lf.k;   // g at the far end
    // Per-+1-of-M step lies in [ca+min(0,cdiv), ca+max(0,cdiv)] (floor(M/D) rises by 0/1).
    int64_t dmin = lf.ca + (lf.cdiv < 0 ? lf.cdiv : 0);
    int64_t dmax = lf.ca + (lf.cdiv > 0 ? lf.cdiv : 0);
    int64_t glo, ghi;
    if (dmin >= 0)      { glo = g1; ghi = gM; }   // non-decreasing in M → min at M=1
    else if (dmax <= 0) { glo = gM; ghi = g1; }   // non-increasing in M → max at M=1
    else return 0;                                 // not monotone → give up
    if (glo >= 1)  return +1;                       // target strictly increases (all M>=1)
    if (ghi <= -1) return -1;                       // target strictly decreases (all M>=1)
    return 0;
}

// True if t is an UNSIGNED integer type (uN or usize) — hence provably >= 0.
static bool term_type_is_unsigned(Type *t) {
    if (!t || t->kind != TYPE_SIMPLE || !t->base_type) return false;
    const char *n = t->base_type->name; isize len = t->base_type->length;
    if (len == 5 && memcmp(n, "usize", 5) == 0) return true;
    int bits; bool sgn;
    if (parse_iN_uN(t, &bits, &sgn)) return !sgn;
    return false;
}

// True if the loop condition guarantees `v >= 1` at body entry: a clause
// `L < v` (v >= L+1 >= 1 for L>=0) or `L <= v` (v >= 1 for L>=1). Used to make
// `v = v / D` a sound strict decrease. Splits `and` and inspects each clause.
static bool cond_implies_ge1(Expr *cond, Expr *v) {
    if (!cond) return false;
    if (cond->kind == EXPR_BINARY && cond->as.binary_expr.op == TOKEN_KEYWORD_AND)
        return cond_implies_ge1(cond->as.binary_expr.left,  v) ||
               cond_implies_ge1(cond->as.binary_expr.right, v);
    MeasureCmp c;
    if (measure_extract_cmp(cond, v, &c) && c.hi && expr_struct_equal(c.hi, v) &&
        c.lo && c.lo->kind == EXPR_LITERAL) {
        int64_t L = c.lo->as.literal_expr.value;
        if (c.strict  && L >= 0) return true;   // L <  v  =>  v >= L+1 >= 1
        if (!c.strict && L >= 1) return true;   // L <= v  =>  v >= 1
    }
    return false;
}

// If the loop condition implies a constant lower bound on `v` (`v > L` → v >= L+1,
// `v >= L` → v >= L), report the tightest such bound in *out_min. Handles AND-chains
// by taking the max. Used to prove that assigning a constant strictly below that
// bound (`j = 0` under `while j > 0`) decreases the measure.
static bool cond_target_min(Expr *cond, Expr *v, int64_t *out_min) {
    if (!cond) return false;
    if (cond->kind == EXPR_BINARY && cond->as.binary_expr.op == TOKEN_KEYWORD_AND) {
        int64_t a = 0, b = 0;
        bool ha = cond_target_min(cond->as.binary_expr.left,  v, &a);
        bool hb = cond_target_min(cond->as.binary_expr.right, v, &b);
        if (ha && hb) { *out_min = a > b ? a : b; return true; }
        if (ha) { *out_min = a; return true; }
        if (hb) { *out_min = b; return true; }
        return false;
    }
    MeasureCmp c;
    if (measure_extract_cmp(cond, v, &c) && c.hi && expr_struct_equal(c.hi, v) &&
        c.lo && c.lo->kind == EXPR_LITERAL) {
        int64_t L = c.lo->as.literal_expr.value;
        *out_min = c.strict ? L + 1 : L;   // L < v => v >= L+1 ; L <= v => v >= L
        return true;
    }
    return false;
}

// A step expression is loop-invariant if every identifier it reads is unmodified
// anywhere in the loop body: then its VRA range at loop entry is valid on EVERY
// iteration, which is what makes a VRA-derived step sign sound. Conservative:
// only literals, identifiers, and arithmetic over them count (calls, indexing,
// and member access are treated as non-invariant).
static bool expr_is_loop_invariant(Expr *e, StmtList *body) {
    if (!e) return true;
    switch (e->kind) {
        case EXPR_LITERAL:    return true;
        case EXPR_IDENTIFIER: return !sema_body_writes_id(body, e->as.identifier_expr.id);
        case EXPR_BINARY:     return expr_is_loop_invariant(e->as.binary_expr.left,  body) &&
                                     expr_is_loop_invariant(e->as.binary_expr.right, body);
        case EXPR_UNARY:      return expr_is_loop_invariant(e->as.unary_expr.right, body);
        default:              return false;
    }
}

// Direction a measure variable moves on `target = rhs`: +1 increases, -1
// decreases, 0 unknown. The caller multiplies by the variable's polarity to
// decide whether the MEASURE decreased.
static int assignment_direction(Expr *target, Expr *rhs) {
    if (!rhs) return 0;
    // target = C (literal): a strict DECREASE when the loop guard forces target
    // strictly above C at body entry (`while j > 0 { … j = 0 }` — the insertion-sort
    // inner-scan early-exit idiom, and any guarded reset-to-floor). Sound: if the
    // guard implies target >= m and C < m, then C < target on every iteration, so the
    // measure strictly falls. Only proves decrease (a constant can't prove increase).
    if (rhs->kind == EXPR_LITERAL && g_term_loop_cond) {
        int64_t m;
        if (cond_target_min(g_term_loop_cond, target, &m) &&
            rhs->as.literal_expr.value < m) return -1;
    }
    // A bare identifier rhs (`hi = mid`) has no syntactic direction — only the
    // difference-measure path (substitute mid, normalize) can decide it.
    if (rhs->kind != EXPR_BINARY) return measure_diff_direction(target, rhs);

    TokenKind op  = rhs->as.binary_expr.op;
    Expr *left    = rhs->as.binary_expr.left;
    Expr *right   = rhs->as.binary_expr.right;

    // target = target + K  or  target = target - K
    if (expr_struct_equal(left, target) && right->kind == EXPR_LITERAL) {
        int64_t k = right->as.literal_expr.value;
        if (op == TOKEN_PLUS  && k > 0) return +1;
        if (op == TOKEN_PLUS  && k < 0) return -1;
        if (op == TOKEN_MINUS && k > 0) return -1;
        if (op == TOKEN_MINUS && k < 0) return +1;
    }
    // target = K + target
    if (expr_struct_equal(right, target) && left->kind == EXPR_LITERAL && op == TOKEN_PLUS) {
        int64_t k = left->as.literal_expr.value;
        if (k > 0) return +1;
        if (k < 0) return -1;
    }

    // VRA-backed step: `target = target ± E` (or `E + target`) where E is a
    // LOOP-INVARIANT expression VRA proves strictly signed (|E| >= 1). Sound:
    // an invariant E holds its entry range every iteration, and a strict step
    // forces strict monotonicity. Extends the frontier from constant steps to
    // variable/computed steps like `i = i + k` (k proven >= 1), which the
    // syntactic patterns above reject. A step whose range straddles 0 (could be
    // a no-op) or that reads a body-mutated variable falls through to 0.
    if (op == TOKEN_PLUS || op == TOKEN_MINUS) {
        Expr *step = NULL;
        if (expr_struct_equal(left, target))                        step = right;
        else if (op == TOKEN_PLUS && expr_struct_equal(right, target)) step = left;
        if (step && g_term_loop_body && expr_is_loop_invariant(step, g_term_loop_body)) {
            Range r = sema_eval_range(step, sema_ranges);
            if (r.known && r.min >= 1) return (op == TOKEN_PLUS) ? +1 : -1;
            if (r.known && r.max <= -1) return (op == TOKEN_PLUS) ? -1 : +1;
        }
    }

    // Halving: `v = v / D` (D >= 2 literal) strictly DECREASES an unsigned v that
    // is >= 1. Sound only when (a) v is UNSIGNED — for a signed v, v/D moves toward
    // zero, an INCREASE for negatives — and (b) the loop guard keeps v >= 1 at body
    // entry (else v could stick at 0, e.g. `while v != 5`). Captures the canonical
    // divide-and-conquer loop `while n > 0 decreasing n { n = n / 2 }`.
    if (op == TOKEN_SLASH && expr_struct_equal(left, target) &&
        right->kind == EXPR_LITERAL && right->as.literal_expr.value >= 2 &&
        term_type_is_unsigned(target->type) &&
        g_term_loop_cond && cond_implies_ge1(g_term_loop_cond, target)) {
        return -1;
    }

    // Modulo: `v = X % v` strictly DECREASES an unsigned v >= 1 — the remainder
    // `X % v` lies in [0, v-1] < v. The canonical Euclid GCD loop
    // `while b > 0 decreasing b { b = a % b }`. Sound: v unsigned (remainder is
    // non-negative), and the guard keeps v >= 1 (a modulo-by-zero is separately
    // rejected). The divisor must be the measure itself (`X % v`, not `v % X`).
    if (op == TOKEN_PERCENT && expr_struct_equal(right, target) &&
        term_type_is_unsigned(target->type) &&
        g_term_loop_cond && cond_implies_ge1(g_term_loop_cond, target)) {
        return -1;
    }

    // Right shift: `v = v >> C` (C >= 1 literal) is `v / 2^C`, which strictly
    // DECREASES an unsigned v >= 1. The canonical bit-iteration loop
    // `while x > 0 decreasing x { x = x >> 1 }` (popcount, binary digits). Same
    // soundness as halving: unsigned v, guard keeps v >= 1.
    if (op == TOKEN_SHIFT_RIGHT && expr_struct_equal(left, target) &&
        right->kind == EXPR_LITERAL && right->as.literal_expr.value >= 1 &&
        term_type_is_unsigned(target->type) &&
        g_term_loop_cond && cond_implies_ge1(g_term_loop_cond, target)) {
        return -1;
    }

    // Difference-measure descent via body-local substitution + linear normalization
    // (binary search: `hi = mid` / `lo = mid+1` with `mid = lo + (hi-lo)/2`).
    { int d = measure_diff_direction(target, rhs); if (d) return d; }

    return 0;
}

// Scan a block: does the measure strictly decrease on EVERY path?
// Returns: +1 if the block guarantees a decrease on all paths & none increase,
//          -1 if some path changes the measure the wrong way (conflict),
//           0 if no conflict but not every path is guaranteed to decrease.
// Does `body` ALWAYS leave the loop (its last statement breaks or returns, or is an
// if whose both branches leave)? Such a path never loops back, so it is exempt from
// the "measure must strictly decrease" requirement. (A `continue` re-checks the
// condition and DOES loop back, so it is not an exit.)
static bool branch_exits_loop(StmtList *body) {
    if (!body) return false;
    StmtList *last = body;
    while (last->next) last = last->next;
    Stmt *s = last->stmt;
    if (!s) return false;
    if (s->kind == STMT_BREAK || s->kind == STMT_RETURN) return true;
    if (s->kind == STMT_IF)
        return branch_exits_loop(s->as.if_stmt.then_body) &&
               branch_exits_loop(s->as.if_stmt.else_branch);
    return false;
}

static int measure_scan_body(StmtList *body, MeasureVar *vars, int nvar) {
    bool found_decrease = false;
    for (StmtList *l = body; l; l = l->next) {
        Stmt *s = l->stmt;
        if (!s) continue;
        switch (s->kind) {
            case STMT_ASSIGN: {
                int idx = measure_find_var(s->as.assign_stmt.target, vars, nvar);
                if (idx >= 0) {
                    int dir = assignment_direction(s->as.assign_stmt.target, s->as.assign_stmt.expr);
                    if (dir == 0) return -1;  /* unknown change to measure var */
                    int effect = vars[idx].polarity * dir;
                    if (effect > 0) return -1; /* measure increases — conflict */
                    found_decrease = true;
                }
                break;
            }
            case STMT_IF: {
                // Soundness: the measure must strictly decrease on every path that
                // LOOPS BACK. A branch that leaves the loop (break/return) never loops
                // back, so it is exempt — the ubiquitous scan `while … { if adv { i =
                // i+1 } else { break } }` decreases on its only continuing path. A
                // missing `else` is fall-through (continues, no change) so it still
                // requires the then branch alone to guarantee nothing → not a decrease.
                int rt = measure_scan_body(s->as.if_stmt.then_body, vars, nvar);
                if (rt < 0) return -1;
                int re = measure_scan_body(s->as.if_stmt.else_branch, vars, nvar);
                if (re < 0) return -1;
                bool then_ok = (rt > 0) || branch_exits_loop(s->as.if_stmt.then_body);
                bool else_ok = (re > 0) || branch_exits_loop(s->as.if_stmt.else_branch);
                // Guarantee a decrease when every continuing path through the if
                // decreased AND at least one branch actually decreased (so this isn't
                // a degenerate both-exit if that merely terminates without a measure).
                if (then_ok && else_ok && (rt > 0 || re > 0)) found_decrease = true;
                break;
            }
            case STMT_WHILE: {
                // A nested loop may run zero times: it cannot GUARANTEE a decrease
                // of the outer measure, only conflict (increase).
                int r = measure_scan_body(s->as.while_stmt.body, vars, nvar);
                if (r < 0) return -1;
                break;
            }
            case STMT_FOR: {
                int r = measure_scan_body(s->as.for_stmt.body, vars, nvar);
                if (r < 0) return -1;
                break;
            }
            case STMT_MATCH: {
                // Match is exhaustive: exactly one case runs, so it guarantees a
                // decrease only if EVERY case decreases.
                bool all_dec = true, any = false;
                for (StmtMatchCase *c = s->as.match_stmt.cases; c; c = c->next) {
                    any = true;
                    int r = measure_scan_body(c->body, vars, nvar);
                    if (r < 0) return -1;
                    if (r <= 0) all_dec = false;
                }
                if (any && all_dec) found_decrease = true;
                break;
            }
            case STMT_UNSAFE: {
                int r = measure_scan_body(s->as.unsafe_stmt.body, vars, nvar);
                if (r < 0) return -1;
                if (r > 0) found_decrease = true;
                break;
            }
            default: break;
        }
    }
    return found_decrease ? +1 : 0;
}

// Top-level verification for a bounded while loop
// Verify a bounded `while` has a valid termination measure. When `emit` is true,
// Returns true iff the measure is verified. It no longer REPORTS anything: E080/E081/E082 are the
// sovereign termination pass's, so the `emit` parameter that once chose between "print and exit" and
// "fail silently" had only one live value and is gone. The verdict is still used, by the measure
// INFERENCE, which synthesises a candidate and keeps it only if it holds.
static bool sema_verify_bounded_while_impl(Stmt *s) {
    Expr *cond    = s->as.while_stmt.cond;
    Expr *measure = s->as.while_stmt.measure;
    if (!measure) return true;

    // Check 1: condition implies measure >= 0
    if (!sema_verify_measure_nonneg(cond, measure)) {
        return false;   // E080/E081/E082 are the sovereign termination pass's now
    }

    // Check 2: body strictly decreases the measure
    MeasureVar vars[MAX_MEASURE_VARS];
    int nvar = measure_extract_vars(measure, vars, MAX_MEASURE_VARS);
    if (nvar == 0) {
        return false;   // E080/E081/E082 are the sovereign termination pass's now
    }

    g_term_loop_body = s->as.while_stmt.body;   // for invariant-step VRA queries
    g_term_loop_cond = cond;                     // for halving's v>=1 guard check

    // For a difference measure `A - B` (both plain identifiers), record A, B and the
    // body's top-level single-assignment locals (`var mid = …`) so a measure-var
    // assignment can be understood by substituting them (binary-search descent).
    g_term_measure_a = g_term_measure_b = NULL; g_term_measure_expr = NULL; g_term_ndefs = 0;
    if (measure->kind == EXPR_BINARY && measure->as.binary_expr.op == TOKEN_MINUS &&
        measure->as.binary_expr.left->kind == EXPR_IDENTIFIER &&
        measure->as.binary_expr.right->kind == EXPR_IDENTIFIER) {
        g_term_measure_a = measure->as.binary_expr.left->as.identifier_expr.id;
        g_term_measure_b = measure->as.binary_expr.right->as.identifier_expr.id;
        g_term_measure_expr = measure;
        for (StmtList *b = s->as.while_stmt.body; b && g_term_ndefs < MAX_TERM_DEFS; b = b->next) {
            Stmt *st = b->stmt;
            if (st && st->kind == STMT_VAR && st->as.var_stmt.name && st->as.var_stmt.expr) {
                g_term_defs[g_term_ndefs].var = st->as.var_stmt.name;
                g_term_defs[g_term_ndefs].def = st->as.var_stmt.expr;
                g_term_ndefs++;
            }
        }
    }

    int result = measure_scan_body(s->as.while_stmt.body, vars, nvar);
    g_term_loop_body = NULL;
    g_term_loop_cond = NULL;
    g_term_measure_a = g_term_measure_b = NULL; g_term_measure_expr = NULL; g_term_ndefs = 0;
    if (result <= 0) {
        return false;   // E080/E081/E082 are the sovereign termination pass's now
    }
    return true;
}
static void sema_verify_bounded_while(Stmt *s) { (void)sema_verify_bounded_while_impl(s); }

// Synthesize a termination measure from a relational loop condition `L OP R`:
//   L <  R  or  L <= R   →   R - L   (L rises toward R)
//   L >  R  or  L >= R   →   L - R   (L falls toward R)
// Returns the measure Expr (arena-allocated) or NULL if the condition is not a
// single relational comparison. The caller must still VERIFY the candidate — a
// wrong monotonic direction (or an unchanged var) makes it fail to decrease, so a
// synthesized-but-unverifiable measure is discarded (no soundness risk: the same
// decrease/non-negativity checks gate it exactly as an explicit `decreasing`).
static Expr *synth_measure_from_cond(Expr *cond, isize line, isize col) {
    if (!cond || cond->kind != EXPR_BINARY) return NULL;
    TokenKind op = cond->as.binary_expr.op;
    Expr *lo = NULL, *hi = NULL;   // measure = hi - lo
    switch (op) {
        case TOKEN_ANGLE_BRACKET_LEFT:        // L < R
        case TOKEN_ANGLE_BRACKET_LEFT_EQUAL:  // L <= R
            lo = cond->as.binary_expr.left;  hi = cond->as.binary_expr.right; break;
        case TOKEN_ANGLE_BRACKET_RIGHT:       // L > R
        case TOKEN_ANGLE_BRACKET_RIGHT_EQUAL: // L >= R
            lo = cond->as.binary_expr.right; hi = cond->as.binary_expr.left;  break;
        default: return NULL;
    }
    Expr *m = arena_push_aligned(sema_arena, Expr);
    memset(m, 0, sizeof(Expr));
    m->kind = EXPR_BINARY;
    m->as.binary_expr.op = TOKEN_MINUS;
    m->as.binary_expr.left  = hi;
    m->as.binary_expr.right = lo;
    m->line = line; m->col = col;
    return m;
}

/*─────────────────────────────────────────────────────────────────────────────╗
│ In-guard table: function definitions (type + global declared before includes)│
╚─────────────────────────────────────────────────────────────────────────────*/

// ★ A NARROWING ENDS AT A WRITE (nr1). `if r { r = some(z); return r }` returned the OLD payload
// and `if r { r = none; return r }` the union as PRESENT: lowering binds r to the payload taken
// where the branch is entered, and the front end kept r narrowed for the whole branch, so neither
// saw the write. Now the narrowing holds from the branch's entry up to the first statement of the
// narrowed body (at its top level) that may write r: an assignment to it, a `var r` (a reference
// that may assign it), or `&r` (an address anything may write through), at any depth inside that
// statement. From that statement on r has its union type again, in the front end (a kill entry)
// and in lowering (r's own binding again), by this one predicate. A loop that writes r is wholly
// past the end, so a later trip never reads a stale payload. An expression kind this walk does not
// know is taken to write: it fails closed, toward the union type.
static bool nr_same_id(Expr *e, Id *v) {
    return e && e->kind == EXPR_IDENTIFIER && e->as.identifier_expr.id && v &&
           e->as.identifier_expr.id->length == v->length &&
           strncmp(e->as.identifier_expr.id->name, v->name, (size_t)v->length) == 0;
}
static bool nr_rooted(Expr *e, Id *v) {        // a place made from v: v, v.f, v[i], *v
    while (e) {
        if (e->kind == EXPR_IDENTIFIER) return nr_same_id(e, v);
        if (e->kind == EXPR_MEMBER) e = e->as.member_expr.target;
        else if (e->kind == EXPR_INDEX) e = e->as.index_expr.target;
        else if (e->kind == EXPR_DEREF) e = e->as.deref_expr.expr;
        else return false;
    }
    return false;
}
static bool nr_stmts_write(StmtList *b, Id *v);
static bool nr_expr_writes(Expr *e, Id *v) {
    if (!e) return false;
    switch (e->kind) {
        case EXPR_IDENTIFIER: case EXPR_LITERAL: case EXPR_STRING: case EXPR_CHAR:
        case EXPR_FLOAT_LITERAL: case EXPR_TYPE: case EXPR_ANON_ENUM:
            return false;
        case EXPR_MUT:  return nr_rooted(e->as.mut_expr.expr, v) || nr_expr_writes(e->as.mut_expr.expr, v);
        case EXPR_ADDR: return nr_rooted(e->as.addr_expr.expr, v) || nr_expr_writes(e->as.addr_expr.expr, v);
        case EXPR_BINARY: return nr_expr_writes(e->as.binary_expr.left, v) || nr_expr_writes(e->as.binary_expr.right, v);
        case EXPR_UNARY:
            if (e->as.unary_expr.op == TOKEN_AMPERSAND && nr_rooted(e->as.unary_expr.right, v)) return true;
            return nr_expr_writes(e->as.unary_expr.right, v);
        case EXPR_MEMBER: return nr_expr_writes(e->as.member_expr.target, v);
        case EXPR_CALL:
            if (nr_expr_writes(e->as.call_expr.callee, v)) return true;
            for (ExprList *a = e->as.call_expr.args; a; a = a->next) if (nr_expr_writes(a->expr, v)) return true;
            return false;
        case EXPR_INDEX: return nr_expr_writes(e->as.index_expr.target, v) || nr_expr_writes(e->as.index_expr.index, v);
        case EXPR_RANGE: return nr_expr_writes(e->as.range_expr.start, v) || nr_expr_writes(e->as.range_expr.end, v);
        case EXPR_MOVE:  return nr_expr_writes(e->as.move_expr.expr, v);
        case EXPR_CAST:  return nr_expr_writes(e->as.cast_expr.expr, v);
        case EXPR_DEREF: return nr_expr_writes(e->as.deref_expr.expr, v);
        case EXPR_TRY:   return nr_expr_writes(e->as.try_expr.operand, v);
        case EXPR_ELSE:  return nr_expr_writes(e->as.else_expr.operand, v) || nr_expr_writes(e->as.else_expr.arm, v);
        case EXPR_BUILTIN:
            return nr_expr_writes(e->as.builtin_expr.arg, v) || nr_expr_writes(e->as.builtin_expr.arg2, v) ||
                   nr_expr_writes(e->as.builtin_expr.arg3, v);
        case EXPR_ARRAY_LITERAL:
            for (ExprList *l = e->as.array_literal_expr.elements; l; l = l->next) if (nr_expr_writes(l->expr, v)) return true;
            return false;
        case EXPR_ARRAY_COMPREHENSION:
            return nr_expr_writes(e->as.array_comprehension_expr.range, v) || nr_expr_writes(e->as.array_comprehension_expr.body, v);
        case EXPR_FORALL: return false;            // a contract's quantifier: no code
        case EXPR_ANON_STRUCT:
            for (DeclList *f = e->as.anon_struct_expr.fields; f; f = f->next)
                if (f->decl && f->decl->kind == DECL_VARIABLE && nr_expr_writes(f->decl->as.variable_decl.init, v)) return true;
            return false;
        case EXPR_MATCH:
            if (nr_expr_writes(e->as.match_expr.value, v)) return true;
            for (ExprMatchCase *c = e->as.match_expr.cases; c; c = c->next) if (nr_expr_writes(c->body, v)) return true;
            return false;
        default: return true;
    }
}
static bool nr_stmt_writes(Stmt *s, Id *v) {
    if (!s) return false;
    switch (s->kind) {
        case STMT_VAR:    return nr_expr_writes(s->as.var_stmt.expr, v);
        case STMT_ASSIGN: return nr_rooted(s->as.assign_stmt.target, v) || nr_expr_writes(s->as.assign_stmt.target, v) ||
                                 nr_expr_writes(s->as.assign_stmt.expr, v);
        case STMT_EXPR:   return nr_expr_writes(s->as.expr_stmt.expr, v);
        case STMT_RETURN: return nr_expr_writes(s->as.return_stmt.value, v);
        case STMT_ASSERT: return nr_expr_writes(s->as.assert_stmt.cond, v);
        case STMT_DEFER:  return nr_stmt_writes(s->as.defer_stmt.stmt, v);
        case STMT_BREAK: case STMT_CONTINUE: case STMT_USE: return false;
        case STMT_UNSAFE: return nr_stmts_write(s->as.unsafe_stmt.body, v);
        case STMT_IF:     return nr_expr_writes(s->as.if_stmt.cond, v) || nr_stmts_write(s->as.if_stmt.then_body, v) ||
                                 nr_stmts_write(s->as.if_stmt.else_branch, v);
        case STMT_COMPTIME_IF:
            return nr_stmts_write(s->as.comptime_if_stmt.then_body, v) || nr_stmts_write(s->as.comptime_if_stmt.else_branch, v);
        case STMT_WHILE:  return nr_expr_writes(s->as.while_stmt.cond, v) || nr_stmts_write(s->as.while_stmt.body, v);
        case STMT_FOR:    return nr_expr_writes(s->as.for_stmt.iterable, v) || nr_stmts_write(s->as.for_stmt.body, v);
        case STMT_MATCH:
            if (nr_expr_writes(s->as.match_stmt.value, v)) return true;
            for (StmtMatchCase *c = s->as.match_stmt.cases; c; c = c->next) if (nr_stmts_write(c->body, v)) return true;
            return false;
        default: return true;
    }
}
static bool nr_stmts_write(StmtList *b, Id *v) {
    for (; b; b = b->next) if (nr_stmt_writes(b->stmt, v)) return true;
    return false;
}
// A variable a test may narrow: a local or a parameter. A global is not: lowering cannot give it
// its own binding back after a write, and a mutable one changes under any call in the branch.
static bool nr_narrowable(Expr *e) { return e && e->kind == EXPR_IDENTIFIER && !e->is_global; }
// End the narrowing of `var` before `s` when `s` may write it.
static void sema_narrow_end_at(Stmt *s, Expr *var) {
    if (!var || var->kind != EXPR_IDENTIFIER || !nr_stmt_writes(s, var->as.identifier_expr.id)) return;
    NarrowEntry *k = arena_push_aligned(sema_arena, NarrowEntry);
    k->var = var; k->kill = true; k->next = sema_narrows; sema_narrows = k;
}

// Is e an identifier whose type is a union (`T | m1 | ...`)? `if r` narrows it to its value in the
// then-branch. ★ ANY UNION (I.129). This was the one-marker shape only, on the reasoning that
// `if (r)` excluded one sentinel; since I.128 a union's truth is `tag == payload` for every shape,
// so `if r` proves the value present however many markers it has, and lowering binds r to its
// payload there (STMT_IF, I.163). `if r { return r }` on `Small | NotFound | Denied` was E063,
// whose remedy was `if r { ... }`.
static bool nn_is_union_var(Expr *e) {
    if (!nr_narrowable(e) || !e->type) return false;
    Type *t = e->type;
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    Decl *U = find_union_enum(t);
    return U && U->as.enum_decl.variants && U->as.enum_decl.variants->next;
}

// Push the variables a condition proves NON-nil for the branch being entered.
// `negated` = we are entering the else-branch (the condition is false there).
//   `if x` / `if x != nil`  -> x present in THEN.
//   `if x == nil { } else`  -> x present in ELSE (negated).
//   `and`/`or` chains combined via De Morgan.
static void sema_push_narrows(Expr *cond, bool negated) {
    if (!cond) return;
    if (cond->kind == EXPR_IDENTIFIER) {
        if (!negated && nn_is_union_var(cond)) {
            NarrowEntry *e = arena_push_aligned(sema_arena, NarrowEntry);
            e->var = cond; e->kill = false; e->next = sema_narrows; sema_narrows = e;
        }
        return;
    }
    if (cond->kind != EXPR_BINARY) return;
    TokenKind op = cond->as.binary_expr.op;
    Expr *l = cond->as.binary_expr.left, *r = cond->as.binary_expr.right;
    if (op == TOKEN_KEYWORD_AND && !negated) {
        sema_push_narrows(l, false); sema_push_narrows(r, false);
    } else if (op == TOKEN_KEYWORD_OR && negated) {          // !(a or b) = !a and !b
        sema_push_narrows(l, true); sema_push_narrows(r, true);
    }
}

static bool sema_is_narrowed(Expr *e) {
    if (!e || e->kind != EXPR_IDENTIFIER) return false;
    for (NarrowEntry *n = sema_narrows; n; n = n->next)
        if (expr_struct_equal(e, n->var)) return !n->kill;   // the first entry naming it decides
    return false;
}

static void sema_push_in_guards(Expr *cond) {
    if (!cond || cond->kind != EXPR_BINARY) return;
    if (cond->as.binary_expr.op == TOKEN_KEYWORD_IN) {
        Expr *lhs = cond->as.binary_expr.left;
        Expr *rhs = cond->as.binary_expr.right;
        InGuardEntry *e = arena_push_aligned(sema_arena, InGuardEntry);
        e->index = lhs;
        e->container = rhs;
        e->is_ptr_guard = (lhs && lhs->type && lhs->type->kind == TYPE_POINTER);
        e->is_backward_guard = false;
        e->next = sema_in_guards;
        sema_in_guards = e;
    } else if (cond->as.binary_expr.op == TOKEN_ANGLE_BRACKET_RIGHT) {
        // `p > arr_ptr` — backward pointer guard: proves p-1 >= arr_ptr
        Expr *lhs = cond->as.binary_expr.left;
        Expr *rhs = cond->as.binary_expr.right;
        if (lhs && lhs->type && lhs->type->kind == TYPE_POINTER) {
            InGuardEntry *e = arena_push_aligned(sema_arena, InGuardEntry);
            e->index = lhs;
            e->container = rhs;
            e->is_ptr_guard = true;
            e->is_backward_guard = true;
            e->next = sema_in_guards;
            sema_in_guards = e;
        }
    } else if (cond->as.binary_expr.op == TOKEN_KEYWORD_AND) {
        sema_push_in_guards(cond->as.binary_expr.left);
        sema_push_in_guards(cond->as.binary_expr.right);
    }
}

// True iff `e` syntactically references the variable `var` anywhere within it.
static bool expr_references_id(Expr *e, Id *var) {
    if (!e || !var) return false;
    switch (e->kind) {
        case EXPR_IDENTIFIER:
            return e->as.identifier_expr.id &&
                   e->as.identifier_expr.id->length == var->length &&
                   strncmp(e->as.identifier_expr.id->name, var->name, (size_t)var->length) == 0;
        case EXPR_BINARY:
            return expr_references_id(e->as.binary_expr.left,  var) ||
                   expr_references_id(e->as.binary_expr.right, var);
        case EXPR_UNARY:
            return expr_references_id(e->as.unary_expr.right, var);
        case EXPR_MEMBER:
            return expr_references_id(e->as.member_expr.target, var);
        case EXPR_INDEX:
            return expr_references_id(e->as.index_expr.target, var) ||
                   expr_references_id(e->as.index_expr.index,  var);
        case EXPR_CAST:
            return expr_references_id(e->as.cast_expr.expr, var);
        default:
            return false;
    }
}

// SOUNDNESS: mutating `var` makes any in-guard whose index OR container references
// it stale — `while i in a { i = huge; a[i] }` must NOT keep the `i in a` guard and
// read out of bounds. Unlink every such guard from the active list.
static void sema_invalidate_in_guards(Id *var) {
    InGuardEntry **pp = &sema_in_guards;
    while (*pp) {
        InGuardEntry *e = *pp;
        if (expr_references_id(e->index, var) || expr_references_id(e->container, var))
            *pp = e->next;              // unlink the stale guard
        else
            pp = &e->next;
    }
}

// Does `body` (recursively) assign to any identifier that `guard` references? Used
// to invalidate OUTER guards after a NESTED branch that may mutate the guarded
// variable — the same-scope unlink above is undone by a branch's scope-restore.
static bool stmtlist_assigns_referenced(struct StmtList *body, Expr *guard);
static bool stmt_assigns_referenced(Stmt *s, Expr *guard) {
    if (!s || !guard) return false;
    switch (s->kind) {
        case STMT_ASSIGN:
            return s->as.assign_stmt.target &&
                   s->as.assign_stmt.target->kind == EXPR_IDENTIFIER &&
                   expr_references_id(guard, s->as.assign_stmt.target->as.identifier_expr.id);
        case STMT_IF:
            return stmtlist_assigns_referenced(s->as.if_stmt.then_body, guard) ||
                   stmtlist_assigns_referenced(s->as.if_stmt.else_branch, guard);
        case STMT_WHILE:
            return stmtlist_assigns_referenced(s->as.while_stmt.body, guard);
        case STMT_FOR:
            return stmtlist_assigns_referenced(s->as.for_stmt.body, guard);
        case STMT_UNSAFE:
            return stmtlist_assigns_referenced(s->as.unsafe_stmt.body, guard);
        default:
            return false;
    }
}
static bool stmtlist_assigns_referenced(struct StmtList *body, Expr *guard) {
    for (struct StmtList *b = body; b; b = b->next)
        if (stmt_assigns_referenced(b->stmt, guard)) return true;
    return false;
}
// Invalidate every in-guard a nested `body` may have staled by assigning a variable
// the guard references. Called after a branch/loop body's scope is restored.
static void sema_invalidate_guards_for_body(struct StmtList *body) {
    InGuardEntry **pp = &sema_in_guards;
    while (*pp) {
        InGuardEntry *e = *pp;
        if (stmtlist_assigns_referenced(body, e->index) ||
            stmtlist_assigns_referenced(body, e->container))
            *pp = e->next;
        else
            pp = &e->next;
    }
}

// SOUNDNESS (constraint counterpart of the in-guard unlink above): a relational
// constraint `v1 - v2 <= k` — e.g. `i < n` recorded from a `while i < n` guard —
// goes STALE the instant `v1` or `v2` is reassigned. The bounds prover chains
// such a constraint with the endpoint's range to prove a fixed-array index, so a
// stale `i < n` after `i = i +% 1000` would wrongly prove an out-of-range `a[i]`.
// Unlink every constraint mentioning the mutated variable (matched by name, as
// the constraint table stores non-interned Ids). Same-scope mutation site.
static void sema_invalidate_constraints(Id *var) {
    if (!sema_ranges || !var) return;
    ConstraintEntry **pp = &sema_ranges->constraints;
    while (*pp) {
        ConstraintEntry *c = *pp;
        bool hits =
            (c->v1 && c->v1->length == var->length &&
             strncmp(c->v1->name, var->name, (size_t)var->length) == 0) ||
            (c->v2 && c->v2->length == var->length &&
             strncmp(c->v2->name, var->name, (size_t)var->length) == 0);
        if (hits) *pp = c->next;   // unlink the stale constraint
        else      pp = &c->next;
    }
}
// Invalidate constraints a nested `body` may have staled by assigning either
// endpoint (mirrors sema_invalidate_guards_for_body; a branch's scope-restore
// would otherwise re-expose a constraint the branch invalidated).
static void sema_invalidate_constraints_for_body(struct StmtList *body) {
    if (!sema_ranges) return;
    Expr probe; memset(&probe, 0, sizeof probe); probe.kind = EXPR_IDENTIFIER;
    ConstraintEntry **pp = &sema_ranges->constraints;
    while (*pp) {
        ConstraintEntry *c = *pp;
        probe.as.identifier_expr.id = c->v1;
        bool staled = c->v1 && stmtlist_assigns_referenced(body, &probe);
        if (!staled && c->v2) {
            probe.as.identifier_expr.id = c->v2;
            staled = stmtlist_assigns_referenced(body, &probe);
        }
        if (staled) *pp = c->next;
        else        pp = &c->next;
    }
}

/* ── Bounded-counter recognition ─────────────────────────────────────────────
   A variable incremented by exactly 1 ONLY inside an `if v < B` guard, and
   assigned nowhere else, satisfies the loop invariant v <= B (v < B ⟹ v+1 <= B).
   Recovering it after a loop lets the canonical "fill a buffer up to capacity,
   return the count" idiom prove `return n` <= m. Sound because: every write to v is
   the guarded +1 (so v never exceeds B in the loop), given v <= B on entry. */
#define BC_MAX 8
typedef struct { Id *v; Id *b; bool disq; } BCEntry;
static BCEntry *bc_find(BCEntry *e, int n, Id *v) {
    for (int i = 0; i < n; i++)
        if (e[i].v && v && e[i].v->length == v->length &&
            strncmp(e[i].v->name, v->name, (size_t)v->length) == 0) return &e[i];
    return NULL;
}
static void bc_note(BCEntry *e, int *n, Id *v, Id *b) {   // b==NULL ⇒ disqualify
    BCEntry *slot = bc_find(e, *n, v);
    if (!slot) {
        if (*n >= BC_MAX) return;
        slot = &e[(*n)++]; slot->v = v; slot->b = NULL; slot->disq = false;
    }
    if (!b) { slot->disq = true; return; }
    if (slot->b == NULL && !slot->disq) slot->b = b;
    else if (slot->b && !(slot->b->length == b->length &&
             strncmp(slot->b->name, b->name, (size_t)b->length) == 0))
        slot->disq = true;   // bounded by two different things — give up
}
// Scan `body` for counter writes; `gv/gb` are the active `x < Y` guards (nguard deep).
static void bc_scan(StmtList *body, Id **gv, Id **gb, int nguard, BCEntry *e, int *n) {
    for (StmtList *l = body; l; l = l->next) {
        Stmt *s = l->stmt; if (!s) continue;
        switch (s->kind) {
        case STMT_ASSIGN: {
            Expr *tgt = s->as.assign_stmt.target, *rhs = s->as.assign_stmt.expr;
            if (tgt && tgt->kind == EXPR_IDENTIFIER) {
                Id *v = tgt->as.identifier_expr.id;
                // is rhs exactly `v + 1`?
                bool incr1 = rhs && rhs->kind == EXPR_BINARY &&
                    rhs->as.binary_expr.op == TOKEN_PLUS &&
                    rhs->as.binary_expr.left && rhs->as.binary_expr.left->kind == EXPR_IDENTIFIER &&
                    rhs->as.binary_expr.left->as.identifier_expr.id->length == v->length &&
                    strncmp(rhs->as.binary_expr.left->as.identifier_expr.id->name, v->name, (size_t)v->length) == 0 &&
                    rhs->as.binary_expr.right && rhs->as.binary_expr.right->kind == EXPR_LITERAL &&
                    rhs->as.binary_expr.right->as.literal_expr.value == 1;
                if (incr1) {
                    Id *b = NULL;   // find an active guard `v < b`
                    for (int g = 0; g < nguard; g++)
                        if (gv[g] && gv[g]->length == v->length &&
                            strncmp(gv[g]->name, v->name, (size_t)v->length) == 0) { b = gb[g]; break; }
                    bc_note(e, n, v, b);   // b==NULL if unguarded ⇒ disqualify
                } else {
                    bc_note(e, n, v, NULL);   // any other write disqualifies
                }
            }
            break;
        }
        case STMT_IF: {
            Expr *c = s->as.if_stmt.cond;
            bool pushed = false;
            if (c && c->kind == EXPR_BINARY && c->as.binary_expr.op == TOKEN_ANGLE_BRACKET_LEFT &&
                c->as.binary_expr.left && c->as.binary_expr.left->kind == EXPR_IDENTIFIER &&
                c->as.binary_expr.right && c->as.binary_expr.right->kind == EXPR_IDENTIFIER &&
                nguard < BC_MAX) {
                gv[nguard] = c->as.binary_expr.left->as.identifier_expr.id;
                gb[nguard] = c->as.binary_expr.right->as.identifier_expr.id;
                pushed = true;
            }
            bc_scan(s->as.if_stmt.then_body, gv, gb, nguard + (pushed ? 1 : 0), e, n);
            bc_scan(s->as.if_stmt.else_branch, gv, gb, nguard, e, n);
            break;
        }
        case STMT_WHILE: bc_scan(s->as.while_stmt.body, gv, gb, nguard, e, n); break;
        case STMT_FOR:   bc_scan(s->as.for_stmt.body, gv, gb, nguard, e, n); break;
        case STMT_UNSAFE: bc_scan(s->as.unsafe_stmt.body, gv, gb, nguard, e, n); break;
        default: break;
        }
    }
}

/* walk_stmt: type inference + range analysis walk over a single statement.
   Formerly a GCC nested function inside sema_resolve_module; refactored to
   file-level static for C99/Clang/MSVC portability. */
// ★ A `decreasing` THE PROGRAMMER WROTE IS CHECKED WHERE IT IS WRITTEN (I.50, Handwriting). It
// was resolved only where the termination checker consumed it: on a function that does not recurse,
// or a loop whose termination was inferred, `decreasing zz` and `decreasing "a string"` were
// accepted silently, and on a loop an undeclared name reached the code generator, refused as E100
// "not supported yet (undeclared-identifier)": a typo reported as a missing feature. A COPY is
// resolved and typed, so the expression the termination checker and lowering read is untouched
// (the checker compares a function measure's names with the parameters'). A measure is an integer;
// a pointer is let through, the shape of the `p - arr` measures loops synthesise.
// ── Contracts (spec 12): `requires P` and `ensures P` ────────────────────────────────────────
// A contract is a bool expression of ordinary Lain over the parameters (and module constants),
// read over exact integers: it never narrows, so it never overflows. Phase 1 admits literals,
// names, fields and `.len`, `- !`, `+ - *`, `/` and `%` by a nonzero literal, comparisons,
// `and` and `or`, and `old e` inside `ensures` (e a scalar, at entry). Phase 3 adds one element
// of an array or slice, `a[i]`: its read is total, and its being within `a` is owed apart (E148,
// lower.h's ir_ct_wd). Anything else is refused here (E141), never skipped: a contract the
// lowering could not state would be a fact nobody checked.
static void sema_contract_refuse(Expr *e, const char *code, const char *msg) {
    fprintf(stderr, "[%s] Error Ln %li, Col %li: %s\n", code, (long)e->line, (long)e->col, msg);
    diagnostic_show_line(e->line, e->col);
    exit(1);
}
static Decl *sema_contract_param(Decl *fn, Id *nm) {
    for (DeclList *p = fn->as.function_decl.params; p; p = p->next)
        if (p->decl && p->decl->kind == DECL_VARIABLE && p->decl->as.variable_decl.name &&
            id_bytes_equal(p->decl->as.variable_decl.name, nm)) return p->decl;
    return NULL;
}
static bool sema_contract_mentions(Expr *e, Id *nm) {
    if (!e) return false;
    switch (e->kind) {
        case EXPR_LITERAL: case EXPR_CHAR: return false;   // `x > 0`: R3 sends it to the type (it fell
                                                            // to the default, so a literal bound never did)
        case EXPR_IDENTIFIER: return e->as.identifier_expr.id && id_bytes_equal(e->as.identifier_expr.id, nm);
        case EXPR_MEMBER:     return sema_contract_mentions(e->as.member_expr.target, nm);
        case EXPR_UNARY:      return sema_contract_mentions(e->as.unary_expr.right, nm);
        case EXPR_BINARY:     return sema_contract_mentions(e->as.binary_expr.left, nm) ||
                                     sema_contract_mentions(e->as.binary_expr.right, nm);
        default:              return true;   // conservative: not a one-parameter comparison
    }
}
// Does an expression contain a `forall` (one an `assert` lowers as a contract, lower.h)?
static bool sema_has_forall(Expr *e) {
    if (!e) return false;
    switch (e->kind) {
        case EXPR_FORALL: return true;
        case EXPR_UNARY:  return sema_has_forall(e->as.unary_expr.right);
        case EXPR_BINARY: return sema_has_forall(e->as.binary_expr.left) || sema_has_forall(e->as.binary_expr.right);
        default: return false;
    }
}
// `old e` is read at entry, before any `forall`'s variable exists: inside a `forall`, e may not
// mention it (version 1; `old a[k]` would need a snapshot of the array).
static void sema_contract_old_free(Expr *e, Id *v) {
    if (!e || !v) return;
    switch (e->kind) {
        case EXPR_UNARY:
            if (e->as.unary_expr.op == TOKEN_CONTRACT_OLD && sema_contract_mentions(e->as.unary_expr.right, v))
                sema_contract_refuse(e, "E142", "`old e` is read at entry, before a `forall`'s variable has a value: "
                                     "inside the `forall`, e may not mention it");
            sema_contract_old_free(e->as.unary_expr.right, v); return;
        case EXPR_BINARY: sema_contract_old_free(e->as.binary_expr.left, v); sema_contract_old_free(e->as.binary_expr.right, v); return;
        case EXPR_MEMBER: sema_contract_old_free(e->as.member_expr.target, v); return;
        case EXPR_INDEX:  sema_contract_old_free(e->as.index_expr.target, v); sema_contract_old_free(e->as.index_expr.index, v); return;
        case EXPR_FORALL: sema_contract_old_free(e->as.forall_expr.body, v); return;
        default: return;
    }
}
static void sema_contract_shape(Decl *fn, Expr *e, bool in_ensures, bool in_old) {
    if (!e) return;
    switch (e->kind) {
        case EXPR_LITERAL: case EXPR_CHAR: return;
        case EXPR_CAST:                                    // a literal sema typed (a u64 past INT64_MAX)
            if (e->as.cast_expr.expr && e->as.cast_expr.expr->kind == EXPR_LITERAL &&
                !e->as.cast_expr.expr->as.literal_expr.is_bool) return;
            break;
        case EXPR_IDENTIFIER: return;                      // resolve.h has checked it names something
        case EXPR_MEMBER:
            if (e->as.member_expr.target && (e->as.member_expr.target->kind == EXPR_IDENTIFIER ||
                                             e->as.member_expr.target->kind == EXPR_MEMBER)) {
                sema_contract_shape(fn, e->as.member_expr.target, in_ensures, in_old);
                return;
            }
            sema_contract_refuse(e, "E141", "a contract reads a field of a parameter, or of a field; this member access is not one");
            return;
        case EXPR_FORALL: {
            Expr *rg = e->as.forall_expr.range, *body = e->as.forall_expr.body;
            if (in_old) sema_contract_refuse(e, "E142", "`old` takes an integer or a bool read at entry, not a `forall`");
            sema_contract_shape(fn, rg->as.range_expr.start, in_ensures, in_old);
            sema_contract_shape(fn, rg->as.range_expr.end, in_ensures, in_old);
            Type *bt = body ? resolve_type_alias(sema_unwrap_type(body->type)) : NULL;
            if (!bt || !is_bool_type(bt))
                sema_contract_refuse(body ? body : e, "E141", "a `forall`'s body is a `bool`: the fact that holds for every value in the range");
            sema_contract_old_free(body, e->as.forall_expr.var);
            sema_contract_shape(fn, body, in_ensures, in_old);
            return;
        }
        case EXPR_INDEX: {
            Expr *t = e->as.index_expr.target, *ix = e->as.index_expr.index;
            Type *tt = t ? resolve_type_alias(sema_unwrap_type(t->type)) : NULL;
            if (!ix || ix->kind == EXPR_RANGE)
                sema_contract_refuse(e, "E141", "a contract reads one element: a subslice `a[i..j]` is not allowed in a contract in this version");
            if (!t || (t->kind != EXPR_IDENTIFIER && t->kind != EXPR_MEMBER) || !tt ||
                (tt->kind != TYPE_ARRAY && tt->kind != TYPE_SLICE))
                sema_contract_refuse(e, "E141", "a contract indexes an array or a slice that is a parameter or a field of one");
            sema_contract_shape(fn, t, in_ensures, in_old);
            sema_contract_shape(fn, ix, in_ensures, in_old);
            return;
        }
        case EXPR_UNARY:
            if (e->as.unary_expr.op == TOKEN_CONTRACT_OLD) {
                if (!in_ensures) sema_contract_refuse(e, "E142", "`old e` names an entry value, so it is written only inside `ensures`");
                if (in_old) sema_contract_refuse(e, "E142", "`old` inside `old` says nothing more: the operand of `old` is already read at entry");
                sema_contract_shape(fn, e->as.unary_expr.right, in_ensures, true);
                Type *ot = resolve_type_alias(sema_unwrap_type(e->as.unary_expr.right ? e->as.unary_expr.right->type : NULL));
                if (!ot || !(is_integer_type(ot) || is_bool_type(ot)))
                    sema_contract_refuse(e, "E142", "`old e` takes an integer or a bool: a whole struct or slice is not copied at entry");
                return;
            }
            if (e->as.unary_expr.op == TOKEN_MINUS || e->as.unary_expr.op == TOKEN_BANG) {
                sema_contract_shape(fn, e->as.unary_expr.right, in_ensures, in_old);
                return;
            }
            break;
        case EXPR_BINARY: {
            TokenKind op = e->as.binary_expr.op;
            switch (op) {
                case TOKEN_PLUS: case TOKEN_MINUS: case TOKEN_ASTERISK:
                case TOKEN_ANGLE_BRACKET_LEFT: case TOKEN_ANGLE_BRACKET_LEFT_EQUAL: case TOKEN_ANGLE_BRACKET_RIGHT: case TOKEN_ANGLE_BRACKET_RIGHT_EQUAL:
                case TOKEN_EQUAL_EQUAL: case TOKEN_BANG_EQUAL:
                case TOKEN_KEYWORD_AND: case TOKEN_KEYWORD_OR:
                    sema_contract_shape(fn, e->as.binary_expr.left, in_ensures, in_old);
                    sema_contract_shape(fn, e->as.binary_expr.right, in_ensures, in_old);
                    return;
                case TOKEN_SLASH: case TOKEN_PERCENT: {
                    Expr *r = e->as.binary_expr.right;
                    if (!r || r->kind != EXPR_LITERAL || r->as.literal_expr.value == 0)
                        sema_contract_refuse(e, "E141", "a contract divides only by a nonzero literal in this version");
                    sema_contract_shape(fn, e->as.binary_expr.left, in_ensures, in_old);
                    return;
                }
                default: break;
            }
            break;
        }
        default: break;
    }
    sema_contract_refuse(e, "E141", "this is not yet allowed in a contract: a contract is built from literals, "
                         "parameters, fields, `.len`, elements `a[i]`, arithmetic, comparisons, `and`, `or`, `!`, `forall` and, in `ensures`, `old`");
}
// R3 (one fact, one home): a `requires` conjunct comparing ONE read-only parameter, or its
// `.len`, with an expression that does not mention it is a refinement, written on the parameter.
// A `var` parameter is exempt: its refinement holds at every write, `requires` only at entry.
static void sema_contract_canonical(Decl *fn, Expr *e) {
    if (!e || e->kind != EXPR_BINARY) return;
    TokenKind op = e->as.binary_expr.op;
    if (op == TOKEN_KEYWORD_AND) {
        sema_contract_canonical(fn, e->as.binary_expr.left);
        sema_contract_canonical(fn, e->as.binary_expr.right);
        return;
    }
    if (op != TOKEN_ANGLE_BRACKET_LEFT && op != TOKEN_ANGLE_BRACKET_LEFT_EQUAL && op != TOKEN_ANGLE_BRACKET_RIGHT && op != TOKEN_ANGLE_BRACKET_RIGHT_EQUAL &&
        op != TOKEN_EQUAL_EQUAL && op != TOKEN_BANG_EQUAL) return;
    for (int side = 0; side < 2; side++) {
        Expr *s = side ? e->as.binary_expr.right : e->as.binary_expr.left;
        Expr *o = side ? e->as.binary_expr.left : e->as.binary_expr.right;
        bool len = false; Id *nm = NULL;
        if (s && s->kind == EXPR_IDENTIFIER) nm = s->as.identifier_expr.id;
        else if (s && s->kind == EXPR_MEMBER && s->as.member_expr.member && s->as.member_expr.member->length == 3 &&
                 strncmp(s->as.member_expr.member->name, "len", 3) == 0 && s->as.member_expr.target &&
                 s->as.member_expr.target->kind == EXPR_IDENTIFIER) {
            nm = s->as.member_expr.target->as.identifier_expr.id; len = true;
        }
        if (!nm) continue;
        Decl *pd = sema_contract_param(fn, nm);
        if (!pd || !pd->as.variable_decl.type || pd->as.variable_decl.type->mode == MODE_MUTABLE) continue;
        if (sema_contract_mentions(o, nm)) continue;
        // Only where today's refinement states the fact exactly: the other side is a literal, a
        // name or a `.len`. A refinement's bound with arithmetic (`a u8[>= off + n]`) is still
        // computed in its type, not exactly, so that fact stays in `requires` until it is.
        bool atomic = o && (o->kind == EXPR_LITERAL || o->kind == EXPR_CHAR || o->kind == EXPR_IDENTIFIER ||
                            (o->kind == EXPR_MEMBER && o->as.member_expr.target &&
                             o->as.member_expr.target->kind == EXPR_IDENTIFIER) ||
                            (o->kind == EXPR_UNARY && o->as.unary_expr.op == TOKEN_MINUS && o->as.unary_expr.right &&
                             o->as.unary_expr.right->kind == EXPR_LITERAL));
        if (!atomic) continue;
        char msg[320];
        snprintf(msg, sizeof msg, "a fact about one parameter belongs on its type, not in `requires` (one fact, one home): "
                 "write the comparison %s parameter `%.*s`%s", len ? "in the length brackets of" : "after the type of",
                 (int)nm->length, nm->name, len ? ", as in `a u8[<= n]`" : ", as in `i usize < n`");
        sema_contract_refuse(e, "E143", msg);
    }
}
// A function with a Lain body, never an extern (those are refused before, E145): an EMPTY body is a
// NULL statement list too, and it is where a lemma's proof is (its `ensures` follows from its
// `requires`), so a NULL body is no sign of an extern here.
static void sema_check_contracts(Decl *fn) {
    for (int k = 0; k < 2; k++) {
        bool ens = k == 1;
        for (ExprList *c = ens ? fn->as.function_decl.post_contracts : fn->as.function_decl.pre_contracts; c; c = c->next) {
            if (!c->expr) continue;
            Expr *mc = clone_expr(sema_arena, c->expr);
            sema_forall_ok++;
            sema_resolve_expr(mc);
            sema_infer_expr(mc);
            sema_forall_ok--;
            int undeclared = und_found;
            und_expr(mc);
            if (und_found > undeclared) exit(1);
            Type *t = resolve_type_alias(sema_unwrap_type(mc->type));
            if (!t || !is_bool_type(t)) {
                char tb[128]; type_describe(mc->type, tb, sizeof tb);
                char msg[240]; snprintf(msg, sizeof msg, "a contract is a `bool`; this one has type '%s'", tb);
                sema_contract_refuse(c->expr, "E141", msg);
            }
            sema_contract_shape(fn, mc, ens, false);
            if (!ens) sema_contract_canonical(fn, mc);
            c->expr = mc;            // the resolved, typed copy is what lowering reads
        }
    }
}

// A loop's `invariant P` clauses (spec 09): each a contract over the names in scope at the loop (its
// counter included), with the same shapes as a function's (`old` aside, refused by the parser).
static void sema_check_loop_invariants(ExprList *invs) {
    for (ExprList *c = invs; c; c = c->next) {
        if (!c->expr) continue;
        sema_infer_expr(c->expr);
        int undeclared = und_found;
        und_expr(c->expr);
        if (und_found > undeclared) exit(1);
        Type *t = resolve_type_alias(sema_unwrap_type(c->expr->type));
        if (!t || !is_bool_type(t)) {
            char tb[128]; type_describe(c->expr->type, tb, sizeof tb);
            char msg[240]; snprintf(msg, sizeof msg, "a loop invariant is a `bool`; this one has type '%s'", tb);
            sema_contract_refuse(c->expr, "E141", msg);
        }
        sema_contract_shape(current_function_decl, c->expr, false, false);
    }
}
static void sema_check_written_measure(Expr *m) {
    if (!m) return;
    Expr *mc = clone_expr(sema_arena, m);
    sema_resolve_expr(mc);
    sema_infer_expr(mc);
    int undeclared = und_found;   // undeclared.h's predicate, on the measure it skipped
    und_expr(mc);
    if (und_found > undeclared) exit(1);
    Type *t = mc->type;
    while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
    t = resolve_type_alias(sema_unwrap_type(t));
    if (t && (is_integer_type(t) || t->kind == TYPE_POINTER)) return;
    char tb[128]; type_describe(mc->type, tb, sizeof tb);
    fprintf(stderr, "[E012] Error Ln %li, Col %li: a `decreasing` measure is an integer that "
            "falls toward 0; this one has type '%s'.\n", (long)m->line, (long)m->col, tb);
    diagnostic_show_line(m->line, m->col);
    exit(1);
}

static void walk_stmt(Stmt *s) {
    if (!s) return;
    switch (s->kind) {
        case STMT_ASSERT:
            // `assume(pred)` is a FACT the programmer supplies, so the range table must learn
            // it exactly as it learns a guard — otherwise the feature is inert in the engine
            // that is still authoritative, and `assume(i < 16); a[i]` would be rejected by the
            // very analysis it exists to inform. `assert(pred)` is an OBLIGATION, not a given:
            // it teaches the table nothing (the new engine discharges it; see IR_ASSERT).
            sema_infer_expr(s->as.assert_stmt.cond);
            if (sema_has_forall(s->as.assert_stmt.cond))      // lowered as a contract (lower.h)
                sema_contract_shape(current_function_decl, s->as.assert_stmt.cond, false, false);
            if (s->as.assert_stmt.is_assume && sema_ranges)
                sema_apply_constraint(s->as.assert_stmt.cond, sema_ranges);
            break;
        case STMT_VAR:
            sema_infer_expr(s->as.var_stmt.expr);
            // Infer variable type from initializer if missing
            if (!s->as.var_stmt.type && s->as.var_stmt.expr) {
                // Strip MODE_MUTABLE from inferred type: `var x = var_param`
                // gives x the VALUE type, not the reference type. Also strip the
                // on-type refinement: a variable's type is its declared capacity,
                // not the initializer's interval (`var i = 1` is an i32, not {ν=1}
                // — else a later `i = 9` would "violate" it). The init value's
                // range still travels via the range table.
                Type *inferred = s->as.var_stmt.expr->type;
                if (inferred && (inferred->mode == MODE_MUTABLE || inferred->refine.known)) {
                    Type *stripped = arena_push_aligned(sema_arena, Type);
                    *stripped = *inferred;
                    if (stripped->mode == MODE_MUTABLE) stripped->mode = MODE_SHARED;
                    stripped->refine.known = false;
                    inferred = stripped;
                }
                s->as.var_stmt.type = inferred;
            }

            // F4 (spec audit): full type-compatibility enforcement at
            // STMT_VAR is non-trivial — requires refinement-alias
            // resolution + float literal polymorphism + integer literal
            // polymorphism. Deferred. See local/internal/ai_analysis/
            // spec_audit_2026_05_14.md §F4.

            sema_union_coerce(&s->as.var_stmt.expr, s->as.var_stmt.type);  // `T | markers` construction
            // A union-typed local needs an EXPLICIT annotation. `T | m1 | m2` is lowered to a
            // synthesized niche-optimized enum by union_lower(), and that only happens for a
            // written-out type — a union-returning CALL is still a raw TYPE_UNION when the
            // inference above runs, so `var r = find(x)` adopts an unnamed placeholder and
            // then fails its own conversion check against it. Say so, instead of reporting
            // "cannot convert '__U_ptr_u8_NotFound' to '?'", which explains nothing.
            if (s->as.var_stmt.expr && s->as.var_stmt.expr->type &&
                s->as.var_stmt.type && s->as.var_stmt.type->kind == TYPE_UNION &&
                !s->as.var_stmt.type->base_type) {
                Id *vn = s->as.var_stmt.name;
                char fb[128]; type_describe(s->as.var_stmt.expr->type, fb, sizeof fb);
                fprintf(stderr,
                    "[E012] Error Ln %li, Col %li: '%.*s' is initialized from a call returning "
                    "an error union, whose type cannot be inferred. Annotate it explicitly, "
                    "e.g. `var %.*s T | Marker = ...` (the union's value type followed by its "
                    "markers).\n",
                    (long)s->line, (long)s->col,
                    (int)(vn ? vn->length : 1), vn ? vn->name : "?",
                    (int)(vn ? vn->length : 1), vn ? vn->name : "?");
                (void)fb;
                diagnostic_show_line(s->line, s->col);
                exit(1);
            }
            if (sema_ranges && s->as.var_stmt.expr) {
                Range r = sema_eval_range(s->as.var_stmt.expr, sema_ranges);
                // Q-002 Phase 5: overflow-at-boundary check (var declaration).
                if (s->as.var_stmt.type) {
                    char vname_buf[128];
                    int vn_len = s->as.var_stmt.name->length < 127
                                 ? (int)s->as.var_stmt.name->length : 127;
                    memcpy(vname_buf, s->as.var_stmt.name->name, vn_len);
                    vname_buf[vn_len] = '\0';
                    check_conversion(s->as.var_stmt.expr->type, s->as.var_stmt.type, r,
                        s->as.var_stmt.expr, s->line, s->col,
                        "initialization of variable", vname_buf);
                    // Reject multidimensional fixed arrays (nested `T[N][M]`): the
                    // backend emits an undeclared `Fixed_` type name (broken C), and
                    // the dimension nesting is reversed vs C. Use a flat `T[m*n]`
                    // indexed `a[i*n + j]`.
                    if (s->as.var_stmt.type->kind == TYPE_ARRAY &&
                        s->as.var_stmt.type->element_type &&
                        s->as.var_stmt.type->element_type->kind == TYPE_ARRAY) {
                        fprintf(stderr, "[E100] Error Ln %li, Col %li: multidimensional arrays are "
                            "not supported — use a flat array 'T[m*n]' indexed 'a[i*n + j]'.\n",
                            (long)s->line, (long)s->col);
                        diagnostic_show_line(s->line, s->col);
                        exit(1);
                    }
                    // P2/S4: an array literal's element count must match a fixed
                    // array length (was a gap: u8[3] = [1,2] and u8[2] = [1,2,3]
                    // compiled, emitting bad C with missing/excess initializers).
                    if (s->as.var_stmt.type->kind == TYPE_ARRAY
                        && s->as.var_stmt.type->array_len >= 0
                        && s->as.var_stmt.expr->kind == EXPR_ARRAY_LITERAL) {
                        long count = 0;
                        for (ExprList *el = s->as.var_stmt.expr->as.array_literal_expr.elements;
                             el; el = el->next) count++;
                        if (count != (long)s->as.var_stmt.type->array_len) {
                            fprintf(stderr, "[E012] Error Ln %li, Col %li: array literal has %ld "
                                "element(s) but '%s' has fixed length %lld.\n",
                                (long)s->line, (long)s->col, count, vname_buf,
                                (long long)s->as.var_stmt.type->array_len);
                            diagnostic_show_line(s->line, s->col);
                            exit(1);
                        }
                    }
                    // P2/S3: an array literal's literal elements must fit the target
                    // array's element type (was a gap: u8[3] = [1,2,300] compiled).
                    if (s->as.var_stmt.type->kind == TYPE_ARRAY
                        && s->as.var_stmt.type->element_type
                        && is_integer_type(s->as.var_stmt.type->element_type)
                        && s->as.var_stmt.expr->kind == EXPR_ARRAY_LITERAL) {
                        Type *et = s->as.var_stmt.type->element_type;
                        for (ExprList *el = s->as.var_stmt.expr->as.array_literal_expr.elements;
                             el; el = el->next) {
                            if (el->expr) {
                                // Literal → exact point range; otherwise the VRA range
                                // (unknown → check skips, conservative).
                                Range er = (el->expr->kind == EXPR_LITERAL)
                                    ? (Range){ el->expr->as.literal_expr.value,
                                               el->expr->as.literal_expr.value, true }
                                    : sema_eval_range(el->expr, sema_ranges);
                                check_conversion(el->expr->type, et, er, el->expr,
                                    el->expr->line, el->expr->col, "array element", vname_buf);
                            }
                        }
                    }
                }
                // S2 (VRA L1 auto-sizing): intersect source range with the
                // declared type's range. If the source range is unknown or
                // wider, the var's range falls back to the type's bounds.
                if (s->as.var_stmt.type) {
                    long long tlo, thi;
                    if (type_integer_range(s->as.var_stmt.type, &tlo, &thi)) {
                        if (!r.known) {
                            r = range_make(tlo, thi);
                        } else {
                            long long mn = r.min < tlo ? tlo : r.min;
                            long long mx = r.max > thi ? thi : r.max;
                            if (mn <= mx) r = range_make(mn, mx);
                        }
                    }
                }


                range_set(sema_ranges, s->as.var_stmt.name, r);

                // ★ AN OFFSET DECLARATION IS A RELATION, and only ASSIGNMENT recorded it. `x = y + c`
                // stored both halves of the equality (`x - y <= c` and `y - x <= -c`), while
                // `var x = y + c` stored only `x`'s INTERVAL — so a peek-ahead scanner, which is the
                // canonical shape
                //
                //     var j = i + 1
                //     if j < n { ... a[i + 2] ... }      // bound on `i` must come through `j`
                //
                // had no edge from `j` back to `i`, and the guard on `j` bounded nothing else. One
                // fact, two spellings, one of them wired: the same asymmetry as the `if`/`while`
                // guard above, one statement kind down.
                //
                // `+`/`-` only. The WRAPPING forms are deliberately excluded: if `y +% c` wraps then
                // `x < y`, so `y - x <= -c` is false, and recording it would be unsound. (The
                // wrap-free case is provable but needs the side condition checked here, which is a
                // separate step — see the plan's 7B.21.)
                if (sema_ranges && s->as.var_stmt.name && s->as.var_stmt.expr &&
                    s->as.var_stmt.expr->kind == EXPR_BINARY) {
                    Expr *ie = s->as.var_stmt.expr;
                    TokenKind iop = ie->as.binary_expr.op;
                    Expr *il = ie->as.binary_expr.left, *ir = ie->as.binary_expr.right;
                    Id *nm = s->as.var_stmt.name;
                    if (il && ir && il->kind == EXPR_IDENTIFIER && ir->kind == EXPR_LITERAL &&
                        (iop == TOKEN_PLUS || iop == TOKEN_MINUS)) {
                        int64_t k = ir->as.literal_expr.value;
                        if (iop == TOKEN_MINUS) k = -k;
                        constraint_add(sema_ranges, nm, il->as.identifier_expr.id,  k);
                        constraint_add(sema_ranges, il->as.identifier_expr.id, nm, -k);
                    } else if (il && ir && il->kind == EXPR_LITERAL && ir->kind == EXPR_IDENTIFIER &&
                               iop == TOKEN_PLUS) {
                        int64_t k = il->as.literal_expr.value;
                        constraint_add(sema_ranges, nm, ir->as.identifier_expr.id,  k);
                        constraint_add(sema_ranges, ir->as.identifier_expr.id, nm, -k);
                    }
                    // ...and the WRAPPING form, under a side condition the compiler CHECKS. `var j =
                    // i +% 1` is the idiomatic increment here — `+%` is how a program is relieved of
                    // the overflow obligation — so excluding it outright leaves the common spelling
                    // of the common shape unprovable. The equality `j = i + k` is exact exactly when
                    // the sum cannot leave the type; then, and only then, both halves are recorded.
                    // When a wrap IS possible, nothing is recorded: the partial direction that
                    // survives a wrap depends on the sign of `k` and is easy to state wrongly, and a
                    // missing fact costs precision while a wrong one costs soundness.
                    else if (il && ir && il->kind == EXPR_IDENTIFIER && ir->kind == EXPR_LITERAL &&
                             (iop == TOKEN_PLUS_PERCENT || iop == TOKEN_MINUS_PERCENT)) {
                        int64_t k = ir->as.literal_expr.value;
                        if (iop == TOKEN_MINUS_PERCENT) k = -k;
                        long long tlo, thi;
                        Range yr = sema_eval_range(il, sema_ranges);
                        // The arithmetic happens in the OPERAND's type, so that is what can wrap.
                        Type *aty = il->type ? il->type : s->as.var_stmt.type;
                        bool no_wrap = false;
                        if (yr.known && aty && type_integer_range(aty, &tlo, &thi) &&
                            k >= -1000000 && k <= 1000000) {    /* keeps the sums below overflow */
                            // Clamp to the type before testing: a derived bound often knows only
                            // ONE side (closing a difference gives an upper bound and leaves the
                            // lower at INT64_MIN), and the type supplies the other for free — the
                            // value is of this type, so intersecting with its range cannot widen.
                            int64_t ymin = yr.min < (int64_t)tlo ? (int64_t)tlo : yr.min;
                            int64_t ymax = yr.max > (int64_t)thi ? (int64_t)thi : yr.max;
                            if (ymin <= ymax)
                                no_wrap = ((__int128)ymin + k >= (__int128)tlo) && ((__int128)ymax + k <= (__int128)thi);   // (I.170: overflowed)
                        }
                        if (no_wrap) {
                            constraint_add(sema_ranges, nm, il->as.identifier_expr.id,  k);
                            constraint_add(sema_ranges, il->as.identifier_expr.id, nm, -k);
                        }
                    }
                }

                // Seed a synthetic __len_<name> entry for a LOCAL dynamic-slice
                // variable, mirroring the __len_PARAM seeding for slice parameters.
                // This lets the canonical scan `while i < s.len { s[i] }` (and an
                // `if i < s.len` guard) prove in-bounds for a slice bound to a LOCAL
                // — e.g. `var s = borrow(arr)` or `var s = arr[a..b]` — not only for
                // slice parameters. `i < s.len ⟹ s[i] in bounds` holds by definition
                // of `.len` for any slice, so the guard→index chain is sound; the
                // entry is symbolic ([0, INT64_MAX]) and re-narrowed per guard, and
                // mutation invalidation drops it on reassignment like any other.
                if (sema_ranges && s->as.var_stmt.type &&
                    s->as.var_stmt.type->kind == TYPE_ARRAY &&
                    s->as.var_stmt.type->array_len == -1 &&
                    s->as.var_stmt.name && s->as.var_stmt.name->length > 0) {
                    Id *vn = s->as.var_stmt.name;
                    char lenkey[272]; int lklen = 6 + (int)vn->length;
                    if (lklen < (int)sizeof(lenkey)) {
                        memcpy(lenkey, "__len_", 6);
                        memcpy(lenkey + 6, vn->name, vn->length);
                        Id *existing = NULL;
                        for (RangeEntry *re = sema_ranges->head; re; re = re->next)
                            if (re->var && re->var->length == lklen &&
                                strncmp(re->var->name, lenkey, lklen) == 0) { existing = re->var; break; }
                        if (!existing) {
                            char *stored = arena_push_many(sema_ranges->arena, char, lklen);
                            memcpy(stored, lenkey, lklen);
                            Id *len_id = arena_push_aligned(sema_ranges->arena, Id);
                            len_id->length = lklen; len_id->name = stored;
                            range_set(sema_ranges, len_id, range_make(0, INT64_MAX));
                        }
                    }
                }

                // If the initializer is x.len or x.len ± k, register the equality
                // (or affine relationship) between n and __len_x as difference constraints
                // so the Omega Test can cancel terms like (n - i - 1 < n).
                //
                //   var n = x.len      → n = __len_x  (constraints: n-__len_x≤0, __len_x-n≤0)
                //   var n = x.len - k  → n = __len_x - k
                //                        (constraints: n-__len_x≤-k, __len_x-n≤k)
                //   var n = x.len + k  → n = __len_x + k
                //                        (constraints: n-__len_x≤k, __len_x-n≤-k)
                {
                    Expr *init = s->as.var_stmt.expr;
                    Id *n_id   = s->as.var_stmt.name;

                    /* Extract (ref, delta) such that init == ref.len + delta */
                    Id      *ref   = NULL;
                    int64_t  delta = 0;

                    if (init && init->kind == EXPR_MEMBER &&
                        init->as.member_expr.member &&
                        init->as.member_expr.member->length == 3 &&
                        memcmp(init->as.member_expr.member->name, "len", 3) == 0 &&
                        init->as.member_expr.target &&
                        init->as.member_expr.target->kind == EXPR_IDENTIFIER) {
                        /* var n = x.len */
                        ref   = init->as.member_expr.target->as.identifier_expr.id;
                        delta = 0;
                    } else if (init && init->kind == EXPR_BINARY &&
                               (init->as.binary_expr.op == TOKEN_PLUS ||
                                init->as.binary_expr.op == TOKEN_MINUS) &&
                               init->as.binary_expr.left &&
                               init->as.binary_expr.left->kind == EXPR_MEMBER &&
                               init->as.binary_expr.left->as.member_expr.member &&
                               init->as.binary_expr.left->as.member_expr.member->length == 3 &&
                               memcmp(init->as.binary_expr.left->as.member_expr.member->name,
                                      "len", 3) == 0 &&
                               init->as.binary_expr.left->as.member_expr.target &&
                               init->as.binary_expr.left->as.member_expr.target->kind == EXPR_IDENTIFIER &&
                               init->as.binary_expr.right &&
                               init->as.binary_expr.right->kind == EXPR_LITERAL) {
                        /* var n = x.len ± k */
                        ref = init->as.binary_expr.left->as.member_expr.target
                                  ->as.identifier_expr.id;
                        int64_t k = (int64_t)init->as.binary_expr.right->as.literal_expr.value;
                        delta = (init->as.binary_expr.op == TOKEN_PLUS) ? k : -k;
                    }

                    if (ref && sema_ranges) {
                        char lk[272]; int lklen = 6 + (int)ref->length;
                        if (lklen < (int)sizeof(lk)) {
                            memcpy(lk, "__len_", 6);
                            memcpy(lk + 6, ref->name, ref->length);
                            Id *len_id = NULL;
                            for (RangeEntry *re = sema_ranges->head; re; re = re->next) {
                                if ((int)re->var->length == lklen &&
                                    memcmp(re->var->name, lk, lklen) == 0) {
                                    len_id = re->var; break;
                                }
                            }
                            if (len_id) {
                                /* n = __len_x + delta
                                   ↔  n - __len_x ≤  delta
                                      __len_x - n ≤ -delta  */
                                constraint_add(sema_ranges, n_id,   len_id,  delta);
                                constraint_add(sema_ranges, len_id, n_id,   -delta);
                            }
                        }
                    }
                }

                // var x = y ± k  (y a plain local/param identifier, NOT .len):
                // seed the difference constraint x = y ± k so a later `y < x` /
                // `x > y` is provable. Mirrors the x.len case above and the
                // STMT_ASSIGN path (`x = y + c`); without it `var x = y + 1` could
                // not discharge a `b < a` precondition (range_linear_pass proved
                // only via the general-branch fail-open). Sound: a var-decl is a
                // fresh name (no stale constraint on it), and a later reassignment
                // of x or y invalidates the constraint (sema_invalidate_constraints).
                {
                    Expr *init = s->as.var_stmt.expr;
                    Id   *n_id = s->as.var_stmt.name;
                    Id      *vref   = NULL;
                    int64_t  vdelta = 0;
                    if (init && init->kind == EXPR_BINARY &&
                        (init->as.binary_expr.op == TOKEN_PLUS ||
                         init->as.binary_expr.op == TOKEN_MINUS) &&
                        init->as.binary_expr.left &&
                        init->as.binary_expr.left->kind == EXPR_IDENTIFIER &&
                        init->as.binary_expr.right &&
                        init->as.binary_expr.right->kind == EXPR_LITERAL) {
                        /* var x = y + k  /  var x = y - k */
                        vref   = init->as.binary_expr.left->as.identifier_expr.id;
                        int64_t k = (int64_t)init->as.binary_expr.right->as.literal_expr.value;
                        vdelta = (init->as.binary_expr.op == TOKEN_PLUS) ? k : -k;
                    } else if (init && init->kind == EXPR_BINARY &&
                               init->as.binary_expr.op == TOKEN_PLUS &&
                               init->as.binary_expr.left &&
                               init->as.binary_expr.left->kind == EXPR_LITERAL &&
                               init->as.binary_expr.right &&
                               init->as.binary_expr.right->kind == EXPR_IDENTIFIER) {
                        /* var x = k + y */
                        vref   = init->as.binary_expr.right->as.identifier_expr.id;
                        vdelta = (int64_t)init->as.binary_expr.left->as.literal_expr.value;
                    } else if (init && init->kind == EXPR_IDENTIFIER) {
                        /* var x = y */
                        vref = init->as.identifier_expr.id; vdelta = 0;
                    }
                    if (vref && n_id && sema_ranges &&
                        !(vref->length == n_id->length &&
                          memcmp(vref->name, n_id->name, (size_t)vref->length) == 0)) {
                        /* x = y + delta  ↔  x - y ≤ delta ; y - x ≤ -delta */
                        constraint_add(sema_ranges, n_id, vref,  vdelta);
                        constraint_add(sema_ranges, vref, n_id, -vdelta);
                    }
                }

                // Register __len_VAR for local sized-slice variables (e.g. var s = arr[lo..hi]).
                // This lets subsequent accesses s[i] use the constraint/interval prover.
                Type *sv_ty = s->as.var_stmt.type;
                if (sv_ty && sv_ty->kind == TYPE_ARRAY && sv_ty->array_len == -1 && sv_ty->size_expr) {
                    Id *vname = s->as.var_stmt.name;
                    char lk[272]; int lklen = 6 + (int)vname->length;
                    if (lklen < (int)sizeof(lk)) {
                        memcpy(lk, "__len_", 6);
                        memcpy(lk + 6, vname->name, vname->length);
                        char *stored = arena_push_many(sema_arena, char, lklen);
                        memcpy(stored, lk, lklen);
                        Id *len_id = arena_push_aligned(sema_arena, Id);
                        len_id->length = lklen; len_id->name = stored;
                        Range len_r = sema_eval_range(sv_ty->size_expr, sema_ranges);
                        if (!len_r.known) len_r = range_make(0, INT64_MAX);
                        range_set(sema_ranges, len_id, len_r);
                    }
                }
            }

            // Auto-infer pointer in-guard from `&arr[k]` initializer.
            // `var p = &arr[k]` carries the same safety guarantee as
            // `var p in arr = &arr[k]` — the init bounds check already proved
            // p is within arr at declaration time.
            if (!s->as.var_stmt.in_expr &&
                s->as.var_stmt.type && s->as.var_stmt.type->kind == TYPE_POINTER &&
                s->as.var_stmt.expr && s->as.var_stmt.expr->kind == EXPR_ADDR &&
                s->as.var_stmt.expr->as.addr_expr.expr &&
                s->as.var_stmt.expr->as.addr_expr.expr->kind == EXPR_INDEX) {
                s->as.var_stmt.in_expr =
                    s->as.var_stmt.expr->as.addr_expr.expr->as.index_expr.target;
            }

            // Local pointer invariant: `var p *T in arr = &arr[k]`
            // Push a pointer in-guard so `*p` is safe when `p in arr` is checked.
            if (s->as.var_stmt.in_expr) {
                // Use the RESOLVED (mangled) Id so that comparisons with assignment
                // targets (which use the mangled name after sema_resolve_expr) work.
                char raw_ptr[256];
                int rlen = s->as.var_stmt.name->length < 255 ? s->as.var_stmt.name->length : 255;
                memcpy(raw_ptr, s->as.var_stmt.name->name, rlen); raw_ptr[rlen] = '\0';
                Symbol *psym = sema_lookup(raw_ptr);
                const char *cname_ptr = psym ? psym->c_name : raw_ptr;
                Id *resolved_id = arena_push_aligned(sema_arena, Id);
                resolved_id->length = strlen(cname_ptr);
                resolved_id->name = cname_ptr;

                Expr *p_ve = arena_push_aligned(sema_arena, Expr);
                memset(p_ve, 0, sizeof(Expr));
                p_ve->kind = EXPR_IDENTIFIER;
                p_ve->as.identifier_expr.id = resolved_id; // mangled name
                p_ve->type = s->as.var_stmt.type;
                InGuardEntry *ig = arena_push_aligned(sema_arena, InGuardEntry);
                ig->index = p_ve;
                ig->container = s->as.var_stmt.in_expr;
                ig->is_ptr_guard = true;
                ig->next = sema_in_guards;
                sema_in_guards = ig;

                // L3 lower bound: record init index from &arr[k] initializer
                Expr *init = s->as.var_stmt.expr;
                if (init && init->kind == EXPR_ADDR &&
                    init->as.addr_expr.expr &&
                    init->as.addr_expr.expr->kind == EXPR_INDEX) {
                    Expr *idx = init->as.addr_expr.expr->as.index_expr.index;
                    PtrInitIdxEntry *pie = arena_push_aligned(sema_arena, PtrInitIdxEntry);
                    pie->ptr_id = resolved_id;
                    pie->init_idx = idx;
                    pie->next = sema_ptr_init_idx;
                    sema_ptr_init_idx = pie;
                }
            }
            break;
        case STMT_IF: {
            sema_infer_expr(s->as.if_stmt.cond);

            // Save state
            RangeEntry *old_head = sema_ranges->head;
            ConstraintEntry *old_constraints = sema_ranges->constraints;
            InGuardEntry *old_guards = sema_in_guards;
            NarrowEntry *old_narrows = sema_narrows;

            // Apply condition for THEN branch
            sema_apply_constraint(s->as.if_stmt.cond, sema_ranges);
            sema_push_in_guards(s->as.if_stmt.cond);
            sema_push_narrows(s->as.if_stmt.cond, false);   // ?T narrows to T in THEN
            Expr *nv = sema_is_narrowed(s->as.if_stmt.cond) ? s->as.if_stmt.cond : NULL;

            sema_push_scope();
            for (StmtList *b = s->as.if_stmt.then_body; b; b = b->next) {
                sema_narrow_end_at(b->stmt, nv);         // a write ends it (nr1)
                walk_stmt(b->stmt);
            }
            sema_pop_scope();

            // Detect early-return-only then-branch: if THEN ends with a
            // return statement, the code after the if-stmt is reachable
            // only when the condition was false. Propagate the negated
            // condition to the trailing scope (no else-branch case).
            bool then_returns = false;
            {
                StmtList *last = NULL;
                for (StmtList *b = s->as.if_stmt.then_body; b; b = b->next) last = b;
                if (last && last->stmt && last->stmt->kind == STMT_RETURN) {
                    then_returns = true;
                }
            }

            // Restore state (pop constraints + in-guards from THEN)
            sema_ranges->head = old_head;
            sema_ranges->constraints = old_constraints;
            sema_in_guards = old_guards;
            sema_narrows = old_narrows;

            // Apply negated condition for ELSE branch (no in-guards — negated 'in' proves nothing)
            sema_apply_negated_constraint(s->as.if_stmt.cond, sema_ranges);
            sema_push_narrows(s->as.if_stmt.cond, true);    // else: x present when cond was `x == nil`

            sema_push_scope();
            for (StmtList *b = s->as.if_stmt.else_branch; b; b = b->next)
                walk_stmt(b->stmt);
            sema_pop_scope();
            sema_narrows = old_narrows;

            if (then_returns) {
                // Keep the negated constraints for the rest of the
                // function. Also, if the original cond was `!(E)`, then
                // the negation is `E` — push E's in-guards so subsequent
                // bounds checks can use them.
                Expr *cond = s->as.if_stmt.cond;
                if (cond && cond->kind == EXPR_UNARY &&
                    cond->as.unary_expr.op == TOKEN_BANG &&
                    cond->as.unary_expr.right) {
                    sema_push_in_guards(cond->as.unary_expr.right);
                }
                // Nullable guard clause: `if x == nil { return }` — the trailing
                // code runs only when the cond was false, so x is present below.
                sema_push_narrows(s->as.if_stmt.cond, true);
            } else {
                // Normal: restore state to what it was before the if.
                sema_ranges->head = old_head;
                sema_ranges->constraints = old_constraints;
            }
            // SOUNDNESS: either branch may have mutated a guarded variable, and the
            // scope restore above re-added the outer guards — re-invalidate any guard
            // whose variable a branch assigns (`while i in a { if c { i = huge } a[i] }`).
            sema_invalidate_guards_for_body(s->as.if_stmt.then_body);
            sema_invalidate_guards_for_body(s->as.if_stmt.else_branch);
            sema_invalidate_constraints_for_body(s->as.if_stmt.then_body);
            sema_invalidate_constraints_for_body(s->as.if_stmt.else_branch);

            // One-armed clamp `if x <relop> C { x = D }`: the walk above restored the
            // pre-if state, discarding both paths, so a defensive clamp
            // (`if x > MAX { x = MAX }`) left x wide afterward. Recover x's post-if
            // range as the JOIN of the then-path (x = D) and the fall-through (x under
            // the negated guard). Sound: a union over-approximates both paths.
            if (sema_ranges && !then_returns && s->as.if_stmt.else_branch == NULL) {
                Expr *c = s->as.if_stmt.cond;
                StmtList *tb = s->as.if_stmt.then_body;
                if (c && c->kind == EXPR_BINARY &&
                    c->as.binary_expr.left && c->as.binary_expr.left->kind == EXPR_IDENTIFIER &&
                    c->as.binary_expr.right && c->as.binary_expr.right->kind == EXPR_LITERAL &&
                    tb && tb->next == NULL && tb->stmt && tb->stmt->kind == STMT_ASSIGN &&
                    tb->stmt->as.assign_stmt.target &&
                    tb->stmt->as.assign_stmt.target->kind == EXPR_IDENTIFIER &&
                    tb->stmt->as.assign_stmt.expr &&
                    tb->stmt->as.assign_stmt.expr->kind == EXPR_LITERAL) {
                    Id *xv = c->as.binary_expr.left->as.identifier_expr.id;
                    Id *tv = tb->stmt->as.assign_stmt.target->as.identifier_expr.id;
                    if (xv && tv && xv->length == tv->length &&
                        strncmp(xv->name, tv->name, (size_t)xv->length) == 0) {
                        TokenKind op = c->as.binary_expr.op;
                        int64_t C = c->as.binary_expr.right->as.literal_expr.value;
                        int64_t D = tb->stmt->as.assign_stmt.expr->as.literal_expr.value;
                        Range el = range_get(sema_ranges, xv);
                        if (!el.known) el = (Range){INT64_MIN, INT64_MAX, true};
                        switch (op) {   // el := x under !(x op C)
                            case TOKEN_ANGLE_BRACKET_RIGHT:       if (C   < el.max) el.max = C;   break;
                            case TOKEN_ANGLE_BRACKET_RIGHT_EQUAL: if (C-1 < el.max) el.max = C-1; break;
                            case TOKEN_ANGLE_BRACKET_LEFT:        if (C   > el.min) el.min = C;   break;
                            case TOKEN_ANGLE_BRACKET_LEFT_EQUAL:  if (C+1 > el.min) el.min = C+1; break;
                            default: el.known = false; break;
                        }
                        if (el.known && el.min <= el.max) {
                            int64_t lo = D < el.min ? D : el.min;
                            int64_t hi = D > el.max ? D : el.max;
                            range_set(sema_ranges, xv, range_make(lo, hi));
                        }
                    }
                }
            }
            break;
        }
        case STMT_FOR: {
            sema_infer_expr(s->as.for_stmt.iterable);
            sema_check_loop_invariants(s->as.for_stmt.invariants);
            // Range Analysis: Loop index
            Range end_range = range_unknown();
            Range start_range = range_unknown();
            // Iteration variable for `for V in start..end` is value_name.
            // (index_name is set only for the dual form `for I, V in ...`.)
            Id *iter_var = s->as.for_stmt.index_name
                ? s->as.for_stmt.index_name
                : s->as.for_stmt.value_name;
            if (sema_ranges && s->as.for_stmt.iterable->kind == EXPR_RANGE && iter_var) {
                start_range = sema_eval_range(s->as.for_stmt.iterable->as.range_expr.start, sema_ranges);
                end_range   = sema_eval_range(s->as.for_stmt.iterable->as.range_expr.end, sema_ranges);
                // VRA: seed the counter's lower bound whenever `start` is known,
                // even if `end` is not constant (`for i in 0..n` / `0..a.len`).
                // Previously the whole range was dropped unless BOTH ends were
                // known, discarding the always-true `i >= start` premise that
                // every arithmetic-index / reverse-iteration proof needs.
                // Safe: check_value_fits_type treats max within 4096 of INT64_MAX
                // as unbounded, so no false overflow; the counter is overwritten
                // post-loop.
                if (start_range.known) {
                    int64_t hi = end_range.known ? end_range.max - 1 : INT64_MAX;
                    range_set(sema_ranges, iter_var, range_make(start_range.min, hi));
                }
            }

            // S15 (VRA L3): collect affine updates in the body before widening.
            // For each `x = x + c` or `x = x - c`, capture init range and step
            // so we can compute post-loop range precisely.
            #define MAX_AFFINE 16
            Id   *affine_vars[MAX_AFFINE]; long long affine_steps[MAX_AFFINE];
            Range affine_inits[MAX_AFFINE]; int n_affine = 0;
            if (sema_ranges) {
                for (StmtList *b = s->as.for_stmt.body; b; b = b->next) {
                    Id *v = NULL; long long step = 0;
                    if (sema_is_affine_assign(b->stmt, &v, &step) && n_affine < MAX_AFFINE) {
                        affine_vars[n_affine]  = v;
                        affine_steps[n_affine] = step;
                        affine_inits[n_affine] = range_get(sema_ranges, v);
                        n_affine++;
                    }
                }
            }

            // Widen modified variables BEFORE body
            if (sema_ranges) sema_widen_loop(s->as.for_stmt.body, sema_ranges);

            // Sized-slice constraint injection: add symbolic "iter_var < end" constraint
            // scoped to the body so it doesn't pollute post-loop analysis.
            ConstraintEntry *__for_old_constraints = sema_ranges ? sema_ranges->constraints : NULL;
            if (sema_ranges && iter_var &&
                s->as.for_stmt.iterable->kind == EXPR_RANGE &&
                s->as.for_stmt.iterable->as.range_expr.end) {
                Expr *end_expr = s->as.for_stmt.iterable->as.range_expr.end;
                if (end_expr->kind == EXPR_MEMBER &&
                    end_expr->as.member_expr.target->kind == EXPR_IDENTIFIER &&
                    end_expr->as.member_expr.member->length == 3 &&
                    strncmp(end_expr->as.member_expr.member->name, "len", 3) == 0) {
                    // for i in 0..obj.len → i - __len_obj <= -1 inside body
                    Id *obj_id = end_expr->as.member_expr.target->as.identifier_expr.id;
                    char key[272];
                    int klen = 6 + (int)obj_id->length;
                    if (klen < (int)sizeof(key)) {
                        memcpy(key, "__len_", 6);
                        memcpy(key + 6, obj_id->name, obj_id->length);
                        Id *len_id = NULL;
                        for (RangeEntry *re = sema_ranges->head; re; re = re->next) {
                            if (re->var->length == klen &&
                                strncmp(re->var->name, key, klen) == 0) {
                                len_id = re->var;
                                break;
                            }
                        }
                        if (len_id) constraint_add(sema_ranges, iter_var, len_id, -1);
                    }
                } else if (end_expr->kind == EXPR_IDENTIFIER) {
                    // for i in 0..n → i - n <= -1 inside body
                    Id *n_id = end_expr->as.identifier_expr.id;
                    constraint_add(sema_ranges, iter_var, n_id, -1);
                }
            }

            sema_push_scope();
            for (StmtList *b = s->as.for_stmt.body; b; b = b->next)
                walk_stmt(b->stmt);
            sema_pop_scope();

            // Restore constraint scope: the symbolic bound only holds inside the body
            if (sema_ranges) sema_ranges->constraints = __for_old_constraints;

            // SOUNDNESS: the loop body may have mutated an OUTER-guarded variable —
            // invalidate any guard whose variable the body assigns.
            sema_invalidate_guards_for_body(s->as.for_stmt.body);
            sema_invalidate_constraints_for_body(s->as.for_stmt.body);

            // Widen modified variables AFTER body
            if (sema_ranges) sema_widen_loop(s->as.for_stmt.body, sema_ranges);

            // S15 (VRA L3): post-loop affine recap.
            // For each affine var, compute final range from init + step * iter_count.
            // Iter count = end - start (loop iterates exactly that many times).
            //
            // P0: this exact recap is SOUND only when the loop body cannot exit
            // early or skip iterations, and steps each var exactly once. A
            // break/continue/return, or the same var stepped twice at top level,
            // makes the real final value differ from the recap — which then lets
            // the bounds checker "prove" an out-of-bounds index (ASan-confirmed).
            // When unsafe, discard the recap: sema_widen_loop already set a sound
            // (wider) range for these vars above.
            bool recap_unsafe = loop_body_defeats_affine_recap(s->as.for_stmt.body);
            for (int i = 0; !recap_unsafe && i < n_affine; i++)      // same var stepped twice
                for (int j = i + 1; j < n_affine; j++)
                    if (affine_vars[i] && affine_vars[j] &&
                        affine_vars[i]->length == affine_vars[j]->length &&
                        strncmp(affine_vars[i]->name, affine_vars[j]->name,
                                affine_vars[i]->length) == 0) { recap_unsafe = true; break; }
            if (!recap_unsafe && sema_ranges && n_affine > 0 && start_range.known && end_range.known) {
                long long iter_min = end_range.min - start_range.max;
                long long iter_max = end_range.max - start_range.min;
                if (iter_min < 0) iter_min = 0;  // empty-loop case
                if (iter_max < 0) iter_max = 0;
                for (int i = 0; i < n_affine; i++) {
                    if (!affine_inits[i].known) continue;
                    long long step = affine_steps[i];
                    long long delta_min, delta_max;
                    if (step >= 0) {
                        delta_min = step * iter_min;
                        delta_max = step * iter_max;
                    } else {
                        delta_min = step * iter_max;
                        delta_max = step * iter_min;
                    }
                    Range r = range_make(
                        affine_inits[i].min + delta_min,
                        affine_inits[i].max + delta_max);
                    range_set(sema_ranges, affine_vars[i], r);
                }
            }

            // Preserve loop index value at exit. A clean `for i in start..end`
            // exits with i == end; but with a break the index can be anywhere in
            // [start, end], so widen it conservatively rather than claim `end`.
            if (sema_ranges && iter_var && end_range.known) {
                if (recap_unsafe && start_range.known)
                    range_set(sema_ranges, iter_var, range_make(start_range.min, end_range.max));
                else
                    range_set(sema_ranges, iter_var, end_range);
            }
            #undef MAX_AFFINE
            break;
        }
        case STMT_WHILE: {
            sema_infer_expr(s->as.while_stmt.cond);
            sema_check_loop_invariants(s->as.while_stmt.invariants);
            if (s->as.while_stmt.measure_written) sema_check_written_measure(s->as.while_stmt.measure);

            // Bounded-counter capture: find guarded +1 counters and their PRE-LOOP
            // ranges now, before any widening, so v <= B can be re-established after.
            BCEntry bc_ents[BC_MAX]; int bc_n = 0;
            Range bc_vpre[BC_MAX]; Range bc_bpre[BC_MAX];
            if (sema_ranges) {
                Id *gv[BC_MAX]; Id *gb[BC_MAX];
                bc_scan(s->as.while_stmt.body, gv, gb, 0, bc_ents, &bc_n);
                for (int k = 0; k < bc_n; k++) {
                    bc_vpre[k] = bc_ents[k].v ? range_get(sema_ranges, bc_ents[k].v) : range_unknown();
                    bc_bpre[k] = bc_ents[k].b ? range_get(sema_ranges, bc_ents[k].b) : range_unknown();
                }
            }

            // Auto-infer `decreasing` when measure is absent and all conditions are
            // pointer-in-arr guards (p in arr) or backward pointer guards (p > arr_ptr).
            // Synthesizes measure as sum of (p - &arr[0]) or (p - arr_ptr).
            if (!s->as.while_stmt.measure && current_function_decl &&
                current_function_decl->kind == DECL_FUNCTION) {
                // Collect pointer conditions from AND-chain
                Expr *ptr_exprs[8]; Expr *arr_exprs[8];
                bool  is_backward[8]; int n_ptrs = 0;
                {
                    Expr *stk[16]; int top = 0; stk[top++] = s->as.while_stmt.cond;
                    while (top > 0) {
                        Expr *ce = stk[--top];
                        if (!ce || ce->kind != EXPR_BINARY) continue;
                        if (ce->as.binary_expr.op == TOKEN_KEYWORD_AND && top < 14) {
                            stk[top++] = ce->as.binary_expr.left;
                            stk[top++] = ce->as.binary_expr.right;
                        } else if (ce->as.binary_expr.op == TOKEN_KEYWORD_IN) {
                            Expr *lhs = ce->as.binary_expr.left;
                            if (lhs && lhs->type && lhs->type->kind == TYPE_POINTER && n_ptrs < 8) {
                                ptr_exprs[n_ptrs] = lhs;
                                arr_exprs[n_ptrs] = ce->as.binary_expr.right;
                                is_backward[n_ptrs] = false;
                                n_ptrs++;
                            }
                        } else if (ce->as.binary_expr.op == TOKEN_ANGLE_BRACKET_RIGHT) {
                            // p > arr_ptr — backward guard
                            Expr *lhs = ce->as.binary_expr.left;
                            Expr *rhs = ce->as.binary_expr.right;
                            if (lhs && lhs->type && lhs->type->kind == TYPE_POINTER && n_ptrs < 8) {
                                ptr_exprs[n_ptrs] = lhs;
                                arr_exprs[n_ptrs] = rhs;
                                is_backward[n_ptrs] = true;
                                n_ptrs++;
                            }
                        }
                    }
                }
                // Build measure from decreasing pointers
                Expr *synth_measure = NULL;
                for (int i = 0; i < n_ptrs; i++) {
                    Expr *ptr = ptr_exprs[i];
                    if (ptr->kind != EXPR_IDENTIFIER) continue;
                    Id *pid = ptr->as.identifier_expr.id;
                    if (!body_has_ptr_decrement(s->as.while_stmt.body, pid)) continue;
                    // Build the subtracted base: &arr[0] for forward, arr_ptr for backward
                    Expr *base_ptr;
                    if (is_backward[i]) {
                        // arr_exprs[i] is already a pointer — use directly as `p - arr_ptr`
                        base_ptr = arr_exprs[i];
                    } else {
                        // Build &arr[0]
                        Expr *zero = arena_push_aligned(sema_arena, Expr);
                        memset(zero, 0, sizeof(Expr));
                        zero->kind = EXPR_LITERAL; zero->line = s->line; zero->col = s->col;
                        Expr *aidx = arena_push_aligned(sema_arena, Expr);
                        memset(aidx, 0, sizeof(Expr));
                        aidx->kind = EXPR_INDEX;
                        aidx->as.index_expr.target = arr_exprs[i];
                        aidx->as.index_expr.index = zero;
                        aidx->line = s->line; aidx->col = s->col;
                        Expr *aaddr = arena_push_aligned(sema_arena, Expr);
                        memset(aaddr, 0, sizeof(Expr));
                        aaddr->kind = EXPR_ADDR;
                        aaddr->as.addr_expr.expr = aidx;
                        aaddr->line = s->line; aaddr->col = s->col;
                        base_ptr = aaddr;
                    }
                    // p - base_ptr
                    Expr *term = arena_push_aligned(sema_arena, Expr);
                    memset(term, 0, sizeof(Expr));
                    term->kind = EXPR_BINARY;
                    term->as.binary_expr.op = TOKEN_MINUS;
                    term->as.binary_expr.left = ptr;
                    term->as.binary_expr.right = base_ptr;
                    term->line = s->line; term->col = s->col;
                    if (!synth_measure) {
                        synth_measure = term;
                    } else {
                        Expr *plus = arena_push_aligned(sema_arena, Expr);
                        memset(plus, 0, sizeof(Expr));
                        plus->kind = EXPR_BINARY;
                        plus->as.binary_expr.op = TOKEN_PLUS;
                        plus->as.binary_expr.left = synth_measure;
                        plus->as.binary_expr.right = term;
                        plus->line = s->line; plus->col = s->col;
                        synth_measure = plus;
                    }
                }
                if (synth_measure) {
                    s->as.while_stmt.measure = synth_measure;
                } else {
                    // No pointer measure — try a SCALAR measure inferred from a
                    // relational condition (`i < n` → `n - i`, etc.). Verify it
                    // silently; keep it only if it provably decreases and stays
                    // non-negative (same gate as an explicit `decreasing`). This is
                    // the ergonomic win: the ubiquitous counting loop needs no clause.
                    Expr *cand = synth_measure_from_cond(s->as.while_stmt.cond, s->line, s->col);
                    bool ok = false;
                    if (cand) {
                        s->as.while_stmt.measure = cand;
                        sema_infer_expr(cand);
                        ok = sema_verify_bounded_while_impl(s);
                        if (!ok) s->as.while_stmt.measure = NULL;  // discard; not provable
                    }
                    // The legacy "loop without a measure is E011" rejection is DELETED: the
                    // sovereign termination pass raises that obligation per loop HEADER and names
                    // the three ways out, and its advice is current (this one still said "or use
                    // `proc`"). Inference still runs, because a measure it can synthesise is what
                    // keeps the ubiquitous counting loop free of a clause — only the diagnostic
                    // moved.
                    (void)ok;
                }
            }

            if (s->as.while_stmt.measure) {
                // The measure is a PROOF TERM, never emitted and never evaluated except
                // where the loop runs — which is exactly the scope E080 judges it in on
                // the next line ("non-negative when the loop condition holds"). Inferring
                // it outside that scope range-checked it against facts that do not apply:
                // `while i < n decreasing n - i` with `var i usize = 1` reported an
                // underflow on `n - i`, because n was unconstrained there while the guard
                // gives n > i. Apply the condition, infer, then pop back — the constraint
                // table is push-based, so restoring head+constraints undoes everything.
                if (sema_ranges) {
                    RangeEntry *h0 = sema_ranges->head;
                    ConstraintEntry *c0 = sema_ranges->constraints;
                    sema_apply_constraint(s->as.while_stmt.cond, sema_ranges);
                    sema_infer_expr(s->as.while_stmt.measure);
                    sema_ranges->head = h0; sema_ranges->constraints = c0;
                } else {
                    sema_infer_expr(s->as.while_stmt.measure);
                }
                sema_verify_bounded_while(s);
            }

            // L3 affine analysis for WHILE loops.
            // Collect monotone variables before widening so we can recover
            // their upper/lower bounds after the conservative widen.
            Id   *wl3_vars[MAX_AFFINE_L3]; long long wl3_steps[MAX_AFFINE_L3];
            Range wl3_inits[MAX_AFFINE_L3]; int n_wl3 = 0;
            if (sema_ranges) {
                l3_scan_affine(s->as.while_stmt.body,
                               wl3_vars, wl3_steps, wl3_inits, &n_wl3, MAX_AFFINE_L3,
                               sema_ranges);
            }

            // L3 pointer monotone: register pointers that only decrement.
            // Then mark the while condition's `p in arr` expressions with dead upper bounds.
            l3_register_ptr_monotone(s->as.while_stmt.body);
            l3_mark_dead_upper_bounds(s->as.while_stmt.cond, sema_ptr_monotone);
            if (sema_ranges)
                l3_mark_dead_lower_bounds(s->as.while_stmt.cond,
                                          s->as.while_stmt.body);

            // Inductive-invariant recovery: snapshot the entry range of every
            // var the body assigns BEFORE widening, so sema_apply_loop_invariant
            // can seed its candidate from the pre-loop value.
            Id   *liv_vars[LIV_MAX_VARS]; int liv_n = 0;
            Range liv_entry[LIV_MAX_VARS];
            if (sema_ranges) {
                liv_collect(s->as.while_stmt.body, liv_vars, &liv_n, LIV_MAX_VARS);
                for (int i = 0; i < liv_n; i++)
                    liv_entry[i] = range_get(sema_ranges, liv_vars[i]);
            }

            // L3 mask-invariant: a var assigned ONLY `v = X & C` stays in [0, C].
            // Snapshot the entry range before widening — the invariant holds only if
            // the entry value is already within [0, C] (else the top-of-loop use
            // precedes the first mask). The masked ring index `h = (h+1) & 63`.
            Id   *msk_vars[MAX_AFFINE_L3]; int64_t msk_caps[MAX_AFFINE_L3];
            bool  msk_excl[MAX_AFFINE_L3]; Range msk_entry[MAX_AFFINE_L3]; int n_msk = 0;
            if (sema_ranges) {
                l3_scan_masked(s->as.while_stmt.body, msk_vars, msk_caps, msk_excl,
                               &n_msk, MAX_AFFINE_L3);
                for (int i = 0; i < n_msk; i++)
                    msk_entry[i] = range_get(sema_ranges, msk_vars[i]);
            }

            // Widen modified variables BEFORE body (conservative)
            if (sema_ranges) sema_widen_loop(s->as.while_stmt.body, sema_ranges);

            // Inductive invariant: recover verified bounds the blanket widen
            // discarded (binary search: `0 <= lo < hi <= len`). Only tightens,
            // and only when the invariant is proven inductive — else no-op.
            if (sema_ranges)
                sema_apply_loop_invariant(s->as.while_stmt.body, s->as.while_stmt.cond,
                                          sema_ranges, liv_vars, liv_entry, liv_n);

            // L3 mask apply: re-establish [0, C] for a masked var after widen, but
            // ONLY if its entry value was already in [0, C] (soundness: the top-of-
            // loop use in the first iteration precedes that iteration's mask).
            if (sema_ranges) {
                for (int i = 0; i < n_msk; i++) {
                    if (msk_excl[i] || msk_caps[i] < 0) continue;
                    if (!msk_entry[i].known || msk_entry[i].min < 0 ||
                        msk_entry[i].max > msk_caps[i]) continue;
                    Range cur = range_get(sema_ranges, msk_vars[i]);
                    Range r = range_make(0, msk_caps[i]);
                    if (cur.known) { if (cur.min > r.min) r.min = cur.min;
                                     if (cur.max < r.max) r.max = cur.max; }
                    if (r.min <= r.max) range_set(sema_ranges, msk_vars[i], r);
                }
            }

            // L3 apply: re-establish monotone bounds after widen.
            // Non-increasing vars: upper bound = initial max (preserved throughout).
            // Non-decreasing vars: lower bound = initial min (preserved throughout).
            if (sema_ranges) {
                for (int i = 0; i < n_wl3; i++) {
                    if (!wl3_vars[i]) continue; // conflicted (not monotone)
                    if (!wl3_inits[i].known) continue;
                    Range cur = range_get(sema_ranges, wl3_vars[i]);
                    if (wl3_steps[i] < 0) {
                        // Monotone non-increasing: x ≤ initial_max throughout loop
                        // Re-apply upper bound after widen
                        if (!cur.known || cur.max > wl3_inits[i].max) {
                            Range r = cur.known
                                ? range_make(cur.min, wl3_inits[i].max)
                                : range_make(INT64_MIN, wl3_inits[i].max);
                            r.known = true;
                            range_set(sema_ranges, wl3_vars[i], r);
                        }
                    } else if (wl3_steps[i] > 0) {
                        // Monotone non-decreasing: x ≥ initial_min throughout loop
                        if (!cur.known || cur.min < wl3_inits[i].min) {
                            Range r = cur.known
                                ? range_make(wl3_inits[i].min, cur.max)
                                : range_make(wl3_inits[i].min, INT64_MAX);
                            r.known = true;
                            range_set(sema_ranges, wl3_vars[i], r);
                        }
                    }
                }
            }

            {   // Apply condition constraints + in-guards for body
                RangeEntry *old_head = sema_ranges ? sema_ranges->head : NULL;
                ConstraintEntry *old_constraints = sema_ranges ? sema_ranges->constraints : NULL;
                InGuardEntry *old_guards = sema_in_guards;

                if (sema_ranges) sema_apply_constraint(s->as.while_stmt.cond, sema_ranges);
                sema_push_in_guards(s->as.while_stmt.cond);

                sema_push_scope();
                for (StmtList *b = s->as.while_stmt.body; b; b = b->next)
                    walk_stmt(b->stmt);
                sema_pop_scope();

                if (sema_ranges) {
                    sema_ranges->head = old_head;
                    sema_ranges->constraints = old_constraints;
                }
                sema_in_guards = old_guards;
            }

            // Widen modified variables AFTER body
            if (sema_ranges) sema_widen_loop(s->as.while_stmt.body, sema_ranges);

            // SOUNDNESS: the loop body may have mutated an OUTER-guarded variable —
            // invalidate any guard whose variable the body assigns.
            sema_invalidate_guards_for_body(s->as.while_stmt.body);
            sema_invalidate_constraints_for_body(s->as.while_stmt.body);

            // After the loop, the condition is FALSE — the loop ran until it failed.
            // Apply the negated condition to the continuation so a post-loop use knows
            // the exit state (`while j > 0 { … }` ends at j == 0, so `a[j]` == `a[0]`).
            // Sound only with no `break` at this loop level (a break can leave the loop
            // with the condition still true); widening above already reset the loop
            // vars, so this refines that sound over-approximation, never loosens it.
            if (sema_ranges && !stmts_have_toplevel_break(s->as.while_stmt.body)) {
                sema_apply_negated_constraint(s->as.while_stmt.cond, sema_ranges);
            }

            // Re-establish v <= B for each clean bounded counter (guarded +1, no other
            // write) whose pre-loop value provably satisfied v <= B. The invariant
            // survived every iteration, so the widening above was too coarse.
            if (sema_ranges) {
                for (int k = 0; k < bc_n; k++) {
                    if (bc_ents[k].disq || !bc_ents[k].b || !bc_ents[k].v) continue;
                    // entry condition: v_pre <= B_pre (else the guard never runs and v
                    // could exceed B). Requires both bounds known and v.max <= B.min.
                    if (!bc_vpre[k].known || !bc_bpre[k].known) continue;
                    if (bc_vpre[k].max > bc_bpre[k].min) continue;
                    constraint_add(sema_ranges, bc_ents[k].v, bc_ents[k].b, 0); // v - B <= 0
                }
            }
            break;
        }
        case STMT_ASSIGN:
            sema_infer_expr(s->as.assign_stmt.expr);
            { Expr *keep = sema_store_target; sema_store_target = s->as.assign_stmt.target;
              sema_infer_expr(s->as.assign_stmt.target);
              sema_store_target = keep; }
            sema_check_write_through_readonly(s->as.assign_stmt.target, s->line, s->col);
            if (s->as.assign_stmt.target->kind == EXPR_INDEX || s->as.assign_stmt.target->kind == EXPR_MEMBER)
                sema_check_place_writable(s->as.assign_stmt.target, s->line, s->col, "write to an element or field of");

            // COHERENCE (§2.9): a raw pointer `*T` is the unsafe/interop tool — it
            // is not borrow-checked, and mutating a struct field through it in SAFE
            // code silently emitted `const T*` C that gcc rejects. Writing a field
            // through a pointer outside `unsafe` is rejected here, pointing at the
            // idiomatic in-place mutation: a `var` (mutable borrow) parameter. (Index
            // writes `out[i]=…` through sized array/slice OUTPUT params stay valid —
            // only field writes `p.f=…` through a `*T` pointer are caught.)
            if (!sema_in_unsafe_block &&
                s->as.assign_stmt.target->kind == EXPR_MEMBER) {
                Expr *base = s->as.assign_stmt.target->as.member_expr.target;
                if (base && base->type && base->type->kind == TYPE_POINTER) {
                    Id *bid = base->kind == EXPR_IDENTIFIER ? base->as.identifier_expr.id : NULL;
                    fprintf(stderr, "[E009] Error Ln %li, Col %li: cannot mutate a field through a raw pointer "
                            "`*T`%s%.*s%s in safe code — `*T` is the unsafe/interop tool and is not borrow-checked. "
                            "For in-place mutation take a `var` (mutable borrow) parameter, e.g. `func f(var x T)`, "
                            "or wrap the write in an `unsafe` block.\n",
                            s->line, s->col,
                            bid ? " (`" : "", bid ? (int)bid->length : 0, bid ? bid->name : "", bid ? "`)" : "");
                    diagnostic_show_line(s->line, s->col);
                    exit(1);
                }
            }

            // SOUNDNESS: reassigning an identifier invalidates any in-guard that
            // references it (index or container), so a stale `i in a` cannot keep
            // proving `a[i]` after `i` has changed. The same applies to a relational
            // constraint (`i < n`): a stale one would let the bounds prover chain it
            // to prove an out-of-range `a[i]` after `i` is mutated.
            if (s->as.assign_stmt.target->kind == EXPR_IDENTIFIER) {
                Id *tgt = s->as.assign_stmt.target->as.identifier_expr.id;
                sema_invalidate_in_guards(tgt);
                sema_invalidate_constraints(tgt);
                // SOUNDNESS: reassigning a slice local `s` changes its length, so any
                // `i < s.len` guard captured as `i - __len_s <= -1` is now stale.
                // Drop constraints on the synthetic __len_s too, else `s[i]` could keep
                // proving in-bounds against the OLD length after `s = <shorter slice>`
                // (a real OOB the local __len_ seeding would otherwise admit).
                if (tgt && tgt->length > 0) {
                    char lk[272]; int lkl = 6 + (int)tgt->length;
                    if (lkl < (int)sizeof(lk)) {
                        memcpy(lk, "__len_", 6);
                        memcpy(lk + 6, tgt->name, tgt->length);
                        Id lid; lid.name = lk; lid.length = lkl;
                        sema_invalidate_constraints(&lid);
                    }
                }
            }

            // (The struct `in` invariant — E121 — is the IR's: asserted at construction, at every
            // field store and container store, lowered in ir_lower_field_invariant_asserts. The
            // check that stood here accepted every SLICE container unconditionally.)

            // Q-002 Phase 5: overflow-at-boundary check (assignment).
            // Covers all assign target shapes: identifier / field / index.
            if (sema_ranges && s->as.assign_stmt.target && s->as.assign_stmt.target->type) {
                Range r = sema_eval_range(s->as.assign_stmt.expr, sema_ranges);
                Expr *tgt = s->as.assign_stmt.target;
                char label[160];
                const char *ctx = "assignment to";
                if (tgt->kind == EXPR_IDENTIFIER && tgt->as.identifier_expr.id) {
                    int n = (int)tgt->as.identifier_expr.id->length;
                    if (n > 159) n = 159;
                    memcpy(label, tgt->as.identifier_expr.id->name, n);
                    label[n] = '\0';
                } else if (tgt->kind == EXPR_MEMBER && tgt->as.member_expr.member) {
                    int n = (int)tgt->as.member_expr.member->length;
                    if (n > 150) n = 150;
                    label[0] = '.';
                    memcpy(label + 1, tgt->as.member_expr.member->name, n);
                    label[n + 1] = '\0';
                    ctx = "assignment to field";
                } else if (tgt->kind == EXPR_INDEX) {
                    label[0] = '\0';
                    ctx = "assignment to indexed element";
                } else {
                    label[0] = '\0';
                }
                sema_union_coerce(&s->as.assign_stmt.expr, tgt->type);  // `T | markers` construction
                check_conversion(s->as.assign_stmt.expr->type, tgt->type, r,
                    s->as.assign_stmt.expr, s->line, s->col, ctx, label);
            }
            if (sema_ranges && s->as.assign_stmt.target->kind == EXPR_IDENTIFIER) {
                Expr *rhs = s->as.assign_stmt.expr;
                Id *lhs_id = s->as.assign_stmt.target->as.identifier_expr.id;

                // 1. Update Range
                Range r = sema_eval_range(rhs, sema_ranges);
                range_set(sema_ranges, lhs_id, r);
                
                // 2. Linear Constraints: x = y + c
                if (rhs->kind == EXPR_BINARY) {
                    TokenKind op = rhs->as.binary_expr.op;
                    Expr *rl = rhs->as.binary_expr.left;
                    Expr *rr = rhs->as.binary_expr.right;
                    
                    // x = y + c
                    if (op == TOKEN_PLUS && rl->kind == EXPR_IDENTIFIER && rr->kind == EXPR_LITERAL) {
                        int64_t c = rr->as.literal_expr.value;
                        constraint_add(sema_ranges, lhs_id, rl->as.identifier_expr.id, c);
                        constraint_add(sema_ranges, rl->as.identifier_expr.id, lhs_id, -c);
                    }
                    // x = c + y
                    else if (op == TOKEN_PLUS && rl->kind == EXPR_LITERAL && rr->kind == EXPR_IDENTIFIER) {
                        int64_t c = rl->as.literal_expr.value;
                        constraint_add(sema_ranges, lhs_id, rr->as.identifier_expr.id, c);
                        constraint_add(sema_ranges, rr->as.identifier_expr.id, lhs_id, -c);
                    }
                    // x = y - c
                    else if (op == TOKEN_MINUS && rl->kind == EXPR_IDENTIFIER && rr->kind == EXPR_LITERAL) {
                        int64_t c = rr->as.literal_expr.value;
                        constraint_add(sema_ranges, lhs_id, rl->as.identifier_expr.id, -c);
                        constraint_add(sema_ranges, rl->as.identifier_expr.id, lhs_id, c);
                    }
                }
                // x = y
                else if (rhs->kind == EXPR_IDENTIFIER) {
                    constraint_add(sema_ranges, lhs_id, rhs->as.identifier_expr.id, 0);
                    constraint_add(sema_ranges, rhs->as.identifier_expr.id, lhs_id, 0);
                }
            }
            break;
        case STMT_EXPR:
            sema_infer_expr(s->as.expr_stmt.expr);
            break;
        case STMT_RETURN:
            sema_infer_expr(s->as.return_stmt.value);
            // ★ A FUNCTION THAT RETURNS NOTHING RETURNS NOTHING (I.151). `func f(x i32) { return x }`
            // was accepted, and its C, `return v0;` in a `void` function, is a constraint violation
            // (C11 6.8.6.4) that gcc only warns about.
            if (s->as.return_stmt.value && !current_return_type && current_function_decl &&
                current_function_decl->kind == DECL_FUNCTION && current_function_decl->as.function_decl.name) {
                Id *fn = current_function_decl->as.function_decl.name;
                fprintf(stderr, "[E012] Error Ln %li, Col %li: function '%.*s' returns no value, and this "
                        "`return` gives one.\n", (long)s->line, (long)s->col, (int)fn->length, fn->name);
                diagnostic_show_line(s->line, s->col);
                exit(1);
            }
            // ★ AND A FUNCTION THAT RETURNS A VALUE RETURNS ONE (br1), I.151's other direction. A bare
            // `return` in `func g() i32 >= 0 and <= 3` was accepted: it counted as a return for E018,
            // every caller took the declared refinement as established, and the C was `return;` in an
            // `int32_t` function (C99 6.8.6.4), an indeterminate value: `t[g()]` read out of bounds, a
            // `mov *void` result was freed as garbage, a `var i32` result was written through (hole 31).
            // A [noreturn] function has no result, so it never reaches here.
            if (!s->as.return_stmt.value && current_return_type && current_function_decl &&
                current_function_decl->kind == DECL_FUNCTION && current_function_decl->as.function_decl.name) {
                Id *fn = current_function_decl->as.function_decl.name;
                char tb[128]; type_describe(current_return_type, tb, sizeof tb);
                const char *md = current_return_type->mode == MODE_OWNED ? "mov "
                               : current_return_type->mode == MODE_MUTABLE ? "var " : "";
                fprintf(stderr, "[E012] Error Ln %li, Col %li: '%.*s' returns %s%s, so this `return` needs a "
                        "value\n", (long)s->line, (long)s->col, (int)fn->length, fn->name, md, tb);
                diagnostic_show_line(s->line, s->col);
                exit(1);
            }
            sema_union_coerce(&s->as.return_stmt.value, current_return_type);  // `T | markers` construction
            // Q-002 Phase 5: overflow-at-boundary check (return).
            if (sema_ranges && s->as.return_stmt.value && current_return_type) {
                Range r = sema_eval_range(s->as.return_stmt.value, sema_ranges);
                const char *fname = "?";
                int fn_len = 1;
                if (current_function_decl && current_function_decl->as.function_decl.name) {
                    fname = current_function_decl->as.function_decl.name->name;
                    fn_len = (int)current_function_decl->as.function_decl.name->length;
                }
                char buf[160];
                if (fn_len > 159) fn_len = 159;
                memcpy(buf, fname, fn_len);
                buf[fn_len] = '\0';
                check_conversion(s->as.return_stmt.value->type, current_return_type, r,
                    s->as.return_stmt.value, s->line, s->col, "return from function", buf);
            }
            
            break;
        case STMT_MATCH: {
            sema_infer_expr(s->as.match_stmt.value);
            // Union scrutinee: reaching the value is the `else` arm, which narrows
            // the scrutinee to the value type — but only when every marker is
            // matched explicitly (else the `else` arm could BE a marker).
            bool else_narrows = union_else_covers_payload(s->as.match_stmt.value,
                                                          s->as.match_stmt.cases);
            for (StmtMatchCase *c = s->as.match_stmt.cases; c; c = c->next) {
                sema_push_scope();
                NarrowEntry *old_narrows = sema_narrows;
                Expr *nv = NULL;
                if (else_narrows && c->patterns == NULL &&     // the `else` arm
                    (s->as.match_stmt.value->kind != EXPR_IDENTIFIER || nr_narrowable(s->as.match_stmt.value))) {
                    NarrowEntry *ne = arena_push_aligned(sema_arena, NarrowEntry);
                    ne->var = s->as.match_stmt.value; ne->kill = false;
                    ne->next = sema_narrows; sema_narrows = ne;
                    nv = s->as.match_stmt.value;
                }
                for (ExprList *p = c->patterns; p; p = p->next) {
                    sema_infer_expr(p->expr);
                }
                for (StmtList *b = c->body; b; b = b->next) {
                    sema_narrow_end_at(b->stmt, nv);     // a write ends it (nr1)
                    walk_stmt(b->stmt);
                }
                sema_narrows = old_narrows;
                sema_pop_scope();
            }
            break;
        }
        case STMT_UNSAFE: {
            bool old_unsafe = sema_in_unsafe_block;
            sema_in_unsafe_block = true;
            sema_push_scope();
            for (StmtList *b = s->as.unsafe_stmt.body; b; b = b->next) {
                walk_stmt(b->stmt);
            }
            sema_pop_scope();
            sema_in_unsafe_block = old_unsafe;
            break;
        }
        case STMT_DEFER:
            walk_stmt(s->as.defer_stmt.stmt);
            break;
        case STMT_COMPTIME_IF: {
            // F-049: the taken branch must be walked so VRA/bounds run on it.
            // resolve_stmt evaluated the condition and marked is_taken.
            StmtList *branch = s->as.comptime_if_stmt.is_taken
                ? s->as.comptime_if_stmt.then_body
                : s->as.comptime_if_stmt.else_branch;
            sema_push_scope();
            for (StmtList *b = branch; b; b = b->next) walk_stmt(b->stmt);
            sema_pop_scope();
            break;
        }
        default: break;
    }
}

/*──────────────────────────────────────────────────────────────────╗
│ F3.3 effect inference (DIRECT effects; E1)                        │
│ Unions every effect a body has into an EffectSet, and never stops │
│ early. Transitive callee propagation is E2.                       │
╚──────────────────────────────────────────────────────────────────*/
static EffectSet g_eff_acc;
static bool      g_eff_opaque_div;   // see DeclFunction.eff_opaque_diverge
static Decl     *g_eff_self;
static void eff_visit_expr(Expr *e);
static void eff_visit_stmt(Stmt *s);
static void eff_visit_list(StmtList *l) { for (; l; l = l->next) eff_visit_stmt(l->stmt); }
static EffectSet effect_full(Decl *d);   // E2: transitive, memoized

// D-42: a call THROUGH A FUNCTION POINTER. The callee resolves to a VARIABLE (a parameter or
// local of type `*func(..)R` / `*proc(..)R`), not to a function declaration, so every effect
// path that keys on `callee->decl->kind` missed it entirely: an indirect call contributed
// NOTHING, a function whose only impurity was calling through a pointer came out pure and
// total, W130 advised downgrading it to `func`, and taking that advice produced a `func` that
// performs IO — which P4 says cannot happen.
//
// The arrow carries its own bound. `*func` targets are checked total and pure at assignment
// (E122 / fnptr_totality_fail), so a call through one contributes nothing; a `*proc` may do
// anything observable. This is Nielson & Nielson's latent effect, read off the type instead of
// off a declaration that is not there.
static bool sema_call_via_fnptr(Expr *callee, EffectSet *row) {
    if (!callee) return false;
    Type *t = callee->type;
    if ((!t || t->kind != TYPE_FUNC) && callee->decl &&
        callee->decl->kind == DECL_VARIABLE)
        t = callee->decl->as.variable_decl.type;
    if (!t || t->kind != TYPE_FUNC) return false;
    if (row) *row = t->func_effects;
    return true;
}

static void eff_visit_expr(Expr *e) {
    if (!e) return;
    // A read or a write of a volatile place (an assignment's target is visited too) is io: a
    // device sees it. Taking its address (`&r.ctrl`) is not visited, and is no access.
    if (sema_place_volatile(e)) g_eff_acc |= EFFECT_IO;
    switch (e->kind) {
        case EXPR_CALL: {
            Expr *callee = e->as.call_expr.callee;
            EffectSet fnptr_row = 0;
            if (callee && callee->kind == EXPR_IDENTIFIER && callee->as.identifier_expr.id &&
                callee->as.identifier_expr.id->length == 5 &&
                memcmp(callee->as.identifier_expr.id->name, "panic", 5) == 0) {
                g_eff_acc |= EFFECT_RAISES;
            } else if (sema_call_via_fnptr(callee, &fnptr_row)) {
                // D-42: charge the arrow's bound, not nothing — and now the bound is the ROW the
                // arrow declares rather than a hardcoded stand-in for "*proc". That stand-in was
                // `IO|RAISES|DIVERGE`, which quietly OMITTED `alloc`: once E.6 made `alloc`
                // consent-gated, a call through a pointer to an allocating function needed no
                // acknowledgement. Charging the row cannot have that gap by construction.
                g_eff_acc |= fnptr_row;
                if (fnptr_row & EFFECT_DIVERGE) g_eff_opaque_div = true;
            } else if (callee && callee->decl) {
                // E2: a call carries the callee's WHOLE effect set (transitive).
                // effect_full resolves extern func -> {}, extern proc -> IO,
                // func/proc -> their inferred effects, and a recursion cycle ->
                // Diverge (via the in-progress guard).
                EffectSet ce = effect_full(callee->decl);
                g_eff_acc |= ce;
                // BELIEVED divergence, propagated: straight from an extern's row, or inherited
                // from a callee that got it from one.
                if (ce & EFFECT_DIVERGE) {
                    DeclKind ck = callee->decl->kind;
                    if (ck == DECL_EXTERN_FUNCTION)
                        g_eff_opaque_div = true;
                    else if ((ck == DECL_FUNCTION)
                             && callee->decl->as.function_decl.eff_opaque_diverge)
                        g_eff_opaque_div = true;
                }
                // ★ A CALLEE'S WRITTEN `diverge` IS BELIEVED DIVERGENCE TOO (H1, Documentation's
                // substring study). A function whose row names `diverge` owes no termination
                // obligation: the engine checks nothing about whether it ends, exactly as for an
                // extern's row. So the termination seam must not stand its divergence down in the
                // caller: nothing downstream would mention it. It did, and a `func` with no row
                // calling `d(x) effects diverge` was accepted and looped for ever, against spec 12
                // ("diverge enters this function's row and every caller must acknowledge it").
                // Only the WRITTEN row is charged, not the inferred one: a total callee's own loops
                // are proven by the engine, whatever the effect inference says about them.
                // ...and the written `diverge` ENTERS the row, not only the flag that keeps it there.
                // The row above is the callee's INFERRED one, and the front end's scan of its loops is
                // no verdict: `while i < n { if i == 3 { continue } i = i + 1 }` read as bounded (the
                // scan does not see `continue`), so `diverge` never reached the caller's row, the flag
                // had nothing to keep, and a `func` calling it was accepted and hung (Documentation,
                // 2026-10-26). A callee whose loop does end is charged too: its row is its contract,
                // and nothing checks a function that declares `diverge` (a pointer's call charges
                // its arrow's row the same way, above).
                if (callee->decl->kind == DECL_FUNCTION && callee->decl->as.function_decl.effects_declared &&
                    (callee->decl->as.function_decl.effects_bound & EFFECT_DIVERGE)) {
                    g_eff_opaque_div = true;
                    g_eff_acc |= EFFECT_DIVERGE;
                }
            }
            eff_visit_expr(callee);
            for (ExprList *a = e->as.call_expr.args; a; a = a->next) eff_visit_expr(a->expr);
            break;
        }
        case EXPR_IDENTIFIER:
            // ⚠ UNREACHABLE BY LANGUAGE DESIGN, and kept deliberately. A top-level `var` is
            // [E100] — Lain has no mutable global state — so `is_global && is_mutable` cannot
            // hold. It stays as the fail-closed shape this rule would need if that ever
            // changed, rather than being deleted and silently forgotten. `effects write` is
            // no longer sayable in source (see parse_effects_clause): a bound on an effect
            // whose domain is empty is an assertion of nothing.
            if (e->is_global && e->decl && e->decl->kind == DECL_VARIABLE &&
                e->decl->as.variable_decl.is_mutable) g_eff_acc |= EFFECT_UNMODELLED_WRITE;
            break;
        case EXPR_BINARY: eff_visit_expr(e->as.binary_expr.left); eff_visit_expr(e->as.binary_expr.right); break;
        case EXPR_UNARY:  eff_visit_expr(e->as.unary_expr.right); break;
        case EXPR_MEMBER: eff_visit_expr(e->as.member_expr.target); break;
        case EXPR_INDEX:  eff_visit_expr(e->as.index_expr.target); eff_visit_expr(e->as.index_expr.index); break;
        case EXPR_RANGE:  eff_visit_expr(e->as.range_expr.start); eff_visit_expr(e->as.range_expr.end); break;
        case EXPR_MOVE:   eff_visit_expr(e->as.move_expr.expr); break;
        case EXPR_MUT:    eff_visit_expr(e->as.mut_expr.expr); break;
        case EXPR_CAST:   eff_visit_expr(e->as.cast_expr.expr); break;
        // try/else add no effect of their own (a recoverable error is a value,
        // not an effect — F3.4); just recurse so the operand/arm's effects count.
        case EXPR_TRY:    eff_visit_expr(e->as.try_expr.operand); break;
        case EXPR_ELSE:   eff_visit_expr(e->as.else_expr.operand); eff_visit_expr(e->as.else_expr.arm); break;
        case EXPR_MATCH:
            eff_visit_expr(e->as.match_expr.value);
            for (ExprMatchCase *c = e->as.match_expr.cases; c; c = c->next) {
                for (ExprList *p = c->patterns; p; p = p->next) eff_visit_expr(p->expr);
                eff_visit_expr(c->body);
            }
            break;
        case EXPR_ARRAY_LITERAL:
            for (ExprList *el = e->as.array_literal_expr.elements; el; el = el->next) eff_visit_expr(el->expr);
            break;
        default: break;
    }
}

static void eff_visit_stmt(Stmt *s) {
    if (!s) return;
    switch (s->kind) {
        case STMT_VAR: eff_visit_expr(s->as.var_stmt.expr); break;
        case STMT_ASSIGN:
            eff_visit_expr(s->as.assign_stmt.target);
            eff_visit_expr(s->as.assign_stmt.expr);
            break;
        case STMT_EXPR:   eff_visit_expr(s->as.expr_stmt.expr); break;
        case STMT_RETURN: eff_visit_expr(s->as.return_stmt.value); break;
        case STMT_IF:
            eff_visit_expr(s->as.if_stmt.cond);
            eff_visit_list(s->as.if_stmt.then_body);
            eff_visit_list(s->as.if_stmt.else_branch);
            break;
        case STMT_FOR:
            eff_visit_expr(s->as.for_stmt.iterable);
            eff_visit_list(s->as.for_stmt.body);
            break;
        case STMT_WHILE:
            if (!s->as.while_stmt.measure) g_eff_acc |= EFFECT_DIVERGE;  // unbounded while
            eff_visit_expr(s->as.while_stmt.cond);
            if (s->as.while_stmt.measure) eff_visit_expr(s->as.while_stmt.measure);
            eff_visit_list(s->as.while_stmt.body);
            break;
        case STMT_MATCH:
            eff_visit_expr(s->as.match_stmt.value);
            for (StmtMatchCase *c = s->as.match_stmt.cases; c; c = c->next) eff_visit_list(c->body);
            break;
        case STMT_UNSAFE: eff_visit_list(s->as.unsafe_stmt.body); break;
        case STMT_DEFER:  eff_visit_stmt(s->as.defer_stmt.stmt); break;
        default: break;
    }
}

// E2: the TRANSITIVE effect set of a function — its direct effects unioned with
// every callee's effects — memoized on the decl. An `extern func` is trusted pure
// ({}), an `extern proc` is opaque (IO), and a recursion cycle yields Diverge via
// the in-progress guard. EFFECT_UNMODELLED_WRITE is reserved for mutation of mutable GLOBAL
// state (a hidden side effect); mutation of a `var` parameter is NOT an effect —
// it is declared in the signature, exclusive, and referentially transparent
// (spec §12), so a `func` that only mutates a var param is pure & total.
static EffectSet effect_full(Decl *d) {
    if (!d) return 0;
    // ★ E.5 — an extern's row is BELIEVED (no body ⇒ nothing to infer) and its DEFAULT is ⊤,
    // "may do anything". This replaces I-016 "trusted pure", which trusted a claim nobody
    // made: `extern func printf(fmt *u8, ...) i32` declared printf pure and total, and the
    // corpus contained three of them. Silence is now the most pessimistic claim, so forgetting
    // a row costs precision instead of soundness, and the keyword grants nothing (E.4).
    if (d->kind == DECL_EXTERN_FUNCTION)
        return d->as.function_decl.effects_declared
             ? d->as.function_decl.effects_bound : EFFECT_TOP;
    if (d->kind != DECL_FUNCTION) return 0;
    if (d->as.function_decl.effects_done) return d->as.function_decl.effects;
    if (d->as.function_decl.effects_in_progress)
        // Recursion cycle → Diverge, UNLESS a `func` carries a `decreasing`
        // measure: its termination is verified per self-call (check_recursion_
        // measure), so the cycle contributes no Diverge and `func` stays total.
        return d->as.function_decl.decreasing_measure ? (EffectSet)0 : EFFECT_DIVERGE;
    d->as.function_decl.effects_in_progress = true;

    EffectSet saved = g_eff_acc; Decl *saved_self = g_eff_self;
    bool saved_od = g_eff_opaque_div;
    g_eff_acc = 0; g_eff_self = d; g_eff_opaque_div = false;
    eff_visit_list(d->as.function_decl.body);
    EffectSet result = g_eff_acc;
    d->as.function_decl.eff_opaque_diverge = g_eff_opaque_div;
    // ALLOC — the bit that was in the lattice from the start and that NOTHING EVER SET (D-14),
    // so a real allocator and a `printf` had the same row and `mem_alloc` was indistinguishable
    // from `mem_free`. A function allocates iff it PRODUCES owned storage it did not receive:
    // an owned pointer/slice return, with no owned pointer/slice PARAMETER to have received it
    // from. (The IR pass decides this by provenance; this is the declared-type approximation,
    // which is the conservative side — it may report ALLOC for a pass-through, and an effect
    // BOUND is an upper bound, so over-reporting only ever asks for a more honest annotation.)
    { Type *rt = d->as.function_decl.return_type;
      bool owns_ret = rt && rt->mode == MODE_OWNED
                   && (rt->kind == TYPE_POINTER || rt->kind == TYPE_SLICE || rt->kind == TYPE_ARRAY);
      if (owns_ret) {
          bool passthrough = false;
          for (DeclList *p = d->as.function_decl.params; p && !passthrough; p = p->next) {
              if (!p->decl || p->decl->kind != DECL_VARIABLE) continue;
              Type *pt = p->decl->as.variable_decl.type;
              if (pt && pt->mode == MODE_OWNED
                  && (pt->kind==TYPE_POINTER || pt->kind==TYPE_SLICE || pt->kind==TYPE_ARRAY))
                  passthrough = true;
          }
          if (!passthrough) result |= EFFECT_ALLOC;
      } }
    g_eff_acc = saved; g_eff_self = saved_self; g_eff_opaque_div = saved_od;

    d->as.function_decl.effects = result;
    d->as.function_decl.effects_done = true;
    d->as.function_decl.effects_in_progress = false;
    return result;
}

// ── Return-path completeness ─────────────────────────────────────────────────
// A non-void function must not fall off the end without returning a value (that
// is C undefined behavior). "Always exits" = every path leaves via `return` or a
// diverging call (`panic`). Structurally analogous to measure_scan_body's
// per-path analysis (if → both branches, match → all cases).
static bool sema_stmt_always_exits(Stmt *s);

static bool sema_stmts_always_exit(StmtList *list) {
    for (StmtList *l = list; l; l = l->next)
        if (sema_stmt_always_exits(l->stmt)) return true;
    return false;
}

static bool sema_call_diverges(Expr *e) {
    if (!e || e->kind != EXPR_CALL) return false;
    Expr *callee = e->as.call_expr.callee;
    return callee && callee->kind == EXPR_IDENTIFIER && callee->as.identifier_expr.id &&
           callee->as.identifier_expr.id->length == 5 &&
           memcmp(callee->as.identifier_expr.id->name, "panic", 5) == 0;
}

static bool sema_stmt_always_exits(Stmt *s) {
    if (!s) return false;
    switch (s->kind) {
        case STMT_RETURN: return true;
        case STMT_EXPR:   return sema_call_diverges(s->as.expr_stmt.expr);
        case STMT_IF:
            // Needs an else, and both branches must exit.
            return s->as.if_stmt.else_branch &&
                   sema_stmts_always_exit(s->as.if_stmt.then_body) &&
                   sema_stmts_always_exit(s->as.if_stmt.else_branch);
        case STMT_MATCH: {
            // All arms must exit (exhaustiveness is enforced separately, E014).
            if (!s->as.match_stmt.cases) return false;
            for (StmtMatchCase *c = s->as.match_stmt.cases; c; c = c->next)
                if (!sema_stmts_always_exit(c->body)) return false;
            return true;
        }
        case STMT_UNSAFE: return sema_stmts_always_exit(s->as.unsafe_stmt.body);
        default: return false;   // loops / plain statements: no guarantee
    }
}

// Resolve a TYPE_SIMPLE name to its struct/enum Decl (or NULL).
static Decl *sema_decl_for_type_name(Type *t) {
    if (!t || t->kind != TYPE_SIMPLE || !t->base_type) return NULL;
    if ((size_t)t->base_type->length >= 256) return NULL;
    char buf[256];
    memcpy(buf, t->base_type->name, t->base_type->length);
    buf[t->base_type->length] = '\0';
    Symbol *sym = sema_lookup(buf);
    if (sym && sym->decl && (sym->decl->kind == DECL_STRUCT || sym->decl->kind == DECL_ENUM))
        return sym->decl;
    return NULL;
}

// Does aggregate `d` transitively contain `target` BY VALUE — through nominal or
// fixed-array fields, NOT pointers/slices (which break the size cycle)? A
// by-value cycle is infinite size and crashes the layout / is_linear walks.
static bool sema_aggregate_reaches_by_value(Decl *d, Decl *target, Decl **seen, int nseen) {
    if (!d || nseen >= 128) return false;
    for (int i = 0; i < nseen; i++) if (seen[i] == d) return false;
    seen[nseen] = d;
    #define _FIELD_STEP(FT) do { \
        Type *ft = (FT); \
        while (ft && ft->kind == TYPE_ARRAY && ft->array_len > 0) ft = ft->element_type; \
        Decl *fd = sema_decl_for_type_name(ft); \
        if (fd) { if (fd == target) return true; \
                  if (sema_aggregate_reaches_by_value(fd, target, seen, nseen + 1)) return true; } \
    } while (0)
    if (d->kind == DECL_STRUCT) {
        for (DeclList *f = d->as.struct_decl.fields; f; f = f->next)
            if (f->decl && f->decl->kind == DECL_VARIABLE) _FIELD_STEP(f->decl->as.variable_decl.type);
    } else if (d->kind == DECL_ENUM) {
        for (Variant *v = d->as.enum_decl.variants; v; v = v->next)
            for (DeclList *f = v->fields; f; f = f->next)
                if (f->decl && f->decl->kind == DECL_VARIABLE) _FIELD_STEP(f->decl->as.variable_decl.type);
    }
    #undef _FIELD_STEP
    return false;
}

// Reject a struct/enum that contains itself by value (infinite size) — must be
// indirected through a pointer. Prevents an infinite-recursion crash in the
// layout and is-linear walks.
static void sema_check_no_value_cycle(Decl *d) {
    if (!d || (d->kind != DECL_STRUCT && d->kind != DECL_ENUM)) return;
    Decl *seen[128];
    if (sema_aggregate_reaches_by_value(d, d, seen, 0)) {
        Id *nm = (d->kind == DECL_STRUCT) ? d->as.struct_decl.name : d->as.enum_decl.type_name;
        int nl = nm ? (int)nm->length : 0;
        fprintf(stderr, "[E104] Error Ln %li, Col %li: type '%.*s' contains itself by value "
            "(infinite size) — a recursive field must go through a pointer (e.g. '*%.*s').\n",
            (long)d->line, (long)d->col, nl, nm ? nm->name : "", nl, nm ? nm->name : "");
        diagnostic_show_line(d->line, d->col);
        exit(1);
    }
}

// ★ THE LEGACY MUTUAL-RECURSION CHECK IS DELETED, and it was the LAST legacy analysis check with
// no successor in the sovereign engine. The seam strips the front end's DIVERGE bit on the
// assumption that the engine speaks, and for `f -> g -> f` it did not — measured by disabling this
// function: `func ping(n) { return pong(n) }  func pong(n) { return ping(n) }` was ACCEPTED, and it
// never terminates. The engine now raises the obligation itself (`ir_mutual_cycle_site` in
// analysis/report.h), at the call that closes the cycle, so this can go.
//
// Its judgement was also coarser in a way worth recording: it keyed on DECL_FUNCTION and reported at
// the function, while the engine walks the IR call graph and reports at the CALL. The generic-template
// skip it needed is unnecessary there, because only instantiated functions reach the IR at all.

/* ─────────────────────────────────────────────────────────────────────────────────────────
   INDEX COUNTERS INFER `usize`

   `var i = 0` takes its type from the literal, so it is an i32. When that variable indexes an
   array, the loop guard compares it against a LENGTH, and a length is a usize. Nothing bounds
   a usize below INT32_MAX, so `i += 1` genuinely can leave i32 and the overflow check refuses
   it — CORRECTLY. The user meets [E086] on the increment of a loop counter, which is the most
   demoralising possible place to meet it, and the fix is a word they had no reason to expect.

   The A1 precision survey measured this at 17 of 141 unproven obligations, 12%, the cheapest
   item on the board. It is not a gap in the prover: the fact an i32 counter needs is FALSE.
   It is the language choosing a type that makes a true statement unprovable.

   So: an untyped binding initialised from a non-negative integer literal and used at least
   once as an ARRAY INDEX is a usize. Everything the rule needs is already visible.

   A COUNT is one too (D2, 2026-11-25): such a binding compared with a LENGTH (`n < s.len`) or
   returned from a function declared `usize` takes the type its uses agree on, as an integer
   literal's variable does in Rust or Swift. `var lines = 0` counted per byte of a `u8[]` stayed an
   i32, whose increment can genuinely wrap (E086): the natural program was the wrong one. Such a
   binding, reached by neither index use, is vetoed by a SUBTRACTION from it (`n - 1` goes below
   zero in a usize where an i32 held -1); a return from a function of another type, an argument,
   a binding to another variable veto as before.

   Deliberately narrow — it does not fire on a declared type, on a non-literal initialiser, on
   a negative literal, or on a binding never used as an index.
   ───────────────────────────────────────────────────────────────────────────────────────── */
typedef struct { bool used_as_index; bool escapes; bool to_len, minus, ret_usize; } IdxcUse;
static void idxc_scan_expr(Expr *e, Id *nm, IdxcUse *u);
static void idxc_scan_stmt(Stmt *s, Id *nm, IdxcUse *u);

static bool idxc_is_name(Expr *e, Id *nm) {
    return e && e->kind == EXPR_IDENTIFIER && e->as.identifier_expr.id && nm &&
           e->as.identifier_expr.id->length == nm->length &&
           memcmp(e->as.identifier_expr.id->name, nm->name, (size_t)nm->length) == 0;
}
// `x.len`: a length, a usize (D2's comparison trigger)
static bool idxc_is_len(Expr *e) {
    return e && e->kind == EXPR_MEMBER && e->as.member_expr.member && e->as.member_expr.member->length == 3 &&
           memcmp(e->as.member_expr.member->name, "len", 3) == 0;
}
static void idxc_scan_list(StmtList *l, Id *nm, IdxcUse *u) {
    for (StmtList *sl = l; sl; sl = sl->next) idxc_scan_stmt(sl->stmt, nm, u);
}
// The value ESCAPES if it is handed somewhere that fixes its type: returned, passed to a
// call, or bound to another variable. `var i = 0` indexing an array AND returned from a
// function declared `i32` cannot become a usize — the return would then be a narrowing. That
// is a real corpus program (in_condition_pass.ln) and it is why this rule needs a veto rather
// than just a trigger.
static void idxc_scan_expr(Expr *e, Id *nm, IdxcUse *u) {
    if (!e) return;
    switch (e->kind) {
    case EXPR_INDEX:
        if (idxc_is_name(e->as.index_expr.index, nm)) { u->used_as_index = true; }
        else idxc_scan_expr(e->as.index_expr.index, nm, u);
        idxc_scan_expr(e->as.index_expr.target, nm, u);
        return;
        idxc_scan_expr(e->as.index_expr.target, nm, u);
        idxc_scan_expr(e->as.index_expr.index, nm, u);
        break;
    case EXPR_CALL:
        idxc_scan_expr(e->as.call_expr.callee, nm, u);
        for (ExprList *a = e->as.call_expr.args; a; a = a->next) {
            if (idxc_is_name(a->expr, nm)) u->escapes = true;   // the callee fixes the type
            else idxc_scan_expr(a->expr, nm, u);
        }
        break;
    case EXPR_BINARY: {
        TokenKind op = e->as.binary_expr.op;
        Expr *l = e->as.binary_expr.left, *r = e->as.binary_expr.right;
        bool cmp = op == TOKEN_ANGLE_BRACKET_LEFT || op == TOKEN_ANGLE_BRACKET_LEFT_EQUAL || op == TOKEN_ANGLE_BRACKET_RIGHT ||
                   op == TOKEN_ANGLE_BRACKET_RIGHT_EQUAL || op == TOKEN_EQUAL_EQUAL || op == TOKEN_BANG_EQUAL;
        if (cmp && ((idxc_is_name(l, nm) && idxc_is_len(r)) || (idxc_is_name(r, nm) && idxc_is_len(l)))) u->to_len = true;
        if (op == TOKEN_MINUS && idxc_is_name(l, nm)) u->minus = true;     // `n - 1`, `n -= 1`
        idxc_scan_expr(l, nm, u);
        idxc_scan_expr(r, nm, u);
        break;
    }
    case EXPR_UNARY:  if (idxc_is_name(e->as.unary_expr.right, nm)) u->minus = true;   // `-n`, `!n`, `~n`: not a count
                      idxc_scan_expr(e->as.unary_expr.right, nm, u); break;
    case EXPR_MEMBER: idxc_scan_expr(e->as.member_expr.target, nm, u); break;
    case EXPR_CAST:   idxc_scan_expr(e->as.cast_expr.expr, nm, u); break;
    case EXPR_MOVE:   idxc_scan_expr(e->as.move_expr.expr, nm, u); break;
    case EXPR_MUT:    idxc_scan_expr(e->as.mut_expr.expr, nm, u); break;
    case EXPR_TRY:    idxc_scan_expr(e->as.try_expr.operand, nm, u); break;
    case EXPR_ELSE:   idxc_scan_expr(e->as.else_expr.operand, nm, u);
                      idxc_scan_expr(e->as.else_expr.arm, nm, u); break;
    default: break;
    }
}
static void idxc_scan_stmt(Stmt *s, Id *nm, IdxcUse *u) {
    if (!s) return;
    switch (s->kind) {
    case STMT_VAR:
        if (idxc_is_name(s->as.var_stmt.expr, nm)) u->escapes = true;  // `var j = i`
        else idxc_scan_expr(s->as.var_stmt.expr, nm, u);
        break;
    case STMT_ASSIGN:
        // `i = <expr>` is the counter updating ITSELF and fixes nothing; assigning `i` to
        // something else does.
        if (!idxc_is_name(s->as.assign_stmt.target, nm) &&
            idxc_is_name(s->as.assign_stmt.expr, nm)) u->escapes = true;
        idxc_scan_expr(s->as.assign_stmt.target, nm, u);
        if (!idxc_is_name(s->as.assign_stmt.expr, nm)) idxc_scan_expr(s->as.assign_stmt.expr, nm, u);
        break;
    case STMT_EXPR:   idxc_scan_expr(s->as.expr_stmt.expr, nm, u); break;
    case STMT_RETURN:
        // the return type wins: a usize one says what the binding is (D2), any other vetoes
        if (idxc_is_name(s->as.return_stmt.value, nm)) { if (u->ret_usize) u->to_len = true; else u->escapes = true; }
        else idxc_scan_expr(s->as.return_stmt.value, nm, u);
        break;
    case STMT_IF:     idxc_scan_expr(s->as.if_stmt.cond, nm, u);
                      idxc_scan_list(s->as.if_stmt.then_body, nm, u);
                      idxc_scan_list(s->as.if_stmt.else_branch, nm, u); break;
    case STMT_FOR:    idxc_scan_expr(s->as.for_stmt.iterable, nm, u);
                      idxc_scan_list(s->as.for_stmt.body, nm, u); break;
    case STMT_WHILE:  idxc_scan_expr(s->as.while_stmt.cond, nm, u);
                      idxc_scan_list(s->as.while_stmt.body, nm, u); break;
    case STMT_UNSAFE: idxc_scan_list(s->as.unsafe_stmt.body, nm, u); break;
    case STMT_DEFER:  idxc_scan_stmt(s->as.defer_stmt.stmt, nm, u); break;
    default: break;
    }
}
static void idxc_apply(StmtList *body, StmtList *scope, bool ret_usize) {
    for (StmtList *sl = scope; sl; sl = sl->next) {
        Stmt *s = sl->stmt;
        if (!s) continue;
        if (s->kind == STMT_VAR && !s->as.var_stmt.type && s->as.var_stmt.name &&
            s->as.var_stmt.expr && s->as.var_stmt.expr->kind == EXPR_LITERAL &&
            s->as.var_stmt.expr->as.literal_expr.value >= 0) {
            IdxcUse u = {false, false, false, false, ret_usize};
            idxc_scan_list(body, s->as.var_stmt.name, &u);
            if (!u.escapes && (u.used_as_index || (u.to_len && !u.minus)))
                s->as.var_stmt.type = type_simple(sema_arena, id(sema_arena, 5, "usize"));
        }
        switch (s->kind) {
        case STMT_IF:     idxc_apply(body, s->as.if_stmt.then_body, ret_usize);
                          idxc_apply(body, s->as.if_stmt.else_branch, ret_usize); break;
        case STMT_FOR:    idxc_apply(body, s->as.for_stmt.body, ret_usize); break;
        case STMT_WHILE:  idxc_apply(body, s->as.while_stmt.body, ret_usize); break;
        case STMT_UNSAFE: idxc_apply(body, s->as.unsafe_stmt.body, ret_usize); break;
        default: break;
        }
    }
}
// Bind the names in a would-be constant to the module's globals, so the DECIDE-O evaluator
// (sa_is_const / sa_eval) can read them before the bodies are resolved: a field's length is
// judged right after every global is registered, whatever the order of the declarations.
static void sema_bind_const_names(Expr *e, int depth) {
    if (!e || depth > 16) return;
    switch (e->kind) {
        case EXPR_IDENTIFIER: {
            Id *n = e->as.identifier_expr.id;
            if (!e->decl && n && n->length < 200) {
                char nb[208]; snprintf(nb, sizeof nb, "%.*s", (int)n->length, n->name);
                Symbol *sym = sema_lookup(nb);
                if (sym && sym->decl && sym->decl->kind == DECL_VARIABLE) e->decl = sym->decl;
            }
            if (e->decl && e->decl->kind == DECL_VARIABLE && !e->decl->as.variable_decl.is_mutable)
                sema_bind_const_names(e->decl->as.variable_decl.init, depth + 1);
            return;
        }
        case EXPR_UNARY:  sema_bind_const_names(e->as.unary_expr.right, depth); return;
        case EXPR_BINARY: sema_bind_const_names(e->as.binary_expr.left, depth);
                          sema_bind_const_names(e->as.binary_expr.right, depth); return;
        case EXPR_CAST:   sema_bind_const_names(e->as.cast_expr.expr, depth); return;
        default: return;
    }
}

// ★ A FIELD'S LENGTH NAMED BY A CONSTANT. `src u8[<= 4096]` was the only spelling of a slice
// field's length bound (DECIDE-P), so the u32 position invariant needed `u8[<= 4294967295]` in
// the source, and `MAXU32 u32 = 4294967295` then `u8[<= MAXU32]`, or `u8[<= (1 << 32) - 1]`,
// was E132 "other than a literal". So was `data u8[BUF]`, a fixed field sized by a constant.
// A module-scope CONSTANT is now folded where a literal stood, by the evaluator module asserts
// already use (DECIDE-O): the bound reaches lowering as the literal it evaluates to, so its
// enforcement (asserted at construction and at every field store, assumed at every read) is the
// literal's, unchanged; a fixed length becomes the array's own length, as `u8[64]` would be.
// Anything else is still refused, because a length that is not a constant would be ignored.
static void sema_fold_field_lengths(DeclList *decls) {
    for (DeclList *dl = decls; dl; dl = dl->next) {
        Decl *d = dl->decl;
        if (!d || d->kind != DECL_STRUCT) continue;
        Id *sid = d->as.struct_decl.name;
        for (DeclList *f = d->as.struct_decl.fields; f; f = f->next) {
            if (!f->decl || f->decl->kind != DECL_VARIABLE) continue;
            Type *ft = f->decl->as.variable_decl.type;
            if (!ft || ft->kind != TYPE_ARRAY || ft->array_len >= 0 || !ft->size_expr ||
                ft->size_expr->kind == EXPR_LITERAL) continue;
            Expr *se = ft->size_expr;
            // A const-generic length, `type Buf(N usize) { data u8[N] }`: N is the struct's own
            // parameter, and each instance's field is a fixed array of that size.
            bool own_param = false;
            if (se->kind == EXPR_IDENTIFIER && se->as.identifier_expr.id)
                for (DeclList *tp = d->as.struct_decl.type_params; tp; tp = tp->next) {
                    Id *pn = (tp->decl && tp->decl->kind == DECL_VARIABLE) ? tp->decl->as.variable_decl.name : NULL;
                    Id *sn2 = se->as.identifier_expr.id;
                    if (pn && pn->length == sn2->length && strncmp(pn->name, sn2->name, pn->length) == 0) { own_param = true; break; }
                }
            if (own_param) continue;
            sema_bind_const_names(se, 0);
            bool layout = false; __int128 v = 0;
            bool is_bound = ft->size_relop != TOKEN_EQUAL_EQUAL;
            bool is_c = sa_is_const(se, &layout) && !layout && sa_eval(se, &v);
            bool ok = is_c && v >= (is_bound ? 0 : 1) && v <= (__int128)INT64_MAX;
            Id *fnm = f->decl->as.variable_decl.name;
            // A constant LENGTH of zero or less (I.84): E132 said it was not a constant.
            if (is_c && !is_bound && v <= 0) {
                fprintf(stderr, "[E100] Error Ln %li, Col %li: an array's length is a constant greater than zero, and this one is %lld. For no elements, use an empty slice.\n", (long)f->decl->line, (long)f->decl->col, (long long)v);
                diagnostic_show_line(f->decl->line, f->decl->col);
                exit(1);
            }
            if (!ok) {
                fprintf(stderr,
                    "[E132] Error Ln %li, Col %li: field '%.*s' of struct '%.*s' %s its length by "
                    "something other than a constant, so it would be silently ignored. A field's length "
                    "is a literal or a module constant: `%.*s u8[<= 4096]`, `%.*s u8[<= MAX_LEN]`.\n",
                    (long)f->decl->line, (long)f->decl->col,
                    (int)(fnm ? fnm->length : 0), fnm ? fnm->name : "",
                    (int)(sid ? sid->length : 0), sid ? sid->name : "",
                    is_bound ? "bounds" : "sizes",
                    (int)(fnm ? fnm->length : 0), fnm ? fnm->name : "",
                    (int)(fnm ? fnm->length : 0), fnm ? fnm->name : "");
                diagnostic_show_line(f->decl->line, f->decl->col);
                exit(1);
            }
            if (is_bound) {
                Expr *lit = expr_literal(sema_arena, (long long)v);
                lit->line = se->line; lit->col = se->col;
                ft->size_expr = lit;
            } else {
                ft->array_len = (isize)v;              // `data u8[BUF]` is `data u8[64]`
                ft->size_expr = NULL;
            }
        }
    }
}


// ★ A REFINEMENT BOUND THAT IS A NAME (F7): one rule for an alias, a parameter, a field and a
// return. A bound is a number; a SIBLING, the relational form (another parameter of the function,
// `x i32 >= n`; a parameter, in a return refinement; another field of the struct,
// `pos usize <= src.len`); or an integer module CONSTANT, folded here to the literal it names, so
// each consumer reads the literal bound it already enforces. Lowering keeps only a literal bound,
// and a name reached it as nothing: `type T = i32 >= K` accepted -5 (exit 251, --interpret too), a
// return `i32 >= K` refused even `return 7` (E086), a field `x i32 >= K` was E132 "names another
// field", and an undeclared or non-integer name was refused late (the code generator, or E137 at
// a call) or not at all. Runs once every module constant has its type (pass 0 below), before any
// function or construction reads a bound.

// The first name in `e` that is not an integer module constant; *undecl when it names nothing.
static Expr *sema_bound_bad_name(Expr *e, bool *undecl, int depth) {
    if (!e || depth > 16) return NULL;
    switch (e->kind) {
        case EXPR_IDENTIFIER: {
            Id *n = e->as.identifier_expr.id;
            if (!n || n->length >= 200) return e;
            char nb[208]; snprintf(nb, sizeof nb, "%.*s", (int)n->length, n->name);
            Symbol *sym = sema_lookup(nb);
            if (!sym || !sym->decl) { *undecl = true; return e; }
            Decl *d = sym->decl;
            if (d->kind != DECL_VARIABLE || d->as.variable_decl.is_mutable || !sym->is_global) return e;
            Type *t = d->as.variable_decl.type;
            while (t && t->kind == TYPE_COMPTIME) t = t->element_type;
            Type *ta = (t && t->kind == TYPE_SIMPLE) ? resolve_type_alias(t) : NULL;
            return is_integer_type(ta ? ta : t) ? NULL : e;
        }
        case EXPR_UNARY:  return sema_bound_bad_name(e->as.unary_expr.right, undecl, depth + 1);
        case EXPR_BINARY: {
            Expr *l = sema_bound_bad_name(e->as.binary_expr.left, undecl, depth + 1);
            return l ? l : sema_bound_bad_name(e->as.binary_expr.right, undecl, depth + 1);
        }
        case EXPR_CAST:   return sema_bound_bad_name(e->as.cast_expr.expr, undecl, depth + 1);
        case EXPR_LITERAL: case EXPR_CHAR: return NULL;
        default: return e;                          // `T.len` of a table, a call: not a constant
    }
}

// pos: 0 an alias, 1 a parameter, 2 a return, 3 a field. sib/sib2: the names a relational bound
// may use. sd/fd: the struct and field, for a field.
static void sema_fold_bound(Expr *clause, int pos, DeclList *sib, DeclList *sib2, Decl *sd, Decl *fd) {
    if (!clause || clause->kind != EXPR_BINARY) return;
    Expr *rhs = clause->as.binary_expr.right;
    if (!rhs || rhs->kind == EXPR_LITERAL) return;
    static const char *const what_is[4] = {
        "a number or an integer module constant",
        "a number, an integer module constant, or another parameter of the function (`x i32 >= n`)",
        "a number, an integer module constant, or a parameter of the function (`usize <= n`)",
        "a number, an integer module constant, or another field of the struct (`pos usize <= len`)" };
    Id *sid = sd ? sd->as.struct_decl.name : NULL;
    Id *fnm = fd ? fd->as.variable_decl.name : NULL;
    if (sema_expr_names_param(rhs, sib, 0) || sema_expr_names_param(rhs, sib2, 0)) {
        if (pos != 3 || sema_field_relation_ok(sd, fd, clause)) return;     // relational: kept
        // ★ A FIELD INVARIANT THE COMPILER IGNORES IS AN UNPAID ASSUME. A relation to another field
        // is enforced in the two shapes a struct needs, `field CMP other` (two integer fields:
        // `len usize <= cap`) and `field CMP other.len` (a POSITION: `pos usize <= src.len`), CMP
        // one of < <= > >=: asserted at construction and at every write to either field, assumed
        // at reads, and a `var` reference to either field is refused (ir_field_relations in
        // lower.h). Any other shape names something nothing checks, and is refused.
        long l = (long)(clause->line ? clause->line : fd->line), c = (long)(clause->line ? clause->col : fd->col);
        fprintf(stderr,
            "[E132] Error Ln %li, Col %li: field '%.*s' of struct '%.*s' has a refinement "
            "that names another field.\n"
            "       Relational field invariants are not implemented, and this one would be\n"
            "       silently ignored: it is neither checked when the struct is built nor\n"
            "       usable as a fact afterwards. Refusing it rather than pretending.\n"
            "       A refinement against a LITERAL (`%.*s usize <= 4096`) is supported.\n",
            l, c, (int)(fnm ? fnm->length : 0), fnm ? fnm->name : "",
            (int)(sid ? sid->length : 0), sid ? sid->name : "",
            (int)(fnm ? fnm->length : 0), fnm ? fnm->name : "");
        diagnostic_show_line(l, c);
        exit(1);
    }
    bool undecl = false;
    Expr *bad = sema_bound_bad_name(rhs, &undecl, 0);
    long l = (long)(bad && bad->line ? bad->line : clause->line);
    long c = (long)(bad && bad->line ? bad->col : clause->col);
    if (bad && undecl) {
        Id *n = bad->as.identifier_expr.id;
        fprintf(stderr, "[E106] Error Ln %li, Col %li: use of undeclared identifier '%.*s' in a refinement "
                "bound: a bound is %s.\n", l, c, (int)n->length, n->name, what_is[pos]);
        diagnostic_show_line(l, c);
        exit(1);
    }
    bool lay = false; __int128 v = 0;
    if (!bad) {
        sema_bind_const_names(rhs, 0);
        if (!(sa_is_const(rhs, &lay) && !lay && sa_eval(rhs, &v) && v >= INT64_MIN && v <= INT64_MAX))
            bad = rhs;
    }
    if (bad) {
        char what[384] = "not a constant";   // a 207-byte name and a 127-byte type fit
        if (bad->kind == EXPR_IDENTIFIER) {
            Id *n = bad->as.identifier_expr.id;
            char nb[208]; snprintf(nb, sizeof nb, "%.*s", (int)n->length, n->name);
            Symbol *sym = sema_lookup(nb);
            Decl *d = sym ? sym->decl : NULL;
            if (d && (d->kind == DECL_FUNCTION || d->kind == DECL_EXTERN_FUNCTION))
                snprintf(what, sizeof what, "'%s' is a function", nb);
            else if (d && d->kind == DECL_VARIABLE && d->as.variable_decl.type) {
                char tb[128]; type_describe(d->as.variable_decl.type, tb, sizeof tb);
                snprintf(what, sizeof what, "'%s' has type '%s'", nb, tb);
            } else snprintf(what, sizeof what, "'%s' is not a value", nb);
        }
        if (pos == 3)
            fprintf(stderr, "[E132] Error Ln %li, Col %li: field '%.*s' of struct '%.*s' is bounded by "
                    "something other than an integer constant (%s), so the bound would be silently "
                    "ignored: a bound is %s.\n",
                    l, c, (int)(fnm ? fnm->length : 0), fnm ? fnm->name : "",
                    (int)(sid ? sid->length : 0), sid ? sid->name : "", what, what_is[pos]);
        else
            fprintf(stderr, "[E100] Error Ln %li, Col %li: a refinement bound is %s; this one is not "
                    "(%s).\n", l, c, what_is[pos], what);
        diagnostic_show_line(l, c);
        exit(1);
    }
    Expr *lit = expr_literal(sema_arena, (long long)v);
    lit->line = rhs->line; lit->col = rhs->col;
    clause->as.binary_expr.right = lit;
}

static void sema_fold_refinement_bounds(DeclList *decls) {
    for (DeclList *dl = decls; dl; dl = dl->next) {
        Decl *d = dl->decl;
        if (!d) continue;
        if (d->kind == DECL_TYPE_ALIAS) {
            for (ExprList *c = d->as.type_alias_decl.constraints; c; c = c->next)
                sema_fold_bound(c->expr, 0, NULL, NULL, NULL, NULL);
        } else if (d->kind == DECL_FUNCTION || d->kind == DECL_EXTERN_FUNCTION) {
            DeclList *ps = d->as.function_decl.params;
            for (DeclList *p = ps; p; p = p->next)
                if (p->decl && p->decl->kind == DECL_VARIABLE)
                    for (ExprList *c = p->decl->as.variable_decl.constraints; c; c = c->next)
                        sema_fold_bound(c->expr, 1, ps, NULL, NULL, NULL);
            for (ExprList *c = d->as.function_decl.return_constraints; c; c = c->next)
                sema_fold_bound(c->expr, 2, ps, NULL, NULL, NULL);
        } else if (d->kind == DECL_STRUCT) {
            for (DeclList *f = d->as.struct_decl.fields; f; f = f->next)
                if (f->decl && f->decl->kind == DECL_VARIABLE)
                    for (ExprList *c = f->decl->as.variable_decl.constraints; c; c = c->next)
                        sema_fold_bound(c->expr, 3, d->as.struct_decl.fields, d->as.struct_decl.type_params, d, f->decl);
        }
    }
}

static void sema_resolve_module(DeclList *decls, const char *module_path,
                                Arena *arena) {
    sema_arena = arena;
    sema_decls = decls;
    sema_ranges = range_table_new(arena);

    // Set source text for diagnostics
    ModuleNode *mod = find_module(module_path);
    if (mod) {
        sema_source_text = mod->source_text;
        sema_source_file = mod->source_file;
    }

    // 1) Clear old globals + insert top-level decls
    sema_clear_globals();
    sema_build_scope(decls, module_path);
    // I.127: every written type names a type. Before the signatures are lowered, so a union is
    // judged as written (`Nope | none` at the function), not as the enum it becomes.
    sema_check_declared_types(decls);
    mono_check_param_limits(decls);      // the instantiation paths keep 8 type and 64 value parameters
    sema_fold_field_lengths(decls);

    // Q-008: enforce `mov` on every linear field of every struct/enum.
    {
        bool any_error = false;
        for (DeclList *dl = decls; dl; dl = dl->next) {
            if (!dl->decl) continue;
            if (dl->decl->kind == DECL_STRUCT || dl->decl->kind == DECL_ENUM) {
                sema_check_no_value_cycle(dl->decl);  // reject infinite-size before any recursive walk
                if (sema_check_struct_field_mov(dl->decl)) any_error = true;
            }
        }
        if (any_error) exit(1);
    }

    // How a sum is REPRESENTED (W120, --dump-niche, and E064's zero-cost promise) is not
    // decided here. It was, by sema/niche.h over the AST, and the front end then believed in a
    // multi-payload niche the backend never built: it stayed silent over `Result(*T, Err)`'s
    // tag. Layout is ONE decision, ir/layout.h, reported before the C is written
    // (ir_emit_layout_report).

    // Pre-pass: resolve EVERY function signature (lowering `T | markers` return
    // and param types to their niche'd enum) before any body is inferred — so a
    // call to a union-returning function reads the lowered enum, not a raw
    // TYPE_UNION. mono_resolve_signature is idempotent, so the loop below re-runs
    // it harmlessly.
    for (DeclList *dl = decls; dl; dl = dl->next) {
        Decl *d = dl->decl;
        if (!d || decl_is_generic_template(d)) continue;
        if (d->kind == DECL_FUNCTION) {
            mono_resolve_signature(d);
            // ★ A WRITTEN `void` IS NO RETURN TYPE (I.151). It was a return type like any other, so
            // `func f(x i32) void { var y = x }` was E018 "can reach the end without returning a
            // value", while the same function with nothing written compiled.
            { Type *rt = d->as.function_decl.return_type;
              if (rt && rt->kind == TYPE_SIMPLE && rt->base_type && rt->base_type->length == 4 &&
                  memcmp(rt->base_type->name, "void", 4) == 0) d->as.function_decl.return_type = NULL; }
            // ★ THE ENTRY POINT TAKES NOTHING, OR C's TWO (I.153). Its parameters were never
            // looked at: `func main(argc i32, argv **u8) i32` was accepted and emitted
            // `int main(void) { return v0; }`, which gcc refuses, and `func main(x f64) i32` was
            // accepted the same way. A Lain program could not read its command line.
            Id *nm = d->as.function_decl.name;
            if (nm && nm->length == 4 && memcmp(nm->name, "main", 4) == 0) {
                int np = 0; bool ok = true;
                for (DeclList *pa = d->as.function_decl.params; pa; pa = pa->next, np++) {
                    Type *pt = (pa->decl && pa->decl->kind == DECL_VARIABLE) ? resolve_type_alias(pa->decl->as.variable_decl.type) : NULL;
                    int bits = 0; bool sgn = false;
                    if (np == 0) ok = ok && pt && ((parse_iN_uN(pt, &bits, &sgn) && bits == 32 && sgn) ||
                                                   (pt->kind == TYPE_SIMPLE && pt->base_type && pt->base_type->length == 3 &&
                                                    memcmp(pt->base_type->name, "int", 3) == 0));
                    else if (np == 1) {
                        Type *q = pt && pt->kind == TYPE_POINTER ? pt->element_type : NULL;
                        Type *c = q && q->kind == TYPE_POINTER ? q->element_type : NULL;
                        ok = ok && c && parse_iN_uN(c, &bits, &sgn) && bits == 8 && !sgn;
                    }
                    // by value: a `var` or `mov` parameter is a reference or a linear value, and C
                    // passes main neither
                    if (pa->decl && pa->decl->kind == DECL_VARIABLE &&
                        (pa->decl->as.variable_decl.is_mutable ||
                         (pa->decl->as.variable_decl.type && pa->decl->as.variable_decl.type->mode != MODE_SHARED))) ok = false;
                }
                if (np != 0 && (np != 2 || !ok)) {
                    fprintf(stderr, "[E100] Error Ln %li, Col %li: `main` takes no parameters, or exactly C's two: "
                            "`func main(argc i32, argv **u8) i32`.\n", (long)d->line, (long)d->col);
                    diagnostic_show_line(d->line, d->col);
                    exit(1);
                }
            }
        } else if (d->kind == DECL_STRUCT) {   // lower `T | markers` / Vec(i32) field types
            for (DeclList *f = d->as.struct_decl.fields; f; f = f->next)
                if (f->decl && f->decl->kind == DECL_VARIABLE)
                    f->decl->as.variable_decl.type = mono_resolve_type_apps_at(f->decl->as.variable_decl.type, f->decl->line, f->decl->col);
        } else if (d->kind == DECL_ENUM) {
            for (Variant *v = d->as.enum_decl.variants; v; v = v->next)
                for (DeclList *f = v->fields; f; f = f->next)
                    if (f->decl && f->decl->kind == DECL_VARIABLE)
                        f->decl->as.variable_decl.type = mono_resolve_type_apps_at(f->decl->as.variable_decl.type, f->decl->line, f->decl->col);
        }
    }

    // 2) For each function: resolve → infer → linearity → clear locals
    //
    // ★ MODULE CONSTANTS FIRST, then everything else (I.137). This walked the declarations in
    // order, so a constant declared BELOW the function using it had no type yet when that
    // function was checked: harmless for an integer (lowering reads the declaration's type
    // later), wrong for a FUNCTION value, whose call takes its result type from the callee's
    // type at sema time. `func spin(x u8) u8 { return OPS[0](x) }` above `OPS = [spin, spin]`
    // was lowered with no result. Pass 0 types every constant; pass 1 does the rest in order, and
    // a constant APPENDED to the list after pass 0 (none is today) is still processed there.
    DeclList *sema_consts_end = NULL;
    for (int sema_pass = 0; sema_pass < 2; sema_pass++) {
    if (sema_pass == 1) sema_fold_refinement_bounds(decls);   // every constant is typed now (F7)
    bool sema_past_consts = false;
    for (DeclList *dl = decls; dl; dl = dl->next) {
        Decl *d = dl->decl;
        bool sema_late = sema_past_consts;
        if (sema_pass == 0) sema_consts_end = dl;
        else if (dl == sema_consts_end) sema_past_consts = true;
        if (!d) continue;
        if (sema_pass == 0 && d->kind != DECL_VARIABLE) continue;
        if (sema_pass == 1 && d->kind == DECL_VARIABLE && !sema_late) continue;
        // Top-level constant: resolve + type its initializer (all globals were
        // registered in the first pass, so cross-references between constants and
        // arrays like CTYPE resolve here).
        if (d->kind == DECL_VARIABLE) {
            if (d->as.variable_decl.init) {
                sema_clear_locals();
                sema_resolve_expr(d->as.variable_decl.init);
                // I.8: a constant comprehension is the explicit list it denotes.
                if (!d->as.variable_decl.is_mutable) {
                    Expr *lst = sema_expand_const_comprehension(d->as.variable_decl.init,
                                                                d->as.variable_decl.type);
                    if (lst) { d->as.variable_decl.init = lst; sema_resolve_expr(lst); }
                }
                sema_infer_expr(d->as.variable_decl.init);
                // A top-level constant written without an annotation (`MAX = 100`) had NO TYPE
                // at all: the declaration keeps whatever the parser gave it, which is NULL, and
                // the initialiser's inferred type was never written back. The emitter then asked
                // `c_name_for_type(NULL)` and got its placeholder, producing
                //
                //     static const /*<unknown-type>*/ MAX = 100;
                //
                // which is not valid C99 — implicit int was REMOVED in C99. gcc accepts it with
                // -Wimplicit-int for compatibility, and the broken-C gate compiles with `-w`, so
                // it shipped. Found 2026-09-15 while clearing D-38 tier 2.
                //
                // The initialiser has just been inferred, so its type is the declaration's.
                bool declared = d->as.variable_decl.type != NULL;
                if (!d->as.variable_decl.type && d->as.variable_decl.init->type) {
                    Type *it = d->as.variable_decl.init->type;
                    // The constant's TYPE is the initialiser's without the literal's exact-value
                    // refinement (`i32{=100}`): its value is known by other means, and a use typed
                    // with the singleton made `MAX - MIN` a constant sum typed by its value (I.138).
                    if (it->refine.known && it->kind == TYPE_SIMPLE) {
                        Type *pt = arena_push_aligned(sema_arena, Type);
                        *pt = *it; pt->refine.known = false;
                        it = pt;
                    }
                    d->as.variable_decl.type = it;
                }
                // ★ A MODULE CONSTANT'S INITIALISER IS CHECKED AGAINST ITS DECLARED TYPE, as a
                // local's is. It was only resolved and inferred, so `X u8 = 300` compiled with
                // X == 44, `X u8 = -1` with 255, `X i32 = 3.5` with 3, `X bool = 1` at all, and
                // `T u8[256] = [5, 6, 7]` left 253 elements of the table UNINITIALISED: every
                // function materialises the constant, so `T[200]` read whatever was on the stack.
                if (declared && d->as.variable_decl.init->type) {
                    Id *vn = d->as.variable_decl.name;
                    char vb[128]; int vl = vn ? (vn->length < 127 ? (int)vn->length : 127) : 0;
                    if (vn) memcpy(vb, vn->name, (size_t)vl);
                    vb[vl] = '\0';
                    Range r = sema_ranges ? sema_eval_range(d->as.variable_decl.init, sema_ranges)
                                          : range_unknown();
                    check_conversion(d->as.variable_decl.init->type, d->as.variable_decl.type, r,
                                     d->as.variable_decl.init, d->line, d->col,
                                     "initialization of constant", vb);
                    sema_check_const_fits(d->as.variable_decl.type, d->as.variable_decl.init, d, vb);
                }
            }
            continue;
        }
        if (d->kind == DECL_STATIC_ASSERT) {
            sema_clear_locals();
            Expr *sc = d->as.static_assert_decl.cond;
            if (sc) { sema_resolve_expr(sc); sema_infer_expr(sc); }
            sema_check_static_assert(d);
            continue;
        }
        if (d->kind == DECL_EXTERN_FUNCTION) {
            if (d->as.function_decl.post_contracts && d->as.function_decl.post_contracts->expr)
                sema_contract_refuse(d->as.function_decl.post_contracts->expr, "E145",
                    "an `extern` cannot promise an `ensures`: Lain cannot see its body, and a fact nobody "
                    "proves is an axiom. Check the result in a Lain wrapper instead");
            if (d->as.function_decl.pre_contracts && d->as.function_decl.pre_contracts->expr)
                sema_contract_refuse(d->as.function_decl.pre_contracts->expr, "E141",
                    "`requires` on an `extern` is not supported yet: write the precondition as a refinement "
                    "on the parameter, or wrap the extern in a Lain function that requires it");
            continue;
        }
        if (d->kind != DECL_FUNCTION) continue;
        // Generic templates are never processed directly — only their concrete
        // monomorphized instances (appended to this same list) are.
        if (decl_is_generic_template(d)) continue;
        // Resolve generic type-applications in the signature (`Vec(i32)` params/
        // returns) — for original functions and appended instances alike.
        mono_resolve_signature(d);

        sema_clear_locals();

        // P0 soundness (name-keyed leak): capture the VRA fact-table state BEFORE
        // this function seeds its parameter refinements, so those constraints are
        // rolled back before the next function. `sema_ranges` is a single shared
        // table; seeding (`i < a.len` -> `i - __len_a <= -1`) happens in the param
        // loop and during resolve, and the old snapshot was taken at the walk —
        // TOO LATE, so a param refinement leaked by name into a later same-named
        // parameter and let its `a[i]` read out of bounds (confirmed via ASan).
        // range_set/constraint_add prepend, so resetting head/constraints fully
        // isolates. (Facts are still live through this function's walk below,
        // which runs before the restore.)
        RangeEntry *__fn_pre_head = sema_ranges ? sema_ranges->head : NULL;
        ConstraintEntry *__fn_pre_cons = sema_ranges ? sema_ranges->constraints : NULL;

        // Reject duplicate parameter names (ambiguous — C would redefine the
        // symbol; the second shadows the first with no diagnostic otherwise).
        for (DeclList *pa = d->as.function_decl.params; pa; pa = pa->next) {
            if (!pa->decl || pa->decl->kind != DECL_VARIABLE) continue;
            Id *na = pa->decl->as.variable_decl.name;
            if (!na) continue;
            for (DeclList *pb = pa->next; pb; pb = pb->next) {
                if (!pb->decl || pb->decl->kind != DECL_VARIABLE) continue;
                Id *nb = pb->decl->as.variable_decl.name;
                if (nb && nb->length == na->length &&
                    strncmp(na->name, nb->name, na->length) == 0) {
                    fprintf(stderr, "[E013] Error Ln %li, Col %li: duplicate parameter name '%.*s'.\n",
                        (long)d->line, (long)d->col, (int)na->length, na->name);
                    diagnostic_show_line(d->line, d->col);
                    exit(1);
                }
            }
        }

        // Reject a dependent array size that is a bare identifier referencing
        // neither a parameter nor an in-scope name (e.g. `func f(a i32[n])` with
        // free n) — the backend emits an undeclared `n`. Sizes may reference
        // other parameters (`n`, `a.len`); use `T[]` for an unsized slice.
        for (DeclList *sp = d->as.function_decl.params; sp; sp = sp->next) {
            if (!sp->decl || sp->decl->kind != DECL_VARIABLE) continue;
            Type *spt = sp->decl->as.variable_decl.type;
            if (!spt || spt->kind != TYPE_ARRAY || !spt->size_expr ||
                spt->size_expr->kind != EXPR_IDENTIFIER) continue;
            Id *sid = spt->size_expr->as.identifier_expr.id;
            if (!sid) continue;
            bool bound = false;
            for (DeclList *pp = d->as.function_decl.params; pp && !bound; pp = pp->next) {
                if (pp->decl && pp->decl->kind == DECL_VARIABLE) {
                    Id *pn = pp->decl->as.variable_decl.name;
                    if (pn && pn->length == sid->length &&
                        strncmp(pn->name, sid->name, pn->length) == 0) bound = true;
                }
            }
            if (!bound && (size_t)sid->length < 128) {
                char nb[128];
                memcpy(nb, sid->name, sid->length); nb[sid->length] = '\0';
                if (sema_lookup(nb)) bound = true;
            }
            if (!bound) {
                fprintf(stderr, "[E100] Error Ln %li, Col %li: dependent array size '%.*s' is "
                    "not a parameter or in scope — use 'T[]' for an unsized slice or add a "
                    "length parameter.\n",
                    (long)d->line, (long)d->col, (int)sid->length, sid->name);
                diagnostic_show_line(d->line, d->col);
                exit(1);
            }
        }

        // 2.a) Insert parameters into locals
        int param_idx = 0;
        for (DeclList *p = d->as.function_decl.params; p; p = p->next) {
            if (p->decl->kind == DECL_DESTRUCT) {
                // 1) Generate hidden name "_param_N"
                char hidden_name[32];
                snprintf(hidden_name, sizeof(hidden_name), "_param_%d", param_idx);
                
                DeclDestruct *dd = &p->decl->as.destruct_decl;

                // 2) Insert hidden parameter
                sema_insert_local(hidden_name, hidden_name, dd->type, p->decl, false);

                // 3) Resolve struct type to find fields
                Decl *struct_decl = NULL;
                // Simple linear search in sema_decls for the struct
                // (Optimization: could use a hash map, but this is fine for now)
                if (dd->type->kind == TYPE_SIMPLE) {
                    for (DeclList *g = sema_decls; g; g = g->next) {
                        if (g->decl->kind == DECL_STRUCT) {
                            Id *sname = g->decl->as.struct_decl.name;
                            if (sname->length == dd->type->base_type->length &&
                                strncmp(sname->name, dd->type->base_type->name, sname->length) == 0) {
                                struct_decl = g->decl;
                                break;
                            }
                        }
                    }
                }

                if (!struct_decl) {
                    char tb[128]; type_describe(dd->type, tb, sizeof tb);
                    fprintf(stderr, "[E012] Error Ln %li, Col %li: a destructured parameter has "
                            "type '%s'; only a struct can be destructured.\n",
                            (long)p->decl->line, (long)p->decl->col, tb);
                    diagnostic_show_line(p->decl->line, p->decl->col);
                    exit(1);
                }

                // 4) For each destructured name, find field type and insert local
                for (IdList *n = dd->names; n; n = n->next) {
                    Type *field_type = NULL;
                    for (DeclList *f = struct_decl->as.struct_decl.fields; f; f = f->next) {
                        Id *fname = f->decl->as.variable_decl.name;
                        if (fname->length == n->id->length &&
                            strncmp(fname->name, n->id->name, fname->length) == 0) {
                            field_type = f->decl->as.variable_decl.type;
                            break;
                        }
                    }

                    if (!field_type) {
                        fprintf(stderr, "[E128] Error Ln %li, Col %li: struct '%.*s' has no field "
                                "'%.*s' to destructure.\n",
                                (long)p->decl->line, (long)p->decl->col,
                                (int)dd->type->base_type->length, dd->type->base_type->name,
                                (int)n->id->length, n->id->name);
                        diagnostic_show_line(p->decl->line, p->decl->col);
                        exit(1);
                    }

                    // Insert local variable (e.g. "text" -> u8[:0])
                    // Emit will generate "u8[:0] text = _param_N.text;"
                    char raw_field[256];
                    int L = n->id->length < (int)sizeof(raw_field) - 1 ? n->id->length : (int)sizeof(raw_field) - 1;
                    memcpy(raw_field, n->id->name, L);
                    raw_field[L] = '\0';
                    
                    sema_insert_local(raw_field, raw_field, field_type, NULL, false); // Destructured fields don't have a Decl
                }

            } else {
                Id *pid = p->decl->as.variable_decl.name;
                Type *pty = p->decl->as.variable_decl.type;

                char rawp[256];
                int L = pid->length < (int)sizeof(rawp) - 1 ? pid->length
                                                             : (int)sizeof(rawp) - 1;
                memcpy(rawp, pid->name, L);
                rawp[L] = '\0';

                if (is_reserved_type_name(rawp)) {
                    fprintf(stderr, "[E013] Error Ln %li, Col %li: '%s' is a builtin type "
                            "name and cannot be used as a parameter name.\n",
                            p->decl->line, p->decl->col, rawp);
                    diagnostic_show_line(p->decl->line, p->decl->col);
                    exit(1);
                }

                sema_insert_local(rawp, rawp, pty, p->decl, false);

                // Seed the VRA range of every fixed-width integer parameter with
                // its TYPE range. This is what makes overflow prove-or-reject the
                // default: an unconstrained iN/uN param now carries [T_min, T_max]
                // instead of "unknown", so arithmetic on it (e.g. `a + b` of two
                // i32s → [2*i32_min, 2*i32_max]) has a concrete range that provably
                // can exceed the result type and is rejected unless the inputs are
                // constrained, a wrapping/saturating op is used, or an `as` widening
                // cast is applied. (i64/isize seed to the full i64 range, which the
                // UNBOUNDED_WINDOW treats as no-info — i64 has no headroom for VRA to
                // detect overflow, so i64 arithmetic is unchecked, as before.)
                if (sema_ranges && pty) {
                    int bits; bool sgn;
                    if (parse_iN_uN(pty, &bits, &sgn)) {
                        long long tlo, thi;
                        if (type_integer_range(pty, &tlo, &thi)) {
                            range_set(sema_ranges, pid,
                                      range_make((int64_t)tlo, (int64_t)thi));
                        }
                    } else if (pty->kind == TYPE_SIMPLE && pty->base_type) {
                        isize pl = pty->base_type->length;
                        if (pl == 5 && memcmp(pty->base_type->name, "usize", 5) == 0) {
                            range_set(sema_ranges, pid, range_make(0, INT64_MAX));
                        } else if (pl == 5 && memcmp(pty->base_type->name, "isize", 5) == 0) {
                            range_set(sema_ranges, pid, range_make(INT64_MIN, INT64_MAX));
                        }
                    }
                }

                // Apply equation-style constraints: b int != 0, x int >= 0 and <= 100
                if (p->decl->as.variable_decl.constraints && sema_ranges) {
                    for (ExprList *c = p->decl->as.variable_decl.constraints; c; c = c->next) {
                        sema_apply_constraint(c->expr, sema_ranges);
                    }
                }

                // Alias-typed param: seed VRA from the refinement alias's own
                // constraints too (they live on the alias decl, not the param),
                // rewriting each as `param <op> bound`. Lets a bounded-alias
                // index prove in-bounds (`a[i]` with `i SmallIdx` = i32 0..9).
                if (sema_ranges) {
                    ExprList *ac = alias_constraints_for(p->decl->as.variable_decl.type);
                    for (ExprList *c = ac; c; c = c->next) {
                        if (!c->expr || c->expr->kind != EXPR_BINARY) continue;
                        Expr pe; memset(&pe, 0, sizeof(pe));
                        pe.kind = EXPR_IDENTIFIER; pe.as.identifier_expr.id = pid;
                        Expr synth; memset(&synth, 0, sizeof(synth));
                        synth.kind = EXPR_BINARY;
                        synth.as.binary_expr.op = c->expr->as.binary_expr.op;
                        synth.as.binary_expr.left = &pe;
                        synth.as.binary_expr.right = c->expr->as.binary_expr.right;
                        sema_apply_constraint(&synth, sema_ranges);
                    }
                }

                // Sized slices: for every dynamic-length array parameter (including plain
                // i32[]), register a synthetic __len_PARAM entry in the VRA range table.
                // This lets the for-loop constraint injector and the bounds checker use
                // symbolic proof even when the interval is wide ([0, INT64_MAX]).
                if (sema_ranges && pty->kind == TYPE_ARRAY && pty->array_len == -1) {
                    char lenkey[272];
                    int lklen = 6 + (int)pid->length;
                    if (lklen < (int)sizeof(lenkey)) {
                        memcpy(lenkey, "__len_", 6);
                        memcpy(lenkey + 6, pid->name, pid->length);
                        // Allocate persistent storage for the key in the sema arena
                        char *stored = arena_push_many(sema_ranges->arena, char, lklen);
                        memcpy(stored, lenkey, lklen);
                        Id *len_id = arena_push_aligned(sema_ranges->arena, Id);
                        len_id->length = lklen;
                        len_id->name   = stored;
                        range_set(sema_ranges, len_id, range_make(0, INT64_MAX));

                        // If a size_expr is given with equality, add constraint linking
                        // this parameter's length to the referenced expression.
                        if (pty->size_expr && pty->size_relop == TOKEN_EQUAL_EQUAL) {
                            if (pty->size_expr->kind == EXPR_MEMBER &&
                                pty->size_expr->as.member_expr.target->kind == EXPR_IDENTIFIER &&
                                pty->size_expr->as.member_expr.member->length == 3 &&
                                strncmp(pty->size_expr->as.member_expr.member->name, "len", 3) == 0) {
                                // a i32[out.len] → a.len == out.len (__len_a == __len_out)
                                Id *ref_id = pty->size_expr->as.member_expr.target->as.identifier_expr.id;
                                char rkey[272];
                                int rklen = 6 + (int)ref_id->length;
                                if (rklen < (int)sizeof(rkey)) {
                                    memcpy(rkey, "__len_", 6);
                                    memcpy(rkey + 6, ref_id->name, ref_id->length);
                                    // Find the already-registered __len_REF Id
                                    Id *ref_len_id = NULL;
                                    for (RangeEntry *re = sema_ranges->head; re; re = re->next) {
                                        if (re->var->length == rklen &&
                                            strncmp(re->var->name, rkey, rklen) == 0) {
                                            ref_len_id = re->var;
                                            break;
                                        }
                                    }
                                    if (ref_len_id) {
                                        constraint_add(sema_ranges, len_id, ref_len_id, 0);
                                        constraint_add(sema_ranges, ref_len_id, len_id, 0);
                                    }
                                }
                            } else if (pty->size_expr->kind == EXPR_IDENTIFIER) {
                                // out i32[n] → out.len == n (__len_out == n)
                                Id *n_id = pty->size_expr->as.identifier_expr.id;
                                constraint_add(sema_ranges, len_id, n_id, 0);
                                constraint_add(sema_ranges, n_id, len_id, 0);
                            } else if (pty->size_expr->kind == EXPR_BINARY) {
                            // Arithmetic size_expr: out i32[a.len + b.len] or i32[src.len - k].
                            // Derive monotone constraints that the constraint prover can chain.
                            TokenKind binop = pty->size_expr->as.binary_expr.op;
                            Expr *se_lhs = pty->size_expr->as.binary_expr.left;
                            Expr *se_rhs = pty->size_expr->as.binary_expr.right;
                            // Helper: if E is EXPR_MEMBER(x.len), find __len_x and return its Id.
                            #define FIND_LEN_ID(E, OUT_ID) do { \
                                if ((E)->kind == EXPR_MEMBER && \
                                    (E)->as.member_expr.member->length == 3 && \
                                    strncmp((E)->as.member_expr.member->name, "len", 3) == 0 && \
                                    (E)->as.member_expr.target->kind == EXPR_IDENTIFIER) { \
                                    Id *_ref = (E)->as.member_expr.target->as.identifier_expr.id; \
                                    char _rk[272]; int _rkl = 6 + (int)_ref->length; \
                                    if (_rkl < (int)sizeof(_rk)) { \
                                        memcpy(_rk, "__len_", 6); \
                                        memcpy(_rk + 6, _ref->name, _ref->length); \
                                        for (RangeEntry *_re = sema_ranges->head; _re; _re = _re->next) { \
                                            if (_re->var->length == _rkl && \
                                                strncmp(_re->var->name, _rk, _rkl) == 0) \
                                            { (OUT_ID) = _re->var; break; } \
                                        } \
                                    } \
                                } \
                            } while(0)
                            if (binop == TOKEN_PLUS) {
                                // out i32[a.len + b.len]:
                                //   a.len ≤ out.len → __len_a - __len_out <= 0
                                //   b.len ≤ out.len → __len_b - __len_out <= 0
                                Id *la_id = NULL; FIND_LEN_ID(se_lhs, la_id);
                                Id *lb_id = NULL; FIND_LEN_ID(se_rhs, lb_id);
                                if (la_id) constraint_add(sema_ranges, la_id, len_id, 0);
                                if (lb_id) constraint_add(sema_ranges, lb_id, len_id, 0);
                            } else if (binop == TOKEN_MINUS && se_rhs->kind == EXPR_LITERAL) {
                                // out i32[src.len - k]:
                                //   out.len = src.len - k → out.len - src.len <= -k
                                int64_t k = se_rhs->as.literal_expr.value;
                                Id *ls_id = NULL; FIND_LEN_ID(se_lhs, ls_id);
                                if (ls_id) constraint_add(sema_ranges, len_id, ls_id, -k);
                            }
                            #undef FIND_LEN_ID
                            }  // closes else if (EXPR_BINARY)
                        }      // closes if (TOKEN_EQUAL_EQUAL)
                        if (pty->size_expr &&
                                   (pty->size_relop == TOKEN_ANGLE_BRACKET_RIGHT_EQUAL ||
                                    pty->size_relop == TOKEN_ANGLE_BRACKET_RIGHT)) {
                            // arr i32[>= n] → arr.len >= n → n - __len_arr <= 0
                            if (pty->size_expr->kind == EXPR_IDENTIFIER) {
                                Id *n_id = pty->size_expr->as.identifier_expr.id;
                                int64_t delta = (pty->size_relop == TOKEN_ANGLE_BRACKET_RIGHT) ? -1 : 0;
                                constraint_add(sema_ranges, n_id, len_id, delta);
                            } else if (pty->size_expr->kind == EXPR_LITERAL) {
                                // arr i32[> k] / arr i32[>= k] with literal k:
                                // register a concrete lower bound on __len_arr.
                                int64_t k = pty->size_expr->as.literal_expr.value;
                                int64_t min_len = k + (pty->size_relop == TOKEN_ANGLE_BRACKET_RIGHT ? 1 : 0);
                                range_set(sema_ranges, len_id, range_make(min_len, INT64_MAX));
                            }
                        }
                    }
                }
            }
            param_idx++;
        }

        // ★ D-13 / lain_language_limits §3: TYPE-CHECK the refinement expressions. They were
        // parsed and then APPLIED without ever going through inference, so they carried no
        // type at all — the RHS of `n < 4096` reached the IR lowering with `expr->type == NULL`
        // and had to be special-cased there, or it would have lowered to a `unit`-typed
        // constant. A refinement is an expression and deserves what every other expression
        // gets.
        //
        // It has to be a SECOND pass: a constraint on one parameter may name a LATER one
        // (`i usize < arr.len` before `arr` is declared), so doing it inside the loop above
        // resolved `arr` against an empty scope and rejected three corpus programs.
        for (DeclList *p = d->as.function_decl.params; p; p = p->next) {
            if (!p->decl || p->decl->kind != DECL_VARIABLE) continue;
            for (ExprList *cn = p->decl->as.variable_decl.constraints; cn; cn = cn->next)
                if (cn->expr) {
                    // RESOLVE before inferring. The defect is deeper than "not type-checked":
                    // these expressions never went through NAME RESOLUTION either, so the
                    // identifiers in them carry no binding and inference alone reports
                    // `'a' is not a value` for a parameter that is plainly in scope.
                    sema_resolve_expr(cn->expr);
                    sema_exact_off++;          // a refinement keeps the 64-bit rule (Phase 7)
                    sema_infer_expr(cn->expr);
                    sema_exact_off--;
                }
            // ...and the SIZE expression of a dependent array type (`out i32[n]`,
            // `i32[a.len - 1]`) is a refinement too — same treatment, same reason.
            { Type *pt2 = p->decl->as.variable_decl.type;
              if (pt2 && pt2->kind == TYPE_ARRAY && pt2->array_len < 0 && pt2->size_expr) {
                  sema_resolve_expr(pt2->size_expr);
                  sema_infer_expr(pt2->size_expr);
              } }
        }


        // 2.b) Name resolution
        current_return_type = mono_resolve_type_apps_at(d->as.function_decl.return_type, d->line, d->col);
        current_function_decl = d; // Set current function
        // Q-018: use the decl's defining_module if known so that cross-module
        // visibility checks within imported function bodies see the correct
        // owning module. Fallback to top-level module_path.
        current_module_path = d->defining_module ? d->defining_module : module_path;

        // Apply Pre-Contracts to Range Table
        if (sema_ranges) {
            // Also apply inline parameter constraints (e.g., `b int != 0`)
            // to the function body's range table, so VRA can see them.
            for (DeclList *p = d->as.function_decl.params; p; p = p->next) {
                if (p->decl->kind == DECL_VARIABLE && p->decl->as.variable_decl.constraints) {
                    Id *param_name = p->decl->as.variable_decl.name;
                    for (ExprList *c = p->decl->as.variable_decl.constraints; c; c = c->next) {
                        if (c->expr->kind == EXPR_BINARY) {
                            // Build a synthetic constraint expr: param_name <op> rhs
                            // The constraint's LHS is the parameter itself — apply
                            // it by evaluating against the current range table.
                            Expr synth;
                            synth.kind = EXPR_BINARY;
                            synth.as.binary_expr.op = c->expr->as.binary_expr.op;
                            // LHS: create an identifier expr for the parameter
                            Expr lhs_id;
                            lhs_id.kind = EXPR_IDENTIFIER;
                            lhs_id.as.identifier_expr.id = param_name;
                            lhs_id.type = NULL;
                            synth.as.binary_expr.left = &lhs_id;
                            synth.as.binary_expr.right = c->expr->as.binary_expr.right;
                            sema_apply_constraint(&synth, sema_ranges);
                        }
                    }
                }
            }
        }

        // `requires` and `ensures` (spec 12): checked with the parameters in scope, before the body
        sema_check_contracts(d);

        // A written measure, with the parameters in scope (an inferred one is installed later, at
        // a recursive call, and is the compiler's own).
        sema_check_written_measure(d->as.function_decl.decreasing_measure);

        // Before RESOLUTION, not after: resolve creates the implicit local and gives it the
        // declared type, so a type decided later never reaches the symbol.
        {   // D2: a function declared `usize` says what a counter it returns is
            Type *rt = d->as.function_decl.return_type;
            bool ru = rt && rt->kind == TYPE_SIMPLE && rt->base_type && rt->base_type->length == 5 &&
                      memcmp(rt->base_type->name, "usize", 5) == 0;
            idxc_apply(d->as.function_decl.body, d->as.function_decl.body, ru);
        }

        for (StmtList *sl = d->as.function_decl.body; sl; sl = sl->next) {
            sema_resolve_stmt(sl->stmt);
        }

        // 2.c) Type inference + bounds checking
        // (walk_stmt is defined as a static function above sema_resolve_module)
        // Snapshot sema_ranges state so any constraints added during walk
        // (e.g. by post-`if then-returns` propagation) don't leak to the
        // next function's resolve.
        InGuardEntry *__fn_old_guards = sema_in_guards;
        NarrowEntry *__fn_old_narrows = sema_narrows;
        sema_walk_phase = true;
        for (StmtList *sl = d->as.function_decl.body; sl; sl = sl->next)
            walk_stmt(sl->stmt);
        sema_walk_phase = false;
        // Restore to the PRE-function baseline (captured before param seeding, so
        // this function's parameter refinements + resolve/walk facts are all
        // rolled back — no leak into the next same-named function).
        if (sema_ranges) {
            sema_ranges->head = __fn_pre_head;
            sema_ranges->constraints = __fn_pre_cons;
        }
        sema_in_guards = __fn_old_guards;
        sema_narrows = __fn_old_narrows;

        // 2.c.i) Return-path completeness: a non-void function must return (or
        // diverge) on every path — never fall off the end (C UB).
        if (d->as.function_decl.return_type &&
            !sema_stmts_always_exit(d->as.function_decl.body)) {
            fprintf(stderr, "[E018] Error Ln %li, Col %li: function '%.*s' can reach the end "
                "without returning a value.\n"
                "       Every path must end in a `return` (or a diverging call such as panic).\n",
                (long)d->line, (long)d->col,
                (int)d->as.function_decl.name->length, d->as.function_decl.name->name);
            diagnostic_show_line(d->line, d->col);
            exit(1);
        }

        // 2.d) Linearity check: run function-level linearity checker
        // NOTE: sema_check_function_linearity must run while sema_locals still
        // exist (so it can trust that implicit locals were created by resolve).
        // We keep current_function_decl set so the linearity pass can inspect
        // the function's parameters (Sprint 5 step D).
        sema_check_function_linearity(d);

        current_return_type = NULL;
        current_function_decl = NULL;
        current_module_path = NULL;

        // 2.e) Clear locals after all passes
        sema_clear_locals();
    }
    }

    // 2b) D-15: a struct field may not be a MUTABLE BORROW. The construct parsed, typed as
    // the pointee (`h.r` was a `usize`), and emitted a POINTER field that was then read
    // WITHOUT a dereference — so `Holder(var x); h.r` printed an address where the program
    // asked for 7. Silent, in the shipping compiler, with no corpus test over it.
    //
    // Rejecting is the fail-closed answer, not the final one: a struct holding a mutable
    // borrow (`Cursor { r: &mut usize }`) is a real pattern, and Lain's borrow checker will
    // need to carry a loan through a field to support it. Until it does, the compiler must
    // not accept a program it cannot compile correctly. See local/internal/design/lain_frontend_defects.md.
    for (DeclList *dl = decls; dl; dl = dl->next) {
        if (!dl->decl || dl->decl->kind != DECL_STRUCT) continue;
        for (DeclList *fl = dl->decl->as.struct_decl.fields; fl; fl = fl->next) {
            if (!fl->decl || fl->decl->kind != DECL_VARIABLE) continue;
            Type *ft = fl->decl->as.variable_decl.type;
            if (!ft || ft->mode != MODE_MUTABLE) continue;
            Id *fn = fl->decl->as.variable_decl.name;
            Id *sn = dl->decl->as.struct_decl.name;
            fprintf(stderr, "[E126] Error Ln %li, Col %li: field '%.*s' of type '%.*s' is a "
                "mutable borrow (`var`), which is not yet supported — the field would hold an "
                "address while reads of it yield the pointee's type. Store the value, or use a "
                "raw pointer field (`*var T`) and dereference it inside `unsafe`.\n",
                (long)fl->decl->line, (long)fl->decl->col,
                fn ? (int)fn->length : 1, fn ? fn->name : "?",
                sn ? (int)sn->length : 1, sn ? sn->name : "?");
            diagnostic_show_line(fl->decl->line, fl->decl->col);
            exit(1);
        }
    }

    // 3) F-020: detect mutual recursion involving pure functions.
    // Direct recursion is already rejected in typecheck.h; here we catch
    // indirect cycles (f -> g -> f) that break the P4 termination guarantee.
    /* mutual recursion: now the sovereign engine's obligation (analysis/report.h) */

    // 4) F3.3 effect inference. Run AFTER per-function resolve so Expr.decl
    //    is populated everywhere (needed for callee-kind effect detection).
    for (DeclList *dl = decls; dl; dl = dl->next) {
        if (!dl->decl) continue;
        if (dl->decl->kind == DECL_FUNCTION) {
            EffectSet ef = effect_full(dl->decl);   // transitive; memoized + stored
            // F3: a DECLARED effect bound is an upper bound the body must respect. Same rule
            // as F1's `in` clause — believed on an extern (there is nothing to infer from,
            // which is what `extern` means), CHECKED here, because an annotation the compiler
            // trusts and never verifies is defect D-4. Declaring FEWER effects than the body
            // has is the error; declaring more is merely imprecise and allowed.
            // ★ E130 and E011 have DISJOINT domains, decided by whether the bound is ∅ —
            // not by which effect it is. A bound of ∅ is `func`'s DEFAULT GUARANTEE (pure and
            // total), whether it was written `effects` or left silent, and violating a
            // guarantee is [E011]. A NON-EMPTY row is a CLAIM the author made, and understating
            // it is [E130]. Before this, `effects` (empty) took the E130 path while silence took
            // E011 — the same bound, the same defect, two codes, separated by a spelling the
            // spec itself calls redundant (7B.8). One of the two tests here says so in its own
            // last line: "the answer does not depend on whether the row was written as
            // `effects` or omitted, which is the point: they declare the same bound."
            if (dl->decl->as.function_decl.effects_declared
                && dl->decl->as.function_decl.effects_bound != 0) {
                EffectSet missing = ef & ~dl->decl->as.function_decl.effects_bound;
                // The termination SEAM applies here too, and for the same reason it applies to
                // E011: while it is active the legacy front end's DIVERGE is not the verdict, so
                // refusing a row for failing to cover it refuses a program for a divergence the
                // sovereign engine may well disprove. Standing it down in one of the two checks
                // and not the other is the same rule answering differently depending on whether
                // the programmer happened to write a clause — which is exactly what 7B.10 fixed
                // for the codes themselves. Believed divergence (an extern's row) is never stood
                // down, in either place.
                // TERMINATION IS THE ENGINE'S, so the row never complains about `diverge` — except
                // where the divergence is BELIEVED (an extern's ⊤ row), which the termination pass
                // has nothing to point at and nothing else would mention.
                if (!dl->decl->as.function_decl.eff_opaque_diverge)
                    missing &= ~EFFECT_DIVERGE;
                if (missing) {
                    Id *n = dl->decl->as.function_decl.name;
                    fprintf(stderr, "[E130] Error Ln %li, Col %li: '%.*s' declares `effects` "
                        "that do not cover what its body does — it also has: ",
                        (long)dl->decl->line, (long)dl->decl->col,
                        n ? (int)n->length : 1, n ? n->name : "?");
                    const char *sep = "";
                    if (missing & EFFECT_UNMODELLED_WRITE)   { fprintf(stderr, "%swrite", sep);   sep=", "; }
                    if (missing & EFFECT_DIVERGE) { fprintf(stderr, "%sdiverge", sep); sep=", "; }
                    if (missing & EFFECT_RAISES)  { fprintf(stderr, "%sraises", sep);  sep=", "; }
                    if (missing & EFFECT_IO)      { fprintf(stderr, "%sio", sep);      sep=", "; }
                    if (missing & EFFECT_ALLOC)   { fprintf(stderr, "%salloc", sep);   sep=", "; }
                    fprintf(stderr, ".\n");
                    diagnostic_show_line(dl->decl->line, dl->decl->col);
                    exit(1);
                }
            }
            // E3 (consistency net): a `func` is pure (no IO) and total (no
            // Diverge). If the effect row infers either, its guarantees are
            // violated — a hole the func checks (E011) should already catch.
            // The DIVERGE half is a termination verdict, so the seam stands it down too —
            // otherwise the effect row refuses the program a step after the loop check was
            // suppressed, and the new engine's answer stays just as invisible. IO is NOT a
            // termination question and is left alone.
            // ★ The DIVERGE half is a TERMINATION VERDICT and it fires FIRST, with no position
            // — "func 'f' has a forbidden effect (Diverge)" — so while it ran, the sovereign
            // engine's precise recursion diagnostic (which names the self-call's line and the
            // three ways out) was never seen by anyone. Surfacing an obligation is not enough
            // if a coarser check still wins the race.
            //
            // Standing it down under EITHER seam is safe because the sovereign engine answers
            // both sources of DIVERGE in a `func`: an unbounded LOOP raises E082 per loop
            // header, and an unbounded RECURSION now raises E011/E082 at the call. Note that
            // effects.h computes this very bit BY ASKING `vra_recursion_terminates` — so the
            // two were already the same analysis, delivered through a worse message.
            {
            // ── the DECLARED BOUND is what "forbidden" is measured against (B.1) ─────────
            // A `func` has an empty effect bound BY DEFAULT, which is what makes purity the
            // default rather than an opt-in. An `effects …` clause WIDENS that bound, and an
            // effect inside the declared bound is not forbidden — it is declared. Before this,
            // the clause was checked against nothing here and the row was refused outright, so
            // `func f() i32 effects io` could not exist.
            //
            // Only the effects the bound does NOT cover are reported, so the message names what
            // is actually wrong instead of the first bit it finds.
            // ⚠ The declared row is NOT subtracted here, and that is deliberate. `effects` is
            // an upper BOUND checked against inference (meaningful on a `proc`: declaring `io`
            // on one that also allocates is [E130]); the KEYWORD is the permission. A `func` is
            // pure and total by definition, so an effect in its body is forbidden however the
            // row is written — there is nothing for a bound to license.
            // ── CONSENT, not a keyword ───────────────────────────────────────────────────
            // `func` is pure and total BY DEFAULT; each deviation is acknowledged by its own
            // attribute. `@io func f()` is exactly `proc f()`, which is why both spellings work
            // while the corpus migrates. Effects are inferred either way — the attribute states
            // that the deviation was intended, never what it is.
            // ── E.1 UNIFORM WIDENING: the ROW is the only thing that grants an effect ────
            // `effects io, diverge` widens the default bound of ∅, exactly as `effects alloc`
            // and `effects raises` always did. Before this, `io` was granted by the `proc`
            // KEYWORD and `diverge` by an ATTRIBUTE, so one family was spelled three ways —
            // which is what L3 refuses (plan Part 7B).
            //
            // The keyword and the attribute forms are gone (`proc` in 7B.15, `@io` and
            // `@diverges` in I.67): the row is the only consent.
            EffectSet consented = dl->decl->as.function_decl.effects_declared
                                ? dl->decl->as.function_decl.effects_bound : 0;
            // ★ E.6 — SILENCE MEANS ∅, FOR THE WHOLE ROW. This was `ef & (EFFECT_IO |
            // EFFECT_DIVERGE)`, so `raises` and `alloc` were inferred, printed by
            // --dump-effects, and checked against a row when one was written — but never
            // REQUIRED to be written. Silence therefore meant "∅ for io and diverge, ⊤ for
            // raises and alloc": two rules under one word, and a row a caller could not trust,
            // since `effects io` on a callee did not mean it does not allocate. 7B.5 already
            // said the row is a complete upper bound; this is the line that makes it one.
            EffectSet unconsented = ef & EFFECT_TOP & ~consented;
            // The termination SEAM stands down the DIVERGE BIT, not the whole check. It used to
            // guard the entire block, so with the seam active an unacknowledged `alloc` rode in
            // beside the divergence — a suppression wider than the obligation it was built for.
            // The seam covers the two sources the sovereign engine REPORTS ON — a loop header
            // (E082) and a self-call (E011/E082). It must not cover a divergence that arrived
            // from a BELIEVED row, because nothing downstream will mention that one at all.
            if (!dl->decl->as.function_decl.eff_opaque_diverge)
                unconsented &= ~EFFECT_DIVERGE;
            if (dl->decl->kind == DECL_FUNCTION && unconsented) {
                Id *n = dl->decl->as.function_decl.name;
                char names[64]; names[0] = 0;
                const char *sep = "";
                if (unconsented & EFFECT_IO)      { strcat(names, sep); strcat(names, "io");      sep = ", "; }
                if (unconsented & EFFECT_DIVERGE) { strcat(names, sep); strcat(names, "diverge"); sep = ", "; }
                if (unconsented & EFFECT_RAISES)  { strcat(names, sep); strcat(names, "raises");  sep = ", "; }
                if (unconsented & EFFECT_ALLOC)   { strcat(names, sep); strcat(names, "alloc");   sep = ", "; }
                fprintf(stderr, "[E011] Error Ln %li, Col %li: `func` '%.*s' has an "
                    "unacknowledged effect (%s) — a `func` is pure and total by default.\n",
                    (long)dl->decl->line, (long)dl->decl->col,
                    n ? (int)n->length : 1, n ? n->name : "?", names);
                fprintf(stderr, "       write `effects %s` on it to say so.\n", names);
                diagnostic_show_line(dl->decl->line, dl->decl->col);
                exit(1);
            }
            }
        }
    }
}

// Optional: destroy/reset global state
static void sema_destroy(void) {
    sema_clear_globals();
}

#endif // SEMA_H
