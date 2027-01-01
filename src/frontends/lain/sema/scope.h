#ifndef SEMA_SCOPE_H
#define SEMA_SCOPE_H

#include <stdlib.h>
#include <string.h>
#include <assert.h>

#include "../ast.h"

extern Arena *sema_arena;
extern const char *current_module_path;    // the module whose text is being resolved

// Helper: strdup using arena (no free needed)
static char *arena_strdup(Arena *a, const char *s) {
    size_t len = strlen(s) + 1;
    char *copy = arena_push_many_aligned(a, char, len);
    memcpy(copy, s, len);
    return copy;
}

// A builtin type name (iN/uN for N∈[1,64], plus the named scalars/aliases) is a
// first-class type-VALUE in Lain (`Vec(i32)`, `max(i32, …)`) and is resolved by
// the identifier-fallback in resolve.h, never entered in the symbol table. Binding
// such a name as a variable/parameter therefore cannot shadow the type: any later
// read of the name resolves back to the type-value and emits broken C
// ("unhandled expression type"). Reject the binding cleanly instead — like `end`,
// a reserved type name is not a legal identifier to bind.
static bool is_reserved_type_name(const char *raw) {
    size_t rl = strlen(raw);
    if (rl >= 2 && rl <= 3 && (raw[0] == 'i' || raw[0] == 'u')) {
        int bits = 0; bool all_digits = true;
        for (size_t k = 1; k < rl; k++) {
            if (raw[k] < '0' || raw[k] > '9') { all_digits = false; break; }
            bits = bits * 10 + (raw[k] - '0');
        }
        if (all_digits && bits >= 1 && bits <= 64) return true;
    }
    // Exactly the names the resolve.h identifier-fallback rewrites to a type-value
    // (empirically the set that miscompiles when bound and later read). usize/isize/
    // void/char are NOT rewritten there — they bind and read correctly — so binding
    // them stays legal; `type` is already a reserved keyword rejected at parse time.
    static const char *names[] = {
        "int", "float", "bool", "string", "f32", "f64", NULL
    };
    for (int i = 0; names[i]; i++)
        if (strcmp(raw, names[i]) == 0) return true;
    return false;
}

/*
  A two‐table symbol‐scope implementation:

   • sema_globals[]: holds every top‐level symbol (enums, structs, functions, globals).
   • sema_locals[]:  a fresh table for each function; holds that function’s params + var‐decls.

  Lookup always checks sema_locals first, then sema_globals.
  sema_clear_locals() is called at function‐entry and function‐exit.
  sema_clear_globals() is called once at program startup (or module‐reload).
*/

#define SEMA_BUCKET_COUNT 4096

// `var s = "abc"` copies the text, so s may be written although no `var` slice was lent to it. Given
// another text or slice as a whole, s is a view of that. So a program does one or the other: which it
// did first, and where, is kept here for the whole function.
typedef struct TextCopy { long written, rebound; } TextCopy;   // a line, 0 = never
typedef struct Symbol {
    char      *name;    // raw identifier, e.g. "lexeme"
    char      *c_name;  // mangled C identifier, e.g. "main_match_keyword_lexeme"
    Type      *type;    // AST’s Type* for this symbol (NULL if not yet known)
    Decl      *decl;    // The declaration (NULL for locals defined via STMT_VAR)
    bool       is_global; // True if defined in global scope
    bool       is_mutable; // True if mutable (var)
    TextCopy  *text_copy;  // a local bound by `var s = "abc"`, or NULL
    long       made_line;  // the line of a local's declaration, and how it is made (ast.h, made_how)
    char       made_how;
    struct Symbol *next;
} Symbol;

// ── the two tables ───────────────────────────────────────────────────────────
static Symbol *sema_globals[SEMA_BUCKET_COUNT];
static Symbol *sema_locals [SEMA_BUCKET_COUNT];

// ── hash function (unchanged) ───────────────────────────────────────────────
static unsigned sema_hash(const char *s) {
    unsigned long h = 5381;
    while (*s) {
        h = ((h << 5) + h) + (unsigned char)*s++;
    }
    return (unsigned)(h % SEMA_BUCKET_COUNT);
}

// ── insert into the global symbol‐table ──────────────────────────────────────
// ★ `panic` IS THE LANGUAGE'S OWN NAME (ny1, hole 156). What ends a path is known by this name, in the parser already, before any name
// is resolved. `panic = nop` gave it another meaning, `if i >= s.len { panic(5) }` went on, and s[i] was proved. No name is shadowed
// (spec 6), a function's neither: so nothing is declared under this one. A field, a variant and a marker are no names of a scope.
static void sema_own_name(const char *raw, isize line, isize col) {
    if (strcmp(raw, "panic") != 0) return;
    fprintf(stderr, "[E013] Error Ln %li, Col %li: `panic` is the language's own: rename this one\n", (long)line, (long)col);
    if (line > 0) diagnostic_show_line(line, col);
    exit(1);
}
static void sema_insert_global(const char *raw, const char *cname, Type *ty, Decl *decl, bool is_mutable) {
    unsigned idx = sema_hash(raw);
    Symbol *sym = arena_push_aligned(sema_arena, Symbol);
    sym->name   = arena_strdup(sema_arena, raw);
    sym->c_name = arena_strdup(sema_arena, cname);
    sym->type   = ty;
    sym->decl   = decl;
    sym->is_global = true;
    sym->is_mutable = is_mutable;
    sym->next   = sema_globals[idx];
    sema_globals[idx] = sym;
}

// ── insert into the local symbol‐table ───────────────────────────────────────
static void sema_insert_local(const char *raw, const char *cname, Type *ty, Decl *decl, bool is_mutable) {
    sema_own_name(raw, decl ? decl->line : 0, decl ? decl->col : 0);   // each place that declares one asks first, with its own line
    unsigned idx = sema_hash(raw);
    Symbol *sym = arena_push_aligned(sema_arena, Symbol);
    sym->name   = arena_strdup(sema_arena, raw);
    sym->c_name = arena_strdup(sema_arena, cname);
    sym->type   = ty;
    sym->decl   = decl; 
    sym->is_global = false;
    sym->is_mutable = is_mutable;
    sym->next   = sema_locals[idx];
    sema_locals[idx] = sym;
}

// ── lookup (locals first → globals) ─────────────────────────────────────────
static Symbol *sema_lookup(const char *raw) {
    unsigned idx = sema_hash(raw);
    // 1) check locals
    for (Symbol *sym = sema_locals[idx]; sym; sym = sym->next) {
        if (strcmp(sym->name, raw) == 0) {
            return sym;
        }
    }
    // 2) fallback to globals. Two declarations of one C function share a name: this module's own first.
    Symbol *any = NULL;
    for (Symbol *sym = sema_globals[idx]; sym; sym = sym->next) {
        if (strcmp(sym->name, raw) != 0) continue;
        if (!sym->decl || !sym->decl->defining_module || !current_module_path ||
            strcmp(sym->decl->defining_module, current_module_path) == 0) return sym;
        if (!any) any = sym;
    }
    return any;
}
// The declaration of `raw` that module `mod` makes, or whatever sema_lookup finds.
static Symbol *sema_lookup_in(const char *raw, const char *mod) {
    for (Symbol *sym = sema_globals[sema_hash(raw)]; sym; sym = sym->next)
        if (strcmp(sym->name, raw) == 0 && sym->decl && sym->decl->defining_module && mod &&
            strcmp(sym->decl->defining_module, mod) == 0) return sym;
    return sema_lookup(raw);
}

// ── clear out only the global table (call this once at program start) ───────
static void sema_clear_globals(void) {
    // Arena handles deallocation — just reset bucket pointers
    for (int i = 0; i < SEMA_BUCKET_COUNT; i++) {
        sema_globals[i] = NULL;
    }
}

// ── clear out only the local table (call this at function‐entry/function‐exit) ─
static void sema_clear_locals(void) {
    // Arena handles deallocation — just reset bucket pointers
    for (int i = 0; i < SEMA_BUCKET_COUNT; i++) {
        sema_locals[i] = NULL;
    }
}

// ── block scoping via push/pop ──────────────────────────────────────────────
// ScopeFrame saves the head pointers of every bucket in sema_locals.
// When popped, all symbols added since the push are effectively removed.

typedef struct ScopeFrame {
    Symbol *saved_locals[SEMA_BUCKET_COUNT];
    struct ScopeFrame *parent;
} ScopeFrame;

static ScopeFrame *scope_stack = NULL;

static void sema_push_scope(void) {
    // F-017: allocate on the sema arena (freed in bulk at end of compilation).
    // The comment that used to say "allocate on the arena" now matches reality.
    ScopeFrame *frame = arena_push_aligned(sema_arena, ScopeFrame);
    memcpy(frame->saved_locals, sema_locals, sizeof(sema_locals));
    frame->parent = scope_stack;
    scope_stack = frame;
}

static void sema_pop_scope(void) {
    if (!scope_stack) return;
    ScopeFrame *frame = scope_stack;
    memcpy(sema_locals, frame->saved_locals, sizeof(sema_locals));
    scope_stack = frame->parent;
    // No free: arena owns the memory.
}

#endif // SEMA_SCOPE_H
