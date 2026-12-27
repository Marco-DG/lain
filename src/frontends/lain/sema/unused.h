#ifndef LAIN_SEMA_UNUSED_H
#define LAIN_SEMA_UNUSED_H
// unused.h — the front end's two WARNINGS. Neither stops the compile.
//   W001  a name is never read:   `totl = total + i` declares a new name, and nothing reads it
//   W002  a `var` never changes:  it could be declared without `var`
// A name that begins with `_` is never read on purpose: W001 does not report it.
//
// It runs where undeclared.h runs, after resolution, monomorphization and UFCS, on the same finished
// AST, so a method call on a `var` receiver is already `method(var x, …)` here. Its walk is a copy of
// undeclared.h's, with a scope stack: a name is declared once in its scope and never shadowed
// (spec 6), so a name in a block means the innermost entry of that name.
//
// THE SIDE IT ERRS ON is silence: where a use could also be a read or a change through another
// name — `var x` passed on, `&x`, a slice `x[a..b]`, a write through `x.f` or `x[i]` (x may be a
// view or a pointer) — it counts as both a read and a change. A missed warning costs nothing; a
// wrong one teaches people to ignore the rest.
//
// A REFERENCE BINDING is a view of another place: `var x = var p.x`, a reborrow `var r2 = var r`, or
// `var r = f(var d)` where f returns `var T`. A write through it reaches the place, so for W001 a
// write counts as a use, and W002 never applies (its `var` is the reference form, not a request to
// change a copy). `var w = d` with `d` a `var` parameter is a COPY and stays an ordinary local.
#include "../ast.h"
#include <stdio.h>
#include <stdlib.h>

typedef enum { UN_LOCAL, UN_PARAM, UN_LOOP, UN_BINDING, UN_QUIET } UnKind;
typedef struct {
    const char *name; int len; long line, col;
    UnKind kind; bool is_var, read, changed;
    bool aggr;      // an array or slice: a call or a view may write its elements
    bool has_init;  // `var x i32` with no value is set later: W002 does not apply
    bool ref;       // a reference binding (see the header): a write through it is a use
} UnEntry;
static UnEntry un_st[2048];
static int un_n = 0;
static const char *un_file = NULL;
static int un_warned = 0;
// One report per source position: a generic function's instances share their template's lines.
static long un_seen[4096][3];
static int un_seen_n = 0;
// LAIN_WARN_ALL=1 also reports parameters, loop names and pattern bindings (measured, not on).
static bool un_all = false;

// REPORTS ARE PRINTED IN SOURCE ORDER (wn2). A scope reports its names when it closes, so a name in
// an inner block was printed before an outer name declared above it (window_cursor_broken: Ln 23,
// then Ln 22). Each report is kept, and the pass prints them sorted by line and column when it
// ends. Names point into the AST, which outlives the pass.
typedef struct {
    int code; long line, col; int seq;
    const char *name; int len;
    const char *near; int near_len;   // W001's hint: the `var` it may have been meant to change
    const char *what;                 // W001: "parameter ", "loop name ", "binding " or ""
    bool param;                       // W002 on a parameter
} UnReport;
static UnReport un_rep[4096];
static int un_rep_n = 0;
static void un_print(const UnReport *r) {
    if (r->code == 1 && r->near)
        fprintf(stderr, "[W001] Warning Ln %li, Col %li: '%.*s' is never read: did you mean to change '%.*s'?\n",
                r->line, r->col, r->len, r->name, r->near_len, r->near);
    else if (r->code == 1)
        fprintf(stderr, "[W001] Warning Ln %li, Col %li: %s'%.*s' is never read.\n",
                r->line, r->col, r->what, r->len, r->name);
    else if (r->param)
        fprintf(stderr, "[W002] Warning Ln %li, Col %li: parameter '%.*s' is `var` but never changes: take it without `var`.\n",
                r->line, r->col, r->len, r->name);
    else
        fprintf(stderr, "[W002] Warning Ln %li, Col %li: '%.*s' never changes: declare it without `var`.\n",
                r->line, r->col, r->len, r->name);
    if (un_file) fprintf(stderr, "  --> %s:%li:%li\n", un_file, r->line, r->col);
}
static void un_note(UnReport r) {
    un_warned++;
    if (un_rep_n < 4096) { r.seq = un_rep_n; un_rep[un_rep_n++] = r; }
    else un_print(&r);                // past the store's size: printed at once, out of order, not lost
}
static int un_rep_cmp(const void *a, const void *b) {
    const UnReport *x = a, *y = b;
    if (x->line != y->line) return x->line < y->line ? -1 : 1;
    if (x->col != y->col) return x->col < y->col ? -1 : 1;
    if (x->code != y->code) return x->code - y->code;
    return x->seq - y->seq;
}
static void un_flush(void) {
    qsort(un_rep, (size_t)un_rep_n, sizeof un_rep[0], un_rep_cmp);
    for (int i = 0; i < un_rep_n; i++) un_print(&un_rep[i]);
    un_rep_n = 0;
}

static UnEntry *un_find(const char *name, int len) {
    for (int i = un_n - 1; i >= 0; i--)
        if (un_st[i].len == len && strncmp(un_st[i].name, name, (size_t)len) == 0) return &un_st[i];
    return NULL;
}
static UnEntry *un_push(Id *id, long line, long col, UnKind kind, bool is_var) {
    if (!id || un_n >= 2048) return NULL;
    UnEntry *e = &un_st[un_n++];
    e->name = id->name; e->len = (int)id->length; e->line = line; e->col = col;
    e->kind = kind; e->is_var = is_var; e->read = false; e->changed = false;
    e->aggr = false; e->has_init = true; e->ref = false;
    return e;
}
static bool un_is_aggr(Type *t) { return t && (t->kind == TYPE_ARRAY || t->kind == TYPE_SLICE); }
static int un_edits(const char *a, int la, const char *b, int lb) {
    if (la > 63 || lb > 63) return 99;
    int d[64][64];
    for (int i = 0; i <= la; i++) d[i][0] = i;
    for (int j = 0; j <= lb; j++) d[0][j] = j;
    for (int i = 1; i <= la; i++)
        for (int j = 1; j <= lb; j++) {
            int c = d[i-1][j-1] + (a[i-1] != b[j-1]);
            if (d[i-1][j] + 1 < c) c = d[i-1][j] + 1;
            if (d[i][j-1] + 1 < c) c = d[i][j-1] + 1;
            d[i][j] = c;
        }
    return d[la][lb];
}
static bool un_once(int code, long line, long col) {
    for (int i = 0; i < un_seen_n; i++)
        if (un_seen[i][0] == code && un_seen[i][1] == line && un_seen[i][2] == col) return false;
    if (un_seen_n < 4096) { un_seen[un_seen_n][0] = code; un_seen[un_seen_n][1] = line; un_seen[un_seen_n][2] = col; un_seen_n++; }
    return true;
}
// Report the entries from `mark` up and drop them: their scope ends here.
static void un_pop(int mark) {
    for (int i = mark; i < un_n; i++) {
        UnEntry *e = &un_st[i];
        if (e->line <= 0 || e->kind == UN_QUIET) continue;
        bool reported = e->kind == UN_LOCAL || un_all;
        bool w1 = false;
        bool used = e->read || (e->ref && e->changed);   // a write through a reference reaches its place
        if (!used && e->name[0] != '_' && reported && un_once(1, e->line, e->col)) {
            w1 = true;
            // the near `var` it may have been meant to change: `totl = total + i`
            const UnEntry *near = NULL; int best = 3;
            for (int j = 0; j < un_n; j++) {
                if (j == i || !un_st[j].is_var || un_st[j].line > e->line) continue;
                int k = un_edits(e->name, e->len, un_st[j].name, un_st[j].len);
                if (k < best && 2 * k < e->len) { best = k; near = &un_st[j]; }
            }
            UnReport r = {0};
            r.code = 1; r.line = e->line; r.col = e->col; r.name = e->name; r.len = e->len;
            r.what = e->kind == UN_PARAM ? "parameter " : e->kind == UN_LOOP ? "loop name " :
                     e->kind == UN_BINDING ? "binding " : "";
            if (near && e->kind == UN_LOCAL) { r.near = near->name; r.near_len = near->len; }
            un_note(r);
        }
        bool discard = e->len >= 2 && e->name[0] == '_' && e->name[1] == '$';      // a `var _ T` parameter (ds1)
        if (!w1 && !discard && e->is_var && e->has_init && !e->ref && !e->changed && (e->kind == UN_LOCAL || un_all) &&
            un_once(2, e->line, e->col)) {
            UnReport r = {0};
            r.code = 2; r.line = e->line; r.col = e->col; r.name = e->name; r.len = e->len;
            r.param = e->kind == UN_PARAM;
            un_note(r);
        }
    }
    un_n = mark;
}

static void un_expr(Expr *e);
static void un_stmt_list(StmtList *l);
static void un_exprs(ExprList *l) { for (; l; l = l->next) un_expr(l->expr); }

static void un_read(Expr *id) {
    if (!id || id->kind != EXPR_IDENTIFIER) return;
    UnEntry *u = un_find(id->as.identifier_expr.id->name, (int)id->as.identifier_expr.id->length);
    if (u) u->read = true;
}
// The name a place expression is rooted at: `x`, `x.f`, `x[i]`, `*x`, `x.f[i].g`.
static Expr *un_root(Expr *t) {
    while (t) {
        switch (t->kind) {
            case EXPR_IDENTIFIER: return t;
            case EXPR_MEMBER: t = t->as.member_expr.target; break;
            case EXPR_INDEX:  t = t->as.index_expr.target; break;
            case EXPR_DEREF:  t = t->as.deref_expr.expr; break;
            case EXPR_MUT:    t = t->as.mut_expr.expr; break;
            default: return NULL;
        }
    }
    return NULL;
}
// A use that may change the name, or change what it refers to: it is a read AND a change.
static void un_touch(Expr *place) {
    Expr *r = un_root(place);
    if (!r) return;
    UnEntry *u = un_find(r->as.identifier_expr.id->name, (int)r->as.identifier_expr.id->length);
    if (u) { u->read = true; u->changed = true; }
}
static void un_touch_aggr(Expr *a) {
    Expr *r = un_root(a);
    if (!r) return;
    UnEntry *u = un_find(r->as.identifier_expr.id->name, (int)r->as.identifier_expr.id->length);
    if (u && (u->aggr || un_is_aggr(a->type))) { u->read = true; u->changed = true; }
}
static void un_type(Type *t) {
    for (; t; t = t->element_type) un_expr(t->size_expr);
}
static void un_pattern_bindings(Expr *p, long line, long col) {
    if (!p || p->kind != EXPR_CALL) return;
    for (ExprList *a = p->as.call_expr.args; a; a = a->next) {
        if (!a->expr) continue;
        if (a->expr->kind == EXPR_IDENTIFIER)
            un_push(a->expr->as.identifier_expr.id, a->expr->line ? a->expr->line : line,
                    a->expr->line ? a->expr->col : col, UN_BINDING, false);
        else un_pattern_bindings(a->expr, line, col);
    }
}
static void un_pattern(Expr *p) {
    if (!p) return;
    if (p->kind == EXPR_IDENTIFIER) { un_read(p); return; }   // a constant compared against
    if (p->kind == EXPR_CALL || p->kind == EXPR_MEMBER) return;
    un_expr(p);
}

static void un_expr(Expr *e) {
    if (!e) return;
    switch (e->kind) {
        case EXPR_IDENTIFIER: un_read(e); break;
        case EXPR_BINARY: un_expr(e->as.binary_expr.left); un_expr(e->as.binary_expr.right); break;
        case EXPR_UNARY:  un_expr(e->as.unary_expr.right); break;
        case EXPR_MEMBER: un_expr(e->as.member_expr.target); break;
        case EXPR_CALL:
            un_expr(e->as.call_expr.callee);
            un_exprs(e->as.call_expr.args);
            for (ExprList *a = e->as.call_expr.args; a; a = a->next) un_touch_aggr(a->expr);
            break;
        case EXPR_INDEX:
            un_expr(e->as.index_expr.target); un_expr(e->as.index_expr.index);
            if (e->as.index_expr.index && e->as.index_expr.index->kind == EXPR_RANGE)
                un_touch(e->as.index_expr.target);           // a view of it may write it
            break;
        case EXPR_RANGE: un_expr(e->as.range_expr.start); un_expr(e->as.range_expr.end); break;
        case EXPR_MOVE:  un_expr(e->as.move_expr.expr); break;
        case EXPR_MUT:   un_expr(e->as.mut_expr.expr); un_touch(e->as.mut_expr.expr); break;
        case EXPR_CAST:  un_expr(e->as.cast_expr.expr); break;
        case EXPR_ADDR:  un_expr(e->as.addr_expr.expr); un_touch(e->as.addr_expr.expr); break;
        case EXPR_DEREF: un_expr(e->as.deref_expr.expr); break;
        case EXPR_TRY:   un_expr(e->as.try_expr.operand); break;
        case EXPR_ELSE:  un_expr(e->as.else_expr.operand); un_expr(e->as.else_expr.arm); break;
        case EXPR_BUILTIN:
            un_expr(e->as.builtin_expr.arg); un_expr(e->as.builtin_expr.arg2); un_expr(e->as.builtin_expr.arg3);
            un_touch_aggr(e->as.builtin_expr.arg);           // `@store(buf, 0, v)` writes buf
            un_touch_aggr(e->as.builtin_expr.arg2); un_touch_aggr(e->as.builtin_expr.arg3);
            break;
        case EXPR_ARRAY_LITERAL: un_exprs(e->as.array_literal_expr.elements); break;
        case EXPR_ARRAY_COMPREHENSION: {
            int m = un_n;
            un_expr(e->as.array_comprehension_expr.range);
            un_push(e->as.array_comprehension_expr.idx, e->line, e->col, UN_QUIET, false);
            un_expr(e->as.array_comprehension_expr.body);
            un_pop(m);
            break;
        }
        case EXPR_FORALL: {
            int m = un_n;
            un_expr(e->as.forall_expr.range);
            un_push(e->as.forall_expr.var, e->line, e->col, UN_QUIET, false);
            un_expr(e->as.forall_expr.body);
            un_pop(m);
            break;
        }
        case EXPR_ANON_STRUCT:
            for (DeclList *f = e->as.anon_struct_expr.fields; f; f = f->next)
                if (f->decl && f->decl->kind == DECL_VARIABLE) un_expr(f->decl->as.variable_decl.init);
            break;
        case EXPR_MATCH:
            un_expr(e->as.match_expr.value);
            for (ExprMatchCase *c = e->as.match_expr.cases; c; c = c->next) {
                int m = un_n;
                for (ExprList *p = c->patterns; p; p = p->next) un_pattern(p->expr);
                if (c->patterns) un_pattern_bindings(c->patterns->expr, e->line, e->col);
                un_expr(c->body);
                un_pop(m);
            }
            break;
        default: break;
    }
}

static void un_block(StmtList *l) { int m = un_n; un_stmt_list(l); un_pop(m); }

static void un_stmt(Stmt *s) {
    if (!s) return;
    switch (s->kind) {
        case STMT_VAR:
            un_type(s->as.var_stmt.type);
            un_expr(s->as.var_stmt.expr);
            un_expr(s->as.var_stmt.in_expr);
        {
            Expr *init = s->as.var_stmt.expr;
            bool aggr = un_is_aggr(s->as.var_stmt.type) || (init && un_is_aggr(init->type));
            if (aggr && init) un_touch_aggr(init);           // `var s u8[] = big`: s writes big
            UnEntry *u = un_push(s->as.var_stmt.name, (long)s->line, (long)s->col, UN_LOCAL,
                                 s->as.var_stmt.is_mutable);
            if (u) {
                u->aggr = aggr; u->has_init = init != NULL;
                // `var x = var p.x`, `var r2 = var r`, and a call returning `var T` (its type's mode;
                // a plain `var w = d` over a `var` parameter has that mode too, but it is a copy)
                u->ref = init && (init->kind == EXPR_MUT ||
                                  (init->kind == EXPR_CALL && init->type && init->type->mode == MODE_MUTABLE));
            }
            break;
        }
        case STMT_ASSIGN: {
            Expr *t = s->as.assign_stmt.target;
            if (t && t->kind == EXPR_IDENTIFIER) {
                UnEntry *u = un_find(t->as.identifier_expr.id->name, (int)t->as.identifier_expr.id->length);
                if (u) u->changed = true;                    // a write, not a read
            } else { un_expr(t); un_touch(t); }
            un_expr(s->as.assign_stmt.expr);
            break;
        }
        case STMT_EXPR:   un_expr(s->as.expr_stmt.expr); break;
        case STMT_RETURN: un_expr(s->as.return_stmt.value); break;
        case STMT_ASSERT: un_expr(s->as.assert_stmt.cond); break;
        case STMT_DEFER:  un_stmt(s->as.defer_stmt.stmt); break;
        case STMT_UNSAFE: un_block(s->as.unsafe_stmt.body); break;
        case STMT_IF:
            un_expr(s->as.if_stmt.cond);
            un_block(s->as.if_stmt.then_body);
            un_block(s->as.if_stmt.else_branch);
            break;
        case STMT_WHILE:
            un_expr(s->as.while_stmt.cond);
            if (s->as.while_stmt.measure_written) un_expr(s->as.while_stmt.measure);
            un_exprs(s->as.while_stmt.invariants);
            un_block(s->as.while_stmt.body);
            break;
        case STMT_FOR: {
            int m = un_n;
            un_expr(s->as.for_stmt.iterable);
            un_push(s->as.for_stmt.index_name, (long)s->line, (long)s->col, UN_LOOP, false);
            un_push(s->as.for_stmt.value_name, (long)s->line, (long)s->col, UN_LOOP, false);
            un_exprs(s->as.for_stmt.invariants);
            un_block(s->as.for_stmt.body);
            un_pop(m);
            break;
        }
        case STMT_MATCH:
            un_expr(s->as.match_stmt.value);
            for (StmtMatchCase *c = s->as.match_stmt.cases; c; c = c->next) {
                int m = un_n;
                for (ExprList *p = c->patterns; p; p = p->next) un_pattern(p->expr);
                if (c->patterns) un_pattern_bindings(c->patterns->expr, (long)s->line, (long)s->col);
                un_stmt_list(c->body);
                un_pop(m);
            }
            break;
        case STMT_COMPTIME_IF:
            // both branches: a name read only in the branch this target does not take is still read
            un_block(s->as.comptime_if_stmt.then_body);
            un_block(s->as.comptime_if_stmt.else_branch);
            break;
        default: break;
    }
}
static void un_stmt_list(StmtList *l) { for (; l; l = l->next) un_stmt(l->stmt); }

// The program's own functions only: an imported module's warnings belong to its own compile.
static void sema_warn_unused(DeclList *decls, const char *modname, const char *file) {
    un_file = file; un_warned = 0; un_n = 0; un_seen_n = 0; un_rep_n = 0;
    const char *all = getenv("LAIN_WARN_ALL");
    un_all = all && all[0] == '1';
    for (DeclList *dl = decls; dl; dl = dl->next) {
        Decl *d = dl->decl;
        if (!d || d->kind != DECL_FUNCTION || decl_is_generic_template(d)) continue;
        if (d->defining_module && modname && strcmp(d->defining_module, modname) != 0) continue;
        DeclFunction *f = &d->as.function_decl;
        if (f->is_extern || !f->body) continue;
        int m = un_n;
        for (DeclList *p = f->params; p; p = p->next) {
            if (!p->decl || p->decl->kind != DECL_VARIABLE) continue;
            DeclVariable *v = &p->decl->as.variable_decl;
            bool is_var = v->type && v->type->mode == MODE_MUTABLE;
            UnEntry *u = un_push(v->name, (long)p->decl->line, (long)p->decl->col, UN_PARAM, is_var);
            if (u) u->aggr = un_is_aggr(v->type);
        }
        // a parameter's own refinement (`x i32 >= 0`) is not a read of it; another's is
        int k = m;
        for (DeclList *p = f->params; p; p = p->next) {
            if (!p->decl || p->decl->kind != DECL_VARIABLE) continue;
            DeclVariable *v = &p->decl->as.variable_decl;
            UnEntry *self = (v->name && k < un_n) ? &un_st[k++] : NULL;
            bool was = self ? self->read : false;
            un_type(v->type);
            un_exprs(v->constraints);
            if (self) self->read = was;
        }
        un_exprs(f->pre_contracts);
        un_exprs(f->post_contracts);
        un_exprs(f->return_constraints);
        un_type(f->return_type);
        if (f->ret_borrow_of) { UnEntry *u = un_find(f->ret_borrow_of->name, (int)f->ret_borrow_of->length); if (u) u->read = true; }
        if (f->decreasing_written) un_expr(f->decreasing_measure);
        un_stmt_list(f->body);
        un_pop(m);
    }
    un_flush();
}

#endif // LAIN_SEMA_UNUSED_H
