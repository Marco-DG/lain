#ifndef SEMA_OWNERSHIP_SPELLING_H
#define SEMA_OWNERSHIP_SPELLING_H
// ownership_spelling.h — what survived src/sema/linearity.h.
//
// ★ THE OLD OWNERSHIP CHECKER IS GONE (2,301 lines). Linearity, moves, borrows and definite
// assignment are the sovereign engine's — src/analysis/linearity.h, borrow.h,
// definite_init.h, over the IR — and have been the default since 2026-09-08.
//
// Three things in that file were NOT the checker, and dropping them would have been a silent
// loss rather than a cleanup. They are here because they are about the SOURCE TEXT, and the
// IR cannot see source text:
//
//   [E007] `mov` at a call site   a rule about how the argument is WRITTEN. The IR is
//   [E017] `var` at a call site   byte-identical either way, so no IR analysis can ever
//                                 raise them, and standing the pass down would have deleted
//                                 them with nothing to notice.
//   Q-008 struct field `mov`      the same, one level up: every linear field of a struct or
//                                 enum literal must be spelled `mov`.
//   sema_type_is_linear           the front end asks this while typing, before any IR exists.
//
// That is the whole seam rule, applied to a deletion instead of a suppression: a check may be
// removed only where the new engine RAISES the obligation, and these three it cannot.
#include "../ast.h"

static bool sema_type_is_linear(Type *t);

// Use the robust recursive check
#define is_type_move(t) sema_type_is_linear(t)

static void type_describe(Type *t, char *buf, size_t cap);   // sema/typecheck.h

// Q-008: enforce that every field of a struct/variant whose type is linear
// must be annotated `mov`. Returns true if any error was emitted.
static bool sema_check_struct_field_mov(Decl *d) {
    bool had_error = false;
    if (!d) return false;
    if (d->kind == DECL_STRUCT) {
        for (DeclList *f = d->as.struct_decl.fields; f; f = f->next) {
            if (!f->decl || f->decl->kind != DECL_VARIABLE) continue;
            Type *ft = f->decl->as.variable_decl.type;
            if (!ft) continue;
            // If the field's type is linear and the field itself is not annotated `mov`...
            if (ft->mode != MODE_OWNED && sema_type_is_linear(ft)) {
                Id *fname = f->decl->as.variable_decl.name;
                Id *sname = d->as.struct_decl.name;
                char tb[128]; type_describe(ft, tb, sizeof tb);
                fprintf(stderr,
                    "[E083] Error Ln %li, Col %li: field '%.*s' in struct '%.*s' has linear type but is missing `mov` annotation. Write it `mov %.*s %s`.\n",
                    f->decl->line, f->decl->col,
                    (int)(fname ? fname->length : 0), fname ? fname->name : "?",
                    (int)(sname ? sname->length : 0), sname ? sname->name : "?",
                    (int)(fname ? fname->length : 0), fname ? fname->name : "?", tb);
                had_error = true;
            }
        }
    } else if (d->kind == DECL_ENUM) {
        for (Variant *v = d->as.enum_decl.variants; v; v = v->next) {
            for (DeclList *f = v->fields; f; f = f->next) {
                if (!f->decl || f->decl->kind != DECL_VARIABLE) continue;
                Type *ft = f->decl->as.variable_decl.type;
                if (!ft) continue;
                if (ft->mode != MODE_OWNED && sema_type_is_linear(ft)) {
                    Id *fname = f->decl->as.variable_decl.name;
                    Id *vname = v->name;
                    char tb[128]; type_describe(ft, tb, sizeof tb);
                    // It gave no remedy; the struct's ("add `mov` to the field") named a spelling a
                    // variant then refused. Both spellings are accepted in a variant now.
                    fprintf(stderr,
                        "[E083] Error Ln %li, Col %li: field '%.*s' in variant '%.*s' has linear type but is missing `mov` annotation. Write it `mov %.*s %s`.\n",
                        f->decl->line, f->decl->col,
                        (int)(fname ? fname->length : 0), fname ? fname->name : "?",
                        (int)(vname ? vname->length : 0), vname ? vname->name : "?",
                        (int)(fname ? fname->length : 0), fname ? fname->name : "?", tb);
                    had_error = true;
                }
            }
        }
    }
    return had_error;
}

// The types an answer has already looked into. A type may hold a view of itself, `type Node { kids
// Node[] }`, or two types of each other: the question is whether an owner is REACHED, and a type
// seen before adds nothing to it.
typedef struct TypesSeen { Decl **at; int n, cap; } TypesSeen;

static bool types_seen_before(TypesSeen *seen, Decl *d) {
    for (int i = 0; i < seen->n; i++) if (seen->at[i] == d) return true;
    if (seen->n == seen->cap) {
        int cap = seen->cap ? seen->cap * 2 : 16;
        Decl **at = realloc(seen->at, (size_t)cap * sizeof *at);
        if (!at) { fprintf(stderr, "internal error: out of memory\n"); exit(70); }
        seen->at = at; seen->cap = cap;
    }
    seen->at[seen->n++] = d;
    return false;
}

static bool type_reaches_owner(Type *t, TypesSeen *seen);

static bool sema_type_is_linear(Type *t) {
    TypesSeen seen = {0};
    bool r = type_reaches_owner(t, &seen);
    free(seen.at);
    return r;
}

static bool type_reaches_owner(Type *t, TypesSeen *seen) {
    if (!t) return false;
    // 1. Explicit ownership override
    if (t->mode == MODE_OWNED) return true;

    // 2. Aggregate types: recursive check
    if (t->kind == TYPE_ARRAY || t->kind == TYPE_SLICE || t->kind == TYPE_POINTER) {
        // Pointers/Slices/Arrays: only linear if mode is OWNED (checked above) 
        // OR if element type is linear?
        // - Array[T] where T is linear -> Array is linear (must consume)
        // - Pointer[T] -> Pointer is copyable unless mode=OWNED. T's linearity doesn't affect pointer linearity.
        // - Slice[T] -> Slice is struct {ptr, len}. If T is linear? 
        //   Lain slices are views. They don't own T.
        //   Arrays [N]T OWN the elements. So matching Rust: [T; N] is linear if T is linear.
        if (t->kind == TYPE_ARRAY) {
            return type_reaches_owner(t->element_type, seen);
        }
        return false;
    }

    // 3. Simple ID (Structs/Enums)
    if (t->kind == TYPE_SIMPLE) {
        // Resolve underlying declaration
        extern Symbol *sema_lookup(const char *name); // Forward decl from sema.h
        
        char buf[256];
        if (t->base_type->length >= sizeof(buf)) return false;
        memcpy(buf, t->base_type->name, t->base_type->length);
        buf[t->base_type->length] = '\0';
        
        Symbol *sym = sema_lookup(buf);
        if (!sym || !sym->decl) return false;
        if (types_seen_before(seen, sym->decl)) return false;

        if (sym->decl->kind == DECL_STRUCT) {
            // Check all fields
            for (DeclList *f = sym->decl->as.struct_decl.fields; f; f = f->next) {
                if (f->decl->kind == DECL_VARIABLE) {
                    if (type_reaches_owner(f->decl->as.variable_decl.type, seen)) {
                        return true; // Found a linear field -> Struct is linear
                    }
                }
            }
        }
        if (sym->decl->kind == DECL_ENUM) {
            // Check all variants: if ANY variant has a linear field, the enum is linear
            for (Variant *v = sym->decl->as.enum_decl.variants; v; v = v->next) {
                for (DeclList *f = v->fields; f; f = f->next) {
                    if (f->decl->kind == DECL_VARIABLE) {
                        if (type_reaches_owner(f->decl->as.variable_decl.type, seen)) {
                            return true; // Found a linear field in a variant -> Enum is linear
                        }
                    }
                }
            }
        }
    }

    return false;
}

/* ---------- helpers to find function decl robustly ---------- */

/* Try to find a function Decl by a mangled-or-raw name.
   Accepts either "module_fn" or "fn" and matches Decl->as.function_decl.name (raw name). */
static Decl *find_function_decl_by_mangled_or_raw(const char *mangled) {
    if (!mangled) return NULL;
    
    // Quick pass: if the string exactly equals a raw name, use it.
    for (ModuleNode *mn = loaded_modules; mn; mn = mn->next) {
        for (DeclList *dl = mn->decls; dl; dl = dl->next) {
            Decl *d = dl->decl;
            if (!d) continue;
            // Also check procedures and externs since they can take linear args
            if (d->kind != DECL_FUNCTION && 
                d->kind != DECL_EXTERN_FUNCTION) continue;
            
            Id *fid = d->as.function_decl.name;
            if (!fid) continue;
            if (strncmp(mangled, fid->name, fid->length) == 0 && mangled[fid->length] == '\0') return d;
        }
    }
    for (DeclList *dl = sema_decls; dl; dl = dl->next) {
        Decl *d = dl->decl;
        if (!d || d->kind != DECL_FUNCTION) continue;
        Id *fid = d->as.function_decl.name;
        if (!fid) continue;
        if (strncmp(mangled, fid->name, fid->length) == 0 && mangled[fid->length] == '\0') return d;
    }

    // Otherwise, try to match "<module>_<raw>" by suffix, and only a UNIQUE match (I.111): the
    // first one won, so a constructor `<mod>_Box_Full` found an unrelated function `Full`.
    size_t mlen = strlen(mangled);
    Decl *hit = NULL; int hits = 0;
    for (ModuleNode *mn = loaded_modules; mn; mn = mn->next) {
        for (DeclList *dl = mn->decls; dl; dl = dl->next) {
            Decl *d = dl->decl;
            if (!d) continue;
            if (d->kind != DECL_FUNCTION && 
                d->kind != DECL_EXTERN_FUNCTION) continue;
            
            Id *fid = d->as.function_decl.name;
            if (!fid) continue;
            size_t rlen = (size_t)fid->length;
            if (rlen + 1 <= mlen && mangled[mlen - rlen - 1] == '_') {
                // compare suffix
                if (strncmp(mangled + (mlen - rlen), fid->name, rlen) == 0 && d != hit) {
                    hit = d; hits++;
                }
            }
        }
    }
    return hits == 1 ? hit : NULL;
}

/* The owner NAME behind a returned place, or NULL when it is not a named place (a literal, a
   call result, a temporary): the return rule below names it in its fix. */
static Id *mw_owner_of(Expr *arg) {
    if (!arg) return NULL;
    if (arg->kind == EXPR_IDENTIFIER) return arg->as.identifier_expr.id;
    if (arg->kind == EXPR_MEMBER) {
        Expr *head = arg->as.member_expr.target;
        while (head && head->kind == EXPR_MEMBER) head = head->as.member_expr.target;
        return (head && head->kind == EXPR_IDENTIFIER) ? head->as.identifier_expr.id : NULL;
    }
    if (arg->kind == EXPR_MUT || arg->kind == EXPR_MOVE) {
        Expr *in = (arg->kind == EXPR_MUT) ? arg->as.mut_expr.expr : arg->as.move_expr.expr;
        return (in && in->kind == EXPR_IDENTIFIER) ? in->as.identifier_expr.id : NULL;
    }
    return NULL;
}

/* ★ THE RETURN IS THE CALL SITE'S DUAL. A function typed `var T` returns a BORROW, and for a
   copied T that is an address. Every documented and tested form spells it `return var p.x`,
   but nothing required the `var`: `func f(d var i32) var i32 { return d }` was accepted, the
   value 3 was returned where an address belonged, and the caller's first write through the
   result SEGFAULTED. `return d.value`, `return a[i]` and `return 5` did the same. The IR cannot
   tell these apart from the intended form after the fact — the return type says pointer and
   the expression lowers to a value — so, like E017, it is a rule about the source text.

   Accepted: `return var <place>`, and a call that itself returns `var T` (passing a borrow on).
   A slice, array or pointer already travels as its data pointer, so `var` there is not an
   address-of and the rule does not apply. */
static void mw_check_return(Expr *v, long line, long col, Type *rt) {
    if (!rt || rt->mode != MODE_MUTABLE || !v) return;
    if (rt->kind == TYPE_SLICE || rt->kind == TYPE_ARRAY || rt->kind == TYPE_POINTER) return;
    if (v->kind == EXPR_MUT) return;
    if (v->kind == EXPR_CALL && v->type && v->type->mode == MODE_MUTABLE) return;
    Id *own = mw_owner_of(v);
    long ln = (long)(v->line ? v->line : line), cl = (long)(v->line ? v->col : col);
    if (own && v->kind == EXPR_IDENTIFIER)
        fprintf(stderr, "[E017] Error Ln %li, Col %li: returning '%.*s' from a function that "
                "returns a mutable reference ('var') requires explicit 'var' — write "
                "`return var %.*s`.\n", ln, cl, (int)own->length, own->name,
                (int)own->length, own->name);
    else if (own)                             // a field path: name the root, not a wrong fix
        fprintf(stderr, "[E017] Error Ln %li, Col %li: returning a place inside '%.*s' from a "
                "function that returns a mutable reference ('var') requires explicit 'var' "
                "before it (`return var %.*s.field`).\n", ln, cl, (int)own->length, own->name,
                (int)own->length, own->name);
    else
        fprintf(stderr, "[E017] Error Ln %li, Col %li: a function that returns a mutable "
                "reference ('var') must return a borrow of a place (`return var p.x`) or a "
                "call that returns one; this returns a value.\n", ln, cl);
    diagnostic_show_line(ln, cl);
    exit(1);
}

/* ★ A MODE IS WRITTEN WHERE IT IS TAKEN (cm1). `var e` lends a reference and `mov e` gives a value
   away, and lowering emits `var e` as e's ADDRESS. These are rules about the source text, not ownership
   analysis: the IR lowers `f(a)` and `f(mov a)` alike, so no IR analysis can recover what was written.
   The call-site walk this one replaces asked for the annotation where a parameter needs it (E007,
   E017), ended in `default: break`, so it never looked inside a comprehension, an `assert`, a
   builtin's arguments, `&`, `*` or a `comptime if` branch (`[vw(x) for i in 0..1]` to `vw(var x i32)`
   passed the value as the address, hole 42), and never refused an annotation where nothing takes it:
   `pick(t, var i)` to a
   shared `i i32 >= 0 and <= 3` passed &i as the index, which the judge had checked as 2 (-O0 SIGSEGV),
   and `var y Small = var x`, `return var c.n` from a plain `Small` result, `P(var x)`, `(var x) +% 1`,
   `case var x`, `[var x, 1]` all used an address as a value (hole 32). Spec 08 (call expressions):
   "the mode annotation at the call site shall match the declared parameter mode".
   Where each is taken:
   - `var e`: the argument of a `var` parameter (a function's, an extern's, a function pointer's), the
     initialiser of a reference binding (`var r = var e`, spec 11: no type written, so the binding has
     e's `var` type), and `return var e` from a function declared `var T`;
   - `mov e`: the argument of a `mov` parameter, an initialiser, the right side of an assignment, a
     constructor's argument, and a returned value.
   A `case` expression, a `try` and an `else` yield a VALUE, never a place: no `var` position reaches
   their arms or operand (a `var` arm was passed as the chosen value, or bound as a copy), while `mov`
   in an arm stays (moving out yields a value; each arm consumes its own place).
   This walk visits every expression kind (no `default`: a new kind is a -Wswitch warning here). */
typedef struct { Id *param; Id *callee; int pmode; int index; const char *value_of; bool fnptr; } MwArg;
// MW_REF: a position that addresses through a reference without taking one (a member's or an
// element's base): a `var T` call result stays the reference there, and no annotation is allowed.
enum { MW_VALUE = 0, MW_VAR = 1, MW_MOV = 2, MW_REF = 4 };
static Type *mw_ret_type = NULL;
static void mw_returned(Expr *v, long line, long col);
static void mw_expr(Expr *e, int ok, const MwArg *at);
static void mw_stmt(Stmt *s);
static void mw_list(StmtList *l) { for (StmtList *sl = l; sl; sl = sl->next) mw_stmt(sl->stmt); }

// A PLACE: storage a reference can name (hole 35). A local or a parameter, a field or element path
// rooted in a place, anything reached through a pointer or a slice (its storage is elsewhere), and a
// call that returns `var T` (a reference already). `set(5)`, `set(one())`, `set(mk().a)` named no
// storage, and the value was passed where the callee writes through an address.
static bool mw_is_place(Expr *e) {
    if (!e) return false;
    Type *bt = NULL;
    switch (e->kind) {
    case EXPR_IDENTIFIER:
        return !(e->decl && (e->decl->kind == DECL_FUNCTION || e->decl->kind == DECL_EXTERN_FUNCTION ||
                             e->decl->kind == DECL_STRUCT || e->decl->kind == DECL_ENUM));
    case EXPR_MEMBER: bt = e->as.member_expr.target ? e->as.member_expr.target->type : NULL;
        while (bt && bt->kind == TYPE_COMPTIME) bt = bt->element_type;
        return (bt && bt->kind == TYPE_POINTER) || mw_is_place(e->as.member_expr.target);
    case EXPR_INDEX: bt = e->as.index_expr.target ? e->as.index_expr.target->type : NULL;
        while (bt && bt->kind == TYPE_COMPTIME) bt = bt->element_type;
        return (bt && (bt->kind == TYPE_POINTER || bt->kind == TYPE_SLICE)) || mw_is_place(e->as.index_expr.target);
    case EXPR_DEREF: return true;
    case EXPR_CALL:  return e->type && e->type->mode == MODE_MUTABLE;
    default: return false;
    }
}
// The parameter a message is about: by name, or by position when it has none (a destructuring
// parameter `mov {p} Box`, or a function pointer's).
static void mw_param_text(const MwArg *at, char *pn, size_t cap) {
    if (!at) snprintf(pn, cap, "this parameter");
    else if (at->param && at->callee)
        snprintf(pn, cap, "parameter '%.*s' of '%.*s'", (int)at->param->length, at->param->name,
                 (int)at->callee->length, at->callee->name);
    else if (at->callee)
        snprintf(pn, cap, at->fnptr ? "parameter %d of the function pointer '%.*s'" : "parameter %d of '%.*s'",
                 at->index + 1, (int)at->callee->length, at->callee->name);
    else snprintf(pn, cap, "parameter %d of this call", at->index + 1);
}
static void mw_refuse_nonplace(Expr *e, bool missing_var, const MwArg *at) {
    long ln = (long)e->line, cl = (long)e->col;
    char pn[160]; mw_param_text(at, pn, sizeof pn);
    if (missing_var && mw_is_place(e))
        fprintf(stderr, "[E017] Error Ln %li, Col %li: %s is declared `var`, so it takes a reference: lend the place with "
                "`var`\n", ln, cl, pn);
    else if (!at)                                  // a reference binding's initialiser, or `return var e`
        fprintf(stderr, "[E017] Error Ln %li, Col %li: only a place can be lent `var`, and this is a value: a reference "
                "needs a variable, a field or an element to name\n", ln, cl);
    else
        fprintf(stderr, "[E017] Error Ln %li, Col %li: only a place can be lent `var`, and %s: %s is declared `var`, "
                "so it needs a variable, a field or an element to write through\n", ln, cl,
                missing_var ? "this argument is a value" : "this is a value", pn);
    diagnostic_show_line(ln, cl);
    exit(1);
}
static void mw_refuse(Expr *e, const MwArg *at) {
    bool is_var = e->kind == EXPR_MUT;
    Expr *in = is_var ? e->as.mut_expr.expr : e->as.move_expr.expr;
    const char *kw = is_var ? "var" : "mov";
    char what[160];
    if (in && in->kind == EXPR_IDENTIFIER && in->as.identifier_expr.id && in->as.identifier_expr.id->length < 100)
        snprintf(what, sizeof what, "`%s %.*s`", kw, (int)in->as.identifier_expr.id->length,
                 in->as.identifier_expr.id->name);
    else snprintf(what, sizeof what, "this `%s`", kw);
    long ln = (long)e->line, cl = (long)e->col;
    if (at && at->pmode >= 0) {
        const char *declared = at->pmode == MODE_MUTABLE ? "declared `var`"
                             : at->pmode == MODE_OWNED ? "declared `mov`" : "shared (declared without `var` or `mov`)";
        char pn[160]; mw_param_text(at, pn, sizeof pn);
        const char *fix = is_var ? (at->pmode == MODE_OWNED ? "write `mov` to give it the value" : "pass it without `var`")
                                 : (at->pmode == MODE_MUTABLE ? "write `var` to lend it" : "pass it without `mov`: it is only borrowed");
        fprintf(stderr, "[%s] Error Ln %li, Col %li: %s %s, but %s is %s: %s\n", is_var ? "E017" : "E007",
                ln, cl, what, is_var ? "lends a reference" : "gives the value away", pn, declared, fix);
    } else if (is_var && at && at->value_of)
        fprintf(stderr, "[E012] Error Ln %li, Col %li: %s in %s: %s yields a value, not a place; to lend one "
                "of several places, call in each arm\n", ln, cl, what, at->value_of, at->value_of);
    else if (is_var)
        fprintf(stderr, "[E012] Error Ln %li, Col %li: %s lends a reference, but this position needs a value: "
                "write it without `var`\n", ln, cl, what);
    else
        fprintf(stderr, "[E012] Error Ln %li, Col %li: %s gives a value away, but this position only reads "
                "one: write it without `mov`\n", ln, cl, what);
    diagnostic_show_line(ln, cl);
    exit(1);
}

// A `var` parameter's argument: `var p` for a place p, or a call that returns `var T` (a borrow passed
// on). A value there was passed AS the address (hole 35); a case, `try` or `else` is a value too.
static void mw_var_arg(Expr *a, int pm, const MwArg *at) {
    if (pm != MODE_MUTABLE || !a) return;
    if (a->kind == EXPR_MUT || a->kind == EXPR_MOVE) return;   // checked at the EXPR_MUT / EXPR_MOVE
    if (a->kind == EXPR_CALL && a->type && a->type->mode == MODE_MUTABLE) return;
    mw_refuse_nonplace(a, true, at);
}
// `mov` marks a PLACE that is given up (and invalidated). A place passed to a `mov` parameter is
// written `mov p`, whatever the place is: the check above (E007) looked only at named places, so
// `take(a[1])` handed an element over with nothing written. A temporary (a call result, a
// construction, a literal) has nothing to give up: it may be written with or without `mov`, and
// neither is refused here. try/else pass their operand through.
static bool mw_is_mov_place(Expr *e) { return e && e->kind != EXPR_CALL && mw_is_place(e); }
static void mw_mov_arg(Expr *a, int pm, const MwArg *at) {
    if (pm != MODE_OWNED || !a) return;
    while (a && (a->kind == EXPR_TRY || a->kind == EXPR_ELSE))
        a = a->kind == EXPR_TRY ? a->as.try_expr.operand : a->as.else_expr.operand;
    // A value given to a union parameter was put into the union by now (sema_union_coerce): the value is what was written (hole 149).
    { Expr *h = a && a->kind == EXPR_CALL ? a->as.call_expr.callee : NULL, *u = h && h->kind == EXPR_MEMBER ? h->as.member_expr.target : NULL;
      Decl *U = u && u->kind == EXPR_TYPE ? u->decl : NULL;
      if (U && U->kind == DECL_ENUM && U->as.enum_decl.is_union && U->as.enum_decl.variants && h->as.member_expr.member &&
          id_bytes_equal(h->as.member_expr.member, U->as.enum_decl.variants->name) && a->as.call_expr.args) a = a->as.call_expr.args->expr; }
    if (!a || a->kind == EXPR_MOVE || a->kind == EXPR_MUT) return;   // checked at the EXPR_MOVE / EXPR_MUT
    if (!mw_is_mov_place(a)) return;                                 // a temporary: nothing to give up
    long ln = (long)a->line, cl = (long)a->col;
    char pn[160]; mw_param_text(at, pn, sizeof pn);
    fprintf(stderr, "[E007] Error Ln %li, Col %li: %s is declared `mov`, so it takes the value: give the place up with "
            "`mov`\n", ln, cl, pn);
    diagnostic_show_line(ln, cl);
    exit(1);
}
// ★ THE DUTY TO RELEASE GOES ONLY TO A PLACE THAT SAYS `mov` (cd1). `p = malloc(4) as *var u8` ended it without a word:
// the cast made a plain pointer of an owned one, p took it, and nobody released the block. So did every other place that
// keeps what it is given (a variable, a field, a payload, an element, a result), and a number (`g = mov fd as i32`).
// A plain cast of an owner is for reading through and for lending: `look(p as *u8)`, `(p as *var Blk).d[0..4]`. One form
// lets go, and says so: `_ = mov x as T`, inside `unsafe`. This walk knows what takes each value, so it is asked here.
static bool sema_hands_owner_over(Expr *e, bool lends);
static bool sema_union_is_owned(Type *t);
static Type *mw_bare(Type *t) { while (t && t->kind == TYPE_COMPTIME) t = t->element_type; return t; }
static Type *mw_element(Expr *a) { Type *t = mw_bare(a->type); return t && t->kind == TYPE_ARRAY ? t->element_type : NULL; }
static bool mw_owns(Type *t) { t = mw_bare(t); return t && (t->mode == MODE_OWNED || sema_union_is_owned(t)); }
// The owner under the plain casts of e, or NULL. *given: `mov` is written on it, or on a cast of it. An owned slice
// named without `mov` and cast to a plain one is not given: `w = s as u8[]` views s, which still owes, and borrow.h
// follows the view. Nothing follows a raw pointer, so `p = q as *u8` is no such loan.
static Expr *mw_owner_cast_away(Expr *e, bool *given) {
    bool cast = false, slices = true;
    for (;;) {
        while (e && e->kind == EXPR_MOVE) { *given = true; e = e->as.move_expr.expr; }
        if (!e || e->kind != EXPR_CAST || mw_owns(e->as.cast_expr.target_type)) break;
        slices = slices && sema_is_slice(mw_bare(e->as.cast_expr.target_type));
        cast = true; e = e->as.cast_expr.expr;
    }
    if (!cast || !e || !sema_hands_owner_over(e, false)) return NULL;
    bool place = e->kind == EXPR_IDENTIFIER || e->kind == EXPR_MEMBER || e->kind == EXPR_INDEX;
    return place && !*given && slices && sema_is_slice(mw_bare(e->type)) ? NULL : e;
}
// Is e the constructor of a union, `T | none`, written by the front end round a value? One enum serves `*u8 | none` and
// `mov *u8 | none`, so its payload says nothing of the duty: the place that takes the union does.
static bool mw_union_made(Expr *e) {
    Decl *d = e && e->kind == EXPR_CALL && e->as.call_expr.callee ? e->as.call_expr.callee->decl : NULL;
    return d && d->kind == DECL_ENUM && d->as.enum_decl.is_union;
}
// `to`, the type of a place that keeps e, or NULL where e's own type is taken (`p = e`).
enum { MW_KEPT, MW_DISCARDED, MW_IN_UNION };                   // how: a union made for an argument takes even what is only named
static void mw_kept(Expr *e, Type *to, int how) {
    to = mw_bare(to);
    if (!e || mw_owns(to)) return;
    if (mw_union_made(e)) { for (ExprList *a = e->as.call_expr.args; a; a = a->next) mw_kept(a->expr, NULL, how); return; }
    switch (e->kind) {
    case EXPR_ELSE:
        mw_kept(e->as.else_expr.operand, to, how);
        if (!e->as.else_expr.arm_is_return) mw_kept(e->as.else_expr.arm, to, how);
        return;
    case EXPR_MATCH:
        for (ExprMatchCase *c = e->as.match_expr.cases; c; c = c->next) mw_kept(c->body, to, how);
        return;
    default: break;
    }
    bool given = false;
    Expr *o = mw_owner_cast_away(e, &given);
    if (!o || (how == MW_DISCARDED && given && o->kind != EXPR_CALL)) return;
    while (e->kind == EXPR_MOVE) e = e->as.move_expr.expr;
    long ln = (long)(e->line ? e->line : o->line), cl = (long)(e->line ? e->col : o->col);
    char tb[128]; type_describe_written(e->type, tb, sizeof tb);
    // Named without `mov`, it was meant to be read: a loan does that, and a second name does not.
    bool read = !given && (o->kind == EXPR_IDENTIFIER || o->kind == EXPR_MEMBER || o->kind == EXPR_INDEX);
    if (how == MW_DISCARDED)
        fprintf(stderr, "[E012] Error Ln %li, Col %li: nobody would release what this value owns: a discard lets go of it only "
                "when it says `mov`. %s `_ = mov x as %s`, inside `unsafe`.\n", ln, cl,
                o->kind == EXPR_CALL ? "Give the value a name x, then write" : "Write", tb);
    else
        fprintf(stderr, "[E012] Error Ln %li, Col %li: cannot convert a `mov` value to a plain one: nobody would release what it "
                "owns. %s; `as mov %s` keeps the duty; inside `unsafe`, `_ = mov x as %s` lets it go.\n", ln, cl,
                !read ? "Declare what takes it `mov`, or release it" : how == MW_IN_UNION ? "To lend it, declare the parameter without `| none` "
                "and test before the call" : "To read it, cast it where it is lent, `f(x as T)`", tb, tb);
    diagnostic_show_line(ln, cl);
    exit(1);
}
static void mw_call(Expr *e) {
    Expr *callee = e->as.call_expr.callee;
    Decl *cd = callee ? callee->decl : NULL;
    mw_expr(callee, MW_VALUE, NULL);
    // A constructor (a struct's, or a variant's): its arguments initialise fields, which take `mov`.
    // A field declared `var` takes `var` too, so that its own refusal (E126, a borrow in a field is
    // not supported) is the one reported.
    if (cd && (cd->kind == DECL_STRUCT || cd->kind == DECL_ENUM)) {
        DeclList *fl = cd->kind == DECL_STRUCT ? cd->as.struct_decl.fields : NULL;
        if (cd->kind == DECL_ENUM && callee->kind == EXPR_MEMBER) {
            Variant *v = lookup_adt_variant(&cd->as.enum_decl, callee->as.member_expr.member);
            fl = v ? v->fields : NULL;
        }
        for (ExprList *a = e->as.call_expr.args; a; a = a->next) {
            while (fl && (!fl->decl || fl->decl->kind != DECL_VARIABLE)) fl = fl->next;
            Type *ft = fl ? fl->decl->as.variable_decl.type : NULL;
            mw_expr(a->expr, MW_MOV | (ft && ft->mode == MODE_MUTABLE ? MW_VAR : 0), NULL);
            if (ft && !mw_union_made(e)) mw_kept(a->expr, ft, MW_KEPT);
            if (fl) fl = fl->next;
        }
        return;
    }
    Decl *fn = (cd && (cd->kind == DECL_FUNCTION || cd->kind == DECL_EXTERN_FUNCTION)) ? cd : NULL;
    if (!fn && callee && callee->kind == EXPR_IDENTIFIER && callee->as.identifier_expr.id &&
        !(callee->type && callee->type->kind == TYPE_FUNC)) {
        Id *cid = callee->as.identifier_expr.id;
        char buf[256]; int n = cid->length < 255 ? (int)cid->length : 255;
        memcpy(buf, cid->name, (size_t)n); buf[n] = '\0';
        fn = find_function_decl_by_mangled_or_raw(buf);
        if (fn && fn->kind != DECL_FUNCTION && fn->kind != DECL_EXTERN_FUNCTION) fn = NULL;
    }
    Id *cname = callee && callee->kind == EXPR_IDENTIFIER ? callee->as.identifier_expr.id : NULL;
    if (fn) {
        DeclList *p = fn->as.function_decl.params;
        int k = 0;
        for (ExprList *a = e->as.call_expr.args; a; a = a->next, k++) {
            Type *pt = !p || !p->decl ? NULL : p->decl->kind == DECL_DESTRUCT ? p->decl->as.destruct_decl.type
                                                                          : p->decl->as.variable_decl.type;
            if (!p) { mw_expr(a->expr, MW_VALUE, NULL); continue; }      // a C variadic's extra argument
            int pm = pt ? (int)pt->mode : (int)MODE_SHARED;
            Id *pname = p->decl && p->decl->kind == DECL_VARIABLE ? p->decl->as.variable_decl.name : NULL;
            MwArg at = { pname, fn->as.function_decl.name ? fn->as.function_decl.name : cname, pm, k, NULL, false };
            mw_var_arg(a->expr, pm, &at);
            mw_mov_arg(a->expr, pm, &at);
            if (mw_union_made(a->expr)) mw_kept(a->expr, pt, MW_IN_UNION);
            mw_expr(a->expr, pm == MODE_MUTABLE ? MW_VAR : pm == MODE_OWNED ? MW_MOV : MW_VALUE, &at);
            p = p->next;
        }
        return;
    }
    Type *ft = callee ? callee->type : NULL;
    while (ft && ft->kind == TYPE_COMPTIME) ft = ft->element_type;
    if (ft && ft->kind == TYPE_FUNC) {                       // through a function pointer: its modes (fp2)
        TypeList *p = ft->func_params;
        int k = 0;
        for (ExprList *a = e->as.call_expr.args; a; a = a->next, k++) {
            if (!p) { mw_expr(a->expr, MW_VALUE, NULL); continue; }
            int pm = p->type ? (int)p->type->mode : (int)MODE_SHARED;
            MwArg at = { NULL, cname, pm, k, NULL, true };
            mw_var_arg(a->expr, pm, &at);
            mw_mov_arg(a->expr, pm, &at);
            if (mw_union_made(a->expr)) mw_kept(a->expr, p->type, MW_IN_UNION);
            mw_expr(a->expr, pm == MODE_MUTABLE ? MW_VAR : pm == MODE_OWNED ? MW_MOV : MW_VALUE, &at);
            p = p->next;
        }
        return;
    }
    // No declaration to read modes from: every argument is a value.
    int k = 0;
    for (ExprList *a = e->as.call_expr.args; a; a = a->next, k++) {
        MwArg at = { NULL, cname, -1, k, NULL, false };
        mw_expr(a->expr, MW_VALUE, &at);
    }
}

static void mw_expr(Expr *e, int ok, const MwArg *at) {
    if (!e) return;
    switch (e->kind) {
    case EXPR_MUT:
        if (!(ok & MW_VAR)) mw_refuse(e, at);
        if (!mw_is_place(e->as.mut_expr.expr)) mw_refuse_nonplace(e, false, at);
        if (e->as.mut_expr.expr->kind == EXPR_CALL) {         // `var at(var p)`: E100 from lowering before (vb1)
            fprintf(stderr, "[E017] Error Ln %li, Col %li: this call returns a `var` reference already: write it "
                    "without `var`\n", (long)e->line, (long)e->col);
            diagnostic_show_line(e->line, e->col);
            exit(1);
        }
        mw_expr(e->as.mut_expr.expr, MW_VALUE, NULL); break;
    case EXPR_MOVE:
        if (!(ok & MW_MOV)) mw_refuse(e, at);
        mw_expr(e->as.move_expr.expr, MW_VALUE, NULL); break;
    case EXPR_CALL: {
        // ★ A `var T` RESULT USED AS A VALUE IS READ THROUGH (rv1). Such a call yields the
        // ADDRESS, and only a reference position keeps it (a `var` argument, a reference binding,
        // `return` from a `var T` function, a member's or element's base). Anywhere else the
        // conversion to T was silent (types_compatible matches across modes) and the address was
        // used as the value: `var y Small = get(var c)` then `t[y]`, `peek(get(var c))`,
        // `get(var c) +% 1` (hole 34). Marked here, the one place that knows the position, and
        // loaded by lowering (ir_lower_expr). A slice, array or pointer travels as its data
        // pointer already, so there is nothing to read through.
        Type *rt = e->type;
        while (rt && rt->kind == TYPE_COMPTIME) rt = rt->element_type;
        if (rt && rt->mode == MODE_MUTABLE && !(ok & (MW_VAR | MW_REF)) &&
            rt->kind != TYPE_SLICE && rt->kind != TYPE_ARRAY && rt->kind != TYPE_POINTER)
            e->load_ref = true;
        mw_call(e);
        break;
    }
    case EXPR_BINARY: mw_expr(e->as.binary_expr.left, MW_VALUE, NULL);
                      mw_expr(e->as.binary_expr.right, MW_VALUE, NULL); break;
    case EXPR_UNARY:  mw_expr(e->as.unary_expr.right, MW_VALUE, NULL); break;
    case EXPR_MEMBER: mw_expr(e->as.member_expr.target, MW_REF, NULL); break;
    case EXPR_INDEX:  mw_expr(e->as.index_expr.target, MW_REF, NULL);
                      mw_expr(e->as.index_expr.index, MW_VALUE, NULL); break;
    case EXPR_RANGE:  mw_expr(e->as.range_expr.start, MW_VALUE, NULL);
                      mw_expr(e->as.range_expr.end, MW_VALUE, NULL); break;
    // A cast keeps a `mov`: `libc_free(mov ptr as *void)` gives ptr up and converts it (std.mem).
    case EXPR_CAST:   mw_expr(e->as.cast_expr.expr, ok & MW_MOV, NULL); break;
    case EXPR_ADDR:   mw_expr(e->as.addr_expr.expr, MW_VALUE, NULL); break;
    case EXPR_DEREF:  mw_expr(e->as.deref_expr.expr, MW_VALUE, NULL); break;
    case EXPR_TRY: {  MwArg v = { NULL, NULL, -1, 0, "a `try`", false };
                      mw_expr(e->as.try_expr.operand, ok & ~MW_VAR, &v); break; }
    case EXPR_ELSE: { MwArg v = { NULL, NULL, -1, 0, "an `else`", false };
                      mw_expr(e->as.else_expr.operand, ok & ~MW_VAR, &v);
                      if (e->as.else_expr.arm_is_return)         // a returned value, not this expression's
                          mw_returned(e->as.else_expr.arm, (long)e->line, (long)e->col);
                      else mw_expr(e->as.else_expr.arm, ok & ~MW_VAR, &v);
                      break; }
    case EXPR_BUILTIN:
        mw_expr(e->as.builtin_expr.arg, MW_VALUE, NULL);
        mw_expr(e->as.builtin_expr.arg2, MW_VALUE, NULL);
        mw_expr(e->as.builtin_expr.arg3, MW_VALUE, NULL); break;
    // An element initialises its slot, as a constructor's argument does: it takes `mov` (`[mov x]`).
    case EXPR_ARRAY_LITERAL:
        for (ExprList *el = e->as.array_literal_expr.elements; el; el = el->next) { mw_expr(el->expr, MW_MOV, NULL); mw_kept(el->expr, mw_element(e), MW_KEPT); }
        break;
    case EXPR_ARRAY_COMPREHENSION:
        mw_expr(e->as.array_comprehension_expr.range, MW_VALUE, NULL);
        mw_expr(e->as.array_comprehension_expr.body, MW_MOV, NULL);
        mw_kept(e->as.array_comprehension_expr.body, mw_element(e), MW_KEPT); break;
    case EXPR_FORALL:
        mw_expr(e->as.forall_expr.range, MW_VALUE, NULL);
        mw_expr(e->as.forall_expr.body, MW_VALUE, NULL); break;
    case EXPR_ANON_STRUCT:                                 // a construction: its fields take `mov`
        for (DeclList *f = e->as.anon_struct_expr.fields; f; f = f->next)
            if (f->decl && f->decl->kind == DECL_VARIABLE) {
                mw_expr(f->decl->as.variable_decl.init, MW_MOV, NULL);
                mw_kept(f->decl->as.variable_decl.init, f->decl->as.variable_decl.type, MW_KEPT);
            }
        break;
    case EXPR_MATCH:
        mw_expr(e->as.match_expr.value, MW_VALUE, NULL);
        { MwArg v = { NULL, NULL, -1, 0, "a case expression", false };
          for (ExprMatchCase *c = e->as.match_expr.cases; c; c = c->next) mw_expr(c->body, ok & ~MW_VAR, &v); }
        break;
    case EXPR_IDENTIFIER: case EXPR_LITERAL: case EXPR_STRING: case EXPR_CHAR: case EXPR_FLOAT_LITERAL:
    case EXPR_TYPE: case EXPR_ANON_ENUM:
        break;
    }
}

static void mw_stmt(Stmt *s) {
    if (!s) return;
    switch (s->kind) {
    case STMT_VAR: {
        Type *bt = s->as.var_stmt.type;
        mw_expr(s->as.var_stmt.expr, MW_MOV | (bt && bt->mode == MODE_MUTABLE ? MW_VAR : 0), NULL);
        mw_expr(s->as.var_stmt.in_expr, MW_VALUE, NULL);
        Id *bn = s->as.var_stmt.name;                          // a discard has a name of its own, `_$1` (id_bound)
        mw_kept(s->as.var_stmt.expr, bt, bn && bn->length > 2 && bn->name[0] == '_' && bn->name[1] == '$' ? MW_DISCARDED : MW_KEPT);
        break;
    }
    case STMT_ASSIGN: mw_expr(s->as.assign_stmt.target, MW_VALUE, NULL);
                      mw_expr(s->as.assign_stmt.expr, MW_MOV, NULL);
                      mw_kept(s->as.assign_stmt.expr, s->as.assign_stmt.target ? s->as.assign_stmt.target->type : NULL, MW_KEPT);
                      break;
    case STMT_EXPR:   mw_expr(s->as.expr_stmt.expr, MW_VALUE, NULL); break;
    case STMT_RETURN:
        mw_returned(s->as.return_stmt.value, (long)s->line, (long)s->col);
        break;
    case STMT_IF:     mw_expr(s->as.if_stmt.cond, MW_VALUE, NULL);
                      mw_list(s->as.if_stmt.then_body); mw_list(s->as.if_stmt.else_branch); break;
    case STMT_FOR:    mw_expr(s->as.for_stmt.iterable, MW_VALUE, NULL);
                      for (ExprList *i = s->as.for_stmt.invariants; i; i = i->next) mw_expr(i->expr, MW_VALUE, NULL);
                      mw_list(s->as.for_stmt.body); break;
    case STMT_WHILE:  mw_expr(s->as.while_stmt.cond, MW_VALUE, NULL);
                      for (ExprList *i = s->as.while_stmt.invariants; i; i = i->next) mw_expr(i->expr, MW_VALUE, NULL);
                      mw_list(s->as.while_stmt.body); break;
    case STMT_MATCH:
        mw_expr(s->as.match_stmt.value, MW_VALUE, NULL);
        for (StmtMatchCase *c = s->as.match_stmt.cases; c; c = c->next) mw_list(c->body);
        break;
    case STMT_UNSAFE: mw_list(s->as.unsafe_stmt.body); break;
    case STMT_DEFER:  mw_stmt(s->as.defer_stmt.stmt); break;
    case STMT_ASSERT: mw_expr(s->as.assert_stmt.cond, MW_VALUE, NULL); break;
    case STMT_COMPTIME_IF:                                   // only the branch that was taken is code
        if (!s->as.comptime_if_stmt.evaluated || s->as.comptime_if_stmt.is_taken) mw_list(s->as.comptime_if_stmt.then_body);
        if (!s->as.comptime_if_stmt.evaluated || !s->as.comptime_if_stmt.is_taken) mw_list(s->as.comptime_if_stmt.else_branch);
        break;
    case STMT_CONTINUE: case STMT_BREAK: case STMT_MATCH_CASE: case STMT_USE:
        break;
    }
}

static void mw_returned(Expr *v, long line, long col) {
    mw_expr(v, MW_MOV | (mw_ret_type && mw_ret_type->mode == MODE_MUTABLE ? MW_VAR : 0), NULL);
    mw_check_return(v, line, col, mw_ret_type);
    mw_kept(v, mw_ret_type, MW_KEPT);
}

static void sema_check_call_spelling(Decl *d) {
    if (!d || (d->kind != DECL_FUNCTION)) return;
    mw_ret_type = d->as.function_decl.return_type;
    mw_list(d->as.function_decl.body);
    mw_ret_type = NULL;
}


// The front end's per-function hook. It used to be a 2,000-line ownership pass with the spelling
// walk bolted on the front under a suppression flag; the pass is gone, the flag is gone (2026-09-26,
// with the rest of the legacy analysis half), and the walk is all that is left.
static void sema_check_function_linearity(Decl *d) { sema_check_call_spelling(d); }


#endif // SEMA_OWNERSHIP_SPELLING_H
