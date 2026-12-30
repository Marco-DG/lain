#ifndef LAIN_NAMES_H
#define LAIN_NAMES_H
// names.h - a name two modules define is two names.
//
// The modules of a program become ONE list of declarations, and every pass finds a declaration, a type
// or a function by its name in that list. So two modules could not both define `File`: importing
// `{put}` from a module that also has a `File`, a `[private]` helper or a C `read` took those names away
// from the program that imported it (E013).
//
// module.h loads the program, and looks for names defined in more than one module. There are none in
// almost every program, and then nothing here runs. Otherwise the program is read again with a map: in
// module M, the word N is the name `M__N` wherever it names something of M, or something M imported
// under that name. The word changes for the whole module, its locals included, so what refers to what
// inside the module stays as written. What is read from OUTSIDE through a value keeps its spelling: a
// field, a variant, a label, an attribute, an import list. The main module's own names stay as they are.
//
// A place this missed would look for `N` and find no declaration it may see, which is an error (E105,
// E106): it cannot find another module's N in silence.
#include "ast.h"

typedef struct { const char *module, *name; isize len; const char *as; bool hidden; } NameEntry;   // hidden: [private]
typedef struct { const char *module, *qual; isize len; const char *target; } NameQual;
typedef struct { const char *module, *name; isize len, line, col; } NameUse;
static struct {
    bool on;
    const char *module;                 // the module being parsed
    NameEntry *def;  int ndef,  cdef;   // `name`, defined by `module`, is spelled `as`
    NameEntry *view; int nview, cview;  // `name`, written in `module`, is spelled `as`
    NameQual  *qual; int nqual, cqual;  // `qual.`, written in `module`, is module `target`
    NameUse   *own;  int nown,  cown;   // field names the current function's parameters take apart: locals of it
    NameUse   *type; int ntype, ctype;  // the unqualified type names written, and where
    NameUse   *tpar; int ntpar, ctpar;  // the type parameters declared
} names;

static void *names_grow(void *p, int n, int *cap, size_t size) {
    if (n < *cap) return p;
    *cap = *cap ? 2 * *cap : 32;
    p = realloc(p, (size_t)*cap * size);
    if (!p) { fprintf(stderr, "lain: out of memory\n"); exit(1); }
    return p;
}
static void names_add(NameEntry **t, int *n, int *cap, const char *module, const Id *name, const char *as) {
    *t = names_grow(*t, *n, cap, sizeof **t);
    (*t)[(*n)++] = (NameEntry){ module, name->name, name->length, as, false };
}
static const char *names_find(const NameEntry *t, int n, const char *module, const char *name, isize len) {
    for (int i = 0; module && i < n; i++)
        if (t[i].len == len && memcmp(t[i].name, name, (size_t)len) == 0 && strcmp(t[i].module, module) == 0) return t[i].as;
    return NULL;
}

static void names_note(NameUse **t, int *n, int *cap, const char *name, isize len, isize line, isize col) {
    if (names.on || !names.module) return;             // the first reading is the one that is checked
    *t = names_grow(*t, *n, cap, sizeof **t);
    (*t)[(*n)++] = (NameUse){ names.module, name, len, line, col };
}
static void names_note_type(const char *name, isize len, isize line, isize col) { names_note(&names.type, &names.ntype, &names.ctype, name, len, line, col); }
static void names_note_param(const Id *n, const Type *t) {
    if (t && t->kind == TYPE_META) names_note(&names.tpar, &names.ntpar, &names.ctpar, n->name, n->length, 0, 0);
}

// A name written in the module being parsed, where it declares or refers to something this module sees.
static Id *name_id(Arena *a, isize len, const char *start) {
    for (int i = 0; names.on && i < names.nown; i++)
        if (names.own[i].len == len && memcmp(names.own[i].name, start, (size_t)len) == 0) return id(a, len, start);
    const char *as = names.on ? names_find(names.view, names.nview, names.module, start, len) : NULL;
    return as ? id(a, (isize)strlen(as), as) : id(a, len, start);
}
// `q.name`: the name in the module `q` stands for, if it stands for one here.
static Id *name_id_of(Arena *a, const char *q, isize qlen, isize len, const char *start) {
    for (int i = 0; names.on && i < names.nqual; i++) {
        const NameQual *n = &names.qual[i];
        if (n->len != qlen || memcmp(n->qual, q, (size_t)qlen) != 0 || strcmp(n->module, names.module) != 0) continue;
        const char *as = names_find(names.def, names.ndef, n->target, start, len);
        if (as) return id(a, (isize)strlen(as), as);
    }
    return id(a, len, start);
}
// `{pos, size} View` as a parameter: `pos` is View's field, and a local of the function, as written.
static void names_take_apart(const Id *n) {
    if (!names.on) return;
    names.own = names_grow(names.own, names.nown, &names.cown, sizeof *names.own);
    names.own[names.nown++] = (NameUse){ names.module, n->name, n->length, 0, 0 };
}
// The name as the source has it.
static Id *name_written(Arena *a, Id *n) {
    for (int i = 0; names.on && n && i < names.nview; i++)
        if ((isize)strlen(names.view[i].as) == n->length && memcmp(names.view[i].as, n->name, (size_t)n->length) == 0)
            return id(a, names.view[i].len, names.view[i].name);
    return n;
}// `pos usize <= size`: the bound of a field names a field beside it before anything else.
static void names_fields(Arena *a, DeclList *fields) {
    for (DeclList *f = fields; names.on && f; f = f->next)
        for (ExprList *c = f->decl && f->decl->kind == DECL_VARIABLE ? f->decl->as.variable_decl.constraints : NULL; c; c = c->next) {
            Expr *e = c->expr && c->expr->kind == EXPR_BINARY ? c->expr->as.binary_expr.right : NULL;
            if (e && e->kind == EXPR_MEMBER) e = e->as.member_expr.target;
            if (!e || e->kind != EXPR_IDENTIFIER) continue;
            Id *w = name_written(a, e->as.identifier_expr.id);
            for (DeclList *g = fields; g && w != e->as.identifier_expr.id; g = g->next) {
                const Id *n = g->decl && g->decl->kind == DECL_VARIABLE ? g->decl->as.variable_decl.name : NULL;
                if (n && n->length == w->length && memcmp(n->name, w->name, (size_t)w->length) == 0) e->as.identifier_expr.id = w;
            }
        }
}

#endif
