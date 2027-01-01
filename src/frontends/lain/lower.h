// src/frontends/lain/lower.h — the Lain AST → Lain-IR lowering (Phase 1.2).
//
// ★ MOVED OUT OF src/ir/ ON 2026-09-24, and the move is the point. This file references AST
// types and is included AFTER ast.h by its driver — it was never core IR, it is the Lain front
// end's CLIENT of the IR, exactly as src/frontends/cmin/cmin.c contains its own lowering for
// the C subset. Filing it under ir/ said the IR knew about Lain. It does not.
//
// Walks the frontend's TYPED AST (after sema_resolve_module populates ->type) and
// emits the IR of build.h. Mutable and immutable locals both become stack slots
// (alloca/load/store) — the memory form; mem2reg (a later pass) promotes them to SSA.
// This is the ONLY place source names are read; downstream everything is value
// identity. Coverage is the core subset (grown toward the Phase-1 gate); unhandled
// constructs emit a typed `const 0` placeholder so lowering completes and the CFG is
// inspectable. Not wired into main.c.
#ifndef LAIN_IR_LOWER_H
#define LAIN_IR_LOWER_H

#include "ir/build.h"
#include "ir/layout.h"   // ir_layout_of: a plain enum is a small integer to a volatile access

// ── local environment (the name→storage map — the AST/IR boundary) ───────────
typedef struct IrLocal {
    Id      *name;
    IrValue *slot;        // alloca address for a scalar local (load/store), OR the
                          // element-base pointer for an aggregate local
    IrValue *param;       // param value (read directly; NULL if it's a slot local)
    bool     aggregate;   // array/slice/struct: `slot` is the base, read it directly
    int      param_at;    // the parameter this is (0-based), -1 for any other local...
    Id      *param_field; // ...and the field of it, for a name a destructuring parameter gives
    bool     lent;        // `param` is a payload of a sum this function only looks at: its owner is elsewhere
    struct IrLocal *next;
} IrLocal;

typedef struct {
    IrFunc   *f;
    IrBlock  *cur;         // block currently being filled
    Arena    *a;
    Decl     *fdecl;       // the function being lowered (for its own return ensures)
    IrLocal  *locals;
    IrLocal  *params;      // `locals` as it was at the function's entry: its parameters, and nothing else
    bool      unsafe;      // inside an `unsafe` block (a direct `s.Variant.field` is flagged: uw1)
    // innermost loop targets, for break/continue
    IrBlock  *loop_head, *loop_exit;
    // A `for` loop's STEP, which `continue` must run. It targets the LATCH (step the counter,
    // jump to the header); it targeted the header, so `for i in 0..3 { if i == 1 { continue } }`
    // never left i == 1: refused as E011 in a total function, a hang in one that may diverge.
    // The latch is made at the first `continue`, so a loop without one is lowered as before.
    // NULL cell: a `while`, whose `continue` is its header.
    IrValue  *loop_step_cell;
    IrType   *loop_step_ty;
    IrBlock  *loop_latch;
    int       loop_defer_mark;   // defer-stack depth on entering the innermost loop BODY:
                                 // `break`/`continue` leave that block, so they run what it
                                 // registered, exactly as falling off its end does.
    DeclList *globals;     // module top-level decls (for global-constant references)
    int       const_depth; // recursion guard for cyclic constant initializers
    Expr     *table_read;  // the base of the `T[i]` being READ: the one place a module constant
                           // table is its read-only static object (ir_data_for_global)
    // struct-type memo: cache the IrType per struct decl so a self-referential
    // field (a pointer back to the struct) returns the in-progress node instead of
    // recursing forever.
    // It grows: a type past the end of it would never be found again.
    Decl    **scache_decl;
    IrType  **scache_type;
    int       scache_n, scache_cap;
    // `defer` stack. Lowering records the deferred statements here and REPLAYS them at each
    // exit of the block that registered them (ir_lower_stmts; a `return` replays them all).
    // Without this, defer was simply dropped and the whole function marked `incomplete`,
    // which made a deferred consumption invisible: `defer drop(mov r); drop(mov r)` is a
    // double free that no analysis could see because the function was never analysed. It
    // grows from the arena: a fixed 64 ran only the first 64 of 65.
    Stmt    **defers;
    IrLocal **defer_env;   // `locals` where each was written: its names at every exit
    bool     *defer_unsafe;   // was it written inside `unsafe`
    int       ndefers, defers_cap;
    StmtList *stmt_list;  // the statement list being lowered (ir_while_init_fact looks back in it)
    bool      in_defer;    // replaying a deferred statement: control cannot leave it (E138)
    // ── D-49: THE GUARD'S VALUES, SO THE MEASURE CAN REUSE THEM ─────────────────────────
    // `while i < n / 2 decreasing n / 2 - i` mentions `n / 2` twice. Lowering each occurrence
    // independently makes two SSA values, and a RELATIONAL DOMAIN RELATES VALUES, NOT SYNTAX:
    // the octagon knows `i < %k` from the guard and is asked about `%m - i` from the measure,
    // with nothing tying `%m` to `%k`. So the measure's subtraction cannot be shown not to
    // underflow, and an ordinary in-place reverse is refused.
    //
    // While the loop's CONDITION is lowered, each pure subexpression is recorded here; the
    // MEASURE then reuses a structurally identical one instead of recomputing it. That is
    // local value numbering restricted to one statement, which is the smallest thing that
    // makes the two spellings denote one value — and it is a lowering concern, not a domain
    // one: the domain was right to refuse two unrelated values.
    Expr     *cse_expr[32];
    IrValue  *cse_val[32];
    int       cse_n;
    bool      cse_recording;   // only while lowering a `while` condition
    // `x op= e` while its operation is lowered: x, the address it was found at (and the struct's, for a
    // field), and e with its value where e had to run first. See STMT_ASSIGN.
    Expr     *once_place, *once_rhs;
    IrValue  *once_addr, *once_base, *once_val;
    // `ensures` (spec 12): each `old e` of this function's ensures, lowered at entry (ghost), so the
    // assert at every return reads the value e had as the function was entered.
    Expr    **ens_old_e;
    IrValue **ens_old_v;
    int       ens_n_old;
    // While the operand of `@likely(c)` / `@unlikely(c)` is lowered as a branch condition: the
    // target the hint says is NOT expected (the false target of `@likely`, the true target of
    // `@unlikely`); NULL otherwise. See ir_hint_br.
    IrBlock  *hint_avoid;
    // The sum a presence test (`if x`) read, and the condition it read it for (ou1): the
    // narrowing binds the payload of THIS value instead of reading x again.
    Expr     *truth_src;
    IrValue  *truth_val;
} LowerCtx;

// ★ C DOES NOT SAY WHICH ARGUMENT OF A CALL IS EVALUATED FIRST. In `ir_store(c->f, c->cur, p, ir_lower_expr(c, e))` the last
// argument may open new blocks and move c->cur on: gcc evaluates it first and stores in the block where e ends, clang reads
// c->cur first and stores before the branch, a value that does not exist there yet. `raw = fopen(..) else panic(..)` was
// E003 in a compiler built with clang (eo1). These read c->cur in their own body, when every argument has been evaluated.
// scripts/gates/eval_order_gate.sh finds an argument list that depends on the order.
static void irc_store(LowerCtx *c, IrValue *addr, IrValue *val) { ir_store(c->f, c->cur, addr, val); }
static void irc_br_cond(LowerCtx *c, IrValue *cond, IrBlock *t, IrBlock *e) { ir_set_br_cond(c->cur, cond, t, e); }
static IrValue *irc_icmp(LowerCtx *c, IrCmp cc, IrValue *x, IrValue *y) { return ir_icmp(c->f, c->cur, cc, x, y); }
static IrValue *irc_slice_len(LowerCtx *c, IrValue *slice) { return ir_slice_len(c->f, c->cur, slice); }
static IrValue *irc_sum_tag(LowerCtx *c, IrValue *sum) { return ir_sum_tag(c->f, c->cur, sum); }

// ── A FUNCTION'S IDENTITY IS MODULE-QUALIFIED, AND THE IR HAS TO CARRY IT (D-54) ─────────
// Lain's modules share a flat namespace, but a QUALIFIED call is legal — so `lib/a.ln` and
// `lib/b.ln` may both define `value`, both reach the IR, and both arrive under the bare name.
// Every analysis resolves a callee by name and takes the FIRST match (`vra_find_func`,
// `bor_find_func`, `di_find_func`, the effect row's own lookup), so one of them is analysed as
// the other. Measured with the project's own driver:
//
//     UNSOUND main  old={IO} new={}  (dropped observable IO)
//
// — `b.value` prints, the lookup finds `a.value` which is pure, and `main` comes out pure and
// total. That is the miscompile class this project has already shipped once.
//
// It is not a shipping miscompile TODAY only because the emitted C does not compile: both
// backends collide on the name. Which is the dangerous part — the C compiler is the only thing
// standing between this and a wrong answer, and fixing the emitted SPELLING is exactly what
// would remove it. So identity comes first, and the spelling follows from it.
//
// This is not a C concern. Chapter 0 says the IR is the authority on a program's meaning, and
// two functions with different bodies are different functions whatever a backend calls them.
// `defining_module` is the front end's own record of where a decl came from — and note it is
// the DEFINING module, which is the bug in the old emitter's scheme: that one prefixes the
// ROOT module, so two modules' `value` both became `main_value`.
static IrName *ir_qualified_name(Arena *a, Decl *d, Id *nm) {
    if (!nm) return NULL;
    // `main` is the program's ENTRY POINT and its identity is fixed by the platform, not by
    // the module it happens to sit in — there is exactly one and it cannot collide. Qualifying
    // it produced `main_main` and an emitted C file with no `main` at all.
    if (nm->length==4 && memcmp(nm->name,"main",4)==0) return ir_intern(a, nm->name, nm->length);
    // ★ AN EXTERN NAMES A FOREIGN SYMBOL, and its name is no more ours to choose than its ABI
    // was (see the emitter's extern note). `libc_puts` is `puts` in someone else's object file;
    // qualifying it produced a link error against `lib_b_libc_puts`. The rule is the same one,
    // arriving from the other side: what crosses the boundary keeps the boundary's spelling.
    if (d && (d->kind==DECL_EXTERN_FUNCTION))
        return ir_intern(a, nm->name, nm->length);
    // ★ `module.name`, AND NOTHING ELSE IS SPELLED SO (hole 54). The separator was `_`, so `b_c` of a
    // module `a` and `c` of a module `a_b` were both `a_b_c`, and every pass that finds a callee by its
    // name (the judge its contract, the effects its row) had two functions to choose from. No name holds
    // a `.`, and a function's name is one for the whole program (E013), so the part after it decides.
    if (!d) return ir_intern(a, nm->name, nm->length);              // a builtin, `panic`: the emitter's own
    const char *mod = d->defining_module ? d->defining_module : "";
    size_t ml = strlen(mod), nl = (size_t)nm->length;
    char *buf = arena_push_many(a, char, ml + 1 + nl + 1);
    size_t k = 0;
    // Sanitise EVERY character that cannot appear in an identifier, not just the dot. A
    // defining_module is a PATH — `tests/codegen/const_attr_pointer_reader_pass` — and
    // replacing only `.` emitted names with slashes in them, which 251 programs then failed to
    // compile. The old emitter's `c_name_for_id` has always done the general form; taking the
    // specific case from a dotted example was the mistake.
    for (size_t i = 0; i < ml; i++) {
        char ch = mod[i];
        bool ok = (ch>='a'&&ch<='z')||(ch>='A'&&ch<='Z')||(ch>='0'&&ch<='9')||ch=='_';
        buf[k++] = ok ? ch : '_';
    }
    buf[k++] = '.';
    memcpy(buf + k, nm->name, nl); k += nl;
    buf[k] = '\0';
    return ir_intern(a, buf, (isize)k);
}

// Structural equality over the PURE expression shapes a loop guard and its measure share.
// Deliberately narrow: an identifier, a literal, `x.len`, and the arithmetic that joins them.
// Anything with a call, an index or a side effect returns false, so nothing observable is ever
// de-duplicated — reuse is only ever a way to name the SAME value twice.
static bool ir_expr_same(const Expr *a, const Expr *b) {
    if (a == b) return true;
    if (!a || !b || a->kind != b->kind) return false;
    switch (a->kind) {
        case EXPR_LITERAL:
            return a->as.literal_expr.value == b->as.literal_expr.value;
        case EXPR_IDENTIFIER:
            return a->as.identifier_expr.id && b->as.identifier_expr.id
                && a->as.identifier_expr.id->length == b->as.identifier_expr.id->length
                && memcmp(a->as.identifier_expr.id->name, b->as.identifier_expr.id->name,
                          (size_t)a->as.identifier_expr.id->length) == 0;
        case EXPR_MEMBER:
            return a->as.member_expr.member && b->as.member_expr.member
                && a->as.member_expr.member->length == b->as.member_expr.member->length
                && memcmp(a->as.member_expr.member->name, b->as.member_expr.member->name,
                          (size_t)a->as.member_expr.member->length) == 0
                && ir_expr_same(a->as.member_expr.target, b->as.member_expr.target);
        case EXPR_BINARY:
            return a->as.binary_expr.op == b->as.binary_expr.op
                && ir_expr_same(a->as.binary_expr.left,  b->as.binary_expr.left)
                && ir_expr_same(a->as.binary_expr.right, b->as.binary_expr.right);
        default:
            return false;                       // calls, indexes, anything effectful: never
    }
}

// Mark the function unfaithful, WITH A REASON AND A POSITION: the program is refused there
// (ir_emit_refuse_opaque). First reason wins: it is the first construct that defeated lowering.
static void ir_incomplete(LowerCtx *c, const char *why) {
    if (!c || !c->f) return;
    c->f->incomplete = true;
    if (!c->f->incomplete_why) {
        c->f->incomplete_why = why;
        c->f->incomplete_line = ir_cur_line; c->f->incomplete_col = ir_cur_col;
    }
}

// B3: lower an unmodelled EXPRESSION as an honest opaque instead of poisoning the whole
// function. The value is unknown and the footprint is declared, so analyses havoc exactly
// that and keep analysing everything else. `incomplete` is now reserved for what an opaque
// cannot express — unmodelled CONTROL FLOW, where we cannot even say which paths exist.
static IrValue *ir_opaque_expr(LowerCtx *c, IrType *ty, bool writes, const char *why,
                               IrValue *r0, IrValue *r1) {
    IrValue *reads[2]; int n=0;
    if (r0) reads[n++]=r0;
    if (r1) reads[n++]=r1;
    return ir_opaque(c->f, c->cur, ty ? ty : ir_type_int(c->a,32,true), writes, why, reads, n);
}

// A block's terminator is "set" once lowering has given it one. A freshly-memset
// block has kind==IR_TERM_BR (0) with a==NULL, which is the unset sentinel.
static bool ir_is_set_term(IrBlock *b) {
    return b->term.kind != IR_TERM_BR || b->term.a != NULL;
}

static IrLocal *ir_env_find(LowerCtx *c, Id *name) {
    for (IrLocal *l = c->locals; l; l = l->next)
        if (l->name && name && l->name->length == name->length &&
            strncmp(l->name->name, name->name, (size_t)name->length) == 0) return l;
    return NULL;
}
// ★ A REFERENCE BINDING NAMES WHAT ITS SLOT POINTS AT. `var r = var p.x` and `var r = get(var d)`
// bind r to a BORROW of a copied type, so r's slot holds an ADDRESS (`*var i32`, marked
// `borrowed` by ir_lower_borrow_binding_type). Only the write path knew that: `r = 9` stored
// through the pointer, but every READ of r loaded the slot and used the POINTER as the value —
// `twice(r)` passed an address truncated to i32 (128 instead of 10), `var k = r` copied one
// (84 instead of 4), `return r +% 1` did arithmetic on it, and `q.x` on a struct binding took a
// field of the slot and emitted C gcc rejects. A `var` PARAMETER never had the defect because
// its pointer IS its slot. The binding keeps its slot (borrow.h's loan liveness is keyed on it),
// and every use goes one level further instead — `ir_lower_addr` yields the referent's address,
// a read loads from there. This predicate is the one place that says which locals those are:
// a raw `*var T` local is not borrowed, and a `var` parameter's slot holds the value's type.
static IrType *ir_ref_binding_ptr(const IrLocal *l) {
    IrType *sv = (l && l->slot && !l->aggregate && l->slot->type) ? l->slot->type->elem : NULL;
    return (sv && sv->kind == IRT_PTR && sv->ptr_mut && sv->borrowed && sv->elem) ? sv : NULL;
}
static void ir_param_mark_homed(IrFunc *f, IrValue *pv) {
    for (IrParam *q = f ? f->params : NULL; q; q = q->next) if (q->value == pv) q->homed = true;
}
static void ir_env_add(LowerCtx *c, Id *name, IrValue *slot, IrValue *param) {
    // the slot's source name, for diagnostics and dumps only (never an analysis key)
    if (slot && name && !slot->src_name) slot->src_name = ir_intern(c->a, name->name, name->length);
    IrLocal *l = arena_push_aligned(c->a, IrLocal);
    l->name = name; l->slot = slot; l->param = param; l->aggregate = false;
    l->param_at = -1; l->param_field = NULL; l->lent = false;
    l->next = c->locals; c->locals = l;
}
// ★ A NAME BOUND TO A FIELD OF A DESTRUCTURED PARAMETER reads that field as `p.f` does. For an
// ARRAY field the field's pointer IS the array (an array value is its base, ir_field_ptr), so the
// name is an aggregate, as a local array is: read directly, never loaded. Loaded, `sum(a)` in
// `g(mov {a, n} V)` passed the first ELEMENT as the array's pointer (`v5 = *v2; sum(v5)`): a
// segfault at -O0 and -O2 in safe code, with only a gcc warning; `a[1]` was a false E085 (no
// length known) and `sum(a)` for `a i32[]` emitted a call gcc refused.
static void ir_env_add_field(LowerCtx *c, Id *name, IrValue *fp, IrType *fty) {
    ir_env_add(c, name, fp, NULL);
    if (fty && fty->kind == IRT_ARRAY) c->locals->aggregate = true;
}
// An owning copy of a linear AGGREGATE field taken out of a destructured parameter's slot, as
// lm1's rule gives it (LANGUAGE 4.3). An array is copied element by element into an array
// local, as `var b i32[4] = a` is: C has no array `=`, and a load of an array reads one element.
static IrValue *ir_destructure_own_copy(LowerCtx *c, IrValue *fp, IrType *fty) {
    if (fty && fty->kind == IRT_ARRAY && fty->array_len > 0) {
        IrValue *own = ir_alloca_array(c->f, c->cur, fty);
        own->owns = true;
        IrType *ity = ir_type_int(c->a, 64, false);
        for (int64_t q = 0; q < fty->array_len; q++) {
            IrValue *idx = ir_const_int(c->f, c->cur, q, ity);
            IrValue *sp  = ir_elem_ptr(c->f, c->cur, fp, idx, fty->elem);
            IrValue *dp  = ir_elem_ptr(c->f, c->cur, own, idx, fty->elem);
            ir_store(c->f, c->cur, dp, ir_load(c->f, c->cur, sp, fty->elem));
        }
        ir_init_fact(c->f, c->cur, own);
        return own;
    }
    IrValue *own = ir_alloca(c->f, c->cur, fty);
    own->owns = true;
    ir_store(c->f, c->cur, own, ir_load(c->f, c->cur, fp, fty));
    return own;
}
// A module-level immutable constant `NAME T = expr` (scalar) referenced by name.
// sema qualifies a reference as `<defining_module>_<name>` (Q-018), while the decl
// keeps the bare name — so match both the bare and the module-qualified spelling.
// Does `name` begin with the MANGLED form of module path `mod`, followed by '_'? Sema
// qualifies a cross-module reference as `<module>_<name>` with every separator flattened to
// '_' (`tests/_tmp/glob` → `tests__tmp_glob`), while `defining_module` keeps the raw path. A
// literal strncmp therefore never matched for any module whose path contains a separator —
// which is every one of them — so a module-level constant silently fell through to an OPAQUE
// read: `func nib(c u8) u8 { return c & NIB }` had an unknown operand and could prove nothing.
static bool ir_mod_prefix(const char *mod, const Id *name, size_t *out_ml) {
    if (!mod || !name) return false;
    size_t i = 0;
    for (; mod[i]; i++) {
        if ((size_t)name->length <= i) return false;
        char a = mod[i], b = name->name[i];
        if (a=='/' || a=='\\' || a=='.' || a=='-') a = '_';
        if (a != b) return false;
    }
    if ((size_t)name->length <= i || name->name[i] != '_') return false;
    *out_ml = i;
    return true;
}

// F1: index of the parameter `nm` names in this declaration, or −1.
// ★ WHAT A NAME IN A FUNCTION'S CONTRACT IS: the parameter's position, and the field of it for a name a
// destructuring parameter gives. The ONE resolution, for both sides of a contract: a caller reads the
// argument at that position (ir_ct_caller_place, ir_resolve_contract_rhs), the function reads the
// local bound to it (ir_param_local). They used to look the name up apart, a caller the first parameter
// of that name and the body the last, or a case arm's binding: each proved a different statement (hole 53).
static int ir_param_resolve(Decl *fn, Id *nm, Decl **pd, Id **field) {
    if (pd) *pd = NULL;
    if (field) *field = NULL;
    if (!fn || !nm) return -1;
    int i = 0;
    for (DeclList *p = fn->as.function_decl.params; p; p = p->next, i++) {
        if (!p->decl) continue;
        if (p->decl->kind == DECL_VARIABLE && p->decl->as.variable_decl.name &&
            id_bytes_equal(p->decl->as.variable_decl.name, nm)) { if (pd) *pd = p->decl; return i; }
        if (p->decl->kind == DECL_DESTRUCT)
            for (IdList *n = p->decl->as.destruct_decl.names; n; n = n->next)
                if (n->id && id_bytes_equal(n->id, nm)) { if (pd) *pd = p->decl; if (field) *field = n->id; return i; }
    }
    return -1;
}
// The local of the function being lowered that a contract's name denotes, or NULL.
static IrLocal *ir_param_local(LowerCtx *c, Id *nm) {
    Id *field; int k = ir_param_resolve(c->fdecl, nm, NULL, &field);
    for (IrLocal *l = k >= 0 ? c->params : NULL; l; l = l->next)
        if (l->param_at == k && (field ? l->param_field && id_bytes_equal(l->param_field, field) : !l->param_field)) return l;
    return NULL;
}
// A whole parameter by name (a destructured field is not one).
static int ir_param_index_by_name(Decl *fn, Id *nm) {
    Id *field; int k = ir_param_resolve(fn, nm, NULL, &field);
    return field ? -1 : k;
}
// The read-only static object for a module constant table (see the materialisation in
// ir_lower_expr), made once per declaration. NULL when the table is not one: an element that
// is not an integer (or bool), or a value the module-assert evaluator cannot compute.
#define IR_DATA_MAX 256
static Decl   *ir_data_decl[IR_DATA_MAX];
static IrData *ir_data_obj[IR_DATA_MAX];
static int     ir_data_n = 0;
static IrData *ir_data_read(IrData *d) {
    if (d->read || ir_ghost_mode > 0) return d;
    d->read = true;                    // its place is that of its first read by the program
    IrData **at = &ir_data_objects;
    while (*at != d) at = &(*at)->next;
    *at = d->next; d->next = ir_data_objects; ir_data_objects = d;
    return d;
}
static IrData *ir_data_for_global(LowerCtx *c, Decl *g, IrType *ty) {
    for (int k = 0; k < ir_data_n; k++) if (ir_data_decl[k] == g) return ir_data_read(ir_data_obj[k]);
    if (ir_data_n >= IR_DATA_MAX || !ty || ty->kind != IRT_ARRAY || ty->array_len <= 0 || !ty->elem ||
        (ty->elem->kind != IRT_INT && ty->elem->kind != IRT_BOOL)) return NULL;
    Expr *init = g->as.variable_decl.init;
    int n = 0; for (ExprList *el = init->as.array_literal_expr.elements; el; el = el->next) n++;
    if (n != ty->array_len) return NULL;
    int64_t *vals = arena_push_many_aligned(c->a, int64_t, n);
    int k = 0;
    for (ExprList *el = init->as.array_literal_expr.elements; el; el = el->next, k++) {
        Expr *x = el->expr;
        __int128 v; bool lay = false;
        if (!x || !sa_is_const(x, &lay) || lay || !sa_eval(x, &v)) return NULL;
        // A reader takes an element to be in its refinement (kt1). Static data has no store that owes it,
        // so it is refused here, a value computed at compile time included. `t[G[k]]` read t[90000] through `G Small[3]`.
        if (!ir_refinement_holds(ty->elem, v)) {
            char vb[128]; Id *vn = g->as.variable_decl.name; snprintf(vb, sizeof vb, "%.*s", vn ? (int)vn->length : 0, vn ? vn->name : "");
            __int128 lo = INT64_MIN, hi = INT64_MAX;
            if (ty->elem->has_refine) ir_int_ends(ty->elem, &lo, &hi);
            SemaRefine r = { (int64_t)lo, hi > INT64_MAX ? INT64_MAX : (int64_t)hi, ty->elem->has_ne, ty->elem->refine_ne, hi > INT64_MAX };
            sema_const_outside(x, g, "an element of constant", vb, v, &r);
        }
        if (v < (__int128)INT64_MIN || v > (__int128)INT64_MAX) return NULL;
        vals[k] = (int64_t)v;
    }
    IrData *d = arena_push_aligned(c->a, IrData);
    memset(d, 0, sizeof *d);
    Id *nm = g->as.variable_decl.name;
    char *buf = arena_push_many(c->a, char, nm->length + 9);     // a name is one for the whole program, as a function's is
    memcpy(buf, "lain_ro_", 8); memcpy(buf + 8, nm->name, (size_t)nm->length);
    d->name = ir_intern(c->a, buf, nm->length + 8);
    d->type = ty; d->vals = vals; d->n = n;
    d->lo = d->hi = vals[0];
    for (int j = 1; j < n; j++) { if (vals[j] < d->lo) d->lo = vals[j]; if (vals[j] > d->hi) d->hi = vals[j]; }
    d->next = ir_data_objects; ir_data_objects = d;
    ir_data_decl[ir_data_n] = g; ir_data_obj[ir_data_n] = d; ir_data_n++;
    return ir_data_read(d);
}
static Decl *ir_find_global_const(LowerCtx *c, Id *name) {
    if (!name) return NULL;
    for (DeclList *d = c->globals; d; d = d->next) {
        Decl *dc = d->decl;
        if (!dc || dc->kind != DECL_VARIABLE) continue;
        if (!dc->as.variable_decl.init || dc->as.variable_decl.is_mutable) continue;
        Id *dn = dc->as.variable_decl.name;
        if (!dn) continue;
        if (dn->length == name->length &&
            strncmp(dn->name, name->name, (size_t)name->length) == 0)
            return dc;                                   // bare match
        size_t ml;                                       // `<mod>_<name>` match
        if (ir_mod_prefix(dc->defining_module, name, &ml) &&
            (size_t)name->length == ml + 1 + (size_t)dn->length &&
            strncmp(name->name + ml + 1, dn->name, (size_t)dn->length) == 0)
            return dc;
    }
    return NULL;
}
// "aggregate" here = decays to an element-base pointer read directly from its slot
// (a fixed array). A SLICE and a STRUCT are first-class values living in a normal
// slot (alloca + load/store by value); their fields/elements are reached by GEP.
static bool ir_type_is_agg(IrType *t) {
    return t && t->kind==IRT_ARRAY;
}

// A module-level struct declaration by name. Sema QUALIFIES a cross-module reference as
// `<defining_module>_<Name>` while the declaration keeps its bare name, so a bare-only match
// silently failed for every imported type — `std/fs.ln`'s `File` lowered to an OPAQUE struct
// with no fields. That is not a cosmetic loss: field access on it cannot resolve (the largest
// single cause of `incomplete`), and every field-sensitive analysis is blinded (it is what
// exempted std handles from leak checking until the pass was taught to fail closed on an
// opaque linear struct). ir_find_global_const already had to learn this; so does this.
static Decl *ir_find_struct_decl(LowerCtx *c, Id *name) {
    if (!name) return NULL;
    for (DeclList *d = c->globals; d; d = d->next) {
        Decl *dc = d->decl;
        if (!dc || dc->kind != DECL_STRUCT) continue;
        Id *dn = dc->as.struct_decl.name;
        if (!dn) continue;
        if (dn->length == name->length &&
            strncmp(dn->name, name->name, (size_t)name->length) == 0) return dc;  // bare
        size_t ml;                                                                // `<mod>_<Name>`
        if (ir_mod_prefix(dc->defining_module, name, &ml) &&
            (size_t)name->length == ml + 1 + (size_t)dn->length &&
            strncmp(name->name + ml + 1, dn->name, (size_t)dn->length) == 0)
            return dc;
    }
    return NULL;
}

// A module-level ENUM declaration, matched the same two ways as a struct.
static Decl *ir_find_enum_decl(LowerCtx *c, Id *name) {
    if (!name) return NULL;
    for (DeclList *d = c->globals; d; d = d->next) {
        Decl *dc = d->decl;
        if (!dc || dc->kind != DECL_ENUM) continue;
        Id *dn = dc->as.enum_decl.type_name;
        if (!dn) continue;
        if (dn->length == name->length &&
            strncmp(dn->name, name->name, (size_t)name->length) == 0) return dc;
        size_t ml;
        if (ir_mod_prefix(dc->defining_module, name, &ml) &&
            (size_t)name->length == ml + 1 + (size_t)dn->length &&
            strncmp(name->name + ml + 1, dn->name, (size_t)dn->length) == 0)
            return dc;
    }
    return NULL;
}
// Index of the variant named `vn` in `ed`, or -1. `suffix` also accepts a MANGLED
// reference (`<mod>_<Enum>_<Variant>`), which is how resolve.h rewrites a bare variant.
// ★ EXACT NAMES FIRST, AND A SUFFIX ONLY IF IT IS UNIQUE (I.105). One loop tried both, so in
// `{ Red, Dark_Red }` the name `Dark_Red` (and `<mod>_Shade_Dark_Red`) ended in `_Red` and took
// Red's arm: `case s { Dark_Red: … Red: … }` dispatched Red to the Dark_Red arm, in C and in the
// interpreter alike. A bare reference carries its variant (ir_variant_name_of), so the suffix is a
// fallback; two candidates there is a front-end defect, and it stops the build rather than guess.
static Id *ir_variant_name_of(Expr *e);
static int ir_variant_index(Decl *ed, Id *vn, bool suffix) {
    if (!ed || !vn) return -1;
    int k = 0;
    for (Variant *v = ed->as.enum_decl.variants; v; v = v->next, k++)
        if (v->name && v->name->length == vn->length &&
            strncmp(v->name->name, vn->name, (size_t)vn->length) == 0) return k;
    if (!suffix) return -1;
    int hit = -1, hits = 0; k = 0;
    for (Variant *v = ed->as.enum_decl.variants; v; v = v->next, k++) {
        if (!v->name || vn->length <= v->name->length) continue;
        const char *tail = vn->name + (vn->length - v->name->length);
        if (tail[-1] == '_' && strncmp(tail, v->name->name, (size_t)v->name->length) == 0) { hit = k; hits++; }
    }
    if (hits > 1) {
        fprintf(stderr, "internal error: the variant reference '%.*s' matches %d variants of "
                "'%.*s' by name; please report it.\n", (int)vn->length, vn->name, hits,
                (int)ed->as.enum_decl.type_name->length, ed->as.enum_decl.type_name->name);
        exit(1);
    }
    return hit;
}

// ── NESTED VARIANT PATTERNS ──────────────────────────────────────────────────────────────
// `case r { Err(NotFound): … Err(Permission): … }` names variants of the payload's OWN sum
// type: those are TESTS, while `Err(e)` binds. Matching only the outer variant made every
// `Err(...)` arm take the first one — `Err(Permission)` printed NotFound, a silently wrong
// dispatch rather than a build failure. The front end tells the two apart, once, for this and for
// the completeness check (case_inner_index, sema/exhaustiveness.h), and writes it on the pattern.
static int ir_nested_variant_index(LowerCtx *c, IrType *fty, Expr *sub) {
    if (!sub || sub->inner_pattern < 0) return -1;
    if (sub->inner_pattern > 0 && fty && fty->kind == IRT_SUM && sub->inner_pattern <= fty->n_fields) return sub->inner_pattern - 1;
    ir_incomplete(c, "a pattern inside a pattern"); return -1;        // not judged, or not a sum: no code rather than a guess
}
// The payload type of variant `k`'s field `j` (payloads are wrapped in a struct).
static IrType *ir_variant_field_type(IrType *plk, int j) {
    if (!plk) return NULL;
    return (plk->kind==IRT_STRUCT && j < plk->n_fields) ? plk->fields[j] : plk;
}
// ── STRING PATTERNS (spec 15) ────────────────────────────────────────────────────────────────
// `case s { "ab": … }` matches when s has the pattern's length and bytes. It lowers to the tests
// the spec's note describes: the length, then each byte, every failed test a branch to the next
// pattern. Each byte is read under `len == n`, so its bound is DISCHARGED by that guard rather
// than assumed; a fixed array whose length is not the pattern's never matches it. A string
// scrutinee had no lowering at all, and the whole `case` statement was dropped.
typedef struct { IrValue *data, *len; int64_t fixed; } IrStrScrut;   // fixed >= 0: an array
static bool ir_is_u8_string_type(IrType *t) {
    IrType *e = t ? t->elem : NULL;
    return t && (t->kind == IRT_SLICE || t->kind == IRT_ARRAY) &&
           e && e->kind == IRT_INT && e->bits == 8 && !e->is_signed;
}
// The scrutinee's bytes and length, computed once where it is evaluated, before any test.
static void ir_string_scrutinee(LowerCtx *c, IrValue *v, IrType *t, IrStrScrut *ss) {
    if (t->kind == IRT_SLICE) {
        ss->data = ir_slice_data(c->f, c->cur, v, t->elem);
        ss->len = ir_slice_len(c->f, c->cur, v); ss->fixed = -1;
    } else { ss->data = v; ss->len = NULL; ss->fixed = t->array_len; }
}
static void ir_match_string(LowerCtx *c, IrStrScrut *ss, Expr *pe, IrBlock *body, IrBlock *nxt) {
    int64_t n = pe->as.string_expr.length;
    IrType *usz = ir_type_int(c->a, 64, false), *u8 = ir_type_int(c->a, 8, false);
    if (ss->fixed >= 0) {
        if (ss->fixed != n) { ir_set_br(c->cur, nxt); return; }
    } else {
        IrBlock *bytes = ir_new_block(c->f);
        ir_set_br_cond(c->cur, ir_icmp(c->f, c->cur, IR_CMP_EQ, ss->len, ir_const_int(c->f, c->cur, n, usz)),
                       bytes, nxt);
        c->cur = bytes;
    }
    for (int64_t k = 0; k < n; k++) {
        IrBlock *next = ir_new_block(c->f);
        IrValue *ep = ir_elem_ptr(c->f, c->cur, ss->data, ir_const_int(c->f, c->cur, k, usz), u8);
        IrValue *by = ir_load(c->f, c->cur, ep, u8);
        IrValue *lit = ir_const_int(c->f, c->cur, (unsigned char)pe->as.string_expr.value[k], u8);
        ir_set_br_cond(c->cur, ir_icmp(c->f, c->cur, IR_CMP_EQ, by, lit), next, nxt);
        c->cur = next;
    }
    ir_set_br(c->cur, body);
}
// A union (`T | markers`): its variant 0 is the value, and an `else` past every marker holds that value.
static bool ir_sum_is_union(LowerCtx *c, const IrType *t) {
    if (!t || t->kind != IRT_SUM || !t->sname) return false;
    Id n; n.name = t->sname->name; n.length = t->sname->length;
    Decl *ed = ir_find_enum_decl(c, &n);
    return ed && ed->as.enum_decl.is_union;
}
// Branch on the outer tag test `eq` into `body`, threading the pattern's nested variant tests
// in between. Each sub-test sits in its own block, entered only once the outer tag is known,
// so IR_SUM_PAYLOAD is never emitted off its own variant. `c->cur` is left where the caller
// had it, so the caller's `c->cur = nxt` still means what it did.
static void ir_match_branch(LowerCtx *c, IrType *sumty, int k, Expr *pe, IrValue *v,
                            IrValue *eq, IrBlock *body, IrBlock *nxt) {
    IrType *plk = (sumty && k < sumty->n_fields) ? sumty->fields[k] : NULL;
    int nsub = 0;
    if (pe && pe->kind==EXPR_CALL && plk) {
        int j=0; for (ExprList *aa=pe->as.call_expr.args; aa; aa=aa->next, j++)
            if (ir_nested_variant_index(c, ir_variant_field_type(plk,j), aa->expr) >= 0) nsub++;
    }
    if (!nsub) { ir_set_br_cond(c->cur, eq, body, nxt); return; }
    IrBlock *keep = c->cur, *sub = ir_new_block(c->f);
    ir_set_br_cond(c->cur, eq, sub, nxt);
    c->cur = sub;
    int seen = 0, j = 0;
    for (ExprList *aa=pe->as.call_expr.args; aa; aa=aa->next, j++) {
        IrType *fty = ir_variant_field_type(plk, j);
        int vk = ir_nested_variant_index(c, fty, aa->expr);
        if (vk < 0) continue;
        IrValue *pv2 = ir_sum_payload(c->f, c->cur, v, k, j, fty);
        IrValue *stg = ir_sum_tag(c->f, c->cur, pv2);
        IrValue *skc = ir_const_int(c->f, c->cur, vk, stg->type);
        // ★ THE LAST VARIANT TAKES WHAT IS PAST IT. An enum that C made may hold a number that is no variant. Stored in a sum's
        // field it failed `Err(Good)` and `Err(Bad)` both, and went on to the arm of ANOTHER variant, which read that variant's
        // fields out of Err's: a slice made of numbers. The arms cover every variant, so with this they cover every number.
        IrValue *seq = ir_icmp(c->f, c->cur, vk == fty->n_fields - 1 ? IR_CMP_UGE : IR_CMP_EQ, stg, skc);
        seen++;
        IrBlock *tgt = (seen==nsub) ? body : ir_new_block(c->f);
        ir_set_br_cond(c->cur, seq, tgt, nxt);
        c->cur = tgt;
    }
    c->cur = keep;
}

// The variant name an expression names: `Shape.Circle` (member) or a bare/mangled `NotFound`.
static Id *ir_variant_name_of(Expr *e) {
    if (!e) return NULL;
    if (e->kind == EXPR_MEMBER)     return e->as.member_expr.member;
    if (e->kind == EXPR_IDENTIFIER) return e->as.identifier_expr.variant ? e->as.identifier_expr.variant->name
                                                                         : e->as.identifier_expr.id;
    return NULL;
}

// The integer type t is, through an alias, when its width is known; else NULL.
static Type *ir_sized_int(Type *t) {
    int bits; bool sgn;
    t = resolve_type_alias(t);
    return t && t->kind == TYPE_SIMPLE && parse_iN_uN(t, &bits, &sgn) ? t : NULL;
}

// A type alias `type Name = <base> [refinement…]` by (bare) name.
static Decl *ir_find_type_alias(LowerCtx *c, Id *name) {
    if (!name) return NULL;
    for (DeclList *d = c->globals; d; d = d->next) {
        Decl *dc = d->decl;
        if (!dc || dc->kind != DECL_TYPE_ALIAS) continue;
        Id *dn = dc->as.type_alias_decl.name;
        if (dn && dn->length == name->length &&
            strncmp(dn->name, name->name, (size_t)name->length) == 0) return dc;
    }
    return NULL;
}
// The alias's *runtime* base type — the leftmost leaf of the RHS (refinement
// constraints like `!= 0` are for the VRA, not the representation).
static IrType *ir_lower_type(LowerCtx *c, Type *t);              // fwd
static IrValue *ir_sum_optional_payload(LowerCtx *c, IrValue *v, int some_k);   // fwd
static IrValue *ir_clamp_refined(LowerCtx *c, IrValue *v, IrType *t);   // fwd
static IrType *ir_lower_type_impl(LowerCtx *c, Type *t);        // fwd (wrapped for the linear bit)

// Does a mutable borrow (`var x`) of this type have to travel as an ADDRESS for writes to
// reach the caller's storage? Yes for types that are COPIED (struct, scalar); no for a
// slice/array/pointer, which already carries a shared data pointer.
static bool ir_mut_by_address(const IrType *t);   // fwd
// ── A BORROW IS A POINTER, AND THE TYPE MUST SAY SO ─────────────────────────────────────
// A `var T` PARAMETER of a copied type has always been lowered to a pointer (see the param
// loop). A `var T` RETURN was not: its IR type was T, and the fact that it returns a reference
// was recorded as IrFunc.ret_borrows — a boolean beside the type, read by analysis/borrow.h and
// by nothing else. The IR was then ill-typed, `ret %1 : *i32` from a function typed i32, and
// every client that trusts types rather than the flag got it wrong. The IR's own C backend
// emitted an int32_t return and the write through the returned reference never reached the
// owner; src/emit/ was right only because it works from the AST.
//
// Same rule, same predicate, applied wherever a BINDING takes a borrow: the return type, and a
// local bound to one. Deliberately NOT folded into ir_lower_type — that is called for field
// types, element types and casts, where `var` means something else or nothing.
static IrType *ir_lower_borrow_binding_type(LowerCtx *c, Type *t) {
    IrType *lt = ir_lower_type(c, t);
    if (!t || t->mode != MODE_MUTABLE) return lt;
    if (ir_mut_by_address(lt)) {
        // COPIED types travel as an address, so the borrow IS a pointer and the type says so.
        IrType *ptr = ir_type_new(c->a, IRT_PTR); ptr->elem = lt; ptr->ptr_mut = true;
        ptr->borrowed = true;
        return ptr;
    }
    // A slice, array or pointer already carries a data pointer, so a mutable borrow of one
    // travels AS ITSELF — there is no wrapper whose shape could record the fact. Mark the type
    // instead, on a FRESH copy: `ir_lower_type` may hand back a structure another site shares,
    // and a borrow flag that leaked into a field or element type would make every value of
    // that type look like a reference. This is the case `IrFunc.ret_borrows` was really
    // covering, and the reason the fact needs a bit of its own rather than `ptr_mut`.
    IrType *cp = ir_type_new(c->a, lt->kind);
    *cp = *lt;
    cp->borrowed = true;
    return cp;
}

// Where the lowering stood before an argument, and whether that argument's parameter is a shared one.
typedef struct { IrBlock *b; IrInstr *at; bool shared; } IrArgAt;
// Was a call lowered since `p`? A new block counts: a `case` or an `else` in an argument, whose arms may hold one.
static bool ir_called_since(const IrArgAt *p, const IrBlock *cur) {
    if (p->b != cur) return true;
    for (const IrInstr *i = p->at ? p->at->next : cur->instrs; i; i = i->next) if (i->op == IR_CALL) return true;
    return false;
}
// `av`, operand k of n, was taken at at[k+1] by the call or constructor `made`: lent from there, when an operand
// after it calls something. `end`: the block the operands ended in.
static void ir_lend_operand(LowerCtx *c, const IrArgAt *at, int k, int n, IrValue *av, IrInstr *made, IrBlock *end) {
    if (k + 1 >= n || ir_ghost_mode > 0 || !av || !av->type) return;
    // an array is handed over by its address, whose type is a pointer for a local and the array's own for a
    // parameter and a field
    if (av->type->kind != IRT_SLICE && av->type->kind != IRT_ARRAY && (av->type->kind != IRT_PTR || av->type->is_raw)) return;
    if (!ir_called_since(&at[k + 1], end)) return;
    if (!made->line) { made->line = ir_cur_line; made->col = ir_cur_col; }
    ir_borrow_arg(c->f, at[k + 1].b, at[k + 1].at, av, made);
}
// Does a SHARED borrow of this parameter travel as an ADDRESS?
//
// The mutable case (`ir_mut_by_address`) has always said yes for COPIED types, because writes
// have to reach the caller's storage. The shared case said NO, and passed the aggregate BY
// VALUE — which is a COPY, and P1 forbids hidden copies outright: a shared borrow that copies
// its argument is not a borrow. It also left nothing for the backend to annotate, since
// `nonnull` and `access(read_only, n, m)` describe POINTER parameters, which is how the gap
// first showed up (D-50: `nonnull` short by 52, `access` short by 38).
//
// Only aggregates. A scalar is genuinely cheaper in a register and a copy of one is not
// observable; a slice/array/pointer already carries its data pointer. And only a SHARED
// binding: `mov` transfers ownership and must keep passing the value, or the callee would be
// consuming storage it does not own.
//
// ★ STRUCTS ONLY, AND THE REASON IS THE IR'S OWN DESIGN. A SUM's layout is deliberately NOT
// recorded here (chapter 0 §3: recording the niche would make a sum indistinguishable from a
// pointer with an odd range, and destroy the discrimination every analysis depends on) — so
// this rule cannot tell a tag-plus-payload aggregate from a NICHE-PACKED one. `*u8 | none` is
// exactly one pointer at run time, and passing its ADDRESS is strictly worse than passing it:
// an extra indirection for a word-sized value, plus a narrowing (`if x { use_it(x) }`) that
// now has to load before it can narrow. Measured: it broke that program's build.
//
// A struct is always a genuine aggregate, so the question does not arise for it. Sums wait for
// the LAYOUT PASS BELOW THE IR (plan item 2.2) — the same pass that has to exist before a
// second backend can agree with the first about niches. This is the first time that missing
// pass has blocked something concrete rather than being an argument.
static bool ir_shared_agg_by_address(const IrType *lt, const Type *declared) {
    if (!lt || !declared) return false;
    if (declared->mode != MODE_SHARED) return false;       // mov / var are the other rules
    return lt->kind == IRT_STRUCT;
}

static bool ir_mut_by_address(const IrType *t) {
    if (!t) return false;
    switch (t->kind) {
        // IRT_SUM belongs here and was missing. A sum is a COPIED aggregate exactly like a
        // struct — tag plus payload, or a niche-packed value — so a `var` borrow of one has to
        // travel as an address or the callee writes a local copy and the owner never sees it.
        // `proc mutate(var s Sh) { case s { Circle(r): s = Sh.Circle(r+1) ... } }` did exactly
        // that: the arm wrote the whole value back through what it thought was a reference,
        // the caller's `c` was unchanged, and the program returned 1 instead of 0
        // (`emit_gate`'s `adt_match_param_pass`). The old emitter was right because it works
        // from the AST, where the mode is still written down.
        //
        // The list is "types that are COPIED", and a sum was omitted because the predicate was
        // written when sums were not yet modelled — the same omission shape as the fixed-array
        // decay and the returned borrow: a case that simply was not there when the rule was.
        // ★ AND A VECTOR, AND A FUNCTION POINTER (mb1), the omission a third time: `func f(var v Vec(4, f32))
        // { v[2] = 9.0 }` wrote its own copy, on every leg alike, so nothing that compares them could see it. The
        // list is of every kind now, and a kind it does not name does not build.
        case IRT_SUM: case IRT_VECTOR: case IRT_FUNC:
        case IRT_STRUCT: case IRT_INT: case IRT_BOOL: case IRT_FLOAT: return true;
        // A slice, an array and a pointer carry an address, through which their elements are written; to assign a
        // whole `var` slice (E009) or a `var` pointer parameter (E100) is refused where it is written.
        case IRT_SLICE: case IRT_ARRAY: case IRT_PTR: return false;
        case IRT_UNIT: case IRT_NEVER: case IRT_ZINT: return false;   // no value to lend
    }
    return false;
}
static bool ir_name_int(const char *nm, int len, int *bits, bool *sgn);  // fwd
static IrType *ir_resolve_alias_base(LowerCtx *c, Decl *ad) {
    Expr *rhs = ad->as.type_alias_decl.expr;
    while (rhs && rhs->kind == EXPR_BINARY) rhs = rhs->as.binary_expr.left;  // leftmost leaf
    if (!rhs) return NULL;
    if (rhs->kind == EXPR_TYPE && rhs->as.type_expr.type_value)   // sema-resolved base type
        return ir_lower_type(c, rhs->as.type_expr.type_value);
    if (rhs->kind == EXPR_IDENTIFIER) {
        Id *nm = rhs->as.identifier_expr.id; int b; bool s;
        if (nm->length==4 && strncmp(nm->name,"bool",4)==0) return ir_type_bool(c->a);
        if (ir_name_int(nm->name, (int)nm->length, &b, &s)) return ir_type_int(c->a, b, s);
    }
    if (rhs->type) return ir_lower_type(c, rhs->type);           // any other resolved expr
    return NULL;
}
// B4: copy `base` and narrow it by the alias's literal relational constraints. Only literal
// RHS bounds are type-level: a constraint against another identifier is per-VALUE and stays
// in the assume channel where it belongs.
// The refinement clauses of an alias (`type Small = u8 < 200`) and of a struct FIELD
// (`v i32 >= 0 and <= 3`) are the same list in the same shape — both are filed on the DECL by
// sema, not on the type expression. Only the alias case was read, so a refined field lowered
// to a bare `i32` and `a[b.v]` could not be proven in bounds even though the old engine proves
// it from the same declaration. Taking the LIST rather than the Decl lets both callers in.
static IrType *ir_refine_int_type_from(LowerCtx *c, IrType *base, ExprList *constraints) {
    int64_t lo, hi;
    if (!constraints) return base;
    if (!irtype_int_range(base, &lo, &hi)) return base;
    int64_t nlo = lo, nhi = hi;
    bool ne = false; int64_t nek = 0;
    bool open = ir_above_i64(base);
    bool got = refine_apply_clauses(constraints, &nlo, &nhi, &open, &ne, &nek);   // ast.h: the one reader
    if (!got || nlo > nhi) return base;
    IrType *r = ir_type_new(c->a, IRT_INT);
    *r = *base;
    ir_set_ends(r, nlo, nhi, open);
    if (ne) { r->has_ne = true; r->refine_ne = nek; }
    return r;
}

static IrType *ir_refine_int_type(LowerCtx *c, IrType *base, Decl *ad) {
    if (!ad || ad->kind != DECL_TYPE_ALIAS) return base;
    return ir_refine_int_type_from(c, base, ad->as.type_alias_decl.constraints);
}

// Index of field `m` in an IRT_STRUCT (uses the IR type's own field table — no AST).
static int ir_field_index(IrType *st, Id *m, IrType **fty) {
    if (!st || st->kind != IRT_STRUCT || !m) return -1;
    for (int i = 0; i < st->n_fields; i++) {
        IrName *fn = st->field_names[i];   // IR-owned; compare against the AST member id
        if (fn && fn->length == m->length &&
            strncmp(fn->name, m->name, (size_t)m->length) == 0) {
            if (fty) *fty = st->fields[i];
            return i;
        }
    }
    return -1;
}

// ── type bridge: AST Type → IrType (core cases) ──────────────────────────────
static bool ir_name_int(const char *nm, int len, int *bits, bool *sgn) {
    if (len >= 2 && (nm[0]=='i'||nm[0]=='u')) {
        int b=0; bool ok=true;
        for (int k=1;k<len;k++){ if(nm[k]<'0'||nm[k]>'9'){ok=false;break;} b=b*10+(nm[k]-'0'); }
        if (ok && b>=1 && b<=64){ *bits=b; *sgn=(nm[0]=='i'); return true; }
    }
    struct { const char*n; int b; bool s; } al[] = {
        {"usize",64,false},{"isize",64,true},{"int",32,true},{NULL,0,false} };
    for (int i=0; al[i].n; i++)
        if ((int)strlen(al[i].n)==len && strncmp(nm,al[i].n,len)==0){ *bits=al[i].b; *sgn=al[i].s; return true; }
    return false;
}
// B5: tag the lowered type with the linearity qualifier (sema_type_is_linear is the
// front-end's linearity oracle; the fact is carried on the IR type so the linearity pass
// reads it WITHOUT the AST). Wrapper over the real lowering so every return path is tagged.
// An UPPER bound on sizeof(T) in the emitted C (I.121): exact for a primitive; for a struct or a sum,
// every field rounded up to 8 bytes plus 8 of padding. Lain leaves C layout to the C compiler, and
// the bound only has to keep `n * sizeof(T)` from wrapping, so it is never BELOW the real size: it
// saturates at 2^64, past SIZE_MAX, where the only length left is 0. (It capped at 2^40, so a
// struct of 1.1e12 bytes got a bound 65 times too weak, Handwriting.)
static __int128 ir_size_upper(const IrType *t, int depth) {
    __int128 cap = (__int128)1 << 64;
    if (!t || depth > 64) return cap;       // 16, raised past the type-nesting limit
    switch (t->kind) {
        case IRT_INT:   return t->bits <= 8 ? 1 : t->bits <= 16 ? 2 : t->bits <= 32 ? 4 : 8;
        case IRT_FLOAT: return t->float_bits <= 32 ? 4 : 8;
        case IRT_BOOL:  return 1;
        case IRT_PTR: case IRT_FUNC: return 8;
        case IRT_SLICE: return 16;
        case IRT_ARRAY: case IRT_VECTOR: {
            __int128 e = ir_size_upper(t->elem, depth + 1), n = t->array_len > 0 ? t->array_len : 1;
            return (e > 0 && n > cap / e) ? cap : e * n;          // saturating: e, n <= 2^64
        }
        case IRT_STRUCT: case IRT_SUM: {
            __int128 s = 8;
            for (int k = 0; k < t->n_fields; k++) {
                __int128 f = t->fields[k] ? ir_size_upper(t->fields[k], depth + 1) : 0;
                s += (f + 7) / 8 * 8;
                if (s > cap) return cap;
            }
            return s;
        }
        case IRT_UNIT: case IRT_NEVER: return 1;              // no value: C gives it no bytes
        default: return cap;                                  // unknown: assume the worst
    }
}
static void ir_scache_put(LowerCtx *c, Decl *d, IrType *r) {
    if (c->scache_n == c->scache_cap) {
        int cap = c->scache_cap ? c->scache_cap * 2 : 64;
        Decl **nd = arena_push_many_aligned(c->a, Decl*, cap);
        IrType **nt = arena_push_many_aligned(c->a, IrType*, cap);
        for (int i = 0; i < c->scache_n; i++) { nd[i] = c->scache_decl[i]; nt[i] = c->scache_type[i]; }
        c->scache_decl = nd; c->scache_type = nt; c->scache_cap = cap;
    }
    c->scache_decl[c->scache_n] = d; c->scache_type[c->scache_n++] = r;
}
static IrType *ir_lower_type(LowerCtx *c, Type *t) {
    IrType *r = ir_lower_type_impl(c, t);
    if (r && r->kind == IRT_SLICE && t && t->mode != MODE_OWNED) return r;      // a view, whatever its elements own
    if (r && t && sema_type_is_linear(t)) {
        // ★ `mov` ON A USE IS NOT A PROPERTY OF THE TYPE (I.93). Lowering caches one IrType per
        // struct/enum per function, and setting `linear` on it because ONE use was written
        // `mov` made every value of that type in the function linear: `func f(mov k Counter)
        // { a = Counter(1); b = a; d = a }` refused `d = a` (E001). When it is the `mov` that
        // makes the type linear, the use gets its own linear copy; a type linear by its
        // declaration (a `mov` field inside) stays marked on the shared type, since every value
        // of it is linear.
        if (t->mode == MODE_OWNED) {
            Type plain = *t; plain.mode = MODE_SHARED;
            if (!sema_type_is_linear(&plain)) {
                IrType *cp = ir_type_new(c->a, r->kind); *cp = *r; cp->linear = true;
                // An owned UNION owns the value it may hold (ou1): its payload is linear on this
                // use, so the value `if x` or a `case` takes out is tracked and must be released.
                if (cp->kind == IRT_SUM && cp->n_fields >= 1 && cp->fields && cp->fields[0] &&
                    cp->field_names && cp->field_names[0] && cp->field_names[0]->length == 9 &&
                    memcmp(cp->field_names[0]->name, "__payload", 9) == 0) {
                    IrType **nf = arena_push_many_aligned(c->a, IrType*, cp->n_fields);
                    for (int k = 0; k < cp->n_fields; k++) nf[k] = cp->fields[k];
                    IrType *pay = ir_type_new(c->a, nf[0]->kind); *pay = *nf[0];
                    if (pay->kind == IRT_STRUCT && pay->n_fields == 1 && pay->fields && pay->fields[0]) {
                        IrType **pf = arena_push_many_aligned(c->a, IrType*, 1);
                        IrType *v = ir_type_new(c->a, pay->fields[0]->kind); *v = *pay->fields[0];
                        if (v->kind != IRT_STRUCT && v->kind != IRT_SUM && v->kind != IRT_ARRAY) v->linear = true;
                        pf[0] = v; pay->fields = pf;
                    }
                    pay->linear = true;
                    nf[0] = pay; cp->fields = nf;
                }
                return cp;
            }
        }
        r->linear = true;
    }
    return r;
}
// ★ WHAT A PARAMETER IS AT RUN TIME, for a function's type as for its definition (fa2). A `var`
// borrow of a copied type and a shared borrow of a struct travel as an address. The definition and
// a direct call knew that, while a function TYPE listed its parameters by value, so a call through a
// pointer passed a struct where the callee read an address (SEGV), and an int where a `var` one did.
static IrType *ir_param_type(LowerCtx *c, Type *t) {
    IrType *pt = ir_lower_type(c, t);
    bool mut = t && t->mode == MODE_MUTABLE && ir_mut_by_address(pt);
    if (!mut && !ir_shared_agg_by_address(pt, t)) return pt;
    IrType *ptr = ir_type_new(c->a, IRT_PTR);
    ptr->elem = pt; ptr->ptr_mut = mut; ptr->borrowed = true;
    return ptr;
}
// ★ A WRITTEN LENGTH IS KEPT, OR IT IS REFUSED (kl1). `u8[<= 4]` and `u8[n]` were read everywhere a type stands and kept on a
// parameter, a struct's field and a run-time array alone: `r u8[<= 4] = t[0..8]` had eight elements. A function's result keeps its
// own now (ir_ret_len). The other places refuse it.
static bool ir_sized_slice(const Type *t) { return t && t->kind == TYPE_ARRAY && t->array_len < 0 && t->size_expr; }
static void ir_refuse_len(const Type *t, const char *where, isize line, isize col) {
    if (!ir_sized_slice(t)) return;
    if (t->size_of_param) {
        fprintf(stderr, "[E132] Error Ln %li, Col %li: a type parameter `T` given `a[i..j]` is a slice of exactly `j - i` elements, a length "
                "that only the caller can name. For a slice of any length, write `s T[]` and `T[]`.\n", (long)line, (long)col);
        diagnostic_show_line(line, col);
        exit(1);
    }
    fprintf(stderr, "[E132] Error Ln %li, Col %li: the length written in the type of %s would be silently ignored. A slice's length "
            "is kept on a parameter (`s u8[<= 4]`), on a function's result and on a field of a struct. Here, write `u8[]` and test "
            "`.len` where it matters.\n", (long)line, (long)col, where);
    diagnostic_show_line(line, col);
    exit(1);
}
static void ir_field_facts(LowerCtx *c, IrType *r);
static IrType *ir_lower_type_impl(LowerCtx *c, Type *t) {
    if (!t) return ir_type_new(c->a, IRT_UNIT);
    // `T | m1 | m2` — an error union. It had NO case here at all, so it silently lowered to
    // its payload type T and every marker vanished: `try` and `else` had nothing to test and
    // became opaque placeholders, which is the whole `errors/` family. It is a SUM: variant 0
    // carries T, one empty variant per marker. The LAYOUT — a tagged pair, or the old
    // backend's niche where markers are out-of-range values of T — is deliberately not
    // recorded, exactly as for a named enum: that is the backend's choice, not the IR's.
    if (t->kind == TYPE_FUNC) {
        IrType *ft = ir_type_new(c->a, IRT_FUNC);
        ft->fn_row = t->func_effects;            // the arrow's effect bound, as a row
        ft->elem = t->element_type ? ir_lower_type(c, t->element_type) : NULL;
        int n = 0; for (TypeList *p = t->func_params; p; p = p->next) n++;
        ft->n_fields = n;
        ft->fields = arena_push_many_aligned(c->a, IrType*, n > 0 ? n : 1);
        // each parameter's MODE too (fm1): a shared or `var` parameter is lent, and a call through
        // the pointer leaves the argument with the caller (IrType.fn_lent)
        int k = 0; for (TypeList *p = t->func_params; p; p = p->next, k++) {
            ft->fields[k] = ir_param_type(c, p->type);
            if (k < 64 && p->type && p->type->mode != MODE_OWNED) ft->fn_lent |= 1ull << k;
            if (k < 64 && p->type && p->type->mode == MODE_MUTABLE) ft->fn_var |= 1ull << k;
        }
        return ft;
    }
    if (t->kind == TYPE_VECTOR) {
        IrType *v = ir_type_new(c->a, IRT_VECTOR);
        v->elem = ir_lower_type(c, t->element_type);
        v->array_len = t->array_len;                 // the lane count
        return v;
    }
    if (t->kind == TYPE_UNION) {
        // Sema already lowers a union to a real, NAMED enum (`__U_<T>_<m1>_<m2>`, one payload
        // variant plus one empty variant per marker) and rewrites most references to it — but
        // not all: a call site could still carry the raw TYPE_UNION, and with no case here it
        // fell through to the payload type, so `try`/`else` had nothing to test.
        //
        // Find sema's enum rather than synthesising a second type for the same union: two
        // structurally-identical-but-distinct IrTypes is worse than none, because the call's
        // result then does not match the callee's declared return.
        // ★ BY SEMA'S OWN NAME, WHICH INCLUDES THE VALUE TYPE (I.106). This matched the MARKER
        // NAMES alone, so `*u8 | NotFound` and `Small | NotFound` were one union here: a call to
        // the second stored its byte in the first's pointer, and gcc refused the C.
        // ★ BY IDENTITY FIRST (I.172, chain 5): an enum's name may have been made unique
        // (`__U_..._2`), so recomputing it can name another union's enum. By name only when the
        // union's value type is not yet resolved as sema compared it.
        Decl *same = union_find_lowered(t);
        if (same) {
            Type tt; memset(&tt, 0, sizeof tt); tt.mode = MODE_SHARED; tt.kind = TYPE_SIMPLE; tt.base_type = same->as.enum_decl.type_name;
            return ir_lower_type(c, &tt);
        }
        char un[256]; union_mangled_name(t, un, sizeof un);
        size_t ul = strlen(un);
        for (DeclList *d = c->globals; d; d = d->next) {
            Decl *ed = d->decl;
            if (!ed || ed->kind != DECL_ENUM || !ed->as.enum_decl.is_union) continue;
            Id *en = ed->as.enum_decl.type_name;
            if (!en || (size_t)en->length != ul || strncmp(en->name, un, ul) != 0) continue;
            Type tt; memset(&tt, 0, sizeof tt); tt.mode = MODE_SHARED; tt.kind = TYPE_SIMPLE; tt.base_type = en;
            return ir_lower_type(c, &tt);              // the ENUM path: cached, named, shared
        }
        return ir_lower_type(c, t->element_type);      // no enum found: the payload alone
    }
    switch (t->kind) {
        case TYPE_SIMPLE: {
            if (t->base_type) {
                int len=(int)t->base_type->length; const char *nm=t->base_type->name;
                if (len==4 && strncmp(nm,"bool",4)==0) return ir_type_bool(c->a);
                // f32/f64 were not recognised at all, so a float local's slot lowered to an
                // opaque pointer and every float value in the program was lost.
                if (len==3 && nm[0]=='f' && nm[1]=='3' && nm[2]=='2') return ir_type_float(c->a,32);
                if (len==3 && nm[0]=='f' && nm[1]=='6' && nm[2]=='4') return ir_type_float(c->a,64);
                // `float` is the third spelling and was missing, so a `var f float` slot
                // lowered to an opaque pointer and gcc refused the assignment outright.
                // Mapped to f32 to MATCH THE EMITTED C the corpus runs against — note the
                // front end disagrees with itself here (typecheck.h calls `float` an alias of
                // f64 while the old backend emits C `float`); recorded rather than silently
                // picked, because the two give different results for a large value.
                if (len==5 && strncmp(nm,"float",5)==0) return ir_type_float(c->a,32);
                // `void` is the unit type, which has no value. Lowered as an unknown name it became
                // an unnamed struct, which the emitter prints as `void*`, so `*void` was `void**`:
                // `extern func free(p mov *void)` declared `void free(void**)` and gcc warned that it
                // conflicts with the builtin (I.150, Documentation, measuring spec 07's C mapping).
                if (len==4 && strncmp(nm,"void",4)==0) return ir_type_new(c->a, IRT_UNIT);
                int b; bool s;
                if (t->int_width_cache>0) return ir_type_int(c->a, t->int_width_cache, t->int_signed_cache);
                if (ir_name_int(nm,len,&b,&s)) return ir_type_int(c->a, b, s);
            }
            // a type alias → its runtime base type (refinements are the VRA's concern)
            Decl *ad = ir_find_type_alias(c, t->base_type);
            if (ad && c->const_depth < 32) {
                c->const_depth++;
                IrType *r = ir_resolve_alias_base(c, ad);
                c->const_depth--;
                // B4: the alias's CONSTRAINT is a property of the type — carry it, do not
                // discard it. `type Small = u8 < 200` was resolving to a bare `u8`, so a
                // value of type Small was indistinguishable from any other u8.
                if (r && r->kind == IRT_INT) r = ir_refine_int_type(c, r, ad);
                if (r) return r;
            }
            // a named ENUM → a self-contained IRT_SUM (variant table). Payload-carrying
            // variants get an IRT_STRUCT payload; payload-less ones get NULL. The LAYOUT
            // (tag+union vs niche) is deliberately not recorded — that is the backend's.
            Decl *ed = ir_find_enum_decl(c, t->base_type);
            if (ed) {
                for (int i=0;i<c->scache_n;i++) if (c->scache_decl[i]==ed) return c->scache_type[i];
                IrType *r = ir_type_new(c->a, IRT_SUM);
                Id *enm = ed->as.enum_decl.type_name;
                if (enm) r->sname = ir_intern(c->a, enm->name, enm->length);
                r->sum_backing_bits = ed->as.enum_decl.backing_bits;   // the parser checked it
                r->ordered_decl = ed->as.enum_decl.is_ordered;          // [ordered]: every payload
                if (ed->as.enum_decl.is_union) {     // `T | markers`: the payload is variant 0
                    bool bare = true;
                    for (Variant *v = ed->as.enum_decl.variants ? ed->as.enum_decl.variants->next : NULL;
                         v; v = v->next) if (v->fields) bare = false;
                    r->sum_niche_mandatory = bare;
                }
                ir_scache_put(c, ed, r);
                int nv=0; for (Variant *v = ed->as.enum_decl.variants; v; v=v->next) nv++;
                r->n_fields    = nv;
                r->fields      = arena_push_many_aligned(c->a, IrType*, nv>0?nv:1);
                r->field_names = arena_push_many_aligned(c->a, IrName*, nv>0?nv:1);
                int i=0;
                for (Variant *v = ed->as.enum_decl.variants; v; v=v->next, i++) {
                    r->field_names[i] = v->name ? ir_intern(c->a, v->name->name, v->name->length) : NULL;
                    int nf=0; for (DeclList *fl=v->fields; fl; fl=fl->next)
                        if (fl->decl && fl->decl->kind==DECL_VARIABLE) nf++;
                    if (nf == 0) { r->fields[i] = NULL; continue; }   // a payload-less variant
                    IrType *pt = ir_type_new(c->a, IRT_STRUCT);
                    pt->sname = r->field_names[i];
                    pt->n_fields = nf;
                    pt->fields      = arena_push_many_aligned(c->a, IrType*, nf);
                    pt->field_names = arena_push_many_aligned(c->a, IrName*, nf);
                    int j=0; for (DeclList *fl=v->fields; fl; fl=fl->next) {
                        if (!fl->decl || fl->decl->kind!=DECL_VARIABLE) continue;
                        ir_refuse_len(fl->decl->as.variable_decl.type, "a variant's payload", fl->decl->line, fl->decl->col);
                        // A variant field's refinement is its type's, exactly as a struct field's
                        // is (below): the payload's narrowing at construction is checked into it,
                        // and a read of the payload may assume it (I.66).
                        pt->fields[j] = ir_refine_int_type_from(c,
                                            ir_lower_type(c, fl->decl->as.variable_decl.type),
                                            fl->decl->as.variable_decl.constraints);
                        Id *fn = fl->decl->as.variable_decl.name;
                        pt->field_names[j] = fn ? ir_intern(c->a, fn->name, fn->length) : NULL;
                        j++;
                    }
                    r->fields[i] = pt;
                }
                return r;
            }
            // a named struct → a self-contained IRT_STRUCT (lowered field table)
            Decl *sd = ir_find_struct_decl(c, t->base_type);
            if (sd) {
                for (int i=0;i<c->scache_n;i++) if (c->scache_decl[i]==sd) return c->scache_type[i];
                IrType *r = ir_type_new(c->a, IRT_STRUCT);
                Id *snm = sd->as.struct_decl.name;                    // intern the struct name
                if (snm) r->sname = ir_intern(c->a, snm->name, snm->length);
                r->packed_decl = sd->as.struct_decl.is_packed;       // layout.h decides the rest
                r->ordered_decl = sd->as.struct_decl.is_ordered;
                ir_scache_put(c, sd, r);
                int nf=0; for (DeclList *fl=sd->as.struct_decl.fields; fl; fl=fl->next)
                    if (fl->decl && fl->decl->kind==DECL_VARIABLE) nf++;
                r->n_fields = nf;
                r->fields       = arena_push_many_aligned(c->a, IrType*, nf>0?nf:1);
                r->field_names  = arena_push_many_aligned(c->a, IrName*, nf>0?nf:1);
                int i=0; for (DeclList *fl=sd->as.struct_decl.fields; fl; fl=fl->next) {
                    if (!fl->decl || fl->decl->kind!=DECL_VARIABLE) continue;
                    r->fields[i]      = ir_refine_int_type_from(c,
                                            ir_lower_type(c, fl->decl->as.variable_decl.type),
                                            fl->decl->as.variable_decl.constraints);
                    Id *fnm = fl->decl->as.variable_decl.name;
                    r->field_names[i] = fnm ? ir_intern(c->a, fnm->name, fnm->length) : NULL;
                    i++;
                }
                ir_field_facts(c, r);
                return r;
            }
            return ir_type_new(c->a, IRT_STRUCT);   // unresolved named type — opaque
        }
        case TYPE_ARRAY: {
            IrType *el = ir_lower_type(c, t->element_type);
            if (el && el->kind == IRT_ARRAY) sema_nested_array_error(ir_cur_line, ir_cur_col);
            if (el && el->kind == IRT_VECTOR) sema_array_of_vectors_error(ir_cur_line, ir_cur_col);
            if (t->array_len >= 0) { IrType *r=ir_type_new(c->a,IRT_ARRAY); r->elem=el; r->array_len=t->array_len; return r; }
            IrType *r=ir_type_new(c->a,IRT_SLICE); r->elem=el; return r;   // dynamic → slice
        }
        case TYPE_SLICE: { IrType *r=ir_type_new(c->a,IRT_SLICE); r->elem=ir_lower_type(c,t->element_type);
            if (r->elem && r->elem->kind == IRT_ARRAY) sema_nested_array_error(ir_cur_line, ir_cur_col);
            if (r->elem && r->elem->kind == IRT_VECTOR) sema_array_of_vectors_error(ir_cur_line, ir_cur_col);
            r->sentinel=t->has_sentinel; return r; }
        case TYPE_POINTER:{ IrType *r=ir_type_new(c->a,IRT_PTR); r->elem=ir_lower_type(c,t->element_type); r->ptr_mut=t->pointee_mutable; r->is_raw=true; r->is_volatile=t->pointee_volatile; return r; }   // `*T` is unsafe: no exclusivity to promise
        default: return ir_type_new(c->a, IRT_UNIT);
    }
}

// ★ WHAT `unsafe` WAIVES, STATED IN THE IR: AN OPERATION THROUGH A RAW POINTER, AND NOTHING ELSE
// (uw1). A raw pointer carries no length and no proof that it points at anything, so a read or a
// write through one, an index into one (`@load(V, p, i)` on a `*u8`), a slice over one and a cast
// between a pointer and an integer have no safe spelling; nor has a direct `s.Variant.field`
// (E125), whose variant only the programmer knows. Each is marked `unchecked` (the check is
// skipped, and failing it is undefined) and `waived` (the block's line, for --trust-report);
// ir_waivable below says which. Everything else in the block is lowered and owed exactly as
// outside it: an index into an array or a slice, an overflow, a narrowing (an `as`, or where a
// value lands), a divisor, a shift amount and a float conversion all have a safe spelling (an
// in-guard, `+%` `+?` `as%` `as|` `as?`, a guard). Until uw1 the block waived all of them, and
// unsigned arithmetic and casts in it wrapped (I.69): the easiest way around prove-or-reject,
// and a waived value was mis-modelled by the analyses after it (I.60).
static isize ir_waive_line = 0;     // the `unsafe` block being waived (IrInstr.waived)
static void ir_waive(IrInstr *i) {
    if (!i->waived) i->waived = (int32_t)ir_waive_line;
    i->unchecked = true;
}

// forward
// ★ AN IMMUTABLE BINDING'S STORAGE IS IMMUTABLE BY ANY PATH. sema refuses a write that NAMES it
// (`a[0] = 9`, E009), but a slice of it kept in a `var` binding or handed back by a call was
// written freely: `var s = xs[0..2]  s[0] = 9` changed `xs`. What lowering emits for the binding
// is its initialisation; everything it emitted is stamped with one seal (ir.h), and a write
// that reaches the storage from anywhere else is refused (borrow.h) and, at run time, a proof
// failure in the interpreter. A module constant's per-use copy is sealed the same way.
static int32_t ir_seal_next = 0;
typedef struct { IrBlock *b0; IrInstr *t0; IrBlock *last; } IrSealMark;
static IrSealMark ir_seal_open(LowerCtx *c) {
    IrSealMark m = { c->cur, c->cur ? c->cur->instrs_tail : NULL, c->f->blocks_tail };
    return m;
}
static void ir_seal_stamp(IrInstr *i, int32_t id) {
    if (!i->seal && (i->op == IR_ALLOCA || i->op == IR_STORE || i->op == IR_CALL)) i->seal = id;
}
static void ir_seal_close(LowerCtx *c, IrSealMark m) {        // an inner seal keeps its own id
    int32_t id = ++ir_seal_next;
    if (m.b0) for (IrInstr *i = m.t0 ? m.t0->next : m.b0->instrs; i; i = i->next) ir_seal_stamp(i, id);
    for (IrBlock *b = m.last ? m.last->next : c->f->blocks; b; b = b->next)
        if (b != m.b0) for (IrInstr *i = b->instrs; i; i = i->next) ir_seal_stamp(i, id);
}
static IrValue *ir_lower_expr(LowerCtx *c, Expr *e);
// Coerce a value into the representation a DECLARED slot asks for. Two coercions the
// language performs implicitly and the IR must make explicit:
//   slice → pointer   a string literal is a `u8[:0]`; a `*u8` field wants its DATA pointer,
//                     and storing the two-word slice there is wrong at the ABI, not merely
//                     ill-typed in the emitted C.
//   array → slice     a fixed array decays where a slice is expected.
// The call path grew both of these one at a time; naming them once is what lets STRUCT and
// VARIANT construction have them too — `OptionByte.Some("hi")` needed exactly this.
//
// ★ ONE relation, applied at EVERY boundary: call argument, struct and variant construction,
// typed declaration, assignment, return. Until 2026-09-28 the call path kept its own copy (the
// only complete one) and struct construction, declaration, assignment and return had none —
// `W(buf, 7)` built `(W){ buf, 7 }` and C's brace elision put 7 in the slice's LENGTH.
// A lane's value in the lane's type (vz1): a narrowing owes that it fits, as a store into an array's element does.
static IrValue *ir_coerce_repr(LowerCtx *c, IrValue *v, IrType *want, Expr *src);
static IrValue *ir_lane_as(LowerCtx *c, IrValue *v, IrType *lane, Expr *src) {
    if (!v || !v->type || !lane) return v;
    if (lane->kind != IRT_INT || v->type->kind != IRT_INT) return ir_coerce_repr(c, v, lane, src);
    if (v->type->bits == lane->bits && v->type->is_signed == lane->is_signed) return v;
    // A constant that fits is one of the lane's type (uw1e): `-1` too, and what a divisor or a shift amount given
    // per lane is read from.
    IrInstr *d = NULL;
    for (IrInstr *i = c->cur ? c->cur->instrs : NULL; i; i = i->next) if (i->result == v) d = i;
    if (d && d->op == IR_CONST && v->type->bits <= 64 && lane->bits >= 1 && lane->bits <= 64 &&
        (v->type->is_signed || v->type->bits < 64)) {
        __int128 x = d->aux.imm, lo = lane->is_signed ? -((__int128)1 << (lane->bits - 1)) : 0;
        __int128 hi = lane->is_signed ? ((__int128)1 << (lane->bits - 1)) - 1 : ((__int128)1 << lane->bits) - 1;
        if (x >= lo && x <= hi) return ir_const_int(c->f, c->cur, (int64_t)x, lane);
    }
    IrInstr *cv = ir_instr(c->f, IR_CAST, lane, 1); cv->operands[0] = v;
    cv->aux.cast_kind = v->type->bits > lane->bits ? IR_CAST_TRUNC : v->type->bits < lane->bits
                      ? (v->type->is_signed ? IR_CAST_SEXT : IR_CAST_ZEXT) : IR_CAST_BITCAST;
    cv->wrap = IR_WRAP_CHECK;
    ir_emit(c->cur, cv);
    return cv->result;
}
// An array literal of exactly N elements, built as the N-lane vector `vt` (NULL otherwise).
static IrValue *ir_lower_vec_literal(LowerCtx *c, Expr *lit, IrType *vt) {
    int n = 0; for (ExprList *el = lit->as.array_literal_expr.elements; el; el = el->next) n++;
    if (n <= 0 || n != (int)vt->array_len) return NULL;
    IrValue **lanes = arena_push_many_aligned(c->a, IrValue*, n);
    int k = 0;
    for (ExprList *el = lit->as.array_literal_expr.elements; el; el = el->next, k++)
        { Expr *x = el->expr; lanes[k] = ir_lane_as(c, ir_lower_expr(c, x), vt->elem, x); }
    return ir_struct_new(c->f, c->cur, vt, lanes, n);
}
static IrValue *ir_coerce_repr(LowerCtx *c, IrValue *v, IrType *want, Expr *src) {
    if (!v || !v->type || !want) return v;
    // An f32 in an f64 slot is converted (exactly): the slot's value is an f64 in the IR too (sv1).
    // The other way is written `as f32`, or is a literal, which sema types f32 (check_conversion).
    if (want->kind==IRT_FLOAT && v->type->kind==IRT_FLOAT && want->float_bits > v->type->float_bits) {
        IrInstr *cv = ir_instr(c->f, IR_CAST, want, 1);
        cv->operands[0] = v; cv->aux.cast_kind = IR_CAST_BITCAST;      // as `x as f64` lowers
        ir_emit(c->cur, cv);
        return cv->result;
    }
    // A vector comparison's MASK has signed lanes of the operands' width (ir_icmp: the ISA's
    // convention); Lain types it as the operands' vector. Where the two met — `var m u8x16 =
    // a == 7`, an argument, a field, a return — the C was `Vec_16_u8 = Vec_16_i8`, which gcc
    // refuses. Same shape, integer lanes, different signedness: a bit-cast.
    if (want->kind==IRT_VECTOR && v->type->kind==IRT_VECTOR && want->array_len==v->type->array_len &&
        want->elem && v->type->elem && want->elem->kind==IRT_INT && v->type->elem->kind==IRT_INT &&
        want->elem->bits==v->type->elem->bits && want->elem->is_signed!=v->type->elem->is_signed) {
        IrInstr *cv = ir_instr(c->f, IR_CAST, want, 1);
        cv->operands[0] = v; cv->aux.cast_kind = IR_CAST_BITCAST;
        ir_emit(c->cur, cv);
        return cv->result;
    }
    // An ARRAY LITERAL where a VECTOR is wanted — `Pair([5, 6, 7, 8], 9)` into a u32x4 field.
    // The literal types as an array and was materialised as one, so the field received the
    // array's BASE POINTER: garbage lanes under gcc, and C clang refuses. Only a declaration
    // built the vector (from its declared type). Here the lanes are read back out of the
    // materialised array, so no element expression is evaluated twice.
    if (want->kind==IRT_VECTOR && src && src->kind==EXPR_ARRAY_LITERAL &&
        (v->type->kind==IRT_PTR || v->type->kind==IRT_ARRAY) && v->type->elem) {
        int n = 0; for (ExprList *el = src->as.array_literal_expr.elements; el; el = el->next) n++;
        if (n == (int)want->array_len && n > 0) {
            IrValue **lanes = arena_push_many_aligned(c->a, IrValue*, n);
            for (int k = 0; k < n; k++) {
                IrValue *ix = ir_const_int(c->f, c->cur, k, ir_type_int(c->a,64,false));
                IrValue *p  = ir_elem_ptr(c->f, c->cur, v, ix, v->type->elem);
                lanes[k] = ir_load(c->f, c->cur, p, v->type->elem);
            }
            return ir_struct_new(c->f, c->cur, want, lanes, n);
        }
    }
    if (want->kind==IRT_PTR && v->type->kind==IRT_SLICE)
        return ir_slice_data(c->f, c->cur, v, want->elem ? want->elem : v->type->elem);
    // A decayed array's base points at an ELEMENT; a pointer to a whole slice or struct (a `var`
    // parameter's value) is not an array and must not be rewrapped as a zero-length one. The
    // SOURCE's type says which: an array of structs decays to a pointer to a struct too.
    bool src_arr = src && src->type && src->type->kind == TYPE_ARRAY;
    bool elem_ptr = v->type->kind==IRT_PTR && (src_arr ||
                    !(v->type->elem && (v->type->elem->kind==IRT_SLICE || v->type->elem->kind==IRT_STRUCT)));
    if (want->kind==IRT_SLICE && (elem_ptr || v->type->kind==IRT_ARRAY)) {
        IrValue *data = v;
        int64_t ne;
        if (v->type->kind==IRT_ARRAY) {
            // ★ A FIXED-ARRAY PARAMETER IS AN ARRAY VALUE, not a pointer, and its length is IN
            // the type — better than the pointer case's reading of the AST.
            ne = v->type->array_len;
            IrValue *z = ir_const_int(c->f, c->cur, 0, ir_type_int(c->a,64,false));
            data = ir_elem_ptr(c->f, c->cur, v, z, v->type->elem);
        } else {
            ne = (src && src->type && src->type->kind==TYPE_ARRAY) ? src->type->array_len : 0;
        }
        IrValue *ln = ir_const_int(c->f, c->cur, ne, ir_type_int(c->a,64,false));
        return ir_make_slice(c->f, c->cur, data, ln, want->elem);
    }
    return v;
}


// ★ THE VALUE OF AN ARM, which a `case` or an `else` stores into the cell its arms share (hole 48).
// An array-typed IR value is the elements, as a struct's is its fields; an address has a pointer type.
// Lowering a local array or an array literal gives its storage, so an arm `d` stored d's ADDRESS into
// the cell: the C read the pointer's bytes as elements. The arm reads the array here.
// `*p` lowers to its first element's address, which does not say how many there are: the array is read through p.
static IrValue *ir_arm_value(LowerCtx *c, Expr *arm, IrType *want) {
    if (arm && arm->kind==EXPR_DEREF && want && want->kind==IRT_ARRAY) {
        IrValue *p = ir_lower_expr(c, arm->as.deref_expr.expr);
        if (p && p->type && p->type->kind==IRT_PTR && p->type->elem && p->type->elem->kind==IRT_ARRAY)
            return ir_load(c->f, c->cur, p, want);
        return ir_opaque_expr(c, want, false, "array-arm-through-pointer", NULL, NULL);
    }
    if (sema_never_yields(arm)) {                       // `else: panic("no")`: no value, and the path ends here
        ir_lower_expr(c, arm); ir_set_unreachable(c->cur);
        return NULL;
    }
    IrValue *v = arm ? ir_coerce_repr(c, ir_lower_expr(c, arm), want, arm) : NULL;
    if (v && v->type && want && want->kind==IRT_ARRAY && v->type->kind==IRT_PTR)
        v = ir_load(c->f, c->cur, v, want);
    return v;
}

static void ir_lower_flush_defers(LowerCtx *c);   // fwd (try/else propagate through it)
static void     ir_lower_stmts(LowerCtx *c, StmtList *body);
static void     ir_lower_narrowed(LowerCtx *c, StmtList *body, Id *id, IrLocal *orig);
// Does this function own the scrutinee? A lent one's payload is its owner's.
static bool ir_scrutinee_owned(LowerCtx *c, Expr *val) {
    if (!val) return false;
    if (val->kind == EXPR_MOVE || val->kind == EXPR_CALL) return true;
    if (val->kind != EXPR_IDENTIFIER) return false;
    IrLocal *l = ir_env_find(c, val->as.identifier_expr.id);
    return l && ((l->slot && l->slot->owns) || (l->param && l->param->owns));
}
// Does it only look at it? `case &x`, which lends x for the match, and without the `&` a `case` on what nobody can change
// before the function returns: a parameter that is lent as shared, a payload of a lent sum. NOT a `var` parameter or what a
// `var` reference refers to: `case u { Value(r): change(var u)  look(r) }` states no loan, and r is a copy of what is gone.
static bool ir_scrutinee_lent(LowerCtx *c, Expr *val, bool borrowed) {
    if (borrowed) return true;
    IrLocal *l = val && val->kind == EXPR_IDENTIFIER ? ir_env_find(c, val->as.identifier_expr.id) : NULL;
    if (!l) return false;
    if (l->lent) return true;
    if (l->param) return !l->param->owns && l->param->type && l->param->type->kind == IRT_SUM && l->param_at >= 0;
    if (!l->slot || l->slot->owns || l->param_at < 0) return false;
    for (IrParam *p = c->f->params; p; p = p->next)
        if (p->value == l->slot) return p->value->type && !p->value->type->ptr_mut;      // by address: shared or `var`
    return true;                                                                       // the home of a sum that came by value
}
static void ir_lend_payloads(LowerCtx *c, IrLocal *outer) {
    for (IrLocal *l = c->locals; l && l != outer; l = l->next) if (l->param) l->lent = true;
}
// `case &x`: the scrutinee's load, just emitted, is lent for the match (IrInstr.lent). Returns the place it was read from: a
// name, a field, an element, what a reference refers to. The loan is stated on that place, since a payload is a copy of what
// is in it: `case &s.f { Value(r): change(var s.f)  look(r) }` would read what `change` has released.
static IrValue *ir_mark_lent_scrutinee(LowerCtx *c, IrValue *v, Expr *val) {
    IrInstr *t = c->cur ? c->cur->instrs_tail : NULL;
    if (!v || !t || t->op != IR_LOAD || t->result != v) return NULL;
    t->lent = true;
    while (val && val->kind == EXPR_MEMBER) val = val->as.member_expr.target;
    IrLocal *l = val && val->kind == EXPR_IDENTIFIER ? ir_env_find(c, val->as.identifier_expr.id) : NULL;
    return l && l->lent ? NULL : t->operands[0];     // a part of a lent payload: the match around it has the loan
}
// ★ A PAYLOAD THE ARM OWNS HAS STORAGE (lp1). It was bound as a value, and a shared parameter takes an aggregate
// by address: `look(k)` spilled k into an owning slot, which moved it, and `release(mov k)` after it was refused.
// Called when every field of the pattern is bound: storing one takes the scrutinee apart. Only a type that owns something by
// itself: `Full { mov held State }`, State an enum, is owed by the word at the FIELD, which a slot of type State does not say.
static bool ir_owns_inside(const IrType *t, int d) {
    if (!t) return false;
    if (d > 64) return true;
    switch (t->kind) {
        case IRT_PTR: case IRT_SLICE: case IRT_INT: case IRT_BOOL: return t->linear;
        case IRT_ARRAY: return ir_owns_inside(t->elem, d + 1);
        case IRT_STRUCT: case IRT_SUM:
            if (t->kind == IRT_STRUCT && (t->n_fields <= 0 || !t->fields)) return t->linear;      // not seen: another module's
            for (int i = 0; i < t->n_fields; i++)
                if (t->fields[i] && ((t->kind == IRT_STRUCT && t->fields[i]->linear) || ir_owns_inside(t->fields[i], d + 1))) return true;
            return false;
        default: return false;
    }
}
static void ir_home_payloads(LowerCtx *c, IrLocal *outer) {
    for (IrLocal *l = c->locals; l && l != outer; l = l->next) {
        IrValue *v = l->param; IrType *t = v ? v->type : NULL;
        if (!t || !t->linear || (t->kind != IRT_STRUCT && t->kind != IRT_SUM) || !ir_owns_inside(t, 0)) continue;
        l->slot = ir_alloca(c->f, c->cur, t);
        l->param = NULL;
        ir_store(c->f, c->cur, l->slot, v);
    }
}

// map an AST comparison token to an IrCmp given signedness. false ⇒ not a comparison.
static bool ir_tok_cmp(TokenKind op, bool sgn, IrCmp *out) {
    switch (op) {
        case TOKEN_ANGLE_BRACKET_LEFT:        *out = sgn?IR_CMP_SLT:IR_CMP_ULT; return true;
        case TOKEN_ANGLE_BRACKET_LEFT_EQUAL:  *out = sgn?IR_CMP_SLE:IR_CMP_ULE; return true;
        case TOKEN_ANGLE_BRACKET_RIGHT:       *out = sgn?IR_CMP_SGT:IR_CMP_UGT; return true;
        case TOKEN_ANGLE_BRACKET_RIGHT_EQUAL: *out = sgn?IR_CMP_SGE:IR_CMP_UGE; return true;
        default: return false;
    }
}

// ── RELATIONAL FIELD INVARIANTS (`pos usize <= src.len`, `len usize <= cap`) ─────────────
// A field refinement naming ANOTHER field (resolve.h admits `f CMP g` and `f CMP g.len`). It
// is the `in` invariant generalised: a promise about the value for its whole life, so it is
// ASSERTED where it could stop holding — construction, and a write to EITHER field — and
// ASSUMED where it is read. A `var` reference to either field is refused in the front end,
// because a write through one is not a write this lowering sees.
// Which contract states an assume or an assert (IrInstr.ct): its kind, and its place in it.
#define IR_CT_REQ 1
#define IR_CT_ENS 2
#define IR_CT_RES 3
#define IR_CT_REF 4      /* a parameter refinement: index = parameter << 8 | constraint */
#define IR_CT_FIELD 7    /* a relation of a struct's fields, at a read or before a write (fi1): verify.h, TV-FIELD */
#define IR_CT_INV 8      /* a loop's invariant: asserted at the entry and at each trip's end (E146) */
#define IR_CT_LEN 5      /* a dependent length: index = parameter, conjunct 0 len <= e, 1 len >= e, 2 len relop e */
#define IR_CT_POS(kind, i) ((int32_t)(((kind) << 24) | (((i) & 0xffff) << 8)))
typedef struct { IrCmp cmp; int other; bool is_len; Expr *con; } IrFieldRel;
static void ir_assume_field(LowerCtx *c, IrValue *cond) {
    ir_ct_mark = IR_CT_POS(IR_CT_FIELD, 0); ir_assume(c->f, c->cur, cond); ir_ct_mark = 0;
}
// All of them, however many: a ninth was neither asserted nor assumed (fi1).
static int ir_field_relations(LowerCtx *c, IrType *sty, int fidx, IrFieldRel **out) {
    *out = NULL;
    if (!sty || sty->kind!=IRT_STRUCT || fidx<0 || fidx>=sty->n_fields || !sty->field_names || !sty->sname) return 0;
    Id sn; sn.name = sty->sname->name; sn.length = sty->sname->length;
    Decl *sd = ir_find_struct_decl(c, &sn);
    if (!sd || sd->kind != DECL_STRUCT) return 0;
    int k = 0; Decl *fd = NULL;
    for (DeclList *fl = sd->as.struct_decl.fields; fl; fl = fl->next) {
        if (!fl->decl || fl->decl->kind != DECL_VARIABLE) continue;
        if (k == fidx) { fd = fl->decl; break; }
        k++;
    }
    if (!fd) return 0;
    IrType *ft = sty->fields[fidx];
    bool sgn = ft && ft->kind==IRT_INT && ft->is_signed;
    int n = 0, max = 0;
    for (ExprList *cn = fd->as.variable_decl.constraints; cn; cn = cn->next) max++;
    if (max) *out = arena_push_many_aligned(c->a, IrFieldRel, max);
    for (ExprList *cn = fd->as.variable_decl.constraints; cn; cn = cn->next) {
        Expr *con = cn->expr;
        if (!con || con->kind != EXPR_BINARY) continue;
        Expr *rhs = con->as.binary_expr.right;
        bool is_len = false;
        if (rhs && rhs->kind == EXPR_MEMBER) { is_len = true; rhs = rhs->as.member_expr.target; }
        if (!rhs || rhs->kind != EXPR_IDENTIFIER || !rhs->as.identifier_expr.id) continue;
        Id *gn = rhs->as.identifier_expr.id;
        int oj = -1;
        for (int q = 0; q < sty->n_fields; q++) {
            IrName *qn = sty->field_names[q];
            if (qn && qn->length == gn->length && strncmp(qn->name, gn->name, (size_t)gn->length) == 0) { oj = q; break; }
        }
        IrCmp cmp;
        const IrType *ot = oj >= 0 && !is_len ? sty->fields[oj] : NULL;      // signed where either is (ir_bound_cmp)
        if (oj < 0 || oj == fidx || !ir_tok_cmp(con->as.binary_expr.op, sgn || (ot && ot->kind == IRT_INT && ot->is_signed), &cmp)) continue;
        (*out)[n].cmp = cmp; (*out)[n].other = oj; (*out)[n].is_len = is_len; (*out)[n].con = con; n++;
    }
    return n;
}
// ── A SLICE FIELD'S LENGTH BOUND: `src u8[<= 4294967295]` (DECIDE-P) ────────────────────────
// The grammar a parameter already uses for its length (`a i32[>= 2]`), on a field, where it is a
// promise for the value's whole life. It is ASSERTED where the length can change — construction
// and a store to the field — and ASSUMED where the field is read. Nothing else can change it: a
// `var` reference to a slice cannot rebind it (E009) and an element write keeps the length.
// It is the fact a narrow position needs: `pos u32 <= src.len` proves `pos + 1` only if src.len
// fits a u32, and a usize length says nothing of the kind (Marco's lexer, "max file ~4 GB").
static bool ir_field_len_bound(LowerCtx *c, IrType *sty, int fidx, IrCmp *cmp, int64_t *k) {
    if (!sty || sty->kind!=IRT_STRUCT || fidx<0 || fidx>=sty->n_fields || !sty->sname) return false;
    Id sn; sn.name = sty->sname->name; sn.length = sty->sname->length;
    Decl *sd = ir_find_struct_decl(c, &sn);
    if (!sd || sd->kind != DECL_STRUCT) return false;
    int q = 0; Decl *fd = NULL;
    for (DeclList *fl = sd->as.struct_decl.fields; fl; fl = fl->next) {
        if (!fl->decl || fl->decl->kind != DECL_VARIABLE) continue;
        if (q == fidx) { fd = fl->decl; break; }
        q++;
    }
    Type *t = fd ? fd->as.variable_decl.type : NULL;
    if (!t || t->kind != TYPE_ARRAY || t->array_len >= 0 || !t->size_expr ||
        t->size_expr->kind != EXPR_LITERAL) return false;
    if (t->size_relop == TOKEN_EQUAL_EQUAL) *cmp = IR_CMP_EQ;
    else if (!ir_tok_cmp(t->size_relop, false, cmp)) return false;
    *k = t->size_expr->as.literal_expr.value;
    return true;
}
static void ir_field_len_bound_fact(LowerCtx *c, IrType *sty, int fidx, IrValue *sv, bool assert_it) {
    IrCmp cmp; int64_t k;
    if (!sv || !sv->type || sv->type->kind != IRT_SLICE || !ir_field_len_bound(c, sty, fidx, &cmp, &k)) return;
    IrValue *len  = ir_slice_len(c->f, c->cur, sv);
    IrValue *cond = ir_icmp(c->f, c->cur, cmp, len, ir_const_int(c->f, c->cur, k, len->type));
    if (assert_it) ir_assert_coded(c->f, c->cur, cond, 121);
    else           { ir_ct_mark = IR_CT_POS(IR_CT_FIELD, 0); ir_assume(c->f, c->cur, cond); ir_ct_mark = 0; }
}
// What holds between the fields of struct type r, on the type, for the IR check: the same relations, read by the same functions.
static void ir_field_facts(LowerCtx *c, IrType *r) {
    int n = 0;
    for (int pass = 0; pass < 2; pass++) {
        n = 0;
        for (int f = 0; f < r->n_fields; f++) {
            IrFieldRel *rels = NULL; IrCmp cmp; int64_t k;
            int nr = r->fields[f] && r->fields[f]->kind == IRT_INT ? ir_field_relations(c, r, f, &rels) : 0;
            for (int q = 0; q < nr; q++) {                     // a bound that compares with no integer was dropped in silence (fi1)
                const IrType *ot = r->fields[rels[q].other];
                if (ot && (rels[q].is_len ? ot->kind == IRT_SLICE || ot->kind == IRT_ARRAY : ot->kind == IRT_INT)) continue;
                long ln = (long)rels[q].con->line, cl = (long)rels[q].con->col;
                fprintf(stderr, "[E012] Error Ln %li, Col %li: field '%.*s' is bounded by %sfield '%.*s', which is no %s: a bound compares with an "
                        "integer, or with the length of a slice or an array.\n", ln, cl, (int)r->field_names[f]->length, r->field_names[f]->name,
                        rels[q].is_len ? "the length of " : "", (int)r->field_names[rels[q].other]->length, r->field_names[rels[q].other]->name,
                        rels[q].is_len ? "slice or array" : "integer");
                diagnostic_show_line(ln, cl);
                exit(1);
            }
            for (int q = 0; q < nr; q++, n++) if (pass) r->facts[n] = (IrFieldFact){ f, rels[q].other, (int)rels[q].cmp, rels[q].is_len, 0 };
            if (r->fields[f] && r->fields[f]->kind == IRT_SLICE && ir_field_len_bound(c, r, f, &cmp, &k)) {
                if (pass) r->facts[n] = (IrFieldFact){ f, -1, (int)cmp, false, k };
                n++;
            }
        }
        if (!pass && n) r->facts = arena_push_many_aligned(c->a, IrFieldFact, n);
    }
    r->n_facts = n;
}
// The relation's right-hand side, from the OTHER field's value: that value itself, or its length.
static IrValue *ir_field_rel_rhs(LowerCtx *c, IrValue *ov, IrType *oty, bool is_len, IrType *ity) {
    if (!ov || !oty) return NULL;
    if (!is_len) return (oty->kind == IRT_INT) ? ov : NULL;
    if (oty->kind == IRT_SLICE && ov->type && ov->type->kind == IRT_SLICE) return ir_slice_len(c->f, c->cur, ov);
    if (oty->kind == IRT_ARRAY && oty->array_len >= 0)
        return ir_const_int(c->f, c->cur, oty->array_len, ity ? ity : ir_type_int(c->a,64,false));
    return NULL;
}
// ...read from memory: the other field of the struct at `base`.
static IrValue *ir_field_rel_rhs_at(LowerCtx *c, IrValue *base, IrType *sty, IrFieldRel *r, IrType *ity) {
    IrType *oty = sty->fields[r->other];
    if (!oty) return NULL;
    if (r->is_len && oty->kind == IRT_ARRAY)
        return ir_field_rel_rhs(c, base, oty, true, ity);          // a constant: no load needed
    IrValue *ov = ir_load(c->f, c->cur, ir_field_ptr(c->f, c->cur, base, r->other, oty), oty);
    return ir_field_rel_rhs(c, ov, oty, r->is_len, ity);
}

// B4-lite (dependent lengths): a slice/dynamic-array param whose type carries a length
// constraint `i32[m]` / `i32[>= n]` / `i32[out.len]` becomes an entry
// `assume(slice_len(p) relop <expr>)` — connecting the runtime length to the symbol.
// Run AFTER all params are in scope so the length expr (another param) resolves.
// Lower a refinement RHS robustly — the refinement/size exprs are NOT type-checked by
// sema (they come through untyped), so a literal gets the fallback type and `x.len` is
// resolved by the LOWERED value's IR kind, never the (missing) AST type.
static IrValue *ir_lower_refinement_rhs_at(LowerCtx *c, Expr *rhs);
static IrValue *ir_lower_refinement_rhs(LowerCtx *c, Expr *rhs, IrType *fallback_ty) {
    if (!rhs) return NULL;
    // (The literal special-case that used to live here was the workaround for D-13: refinement
    // expressions were never resolved OR type-checked, so the RHS of `n < 4096` arrived with
    // no type and would have lowered to a `unit`-typed constant. Sema now resolves and infers
    // them, and the bounds survey is IDENTICAL with and without the workaround — 802/815 both
    // ways — so it is dead and its removal is the statement that the defect is closed.)
    (void)fallback_ty;
    // the parameter it names, by position, as the caller resolves it (ir_param_resolve)
    { Expr *r = rhs->kind == EXPR_MEMBER ? rhs->as.member_expr.target : rhs;
      IrLocal *l = r && r->kind == EXPR_IDENTIFIER ? ir_param_local(c, r->as.identifier_expr.id) : NULL;
      if (l && ir_env_find(c, r->as.identifier_expr.id) != l) {
          IrLocal *live = c->locals, bound = *l;
          bound.next = c->params; c->locals = &bound;
          IrValue *v = ir_lower_refinement_rhs_at(c, rhs);
          c->locals = live;
          return v;
      } }
    return ir_lower_refinement_rhs_at(c, rhs);
}
static IrValue *ir_lower_refinement_rhs_at(LowerCtx *c, Expr *rhs) {
    if (rhs->kind==EXPR_MEMBER && rhs->as.member_expr.member && rhs->as.member_expr.member->length==3
        && strncmp(rhs->as.member_expr.member->name,"len",3)==0) {
        // ★ `.len` of a FIXED array is its constant length. Only a slice's was resolved, so
        // `i usize < a.len` over `a u8[4096]` gave the callee no assume (and the call site no
        // assert — the precondition was silently a no-op) while `i usize < 4096` proved.
        Type *at = rhs->as.member_expr.target ? rhs->as.member_expr.target->type : NULL;
        while (at && at->kind == TYPE_COMPTIME) at = at->element_type;
        if (at && at->kind == TYPE_ARRAY && at->array_len >= 0)
            return ir_const_int(c->f, c->cur, at->array_len, ir_type_int(c->a,64,false));
        IrValue *tv = ir_lower_expr(c, rhs->as.member_expr.target);
        if (tv && tv->type && tv->type->kind==IRT_ARRAY && tv->type->array_len >= 0)
            return ir_const_int(c->f, c->cur, tv->type->array_len, ir_type_int(c->a,64,false));
        return (tv && tv->type && tv->type->kind==IRT_SLICE) ? ir_slice_len(c->f, c->cur, tv) : NULL;
    }
    return ir_lower_expr(c, rhs);
}

// A contract's position, as IrInstr.ct records it on each of its statements (src/ir/verify.h,
// TV-CONTRACT): kind << 24 | index << 8 | conjunct.
static bool ir_contract_const(Expr *e, int64_t *v);
// A length bound with each constant part as its value, folded by what folds it at the call (ir_contract_const, in
// ir_len_at_call): `u8[>= n + (1 + 3)]` was `n + 4` there and `n + (1 + 3)` here, and the two statements of one
// contract did not agree (ck2). A part that names a parameter is none; a value its type cannot hold is not folded.
static Expr *ir_len_folded(LowerCtx *c, Expr *e) {
    int64_t v; IrType *t = e && e->type ? ir_lower_type(c, e->type) : NULL;
    if (!e || !c->fdecl || e->kind == EXPR_LITERAL) return e;
    if (t && t->kind == IRT_INT && !sema_expr_names_param(e, c->fdecl->as.function_decl.params, 0) &&
        ir_contract_const(e, &v) && ir_int_const_fits(v, t)) {
        Expr *k = expr_literal(c->a, v);
        k->type = e->type; k->line = e->line; k->col = e->col;
        return k;
    }
    if (e->kind != EXPR_BINARY) return e;
    Expr *w = arena_push_aligned(c->a, Expr);
    *w = *e;
    w->as.binary_expr.left = ir_len_folded(c, e->as.binary_expr.left);
    w->as.binary_expr.right = ir_len_folded(c, e->as.binary_expr.right);
    return w;
}
// ★ A LENGTH IS COMPARED WITH THE NUMBER ITS BOUND IS (hole 94). `d u8[<= a]` with `a i32` was an unsigned comparison,
// where -3 is 2^64 - 3: `f(-3, m[0..16])` was accepted, and inside f no code could tell that the bound says nothing. A
// bound whose type has negative values is compared as an exact integer, as a `requires` is, and the comparison is a
// ghost. One that has none keeps the comparison of two integers. By the TYPE alone, which is the same on both sides
// of a call: the two statements must be one (TV-CONTRACT).
static IrValue *ir_ct_exact(LowerCtx *c, IrValue *x);
static bool ir_len_may_be_negative(const IrValue *rv) {
    __int128 lo, hi;                                   // the ends of a type have one reader (ir.h)
    return ir_int_ends(rv->type, &lo, &hi) && lo < 0;
}
static IrValue *ir_len_icmp(LowerCtx *c, IrCmp cmp, IrValue *len, IrValue *rv) {
    if (!ir_len_may_be_negative(rv)) return ir_icmp(c->f, c->cur, cmp, len, rv);
    cmp = cmp == IR_CMP_ULT ? IR_CMP_SLT : cmp == IR_CMP_ULE ? IR_CMP_SLE : cmp == IR_CMP_UGT ? IR_CMP_SGT : cmp == IR_CMP_UGE ? IR_CMP_SGE : cmp;
    IrValue *l = ir_ct_exact(c, len), *r = ir_ct_exact(c, rv);
    return ir_icmp(c->f, c->cur, cmp, l, r);
}
// ★ A BOUND COMPARES THE NUMBERS. `f(a i32, n u16 < a)` took the sign of its order from n alone: an unsigned `<`, where -1 is
// large, so `f(-1, 2)` was accepted, and `f(a i32 <= 4, n u16 < a)` could not say that n is below 4. An order is signed where
// either side is: a signed one compares exact values for the judge, the interpreter and the C (emit_c.h asks the sign first).
static IrCmp ir_bound_cmp(IrCmp c, const IrValue *x, const IrValue *y) {
    if (!x->type->is_signed && !y->type->is_signed) return c;
    return c == IR_CMP_ULT ? IR_CMP_SLT : c == IR_CMP_ULE ? IR_CMP_SLE : c == IR_CMP_UGT ? IR_CMP_SGT : c == IR_CMP_UGE ? IR_CMP_SGE : c;
}
static void ir_lower_slice_len_refinement(LowerCtx *c, IrValue *pv, Type *pty, int pk) {
    if (!pv || !pty || pty->kind!=TYPE_ARRAY || pty->array_len>=0 || !pty->size_expr) return;
    IrValue *L  = ir_slice_len(c->f, c->cur, pv);
    IrValue *rv = ir_lower_refinement_rhs(c, ir_len_folded(c, pty->size_expr), ir_type_int(c->a,64,false));
    if (!rv || !rv->type || rv->type->kind!=IRT_INT) return;
    int32_t mk = pk >= 0 && pk < 0xffff ? IR_CT_POS(IR_CT_LEN, pk) : 0;   // ck1: the caller's statement is this one
    int gh = ir_len_may_be_negative(rv); ir_ghost_mode += gh;
    if (pty->size_relop == TOKEN_EQUAL_EQUAL) {           // len == expr
        IrValue *le = ir_len_icmp(c, IR_CMP_ULE, L, rv);
        ir_ct_mark = mk ? mk | 0 : 0; ir_assume(c->f, c->cur, le); ir_ct_mark = 0;
        IrValue *ge = ir_len_icmp(c, IR_CMP_UGE, L, rv);
        ir_ct_mark = mk ? mk | 1 : 0; ir_assume(c->f, c->cur, ge); ir_ct_mark = 0;
    } else { IrCmp cmp;
        if (ir_tok_cmp(pty->size_relop, false, &cmp)) {   // len relop expr (len is usize)
            IrValue *cv = ir_len_icmp(c, cmp, L, rv);
            ir_ct_mark = mk ? mk | 2 : 0; ir_assume(c->f, c->cur, cv); ir_ct_mark = 0;
        }
    }
    ir_ghost_mode -= gh;
}

// S2: a dependent length that is a PRODUCT of runtime extents — `a i32[h * w]` — declares a
// rank-N strided region, not merely a flat one of that size. Emit the shape so the bounds
// consumer can FACTOR `a[i*w + j]` into `i < h ∧ j < w` instead of facing the nonlinear
// `i*w + j < h*w`. Extents are collected outermost-first, so `h * w` gives (h, w) and
// row-major strides (w, 1).
//
// Only a product of plain identifiers is recognised — anything else stays a flat region,
// which is the conservative default (no shape ⇒ no factoring ⇒ the old behaviour).
static int ir_collect_extents(LowerCtx *c, Expr *e, IrValue **out, int cap) {
    if (!e || cap <= 0) return -1;
    if (e->kind == EXPR_BINARY && e->as.binary_expr.op == TOKEN_ASTERISK) {
        int n = ir_collect_extents(c, e->as.binary_expr.left, out, cap);
        if (n < 0) return -1;
        int m = ir_collect_extents(c, e->as.binary_expr.right, out+n, cap-n);
        if (m < 0) return -1;
        return n+m;
    }
    if (e->kind == EXPR_IDENTIFIER) {
        IrLocal *l = ir_param_local(c, e->as.identifier_expr.id);
        IrValue *v = l ? (l->param ? l->param : l->slot) : NULL;
        if (!v || !v->type || v->type->kind != IRT_INT) return -1;
        out[0] = v; return 1;
    }
    return -1;
}
static void ir_lower_region_shape(LowerCtx *c, IrValue *pv, Type *pty) {
    if (!pv || !pty || pty->kind!=TYPE_ARRAY || pty->array_len>=0 || !pty->size_expr) return;
    if (pty->size_relop != TOKEN_EQUAL_EQUAL && pty->size_relop != 0) return;  // len == expr only
    IrValue *ext[8];
    int rank = ir_collect_extents(c, pty->size_expr, ext, 8);
    if (rank < 2) return;                       // rank 1 is the ordinary flat region
    ir_shape(c->f, c->cur, pv, ext, rank);
}

// ★ A CONTRACT TERM THAT IS A CONSTANT (`K`, `K - 1`, `4 * K`, a module constant computed at
// compile time) has one value on both sides of a call. Both resolvers below knew a literal, a
// parameter and `p.len` only, while the callee's ENTRY side (ir_lower_param_refinements,
// ir_lower_slice_len_refinement) lowers any expression. So for `K u32 = 10`, `func g(n u32 < K)`
// ASSUMED n < 10 at its entry and no call asserted it: `g(50)` compiled, and so did
// `func g(a u8[K])` called with a 2-element array, which read past it (ASan: stack-buffer-
// overflow). Names resolve through the front end's declaration (sa_named_constant reads e->decl),
// so a parameter that shadows a module constant is not mistaken for it. The return side resolves
// through the same function on both ends (ir_contract_rhs_in_callee, ir_resolve_contract_rhs), so
// the two agree term for term.
static bool ir_contract_const(Expr *e, int64_t *v) {
    bool lay = false; __int128 x;
    if (!e || !sa_is_const(e, &lay) || lay || !sa_eval(e, &x)) return false;
    if (x < (__int128)INT64_MIN || x > (__int128)INT64_MAX) return false;
    *v = (int64_t)x; return true;
}
// A precondition the call site cannot evaluate (a call, a cast, a callee local) is REFUSED at the
// call (E137), never skipped: skipping left the callee's entry assume unlicensed.
static void ir_assert_unresolvable(LowerCtx *c) {
    ir_assert_coded(c->f, c->cur, ir_const_int(c->f, c->cur, 0, ir_type_bool(c->a)), 137);
}

// ── CONTRACTS (spec 12): `requires P`, `ensures P`, `old e` ──────────────────────────────────
// A contract lowers to GHOST instructions (ir/ghost.h) feeding an IR_ASSUME or an IR_ASSERT:
//   requires: the callee assumes P at entry; each call asserts P over its arguments (E012).
//   ensures:  the callee asserts P at each return (E144), each `old e` read at entry; each call
//             assumes P after it, each `old e` read just before it.
// Arithmetic is EXACT (IRT_ZINT, IR_WRAP_EXACT): a contract never narrows, so it never overflows.
// A comparison of two integers of one type, with no arithmetic, stays an ordinary IR_ICMP. The
// CALLEE side reads a name or a field through ir_lower_expr (every kind of parameter, as the body
// sees it); the CALLER side substitutes the call's arguments for the parameters. A shape either
// side cannot state is refused (E141), never skipped: a fact nobody checked is not a fact.
static bool ir_no_asserts = false;     // --check-erasure's second lowering: the program without its asserts
#define IR_CT_MAXQ 16
#define IR_CT_MAXH 64
typedef struct {
    Decl     *fn;          // whose contract
    IrInstr  *call;        // caller side: the call, its operands the arguments; NULL: callee side
    Expr    **old_e; IrValue **old_v; int n_old;   // `old e`, already lowered
    Expr     *fail_at;     // the first shape that could not be stated
    // phase 3: the variables of the `forall`s being lowered (innermost last), each its IR_QVAR
    Id       *qn[IR_CT_MAXQ]; IrValue *qv[IR_CT_MAXQ]; int nq;
    // the bases and lengths of the elements a quantifier's body reads, computed BEFORE its QVAR:
    // gen.h describes a slice's load as a real load at that index (SCW, phase 3 appendix)
    Expr     *ht[IR_CT_MAXH]; IrValue *hd[IR_CT_MAXH], *hl[IR_CT_MAXH]; int nh;
    // the `forall`s around a read whose well-definedness is owed (ir_ct_wd), innermost last
    Expr     *wq[IR_CT_MAXQ]; int nwq;
    bool      assumed;     // stated where another place proved it: its operators owe nothing here (ap2)
    bool      own;         // a contract of the function being lowered: its names are its parameters
    bool      at_call;     // ...but the contract itself is proved here: a `requires` at its call
} IrCtEnv;
static IrValue *ir_ct_zconst(LowerCtx *c, int64_t v) {
    IrInstr *k = ir_instr(c->f, IR_CONST, ir_type_zint(c->a), 0);
    k->aux.imm = v; ir_emit(c->cur, k);
    return k->result;
}
static IrValue *ir_ct_exact(LowerCtx *c, IrValue *x) {        // a real integer, as an exact one
    if (!x || !x->type) return NULL;
    if (x->type->kind == IRT_ZINT) return x;
    if (x->type->kind != IRT_INT) return NULL;
    IrInstr *k = ir_instr(c->f, IR_CAST, ir_type_zint(c->a), 1);
    k->operands[0] = x; k->aux.cast_kind = IR_CAST_EXACT; k->wrap = IR_WRAP_EXACT;
    ir_emit(c->cur, k);
    return k->result;
}
// Field `m` of the struct at `base`, read as the body reads it.
static IrValue *ir_ct_field(LowerCtx *c, IrValue *base, Id *m) {
    IrType *st = base && base->type && base->type->kind == IRT_PTR ? base->type->elem : NULL;
    if (!st || st->kind != IRT_STRUCT) return NULL;
    IrType *ft = NULL;
    int fi = ir_field_index(st, m, &ft);
    if (fi < 0) return NULL;
    IrValue *fp = ir_field_ptr(c->f, c->cur, base, fi, ft);
    if (ft && (ft->kind == IRT_STRUCT || ft->kind == IRT_ARRAY)) return fp;       // its address, as the body reads it
    return ir_load(c->f, c->cur, fp, ft);
}
// The CALLER side of a name or a field chain: the argument for the parameter, then each field
// read through the argument's address (a struct is passed by reference), `.len` of a slice.
static IrValue *ir_ct_caller_place(LowerCtx *c, IrCtEnv *E, Expr *e) {
    if (e->kind == EXPR_IDENTIFIER) {
        Id *field; int k = ir_param_resolve(E->fn, e->as.identifier_expr.id, NULL, &field);
        if (k < 0 || k >= E->call->n_operands) return NULL;
        return field ? ir_ct_field(c, E->call->operands[k], field) : E->call->operands[k];
    }
    if (e->kind != EXPR_MEMBER || !e->as.member_expr.member) return NULL;
    IrValue *base = ir_ct_caller_place(c, E, e->as.member_expr.target);
    if (!base || !base->type) return NULL;
    Id *m = e->as.member_expr.member;
    if (base->type->kind == IRT_SLICE && m->length == 3 && strncmp(m->name, "len", 3) == 0)
        return ir_slice_len(c->f, c->cur, base);
    return ir_ct_field(c, base, m);
}
static IrValue *ir_ct_lower(LowerCtx *c, IrCtEnv *E, Expr *e);
static IrValue *ir_ct_not(LowerCtx *c, IrCtEnv *E, Expr *e);
// The value of `+ - * / %` and unary minus over literals, module constants and elements of a constant table
// at such an index (tk1: `T[I]` and `V[IDX[0]]`, which an assert had proved as code). The judge reads a product as
// linear only when a factor IS a constant: `-2 * x` was the product of `0 - 2` and x, and it knew
// nothing about it (nk1).
static bool ir_ct_table_value(LowerCtx *c, IrCtEnv *E, Expr *e, int64_t *v, IrType **elem);
static bool ir_ct_konst(LowerCtx *c, IrCtEnv *E, Expr *e, int64_t *v) {
    if (!e) return false;
    if (e->kind == EXPR_INDEX) { IrType *et; return ir_ct_table_value(c, E, e, v, &et) && et->kind == IRT_INT; }
    // what a module assert computes: a character, a conversion, a shift. A comparison is no integer.
    if (e->kind != EXPR_LITERAL && e->kind != EXPR_IDENTIFIER && e->type && is_integer_type(sema_unwrap_type(e->type)) &&
        ir_contract_const(e, v)) return true;
    if (e->kind == EXPR_LITERAL) { *v = e->as.literal_expr.value; return !e->as.literal_expr.is_bool && *v >= 0; }
    if (e->kind == EXPR_IDENTIFIER)
        return ir_param_resolve(E->fn, e->as.identifier_expr.id, NULL, NULL) < 0 && ir_contract_const(e, v);
    int64_t a = 0, b = 0; __int128 r;
    if (e->kind == EXPR_UNARY && e->as.unary_expr.op == TOKEN_MINUS) {
        if (!ir_ct_konst(c, E, e->as.unary_expr.right, &b)) return false;
        r = -(__int128)b;
    } else if (e->kind == EXPR_BINARY) {
        TokenKind op = e->as.binary_expr.op;
        bool dv = op == TOKEN_SLASH || op == TOKEN_PERCENT;
        if ((op != TOKEN_PLUS && op != TOKEN_MINUS && op != TOKEN_ASTERISK && !dv) ||
            !ir_ct_konst(c, E, e->as.binary_expr.left, &a) || !ir_ct_konst(c, E, e->as.binary_expr.right, &b)) return false;
        if (dv && !b) return false;
        r = op == TOKEN_PLUS ? (__int128)a + b : op == TOKEN_MINUS ? (__int128)a - b : op == TOKEN_ASTERISK ? (__int128)a * b
          : op == TOKEN_SLASH ? (__int128)a / b : (__int128)a % b;
    } else return false;
    if (r < INT64_MIN || r > INT64_MAX) return false;
    *v = (int64_t)r; return true;
}
static IrValue *ir_ct_leaf(LowerCtx *c, IrCtEnv *E, Expr *e) {
    int64_t kv;
    if (e->kind == EXPR_IDENTIFIER && ir_ct_konst(c, E, e, &kv)) return ir_ct_zconst(c, kv);     // a module constant
    if (E->call) return ir_ct_caller_place(c, E, e);
    IrBlock *at = c->cur;
    IrLocal *live = c->locals, bound;
    if (E->own) {                                            // the parameter it names, by position
        Expr *r = e;
        while (r && r->kind == EXPR_MEMBER) r = r->as.member_expr.target;
        IrLocal *l = r && r->kind == EXPR_IDENTIFIER ? ir_param_local(c, r->as.identifier_expr.id) : NULL;
        if (l) { bound = *l; bound.next = c->params; c->locals = &bound; }
    }
    IrValue *v = ir_lower_expr(c, e);                        // the callee reads it as its body does
    c->locals = live;
    return c->cur == at ? v : NULL;                          // a read that branches is not a contract
}
// The address of a contract's element `a[i]`, with the length of `a` and the index: an UNCHECKED
// element pointer, so reading it is total. Whether the index is within `a` is not this read's to
// decide: ir_ct_wd owes it (E148) under the guards to its left, before the contract is relied on.
// A literal index is a u64 constant, not an exact one, so the pointer stays an ordinary one.
// The base (an element pointer's operand) and length of the array or slice an element read `e`
// indexes: from the cache when a quantifier computed them before its QVAR (ir_ct_hoist).
static bool ir_ct_base(LowerCtx *c, IrCtEnv *E, Expr *e, IrValue **data, IrValue **len) {
    Expr *te = e->as.index_expr.target;
    for (int k = E->nh - 1; k >= 0; k--) if (E->ht[k] == te) { *data = E->hd[k]; *len = E->hl[k]; return true; }
    Expr *saved_tr = c->table_read;
    c->table_read = te;
    IrValue *bv = E->call ? ir_ct_caller_place(c, E, te) : ir_ct_leaf(c, E, te);
    c->table_read = saved_tr;
    if (!bv || !bv->type) return false;
    IrType *u64t = ir_type_int(c->a, 64, false), *elem = ir_lower_type(c, e->type);
    if (!elem) return false;
    // The length from the SOURCE type: a caller's array argument is its slot's address, typed as
    // a pointer to the element, so its IR type does not carry the length the parameter's does.
    Type *tt = resolve_type_alias(sema_unwrap_type(te->type));
    if (bv->type->kind == IRT_SLICE) {
        *len = ir_slice_len(c->f, c->cur, bv);
        *data = ir_slice_data(c->f, c->cur, bv, elem);
    } else if (tt && tt->kind == TYPE_ARRAY && tt->array_len >= 0 &&
               (bv->type->kind == IRT_ARRAY || bv->type->kind == IRT_PTR)) {
        *len = ir_const_int(c->f, c->cur, tt->array_len, u64t);
        *data = bv;
    } else return false;
    return true;
}
static IrValue *ir_ct_elem(LowerCtx *c, IrCtEnv *E, Expr *e, IrValue **len, IrValue **idx) {
    Expr *te = e->as.index_expr.target, *ie = e->as.index_expr.index;
    *len = *idx = NULL;
    if (!te || !ie || ie->kind == EXPR_RANGE) return NULL;
    IrValue *data;
    if (!ir_ct_base(c, E, e, &data, len)) return NULL;
    IrType *u64t = ir_type_int(c->a, 64, false), *elem = ir_lower_type(c, e->type);
    IrValue *iv;
    if (ie->kind == EXPR_LITERAL && !ie->as.literal_expr.is_bool && ie->as.literal_expr.value >= 0)
        iv = ir_const_int(c->f, c->cur, ie->as.literal_expr.value, u64t);
    else iv = ir_ct_lower(c, E, ie);
    IrValue *p = ir_elem_ptr(c->f, c->cur, data, iv, elem);
    c->cur->instrs_tail->unchecked = true;
    *idx = iv;
    return p;
}
// The element bases and lengths a quantifier's body reads, computed now, before its QVAR: a
// target is a parameter or a field of one, never the bound variable, so none depends on it.
static void ir_ct_hoist(LowerCtx *c, IrCtEnv *E, Expr *e) {
    if (!e) return;
    switch (e->kind) {
        case EXPR_INDEX: {
            ir_ct_hoist(c, E, e->as.index_expr.index);
            Expr *te = e->as.index_expr.target;
            bool have = false;
            for (int k = 0; k < E->nh; k++) if (E->ht[k] == te) have = true;
            IrValue *d, *l;
            if (!have && E->nh < IR_CT_MAXH && ir_ct_base(c, E, e, &d, &l)) {
                E->ht[E->nh] = te; E->hd[E->nh] = d; E->hl[E->nh] = l; E->nh++;
            }
            return;
        }
        case EXPR_UNARY:
            if (e->as.unary_expr.op != TOKEN_CONTRACT_OLD) ir_ct_hoist(c, E, e->as.unary_expr.right);
            return;
        case EXPR_BINARY: ir_ct_hoist(c, E, e->as.binary_expr.left); ir_ct_hoist(c, E, e->as.binary_expr.right); return;
        case EXPR_MEMBER: ir_ct_hoist(c, E, e->as.member_expr.target); return;
        case EXPR_CAST:   ir_ct_hoist(c, E, e->as.cast_expr.expr); return;
        case EXPR_FORALL:
            ir_ct_hoist(c, E, e->as.forall_expr.range->as.range_expr.start);
            ir_ct_hoist(c, E, e->as.forall_expr.range->as.range_expr.end);
            ir_ct_hoist(c, E, e->as.forall_expr.body);
            return;
        default: return;
    }
}
// A quantifier's bound: a literal that fits the variable's type is that type's constant, so the
// range compares in one type, as a comparison's literal does; anything else as a contract reads it.
static IrValue *ir_ct_qbound(LowerCtx *c, IrCtEnv *E, Expr *b, IrType *vt) {
    if (b && b->kind == EXPR_LITERAL && !b->as.literal_expr.is_bool && b->as.literal_expr.value >= 0 &&
        ir_int_const_fits(b->as.literal_expr.value, vt))
        return ir_const_int(c->f, c->cur, b->as.literal_expr.value, vt);
    return ir_ct_lower(c, E, b);
}
// Open a `forall` (the IR form of the phase 3 appendix): lo and hi, then the bases its reads use
// (from `reads`), then the IR_QVAR, bound to the variable's name until ir_ct_qclose.
typedef struct { IrValue *lo, *hi; IrInstr *qv; int nh0; bool incl; } IrCtQ;
static bool ir_ct_qopen(LowerCtx *c, IrCtEnv *E, Expr *fa, Expr *reads, IrCtQ *Q) {
    Expr *rg = fa->as.forall_expr.range;
    IrType *vt = fa->as.forall_expr.var_type ? ir_lower_type(c, fa->as.forall_expr.var_type) : NULL;
    if (!rg || !vt || vt->kind != IRT_INT) return false;
    if (E->nq >= IR_CT_MAXQ) {
        fprintf(stderr, "[E141] Error Ln %li, Col %li: more than %d `forall`s nested in one contract\n",
                (long)fa->line, (long)fa->col, IR_CT_MAXQ);
        diagnostic_show_line(fa->line, fa->col);
        exit(1);
    }
    Q->lo = ir_ct_qbound(c, E, rg->as.range_expr.start, vt);
    Q->hi = Q->lo ? ir_ct_qbound(c, E, rg->as.range_expr.end, vt) : NULL;
    if (!Q->lo || !Q->hi) return false;
    Q->nh0 = E->nh;
    ir_ct_hoist(c, E, reads);
    Q->qv = ir_instr(c->f, IR_QVAR, vt, 0);
    ir_emit(c->cur, Q->qv);
    Q->incl = rg->as.range_expr.inclusive;
    E->qn[E->nq] = fa->as.forall_expr.var; E->qv[E->nq] = Q->qv->result; E->nq++;
    return true;
}
static IrValue *ir_ct_qclose(LowerCtx *c, IrCtEnv *E, IrCtQ *Q, IrValue *p) {
    E->nq--; E->nh = Q->nh0;
    IrInstr *fi = ir_instr(c->f, IR_FORALL, ir_type_bool(c->a), 4);
    fi->operands[0] = Q->qv->result; fi->operands[1] = Q->lo; fi->operands[2] = Q->hi; fi->operands[3] = p;
    fi->aux.imm = Q->incl ? 1 : 0;
    ir_emit(c->cur, fi);
    return fi->result;
}
// `T[k]`, T a module constant's table and k a constant (ir_ct_konst) within it: the element's value and type.
static bool ir_ct_table_value(LowerCtx *c, IrCtEnv *E, Expr *e, int64_t *v, IrType **elem) {
    Expr *te = e->as.index_expr.target, *ie = e->as.index_expr.index;
    int64_t k;
    if (!te || te->kind != EXPR_IDENTIFIER || !ie || !ir_ct_konst(c, E, ie, &k)) return false;
    Id *nm = te->as.identifier_expr.id;
    if (ir_param_resolve(E->fn, nm, NULL, NULL) >= 0 || ir_env_find(c, nm)) return false;      // a name nearer than the module's
    Decl *g = (te->is_global && te->decl && te->decl->kind == DECL_VARIABLE &&
               te->decl->as.variable_decl.init && !te->decl->as.variable_decl.is_mutable)
              ? te->decl : ir_find_global_const(c, nm);
    if (!g || !g->as.variable_decl.init || g->as.variable_decl.init->kind != EXPR_ARRAY_LITERAL) return false;
    IrType *ty = ir_lower_type(c, te->type);
    IrData *d = ir_data_for_global(c, g, ty);
    if (!d || k < 0 || k >= d->n) return false;              // out of range: its bounds are owed, and refused (E148)
    *v = d->vals[k]; *elem = ty->elem;
    return true;
}
// That element as a value of its type. NULL otherwise.
static IrValue *ir_ct_table_elem(LowerCtx *c, IrCtEnv *E, Expr *e) {
    int64_t v; IrType *et;
    return ir_ct_table_value(c, E, e, &v, &et) ? ir_const_int(c->f, c->cur, v, et) : NULL;
}
// A predicate's part as the PROGRAM computes it, at its own type: its overflow is owed as anywhere.
static IrValue *ir_ct_program(LowerCtx *c, IrCtEnv *E, Expr *e) {
    (void)E;
    IrBlock *at = c->cur;
    IrValue *v = ir_lower_expr(c, e);
    return c->cur == at ? v : NULL;                          // a read that branches is not a contract
}
// The operators that compute at a type: bits, shifts, wrapping, and a division by a variable.
static bool ir_ct_at_type(const Expr *e) {
    if (e->kind == EXPR_UNARY) return e->as.unary_expr.op == TOKEN_TILDE;
    if (e->kind != EXPR_BINARY) return false;
    TokenKind op = e->as.binary_expr.op;
    const Expr *d = e->as.binary_expr.right;                 // a divisor that is not a nonzero literal: E015 is owed
    if (op == TOKEN_SLASH || op == TOKEN_PERCENT) return !d || d->kind != EXPR_LITERAL || d->as.literal_expr.value == 0;
    return op == TOKEN_AMPERSAND || op == TOKEN_PIPE || op == TOKEN_CARET || op == TOKEN_SHIFT_LEFT ||
           op == TOKEN_SHIFT_RIGHT || op == TOKEN_SHIFT_LEFT_PERCENT || op == TOKEN_PLUS_PERCENT ||
           op == TOKEN_MINUS_PERCENT || op == TOKEN_ASTERISK_PERCENT;
}
// ★ AN OPERATOR AT A TYPE (ap2). `x & 1`, `x +% y`, `x << n` have the value they have in the body:
// computed at the type the CONTRACT gives them, which is the parameters', never the arguments'. At a
// call the argument may have another type (200 +% 100 is 300 at the u32 of `f(x u32, y u32)` and 44 at
// the u8 of the values passed), so each operand is converted to the operator's type first.
// `+ - *` inside such an operand are computed at their type too, and owe that they fit. Where the
// contract is PROVED the instructions are checked, as the body's are, and owe what the body's owe
// (E086, E015); where it is assumed the proving side has shown they fit, so there the modular
// result is the exact one and nothing is owed again (E->assumed).
static IrValue *ir_ct_conv(LowerCtx *c, IrCtEnv *E, IrValue *v, IrType *t) {
    if (!v || !v->type || v->type->kind != IRT_INT) return NULL;
    if (v->type->bits == t->bits && v->type->is_signed == t->is_signed) return v;
    IrInstr *cv = ir_instr(c->f, IR_CAST, t, 1);
    cv->operands[0] = v;
    cv->aux.cast_kind = v->type->bits > t->bits ? IR_CAST_TRUNC
                      : v->type->bits < t->bits ? (v->type->is_signed ? IR_CAST_SEXT : IR_CAST_ZEXT) : IR_CAST_BITCAST;
    // a wider type that holds every value of the narrower one: exact wherever it is stated
    bool holds = v->type->bits < t->bits && (t->is_signed || !v->type->is_signed);
    cv->wrap = E->assumed && !holds ? IR_WRAP_MODULAR : IR_WRAP_CHECK;
    ir_emit(c->cur, cv);
    return cv->result;
}
static bool ir_bin_op(TokenKind t, bool sgn, IrOp *op, IrWrapMode *wrap);
static IrValue *ir_ct_typed(LowerCtx *c, IrCtEnv *E, Expr *e);
// Is a signed division in a wider type left for the engine to read? Only a zero divisor is undefined
// there, and at a call every fact the callee ruled it out by has just been proved of the arguments:
// so it is no new debt, and unread, `requires x % y == 0` held at no call. Not under a `forall`,
// whose variable has its range in the body only.
static bool ir_ct_div_read(IrCtEnv *E, IrValue *x, IrValue *y, IrType *t) {
    return E->at_call && !E->nq && x->type->bits < t->bits && y->type->bits < t->bits;
}
static IrValue *ir_ct_op_at(LowerCtx *c, IrCtEnv *E, Expr *e) {
    IrType *t = ir_lower_type(c, e->type);
    if (!t || t->kind != IRT_INT || t->bits > 64) return NULL;
    if (e->kind == EXPR_UNARY) {
        IrValue *x = ir_ct_conv(c, E, ir_ct_typed(c, E, e->as.unary_expr.right), t);
        if (!x) return NULL;
        if (e->as.unary_expr.op == TOKEN_MINUS) {            // `0 - x` where it is owed too: one form on both sides
            IrValue *r = ir_binop(c->f, c->cur, IR_SUB, ir_const_int(c->f, c->cur, 0, t), x, t);
            c->cur->instrs_tail->wrap = E->assumed ? IR_WRAP_MODULAR : IR_WRAP_CHECK;
            return r;
        }
        IrInstr *u = ir_instr(c->f, IR_BNOT, t, 1);
        u->operands[0] = x; ir_emit(c->cur, u);
        return u->result;
    }
    IrOp op; IrWrapMode wrap;
    if (e->kind != EXPR_BINARY || !ir_bin_op(e->as.binary_expr.op, t->is_signed, &op, &wrap)) return NULL;
    bool shift = op == IR_SHL || op == IR_LSHR || op == IR_ASHR;
    IrValue *x = ir_ct_typed(c, E, e->as.binary_expr.left);
    IrValue *y = x ? ir_ct_typed(c, E, e->as.binary_expr.right) : NULL;
    bool read = x && y && op == IR_SDIV && ir_ct_div_read(E, x, y, t);
    x = ir_ct_conv(c, E, x, t);
    if (y && !shift) y = ir_ct_conv(c, E, y, t);                       // a shift's amount keeps its own type
    if (!x || !y) return NULL;
    if (op == IR_SREM && t->bits < 64) {                                // as the body: in i64, where TYPE_MIN % -1 is 0
        IrType *w = ir_type_int(c->a, 64, true);
        IrValue *xw = ir_ct_conv(c, E, x, w), *yw = ir_ct_conv(c, E, y, w);
        IrValue *rw = ir_binop(c->f, c->cur, IR_SREM, xw, yw, w);
        c->cur->instrs_tail->unchecked = E->assumed && !ir_ct_div_read(E, x, y, w);
        return ir_ct_conv(c, E, rw, t);
    }
    IrValue *r = ir_binop(c->f, c->cur, op, x, y, t);
    bool ring = op == IR_ADD || op == IR_SUB || op == IR_MUL || op == IR_SHL;
    c->cur->instrs_tail->wrap = E->assumed && ring ? IR_WRAP_MODULAR : wrap;
    c->cur->instrs_tail->unchecked = E->assumed && !read;
    return r;
}
// Where the contract is proved, what an operator owes is reported at the operator.
static IrValue *ir_ct_op(LowerCtx *c, IrCtEnv *E, Expr *e) {
    isize sl = ir_cur_line, sc = ir_cur_col;
    if (!E->assumed && e->line) { ir_cur_line = e->line; ir_cur_col = e->col; }
    IrValue *r = ir_ct_op_at(c, E, e);
    ir_cur_line = sl; ir_cur_col = sc;
    return r;
}
// A value OF A TYPE, the operand of such an operator or of `as%` and `as|`: a name, a field or an
// element has one; a literal takes the type it is written at, and arithmetic is computed at its own.
static IrValue *ir_ct_typed(LowerCtx *c, IrCtEnv *E, Expr *e) {
    if (!e) return NULL;
    IrType *t = ir_lower_type(c, e->type);
    if (e->kind == EXPR_CAST && e->as.cast_expr.kind != CAST_WRAPPING && e->as.cast_expr.kind != CAST_SATURATING)
        return t && t->kind == IRT_INT ? ir_ct_conv(c, E, ir_ct_typed(c, E, e->as.cast_expr.expr), t) : NULL;
    bool minus = e->kind == EXPR_UNARY && e->as.unary_expr.op == TOKEN_MINUS;
    IrValue *v;
    if (minus || (e->kind == EXPR_BINARY && t && t->kind == IRT_INT)) v = ir_ct_op(c, E, e);
    else if (e->kind == EXPR_UNARY && e->as.unary_expr.op == TOKEN_CONTRACT_OLD) {
        v = NULL;                                                      // its value of a type: ir_ct_olds
        for (int k = 0; k < E->n_old; k++) if (E->old_e[k] == e) { v = E->old_v[E->n_old + k]; break; }
    } else if (t && t->kind == IRT_INT && e->kind == EXPR_LITERAL && !e->as.literal_expr.is_bool)
        v = ir_const_int(c->f, c->cur, e->as.literal_expr.value, t);
    else if (t && t->kind == IRT_INT && e->kind == EXPR_CHAR)
        v = ir_const_int(c->f, c->cur, (int64_t)(uint8_t)e->as.char_expr.value, t);
    else v = ir_ct_lower(c, E, e);
    int64_t kv;
    if (v && v->type && v->type->kind == IRT_ZINT && t && t->kind == IRT_INT && ir_contract_const(e, &kv))
        v = ir_const_int(c->f, c->cur, kv, t);                         // a module constant
    return v && v->type && v->type->kind == IRT_INT ? v : NULL;
}
static IrValue *ir_ct_lower(LowerCtx *c, IrCtEnv *E, Expr *e) {
    if (!e) return NULL;
    IrValue *r = NULL;
    if (ir_ct_at_type(e)) {
        r = ir_ct_op(c, E, e);
        if (!r && !E->fail_at) E->fail_at = e;
        return r;
    }
    int64_t folded;
    if ((e->kind == EXPR_UNARY || e->kind == EXPR_BINARY) && ir_ct_konst(c, E, e, &folded)) return ir_ct_zconst(c, folded);
    switch (e->kind) {
        case EXPR_LITERAL:
            if (e->as.literal_expr.is_bool) { r = ir_const_int(c->f, c->cur, e->as.literal_expr.value ? 1 : 0, ir_type_bool(c->a)); break; }
            if (e->as.literal_expr.value < 0) {              // a u64 literal past INT64_MAX: its bits, then exact
                r = ir_ct_exact(c, ir_const_int(c->f, c->cur, e->as.literal_expr.value, ir_type_int(c->a, 64, false)));
                break;
            }
            r = ir_ct_zconst(c, e->as.literal_expr.value); break;
        case EXPR_CHAR:
            r = ir_ct_zconst(c, (int64_t)(uint8_t)e->as.char_expr.value); break;
        case EXPR_CAST: {
            Expr *ce = e->as.cast_expr.expr;
            // `as` keeps the value (that it fits is owed apart, ir_ct_wd), a literal's included
            if (e->as.cast_expr.kind != CAST_WRAPPING && e->as.cast_expr.kind != CAST_SATURATING) { r = ir_ct_lower(c, E, ce); break; }
            // `as%` and `as|` compute at a type, as they do at run time, from a value of one
            IrType *dt = ir_lower_type(c, e->as.cast_expr.target_type);
            if (dt && dt->has_refine) {      // a clamp to a refinement takes branches, and a contract has none (rf1)
                fprintf(stderr, "[E141] Error Ln %li, Col %li: a contract cannot clamp to a refined type: compare the "
                        "value with its bounds instead\n", (long)e->line, (long)e->col);
                diagnostic_show_line(e->line, e->col);
                exit(1);
            }
            IrValue *x = ir_ct_typed(c, E, ce);
            if (!x || !dt || dt->kind != IRT_INT) break;
            IrInstr *cv = ir_instr(c->f, IR_CAST, dt, 1);
            cv->operands[0] = x;
            cv->aux.cast_kind = x->type->bits > dt->bits ? IR_CAST_TRUNC
                              : x->type->bits < dt->bits ? (x->type->is_signed ? IR_CAST_SEXT : IR_CAST_ZEXT) : IR_CAST_BITCAST;
            cv->wrap = e->as.cast_expr.kind == CAST_WRAPPING ? IR_WRAP_MODULAR : IR_WRAP_SATURATE;
            ir_emit(c->cur, cv);
            r = cv->result;
            break;
        }
        case EXPR_BUILTIN: r = ir_ct_program(c, E, e); break;   // @sizeof, @alignof
        case EXPR_IDENTIFIER: case EXPR_MEMBER:
            if (e->kind == EXPR_IDENTIFIER)                 // a `forall`'s variable: its QVAR
                for (int k = E->nq - 1; k >= 0 && !r; k--)
                    if (E->qn[k] && e->as.identifier_expr.id && id_bytes_equal(E->qn[k], e->as.identifier_expr.id)) r = E->qv[k];
            if (!r) r = ir_ct_leaf(c, E, e);
            break;
        case EXPR_FORALL: {
            IrCtQ Q;
            if (!ir_ct_qopen(c, E, e, e->as.forall_expr.body, &Q)) break;
            IrValue *p = ir_ct_lower(c, E, e->as.forall_expr.body);
            if (!p || !p->type || p->type->kind != IRT_BOOL) { E->nq--; E->nh = Q.nh0; break; }   // ir_ct_bool reports it
            r = ir_ct_qclose(c, E, &Q, p);
            break;
        }
        case EXPR_INDEX: {                                  // one element; its bounds are E148's (ir_ct_wd)
            IrValue *len, *iv;
            if ((r = ir_ct_table_elem(c, E, e))) break;
            IrValue *p = ir_ct_elem(c, E, e, &len, &iv);
            if (p) r = ir_load(c->f, c->cur, p, ir_lower_type(c, e->type));
            break;
        }
        case EXPR_UNARY: {
            TokenKind op = e->as.unary_expr.op;
            if (op == TOKEN_CONTRACT_OLD) {
                for (int k = 0; k < E->n_old; k++) if (E->old_e[k] == e) { r = E->old_v[k]; break; }
                break;
            }
            if (op == TOKEN_BANG) { r = ir_ct_not(c, E, e->as.unary_expr.right); break; }
            IrValue *x = ir_ct_lower(c, E, e->as.unary_expr.right);
            if (!x) break;
            if (op == TOKEN_MINUS) {
                IrValue *z = ir_ct_exact(c, x);
                if (z) { IrValue *zero = ir_ct_zconst(c, 0);
                         r = ir_binop(c->f, c->cur, IR_SUB, zero, z, ir_type_zint(c->a));
                         c->cur->instrs_tail->wrap = IR_WRAP_EXACT; }
            }
            break;
        }
        case EXPR_BINARY: {
            TokenKind op = e->as.binary_expr.op;
            IrValue *x = ir_ct_lower(c, E, e->as.binary_expr.left);
            IrValue *y = x ? ir_ct_lower(c, E, e->as.binary_expr.right) : NULL;
            if (!x || !y || !x->type || !y->type) break;
            if (op == TOKEN_KEYWORD_AND || op == TOKEN_KEYWORD_OR) {
                if (x->type->kind != IRT_BOOL || y->type->kind != IRT_BOOL) break;
                r = ir_binop(c->f, c->cur, op == TOKEN_KEYWORD_AND ? IR_AND : IR_OR, x, y, ir_type_bool(c->a));
                break;
            }
            if (op == TOKEN_PLUS || op == TOKEN_MINUS || op == TOKEN_ASTERISK || op == TOKEN_SLASH || op == TOKEN_PERCENT) {
                IrValue *zx = ir_ct_exact(c, x), *zy = zx ? ir_ct_exact(c, y) : NULL;
                if (!zx || !zy) break;
                IrOp o = op == TOKEN_PLUS ? IR_ADD : op == TOKEN_MINUS ? IR_SUB : op == TOKEN_ASTERISK ? IR_MUL
                       : op == TOKEN_SLASH ? IR_SDIV : IR_SREM;       // exact: truncating, as Lain's `/`
                r = ir_binop(c->f, c->cur, o, zx, zy, ir_type_zint(c->a));
                c->cur->instrs_tail->wrap = IR_WRAP_EXACT;
                break;
            }
            IrCmp cmp; bool eq = op == TOKEN_EQUAL_EQUAL, ne = op == TOKEN_BANG_EQUAL;
            // A literal against a real integer it fits is that integer's constant: the comparison
            // then stays an ordinary IR_ICMP of one type (the commonest contract, `c.pos >= 1`).
            for (int side = 0; side < 2; side++) {
                Expr *le = side ? e->as.binary_expr.right : e->as.binary_expr.left;
                IrValue **lv = side ? &y : &x, *other = side ? x : y;
                if (!le || !other->type || other->type->kind != IRT_INT || !(*lv)->type || (*lv)->type->kind != IRT_ZINT) continue;
                int64_t lit;
                if (le->kind == EXPR_LITERAL && !le->as.literal_expr.is_bool && le->as.literal_expr.value >= 0) lit = le->as.literal_expr.value;
                else if (le->kind == EXPR_CHAR) lit = (int64_t)(uint8_t)le->as.char_expr.value;
                else continue;
                if (!ir_int_const_fits(lit, other->type)) continue;
                ir_ghost_mode++; *lv = ir_const_int(c->f, c->cur, lit, other->type); ir_ghost_mode--;
            }
            if (x->type->kind == IRT_BOOL && y->type->kind == IRT_BOOL && (eq || ne)) {
                r = ir_icmp(c->f, c->cur, eq ? IR_CMP_EQ : IR_CMP_NE, x, y); break;
            }
            bool same = x->type->kind == IRT_INT && y->type->kind == IRT_INT &&
                        x->type->bits == y->type->bits && x->type->is_signed == y->type->is_signed;
            if (!same) { x = ir_ct_exact(c, x); y = x ? ir_ct_exact(c, y) : NULL; if (!x || !y) break; }
            bool sgn = !same || x->type->is_signed;                    // exact integers compare as signed
            if (eq) cmp = IR_CMP_EQ; else if (ne) cmp = IR_CMP_NE;
            else if (!ir_tok_cmp(op, sgn, &cmp)) break;
            r = ir_icmp(c->f, c->cur, cmp, x, y);
            break;
        }
        default: break;
    }
    if (!r && !E->fail_at) E->fail_at = e;
    return r;
}
// Lower one contract to a bool; NULL (and a diagnostic, exit) where it cannot be stated.
static IrValue *ir_ct_bool(LowerCtx *c, IrCtEnv *E, Expr *e) {
    ir_ghost_mode++;
    IrValue *v = ir_ct_lower(c, E, e);
    ir_ghost_mode--;
    if (!v || !v->type || v->type->kind != IRT_BOOL) {
        Expr *at = E->fail_at ? E->fail_at : e;
        fprintf(stderr, "[E141] Error Ln %li, Col %li: this contract cannot be stated %s: its shape is one "
                "the compiler does not lower yet\n", (long)at->line, (long)at->col,
                E->call ? "at this call" : "in this function");
        diagnostic_show_line(at->line, at->col);
        exit(1);
    }
    return v;
}
// `!e` in a contract, with the negation pushed into the comparisons: `!(x >= y)` is `x < y`, and
// `!(p and q)` is `!p or !q` (De Morgan). The judge reads a comparison, and an `or` of them, but
// not a bool XOR-ed with true: `!(x >= y) or x >= y` was refused as a precondition (E012). Over
// the integers each flip is exact; a bool name or element is still XOR-ed.
static IrValue *ir_ct_not(LowerCtx *c, IrCtEnv *E, Expr *e) {
    if (!e) return NULL;
    IrType *bt = ir_type_bool(c->a);
    if (e->kind == EXPR_LITERAL && e->as.literal_expr.is_bool)
        return ir_const_int(c->f, c->cur, e->as.literal_expr.value ? 0 : 1, bt);
    if (e->kind == EXPR_UNARY && e->as.unary_expr.op == TOKEN_BANG) return ir_ct_lower(c, E, e->as.unary_expr.right);
    if (e->kind == EXPR_BINARY) {
        TokenKind op = e->as.binary_expr.op, flip = TOKEN_EOF;
        if (op == TOKEN_KEYWORD_AND || op == TOKEN_KEYWORD_OR) {
            IrValue *x = ir_ct_not(c, E, e->as.binary_expr.left);
            IrValue *y = x ? ir_ct_not(c, E, e->as.binary_expr.right) : NULL;
            if (!x || !y) return NULL;
            return ir_binop(c->f, c->cur, op == TOKEN_KEYWORD_AND ? IR_OR : IR_AND, x, y, bt);
        }
        switch (op) {
            case TOKEN_ANGLE_BRACKET_LEFT:        flip = TOKEN_ANGLE_BRACKET_RIGHT_EQUAL; break;
            case TOKEN_ANGLE_BRACKET_LEFT_EQUAL:  flip = TOKEN_ANGLE_BRACKET_RIGHT; break;
            case TOKEN_ANGLE_BRACKET_RIGHT:       flip = TOKEN_ANGLE_BRACKET_LEFT_EQUAL; break;
            case TOKEN_ANGLE_BRACKET_RIGHT_EQUAL: flip = TOKEN_ANGLE_BRACKET_LEFT; break;
            case TOKEN_EQUAL_EQUAL:               flip = TOKEN_BANG_EQUAL; break;
            case TOKEN_BANG_EQUAL:                flip = TOKEN_EQUAL_EQUAL; break;
            default: break;
        }
        if (flip != TOKEN_EOF) {
            Expr t = *e;                                     // the same operands, the opposite test
            t.as.binary_expr.op = flip;
            Expr *fa = E->fail_at;
            IrValue *r = ir_ct_lower(c, E, &t);
            if (E->fail_at == &t) E->fail_at = fa ? fa : e;
            return r;
        }
    }
    IrValue *x = ir_ct_lower(c, E, e);
    if (!x || !x->type || x->type->kind != IRT_BOOL) return NULL;
    return ir_binop(c->f, c->cur, IR_XOR, x, ir_const_int(c->f, c->cur, 1, bt), bt);
}
// E148, WELL-DEFINEDNESS (contracts plan, phase 3). A contract's element read is total
// (ir_ct_elem), so the contract's VALUE never fails; that its indices lie within their arrays is
// owed apart, here, before the contract is relied on where it is written: at the callee's entry,
// at each return, on each edge into a loop's header. Each index is owed under the guards to its
// left, as `and` and `or` read: in `p and q`, q's reads under p; in `p or q`, under !p. The
// obligation is one disjunction, `!guard1 or ... or 0 <= i < a.len`, each guard negated into its
// comparisons (ir_ct_not): the shape the judge reads. So `i >= a.len or a[i] > 0` owes
// `i >= a.len or i < a.len`, and `a[i] > 0` alone owes `i < a.len`. Where a contract is only
// ASSUMED (after a call, at a loop's header), it was proved well-defined where it was owed. A
// caller does not owe a `requires`'s well-definedness: the callee owes it from its parameters'
// types and the `requires` before it, which the caller establishes first.
typedef struct { Expr *e; bool holds; } IrCtGuard;           // e is true (holds) or false (!holds)
#define IR_CT_MAXG 64
// `ok` owed at e under its guards, closed over the `forall`s opened for it.
static void ir_ct_owe(LowerCtx *c, IrCtEnv *E, IrValue *ok, IrCtGuard *gd, int ng, IrCtQ *Q, int nopen, Expr *e, int code) {
    IrType *bt = ir_type_bool(c->a);
    IrValue *dis = NULL;                                       // !guard1 or ... or ok
    for (int k = 0; k < ng; k++) {
        IrValue *t = gd[k].holds ? ir_ct_not(c, E, gd[k].e) : ir_ct_lower(c, E, gd[k].e);
        if (!t) return;                                        // ir_ct_bool reports it
        dis = dis ? ir_binop(c->f, c->cur, IR_OR, dis, t, bt) : t;
    }
    ok = dis ? ir_binop(c->f, c->cur, IR_OR, dis, ok, bt) : ok;
    while (nopen-- > 0) ok = ir_ct_qclose(c, E, &Q[nopen], ok);   // `forall k in lo..hi: ...`
    isize sl = ir_cur_line, sc = ir_cur_col;
    if (e->line) { ir_cur_line = e->line; ir_cur_col = e->col; }
    ir_assert_coded(c->f, c->cur, ok, code);
    ir_cur_line = sl; ir_cur_col = sc;
}
static void ir_ct_wd(LowerCtx *c, IrCtEnv *E, Expr *e, IrCtGuard *gd, int ng) {
    if (!e) return;
    switch (e->kind) {
        case EXPR_UNARY:
            if (e->as.unary_expr.op == TOKEN_CONTRACT_OLD) return;    // read at entry, and owed there
            ir_ct_wd(c, E, e->as.unary_expr.right, gd, ng);
            return;
        case EXPR_MEMBER:
            ir_ct_wd(c, E, e->as.member_expr.target, gd, ng);
            return;
        case EXPR_CAST: {
            // `x as T` is x, and that x is a T is owed (E086), under the guards, as an index's bounds
            Expr *ce = e->as.cast_expr.expr;
            ir_ct_wd(c, E, ce, gd, ng);
            IrType *dt = ir_lower_type(c, e->as.cast_expr.target_type);
            int64_t lo, hi;
            if (e->as.cast_expr.kind == CAST_WRAPPING || e->as.cast_expr.kind == CAST_SATURATING || !dt || dt->kind != IRT_INT ||
                (ce && ce->kind == EXPR_LITERAL && (ce->as.literal_expr.value < 0 || ir_int_const_fits(ce->as.literal_expr.value, dt)))) return;
            // a value read at a type the target holds: nothing to owe (arithmetic is exact, so it has none)
            bool read = ce && (ce->kind == EXPR_MEMBER || ce->kind == EXPR_INDEX || (ce->kind == EXPR_IDENTIFIER && E->nwq == 0));
            IrType *st = read ? ir_lower_type(c, ce->type) : NULL;
            bool u64 = !dt->is_signed && dt->bits == 64, have = st && st->kind == IRT_INT;
            if (u64) { lo = 0; hi = 0; } else if (!irtype_int_range(dt, &lo, &hi)) return;
            // each end apart, and only one the value's own type leaves open
            for (int top = 0; top < 2; top++) {
                if (have && (top ? st->bits - st->is_signed <= dt->bits - dt->is_signed
                                 : !st->is_signed || (dt->is_signed && st->bits <= dt->bits))) continue;
                IrCtQ Q[IR_CT_MAXQ];
                int nopen = 0;
                for (; nopen < E->nwq; nopen++) if (!ir_ct_qopen(c, E, E->wq[nopen], e, &Q[nopen])) break;
                if (nopen < E->nwq) { while (nopen-- > 0) { E->nq--; E->nh = Q[nopen].nh0; } return; }
                IrValue *x = ir_ct_lower(c, E, ce), *z = x ? ir_ct_exact(c, x) : NULL;
                if (!z) return;                                        // ir_ct_bool reports it
                IrValue *end = !top ? ir_ct_zconst(c, lo)
                             : u64 ? ir_ct_exact(c, ir_const_int(c->f, c->cur, -1, dt)) : ir_ct_zconst(c, hi);
                IrValue *ok = ir_icmp(c->f, c->cur, top ? IR_CMP_SLE : IR_CMP_SGE, z, end);
                ir_ct_owe(c, E, ok, gd, ng, Q, nopen, e, 186);
            }
            return;
        }
        case EXPR_BINARY: {
            TokenKind op = e->as.binary_expr.op;
            ir_ct_wd(c, E, e->as.binary_expr.left, gd, ng);
            if ((op == TOKEN_KEYWORD_AND || op == TOKEN_KEYWORD_OR) && ng < IR_CT_MAXG) {
                gd[ng].e = e->as.binary_expr.left; gd[ng].holds = op == TOKEN_KEYWORD_AND;
                ir_ct_wd(c, E, e->as.binary_expr.right, gd, ng + 1);
            } else if (op == TOKEN_KEYWORD_AND || op == TOKEN_KEYWORD_OR) {
                fprintf(stderr, "[E141] Error Ln %li, Col %li: more than %d `and`/`or` guards around one read in a contract\n",
                        (long)e->line, (long)e->col, IR_CT_MAXG);
                diagnostic_show_line(e->line, e->col);
                exit(1);
            } else ir_ct_wd(c, E, e->as.binary_expr.right, gd, ng);
            return;
        }
        case EXPR_FORALL: {
            // a read inside is owed for every value of the variable: as a `forall` over the same range
            Expr *rg = e->as.forall_expr.range;
            ir_ct_wd(c, E, rg->as.range_expr.start, gd, ng);
            ir_ct_wd(c, E, rg->as.range_expr.end, gd, ng);
            if (E->nwq >= IR_CT_MAXQ) return;                          // ir_ct_qopen refuses it
            E->wq[E->nwq++] = e;
            ir_ct_wd(c, E, e->as.forall_expr.body, gd, ng);
            E->nwq--;
            return;
        }
        case EXPR_INDEX: {
            ir_ct_wd(c, E, e->as.index_expr.target, gd, ng);
            ir_ct_wd(c, E, e->as.index_expr.index, gd, ng);
            // ★ EACH END IS OWED APART (ap1b). The two were one `and`, and a proof goal is a comparison: any
            // index but a plain usize (a u8, an i32, `i + 1`) was never proved in bounds, so `requires
            // a[i] < 10` with `i u8 < 4` was E148, and every `assert` that reads an array since ap1.
            for (int top = 0; top < 2; top++) {
                IrCtQ Q[IR_CT_MAXQ];
                int nopen = 0;
                for (; nopen < E->nwq; nopen++) if (!ir_ct_qopen(c, E, E->wq[nopen], e, &Q[nopen])) break;
                if (nopen < E->nwq) { while (nopen-- > 0) { E->nq--; E->nh = Q[nopen].nh0; } return; }
                IrValue *len, *iv;
                if (!ir_ct_elem(c, E, e, &len, &iv)) return;          // ir_ct_bool reports it
                bool uns = iv->type->kind == IRT_INT && !iv->type->is_signed;
                if (uns) top = 1;                                     // never below 0: only the upper end
                IrValue *ok;
                if (uns && iv->type->bits == len->type->bits)
                    ok = ir_icmp(c->f, c->cur, IR_CMP_ULT, iv, len);  // the commonest: a usize index
                else {
                    IrValue *zi = ir_ct_exact(c, iv), *zl = zi && top ? ir_ct_exact(c, len) : NULL;
                    if (!zi || (top && !zl)) return;
                    ok = top ? ir_icmp(c->f, c->cur, IR_CMP_SLT, zi, zl)
                             : ir_icmp(c->f, c->cur, IR_CMP_SGE, zi, ir_ct_zconst(c, 0));
                }
                ir_ct_owe(c, E, ok, gd, ng, Q, nopen, e, 148);
            }
            return;
        }
        default: return;
    }
}
// The top-level conjuncts of a contract, left to right: `p and q and r` is three facts.
static int ir_ct_conjuncts(Expr *e, Expr **out, int n, int cap) {
    if (e && e->kind == EXPR_BINARY && e->as.binary_expr.op == TOKEN_KEYWORD_AND) {
        n = ir_ct_conjuncts(e->as.binary_expr.left, out, n, cap);
        return ir_ct_conjuncts(e->as.binary_expr.right, out, n, cap);
    }
    if (n < cap) out[n] = e;
    return n + 1;
}
// One contract, stated where it is owed (code, an IR_ASSERT) or relied on (code 0, an IR_ASSUME).
// Each top-level conjunct is its own fact, in order: the judge reads a comparison, and an `and`
// of two as one bool it could not relate to them, so `requires x > 0 and y > 0` was refused at
// `f(1, 5)` (E012). Where owe_wd, each conjunct's reads are owed first (E148), under the
// conjuncts before it, which is what `and` means.
// The function contract ir_ct_state states (ck1): kind << 24 | index << 8, and the call for a
// caller's instance. Its callers set them; each conjunct's own ASSERT or ASSUME is marked, never
// the reads owed before it (those are owed on one side only).
static int32_t ir_ct_pos;
static IrInstr *ir_ct_pos_call;
static void ir_ct_state(LowerCtx *c, IrCtEnv *E, Expr *e, int code, bool owe_wd) {
    Expr *cj[IR_CT_MAXG];
    int n = ir_ct_conjuncts(e, cj, 0, IR_CT_MAXG);
    if (n > IR_CT_MAXG) {
        fprintf(stderr, "[E141] Error Ln %li, Col %li: more than %d conjuncts in one contract\n",
                (long)e->line, (long)e->col, IR_CT_MAXG);
        diagnostic_show_line(e->line, e->col);
        exit(1);
    }
    IrCtGuard gd[IR_CT_MAXG];
    E->assumed = !owe_wd;
    E->at_call = !owe_wd && code > 0;
    for (int j = 0; j < n; j++) {
        if (owe_wd) {
            ir_ghost_mode++;
            ir_ct_wd(c, E, cj[j], gd, j);
            ir_ghost_mode--;
        }
        IrValue *v = ir_ct_bool(c, E, cj[j]);
        ir_ghost_mode++;
        if (ir_ct_pos) { ir_ct_mark = ir_ct_pos | (j & 0xff); ir_ct_mark_call = ir_ct_pos_call; }
        if (code > 0) ir_assert_coded(c->f, c->cur, v, code);
        else if (code < 0) ir_assume_trusted(c->f, c->cur, v);          // the programmer's `assume`
        else { if (!ir_ct_mark) ir_ct_mark = IR_CT_POS(IR_CT_INV, 0); ir_assume(c->f, c->cur, v); }
        ir_ct_mark = 0; ir_ct_mark_call = NULL;
        ir_ghost_mode--;
        gd[j].e = cj[j]; gd[j].holds = true;
    }
}
static void ir_ct_owe_wd(LowerCtx *c, IrCtEnv *E, Expr *e) {
    IrCtGuard gd[IR_CT_MAXG];
    ir_ghost_mode++;
    ir_ct_wd(c, E, e, gd, 0);
    ir_ghost_mode--;
}
static void ir_ct_collect_old(Expr *e, Expr **out, int *n, int cap) {
    if (!e) return;
    if (e->kind == EXPR_UNARY && e->as.unary_expr.op == TOKEN_CONTRACT_OLD) { if (*n < cap) out[(*n)++] = e; return; }
    if (e->kind == EXPR_UNARY) ir_ct_collect_old(e->as.unary_expr.right, out, n, cap);
    if (e->kind == EXPR_BINARY) { ir_ct_collect_old(e->as.binary_expr.left, out, n, cap);
                                  ir_ct_collect_old(e->as.binary_expr.right, out, n, cap); }
    if (e->kind == EXPR_MEMBER) ir_ct_collect_old(e->as.member_expr.target, out, n, cap);
    if (e->kind == EXPR_CAST)   ir_ct_collect_old(e->as.cast_expr.expr, out, n, cap);
    if (e->kind == EXPR_INDEX)  ir_ct_collect_old(e->as.index_expr.index, out, n, cap);
    if (e->kind == EXPR_FORALL) { ir_ct_collect_old(e->as.forall_expr.range->as.range_expr.start, out, n, cap);
                                  ir_ct_collect_old(e->as.forall_expr.range->as.range_expr.end, out, n, cap);
                                  ir_ct_collect_old(e->as.forall_expr.body, out, n, cap); }
}
// The `old e` that are an operand of an operator at a type: they are read at e's own type.
static bool ir_ct_old_typed(Expr *e, Expr *old, bool typed) {
    if (!e) return false;
    if (e == old) return typed;
    if (e->kind == EXPR_UNARY)  return ir_ct_old_typed(e->as.unary_expr.right, old, e->as.unary_expr.op != TOKEN_BANG && (typed || ir_ct_at_type(e)));
    if (e->kind == EXPR_CAST)   return ir_ct_old_typed(e->as.cast_expr.expr, old, typed || e->as.cast_expr.kind == CAST_WRAPPING || e->as.cast_expr.kind == CAST_SATURATING);
    if (e->kind == EXPR_INDEX)  return ir_ct_old_typed(e->as.index_expr.index, old, false);
    if (e->kind == EXPR_FORALL) return ir_ct_old_typed(e->as.forall_expr.range->as.range_expr.start, old, false) ||
                                       ir_ct_old_typed(e->as.forall_expr.range->as.range_expr.end, old, false) ||
                                       ir_ct_old_typed(e->as.forall_expr.body, old, false);
    if (e->kind != EXPR_BINARY) return false;
    typed = typed || ir_ct_at_type(e);
    return ir_ct_old_typed(e->as.binary_expr.left, old, typed) || ir_ct_old_typed(e->as.binary_expr.right, old, typed);
}
static int ir_ct_olds(LowerCtx *c, IrCtEnv *E, Decl *fn, Expr ***oe, IrValue ***ov) {
    Expr *buf[64]; int n = 0;
    for (ExprList *q = fn->as.function_decl.post_contracts; q; q = q->next) ir_ct_collect_old(q->expr, buf, &n, 64);
    if (n == 64) {
        fprintf(stderr, "[E141] Error Ln %li, Col %li: more than 63 `old` values in one function's `ensures`\n",
                (long)buf[63]->line, (long)buf[63]->col);
        diagnostic_show_line(buf[63]->line, buf[63]->col);
        exit(1);
    }
    *oe = n ? arena_push_many_aligned(c->a, Expr *, n) : NULL;
    *ov = n ? arena_push_many_aligned(c->a, IrValue *, 2 * n) : NULL;   // n exact values, then n of a type
    E->assumed = E->call != NULL;
    E->at_call = false;
    for (int k = 0; k < n; k++) {
        (*oe)[k] = buf[k];
        if (!E->call) ir_ct_owe_wd(c, E, buf[k]->as.unary_expr.right);
        ir_ghost_mode++;
        IrValue *v = ir_ct_lower(c, E, buf[k]->as.unary_expr.right);
        ir_ghost_mode--;
        if (!v) { E->fail_at = buf[k]; (void)ir_ct_bool(c, E, buf[k]); }
        (*ov)[k] = (*ov)[n + k] = v;
        bool typed = false;
        for (ExprList *q = fn->as.function_decl.post_contracts; q && !typed; q = q->next) typed = ir_ct_old_typed(q->expr, buf[k], false);
        if (typed && v->type && v->type->kind == IRT_ZINT) {
            ir_ghost_mode++;
            (*ov)[n + k] = ir_ct_typed(c, E, buf[k]->as.unary_expr.right);
            ir_ghost_mode--;
        }
    }
    return n;
}
// Callee entry: assume each `requires`; read each `old e` of the ensures.
static void ir_ct_entry(LowerCtx *c, Decl *fn) {
    IrCtEnv E; memset(&E, 0, sizeof E); E.fn = fn; E.own = true;
    { int i = 0;
      for (ExprList *q = fn->as.function_decl.pre_contracts; q; q = q->next, i++) {
          ir_ct_pos = IR_CT_POS(IR_CT_REQ, i); ir_ct_pos_call = NULL;
          ir_ct_state(c, &E, q->expr, 0, true);
          ir_ct_pos = 0; } }
    c->ens_n_old = ir_ct_olds(c, &E, fn, &c->ens_old_e, &c->ens_old_v);
}
// Each return of the callee: owe each `ensures` (E144).
static void ir_ct_return(LowerCtx *c) {
    Decl *fn = c->fdecl;
    if (!fn || fn->kind != DECL_FUNCTION) return;
    IrCtEnv E; memset(&E, 0, sizeof E); E.fn = fn; E.own = true;
    E.old_e = c->ens_old_e; E.old_v = c->ens_old_v; E.n_old = c->ens_n_old;
    IrLocal *live = c->locals;
    c->locals = c->params;                                   // the contract's names, not the return's (hole 53)
    { int i = 0;
      for (ExprList *q = fn->as.function_decl.post_contracts; q; q = q->next, i++) {
          ir_ct_pos = IR_CT_POS(IR_CT_ENS, i); ir_ct_pos_call = NULL;
          ir_ct_state(c, &E, q->expr, 144, true);
          ir_ct_pos = 0; } }
    c->locals = live;
}
// A call, before it is emitted: owe each `requires` over the arguments (E012); read each `old e`.
static int ir_ct_call_pre(LowerCtx *c, Decl *callee, IrInstr *call, Expr ***oe, IrValue ***ov) {
    *oe = NULL; *ov = NULL;
    if (!callee || (callee->kind != DECL_FUNCTION && callee->kind != DECL_EXTERN_FUNCTION)) return 0;
    if (!callee->as.function_decl.pre_contracts && !callee->as.function_decl.post_contracts) return 0;
    IrCtEnv E; memset(&E, 0, sizeof E); E.fn = callee; E.call = call;
    { int i = 0;
      for (ExprList *q = callee->as.function_decl.pre_contracts; q; q = q->next, i++) {
          ir_ct_pos = IR_CT_POS(IR_CT_REQ, i); ir_ct_pos_call = call;
          ir_ct_state(c, &E, q->expr, 12, false);
          ir_ct_pos = 0; ir_ct_pos_call = NULL; } }
    return ir_ct_olds(c, &E, callee, oe, ov);
}
// A loop's `invariant P` clauses (spec 09), after the loop is lowered. Every edge into the header
// owes P at the end of the block it leaves: the entry edge (E146) and every back edge, a `continue`
// and a `for` step included (E147). The header assumes P. That is induction over the arrivals at
// the header: each arrival came along an edge on which P was proved, and on a back edge the proof
// may use P at the header's previous arrival, which dominates the body. A header entered by a
// conditional branch would make the owed P hold on the other path too; that is refused, never
// guessed (no loop the lowering builds has one).
static void ir_ct_loop(LowerCtx *c, IrBlock *pre, IrBlock *head, ExprList *invs) {
    if (!invs) return;
    IrBlock *save = c->cur; isize sl = ir_cur_line, sc = ir_cur_col;
    IrCtEnv E; memset(&E, 0, sizeof E); E.fn = c->fdecl;
    for (IrBlock *b = c->f->blocks; b; b = b->next) {
        bool into = (b->term.kind == IR_TERM_BR && b->term.a == head);
        bool cond_into = b->term.kind == IR_TERM_BR_COND && (b->term.a == head || b->term.b == head);
        if (cond_into) {
            Expr *at = invs->expr;
            fprintf(stderr, "[E141] Error Ln %li, Col %li: this loop's header is entered by a conditional branch, "
                    "so its invariant cannot be owed on one edge alone\n", (long)at->line, (long)at->col);
            diagnostic_show_line(at->line, at->col);
            exit(1);
        }
        if (!into) continue;
        c->cur = b;
        for (ExprList *q = invs; q; q = q->next) {
            if (q->expr && q->expr->line) { ir_cur_line = q->expr->line; ir_cur_col = q->expr->col; }
            ir_ct_state(c, &E, q->expr, b == pre ? 146 : 147, true);
        }
    }
    c->cur = head;
    for (ExprList *q = invs; q; q = q->next) {
        if (q->expr && q->expr->line) { ir_cur_line = q->expr->line; ir_cur_col = q->expr->col; }
        ir_ct_state(c, &E, q->expr, 0, false);
    }
    c->cur = save; ir_cur_line = sl; ir_cur_col = sc;
}
// The same call, after it: assume each `ensures` of the callee.
static void ir_ct_call_post(LowerCtx *c, Decl *callee, IrInstr *call, Expr **oe, IrValue **ov, int n_old) {
    if (!callee || (callee->kind != DECL_FUNCTION && callee->kind != DECL_EXTERN_FUNCTION)) return;
    IrCtEnv E; memset(&E, 0, sizeof E); E.fn = callee; E.call = call; E.old_e = oe; E.old_v = ov; E.n_old = n_old;
    { int i = 0;
      for (ExprList *q = callee->as.function_decl.post_contracts; q; q = q->next, i++) {
          ir_ct_pos = IR_CT_POS(IR_CT_ENS, i); ir_ct_pos_call = call;
          ir_ct_state(c, &E, q->expr, 0, false);
          ir_ct_pos = 0; ir_ct_pos_call = NULL; } }
}

// B2 (contracts): a callee's return refinement `result OP rhs` (`func f(..) usize <= m`)
// becomes a post-call `assume(v OP <that>)` — the caller LEARNS the ensures. rhs is resolved
// against the call's arguments by the same function that resolves a precondition's: a literal,
// a parameter, a parameter's `.len` (`usize < a.len`, I.1), or a sum or difference of those.
static IrValue *ir_resolve_contract_rhs(LowerCtx *c, Decl *callee, IrInstr *call, Expr *rhs, IrType *ty);  // fwd
// A result bound's right-hand side, its names of module constants bound: `<= MAX`, and the K of `<= n + K`. A name of a parameter is
// the parameter's, whatever constant has it.
static Expr *ir_bind_const_parts(Expr *e, Decl *fn) {
    if (e && e->kind == EXPR_BINARY) {
        ir_bind_const_parts(e->as.binary_expr.left, fn); ir_bind_const_parts(e->as.binary_expr.right, fn);
    } else if (e && !sema_expr_names_param(e, fn->as.function_decl.params, 0)) sema_bind_const_names(e, 0);
    return e;
}
enum { IR_RES_LEN = 200 };   // the conjunct number of a result's length, past every written refinement of it
static bool ir_contract_const(Expr *e, int64_t *v);
static IrType *ir_ret_len_ty(LowerCtx *c, Expr *rhs) {
    int64_t k; IrType *t = rhs && rhs->type ? ir_lower_type(c, rhs->type) : NULL;
    bool neg = ir_contract_const(rhs, &k) && k < 0 && !(t && t->kind == IRT_INT && !t->is_signed);
    return ir_type_int(c->a, 64, neg);
}
static Expr *ir_ret_len_rhs(Decl *fn) { return ir_bind_const_parts(fn->as.function_decl.return_type->size_expr, fn); }
static bool ir_len_cmp(const Type *t, IrCmp *cmp) {
    if (t->size_relop == 0 || t->size_relop == TOKEN_EQUAL_EQUAL) { *cmp = IR_CMP_EQ; return true; }
    return ir_tok_cmp(t->size_relop, false, cmp);
}
// A result's written length, at a call: `slice_len(v) OP <that>`, the right-hand side resolved as a refinement's is.
static void ir_ret_len_learn(LowerCtx *c, Decl *callee, IrValue *v, IrInstr *call) {
    if (!callee || (callee->kind != DECL_FUNCTION && callee->kind != DECL_EXTERN_FUNCTION) || !v || !v->type || v->type->kind != IRT_SLICE) return;
    const Type *t = callee->as.function_decl.return_type;
    IrCmp cmp;
    if (!ir_sized_slice(t) || !ir_len_cmp(t, &cmp)) return;
    Expr *rhs = ir_ret_len_rhs(callee);
    IrValue *rv = ir_resolve_contract_rhs(c, callee, call, rhs, ir_ret_len_ty(c, rhs));
    if (!rv || !rv->type || rv->type->kind != IRT_INT) return;
    IrValue *len = ir_slice_len(c->f, c->cur, v);
    int gh = ir_len_may_be_negative(rv); ir_ghost_mode += gh;
    IrValue *cv = ir_len_icmp(c, cmp, len, rv);
    ir_ct_mark = IR_CT_POS(IR_CT_RES, IR_RES_LEN); ir_ct_mark_call = call;
    if (callee->as.function_decl.body) ir_assume(c->f, c->cur, cv);
    else                               ir_assume_trusted(c->f, c->cur, cv);
    ir_ghost_mode -= gh;
    ir_ct_mark = 0; ir_ct_mark_call = NULL;
}
static void ir_lower_return_ensures(LowerCtx *c, Decl *callee, IrValue *v, IrInstr *call) {
    ir_ret_len_learn(c, callee, v, call);
    if (!callee || callee->kind==DECL_STRUCT || !v || !v->type || v->type->kind!=IRT_INT) return;
    int rci = -1;
    for (ExprList *rc = callee->as.function_decl.return_constraints; rc; rc = rc->next) {
        Expr *con = rc->expr;
        rci++;
        if (!con || con->kind!=EXPR_BINARY) continue;
        Expr *rhs = ir_bind_const_parts(con->as.binary_expr.right, callee);
        IrValue *rv = ir_resolve_contract_rhs(c, callee, call, rhs, v->type);
        if (rv && (!rv->type || rv->type->kind != IRT_INT)) rv = NULL;
        IrCmp cmp;
        if (rv && ir_tok_cmp(con->as.binary_expr.op, v->type->is_signed, &cmp)) {
            // A Lain callee PROVES its return refinement (E086 at each return); an extern's is
            // believed, so the fact is the programmer's word, not the compiler's.
            IrValue *cv = ir_icmp(c->f, c->cur, ir_bound_cmp(cmp, v, rv), v, rv);
            ir_ct_mark = IR_CT_POS(IR_CT_RES, rci); ir_ct_mark_call = call;
            if (callee->as.function_decl.body) ir_assume(c->f, c->cur, cv);
            else                               ir_assume_trusted(c->f, c->cur, cv);
            ir_ct_mark = 0; ir_ct_mark_call = NULL;
        }
    }
}

// The callee side of a return refinement's right-hand side: EXACTLY the shapes
// ir_resolve_contract_rhs resolves at a call — a literal, a parameter, a parameter's `.len`, and
// `+`/`-` of those — resolved against this function's own parameters. The two must agree term
// for term: a shape the call site resolves and this one does not would license an assume nobody
// asserted. (The first cut lowered `a.len - 1` as an untyped expression here, its values came out
// `void`, the assert was silently dropped, and the caller still assumed it.)
static IrType *ir_unrefined(LowerCtx *c, IrType *t);
// ★ A BOUND'S CONSTANT IS THE NUMBER THAT IS WRITTEN. Typed as what it bounds, the -1 of `b u64 == -1` was 2^64 - 1 at a call and
// -1 in the function: `f(0xffffffffffffffff)` was accepted, the function assumed what no b is, and `t[b]` in it was proved. Below
// 64 bits the same stopped the compiler, as `b u8 < 300` did. A constant its type cannot hold is an i64, and ir_bound_cmp compares.
static IrValue *ir_bound_const(LowerCtx *c, int64_t k, IrType *ty) {
    bool holds = ty && ty->kind == IRT_INT && ir_int_const_fits(k, ty) && (k >= 0 || ty->is_signed);
    return ir_const_int(c->f, c->cur, k, holds || !ty || ty->kind != IRT_INT ? ty : ir_type_int(c->a, 64, true));
}
static IrValue *ir_contract_rhs_in_callee(LowerCtx *c, Expr *rhs, IrType *ty) {
    if (!rhs) return NULL;
    { int64_t kv; if (ir_contract_const(rhs, &kv)) return ir_bound_const(c, kv, ty); }   // as the call site
    if (rhs->kind==EXPR_LITERAL) return ir_const_int(c->f, c->cur, rhs->as.literal_expr.value, ty);
    if (rhs->kind==EXPR_BINARY &&
        (rhs->as.binary_expr.op==TOKEN_PLUS || rhs->as.binary_expr.op==TOKEN_MINUS)) {
        IrValue *l = ir_contract_rhs_in_callee(c, rhs->as.binary_expr.left,  ty);
        IrValue *r = ir_contract_rhs_in_callee(c, rhs->as.binary_expr.right, ty);
        if (!l || !r || !l->type || l->type->kind!=IRT_INT) return NULL;
        return ir_binop(c->f, c->cur, rhs->as.binary_expr.op==TOKEN_PLUS ? IR_ADD : IR_SUB, l, r, ir_unrefined(c, l->type));   // `n + 1` is no `n`
    }
    Id *nm = NULL; bool is_len = false;
    if (rhs->kind==EXPR_IDENTIFIER) nm = rhs->as.identifier_expr.id;
    else if (rhs->kind==EXPR_MEMBER && rhs->as.member_expr.member && rhs->as.member_expr.member->length==3
             && strncmp(rhs->as.member_expr.member->name,"len",3)==0
             && rhs->as.member_expr.target && rhs->as.member_expr.target->kind==EXPR_IDENTIFIER) {
        nm = rhs->as.member_expr.target->as.identifier_expr.id; is_len = true;
    }
    if (!nm) return NULL;
    IrLocal *l = ir_param_local(c, nm);
    IrValue *pv = (l && l->param) ? l->param : NULL;         // a parameter, as at the call site
    if (!pv) return NULL;
    if (is_len) {
        Type *at = rhs->as.member_expr.target->type;
        while (at && at->kind == TYPE_COMPTIME) at = at->element_type;
        if (at && at->kind == TYPE_ARRAY && at->array_len >= 0)   // a fixed array: its constant
            return ir_const_int(c->f, c->cur, at->array_len, ir_type_int(c->a,64,false));
        if (pv->type && pv->type->kind==IRT_ARRAY && pv->type->array_len >= 0)
            return ir_const_int(c->f, c->cur, pv->type->array_len, ir_type_int(c->a,64,false));
        return (pv->type && pv->type->kind==IRT_SLICE) ? ir_slice_len(c->f, c->cur, pv) : NULL;
    }
    return pv;
}

// B2 (ensures, CALLEE side — the soundness dual of ir_lower_return_ensures): at each
// `return e` in a function declaring `result OP rhs`, emit `assert(e OP rhs)`. The callee
// must PROVE its own postcondition; only that discharge licenses the caller's post-call
// `assume`. Without this, the caller would trust a front-end ensures the IR never checks —
// a lying/sketchy front-end could then prove a false bound from the returned value.
static void ir_ret_len_owe(LowerCtx *c, IrValue *v) {
    Decl *fn = c->fdecl;
    IrCmp cmp = IR_CMP_EQ;
    if (!fn || fn->kind != DECL_FUNCTION || !v || !v->type || v->type->kind != IRT_SLICE) return;
    const Type *t = fn->as.function_decl.return_type;
    if (!ir_sized_slice(t)) return;
    IrLocal *live = c->locals;                                 // the bound names a parameter, whatever is bound here (hole 53)
    c->locals = c->params;
    Expr *rhs = ir_ret_len_rhs(fn);
    IrValue *rv = ir_contract_rhs_in_callee(c, rhs, ir_ret_len_ty(c, rhs));
    c->locals = live;
    if (!rv || !rv->type || rv->type->kind != IRT_INT || !ir_len_cmp(t, &cmp))
        ir_refuse_len(t, "a result, by something other than constants and parameters that cannot change (no `var`),", fn->line, fn->col);
    IrValue *len = ir_slice_len(c->f, c->cur, v);
    int gh = ir_len_may_be_negative(rv); ir_ghost_mode += gh;
    IrValue *cv = ir_len_icmp(c, cmp, len, rv);
    ir_ct_mark = IR_CT_POS(IR_CT_RES, IR_RES_LEN); ir_ct_mark_call = NULL;
    ir_assert_coded(c->f, c->cur, cv, t->size_of_param ? 2086 : 1086);
    ir_ghost_mode -= gh;
    ir_ct_mark = 0;
}
static void ir_lower_return_ensures_assert(LowerCtx *c, IrValue *v) {
    ir_ret_len_owe(c, v);
    Decl *fn = c->fdecl;
    if (!fn || fn->kind==DECL_STRUCT || !v || !v->type || v->type->kind!=IRT_INT) return;
    // The right-hand side and the comparison are the DECLARED return type's, as at the call site
    // (the call result's type): a returned literal is lowered at i32, and `return 0` from an i64
    // function typed `-1000000000000` as an i32 constant, an internal error.
    IrType *rt = c->f->ret_type && c->f->ret_type->kind==IRT_INT ? c->f->ret_type : v->type;
    // ★ THE BOUND NAMES A PARAMETER, WHATEVER IS BOUND AT THE RETURN (hole 53). Its name was looked up
    // here, among the names live at the `return`: with a case arm `Some(v): return v`, `usize <= v`
    // compared the payload with itself, while each caller assumed the result <= its argument.
    IrLocal *live = c->locals;
    c->locals = c->params;
    int rci = -1;
    for (ExprList *rc = fn->as.function_decl.return_constraints; rc; rc = rc->next) {
        Expr *con = rc->expr;
        rci++;
        if (!con || con->kind!=EXPR_BINARY) continue;
        Expr *rhs = ir_bind_const_parts(con->as.binary_expr.right, fn);
        IrValue *rv = ir_contract_rhs_in_callee(c, rhs, rt);
        IrCmp cmp;
        if (con->as.binary_expr.op == TOKEN_EQUAL_EQUAL) cmp = IR_CMP_EQ;             // no caller assumes these two
        else if (con->as.binary_expr.op == TOKEN_BANG_EQUAL) cmp = IR_CMP_NE;
        else if (!ir_tok_cmp(con->as.binary_expr.op, rt->is_signed, &cmp)) continue;
        if (rv && rv->type && rv->type->kind==IRT_INT) {
            IrValue *cv = ir_icmp(c->f, c->cur, ir_bound_cmp(cmp, v, rv), v, rv);
            ir_ct_mark = IR_CT_POS(IR_CT_RES, rci); ir_ct_mark_call = NULL;
            ir_assert_coded(c->f, c->cur, cv, 86);                                   // return refinement
            ir_ct_mark = 0;
        }
        else
            // A right-hand side this cannot resolve (a name that is not a parameter, `.len` of a
            // non-slice): refuse it at every return rather than let it stand unchecked. The call
            // site resolves nothing for it either, so no caller assumes it.
            ir_assert_coded(c->f, c->cur, ir_icmp(c->f, c->cur, IR_CMP_NE, v, v), 86);
    }
    c->locals = live;
}

// Resolve a contract RHS at a call site, substituting a callee param name for the
// matching call argument: a literal (typed `ty`), `m` → the arg for m, `a.len` →
// slice_len(arg for a).
static IrValue *ir_resolve_contract_rhs(LowerCtx *c, Decl *callee, IrInstr *call, Expr *rhs, IrType *ty) {
    if (!rhs) return NULL;
    { int64_t kv; if (ir_contract_const(rhs, &kv)) return ir_bound_const(c, kv, ty); }   // as the callee
    // ── C6, THE CALL-SITE HALF — and it is the half that keeps this sound ────────────────
    // An additive bound (`n <= cap - 1`) is rebuilt here out of the CALLER's argument values,
    // so the assert the caller must discharge is the same statement as the assume the callee
    // gets. Returning NULL for a shape this cannot resolve emits NO assert, which would leave
    // the callee believing a fact nobody proved — an unlicensed assume, the exact hazard the
    // contract machinery exists to avoid. So the two sides grow together or not at all.
    if (rhs->kind==EXPR_BINARY &&
        (rhs->as.binary_expr.op==TOKEN_PLUS || rhs->as.binary_expr.op==TOKEN_MINUS)) {
        IrValue *l = ir_resolve_contract_rhs(c, callee, call, rhs->as.binary_expr.left,  ty);
        IrValue *r = ir_resolve_contract_rhs(c, callee, call, rhs->as.binary_expr.right, ty);
        if (!l || !r || !l->type || l->type->kind!=IRT_INT) return NULL;
        IrOp op = (rhs->as.binary_expr.op==TOKEN_PLUS) ? IR_ADD : IR_SUB;
        return ir_binop(c->f, c->cur, op, l, r, ir_unrefined(c, l->type));   // as the callee's side
    }
    Id *nm=NULL; bool is_len=false;
    if (rhs->kind==EXPR_IDENTIFIER) nm=rhs->as.identifier_expr.id;
    else if (rhs->kind==EXPR_MEMBER && rhs->as.member_expr.member && rhs->as.member_expr.member->length==3
             && strncmp(rhs->as.member_expr.member->name,"len",3)==0
             && rhs->as.member_expr.target && rhs->as.member_expr.target->kind==EXPR_IDENTIFIER) {
        nm=rhs->as.member_expr.target->as.identifier_expr.id; is_len=true;
    }
    if (!nm) return NULL;
    Decl *pd; Id *field;
    int idx = ir_param_resolve(callee, nm, &pd, &field);
    if (idx < 0 || field || idx >= call->n_operands) return NULL;   // a field: refused, as in the function
    IrValue *av = call->operands[idx];
    if (!is_len) {
        // ★ A PARAMETER AT ITS OWN TYPE, as the function reads it (ck1). The argument can still be in
        // its own type (the literal `4`, an i32, for `n usize`), and `n - 2` was computed in that
        // type: an i32 subtraction compared unsigned with i, where the function compares in usize.
        // The call converts the argument anyway, and its fit is the call's to prove.
        IrType *pty = pd && pd->kind == DECL_VARIABLE ? ir_lower_type(c, pd->as.variable_decl.type) : NULL;
        if (pty && pty->kind == IRT_INT && av && av->type && av->type->kind == IRT_INT &&
            (pty->bits != av->type->bits || pty->is_signed != av->type->is_signed)) {
            IrInstr *cv = ir_instr(c->f, IR_CAST, pty, 1);
            cv->operands[0] = av;
            cv->aux.cast_kind = av->type->bits > pty->bits ? IR_CAST_TRUNC
                              : av->type->bits < pty->bits ? (av->type->is_signed ? IR_CAST_SEXT : IR_CAST_ZEXT)
                              : IR_CAST_BITCAST;
            cv->wrap = IR_WRAP_CHECK;
            ir_emit(c->cur, cv);
            av = cv->result;
        }
        return av;
    }
    // A fixed-array parameter's length is in its declared type (the argument was checked against it),
    // the same constant the callee resolves.
    Type *pt = pd->as.variable_decl.type;
    while (pt && pt->kind == TYPE_COMPTIME) pt = pt->element_type;
    if (pt && pt->kind == TYPE_ARRAY && pt->array_len >= 0)
        return ir_const_int(c->f, c->cur, pt->array_len, ir_type_int(c->a,64,false));
    return (av && av->type && av->type->kind==IRT_SLICE) ? ir_slice_len(c->f,c->cur,av) : NULL;
}
// B2 (requires): a callee's param refinements become call-site `assert`s the CALLER
// must discharge — closing the contract soundly (the callee's entry `assume` is then
// justified). Reported as VRA_PRECOND (a distinct obligation class).
static void ir_lower_call_requires(LowerCtx *c, Decl *callee, IrInstr *call) {
    if (!callee || callee->kind==DECL_STRUCT) return;
    int idx=0;
    for (DeclList *p=callee->as.function_decl.params; p; p=p->next, idx++) {
        if (!p->decl || p->decl->kind!=DECL_VARIABLE) continue;
        if (idx >= call->n_operands) break;
        IrValue *arg = call->operands[idx];
        if (!arg || !arg->type || arg->type->kind!=IRT_INT) continue;
        // ★ THE PRECONDITION IS ON THE PARAMETER'S VALUE, IN THE PARAMETER'S TYPE. The argument
        // can reach here still in its own type (the literal `3`, an i32, passed to a usize), and
        // the bound was built in that type: `f(3)` to `func f(n usize < 1099511627776)` made the
        // constant 2^40 an i32, and the IR verifier stopped the build with an internal error
        // (found writing a benchmark over Documentation's SIMD scans, which use exactly that
        // signature). The call converts the argument to the parameter's type anyway, a conversion
        // sema has checked fits; the check is made after the same conversion.
        if (p->decl->as.variable_decl.constraints) {
            IrType *pty = ir_lower_type(c, p->decl->as.variable_decl.type);
            if (pty && pty->kind == IRT_INT &&
                (pty->bits != arg->type->bits || pty->is_signed != arg->type->is_signed)) {
                IrInstr *cv = ir_instr(c->f, IR_CAST, pty, 1);
                cv->operands[0] = arg;
                cv->aux.cast_kind = arg->type->bits > pty->bits ? IR_CAST_TRUNC
                                  : arg->type->bits < pty->bits ? (arg->type->is_signed ? IR_CAST_SEXT : IR_CAST_ZEXT)
                                  : IR_CAST_BITCAST;
                cv->wrap = IR_WRAP_CHECK;
                ir_emit(c->cur, cv);
                arg = cv->result;
            }
        }
        int cj = -1;
        for (ExprList *cn=p->decl->as.variable_decl.constraints; cn; cn=cn->next) {
            Expr *con=cn->expr;
            cj++;
            if (!con || con->kind!=EXPR_BINARY) continue;
            IrCmp cmp;
            // `==` and `!=` are preconditions too. Skipping them left the callee's entry
            // `assume(d != 0)` (ir_lower_param_refinements) with nothing asserting it: `f(0)` to
            // `f(d i32 != 0)` was refused only by the front end's legacy E012 check, and the
            // callee's `a / d` was PROVEN on an assumption nobody discharged.
            if (con->as.binary_expr.op == TOKEN_EQUAL_EQUAL) cmp = IR_CMP_EQ;
            else if (con->as.binary_expr.op == TOKEN_BANG_EQUAL) cmp = IR_CMP_NE;
            else if (!ir_tok_cmp(con->as.binary_expr.op, arg->type->is_signed, &cmp)) continue;
            IrValue *rv = ir_resolve_contract_rhs(c, callee, call, con->as.binary_expr.right, arg->type);
            if (rv && rv->type && rv->type->kind==IRT_INT) {
                IrValue *cv = ir_icmp(c->f, c->cur, ir_bound_cmp(cmp, arg, rv), arg, rv);
                if (idx < 256 && cj < 256) { ir_ct_mark = IR_CT_POS(IR_CT_REF, (idx << 8) | cj); ir_ct_mark_call = call; }
                ir_assert(c->f, c->cur, cv);
                ir_ct_mark = 0; ir_ct_mark_call = NULL;
            }
            else ir_assert_unresolvable(c);                      // never an unlicensed entry assume
        }
    }
}

// map an AST binary token to an IR op given signedness; returns true if arithmetic/bitwise.
static bool ir_bin_op(TokenKind t, bool sgn, IrOp *op, IrWrapMode *wrap) {
    *wrap = IR_WRAP_CHECK;
    switch (t) {
        case TOKEN_PLUS: *op=IR_ADD; return true;
        case TOKEN_MINUS:*op=IR_SUB; return true;
        case TOKEN_ASTERISK: *op=IR_MUL; return true;
        case TOKEN_SLASH:  *op= sgn?IR_SDIV:IR_UDIV; return true;
        case TOKEN_PERCENT:*op= sgn?IR_SREM:IR_UREM; return true;
        case TOKEN_AMPERSAND:*op=IR_AND; return true;
        case TOKEN_PIPE:     *op=IR_OR;  return true;
        case TOKEN_CARET:    *op=IR_XOR; return true;
        case TOKEN_SHIFT_LEFT: *op=IR_SHL; return true;
        case TOKEN_SHIFT_LEFT_PERCENT: *op=IR_SHL; *wrap=IR_WRAP_MODULAR; return true;   // bits out are discarded
        case TOKEN_SHIFT_RIGHT:*op= sgn?IR_ASHR:IR_LSHR; return true;
        case TOKEN_PLUS_PERCENT: *op=IR_ADD; *wrap=IR_WRAP_MODULAR; return true;
        case TOKEN_MINUS_PERCENT:*op=IR_SUB; *wrap=IR_WRAP_MODULAR; return true;
        case TOKEN_ASTERISK_PERCENT: *op=IR_MUL; *wrap=IR_WRAP_MODULAR; return true;
        // DECIDE-M: division with an explicit policy for the one case that overflows,
        // TYPE_MIN / -1 — `/%` wraps it to MIN, `/|` saturates it to MAX. Unsigned, both are `/`.
        case TOKEN_SLASH_PERCENT: *op= sgn?IR_SDIV:IR_UDIV; *wrap= sgn?IR_WRAP_MODULAR:IR_WRAP_CHECK; return true;
        case TOKEN_SLASH_PIPE:    *op= sgn?IR_SDIV:IR_UDIV; *wrap= sgn?IR_WRAP_SATURATE:IR_WRAP_CHECK; return true;
        default: return false;
    }
}
static bool ir_cmp_op(TokenKind t, bool sgn, IrCmp *c) {
    switch (t) {
        case TOKEN_EQUAL_EQUAL: *c=IR_CMP_EQ; return true;
        case TOKEN_BANG_EQUAL:  *c=IR_CMP_NE; return true;
        case TOKEN_ANGLE_BRACKET_LEFT:       *c= sgn?IR_CMP_SLT:IR_CMP_ULT; return true;
        case TOKEN_ANGLE_BRACKET_LEFT_EQUAL: *c= sgn?IR_CMP_SLE:IR_CMP_ULE; return true;
        case TOKEN_ANGLE_BRACKET_RIGHT:      *c= sgn?IR_CMP_SGT:IR_CMP_UGT; return true;
        case TOKEN_ANGLE_BRACKET_RIGHT_EQUAL:*c= sgn?IR_CMP_SGE:IR_CMP_UGE; return true;
        default: return false;
    }
}

// ── A COMPARISON MEANS WHAT IT SAYS, WHATEVER ITS OPERANDS' TYPES (I.86) ─────────────────────
// `x < n` with `x i32` and `n usize` is a question about two integers, and the IR, the
// interpreter and the octagon all answer it so (a signed compare reads each operand by its own
// type). The C it was emitted as, `v0 < v1`, is not: C converts the i32 to size_t first, so -1 < 5
// is FALSE there. A proof made on one meaning ran on the other: after `if x < n { return }`, the
// analysis knew x >= n and the C let x = -1 through, and `a[x - 4]` read out of bounds (ASan). And
// the signedness was taken from the left operand only, so `n > x` was an unsigned compare.
//
// So a mixed comparison is a SIGNED (mathematical) compare in the IR, and is lowered so that C
// computes the same thing:
//   · the signed side a non-negative literal: an unsigned compare, which C converts exactly;
//   · C promotes both to a signed type that holds them (the unsigned side narrower than 32 bits,
//     or the signed side wider than it): the plain compare, now marked signed;
//   · the unsigned side 32 bits and the signed side no wider: both widened to i64;
//   · the unsigned side 64 bits: no type holds both, so the sign is tested first. A negative
//     value is below every unsigned one; otherwise it converts exactly and the compare is
//     unsigned. Two branches, so a guard narrows each operand on each edge.
static bool ir_nonneg_lit(Expr *e) {
    return e && e->kind == EXPR_LITERAL && e->as.literal_expr.value >= 0;
}
// ★ A SCALAR BESIDE A VECTOR LANDS IN THE LANE TYPE, CHECKED (I.204). It applies to every lane
// (spec 07), so it is a lane value, and turning a u32 into an i32 lane is the implicit conversion
// spec 07 refuses unless it is proven to fit. Left in its own type, `a / d` on i32 lanes with
// d = 4294967295 divided by 4294967295 in the interpreter (0) and by -1 in the C (the lanes
// negated), and `a < d` held in every lane interpreted and in one natively. The lane type is the
// vector OPERAND's (a float-lane comparison's result is an integer mask, never the scalar's type).
// A shift's amount is not a lane value and keeps its type; its caller does not land it.
static void ir_land_scalar_in_lane(LowerCtx *c, IrValue **x, IrValue **y) {
    IrValue *vec = (*x && (*x)->type && (*x)->type->kind == IRT_VECTOR) ? *x
                 : (*y && (*y)->type && (*y)->type->kind == IRT_VECTOR) ? *y : NULL;
    if (!vec || !vec->type->elem || vec->type->elem->kind != IRT_INT) return;
    IrType *lt = vec->type->elem;
    IrValue **xy[2] = { x, y };
    for (int k = 0; k < 2; k++) {
        IrValue *v = *xy[k];
        if (!v || !v->type || v->type->kind != IRT_INT ||
            (v->type->bits == lt->bits && v->type->is_signed == lt->is_signed)) continue;
        IrInstr *cv = ir_instr(c->f, IR_CAST, lt, 1); cv->operands[0] = v;
        cv->aux.cast_kind = v->type->bits > lt->bits ? IR_CAST_TRUNC : v->type->bits < lt->bits
                          ? (v->type->is_signed ? IR_CAST_SEXT : IR_CAST_ZEXT) : IR_CAST_BITCAST;
        cv->wrap = IR_WRAP_CHECK;
        ir_emit(c->cur, cv); *xy[k] = cv->result;
    }
}
// Does integer type t hold every value of integer type s?
static bool ir_int_holds(const IrType *t, const IrType *s) {
    if (t->is_signed == s->is_signed) return t->bits >= s->bits;
    return t->is_signed && t->bits > s->bits;
}
static int ir_cbits(IrType *t) { return t->bits <= 8 ? 8 : t->bits <= 16 ? 16 : t->bits <= 32 ? 32 : 64; }
// The instruction defining v, when v was just computed in the block being lowered.
static IrInstr *ir_cmp_def(LowerCtx *c, IrValue *v) {
    for (IrInstr *i = c->cur ? c->cur->instrs : NULL; i; i = i->next) if (i->result == v) return i;
    return NULL;
}
// ★ v >= 0 BY CONSTRUCTION (I.88b): an unsigned value, a non-negative constant, a zero-extension, or a
// checked sum or product of such. That is what a guard like `(i + 15) < a.len` on a u32 i lowers
// to: the sum is computed widened, so it is SIGNED in the IR, but it cannot be negative.
static bool ir_cmp_nonneg(LowerCtx *c, IrValue *v, int depth) {
    if (!v || !v->type || v->type->kind != IRT_INT) return false;
    if (!v->type->is_signed) return true;
    IrInstr *d = depth < 4 ? ir_cmp_def(c, v) : NULL;
    if (!d) return false;
    if (d->op == IR_CONST) return d->aux.imm >= 0;
    if (d->op == IR_CAST && d->n_operands >= 1)
        return d->aux.cast_kind == IR_CAST_ZEXT ||
               (d->aux.cast_kind == IR_CAST_SEXT && ir_cmp_nonneg(c, d->operands[0], depth + 1));
    if ((d->op == IR_ADD || d->op == IR_MUL) && d->n_operands >= 2 && d->wrap == IR_WRAP_CHECK)
        return ir_cmp_nonneg(c, d->operands[0], depth + 1) && ir_cmp_nonneg(c, d->operands[1], depth + 1);
    return false;
}
// 0: a compare C gets right as written; 1: mixed, widen both to i64; 2: mixed, test the sign first;
// 3: mixed, but the signed side cannot be negative: compare unsigned, as written;
// 4: mixed, but the unsigned side is a constant that fits i64: compare signed against it.
static int ir_cmp_mixed(LowerCtx *c, IrValue *x, IrValue *y, bool xlit, bool ylit) {
    IrType *a = x ? x->type : NULL, *b = y ? y->type : NULL;
    if (!a || !b || a->kind != IRT_INT || b->kind != IRT_INT || a->is_signed == b->is_signed) return 0;
    if (a->is_signed ? xlit : ylit) return 0;
    IrType *u = a->is_signed ? b : a, *s = a->is_signed ? a : b;
    IrValue *sv = a->is_signed ? x : y, *uv = a->is_signed ? y : x;
    // ★ Before the general cases: a sign test or a widening cast in a loop guard hides the counter
    // from the termination rule (the sign test's block keeps both branches inside the loop), and
    // these two shapes need neither. `(i + 15) < a.len` and `i < a.len` over a fixed array were
    // E011 after I.88 and proved before it.
    if (ir_cmp_nonneg(c, sv, 0)) return 3;
    IrInstr *ud = ir_cmp_def(c, uv);
    if (ud && ud->op == IR_CONST && ud->aux.imm >= 0) return 4;
    (void)uv;
    // 5 and 6: a WIDE side (Phase 7). Compared inside the block, never through the sign test's branch,
    // which would carry the wide value out of it (ir/wide.h): i128 holds every value of both sides
    // (5), unless the unsigned side is a u128, whose sign test then stands beside the compare (6).
    if (ir_type_is_wide(a) || ir_type_is_wide(b)) return u->bits >= 128 ? 6 : 5;
    if (ir_cbits(u) == 64) return 2;
    if (ir_cbits(u) == 32 && ir_cbits(s) <= 32) return 1;
    return 0;
}
static IrValue *ir_cmp_widen64(LowerCtx *c, IrValue *v) {
    if (v->type->bits == 64 && v->type->is_signed) return v;
    IrInstr *cv = ir_instr(c->f, IR_CAST, ir_type_int(c->a, 64, true), 1);
    cv->operands[0] = v;
    cv->aux.cast_kind = v->type->is_signed ? IR_CAST_SEXT : IR_CAST_ZEXT;
    ir_emit(c->cur, cv);
    return cv->result;
}
// Branch on `x OP y` where one operand is signed and the other a 64-bit unsigned value.
static void ir_cmp_br_mixed(LowerCtx *c, TokenKind op, IrValue *x, IrValue *y, IrBlock *tb, IrBlock *fb) {
    bool xs = x->type->is_signed;
    IrValue *s = xs ? x : y;
    // The answer when s < 0, i.e. when the signed operand is below every unsigned value.
    bool below = op == TOKEN_ANGLE_BRACKET_LEFT || op == TOKEN_ANGLE_BRACKET_LEFT_EQUAL;
    bool above = op == TOKEN_ANGLE_BRACKET_RIGHT || op == TOKEN_ANGLE_BRACKET_RIGHT_EQUAL;
    bool when_neg = op == TOKEN_BANG_EQUAL || (xs ? below : above);
    IrBlock *nonneg = ir_new_block(c->f);
    ir_set_br_cond(c->cur, ir_icmp(c->f, c->cur, IR_CMP_SLT, s, ir_const_int(c->f, c->cur, 0, s->type)),
                   when_neg ? tb : fb, nonneg);
    c->cur = nonneg;
    IrType *ut = xs ? y->type : x->type;
    IrInstr *cv = ir_instr(c->f, IR_CAST, ut, 1);       // exact: s >= 0 on this edge
    cv->operands[0] = s;
    cv->aux.cast_kind = s->type->bits < ut->bits ? IR_CAST_SEXT : IR_CAST_BITCAST;
    cv->wrap = IR_WRAP_CHECK;
    ir_emit(c->cur, cv);
    IrCmp cmp = IR_CMP_EQ; ir_cmp_op(op, false, &cmp);
    ir_set_br_cond(c->cur, ir_icmp(c->f, c->cur, cmp, xs ? cv->result : x, xs ? y : cv->result), tb, fb);
}
// Mixed signedness with a WIDE side (ir_cmp_mixed's 5 and 6), as a value computed in the block.
static IrValue *ir_cmp_wide_mixed(LowerCtx *c, TokenKind op, IrValue *x, IrValue *y, int mix) {
    IrCmp cmp = IR_CMP_EQ;
    if (mix == 5) {                       // i128 holds both: widen each, compare signed
        IrType *w = ir_type_int(c->a, 128, true);
        IrValue *xy[2] = { x, y };
        for (int k = 0; k < 2; k++) {
            if (xy[k]->type->bits == 128 && xy[k]->type->is_signed) continue;
            IrInstr *cv = ir_instr(c->f, IR_CAST, w, 1);
            cv->operands[0] = xy[k];
            cv->aux.cast_kind = xy[k]->type->is_signed ? IR_CAST_SEXT : IR_CAST_ZEXT;
            cv->wrap = IR_WRAP_CHECK;
            ir_emit(c->cur, cv);
            xy[k] = cv->result;
        }
        ir_cmp_op(op, true, &cmp);
        return ir_icmp(c->f, c->cur, cmp, xy[0], xy[1]);
    }
    // A u128 against a signed s: where s < 0 the answer is fixed (s is below every unsigned value);
    // elsewhere s converts exactly, so its cast is modular and read only there.
    bool xs = x->type->is_signed;
    IrValue *sv = xs ? x : y;
    IrType *ut = xs ? y->type : x->type, *bt = ir_type_bool(c->a);
    bool below = op == TOKEN_ANGLE_BRACKET_LEFT || op == TOKEN_ANGLE_BRACKET_LEFT_EQUAL;
    bool above = op == TOKEN_ANGLE_BRACKET_RIGHT || op == TOKEN_ANGLE_BRACKET_RIGHT_EQUAL;
    bool when_neg = op == TOKEN_BANG_EQUAL || (xs ? below : above);
    IrValue *neg = ir_icmp(c->f, c->cur, IR_CMP_SLT, sv, ir_const_int(c->f, c->cur, 0, sv->type));
    IrInstr *cv = ir_instr(c->f, IR_CAST, ut, 1);
    cv->operands[0] = sv;
    cv->aux.cast_kind = sv->type->bits < ut->bits ? IR_CAST_SEXT : IR_CAST_BITCAST;
    cv->wrap = IR_WRAP_MODULAR;
    ir_emit(c->cur, cv);
    ir_cmp_op(op, false, &cmp);
    IrValue *u = ir_icmp(c->f, c->cur, cmp, xs ? cv->result : x, xs ? y : cv->result);
    if (when_neg) return ir_binop(c->f, c->cur, IR_OR, neg, u, bt);
    IrValue *nonneg = ir_icmp(c->f, c->cur, IR_CMP_EQ, neg, ir_const_int(c->f, c->cur, 0, bt));
    return ir_binop(c->f, c->cur, IR_AND, nonneg, u, bt);
}
// The comparison as a VALUE. `sgn` is used only when the operands are not two integers.
static IrValue *ir_cmp_value(LowerCtx *c, TokenKind op, IrValue *x, IrValue *y, bool xlit, bool ylit, bool sgn) {
    IrCmp cmp = IR_CMP_EQ;
    int mix = ir_cmp_mixed(c, x, y, xlit, ylit);
    if (mix == 5 || mix == 6) return ir_cmp_wide_mixed(c, op, x, y, mix);
    if (mix == 3) {                 // x >= 0 converts exactly to the unsigned side
        ir_cmp_op(op, false, &cmp);
        return ir_icmp(c->f, c->cur, cmp, x, y);
    }
    if (mix == 4) {                 // the unsigned side is a constant k <= INT64_MAX: compare signed
        bool xs = x->type->is_signed;
        IrInstr *ud = ir_cmp_def(c, xs ? y : x);
        IrValue *k = ir_const_int(c->f, c->cur, ud->aux.imm, ir_type_int(c->a, 64, true));
        ir_cmp_op(op, true, &cmp);
        return ir_icmp(c->f, c->cur, cmp, xs ? x : k, xs ? k : y);
    }
    if (mix == 1) {
        IrValue *wx = ir_cmp_widen64(c, x), *wy = ir_cmp_widen64(c, y);
        ir_cmp_op(op, true, &cmp);
        return ir_icmp(c->f, c->cur, cmp, wx, wy);
    }
    if (mix == 2) {
        IrType *bt = ir_type_bool(c->a);
        IrValue *cell = ir_alloca(c->f, c->cur, bt);
        IrBlock *yes = ir_new_block(c->f), *no = ir_new_block(c->f), *jn = ir_new_block(c->f);
        ir_cmp_br_mixed(c, op, x, y, yes, no);
        c->cur = yes; ir_store(c->f, c->cur, cell, ir_const_int(c->f, c->cur, 1, bt)); ir_set_br(c->cur, jn);
        c->cur = no;  ir_store(c->f, c->cur, cell, ir_const_int(c->f, c->cur, 0, bt)); ir_set_br(c->cur, jn);
        c->cur = jn;
        return ir_load(c->f, c->cur, cell, bt);
    }
    IrType *a = x ? x->type : NULL, *b = y ? y->type : NULL;
    if (a && b && a->kind == IRT_INT && b->kind == IRT_INT) {
        if (a->is_signed == b->is_signed) sgn = a->is_signed;
        else sgn = !(a->is_signed ? xlit : ylit);   // unsigned only against a non-negative literal
    }
    ir_cmp_op(op, sgn, &cmp);
    return ir_icmp(c->f, c->cur, cmp, x, y);
}
// The comparison as a BRANCH: the mixed 64-bit case branches directly, so each edge keeps its fact.
static void ir_cmp_br(LowerCtx *c, TokenKind op, IrValue *x, IrValue *y, bool xlit, bool ylit, bool sgn,
                      IrBlock *tb, IrBlock *fb) {
    if (ir_cmp_mixed(c, x, y, xlit, ylit) == 2) { ir_cmp_br_mixed(c, op, x, y, tb, fb); return; }
    irc_br_cond(c, ir_cmp_value(c, op, x, y, xlit, ylit, sgn), tb, fb);
}

// ★ A LENGTH BOUND IS THE SAME NUMBER ON BOTH SIDES OF A CALL: ONE LOWERING STATES IT. The function assumes
// `s.len <= n *% 2` as an expression of its own; the call rebuilt it by hand, at 64 bits and without the operator's
// policy, so for `n u32` = 2147483649 it proved 4 <= 4294967298 and the function believed 4 <= 2 (a write past another
// array, in safe code). Here the call's arguments stand for the parameters and the function's own lowering runs.
// Can every part be read from the arguments? What cannot is refused, as before: a field, a cast, what `var` lends.
static bool ir_len_from_args(Decl *callee, IrInstr *call, Expr *e) {
    int64_t kv; IrOp op; IrWrapMode wrap;
    if (!e) return false;
    if (e->kind == EXPR_LITERAL || ir_contract_const(e, &kv)) return true;
    if (e->kind == EXPR_BINARY)
        return ir_bin_op(e->as.binary_expr.op, false, &op, &wrap) &&
               ir_len_from_args(callee, call, e->as.binary_expr.left) && ir_len_from_args(callee, call, e->as.binary_expr.right);
    Expr *r = e; bool is_len = false;
    if (e->kind == EXPR_MEMBER && e->as.member_expr.member && e->as.member_expr.member->length == 3 &&
        strncmp(e->as.member_expr.member->name, "len", 3) == 0) { r = e->as.member_expr.target; is_len = true; }
    if (!r || r->kind != EXPR_IDENTIFIER) return false;
    Decl *pd; Id *field; int idx = ir_param_resolve(callee, r->as.identifier_expr.id, &pd, &field);
    if (idx < 0 || field || idx >= call->n_operands || !pd || pd->kind != DECL_VARIABLE) return false;
    IrValue *av = call->operands[idx];
    if (!is_len) return av && av->type && av->type->kind == IRT_INT;
    Type *pt = pd->as.variable_decl.type; while (pt && pt->kind == TYPE_COMPTIME) pt = pt->element_type;
    return (pt && pt->kind == TYPE_ARRAY && pt->array_len >= 0) || (av && av->type && av->type->kind == IRT_SLICE);
}
// The same expression, written where the call is: what it owes there is the call's to prove, and is reported there.
static Expr *ir_len_placed(LowerCtx *c, Expr *e) {
    Expr *w = arena_push_aligned(c->a, Expr);
    *w = *e; w->line = ir_cur_line; w->col = ir_cur_col;
    if (e->kind == EXPR_BINARY) {
        w->as.binary_expr.left = ir_len_placed(c, e->as.binary_expr.left);
        w->as.binary_expr.right = ir_len_placed(c, e->as.binary_expr.right);
    } else if (e->kind == EXPR_MEMBER) w->as.member_expr.target = ir_len_placed(c, e->as.member_expr.target);
    return w;
}
static IrValue *ir_len_at_call(LowerCtx *c, Decl *callee, IrInstr *call, Expr *e) {
    if (!ir_len_from_args(callee, call, e)) return NULL;
    IrLocal *bound = NULL; int k = 0;
    for (DeclList *p = callee->as.function_decl.params; p; p = p->next, k++) {
        if (!p->decl || p->decl->kind != DECL_VARIABLE || k >= call->n_operands || !call->operands[k]) continue;
        IrValue *av = call->operands[k];
        if (av->type && av->type->kind == IRT_INT) {           // in the parameter's own type, as the function reads it
            Expr id; memset(&id, 0, sizeof id);
            id.kind = EXPR_IDENTIFIER; id.as.identifier_expr.id = p->decl->as.variable_decl.name;
            av = ir_resolve_contract_rhs(c, callee, call, &id, av->type);
            if (!av) return NULL;
        }
        IrLocal *l = arena_push_aligned(c->a, IrLocal); memset(l, 0, sizeof *l);
        l->name = p->decl->as.variable_decl.name; l->param = av; l->param_at = k; l->next = bound; bound = l;
    }
    IrLocal *locals = c->locals, *params = c->params; Decl *fdecl = c->fdecl;
    c->locals = c->params = bound; c->fdecl = callee;
    IrValue *v = ir_lower_refinement_rhs(c, ir_len_placed(c, ir_len_folded(c, e)), ir_type_int(c->a, 64, false));
    c->locals = locals; c->params = params; c->fdecl = fdecl;
    return v;
}

// C (dependent-length requires — the soundness dual of ir_lower_slice_len_refinement): at a
// call, for each callee param declared as a sized slice `T[expr]`, assert
// `len(arg) relop resolve(expr)` (equality ⇒ both directions, matching the entry assume).
// This licenses the callee's entry `assume(len == expr)`; without it the callee would trust
// that the caller passed a correctly-sized buffer — a front-end that let a short slice
// through would make the callee prove a false `out[i]` bound. Fail-closed if unresolvable.
static void ir_lower_call_slice_len_requires(LowerCtx *c, Decl *callee, IrInstr *call) {
    if (!callee || callee->kind==DECL_STRUCT) return;
    int idx=0;
    for (DeclList *p=callee->as.function_decl.params; p; p=p->next, idx++) {
        if (!p->decl || p->decl->kind!=DECL_VARIABLE) continue;
        if (idx >= call->n_operands) break;
        Type *pty = p->decl->as.variable_decl.type;
        if (!pty || pty->kind!=TYPE_ARRAY || pty->array_len>=0 || !pty->size_expr) continue;
        IrValue *arg = call->operands[idx];
        if (!arg || !arg->type || arg->type->kind!=IRT_SLICE) continue;
        IrValue *L  = ir_slice_len(c->f, c->cur, arg);
        IrValue *rv = ir_len_at_call(c, callee, call, pty->size_expr);
        // Fail-CLOSED means refused. This said `continue // fail-closed` and emitted nothing, while
        // the callee's entry still assumed the length: an unlicensed assume (see ir_contract_const).
        if (!rv || !rv->type || rv->type->kind!=IRT_INT) { ir_assert_unresolvable(c); continue; }
        int32_t mk = idx < 0xffff ? IR_CT_POS(IR_CT_LEN, idx) : 0;   // ck1: the function's own statement
        int gh = ir_len_may_be_negative(rv); ir_ghost_mode += gh;
        if (pty->size_relop == TOKEN_EQUAL_EQUAL) {                 // len == expr ⇒ both dirs
            IrValue *ge = ir_len_icmp(c, IR_CMP_UGE, L, rv);
            ir_ct_mark = mk ? mk | 1 : 0; ir_ct_mark_call = mk ? call : NULL;
            ir_assert_coded(c->f, c->cur, ge, pty->size_of_param ? 1087 : 87);
            IrValue *le = ir_len_icmp(c, IR_CMP_ULE, L, rv);
            ir_ct_mark = mk ? mk | 0 : 0;
            ir_assert_coded(c->f, c->cur, le, pty->size_of_param ? 1087 : 87);
        } else { IrCmp cmp;
            if (ir_tok_cmp(pty->size_relop, false, &cmp)) {
                IrValue *cv = ir_len_icmp(c, cmp, L, rv);
                ir_ct_mark = mk ? mk | 2 : 0; ir_ct_mark_call = mk ? call : NULL;
                ir_assert_coded(c->f, c->cur, cv, 87);
            }
        }
        ir_ghost_mode -= gh;
        ir_ct_mark = 0; ir_ct_mark_call = NULL;
    }
}

// ── A CONSTANT-LENGTH ARRAY PARAMETER IS A LENGTH PRECONDITION TOO ─────────────────────────
// `func last(a i32[8]) i32 { return a[7] }` proves a[7] from the TYPE: the callee's body is
// right to trust that `a` has 8 elements. Nothing at the call site made that true. The sized
// form `T[expr]` asserts `len(arg) relop expr` above, but a constant N (`array_len >= 0`, no
// size_expr) was skipped, and only an array LITERAL argument was measured (front end, E012):
//     var one i32[1] = [5]; return last(one)        compiled, and read 7 elements past the end
//     setlast(var one) with `var a i32[8]`           compiled, and WROTE past the end
//     last(b.d) on a field `d i32[1]`                compiled, same
//     last(s) on a slice `s i32[]`                   emitted C gcc rejects (2 args for 1)
// (ASan: stack-buffer-overflow; found 2026-09-29 by fuzz_bsearch's slice carrier.)
//
// The obligation is `len(arg) >= N`, not `==`: the callee touches N elements and no more, so a
// longer array is safe, and passing a prefix of a bigger array stays legal as it always was.
// A fixed-array argument's length is a constant from its source TYPE; a slice's is its runtime
// length, and the slice's DATA pointer is what a fixed-array parameter receives. An argument
// whose length cannot be read is refused (assert false): trusting it is the hole being closed.
// `idx`: the operand that holds the argument.
static void ir_lower_fixed_len_arg(LowerCtx *c, IrInstr *call, int idx, Type *pty, Expr *ax) {
    if (idx >= call->n_operands || !pty || pty->kind!=TYPE_ARRAY || pty->array_len<0 || pty->size_expr) return;
    IrValue *arg = call->operands[idx];
    if (!arg || !arg->type) return;
    
    while (ax && (ax->kind==EXPR_MUT || ax->kind==EXPR_MOVE))          // `var x` / `mov x` pass x
        ax = ax->kind==EXPR_MUT ? ax->as.mut_expr.expr : ax->as.move_expr.expr;
    IrType *u64 = ir_type_int(c->a, 64, false);
    if (arg->type->kind==IRT_SLICE) {                                 // runtime length: prove it
        IrValue *L = ir_slice_len(c->f, c->cur, arg);
        IrValue *N = ir_const_int(c->f, c->cur, pty->array_len, u64);
        ir_assert_coded(c->f, c->cur, ir_icmp(c->f, c->cur, IR_CMP_UGE, L, N), 87);
        IrType *el = ir_lower_type(c, pty->element_type);
        call->operands[idx] = ir_slice_data(c->f, c->cur, arg, el ? el : arg->type->elem);
        return;
    }
    int64_t len = -1;                                                 // a constant: decide it HERE
    if (ax && ax->type && ax->type->kind==TYPE_ARRAY && ax->type->array_len>=0) len = ax->type->array_len;
    else if (arg->type->kind==IRT_ARRAY && arg->type->array_len>=0)    len = arg->type->array_len;
    // ★ NOTHING IS EMITTED WHEN THE CONSTANT SUFFICES. `drain(mov a)` on an aggregate lowers
    // to `consume %a; call drain(%a)`, and linearity accepts the call's use of %a only when
    // the consume is the instruction RIGHT BEFORE it (D-35). A statically true assert
    // between the two turned every whole-array move into a false E001.
    if (len >= pty->array_len) return;
    // Too short, or a length that cannot be read (fail CLOSED): a refuted assert. Rejected
    // either way, so what it sits between no longer matters.
    IrValue *L = ir_const_int(c->f, c->cur, len < 0 ? 0 : len, u64);
    IrValue *N = ir_const_int(c->f, c->cur, pty->array_len, u64);
    ir_assert_coded(c->f, c->cur, ir_icmp(c->f, c->cur, IR_CMP_UGE, L, N), 87);
}
static void ir_lower_call_fixed_len_requires(LowerCtx *c, Decl *callee, IrInstr *call, ExprList *args) {
    if (!callee || callee->kind==DECL_STRUCT) return;
    int idx = 0;
    ExprList *a = args;
    for (DeclList *p=callee->as.function_decl.params; p && a; p=p->next, a=a->next, idx++)
        if (p->decl && p->decl->kind==DECL_VARIABLE)
            ir_lower_fixed_len_arg(c, call, idx, p->decl->as.variable_decl.type, a->expr);
}

// address of an lvalue (identifier slot / index / member) — for assignment + index.
// `p.f` where `p : *T` implicitly DEREFERENCES, exactly as C's `->` does. The lowering used
// the target's own type for the field lookup, so a member of a pointer-to-struct resolved to
// nothing and became an OPAQUE read of unknown storage — which then suppressed every proof in
// the whole function. A pointer-to-struct target's ADDRESS is the pointer value itself.
static IrType *ir_struct_of(IrType *t) {
    if (t && t->kind==IRT_PTR && t->elem && (t->elem->kind==IRT_STRUCT || t->elem->kind==IRT_SUM))
        return t->elem;
    return t;
}

static IrValue *ir_lower_addr(LowerCtx *c, Expr *e);
static IrInstr *ir_def_in_block(IrBlock *b, IrValue *v);
// `a == b` on a struct or an array (eq1, sema_agg_eq decided it is defined). Each operand is
// evaluated once, to an address (a place is addressed, any other value stored in a temporary),
// then compared field by field: a struct's fields recursively, an array's elements as one
// comparison of their bytes (IR_SEQ_EQ; sema allowed only elements whose bytes are their value),
// a scalar with ICMP. The answers are joined with AND (no branch: every read is in bounds).
static IrValue *ir_eq_place(LowerCtx *c, Expr *x, IrType *t) {
    bool addressable = x->kind==EXPR_IDENTIFIER || x->kind==EXPR_MEMBER || x->kind==EXPR_INDEX || x->kind==EXPR_DEREF;
    if (t->kind == IRT_ARRAY) return ir_lower_expr(c, x);      // an array value is its base
    if (addressable) return ir_lower_addr(c, x);
    IrValue *v = ir_lower_expr(c, x);
    IrValue *slot = ir_alloca(c->f, c->cur, t);
    ir_store(c->f, c->cur, slot, v);
    return slot;
}
static IrValue *ir_eq_at(LowerCtx *c, IrValue *pa, IrValue *pb, IrType *t, int depth) {
    IrType *bt = ir_type_bool(c->a);
    if (t->kind == IRT_STRUCT && depth < 32) {
        IrValue *acc = NULL;
        for (int k = 0; k < t->n_fields; k++) {
            IrType *ft = t->fields[k];
            IrValue *fa = ir_field_ptr(c->f, c->cur, pa, k, ft), *fb = ir_field_ptr(c->f, c->cur, pb, k, ft);
            IrValue *eq = ir_eq_at(c, fa, fb, ft, depth + 1);
            acc = acc ? ir_binop(c->f, c->cur, IR_AND, acc, eq, bt) : eq;
        }
        return acc ? acc : ir_const_int(c->f, c->cur, 1, bt);   // no fields: equal
    }
    if (t->kind == IRT_ARRAY) {
        IrType *u64 = ir_type_int(c->a, 64, false);
        IrValue *z = ir_const_int(c->f, c->cur, 0, u64), *n = ir_const_int(c->f, c->cur, t->array_len, u64);
        IrValue *sa = ir_make_slice(c->f, c->cur, ir_elem_ptr(c->f, c->cur, pa, z, t->elem), n, t->elem);
        IrValue *sb = ir_make_slice(c->f, c->cur, ir_elem_ptr(c->f, c->cur, pb, z, t->elem), n, t->elem);
        return ir_seq_eq(c->f, c->cur, sa, sb, bt);
    }
    IrValue *va = ir_load(c->f, c->cur, pa, t), *vb = ir_load(c->f, c->cur, pb, t);
    if (t->kind == IRT_SUM)                           // a plain enum: its tag is its value
    {
        IrValue *kb = ir_sum_tag(c->f, c->cur, vb), *ka = ir_sum_tag(c->f, c->cur, va);
        return ir_icmp(c->f, c->cur, IR_CMP_EQ, ka, kb);
    }
    return ir_icmp(c->f, c->cur, IR_CMP_EQ, va, vb);
}

// A WHOLE ARRAY COPIED: `dst` is the address of a `T[N]`, `e` the array copied. Up to IR_COPY_ELEMS elements
// it is a load and a store of each, so each is a fact of its own; a longer one is ONE store of the array's
// value, as a struct's copy is: an instruction per element made a function of 4096 of them too large for
// every analysis. The judge keeps a cell per element up to the same length (JELEM_MAXN), and past it one
// for the greatest.
enum { IR_COPY_ELEMS = 16 };
//
// ★ `var b = mov a` OF AN ARRAY LOCAL READS IT BEFORE IT IS GONE. The local is its base address, so `mov a`
// emitted its CONSUME before the reads here copied it, and each read was a use of the moved array: E001 at the
// move itself. An element that is LINEAR is read, consumed and stored, as `mov a[k]` is, at any length; a plain
// array is copied and then consumed whole, so a later `a[2]` is the use after move (it has no leaves an
// element's consume could name).
static bool ir_copy_array(LowerCtx *c, IrValue *dst, Expr *e, IrType *at) {
    Expr *mv = e->kind == EXPR_MOVE ? e->as.move_expr.expr : NULL;
    IrLocal *ml = mv && mv->kind == EXPR_IDENTIFIER ? ir_env_find(c, mv->as.identifier_expr.id) : NULL;
    bool moved = ml && ml->slot && ml->aggregate && !ml->param && !ir_ref_binding_ptr(ml);
    bool each = moved && at->elem && at->elem->linear;
    if (moved) e = mv;
    bool place = e->kind == EXPR_IDENTIFIER || e->kind == EXPR_MEMBER || e->kind == EXPR_INDEX || e->kind == EXPR_DEREF;
    if (at->array_len > IR_COPY_ELEMS && !each) {
        IrValue *a = ir_lower_expr(c, e), *v = a;
        if (v && place) v = ir_load(c->f, c->cur, v, at);        // an array's place lowers to its address: read it, once
        if (!v) return false;
        if (moved) ir_consume(c->f, c->cur, a);
        ir_store(c->f, c->cur, dst, v);
        return true;
    }
    IrValue *src = ir_lower_expr(c, e);
    if (!src) return false;
    IrType *ity = ir_type_int(c->a, 64, false);
    for (int64_t q = 0; q < at->array_len; q++) {
        IrValue *idx = ir_const_int(c->f, c->cur, q, ity);
        IrValue *sp  = ir_elem_ptr(c->f, c->cur, src, idx, at->elem);
        IrValue *dp  = ir_elem_ptr(c->f, c->cur, dst, idx, at->elem);
        IrValue *ev  = ir_load(c->f, c->cur, sp, at->elem);
        if (each) ir_consume(c->f, c->cur, sp);
        ir_store(c->f, c->cur, dp, ev);
    }
    if (moved && !each) ir_consume(c->f, c->cur, src);
    return true;
}
static IrValue *ir_lower_addr(LowerCtx *c, Expr *e) {
    if (e == c->once_place) return c->once_addr;
    if (e->kind == EXPR_IDENTIFIER) {
        IrLocal *l = ir_env_find(c, e->as.identifier_expr.id);
        IrType  *rp = ir_ref_binding_ptr(l);
        if (rp) return ir_load(c->f, c->cur, l->slot, rp);    // the REFERENT's address
        if (l && l->slot) return l->slot;
        // A binding that is a VALUE with no home slot — a match-arm payload (`case s { Pt(p):
        // ... p.x ... }`) or a by-value parameter — still needs an address when a field is
        // read off it. It had none, so `p.x` lowered to a field of an OPAQUE null and the
        // emitted C dereferenced NULL: three ADT tests SEGFAULTED. Materialise a temporary,
        // which is the ordinary C rule for a temporary's lifetime and is already what the
        // rvalue path below does. Such a binding is immutable, so nothing is lost by copying.
        if (l && l->param && l->param->type) {
            IrValue *tmp = ir_alloca(c->f, c->cur, l->param->type);
            tmp->view = l->lent;                                // a copy to read from (IrValue.view)
            ir_store(c->f, c->cur, tmp, l->param);
            return tmp;
        }
    }
    // `*p` as an LVALUE: the address IS the pointer. Without this every `*p = v` produced an
    // OPAQUE placeholder and the write was silently LOST — `unsafe { *q = *q + 100 }` computed
    // nothing at all. The dereference is exactly the identity on addresses.
    if (e->kind == EXPR_DEREF) return ir_lower_expr(c, e->as.deref_expr.expr);
    if (e->kind == EXPR_INDEX) {
        Expr    *tgt  = e->as.index_expr.target;
        IrType  *tty  = (tgt && tgt->type) ? ir_lower_type(c, tgt->type) : NULL;
        IrValue *base;
        // ★ A LANE IS ADDRESSED IN THE VECTOR, NOT IN A COPY OF IT. An array has no value in
        // this model, so lowering it yields its address; a vector IS a value, so lowering it
        // LOADED a copy and the lane pointer pointed into that copy. A read got the right lane;
        // `v[2] = 30` wrote the copy and was silently lost (the program returned the old
        // lane, at -O0 as at -O2). An addressable vector is addressed; an rvalue one is
        // materialised, the rule EXPR_MEMBER already follows for a struct.
        if (tty && tty->kind == IRT_VECTOR) {
            bool addressable = tgt->kind==EXPR_IDENTIFIER || tgt->kind==EXPR_MEMBER
                            || tgt->kind==EXPR_INDEX     || tgt->kind==EXPR_DEREF;
            if (addressable) base = ir_lower_addr(c, tgt);
            else {
                IrValue *v = ir_lower_expr(c, tgt);
                base = ir_alloca(c->f, c->cur, tty);
                ir_store(c->f, c->cur, base, v);
            }
        } else base = ir_lower_expr(c, tgt);
        IrValue *idx  = ir_lower_expr(c, e->as.index_expr.index);
        IrType  *elem = ir_lower_type(c, e->type);
        if (base->type && base->type->kind == IRT_SLICE)
            base = ir_slice_data(c->f, c->cur, base, elem);   // index through .data
        IrValue *p = ir_elem_ptr(c->f, c->cur, base, idx, elem);
        p->line = e->line; p->col = e->col;
        return p;
    }
    if (e->kind == EXPR_MEMBER) {
        Expr   *tgt  = e->as.member_expr.target;
        IrType *sty0 = ir_lower_type(c, tgt->type);
        IrType *sty  = ir_struct_of(sty0);
        bool    thru = (sty != sty0);          // through a pointer: the value IS the address
        // rv1: so is a call that returns `var T`: `getp(var c).a` is a field of the referent (it
        // was stored as a P into a temporary, C that gcc refused, and a write went nowhere).
        if (tgt && tgt->kind == EXPR_CALL && !tgt->load_ref && tgt->type && tgt->type->mode == MODE_MUTABLE) thru = true;
        IrType *fty  = NULL;
        int idx = ir_field_index(sty, e->as.member_expr.member, &fty);
        if (idx >= 0) {
            // The target may be an RVALUE — `mk(i).x` takes a field of a RETURNED struct.
            // An rvalue has no address, so MATERIALIZE it into a temporary and address that,
            // which is the ordinary C rule for a temporary's lifetime. Falling through to the
            // placeholder instead emitted an UNINITIALISED slot and read the field out of
            // garbage: the call never happened and the program silently computed nonsense.
            bool addressable = tgt->kind==EXPR_IDENTIFIER || tgt->kind==EXPR_MEMBER
                            || tgt->kind==EXPR_INDEX     || tgt->kind==EXPR_DEREF;
            IrValue *base;
            if (thru) base = ir_lower_expr(c, tgt);
            else if (addressable) base = ir_lower_addr(c, tgt);
            else {
                IrValue *v = ir_lower_expr(c, tgt);
                base = ir_alloca(c->f, c->cur, sty);
                ir_store(c->f, c->cur, base, v);
            }
            return ir_field_ptr(c->f, c->cur, base, idx, fty);
        }
    }
    // An lvalue whose ADDRESS we cannot compute. A fresh alloca was actively WRONG: writes
    // through it went to a scratch local and were silently lost, reads returned garbage. An
    // opaque POINTER is the honest model — the address is unknown, so anything written
    // through it may touch anything, and `ir_place_of` resolves it to an unattributable
    // DEREF which every conflict rule already treats as "may alias".
    { IrType *pt = ir_type_new(c->a, IRT_PTR);
      pt->elem = ir_lower_type(c, e->type); pt->ptr_mut = true; pt->is_raw = true;   // `&x`
      return ir_opaque(c->f, c->cur, pt, true, "unlowered-lvalue", NULL, 0); }
}

// The same address, as a pointer of type t.
static IrValue *ir_ptr_as(LowerCtx *c, IrValue *v, IrType *t) {
    IrInstr *i = ir_instr(c->f, IR_CAST, t, 1);
    i->operands[0] = v; i->aux.cast_kind = IR_CAST_BITCAST; i->unchecked = c->unsafe;
    ir_emit(c->cur, i);
    return i->result;
}
static IrValue *ir_lower_expr_raw(LowerCtx *c, Expr *e);
static void ir_lower_range_member(LowerCtx *c, Expr *e, IrBlock *tb, IrBlock *fb);
static void ir_range_member_br(LowerCtx *c, Expr *R, IrValue *x, IrBlock *tb, IrBlock *fb);
static void ir_list_member_br(LowerCtx *c, Expr *R, IrValue *x, IrBlock *tb, IrBlock *fb);

// ★ EVERY WAY OUT OF A FUNCTION OWES WHAT A `return` OWES (er1). `else return X` and a `try` that propagates
// set the `ret` themselves: neither owed the `ensures`, and `else return X` neither the result's refinement nor its
// representation. `func k(a u8[], n usize) usize <= a.len { z = no() else return n ... }` was accepted, and
// its caller cut `b[0..k(b, 9)]` out of two bytes. All three leave through here.
static void ir_leave(LowerCtx *c, IrValue *rv) {
    if (ir_is_set_term(c->cur)) return;
    // The `ensures` hold of the state the caller sees: after the defers.
    if (rv) ir_lower_return_ensures_assert(c, rv);   // callee proves its own ensures
    ir_ct_return(c);                                 // …and its `ensures` clauses (spec 12)
    ir_set_ret(c->cur, rv);
}
static void ir_return_expr(LowerCtx *c, Expr *val) {
    IrValue *rv = val ? ir_lower_expr(c, val) : NULL;
    // `return buf` from a function returning `u8[]`: the declared return type's
    // representation (see ir_coerce_repr) — a bare base pointer was returned as a slice.
    if (rv) rv = ir_coerce_repr(c, rv, c->f->ret_type, val);
    // The value's own lowering may have left the function (a `try` inside it).
    if (ir_is_set_term(c->cur)) return;
    // The `ret` is placed where the value was written, not at the last deferred
    // statement: the position a report about the returned value names.
    isize rv_line = ir_cur_line, rv_col = ir_cur_col;
    ir_lower_flush_defers(c);
    ir_cur_line = rv_line; ir_cur_col = rv_col;
    // A deferred `panic` or [noreturn] call ends the path here: the return never happens,
    // and setting it would overwrite the block's `unreachable` with a reachable `ret`.
    ir_leave(c, rv);
}

// D-49's seam. While a loop CONDITION is lowered, every pure subexpression's value is
// remembered; while its MEASURE is lowered, a structurally identical one is reused rather than
// recomputed, so `while i < n / 2 decreasing n / 2 - i` mentions ONE `n / 2` in the IR.
//
// Scoped to that one statement on purpose. A general CSE over the function would be a bigger
// change with a bigger blast radius, and the problem is not general: it is that a guard and its
// own measure are two spellings of the same quantities, written in one line by one programmer.

// ── SATURATING ARITHMETIC AT 64 BITS ────────────────────────────────────────────────────────
// The ≤32-bit expansion widens to i64 and clamps; at 64 bits there is no wider type, so `x +| 1`
// on a usize was E100 "unhandled-binop" — the index type, where clamping is most wanted. Here the
// OVERFLOW TEST comes first and the operation second, each operation guarded so it cannot
// overflow (the CERT INT32-C forms), and so each carries no obligation of its own (`unchecked`,
// as in `unsafe`: the guard IS the proof). The result is stored to a cell from each arm.
static IrValue *ir_sat_op(LowerCtx *c, IrOp op, IrValue *a, IrValue *b, IrType *t) {
    IrValue *r = ir_binop(c->f, c->cur, op, a, b, t);
    if (c->cur->instrs_tail) c->cur->instrs_tail->unchecked = true;
    return r;
}
// if (cond) { cell = then_v } else { continue in a fresh block }: returns the else block.
static void ir_sat_arm(LowerCtx *c, IrValue *cond, IrValue *cell, IrValue *then_v, IrBlock *join) {
    IrBlock *tb = ir_new_block(c->f), *eb = ir_new_block(c->f);
    ir_set_br_cond(c->cur, cond, tb, eb);
    c->cur = tb; ir_store(c->f, c->cur, cell, then_v); ir_set_br(c->cur, join);
    c->cur = eb;
}
static IrValue *ir_sat_cast(LowerCtx *c, IrValue *v, IrType *t) {
    if (!v || !v->type || v->type == t || (v->type->kind==IRT_INT && v->type->bits==t->bits &&
                                           v->type->is_signed==t->is_signed)) return v;
    IrInstr *cv = ir_instr(c->f, IR_CAST, t, 1); cv->operands[0] = v;
    cv->aux.cast_kind = (v->type->kind==IRT_INT && v->type->is_signed) ? IR_CAST_SEXT : IR_CAST_ZEXT;
    if (v->type->kind==IRT_INT && v->type->bits > t->bits) cv->aux.cast_kind = IR_CAST_TRUNC;
    ir_emit(c->cur, cv);
    return cv->result;
}
// An OVERFLOW arm: saturating, store the bound and join; checked (`bad` set), leave for the
// `else` arm. A shortcut arm (a factor is 0) is not an overflow and always stores its value.
static void ir_ovf_arm(LowerCtx *c, IrValue *cond, IrValue *cell, IrValue *then_v, IrBlock *join,
                       IrBlock *bad) {
    if (!bad) { ir_sat_arm(c, cond, cell, then_v, join); return; }
    IrBlock *eb = ir_new_block(c->f);
    ir_set_br_cond(c->cur, cond, bad, eb);
    c->cur = eb;
}
// ── THE GUARDED EXPANSION, AT ANY WIDTH ─────────────────────────────────────────────────────
// Written for 64 bits, where there is no wider type to compute in, and now the expansion for
// every width the widen-and-clamp form cannot serve: 33..63 (E100 "unhandled-binop" until
// 2026-09-28 — `i48 +| 1`, `u33 +? x else 0`) and u32 MULTIPLY, whose product needs 64 bits of
// magnitude and so does not fit the signed i64 it was computed in (fuzz_wrap: 4294967295 *
// 4294967294, a C signed overflow under UBSan). `op` is the saturating token; `bad`, when set,
// makes it the CHECKED operator: overflow leaves for the caller's `else` arm instead of clamping.
static IrValue *ir_lower_guarded(LowerCtx *c, TokenKind op, IrValue *a0, IrValue *b0, IrType *t,
                                 int64_t lo, int64_t hi, IrBlock *bad) {
    IrValue *a = ir_sat_cast(c, a0, t), *b = ir_sat_cast(c, b0, t);
    IrValue *cell = ir_alloca(c->f, c->cur, t);
    IrBlock *join = ir_new_block(c->f);
    IrValue *MX = ir_const_int(c->f, c->cur, hi, t), *MN = ir_const_int(c->f, c->cur, lo, t);
    IrValue *Z  = ir_const_int(c->f, c->cur, 0, t);
    bool sg = t->is_signed;
    // u64's MAX is 2^64-1, which the numeric domain (i64-based: irtype_int_range clamps an
    // unsigned 64-bit type to INT64_MAX) cannot represent. Taken from `hi` it saturated at 2^63-1;
    // written as a constant it would read as -1 and could make an arm look dead. Computed as
    // `0 -% 1` it is the right bit pattern, and to the analysis an honest unknown. Below 64 bits
    // `hi` is exact and stays a constant.
    if (!sg && t->bits >= 64) {
        IrValue *one = ir_const_int(c->f, c->cur, 1, t);
        MX = ir_binop(c->f, c->cur, IR_SUB, Z, one, t);
        if (c->cur->instrs_tail) c->cur->instrs_tail->wrap = IR_WRAP_MODULAR;
    }
    IrCmp GT = sg ? IR_CMP_SGT : IR_CMP_UGT, LT = sg ? IR_CMP_SLT : IR_CMP_ULT;
    if (!sg) {
        if (op == TOKEN_PLUS_PIPE) {            // a > MAX - b  →  MAX
            ir_ovf_arm(c, ir_icmp(c->f, c->cur, GT, a, ir_sat_op(c, IR_SUB, MX, b, t)), cell, MX, join, bad);
            ir_store(c->f, c->cur, cell, ir_sat_op(c, IR_ADD, a, b, t));
        } else if (op == TOKEN_MINUS_PIPE) {    // a < b  →  0
            ir_ovf_arm(c, ir_icmp(c->f, c->cur, LT, a, b), cell, Z, join, bad);
            ir_store(c->f, c->cur, cell, ir_sat_op(c, IR_SUB, a, b, t));
        } else {                                // b != 0 && a > MAX / b  →  MAX
            ir_sat_arm(c, ir_icmp(c->f, c->cur, IR_CMP_EQ, b, Z), cell, Z, join);
            ir_ovf_arm(c, ir_icmp(c->f, c->cur, GT, a, ir_sat_op(c, IR_UDIV, MX, b, t)), cell, MX, join, bad);
            ir_store(c->f, c->cur, cell, ir_sat_op(c, IR_MUL, a, b, t));
        }
    } else if (op == TOKEN_PLUS_PIPE || op == TOKEN_MINUS_PIPE) {
        bool add = (op == TOKEN_PLUS_PIPE);
        // add: b > 0 may overflow up (a > MAX - b), b <= 0 down (a < MIN - b)
        // sub: b < 0 may overflow up (a > MAX + b), b >= 0 down (a < MIN + b)
        IrBlock *pos = ir_new_block(c->f), *neg = ir_new_block(c->f);
        IrValue *up_side = add ? ir_icmp(c->f, c->cur, GT, b, Z) : ir_icmp(c->f, c->cur, LT, b, Z);
        ir_set_br_cond(c->cur, up_side, pos, neg);
        c->cur = pos;
        ir_ovf_arm(c, ir_icmp(c->f, c->cur, GT, a, ir_sat_op(c, add ? IR_SUB : IR_ADD, MX, b, t)), cell, MX, join, bad);
        ir_store(c->f, c->cur, cell, ir_sat_op(c, add ? IR_ADD : IR_SUB, a, b, t)); ir_set_br(c->cur, join);
        c->cur = neg;
        ir_ovf_arm(c, ir_icmp(c->f, c->cur, LT, a, ir_sat_op(c, add ? IR_SUB : IR_ADD, MN, b, t)), cell, MN, join, bad);
        ir_store(c->f, c->cur, cell, ir_sat_op(c, add ? IR_ADD : IR_SUB, a, b, t));
    } else {                                    // signed *|: CERT INT32-C, by the operands' signs
        IrBlock *apos = ir_new_block(c->f), *anp = ir_new_block(c->f);
        ir_set_br_cond(c->cur, ir_icmp(c->f, c->cur, GT, a, Z), apos, anp);
        IrBlock *mul = ir_new_block(c->f);
        c->cur = apos; {                        // a > 0
            IrBlock *bp = ir_new_block(c->f), *bn = ir_new_block(c->f);
            ir_set_br_cond(c->cur, ir_icmp(c->f, c->cur, GT, b, Z), bp, bn);
            c->cur = bp;  ir_ovf_arm(c, ir_icmp(c->f, c->cur, GT, a, ir_sat_op(c, IR_SDIV, MX, b, t)), cell, MX, join, bad); ir_set_br(c->cur, mul);
            c->cur = bn;  ir_ovf_arm(c, ir_icmp(c->f, c->cur, LT, b, ir_sat_op(c, IR_SDIV, MN, a, t)), cell, MN, join, bad); ir_set_br(c->cur, mul);
        }
        c->cur = anp; {                         // a <= 0
            IrBlock *bp = ir_new_block(c->f), *bn = ir_new_block(c->f);
            ir_set_br_cond(c->cur, ir_icmp(c->f, c->cur, GT, b, Z), bp, bn);
            c->cur = bp;  ir_ovf_arm(c, ir_icmp(c->f, c->cur, LT, a, ir_sat_op(c, IR_SDIV, MN, b, t)), cell, MN, join, bad); ir_set_br(c->cur, mul);
            c->cur = bn;  {                     // a <= 0, b <= 0: overflow iff a != 0 && b < MAX / a
                ir_sat_arm(c, ir_icmp(c->f, c->cur, IR_CMP_EQ, a, Z), cell, Z, join);
                ir_ovf_arm(c, ir_icmp(c->f, c->cur, LT, b, ir_sat_op(c, IR_SDIV, MX, a, t)), cell, MX, join, bad);
                ir_set_br(c->cur, mul);
            }
        }
        c->cur = mul;
        ir_store(c->f, c->cur, cell, ir_sat_op(c, IR_MUL, a, b, t));
    }
    ir_set_br(c->cur, join);
    c->cur = join;
    return ir_load(c->f, c->cur, cell, t);
}
// The widen-and-clamp form computes in i64, which holds every ±, and every × but u32 × u32.
static bool ir_widen_serves(IrType *t, TokenKind op) {
    return t->bits <= 32 && !(!t->is_signed && t->bits == 32 &&
                              (op == TOKEN_ASTERISK_PIPE || op == TOKEN_ASTERISK_QUESTION));
}
static TokenKind ir_checked_as_sat(TokenKind op) {
    return op == TOKEN_PLUS_QUESTION ? TOKEN_PLUS_PIPE
         : op == TOKEN_MINUS_QUESTION ? TOKEN_MINUS_PIPE : TOKEN_ASTERISK_PIPE;
}

// ★ A VOLATILE ACCESS IS A CALL. A read or a write of a volatile place (sema_place_volatile) is
// lowered as a call to a compiler-provided extern, `lain_rt_vload_<T>(p)` or
// `lain_rt_vstore_<T>(p, v)`, whose row is `effects io`. No analysis had to learn what volatile
// means, which is the point: an extern's result is a value nothing predicts, the memory it is
// handed may be written, its row puts `io` in the caller's, the interpreter stops at it (NOT
// MODELLED), and no lowering step merges, moves or drops a call. The emitter defines each as a
// static inline function doing exactly one volatile access (emit_c.h).
#define IR_VOL_MAX 64
static IrFunc *ir_vol_fn[IR_VOL_MAX];
static int ir_vol_n = 0;
static void ir_vol_tag(IrType *t, char *b, int n, int *o) {
    if (*o >= n - 24) return;
    if (!t) { *o += snprintf(b + *o, (size_t)(n - *o), "v"); return; }
    switch (t->kind) {
        case IRT_INT:   *o += snprintf(b + *o, (size_t)(n - *o), "%c%d", t->is_signed ? 'i' : 'u', t->bits); break;
        case IRT_BOOL:  *o += snprintf(b + *o, (size_t)(n - *o), "b"); break;
        case IRT_FLOAT: *o += snprintf(b + *o, (size_t)(n - *o), "f%d", t->float_bits); break;
        case IRT_PTR:   *o += snprintf(b + *o, (size_t)(n - *o), "p%s", t->ptr_mut ? "m" : ""); ir_vol_tag(t->elem, b, n, o); break;
        case IRT_STRUCT: case IRT_SUM:
            if (t->sname) { *o += snprintf(b + *o, (size_t)(n - *o), "s%d%.*s", (int)t->sname->length,
                                           (int)t->sname->length, t->sname->name); break; }
            /* fall through */
        default:        *o += snprintf(b + *o, (size_t)(n - *o), "k%d", (int)t->kind); break;
    }
}
static bool ir_vol_scalar(IrType *t) {
    if (t && t->kind == IRT_SUM) { IrLayout L = ir_layout_of(t); return L.packed && L.all_empty; }   // a plain enum
    return t && (t->kind == IRT_INT || t->kind == IRT_BOOL || t->kind == IRT_FLOAT || t->kind == IRT_PTR);
}
static IrValue *ir_volatile_access(LowerCtx *c, Expr *at, IrValue *addr, IrType *ty, IrValue *val) {
    char nm[200]; int o = snprintf(nm, sizeof nm, "lain_rt_%s_", val ? "vstore" : "vload");
    ir_vol_tag(ty, nm, (int)sizeof nm, &o);
    IrFunc *g = NULL;
    for (int i = 0; i < ir_vol_n; i++)
        if (ir_vol_fn[i]->name->length == o && memcmp(ir_vol_fn[i]->name->name, nm, (size_t)o) == 0) { g = ir_vol_fn[i]; break; }
    if (!g) {
        if (ir_vol_n >= IR_VOL_MAX) sema_volatile_refuse(at, "more than 64 types of volatile access in one program, at");
        g = ir_func_new(c->a, ir_intern(c->a, nm, o), val ? ir_type_new(c->a, IRT_UNIT) : ty, IR_FUNC_PURE);
        IrType *pt = ir_type_new(c->a, IRT_PTR); pt->elem = ty; pt->is_raw = true; pt->ptr_mut = val != NULL;
        ir_add_param(g, pt, NULL);
        if (val) ir_add_param(g, ty, NULL);
        g->is_extern = true; g->declared_row = IR_EFFECT_IO; g->has_declared_row = true;
        g->volatile_access = val ? 2 : 1;
        ir_vol_fn[ir_vol_n++] = g;
    }
    IrInstr *ins = ir_instr(c->f, IR_CALL, val ? NULL : ty, val ? 2 : 1);
    ins->aux.callee = g->name;
    ins->operands[0] = addr;
    if (val) ins->operands[1] = val;
    ir_emit(c->cur, ins);
    return ins->result;
}
// Does `e` read a volatile place anywhere inside? Such an expression is never a CSE candidate: two
// reads of one register are two values.
static bool ir_expr_reads_volatile(Expr *e) {
    if (!e) return false;
    if (sema_place_volatile(e)) return true;
    switch (e->kind) {
        case EXPR_BINARY: return ir_expr_reads_volatile(e->as.binary_expr.left) || ir_expr_reads_volatile(e->as.binary_expr.right);
        case EXPR_UNARY:  return ir_expr_reads_volatile(e->as.unary_expr.right);
        case EXPR_MEMBER: return ir_expr_reads_volatile(e->as.member_expr.target);
        case EXPR_INDEX:  return ir_expr_reads_volatile(e->as.index_expr.target) || ir_expr_reads_volatile(e->as.index_expr.index);
        case EXPR_CAST:   return ir_expr_reads_volatile(e->as.cast_expr.expr);
        case EXPR_DEREF:  return ir_expr_reads_volatile(e->as.deref_expr.expr);
        default: return false;
    }
}
// The backstop: a plain IR_LOAD or IR_STORE whose address steps lead back to a `*volatile`
// pointer is a lowering site that missed sema_place_volatile, and the access would not be kept.
// An internal error (exit 70), never a silent plain access. A cast stops the walk: `unsafe` may
// cast the qualifier away.
static void ir_volatile_backstop(IrFunc *f) {
    if (!f || f->is_extern) return;
    int nvar = f->next_value_id > 0 ? f->next_value_id : 1;
    IrInstr **def = calloc((size_t)nvar, sizeof(IrInstr *));
    if (!def) return;
    for (IrBlock *b = f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next)
            if (i->result && i->result->id >= 0 && i->result->id < nvar) def[i->result->id] = i;
    for (IrBlock *b = f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next) {
            if ((i->op != IR_LOAD && i->op != IR_STORE) || i->n_operands < 1) continue;
            IrValue *v = i->operands[0];
            for (int g = 0; v && g < 10000; g++) {
                if (v->type && v->type->kind == IRT_PTR && v->type->is_volatile) {
                    fprintf(stderr, "internal error: a plain %s through a `*volatile` pointer at Ln %li, "
                            "Col %li: a lowering site missed the volatile access\n",
                            i->op == IR_LOAD ? "load" : "store", (long)i->line, (long)i->col);
                    exit(70);
                }
                IrInstr *d = (v->id >= 0 && v->id < nvar) ? def[v->id] : NULL;
                if (!d || !(d->op == IR_FIELD_PTR || d->op == IR_ELEM_PTR || d->op == IR_SLICE_DATA ||
                            d->op == IR_MAKE_SLICE || d->op == IR_SUBSLICE)) break;
                v = d->n_operands >= 1 ? d->operands[0] : NULL;
            }
        }
    free(def);
}

// The operations an `unsafe` block waives (ir_waive, uw1). `def` maps the function's values to the
// instructions that define them.
static bool ir_is_raw_ptr(const IrValue *v) { return v && v->type && v->type->kind == IRT_PTR && v->type->is_raw; }
// Does address v lead back to a raw pointer through field and element steps (`p.v`, `p.xs[i]`)?
static bool ir_addr_through_raw(IrInstr **def, int nvar, IrValue *v) {
    for (int g = 0; v && g < 10000; g++) {
        if (ir_is_raw_ptr(v)) return true;
        IrInstr *d = (v->id >= 0 && v->id < nvar) ? def[v->id] : NULL;
        if (!d || d->n_operands < 1 || !(d->op == IR_FIELD_PTR || d->op == IR_ELEM_PTR || d->op == IR_SLICE_DATA ||
                                         d->op == IR_MAKE_SLICE || d->op == IR_SUBSLICE)) return false;
        v = d->operands[0];
    }
    return false;
}
static bool ir_waivable(IrInstr **def, int nvar, const IrInstr *i) {
    switch (i->op) {
        // an index or a slice whose base IS a raw pointer: there is no length to check it against.
        // An array reached through one (`p.xs[i]`) has its length, and its index is owed.
        case IR_ELEM_PTR: case IR_MAKE_SLICE:
            return i->n_operands >= 1 && ir_is_raw_ptr(i->operands[0]);
        case IR_LOAD: case IR_STORE:             // a read or a write through one
            return i->n_operands >= 1 && ir_addr_through_raw(def, nvar, i->operands[0]);
        case IR_CAST: {                          // the programmer's cast to or from a pointer (E012)
            const IrType *st = i->n_operands == 1 && i->operands[0] ? i->operands[0]->type : NULL;
            const IrType *rt = i->result ? i->result->type : NULL;
            if (st && rt && st->kind == IRT_SLICE && rt->kind == IRT_SLICE) return i->source_as && st->linear != rt->linear;
            return i->source_as && ((st && st->kind == IRT_PTR) || (rt && rt->kind == IRT_PTR));
        }
        case IR_SUM_PAYLOAD:                     // a direct `s.Variant.field` (E125), flagged where lowered
            return i->unchecked;
        case IR_CALL:                            // a volatile access: a read or a write through one
            for (int k = 0; k < ir_vol_n; k++) if (i->aux.callee == ir_vol_fn[k]->name) return true;
            return false;
        default:
            return false;
    }
}

// ★ AN EXPRESSION OF THE SOURCE IS EVALUATED ONCE (ev1). A site that lowers the same operand again repeats its
// calls: `mk().len` called mk twice, and `x = a[next(var i)].len` read one element and assumed the relation
// of another, a false fact and a crash. So a second lowering of one call is an internal error (exit 70),
// never a program that calls twice. Not counted: ghost code, which restates contracts and never runs; a
// deferred statement, one copy for each exit; and a module constant's initialiser, evaluated where it is used.
static const void **ir_once_seen; static size_t ir_once_cap, ir_once_n; static IrFunc *ir_once_fn;
static void ir_once(LowerCtx *c, Expr *e) {
    if (ir_ghost_mode > 0 || c->in_defer || c->const_depth > 0) return;
    if (ir_once_fn != c->f) { ir_once_fn = c->f; ir_once_n = 0; if (ir_once_seen) memset(ir_once_seen, 0, ir_once_cap * sizeof *ir_once_seen); }
    if (2 * (ir_once_n + 1) > ir_once_cap) {
        size_t oc = ir_once_cap, nc = oc ? 2 * oc : 256; const void **o = ir_once_seen, **t = calloc(nc, sizeof *t);
        if (!t) { fprintf(stderr, "internal error: out of memory counting calls\n"); exit(70); }
        for (size_t k = 0; k < oc; k++) if (o[k]) { size_t h = ((uintptr_t)o[k] >> 4) & (nc - 1); while (t[h]) h = (h + 1) & (nc - 1); t[h] = o[k]; }
        free(o); ir_once_seen = t; ir_once_cap = nc;
    }
    size_t h = ((uintptr_t)e >> 4) & (ir_once_cap - 1);
    for (; ir_once_seen[h]; h = (h + 1) & (ir_once_cap - 1))
        if (ir_once_seen[h] == e) {
            fprintf(stderr, "internal error: the call at Ln %li, Col %li is evaluated twice\n", (long)e->line, (long)e->col);
            exit(70);
        }
    ir_once_seen[h] = e; ir_once_n++;
}
// May evaluating e do more than give a value (a call, a way out)? No for the shapes listed, yes for the rest.
static bool ir_may_act(Expr *e) {
    if (!e) return false;
    switch (e->kind) {
        case EXPR_LITERAL: case EXPR_FLOAT_LITERAL: case EXPR_CHAR: case EXPR_STRING: case EXPR_IDENTIFIER: return false;
        case EXPR_UNARY:  return ir_may_act(e->as.unary_expr.right);
        case EXPR_BINARY: return ir_may_act(e->as.binary_expr.left) || ir_may_act(e->as.binary_expr.right);
        case EXPR_CAST:   return ir_may_act(e->as.cast_expr.expr);
        case EXPR_MEMBER: return ir_may_act(e->as.member_expr.target);
        case EXPR_INDEX:  return ir_may_act(e->as.index_expr.target) || ir_may_act(e->as.index_expr.index);
        case EXPR_DEREF:  return ir_may_act(e->as.deref_expr.expr);
        default: return true;
    }
}
static IrValue *ir_lower_expr(LowerCtx *c, Expr *e) {
    if (e && e == c->once_rhs) return c->once_val;
    if (e && e->kind == EXPR_CALL && e->as.call_expr.callee &&
        !(e->as.call_expr.callee->decl && e->as.call_expr.callee->decl->kind == DECL_STRUCT)) ir_once(c, e);
    if (c && c->cse_n > 0 && e && !c->cse_recording && !ir_expr_reads_volatile(e)) {
        for (int i = 0; i < c->cse_n; i++)
            if (ir_expr_same(c->cse_expr[i], e)) return c->cse_val[i];
    }
    // A node's own instructions are emitted AFTER its operands are lowered, and each operand
    // moved the current position to itself: `i = i + 1` reported its add at the `1`. Restore
    // the caller's position on the way out, so the add is at its operator.
    isize sv_line = ir_cur_line, sv_col = ir_cur_col;
    IrValue *v = ir_lower_expr_raw(c, e);
    // rv1: a `var T` call result where a T value is taken (sema marked it): read through it.
    if (e && e->kind == EXPR_CALL && e->load_ref && v && v->type && v->type->kind == IRT_PTR && v->type->elem)
        v = ir_load(c->f, c->cur, v, v->type->elem);
    ir_cur_line = sv_line; ir_cur_col = sv_col;
    // Never a WIDE value (Phase 7): the guard's `n - 1` in `while i < n - 1 decreasing n - 1 - i` is
    // exact, a comparison operand, and the measure's is a usize, owed; one spelling, two values.
    if (c && c->cse_recording && e && v && c->cse_n < 32 && !ir_type_is_wide(v->type) && !ir_expr_reads_volatile(e)) {
        switch (e->kind) {                      // only the shapes ir_expr_same can match
            case EXPR_BINARY: case EXPR_MEMBER: case EXPR_IDENTIFIER:
                c->cse_expr[c->cse_n] = e; c->cse_val[c->cse_n] = v; c->cse_n++;
                break;
            default: break;
        }
    }
    return v;
}

// An integer type without its refinement.
static IrType *ir_unrefined(LowerCtx *c, IrType *t) {
    if (!t || t->kind != IRT_INT || !(t->has_refine || t->has_ne)) return t;
    IrType *b = ir_type_new(c->a, IRT_INT); *b = *t; b->has_refine = b->has_ne = false;
    return b;
}
// ★ THE TESTS OF A CHECKED CAST (`as?`), ALL OF THEM (ff1): go to `bad` unless the integer sv is a value of
// t, refinement included: its lower end, its upper end and the value it excludes, each compared in sv's own
// type, where every value is exact, and each only where sv's type has a value that fails it. The cast after
// them is owed like any other, so a test left out here is a refusal and never a wrong value.
static void ir_fit_tests(LowerCtx *c, IrValue *sv, const IrType *t, IrBlock *bad) {
    const IrType *S = sv->type;
    int sb = S->bits, db = t->bits;
    __int128 smin = S->is_signed ? -((__int128)1 << (sb-1)) : 0;
    __int128 smax = S->is_signed ? ((__int128)1 << (sb-1)) - 1 : ((__int128)1 << sb) - 1;
    __int128 lo = t->is_signed ? -((__int128)1 << (db-1)) : 0;
    __int128 hi = t->is_signed ? ((__int128)1 << (db-1)) - 1 : ((__int128)1 << db) - 1;
    __int128 rlo = lo, rhi = hi; ir_int_ends(t, &rlo, &rhi);
    lo = rlo;
    hi = rhi;
    struct { bool need; IrCmp cmp; __int128 k; } test[3] = {
        { lo > smin, S->is_signed ? IR_CMP_SLT : IR_CMP_ULT, lo },
        { hi < smax, S->is_signed ? IR_CMP_SGT : IR_CMP_UGT, hi },
        { t->has_ne && t->refine_ne >= smin && t->refine_ne <= smax && t->refine_ne >= lo && t->refine_ne <= hi, IR_CMP_EQ, t->refine_ne } };
    for (int k = 0; k < 3; k++) {
        if (!test[k].need) continue;
        IrBlock *nb = ir_new_block(c->f);
        // no value of sv's type reaches t (an i8 into `>= 1000`): a test every value fails, in that type
        if (test[k].k > smax) { test[k].cmp = S->is_signed ? IR_CMP_SLE : IR_CMP_ULE; test[k].k = smax; }
        else if (test[k].k < smin) { test[k].cmp = S->is_signed ? IR_CMP_SGE : IR_CMP_UGE; test[k].k = smin; }
        ir_set_br_cond(c->cur, ir_icmp(c->f, c->cur, test[k].cmp, sv,
                       ir_const_int(c->f, c->cur, (int64_t)test[k].k, sv->type)), bad, nb);
        c->cur = nb;
    }
}

// ★ AN ARM THAT NAMES ITS VARIANT AND BINDS NONE OF ITS PAYLOAD STILL RECEIVES IT. `Some: noop()`
// on an owned `OptP` projected nothing, so linearity had no payload to charge: the `case` consumed
// the scrutinee, and the resource in it was released by no one (accepted, a leak, on a `mov`
// parameter as on a local). The arm's one variant is known, so each linear payload field is
// projected here, bound to no name, and charged as a named one is (E003). So is each linear field
// past the names a pattern gives: `Both(a): libc_free(mov a)` on a two-field variant released a
// and dropped b, which no name could ever release (as lm1 charges a destructure's unnamed field).
// An arm of several variants (`A | B:`) and `else` over several cannot know which payload it holds.
static void ir_project_unbound_payload(LowerCtx *c, IrType *sumty, IrValue *v, int k, int from) {
    IrType *pl = (sumty && k >= 0 && k < sumty->n_fields) ? sumty->fields[k] : NULL;
    if (!pl || !v || pl->kind != IRT_STRUCT) return;
    for (int j = from < 0 ? 0 : from; j < pl->n_fields; j++)
        if (pl->fields[j] && pl->fields[j]->linear) (void)ir_sum_payload(c->f, c->cur, v, k, j, pl->fields[j]);
}

static IrValue *ir_lower_expr_raw(LowerCtx *c, Expr *e) {
    if (e && e->line) { ir_cur_line = e->line; ir_cur_col = e->col; }
    if (!e) return ir_const_int(c->f, c->cur, 0, ir_type_int(c->a,32,true));
    IrType *ty = ir_lower_type(c, e->type);
    // A read of a volatile place: one call, the place's address its argument (ir_volatile_access).
    // An array stays an address (its elements are read one at a time); any other aggregate would
    // be read as plain memory, so it is refused.
    if ((e->kind == EXPR_DEREF || e->kind == EXPR_MEMBER || e->kind == EXPR_INDEX) && sema_place_volatile(e)) {
        if (ir_vol_scalar(ty)) return ir_volatile_access(c, e, ir_lower_addr(c, e), ty, NULL);
        if (!ty || ty->kind != IRT_ARRAY) sema_volatile_refuse(e, "a whole value read from");
    }
    switch (e->kind) {
        // ── ERROR HANDLING: `try e` and `e else arm` ──────────────────────────────────────
        // Both ask the same question of a `T | m1 | m2` value — is it the payload or a marker?
        // — and differ only in what they do on the marker side. Neither had a lowering at all,
        // so both became OPAQUE placeholders: the value was never computed and the `errors/`
        // family printed garbage. With TYPE_UNION now a sum, the question is a tag test and
        // the answer is a payload projection.
        //
        // Variant 0 is the payload by construction (see ir_lower_type_impl), so "is a marker"
        // is exactly `tag != 0`.
        case EXPR_TRY: case EXPR_ELSE: {
            bool is_try = (e->kind == EXPR_TRY);
            Expr *opx = is_try ? e->as.try_expr.operand : e->as.else_expr.operand;
            // ★ A CHECKED OPERATOR is the other thing `else` handles, and it was not lowered
            // at all: `a +? b else panic(...)` produced two OPAQUEs and the variable held
            // garbage. It has no union to test — the failure is an OVERFLOW — so build the
            // test rather than look for a tag: compute in a WIDER type, ask whether the result
            // fits back in the operand type, and branch. Stating it that way means the numeric
            // domain sees a real comparison and can often prove the `else` arm DEAD, which is
            // the whole point of a checked operator in a language that proves overflow away.
            if (!is_try && opx && expr_is_checked_op(opx)) {
                IrType *rt2 = ir_lower_type(c, opx->type);
                int64_t tlo, thi;
                // ★ BEYOND THE WIDENED FORM. `+? -? *?` computed in i64, so they stopped at 32 bits
                // (E100 above) and u32 `*?` overflowed i64 itself; `as?` widened its SOURCE to i64,
                // so a u64 above i64::MAX became negative and "fit" — `x as? i32 else 0` on 2^64−1
                // gave −1. Where the widened form does not serve, the operator is the guarded
                // expansion with its overflow arms routed to `else`, and `as?` compares the source
                // against the target's bounds IN THE SOURCE'S OWN TYPE, where every value is exact.
                bool wide_ok = rt2 && rt2->kind==IRT_INT && irtype_int_range(rt2, &tlo, &thi) &&
                               (opx->kind == EXPR_CAST ? false
                                : ir_widen_serves(rt2, opx->as.binary_expr.op));
                if (!wide_ok && rt2 && rt2->kind==IRT_INT && rt2->bits <= 64 &&
                    irtype_int_range(rt2, &tlo, &thi)) {
                    IrValue *cell2 = ir_alloca(c->f, c->cur, rt2);
                    IrBlock *bad2 = ir_new_block(c->f), *jn2 = ir_new_block(c->f);
                    if (opx->kind == EXPR_CAST) {
                        IrValue *sv = ir_lower_expr(c, opx->as.cast_expr.expr);
                        IrType *S = sv ? sv->type : NULL;
                        // `x as? T` FROM A FLOAT (I.157): the `else` arm unless x is a number whose
                        // integral part fits T, tested as x > T_MIN - 1 and x < T_MAX + 1, both false
                        // for a NaN. T_MAX + 1 is a power of two, exact in any float; T_MIN - 1 is
                        // exact below the mantissa's width, and above it the test is x >= T_MIN.
                        // T is the BASE type, and these two tests are the whole proof of that conversion. The
                        // integer it gives then meets the refinement as any other source does: its ends were
                        // tested nowhere, and `x as? Idx` at 1000000.0 indexed past an array.
                        if (S && S->kind == IRT_FLOAT) {
                            IrType *bt2 = ir_unrefined(c, rt2);
                            int db = rt2->bits, mant = S->float_bits == 32 ? 24 : 53;
                            __int128 dmin = rt2->is_signed ? -((__int128)1 << (db-1)) : 0;
                            __int128 dmax = rt2->is_signed ? ((__int128)1 << (db-1)) - 1 : ((__int128)1 << db) - 1;
                            bool lo_exact = dmin - 1 >= -((__int128)1 << mant);
                            IrBlock *nb = ir_new_block(c->f), *nb2 = ir_new_block(c->f);
                            ir_set_br_cond(c->cur, ir_icmp(c->f, c->cur, lo_exact ? IR_CMP_SGT : IR_CMP_SGE, sv,
                                           ir_const_float(c->f, c->cur, (double)(lo_exact ? dmin - 1 : dmin), S)), nb, bad2);
                            c->cur = nb;
                            ir_set_br_cond(c->cur, ir_icmp(c->f, c->cur, IR_CMP_SLT, sv,
                                           ir_const_float(c->f, c->cur, (double)(dmax + 1), S)), nb2, bad2);
                            c->cur = nb2;
                            IrInstr *nr = ir_instr(c->f, IR_CAST, bt2, 1); nr->operands[0] = sv;
                            nr->aux.cast_kind = IR_CAST_FTOI;
                            nr->unchecked = true;         // the two tests above ARE the proof, of the base type
                            ir_emit(c->cur, nr);
                            if (bt2 == rt2) { ir_store(c->f, c->cur, cell2, nr->result); goto checked_cast_done; }
                            sv = nr->result; S = bt2;
                        }
                        if (!S || S->kind != IRT_INT)
                            return ir_opaque_expr(c, ty, false, "checked-cast-non-int", NULL, NULL);
                        int sb = S->bits, db = rt2->bits;
                        ir_fit_tests(c, sv, rt2, bad2);
                        IrInstr *nr = ir_instr(c->f, IR_CAST, rt2, 1); nr->operands[0] = sv;
                        nr->aux.cast_kind = sb > db ? IR_CAST_TRUNC : sb < db
                                          ? (S->is_signed ? IR_CAST_SEXT : IR_CAST_ZEXT) : IR_CAST_BITCAST;
                        // a checked cast: the tests above prove it, and VRA and the judge
                        // discharge it from them (unchecked, it was read as a wrap, I.69)
                        ir_emit(c->cur, nr);
                        ir_store(c->f, c->cur, cell2, nr->result);
                    } else {
                        IrValue *la = ir_lower_expr(c, opx->as.binary_expr.left);
                        IrValue *ra = ir_lower_expr(c, opx->as.binary_expr.right);
                        IrValue *okv = ir_lower_guarded(c, ir_checked_as_sat(opx->as.binary_expr.op),
                                                        la, ra, rt2, tlo, thi, bad2);
                        ir_store(c->f, c->cur, cell2, okv);
                    }
                checked_cast_done:
                    ir_set_br(c->cur, jn2);
                    c->cur = bad2;
                    if (e->as.else_expr.arm_is_return) {
                        ir_return_expr(c, e->as.else_expr.arm);
                    } else {
                        IrValue *av = e->as.else_expr.arm ? ir_lower_expr(c, e->as.else_expr.arm) : NULL;
                        if (e->as.else_expr.is_panic) ir_set_unreachable(c->cur);
                        else { if (av) ir_store(c->f, c->cur, cell2, av); ir_set_br(c->cur, jn2); }
                    }
                    c->cur = jn2;
                    return ir_load(c->f, c->cur, cell2, rt2);
                }
                if (wide_ok) {
                    IrType *w = ir_type_int(c->a, 64, true);            // ℤ-widened operands
                    IrValue *wide = NULL;
                    {
                    IrValue *la = ir_lower_expr(c, opx->as.binary_expr.left);
                    IrValue *ra = ir_lower_expr(c, opx->as.binary_expr.right);
                    // Widen by the OPERAND's signedness: sign-extending a u32 near its top
                    // would make it negative and the fits-test would answer about a different
                    // number than the program computes.
                    IrCastKind ck = rt2->is_signed ? IR_CAST_SEXT : IR_CAST_ZEXT;
                    IrInstr *cl = ir_instr(c->f, IR_CAST, w, 1); cl->operands[0]=la;
                        cl->aux.cast_kind=ck; ir_emit(c->cur, cl);
                    IrInstr *cr = ir_instr(c->f, IR_CAST, w, 1); cr->operands[0]=ra;
                        cr->aux.cast_kind=ck; ir_emit(c->cur, cr);
                    IrOp op = opx->as.binary_expr.op==TOKEN_PLUS_QUESTION  ? IR_ADD
                            : opx->as.binary_expr.op==TOKEN_MINUS_QUESTION ? IR_SUB : IR_MUL;
                    wide = ir_binop(c->f, c->cur, op, cl->result, cr->result, w);
                    }
                    IrValue *ge = ir_icmp(c->f, c->cur, IR_CMP_SGE, wide, ir_const_int(c->f,c->cur,tlo,w));
                    IrValue *le = ir_icmp(c->f, c->cur, IR_CMP_SLE, wide, ir_const_int(c->f,c->cur,thi,w));
                    IrValue *cell2 = ir_alloca(c->f, c->cur, rt2);
                    IrBlock *hi2 = ir_new_block(c->f), *okb2 = ir_new_block(c->f),
                            *bad2 = ir_new_block(c->f), *jn2 = ir_new_block(c->f);
                    ir_set_br_cond(c->cur, ge, hi2, bad2);
                    c->cur = hi2; ir_set_br_cond(c->cur, le, okb2, bad2);
                    c->cur = okb2;
                    { IrInstr *nr = ir_instr(c->f, IR_CAST, rt2, 1); nr->operands[0]=wide;
                      nr->aux.cast_kind=IR_CAST_TRUNC; ir_emit(c->cur, nr);
                      ir_store(c->f, c->cur, cell2, nr->result); }
                    ir_set_br(c->cur, jn2);
                    c->cur = bad2;
                    if (e->as.else_expr.arm_is_return) {
                        ir_return_expr(c, e->as.else_expr.arm);
                    } else {
                        IrValue *av = e->as.else_expr.arm ? ir_lower_expr(c, e->as.else_expr.arm) : NULL;
                        if (e->as.else_expr.is_panic) ir_set_unreachable(c->cur);
                        else { if (av) ir_store(c->f, c->cur, cell2, av); ir_set_br(c->cur, jn2); }
                    }
                    c->cur = jn2;
                    return ir_load(c->f, c->cur, cell2, rt2);
                }
            }
            IrValue *uv = ir_lower_expr(c, opx);
            if (!uv || !uv->type || uv->type->kind != IRT_SUM)
                return ir_opaque_expr(c, ty, false, "try-else-non-union", NULL, NULL);
            // Variant 0 is the payload variant, and sema wraps the value in a one-field
            // struct (`__payload { __v: T }`), so the type of the projection is that field's,
            // not the variant's.
            IrType *vt0 = uv->type->n_fields > 0 ? uv->type->fields[0] : NULL;
            IrType *pty = (vt0 && vt0->kind==IRT_STRUCT && vt0->n_fields > 0) ? vt0->fields[0] : vt0;
            if (!pty) return ir_opaque_expr(c, ty, false, "try-else-no-payload", NULL, NULL);

            IrValue *tag  = ir_sum_tag(c->f, c->cur, uv);
            IrValue *zero = ir_const_int(c->f, c->cur, 0, tag->type);
            IrValue *isok = ir_icmp(c->f, c->cur, IR_CMP_EQ, tag, zero);

            IrValue *cell = ir_alloca(c->f, c->cur, pty);
            IrBlock *okb = ir_new_block(c->f), *bad = ir_new_block(c->f), *jn = ir_new_block(c->f);
            ir_set_br_cond(c->cur, isok, okb, bad);

            c->cur = okb;                                  // the value: project variant 0
            ir_store(c->f, c->cur, cell, ir_sum_payload(c->f, c->cur, uv, 0, 0, pty));
            ir_set_br(c->cur, jn);

            c->cur = bad;
            if (is_try) {
                // Propagating a marker LEAVES THE FUNCTION, so it must run the pending defers
                // exactly as an ordinary `return` does — `defer { cleanup() }` before a failing
                // `try` was simply skipped.
                ir_lower_flush_defers(c);
                IrType *rt = c->f->ret_type;
                if (ir_is_set_term(c->cur)) {
                    // a deferred panic or [noreturn] call ended the path: nothing is returned
                } else if (rt && rt->kind==IRT_SUM && !(uv->type && uv->type->sname && rt->sname &&
                           uv->type->sname->length == rt->sname->length &&
                           memcmp(uv->type->sname->name, rt->sname->name, (size_t)rt->sname->length) == 0)) {
                    // (Same union by NAME, not by pointer: a type may be a per-use copy, I.93.)
                    // WIDENING. `try` inside a function returning a wider union must RE-ENCODE
                    // the marker: `*u8 | NotFound` propagating into `*u8 | NotFound | ParseErr`
                    // is the same marker at a different variant index. Returning the narrow sum
                    // unchanged is a type error in the emitted C and a lie in the IR. The tag
                    // is dynamic, so the mapping is a chain of tag tests — one per marker the
                    // narrow union has, matched to the wide union BY NAME.
                    IrValue *tg = ir_sum_tag(c->f, c->cur, uv);
                    for (int k = 1; k < uv->type->n_fields; k++) {
                        IrName *mn = uv->type->field_names[k];
                        int w = -1;
                        for (int j = 1; j < rt->n_fields && mn; j++) {
                            IrName *wn = rt->field_names[j];
                            if (wn && wn->length==mn->length
                                && strncmp(wn->name, mn->name, (size_t)mn->length)==0) { w = j; break; }
                        }
                        if (w < 0) continue;
                        IrBlock *hit = ir_new_block(c->f), *nxt = ir_new_block(c->f);
                        IrValue *kc = ir_const_int(c->f, c->cur, k, tg->type);
                        ir_set_br_cond(c->cur, ir_icmp(c->f,c->cur,IR_CMP_EQ,tg,kc), hit, nxt);
                        c->cur = hit;
                        // ★ THE MARKER'S PAYLOAD GOES WITH IT (I.120). The wide marker was built
                        // with no payload, so `try` of a `ParseErr(99)` into a wider union
                        // returned ParseErr(0): C printed line=0, the interpreter could not read
                        // the field. Each field is projected from the narrow union and converted
                        // to the wide union's field type; two markers of one name with payloads
                        // of different shapes are refused rather than half-copied.
                        IrType *np = uv->type->fields[k], *wp = rt->fields[w];
                        int nn = !np ? 0 : (np->kind == IRT_STRUCT ? np->n_fields : 1);
                        int wn = !wp ? 0 : (wp->kind == IRT_STRUCT ? wp->n_fields : 1);
                        if (nn != wn)
                            return ir_opaque_expr(c, ty, false, "try-marker-payload-shape", NULL, NULL);
                        IrValue **pf = arena_push_many_aligned(c->a, IrValue*, nn > 0 ? nn : 1);
                        for (int fi = 0; fi < nn; fi++) {
                            IrType *nft = np->kind == IRT_STRUCT ? np->fields[fi] : np;
                            IrType *wft = wp->kind == IRT_STRUCT ? wp->fields[fi] : wp;
                            pf[fi] = ir_coerce_repr(c, ir_sum_payload(c->f, c->cur, uv, k, fi, nft), wft, e);
                        }
                        ir_leave(c, ir_sum_new(c->f, c->cur, rt, w, pf, nn));
                        c->cur = nxt;
                    }
                    ir_set_unreachable(c->cur);     // the tag was a marker: one arm always hits
                } else {
                    ir_leave(c, uv);                       // same union: propagate unchanged
                }
            } else if (e->as.else_expr.arm_is_return) {
                ir_return_expr(c, e->as.else_expr.arm);
            } else {
                IrValue *av = ir_arm_value(c, e->as.else_expr.arm, pty);
                if (e->as.else_expr.is_panic) {
                    ir_set_unreachable(c->cur);            // `panic` never yields a value
                } else {
                    if (av) ir_store(c->f, c->cur, cell, av);
                    ir_set_br(c->cur, jn);
                }
            }
            c->cur = jn;
            return ir_load(c->f, c->cur, cell, pty);
        }
        // A case EXPRESSION — `return case o { Some(v): v  None: d }`. Only the case
        // STATEMENT was lowered, so every one of these became an OPAQUE unknown and the
        // function returned garbage: the whole generics/Option family plus match_advanced.
        // Same shape as the statement form (a tag/value test chain), differing only in that
        // each arm is ONE expression whose value is stored into a result cell.
        case EXPR_MATCH: {
            Expr *val = e->as.match_expr.value;
            IrType *sumty = NULL;
            bool vty_kind_is_scalar = false;
            IrType *vty = ir_lower_type(c, val ? val->type : NULL);
            bool string_ok = ir_is_u8_string_type(vty);
            { if (vty && vty->kind == IRT_SUM) sumty = vty;
              vty_kind_is_scalar = vty && (vty->kind == IRT_INT || vty->kind == IRT_BOOL); }
            // ★ ASK THE LOWERED TYPE, NOT THE AST SHAPE. This read
            // `vt->kind==TYPE_SIMPLE && vt->int_width_cache>0`, so a `bool` scrutinee — which is
            // not an integer and has no width — fell through to an OPAQUE placeholder, suppressing
            // every proof over the whole function. It was the last `incomplete` function in the
            // corpus (`tests/match/bool_exhaustive_pass.ln`, spec §15.4: `true`/`false` arms are
            // exhaustive with no `else`), and the arm path below needs nothing special for it — a
            // scalar arm is an `IR_CMP_EQ`, which a bool supports.
            //
            // Asking the IR type is also the right question for lowering to ask: what it can match
            // on is a property of the IR, and re-deriving it from AST fields is how the two drift.
            bool scalar_ok = vty_kind_is_scalar;
            if (!sumty && !scalar_ok && !string_ok)
                return ir_opaque_expr(c, ty, false, "a `case` on a scrutinee of this type", NULL, NULL);
            IrValue *v = ir_lower_expr(c, val);
            IrValue *mborrow = e->as.match_expr.is_borrowed ? ir_mark_lent_scrutinee(c, v, val) : NULL;
            if (sumty && !(v && v->type && v->type->kind==IRT_SUM))
                return ir_opaque_expr(c, ty, false, "a `case` on a scrutinee of this type", NULL, NULL);
            IrStrScrut ss = {0};
            if (string_ok) ir_string_scrutinee(c, v, vty, &ss);



            IrType *rty = ty && ty->kind!=IRT_UNIT ? ty : ir_type_int(c->a,32,true);
            IrValue *cell = ir_alloca(c->f, c->cur, rty);
            if (mborrow) ir_borrow_begin(c->f, c->cur, mborrow);   // as in the statement form
            IrValue *tagv = sumty ? ir_sum_tag(c->f, c->cur, v) : NULL;
            IrBlock *join = ir_new_block(c->f);
            ExprMatchCase *elsec = NULL;
            uint64_t matched = 0;          // which variants the arms selected (for `else`)
            IrBlock *last = NULL;          // the body of the last arm with a pattern
            for (ExprMatchCase *cs = e->as.match_expr.cases; cs; cs = cs->next) {
                if (!cs->patterns) { elsec = cs; continue; }
                IrBlock *body = last = ir_new_block(c->f);
                int bound_k = -1, bare_k = -1; Expr *bound_pat = NULL;
                for (ExprList *p = cs->patterns; p; p = p->next) {
                    Expr *pe = p->expr;
                    IrBlock *nxt = ir_new_block(c->f);
                    if (sumty) {
                        Expr *pv = (pe->kind==EXPR_CALL) ? pe->as.call_expr.callee : pe;
                        Decl *ed = NULL;
                        if (sumty->sname) { Id tn; tn.name=sumty->sname->name; tn.length=sumty->sname->length;
                                            ed = ir_find_enum_decl(c, &tn); }
                        int k = ed ? ir_variant_index(ed, ir_variant_name_of(pv), true) : -1;
                        if (k < 0) {   // the front end refuses this (E106); never match everything
                            if (pe->line) { ir_cur_line = pe->line; ir_cur_col = pe->col; }
                            ir_incomplete(c, "a pattern that names no variant of the scrutinee"); ir_set_br(c->cur, body); c->cur = nxt; continue;
                        }
                        if (pe->kind==EXPR_CALL && !cs->patterns->next) { bound_k = k; bound_pat = pe; } else bare_k = k;
                        Variant *vk = ed->as.enum_decl.variants; for (int q = 0; vk && q < k; q++) vk = vk->next;
                        int na; ExprList **arms = case_arms_of_expr(e->as.match_expr.cases, &na);
                        if (k < 64 && vk && case_variant_covered(vk, arms, na, NULL, NULL)) matched |= (uint64_t)1 << k;   // all of it, not a part (hole 112)
                        IrValue *kc = ir_const_int(c->f, c->cur, k, ir_type_int(c->a,32,true));
                        ir_match_branch(c, sumty, k, pe, v,
                                        ir_icmp(c->f,c->cur,IR_CMP_EQ,tagv,kc), body, nxt);
                    } else if (string_ok) {   // only string literals here (E012 in the front end)
                        if (pe->kind == EXPR_STRING) ir_match_string(c, &ss, pe, body, nxt);
                        else { ir_incomplete(c, "a pattern that is not a string literal"); ir_set_br(c->cur, nxt); }
                    } else if (pe->kind == EXPR_RANGE) {
                        Expr *loe=pe->as.range_expr.start, *hie=pe->as.range_expr.end;
                        IrBlock *hitest = ir_new_block(c->f);
                        if (loe) irc_br_cond(c, irc_icmp(c,IR_CMP_SGE,v,ir_lower_expr(c,loe)), hitest, nxt);
                        else     ir_set_br(c->cur, hitest);
                        c->cur = hitest;
                        if (hie) { IrCmp cc2 = pe->as.range_expr.inclusive?IR_CMP_SLE:IR_CMP_SLT;
                                   irc_br_cond(c, irc_icmp(c,cc2,v,ir_lower_expr(c,hie)), body, nxt); }
                        else     ir_set_br(c->cur, body);
                    } else {
                        irc_br_cond(c, irc_icmp(c,IR_CMP_EQ,v,ir_lower_expr(c,pe)), body, nxt);
                    }
                    c->cur = nxt;
                }
                IrBlock *ftblk = c->cur;
                c->cur = body;
                IrLocal *saved = c->locals;
                if (sumty && bare_k >= 0 && !cs->patterns->next) ir_project_unbound_payload(c, sumty, v, bare_k, 0);
                if (bound_k >= 0 && bound_pat) {
                    IrType *pl = (bound_k < sumty->n_fields) ? sumty->fields[bound_k] : NULL;
                    int j=0;
                    for (ExprList *a = bound_pat->as.call_expr.args; a; a = a->next, j++) {
                        Id *bn = a->expr && a->expr->kind==EXPR_IDENTIFIER
                               ? a->expr->as.identifier_expr.id : NULL;
                        if (!bn || !pl || j >= pl->n_fields) continue;
                        // a nested variant NAME tested the payload; binding it here would
                        // shadow the variant with the value it was testing for
                        if (ir_nested_variant_index(c, pl->fields[j], a->expr) >= 0) continue;
                        ir_env_add(c, bn, NULL, ir_sum_payload(c->f, c->cur, v, bound_k, j, pl->fields[j]));
                    }
                    if (ir_scrutinee_lent(c, val, e->as.match_expr.is_borrowed)) ir_lend_payloads(c, saved);
                    else if (ir_scrutinee_owned(c, val)) ir_home_payloads(c, saved);
                    if (!cs->patterns->next) ir_project_unbound_payload(c, sumty, v, bound_k, j);
                }
                if (cs->body) { IrValue *av = ir_arm_value(c, cs->body, rty);
                                if (av) ir_store(c->f, c->cur, cell, av); }
                c->locals = saved;
                if (!ir_is_set_term(c->cur)) ir_set_br(c->cur, join);
                c->cur = ftblk;
            }
            if (elsec && elsec->body) {
                // The `else` arm narrows as the statement's does (I.129): when exactly one variant
                // is left and it carries a payload, the scrutinee here is that payload.
                IrLocal *esaved = c->locals;
                if (sumty && val && nr_narrowable(val) && sumty->n_fields <= 64 &&
                    !nr_expr_writes(elsec->body, val->as.identifier_expr.id)) {   // nr1
                    int rem = -1, nrem = 0;
                    for (int q=0; q<sumty->n_fields; q++)
                        if (!((matched >> q) & 1u)) { rem = q; nrem++; }
                    if (nrem == 1 && rem == 0 && sumty->fields[rem] && ir_sum_is_union(c, sumty))
                        ir_env_add(c, val->as.identifier_expr.id, NULL,
                                   ir_sum_optional_payload(c, v, rem));
                }
                IrValue *av = ir_arm_value(c, elsec->body, rty);
                c->locals = esaved;
                if (av) ir_store(c->f, c->cur, cell, av);
                if (!ir_is_set_term(c->cur)) ir_set_br(c->cur, join);
            } else if (!ir_is_set_term(c->cur)) {
                // No `else` arm. A case EXPRESSION has to yield a value, so the front end
                // requires it to be exhaustive and this fall-through cannot be taken. Say
                // UNREACHABLE rather than branch to the join without storing: that path
                // reaches the load with the cell unwritten, and definite-assignment was right
                // to call it a read of an uninitialised value (10 false positives). Inventing
                // a default here would be worse — it would make an unreachable path look
                // defined instead of saying it does not exist. Unless C may have made the value.
                ir_set_no_arm(c->cur, last, sumty);
            }
            c->cur = join;
            if (mborrow) ir_borrow_end(c->f, c->cur, mborrow);
            return ir_load(c->f, c->cur, cell, rty);
        }
        case EXPR_FLOAT_LITERAL:
            return ir_const_float(c->f, c->cur, e->as.float_expr.value,
                                  ty && ty->kind==IRT_FLOAT ? ty : ir_type_float(c->a, 64));
        case EXPR_LITERAL: {
            // A literal's type comes from sema, which leaves a bare integer at i32 even where
            // the context is wider — `var x i64 = 5000000000` typed the literal i32 and the
            // constant was TRUNCATED to 705032704. The old engine avoids it by pasting the
            // literal straight into a C initializer and letting the C compiler pick the type;
            // the IR materialises a typed value, so it has to be honest about the width.
            // Refusing to encode a value the type cannot hold is the minimum: widen instead.
            IrType *lt = ty;
            int64_t lv = e->as.literal_expr.value;
            int64_t llo, lhi;
            if (lt && irtype_int_range(lt, &llo, &lhi) && (lv < llo || lv > lhi))
                lt = ir_type_int(c->a, 64, lv < 0 || (lt && lt->is_signed));
            return ir_const_int(c->f, c->cur, lv, lt);
        }
        case EXPR_CHAR:
            return ir_const_int(c->f, c->cur, e->as.char_expr.value, ty);
        case EXPR_STRING: {
            IrValue *data = ir_str_const(c->f, c->cur, e->as.string_expr.value,
                                         (int32_t)e->as.string_expr.length);
            if (ty && ty->kind == IRT_SLICE) {   // u8[:0] context → a fat {data,len}
                IrValue *ln = ir_const_int(c->f, c->cur, e->as.string_expr.length,
                                           ir_type_int(c->a,64,false));
                IrValue *sl = ir_make_slice(c->f, c->cur, data, ln, ty->elem);
                sl->type->sentinel = true;                     // a literal's bytes end in a 0, whole
                return sl;
            }
            return data;   // fixed u8[N:0] / pointer context: the data pointer
        }
        case EXPR_IDENTIFIER: {
            // ★ AN UNDECLARED NAME MAKES THIS FUNCTION UNJUDGEABLE, and saying so is the whole
            // point. E106 is raised by the EMITTER — after resolution, monomorphization and
            // UFCS, which is what makes its predicate reliable — so it runs LATER than the
            // analyses. With the numeric obligations authoritative, `return x + missing` was
            // reported as "arithmetic is not provably free of overflow": a confusing message
            // about the wrong thing, and the program never reached the emitter that knew.
            //
            // The predicate is the emitter's, verbatim. E106 is now raised before lowering
            // (sema_check_undeclared, main.c); this is the backstop, and an incomplete function
            // is refused at the name.
            if (e->line > 0 && e->type == NULL && e->decl == NULL && !e->is_global &&
                !ir_env_find(c, e->as.identifier_expr.id))
                ir_incomplete(c, "undeclared-identifier");
            IrLocal *l = ir_env_find(c, e->as.identifier_expr.id);
            if (l && l->param) return l->param;
            if (l && l->aggregate) return l->slot;   // array/slice base pointer, read directly
            { IrType *rp = ir_ref_binding_ptr(l);    // a reference binding reads its REFERENT
              if (rp) return ir_load(c->f, c->cur, ir_load(c->f, c->cur, l->slot, rp), rp->elem); }
            if (l && l->slot)  return ir_load(c->f, c->cur, l->slot,
                                              l->slot->type->elem ? l->slot->type->elem : ty);
            // A bare variant (`return NotFound`). resolve.h rewrites the identifier to
            // `<mod>_<Enum>_<Variant>`, points e->decl at the ENUM, and records the variant.
            if (e->decl && e->decl->kind == DECL_ENUM) {
                int k = ir_variant_index(e->decl, ir_variant_name_of(e), true);
                if (k >= 0) {
                    Id *en = e->decl->as.enum_decl.type_name;
                    IrType *st = (ty && ty->kind==IRT_SUM) ? ty : NULL;
                    if (!st && en) { Type tt; memset(&tt,0,sizeof tt); tt.mode = MODE_SHARED;
                                     tt.kind = TYPE_SIMPLE; tt.base_type = en;
                                     st = ir_lower_type(c, &tt); }
                    if (st && st->kind==IRT_SUM) return ir_sum_new(c->f, c->cur, st, k, NULL, 0);
                }
            }
            // A function NAME used as a VALUE — `var f *func(i32,i32) i32 = choose`. It is
            // neither a local nor a constant, and with no case here it became an OPAQUE
            // unknown, so the pointer was never actually stored.
            if (e->decl && (e->decl->kind==DECL_FUNCTION
                         || e->decl->kind==DECL_EXTERN_FUNCTION)) {
                Id *fnm = e->decl->as.function_decl.name;
                // The SAME identity the definition and every call site use — a function
                // referenced as a value is the same function, and a second naming scheme here
                // would emit a name nothing declares. Four programs did exactly that.
                // ★ THE ARROW'S SHAPE COMES FROM THE DECLARATION, NOT FROM A FALLBACK.
                // The old code used the expression's type when it happened to be IRT_FUNC and
                // otherwise built an EMPTY one — no return type, no parameters — which emits
                // as `void (*)(void)` and then does not accept the function being assigned to
                // it. A function type with no signature is not a conservative approximation;
                // it is a different type, and C says so.
                //
                // The declaration is right here and has both halves. `ir_lower_type` on each
                // is the same lowering every other type goes through.
                // ...ALWAYS from the declaration. The expression's own type was preferred when it
                // was a function type, and a function NAME is typed by its RETURN type, so a
                // function that returns a function pointer (`func pick() *func(i32) i32`) was
                // referenced as if it WERE that pointer: `pick()` emitted `v1 = pick; v2 = v1();`
                // with v1 declared `int32_t (*)(int32_t)`, and gcc refused the call.
                IrType *fty = NULL;
                if (!fty) {
                    fty = ir_type_new(c->a, IRT_FUNC);
                    fty->elem = ir_lower_type(c, e->decl->as.function_decl.return_type);
                    int np = 0;
                    for (DeclList *q = e->decl->as.function_decl.params; q; q = q->next) np++;
                    if (np > 0) {
                        fty->fields = arena_push_many_aligned(c->a, IrType*, np);
                        int qi = 0;
                        for (DeclList *q = e->decl->as.function_decl.params; q; q = q->next, qi++) {
                            Type *qt = (q->decl && q->decl->kind==DECL_VARIABLE) ? q->decl->as.variable_decl.type
                                     : (q->decl && q->decl->kind==DECL_DESTRUCT) ? q->decl->as.destruct_decl.type
                                     : NULL;
                            fty->fields[qi] = qt ? ir_param_type(c, qt) : ir_type_int(c->a, 32, true);
                            // ...and its mode (fm1): which arguments the function only borrows
                            if (qi < 64 && qt && qt->mode != MODE_OWNED) fty->fn_lent |= 1ull << qi;
                            if (qi < 64 && qt && qt->mode == MODE_MUTABLE) fty->fn_var |= 1ull << qi;
                        }
                        fty->n_fields = np;
                    }
                    // The arrow's effect bound is the referenced function's own ROW: what it
                    // may do is what a caller through the pointer may see. `proc` (deprecated)
                    // grants everything, which is what its keyword always meant.
                    { bool isf = (e->decl->kind==DECL_FUNCTION || e->decl->kind==DECL_EXTERN_FUNCTION);
                      EffectSet r = e->decl->as.function_decl.effects_declared
                                  ? e->decl->as.function_decl.effects_bound : 0;
                      if (!isf) r |= EFFECT_TOP;
                      IrEffect ir = 0;
                      if (r & EFFECT_DIVERGE) ir |= IR_EFFECT_DIVERGE;
                      if (r & EFFECT_RAISES)  ir |= IR_EFFECT_RAISES;
                      if (r & EFFECT_IO)      ir |= IR_EFFECT_IO;
                      if (r & EFFECT_ALLOC)   ir |= IR_EFFECT_ALLOC;
                      fty->fn_row = ir; }
                }
                if (fnm) return ir_func_ref(c->f, c->cur,
                                            ir_qualified_name(c->a, e->decl, fnm), fty);
            }
            // not a local/param: a module-level constant folds to its initializer
            if (c->const_depth < 32) {
                // ★ THE DECLARATION THE RESOLVER BOUND, before any name match (I.98). A top-level
                // constant is registered under `<compiling module>_<name>`, so inside an IMPORTED
                // module's function `K` arrives here as `use_K` while K's declaration belongs to
                // `lib`, no name matched, and every module-level constant was unreadable from the
                // module that defines it once that module was imported (Handwriting: Marco's
                // ctype.ln table, read by is_space, could not be imported into lexer.ln).
                Decl *g = (e->is_global && e->decl && e->decl->kind == DECL_VARIABLE &&
                           e->decl->as.variable_decl.init && !e->decl->as.variable_decl.is_mutable)
                          ? e->decl : ir_find_global_const(c, e->as.identifier_expr.id);
                // A global ARRAY cannot fold to a scalar, and leaving it OPAQUE meant every
                // read of one dereferenced null: four programs SEGFAULTED. Materialise it —
                // an immutable global with a literal initializer is exactly a local array
                // with the same initializer, and the copy is once per reference in a function
                // rather than the static the old backend emits. Correct first; the storage
                // is a backend concern (4.1) and the IR does not need to name it.
                if (g && g->as.variable_decl.init
                    && g->as.variable_decl.init->kind == EXPR_ARRAY_LITERAL
                    && ty && ty->kind == IRT_ARRAY) {
                    // ★ A TABLE IS READ-ONLY STATIC DATA, not a copy made at every use. Built as
                    // a local, `CTYPE u8[256]` read in `is_space(c)` compiled at gcc -O2 to 16
                    // vector loads from .rodata and 16 stores to the stack on EVERY call, and a
                    // lexer calls it per character. An integer table whose every element is a
                    // constant is one `static const` object; the alloca that names it keeps it
                    // an array of known length, fully initialised, to every analysis.
                    // ...only where it is READ through an index. Anywhere else (an argument, a
                    // copy, a slice) the use keeps its own copy: an array parameter is an output
                    // reference the callee may write, and .rodata cannot be written.
                    IrData *dt = (c->table_read == e) ? ir_data_for_global(c, g, ty) : NULL;
                    if (dt) {
                        IrValue *agg = ir_data_array(c->f, c->cur, dt);
                        ir_init_fact(c->f, c->cur, agg);
                        return agg;
                    }
                    IrSealMark sm = ir_seal_open(c);      // a module constant: immutable storage
                    IrValue *agg = ir_alloca_array(c->f, c->cur, ty);
                    int k = 0;
                    c->const_depth++;
                    for (ExprList *el = g->as.variable_decl.init->as.array_literal_expr.elements;
                         el; el = el->next, k++) {
                        IrValue *idx = ir_const_int(c->f, c->cur, k, ir_type_int(c->a,64,false));
                        IrValue *p   = ir_elem_ptr(c->f, c->cur, agg, idx, ty->elem);
                        Expr *x = el->expr;
                        irc_store(c, p, ir_coerce_repr(c, ir_lower_expr(c, x), p->type->elem, x));
                    }
                    c->const_depth--;
                    ir_init_fact(c->f, c->cur, agg);      // every element is written
                    ir_seal_close(c, sm);
                    return agg;
                }
                if (g) { c->const_depth++;
                         IrValue *v = ir_lower_expr(c, g->as.variable_decl.init);
                         c->const_depth--;
                         // ★ THE CONSTANT HAS ITS DECLARED TYPE at every use. The initialiser was
                         // returned in its OWN type: `X u8 = 1 << 9` was computed as an int32_t
                         // and used as 512 — X was never a u8 anywhere. A module constant lands in
                         // no slot, so this is its slot: a CHECKED conversion to the declared type,
                         // which the range analysis must discharge (E086) like any other narrowing.
                         // The front end checks a value it can evaluate (5c99f19); this covers the
                         // ones it cannot.
                         if (v && v->type && ty && v->type->kind == IRT_INT && ty->kind == IRT_INT &&
                             (v->type->bits != ty->bits || v->type->is_signed != ty->is_signed)) {
                             IrInstr *cv = ir_instr(c->f, IR_CAST, ty, 1);
                             cv->operands[0] = v;
                             cv->aux.cast_kind = v->type->bits > ty->bits ? IR_CAST_TRUNC
                                               : v->type->bits < ty->bits ? (v->type->is_signed ? IR_CAST_SEXT : IR_CAST_ZEXT)
                                               : IR_CAST_BITCAST;
                             cv->wrap = IR_WRAP_CHECK;
                             ir_emit(c->cur, cv);
                             v = cv->result;
                         }
                         return v; }
            }
            // A global we cannot fold (typically a global ARRAY). `const 0` was a LIE — the
            // value is simply wrong, and any proof built on it is built on a fiction. An
            // opaque READ says only what is true: the value is unknown.
            return ir_opaque_expr(c, ty, false, "unresolved-global", NULL, NULL);
        }
        case EXPR_BINARY: {
            Expr *L=e->as.binary_expr.left, *R=e->as.binary_expr.right;
            // `i in container` — a valid-index guard: 0 ≤ i < container.len. Lowered to
            // `i < len` (the ≥ 0 half comes from i's type/flow); this makes it a real
            // icmp so guard refinement and the termination check both engage.
            if (e->as.binary_expr.op == TOKEN_KEYWORD_IN && R && R->kind == EXPR_ARRAY_LITERAL) {
                IrValue *x = ir_lower_expr(c, L);
                IrType *bt = ir_type_bool(c->a);
                IrValue *rcell = ir_alloca(c->f, c->cur, bt);
                IrBlock *yes = ir_new_block(c->f), *no = ir_new_block(c->f), *jn = ir_new_block(c->f);
                ir_list_member_br(c, R, x, yes, no);
                c->cur = yes; ir_store(c->f, c->cur, rcell, ir_const_int(c->f,c->cur,1,bt)); ir_set_br(c->cur, jn);
                c->cur = no;  ir_store(c->f, c->cur, rcell, ir_const_int(c->f,c->cur,0,bt)); ir_set_br(c->cur, jn);
                c->cur = jn;  return ir_load(c->f, c->cur, rcell, bt);
            }
            if (e->as.binary_expr.op == TOKEN_KEYWORD_IN && R && R->kind == EXPR_RANGE) {
                // One test suffices when the lower one cannot fail (`0..` on an unsigned x): then the
                // value is that comparison, exactly `x < hi`, and needs no cell (I.78).
                IrValue *x = ir_lower_expr(c, L);
                Expr *lo = R->as.range_expr.start, *hi = R->as.range_expr.end;
                if (lo && hi && lo->kind == EXPR_LITERAL && lo->as.literal_expr.value == 0 &&
                    x->type && x->type->kind == IRT_INT && !x->type->is_signed)
                    return ir_cmp_value(c, R->as.range_expr.inclusive ? TOKEN_ANGLE_BRACKET_LEFT_EQUAL
                                                                      : TOKEN_ANGLE_BRACKET_LEFT,
                                        x, ir_lower_expr(c, hi), false, ir_nonneg_lit(hi), false);
                IrType *bt = ir_type_bool(c->a);
                IrValue *rcell = ir_alloca(c->f, c->cur, bt);
                IrBlock *yes = ir_new_block(c->f), *no = ir_new_block(c->f), *jn = ir_new_block(c->f);
                ir_range_member_br(c, R, x, yes, no);
                c->cur = yes; ir_store(c->f, c->cur, rcell, ir_const_int(c->f,c->cur,1,bt)); ir_set_br(c->cur, jn);
                c->cur = no;  ir_store(c->f, c->cur, rcell, ir_const_int(c->f,c->cur,0,bt)); ir_set_br(c->cur, jn);
                c->cur = jn;  return ir_load(c->f, c->cur, rcell, bt);
            }
            if (e->as.binary_expr.op == TOKEN_KEYWORD_IN) {
                IrValue *a = ir_lower_expr(c, L);
                IrValue *len;
                if (R->type && R->type->kind==TYPE_ARRAY && R->type->array_len>=0)
                    len = ir_const_int(c->f, c->cur, R->type->array_len, ir_type_int(c->a,64,false));
                else len = irc_slice_len(c, ir_lower_expr(c, R));
                return ir_icmp(c->f, c->cur, IR_CMP_ULT, a, len);
            }
            // `s == "hi"` on SLICES is a structural comparison, not an integer one — and
            // IR_ICMP is defined on integers, so emitting one produced C that compares two
            // structs with `==`. It is the one place the language's `==` means something other
            // than "same scalar".
            if (e->as.binary_expr.op==TOKEN_EQUAL_EQUAL || e->as.binary_expr.op==TOKEN_BANG_EQUAL) {
                IrType *lt = L ? ir_lower_type(c, L->type) : NULL;
                IrType *rt = R ? ir_lower_type(c, R->type) : NULL;
                if (lt && rt && lt->kind==IRT_SLICE && rt->kind==IRT_SLICE) {
                    IrType *bt = ir_type_bool(c->a);
                    IrValue *y = ir_lower_expr(c,R), *x = ir_lower_expr(c,L);      // one of them is a literal (E012): no order to keep
                    IrValue *eq = ir_seq_eq(c->f, c->cur, x, y, bt);
                    if (e->as.binary_expr.op==TOKEN_BANG_EQUAL)
                        eq = ir_icmp(c->f, c->cur, IR_CMP_EQ, eq, ir_const_int(c->f,c->cur,0,bt));
                    return eq;
                }
            }
            // SATURATING `+| -| *|` — clamp to the type's interval instead of overflowing.
            // Not lowered at all before, so `250 +| 100` on a u8 became an OPAQUE and printed
            // 0. Expanded here rather than left as a wrap MODE the backend would have to
            // interpret: written out, the numeric domain gets the result's exact interval for
            // free (a saturating result is in [lo,hi] by construction) and no analysis needs
            // to know the operator exists.
            if (e->as.binary_expr.op==TOKEN_PLUS_PIPE || e->as.binary_expr.op==TOKEN_MINUS_PIPE
             || e->as.binary_expr.op==TOKEN_ASTERISK_PIPE) {
                IrType *rt3 = ir_lower_type(c, e->type);
                int64_t slo, shi;
                if (rt3 && rt3->kind==IRT_INT && irtype_int_range(rt3,&slo,&shi) &&
                    ir_widen_serves(rt3, e->as.binary_expr.op)) {
                    IrType *w = ir_type_int(c->a, 64, true);
                    IrCastKind ck = rt3->is_signed ? IR_CAST_SEXT : IR_CAST_ZEXT;
                    IrValue *la = ir_lower_expr(c, L), *ra = ir_lower_expr(c, R);
                    IrInstr *cl = ir_instr(c->f, IR_CAST, w, 1); cl->operands[0]=la;
                        cl->aux.cast_kind=ck; ir_emit(c->cur, cl);
                    IrInstr *cr = ir_instr(c->f, IR_CAST, w, 1); cr->operands[0]=ra;
                        cr->aux.cast_kind=ck; ir_emit(c->cur, cr);
                    IrOp op = e->as.binary_expr.op==TOKEN_PLUS_PIPE  ? IR_ADD
                            : e->as.binary_expr.op==TOKEN_MINUS_PIPE ? IR_SUB : IR_MUL;
                    IrValue *wide = ir_binop(c->f, c->cur, op, cl->result, cr->result, w);
                    IrValue *cell = ir_alloca(c->f, c->cur, rt3);
                    IrBlock *hib = ir_new_block(c->f), *lotest = ir_new_block(c->f),
                            *lob = ir_new_block(c->f), *okb3 = ir_new_block(c->f),
                            *jn2 = ir_new_block(c->f);
                    ir_set_br_cond(c->cur,                                     // above the top?
                        ir_icmp(c->f,c->cur,IR_CMP_SGT,wide,ir_const_int(c->f,c->cur,shi,w)), hib, lotest);
                    c->cur = hib;    ir_store(c->f,c->cur,cell,ir_const_int(c->f,c->cur,shi,rt3));
                                     ir_set_br(c->cur, jn2);
                    c->cur = lotest; ir_set_br_cond(c->cur,                    // below the bottom?
                        ir_icmp(c->f,c->cur,IR_CMP_SLT,wide,ir_const_int(c->f,c->cur,slo,w)), lob, okb3);
                    c->cur = lob;    ir_store(c->f,c->cur,cell,ir_const_int(c->f,c->cur,slo,rt3));
                                     ir_set_br(c->cur, jn2);
                    c->cur = okb3;                                             // in range: the value
                    { IrInstr *nr = ir_instr(c->f, IR_CAST, rt3, 1); nr->operands[0]=wide;
                      nr->aux.cast_kind=IR_CAST_TRUNC; ir_emit(c->cur, nr);
                      ir_store(c->f, c->cur, cell, nr->result); }
                    ir_set_br(c->cur, jn2);
                    c->cur = jn2;
                    return ir_load(c->f, c->cur, cell, rt3);
                }
                if (rt3 && rt3->kind==IRT_INT && irtype_int_range(rt3,&slo,&shi) && rt3->bits<=64) {
                    IrValue *la = ir_lower_expr(c, L), *ra = ir_lower_expr(c, R);
                    return ir_lower_guarded(c, e->as.binary_expr.op, la, ra, rt3, slo, shi, NULL);
                }
            }
            // Short-circuit `and` / `or`: the right operand must NOT be evaluated when
            // the left already decides the result (correctness — it may guard a deref/
            // index), so this needs real control flow, not a bitwise op. The br_cond on
            // the left's condition also lets the octagon refine the eval-right block.
            if (e->as.binary_expr.op==TOKEN_KEYWORD_AND || e->as.binary_expr.op==TOKEN_KEYWORD_OR) {
                bool is_and = (e->as.binary_expr.op==TOKEN_KEYWORD_AND);
                IrType *bt = ir_type_bool(c->a);
                IrValue *rcell = ir_alloca(c->f, c->cur, bt);
                IrValue *xa = ir_lower_expr(c, L);
                IrBlock *evb=ir_new_block(c->f), *sk=ir_new_block(c->f), *jn=ir_new_block(c->f);
                if (is_and) ir_set_br_cond(c->cur, xa, evb, sk);   // and: eval R only if L true
                else        ir_set_br_cond(c->cur, xa, sk, evb);   // or:  eval R only if L false
                c->cur = evb; irc_store(c, rcell, ir_lower_expr(c, R)); ir_set_br(c->cur, jn);
                c->cur = sk;  ir_store(c->f, c->cur, rcell, ir_const_int(c->f,c->cur,is_and?0:1,bt)); ir_set_br(c->cur, jn);
                c->cur = jn;  return ir_load(c->f, c->cur, rcell, bt);
            }
            // Signedness comes from the OPERANDS, not e->type: a comparison's result
            // type is bool, so deriving from it would mistag every `i < len` as signed.
            // ★ A VECTOR'S LANES DECIDE (I.204). An operand that is a vector was passed over (it is
            // not a TYPE_SIMPLE), so `a >> b` on i8 lanes by a u32 amount took the AMOUNT's
            // signedness: a logical shift in the IR, where VRA and the interpreter read -128 >> 5 as
            // 4 and the C, an arithmetic shift on a signed vector, gave -4. A non-negative fact about
            // a lane that is negative natively. The lane type is the operand's type here.
            Type *lane_l = (L->type && L->type->kind==TYPE_VECTOR) ? L->type->element_type : NULL;
            Type *lane_r = (R->type && R->type->kind==TYPE_VECTOR) ? R->type->element_type : NULL;
            // Each is asked through its alias (ra1): `x >> 1` on an alias of u64 took the literal's signedness.
            Type *sty = ir_sized_int(lane_l);
            if (!sty) sty = ir_sized_int(lane_r);
            if (!sty) sty = ir_sized_int(L->type);
            if (!sty) sty = ir_sized_int(R->type);
            if (!sty) sty = ir_sized_int(e->type);
            // An operator with an overflow policy computes in ITS type, which a literal on the left
            // takes from the other operand (I.56): `100 /% x` on a u64 is an unsigned division.
            {
                TokenKind po = e->as.binary_expr.op;
                bool policy = po == TOKEN_PLUS_PERCENT || po == TOKEN_MINUS_PERCENT || po == TOKEN_ASTERISK_PERCENT ||
                              po == TOKEN_SLASH_PERCENT || po == TOKEN_PLUS_PIPE || po == TOKEN_MINUS_PIPE ||
                              po == TOKEN_ASTERISK_PIPE || po == TOKEN_SLASH_PIPE || po == TOKEN_PLUS_QUESTION ||
                              po == TOKEN_MINUS_QUESTION || po == TOKEN_ASTERISK_QUESTION;
                if (policy && ir_sized_int(e->type)) sty = ir_sized_int(e->type);
            }
            bool sgn = !(sty && !sty->int_signed_cache);
            // An ARRAY LITERAL beside a vector (`a - [1, 1, 1, 1]`) is that vector: it types as
            // an array, so it was materialised as one and its BASE POINTER met the vector —
            // C that gcc refuses (`vector - pointer`), or, once a scalar operand was cast to the
            // lane type, a pointer broadcast into every lane. Built lane by lane instead.
            IrType *lvt = L->type ? ir_lower_type(c, L->type) : NULL;
            IrType *rvt = R->type ? ir_lower_type(c, R->type) : NULL;
            if ((e->as.binary_expr.op == TOKEN_EQUAL_EQUAL || e->as.binary_expr.op == TOKEN_BANG_EQUAL) &&
                lvt && (lvt->kind == IRT_STRUCT || lvt->kind == IRT_ARRAY) &&
                L->kind != EXPR_STRING && R->kind != EXPR_STRING) {             // eq1
                IrValue *pa = ir_eq_place(c, L, lvt), *pb = ir_eq_place(c, R, lvt);
                IrValue *eq = ir_eq_at(c, pa, pb, lvt, 0);
                if (e->as.binary_expr.op == TOKEN_BANG_EQUAL)
                    eq = ir_icmp(c->f, c->cur, IR_CMP_EQ, eq, ir_const_int(c->f, c->cur, 0, ir_type_bool(c->a)));
                return eq;
            }
            // A plain enum (sema_agg_eq refused every other sum) compares by tag: a sum value is
            // not an integer to the interpreter, and the tag is what the program wrote.
            if ((e->as.binary_expr.op == TOKEN_EQUAL_EQUAL || e->as.binary_expr.op == TOKEN_BANG_EQUAL) &&
                lvt && lvt->kind == IRT_SUM && rvt && rvt->kind == IRT_SUM) {
                IrValue *tx = irc_sum_tag(c, ir_lower_expr(c, L));
                IrValue *ty2 = irc_sum_tag(c, ir_lower_expr(c, R));
                return ir_icmp(c->f, c->cur, e->as.binary_expr.op == TOKEN_EQUAL_EQUAL ? IR_CMP_EQ : IR_CMP_NE, tx, ty2);
            }
            IrValue *x = (L->kind==EXPR_ARRAY_LITERAL && rvt && rvt->kind==IRT_VECTOR)
                       ? ir_lower_vec_literal(c, L, rvt) : NULL;
            if (!x) x = ir_lower_expr(c, L);
            IrValue *y = (R->kind==EXPR_ARRAY_LITERAL && lvt && lvt->kind==IRT_VECTOR)
                       ? ir_lower_vec_literal(c, R, lvt) : NULL;
            if (!y) y = ir_lower_expr(c, R);
            // ★ `q - p` IS A NUMBER OF ELEMENTS (pd1): the difference of the two addresses, as i64s, divided by the size
            // of one. It was one `sub` of two pointers into a u64, which no engine reads as what it is. The
            // division is exact, and says so: the C backend then spells it as cheaply as C's own `q - p`.
            if (e->as.binary_expr.op == TOKEN_MINUS && x && y && x->type && y->type && x->type->kind == IRT_PTR &&
                y->type->kind == IRT_PTR && ty && ty->kind == IRT_INT) {
                IrType *w = ir_type_int(c->a, 64, true), *el = x->type->elem;
                // The subtraction wraps, so it is defined whatever the two are, and its operands are the addresses' bits.
                // What the program promises, in `unsafe`, is that both are in one object: the division is exact (uw1e).
                IrValue *ab[2] = { x, y };
                for (int k = 0; k < 2; k++) { ab[k] = ir_ptr_as(c, ab[k], w); c->cur->instrs_tail->wrap = IR_WRAP_MODULAR; }
                IrValue *d = ir_binop(c->f, c->cur, IR_SUB, ab[0], ab[1], w);
                c->cur->instrs_tail->wrap = IR_WRAP_MODULAR;
                if (el && el->kind != IRT_UNIT && !(el->kind == IRT_INT && el->bits <= 8) && el->kind != IRT_BOOL) {
                    IrValue *size = ir_ptr_as(c, ir_sizeof(c->f, c->cur, el, false), w);
                    c->cur->instrs_tail->wrap = IR_WRAP_MODULAR;              // a size is below 2^63
                    d = ir_binop(c->f, c->cur, IR_SDIV, d, size, w);
                    c->cur->instrs_tail->unchecked = true; c->cur->instrs_tail->exact_div = true;
                }
                return ty->bits == 64 && ty->is_signed ? d : ir_ptr_as(c, d, ty);
            }
            if (e->as.binary_expr.op == TOKEN_PLUS && x && y && x->type && y->type && x->type->kind == IRT_INT &&
                y->type->kind == IRT_PTR) { IrValue *t = x; x = y; y = t; }      // `n + p` is `p + n`
            IrOp op; IrWrapMode wrap; IrCmp cmp;
            if (ir_cmp_op(e->as.binary_expr.op, sgn, &cmp)) {
                ir_land_scalar_in_lane(c, &x, &y);              // a lane comparison's scalar too (I.204)
                return ir_cmp_value(c, e->as.binary_expr.op, x, y, ir_nonneg_lit(L), ir_nonneg_lit(R), sgn);
            }
            if (ir_bin_op(e->as.binary_expr.op, sgn, &op, &wrap)) {
                // `q - p` is the bytes between them divided by the size of what they point to. (`p + n`
                // multiplies by it: at size 0 it is p.)
                if (op == IR_SUB && x && y && x->type && y->type && x->type->kind == IRT_PTR && y->type->kind == IRT_PTR &&
                    x->type->elem && ir_may_have_no_bytes(x->type->elem)) {
                    fprintf(stderr, "[E012] Error Ln %li, Col %li: these pointers point to a type of size 0, and a "
                            "difference of pointers counts elements: it divides by the size.\n",
                            (long)e->line, (long)e->col);
                    diagnostic_show_line(e->line, e->col);
                    exit(1);
                }
                // ★ A DIVISION OR REMAINDER OF MIXED SIGNEDNESS IS COMPUTED IN i64 (I.198). The IR's
                // `/` and `%` are exact on the operands' values (interp.h treats SDIV and UDIV
                // alike), and their C spelling `v0 / v1` is not: C converts an int32_t beside a
                // uint32_t to unsigned, so `-100 / nz(d)` with nz returning u32 printed 1431655732
                // natively where VRA, the judge and the interpreter all had -33, and an index
                // proven from that quotient read outside its array. (`+ - *` agree modulo 2^N and
                // `%` below 64 bits was already widened by the branch below; `/` was not.) Each
                // operand extends by its own signedness; a u64 converts to i64 under the ordinary
                // checked conversion, owed like any other. One operand is then non-negative, so
                // TYPE_MIN / -1 cannot arise, and the result lands in the expression's type under
                // the operator's own policy (`/%` wraps, `/|` clamps, `/` is checked). A signed side
                // that cannot be negative (a literal, or non-negative by construction, as the mixed
                // comparison reads it: ir_cmp_nonneg) converts to unsigned unchanged, and C's own
                // spelling is right: `(lo + hi) / 2` keeps its unsigned division.
                // ★ ...and so is a `&`, `|` or `^` of mixed signedness into a SIGNED type that cannot
                // hold every value of both operands (I.199). The IR's bitwise result is exact in a
                // signed type and wraps in an unsigned one (interp.h), and two values of a signed
                // type combine inside it, but `x & d` on an i8 and a u8 is an i8, and -128 & 255 =
                // 128 does not fit one. Nothing owed that: VRA and the judge read a bitwise result as
                // always fitting, the interpreter stopped with PROOF FAILED, and the C stored 128 in
                // an int8_t. Computed in i64 and landed checked, the landing is owed like any other.
                // (In 64 bits the IR's operation is on the two's complement bits, as C's is, and its
                // result always fits.)
                if (op != IR_SHL && op != IR_LSHR && op != IR_ASHR) ir_land_scalar_in_lane(c, &x, &y);
                bool divrem = op == IR_SDIV || op == IR_UDIV || op == IR_SREM || op == IR_UREM;
                bool bitw = op == IR_AND || op == IR_OR || op == IR_XOR;
                if ((divrem || bitw) &&
                    ty && ty->kind == IRT_INT && ty->bits <= 64 && x && y && x->type && y->type &&
                    x->type->kind == IRT_INT && y->type->kind == IRT_INT && x->type->is_signed != y->type->is_signed &&
                    (bitw ? ty->is_signed && ty->bits < 64 && !(ir_int_holds(ty, x->type) && ir_int_holds(ty, y->type))
                          : !(x->type->is_signed ? (ir_nonneg_lit(L) || ir_cmp_nonneg(c, x, 0))
                                                 : (ir_nonneg_lit(R) || ir_cmp_nonneg(c, y, 0))))) {
                    IrType *w64 = ir_type_int(c->a, 64, true);
                    IrValue *xy[2] = { x, y };
                    for (int k = 0; k < 2; k++) {
                        IrType *ot = xy[k]->type;
                        if (ot->bits == 64 && ot->is_signed) continue;
                        IrInstr *cv = ir_instr(c->f, IR_CAST, w64, 1); cv->operands[0] = xy[k];
                        cv->aux.cast_kind = ot->bits < 64 ? (ot->is_signed ? IR_CAST_SEXT : IR_CAST_ZEXT) : IR_CAST_BITCAST;
                        cv->wrap = IR_WRAP_CHECK;
                        ir_emit(c->cur, cv); xy[k] = cv->result;
                    }
                    IrOp sop = bitw ? op : (op == IR_SDIV || op == IR_UDIV) ? IR_SDIV : IR_SREM;
                    IrValue *rw = ir_binop(c->f, c->cur, sop, xy[0], xy[1], w64);
                    if (ty->bits == 64 && ty->is_signed) return rw;
                    IrInstr *ct = ir_instr(c->f, IR_CAST, ty, 1); ct->operands[0] = rw;
                    ct->aux.cast_kind = ty->bits < 64 ? IR_CAST_TRUNC : IR_CAST_BITCAST;
                    ct->wrap = wrap;
                    ir_emit(c->cur, ct);
                    return ct->result;
                }
                // ★ AN OPERAND OF `& | ^` IS CONVERTED TO THE OPERATION'S TYPE BY AN INSTRUCTION (wi1). Of a u64 and
                // an i64 the result is a u64, and the i64 went into it as it was: C converted it, and each
                // engine had to know that. A negative one enters modulo 2^N, which is what the cast says.
                if (bitw && ty && ty->kind == IRT_INT) {
                    IrValue **xy[2] = { &x, &y };
                    for (int k = 0; k < 2; k++) {
                        IrType *ot = *xy[k] ? (*xy[k])->type : NULL;
                        if (!ot || ot->kind != IRT_INT || ir_int_holds(ty, ot) || ir_nonneg_lit(k ? R : L)) continue;
                        IrInstr *cv = ir_instr(c->f, IR_CAST, ty, 1); cv->operands[0] = *xy[k];
                        cv->aux.cast_kind = ot->bits > ty->bits ? IR_CAST_TRUNC : ot->bits < ty->bits
                                          ? (ot->is_signed ? IR_CAST_SEXT : IR_CAST_ZEXT) : IR_CAST_BITCAST;
                        cv->wrap = IR_WRAP_MODULAR;
                        ir_emit(c->cur, cv); *xy[k] = cv->result;
                    }
                }
                // DECIDE-M: a SIGNED remainder never overflows mathematically, but C's `%` is
                // undefined at TYPE_MIN % -1 (because TYPE_MIN / -1 is). Below 64 bits it is
                // computed in i64, where that case is an ordinary 0, and narrowed back — exact,
                // since |a % b| < |b|. At 64 bits there is no wider type and the op keeps the
                // obligation (vra_check_divzero).
                //
                // ★ ...but only where the divisor MAY be -1 (I.166). A literal divisor that is not
                // -1 (`y % 4`, `y % 400`) cannot meet the case, and the widening cost a 64-bit
                // magic multiply where C's own `y % 4` gets a 32-bit one (Documentation, timing the
                // Zune driver: the main reason its 105 instructions against C's 93).
                Expr *dv = R;
                bool dneg = false;
                while (dv && dv->kind == EXPR_UNARY && dv->as.unary_expr.op == TOKEN_MINUS) { dneg = !dneg; dv = dv->as.unary_expr.right; }
                bool lit_not_m1 = dv && dv->kind == EXPR_LITERAL && !dv->as.literal_expr.is_bool &&
                                  !(dneg && dv->as.literal_expr.value == 1) && dv->as.literal_expr.value != 0;
                if (op == IR_SREM && wrap == IR_WRAP_CHECK && ty && ty->kind==IRT_INT && !lit_not_m1 &&
                    ty->is_signed && ty->bits < 64 && x && y && x->type && y->type &&
                    x->type->kind==IRT_INT && y->type->kind==IRT_INT) {
                    IrType *w64 = ir_type_int(c->a, 64, true);
                    IrValue *xw = x, *yw = y;
                    if (x->type->bits < 64) { IrInstr *cx = ir_instr(c->f, IR_CAST, w64, 1); cx->operands[0] = x;
                        cx->aux.cast_kind = x->type->is_signed ? IR_CAST_SEXT : IR_CAST_ZEXT; ir_emit(c->cur, cx); xw = cx->result; }
                    if (y->type->bits < 64) { IrInstr *cy = ir_instr(c->f, IR_CAST, w64, 1); cy->operands[0] = y;
                        cy->aux.cast_kind = y->type->is_signed ? IR_CAST_SEXT : IR_CAST_ZEXT; ir_emit(c->cur, cy); yw = cy->result; }
                    IrValue *rw = ir_binop(c->f, c->cur, IR_SREM, xw, yw, w64);
                    IrInstr *ct = ir_instr(c->f, IR_CAST, ty, 1); ct->operands[0] = rw;
                    ct->aux.cast_kind = IR_CAST_TRUNC; ir_emit(c->cur, ct);
                    return ct->result;
                }
                IrValue *r = ir_binop(c->f,c->cur,op,x,y,ty);
                c->cur->instrs_tail->wrap = wrap;
                return r;
            }
            // an unhandled binary operator: a PURE computation over two known values —
            // unknown result, no memory effect.
            return ir_opaque_expr(c, ty, false, "unhandled-binop", x, y);
        }
        case EXPR_UNARY: {
            IrValue *x = ir_lower_expr(c, e->as.unary_expr.right);
            if (e->as.unary_expr.op == TOKEN_MINUS) { IrInstr *ins=ir_instr(c->f,IR_NEG,ty,1); ins->operands[0]=x; ir_emit(c->cur,ins); return ins->result; }
            // `!x` is LOGICAL not — `x == 0` — and `~x` is bitwise. Both lowered to IR_BNOT, which
            // the backend emits as `~`: on a C `_Bool` holding 1 that is -2, which is TRUE, so
            // `var b bool = true; if !b { … }` took the branch, and so did `!f()` and `!(x == 5)`.
            // A silent miscompile of every negated boolean, in the shipping compiler until
            // 2026-09-28 (the corpus's `!` uses happened to sit where the value did not matter).
            if (e->as.unary_expr.op == TOKEN_BANG && x && x->type)
                return ir_icmp(c->f, c->cur, IR_CMP_EQ, x, ir_const_int(c->f, c->cur, 0, x->type));
            IrInstr *ins=ir_instr(c->f,IR_BNOT,ty,1); ins->operands[0]=x; ir_emit(c->cur,ins); return ins->result;
        }
        case EXPR_INDEX: {
            Expr *idxe = e->as.index_expr.index;
            if (idxe && idxe->kind == EXPR_RANGE) {   // subslice: xs[lo..hi] → a slice value
                IrType *u64t  = ir_type_int(c->a,64,false);
                // A module constant table's slice is a view of its read-only static object, as
                // `T[i]` is: a slice taken from a per-use copy died with the frame, so returning
                // `T[0..2]` was E010. A write through the view is E009 (borrow.h).
                Expr *saved_tr = c->table_read;
                c->table_read = e->as.index_expr.target;
                IrValue *tv   = ir_lower_expr(c, e->as.index_expr.target);
                c->table_read = saved_tr;
                IrType  *selem= (ty && ty->elem) ? ty->elem : ir_type_int(c->a,8,false);
                bool src_slice= tv->type && tv->type->kind==IRT_SLICE;
                IrValue *srclen = src_slice ? ir_slice_len(c->f,c->cur,tv)
                    : (e->as.index_expr.target->type && e->as.index_expr.target->type->kind==TYPE_ARRAY
                        ? ir_const_int(c->f,c->cur, e->as.index_expr.target->type->array_len, u64t) : NULL);
                IrValue *data0= src_slice ? ir_slice_data(c->f,c->cur,tv,selem) : tv;
                IrValue *lo   = idxe->as.range_expr.start ? ir_lower_expr(c, idxe->as.range_expr.start)
                                                          : ir_const_int(c->f,c->cur,0,u64t);
                IrValue *hi   = idxe->as.range_expr.end   ? ir_lower_expr(c, idxe->as.range_expr.end)
                              : (srclen ? srclen : ir_const_int(c->f,c->cur,0,u64t));
                IrValue *nd   = ir_elem_ptr(c->f,c->cur, data0, lo, selem);
                IrValue *len  = ir_binop(c->f,c->cur, IR_SUB, hi, lo, u64t);
                if (idxe->as.range_expr.inclusive)
                    len = ir_binop(c->f,c->cur, IR_ADD, len, ir_const_int(c->f,c->cur,1,u64t), u64t);
                return ir_make_slice(c->f,c->cur, nd, len, selem);
            }
            Expr *saved_tr = c->table_read;
            c->table_read = e->as.index_expr.target;          // `T[i]` READS T
            IrValue *addr = ir_lower_addr(c, e);
            c->table_read = saved_tr;
            return ir_load(c->f, c->cur, addr, ty);
        }
        case EXPR_ARRAY_LITERAL: {
            // An array literal OUTSIDE a variable initialiser — `M([10,20,30,40], 4)`. It was
            // `unhandled-expr`, so the constructor got an OPAQUE null and the struct's array
            // field held garbage. There is no array VALUE in this model, so materialise it
            // into a slot and hand back the decayed base, exactly like an array local.
            if (ty && ty->kind==IRT_ARRAY) {
                IrValue *agg = ir_alloca_array(c->f, c->cur, ty);
                int k = 0;
                for (ExprList *el = e->as.array_literal_expr.elements; el; el = el->next, k++) {
                    IrValue *idx = ir_const_int(c->f, c->cur, k, ir_type_int(c->a,64,false));
                    IrValue *p   = ir_elem_ptr(c->f, c->cur, agg, idx, ty->elem);
                    Expr *x = el->expr;
                    irc_store(c, p, ir_coerce_repr(c, ir_lower_expr(c, x), p->type->elem, x));
                }
                ir_init_fact(c->f, c->cur, agg);
                return agg;
            }
            if (ty && ty->kind==IRT_VECTOR) {               // it landed in a vector (check_conversion, vz1)
                IrValue *v = ir_lower_vec_literal(c, e, ty);
                if (v) return v;
            }
            // Not an array-typed literal: fall to the same placeholder the
            // default case uses. A bare `break` here runs off the end of a non-void function —
            // the exact undefined behaviour `check_build_warnings.sh` exists for, and the
            // THIRD time this switch has grown that shape.
            return ir_opaque_expr(c, ty, true, "unhandled-expr", NULL, NULL);
        }
        case EXPR_MEMBER: {
            Id *m = e->as.member_expr.member;
            Expr *tgt = e->as.member_expr.target;
            Type *tst = tgt ? tgt->type : NULL;
            // `Shape.Point` — a payload-less variant. Checked before the field path because a
            // variant reference has no struct base at all (its target types as UNIT), which is
            // why these arrived at the field lookup and became the top `incomplete` cause.
            if (ty && ty->kind==IRT_SUM) {
                Decl *ed = (e->decl && e->decl->kind==DECL_ENUM) ? e->decl
                         : ir_find_enum_decl(c, tgt && tgt->kind==EXPR_IDENTIFIER
                                                 ? tgt->as.identifier_expr.id : NULL);
                if (!ed && ty->sname) { Id tn; tn.name = ty->sname->name; tn.length = ty->sname->length;
                                        ed = ir_find_enum_decl(c, &tn); }
                int k = ed ? ir_variant_index(ed, m, true) : -1;
                if (k >= 0) return ir_sum_new(c->f, c->cur, ty, k, NULL, 0);
            }
            // `.data` — the slice's base pointer. Only `.len` was handled, so every
            // `s.data` fell through to the struct-field path, failed to resolve (a slice is
            // not a struct) and became an OPAQUE unknown: `libc_printf("%s", greeting().data)`
            // printed "(null)". It is the idiom the whole C boundary is written in.
            // ...and a struct's field NAMED `data` or `len` is a field. Its type says so before anything is
            // lowered: asked of the lowered value, `mk().len` called mk to ask, and again to read.
            IrType *own_ty = NULL;
            bool a_field = tst && ir_field_index(ir_struct_of(ir_lower_type(c, tst)), m, &own_ty) >= 0;
            if (!a_field && m && m->length==4 && strncmp(m->name,"data",4)==0) {
                IrValue *sv = ir_lower_expr(c, tgt);
                if (sv && sv->type && sv->type->kind==IRT_SLICE)
                    return ir_slice_data(c->f, c->cur, sv,
                                         ty && ty->kind==IRT_PTR && ty->elem ? ty->elem : sv->type->elem);
                if (sv && sv->type && sv->type->kind==IRT_ARRAY) return sv;   // already a base
                // (fall through: a struct field literally named `data`)
            }
            if (!a_field && m && m->length==3 && strncmp(m->name,"len",3)==0) {
                Type *ust = sema_unwrap_type(tst);                    // an alias of an array type
                if (ust && ust->kind==TYPE_ARRAY && ust->array_len>=0)
                    return ir_const_int(c->f, c->cur, ust->array_len, ty);   // fixed array .len = N
                // otherwise decide by the LOWERED target's IR type — robust to untyped
                // refinement/size exprs (e.g. `src.len - 1` in `i32[src.len - 1]`).
                IrValue *s = ir_lower_expr(c, tgt);
                if (s && s->type && s->type->kind==IRT_SLICE) return ir_slice_len(c->f, c->cur, s);
                if (s && s->type && s->type->kind==IRT_ARRAY)
                    return ir_const_int(c->f, c->cur, s->type->array_len, ty);
                // (fall through: a struct field literally named `len`)
            }
            // ── `s.Variant.field` — reading a payload OUTSIDE a `case` arm ──────────────────
            // The inner member names a VARIANT, not a field, so `ir_field_index` on the sum
            // returned -1 and the whole expression became `opaque.unchecked` — honest, and
            // useless: the value was never computed, and the new backend emitted a program
            // that printed 0 where the old one printed 10 (`emit_gate`'s `unsafe_adt_pass`).
            //
            // Everything needed already existed — `ir_sum_payload`, the `aux.sum` addressing,
            // the backend's case for it — used only from the `case`-arm path. The only missing
            // piece was this SOURCE FORM. Discrimination is the programmer's responsibility
            // here (the language requires `unsafe` for exactly that reason, and IR_SUM_PAYLOAD
            // is well-defined only where the tag is known), so lowering states the projection
            // and adds no check of its own.
            if (tgt && tgt->kind == EXPR_MEMBER) {
                Expr *sumex = tgt->as.member_expr.target;
                IrType *sumty = sumex ? ir_struct_of(ir_lower_type(c, sumex->type)) : NULL;
                if (sumty && sumty->kind == IRT_SUM) {
                    Id *vn = tgt->as.member_expr.member;
                    int k = -1;
                    for (int q = 0; q < sumty->n_fields; q++) {
                        IrName *n2 = sumty->field_names[q];
                        if (n2 && vn && n2->length == vn->length
                            && memcmp(n2->name, vn->name, (size_t)vn->length) == 0) { k = q; break; }
                    }
                    if (k >= 0) {
                        IrType *pl = sumty->fields[k];
                        int fj = -1; IrType *pfty = NULL;
                        if (pl && pl->kind == IRT_STRUCT)
                            for (int q = 0; q < pl->n_fields; q++) {
                                IrName *n3 = pl->field_names[q];
                                if (n3 && m && n3->length == m->length
                                    && memcmp(n3->name, m->name, (size_t)m->length) == 0) {
                                    fj = q; pfty = pl->fields[q]; break; }
                            }
                        if (fj >= 0) {
                            IrValue *sv = ir_lower_expr(c, sumex);
                            IrValue *pv = ir_sum_payload(c->f, c->cur, sv, k, fj, pfty ? pfty : ty);
                            // the variant is the programmer's word: waived (ir_waivable, uw1)
                            c->cur->instrs_tail->unchecked = c->unsafe;
                            return pv;
                        }
                    }
                }
            }
            // struct field read: load through the field address
            IrType *sty = ir_struct_of(ir_lower_type(c, tst));
            IrType *fty = NULL;
            int fidx = ir_field_index(sty, m, &fty);
            if (fidx >= 0) {
                IrValue *addr = ir_lower_addr(c, e);
                // The struct it was found in: lowering tgt again would name another place, if finding one acts.
                IrInstr *fp = ir_def_in_block(c->cur, addr);
                IrValue *own = e == c->once_place ? c->once_base : fp && fp->op == IR_FIELD_PTR ? fp->operands[0] : NULL;
                // An ARRAY field READS as its decayed base, not as a load of the whole array —
                // there is no array VALUE in this model, and indexing one produced C that
                // subscripted a pointer read out of the array's own bytes.
                if (fty && fty->kind==IRT_ARRAY && addr && addr->type
                    && addr->type->kind==IRT_ARRAY) return addr;
                IrValue *v = ir_load(c->f, c->cur, addr, fty ? fty : ty);
                ir_field_len_bound_fact(c, sty, fidx, v, false);      // a slice's length bound, consumed
                // ...and a RELATIONAL field invariant, consumed the same way.
                { IrFieldRel *rels = NULL;
                  int nr = (v->type && v->type->kind==IRT_INT) ? ir_field_relations(c, sty, fidx, &rels) : 0;
                  IrValue *base = nr ? own : NULL;
                  for (int q = 0; base && q < nr; q++) {
                      IrValue *rv = ir_field_rel_rhs_at(c, base, sty, &rels[q], v->type);
                      if (rv) ir_assume_field(c, ir_icmp(c->f, c->cur, rels[q].cmp, v, rv));
                  } }
                return v;
            }
            // a field we could not resolve: a READ of unknown storage, no write.
            return ir_opaque_expr(c, ty, false, "unresolved-member", NULL, NULL);
        }
        case EXPR_CALL: {
            Decl *callee = e->as.call_expr.callee ? e->as.call_expr.callee->decl : NULL;
            // an INDIRECT call (through a fn-pointer VARIABLE) has a non-function callee decl:
            // null it so we don't read `.function_decl` off a variable_decl (a wrong-union
            // crash). A DECL_STRUCT callee is a constructor, handled just below — leave it.
            // A call through a fn-pointer VARIABLE names no function. It used to null the
            // callee decl and then fall back to the identifier's name, so the emitted C called
            // a function that does not exist; the analyses, meanwhile, resolved that name to
            // nothing and silently treated the call as unknown — right answer, wrong reason.
            // Detected from the callee's TYPE, not its decl: a local fn-pointer has no decl
            // attached at the call site, so keying on DECL_VARIABLE missed every real case.
            Expr *cx = e->as.call_expr.callee;
            // A NAME bound to a function is a direct call whatever its type says: its type is the
            // return type, a function pointer for `pick() *func(i32) i32`, which made `pick()` an
            // indirect call through a value of the wrong type. A callee that is itself a call,
            // `pick()(5)`, has a function pointer as its value and stays indirect.
            bool names_fn = cx && cx->kind == EXPR_IDENTIFIER && callee &&
                            (callee->kind == DECL_FUNCTION || callee->kind == DECL_EXTERN_FUNCTION);
            bool indirect = !names_fn &&
                            ((callee && callee->kind==DECL_VARIABLE)
                             || (cx && cx->type && cx->type->kind==TYPE_FUNC));
            if (indirect) callee = NULL;
            int n=0; for (ExprList *a=e->as.call_expr.args; a; a=a->next) n++;
            // Named arguments (nc1): sema placed each at its field, keeping where it was written.
            // They are evaluated in the written order; one left unplaced is a front-end slip.
            ExprList **nc_at = NULL; int *nc_k = NULL;
            for (ExprList *a=e->as.call_expr.args; a; a=a->next) if (a->name) {
                if (!nc_at) {
                    nc_at = arena_push_many_aligned(c->a, ExprList*, n); nc_k = arena_push_many_aligned(c->a, int, n);
                    for (int w=0; w<n; w++) nc_at[w] = NULL;
                }
                if (a->order < 0 || a->order >= n) {
                    fprintf(stderr, "internal error: the named argument '%.*s' was not placed at its field\n",
                            (int)a->name->length, a->name->name);
                    exit(70);
                }
            }
            if (nc_at) {
                int k=0; for (ExprList *a=e->as.call_expr.args; a; a=a->next, k++) {
                    if (!a->name || nc_at[a->order]) {
                        fprintf(stderr, "internal error: a construction mixes placed and unplaced arguments\n");
                        exit(70);
                    }
                    nc_at[a->order] = a; nc_k[a->order] = k;
                }
            }
            // `Point(1, 2)` is struct construction, not a call: build a struct value
            // from the positional field args (in declaration order).
            if (callee && callee->kind == DECL_STRUCT && ty && ty->kind==IRT_STRUCT) {
                IrValue **fs = arena_push_many_aligned(c->a, IrValue*, n>0?n:1);
                // Each argument takes its FIELD's representation. This was the one boundary
                // ir_coerce_repr was written for and never applied at: `W(buf, 7)` with `buf
                // u8[4]` and `s u8[]` built `(W){ buf, 7 }`, and C's brace elision filled
                // s.data = buf, s.len = 7, k = 0 — every later field shifted by one word, in
                // an accepted program. The call path decays an array; this path passed the
                // pointer through.
                IrArgAt *at = arena_push_many_aligned(c->a, IrArgAt, n + 1);
                if (nc_at) {
                    for (int w=0; w<n; w++) { int k = nc_k[w]; ExprList *a = nc_at[w];
                        at[w] = (IrArgAt){ c->cur, c->cur->instrs_tail, false };
                        fs[k] = ir_coerce_repr(c, ir_lower_expr(c, a->expr),
                                               k < ty->n_fields ? ty->fields[k] : NULL, a->expr); }
                } else {
                int k=0; for (ExprList *a=e->as.call_expr.args; a; a=a->next,k++) {
                    at[k] = (IrArgAt){ c->cur, c->cur->instrs_tail, false };
                    fs[k] = ir_coerce_repr(c, ir_lower_expr(c, a->expr),
                                           k < ty->n_fields ? ty->fields[k] : NULL, a->expr);
                }
                }
                IrBlock *aend = c->cur;
                // ...and so is a slice field's length bound.
                for (int fi=0; fi<n && fi<ty->n_fields; fi++) ir_field_len_bound_fact(c, ty, fi, fs[fi], true);
                // A RELATIONAL field invariant is established here too, from the operands.
                for (int fi=0; fi<n && fi<ty->n_fields; fi++) {
                    IrFieldRel *rels = NULL;
                    int nr = ir_field_relations(c, ty, fi, &rels);
                    for (int q = 0; q < nr; q++) {
                        int oj = rels[q].other;
                        if (oj >= n || !fs[fi] || !fs[oj]) continue;
                        IrValue *rv = ir_field_rel_rhs(c, fs[oj], ty->fields[oj], rels[q].is_len, fs[fi]->type);
                        if (rv) ir_assert_coded(c->f, c->cur, ir_icmp(c->f, c->cur, rels[q].cmp, fs[fi], rv), 121);
                    }
                }
                IrValue *made = ir_struct_new(c->f, c->cur, ty, fs, n);
                for (int w=0; w<n; w++) ir_lend_operand(c, at, w, n, fs[nc_at ? nc_k[w] : w], c->cur->instrs_tail, aend);
                return made;
            }
            // `Shape.Circle(10)` is VARIANT construction, not a call. The callee decl is the
            // ENUM (sema resolves the member to its owning type), so the variant comes from
            // the member name.
            if (callee && callee->kind == DECL_ENUM && ty && ty->kind==IRT_SUM) {
                int k = ir_variant_index(callee, ir_variant_name_of(e->as.call_expr.callee), true);
                if (k >= 0) {
                    IrValue **fs = arena_push_many_aligned(c->a, IrValue*, n>0?n:1);
                    // the variant's payload types: an IRT_STRUCT for a multi-field payload,
                    // the field type itself for a single one (see IRT_SUM's layout in ir.h)
                    IrType *pay = (k < ty->n_fields) ? ty->fields[k] : NULL;
                    IrArgAt *at = arena_push_many_aligned(c->a, IrArgAt, n + 1);
                    for (int w=0; w<n; w++) if (nc_at) {
                        at[w] = (IrArgAt){ c->cur, c->cur->instrs_tail, false };
                        fs[nc_k[w]] = ir_lower_expr(c, nc_at[w]->expr);  // as written
                    }
                    IrBlock *aend = c->cur;
                    int j=0; for (ExprList *a=e->as.call_expr.args; a; a=a->next,j++) {
                        if (!nc_at) {
                            at[j] = (IrArgAt){ c->cur, c->cur->instrs_tail, false };
                            fs[j] = ir_lower_expr(c, a->expr); aend = c->cur;
                        }
                        IrType *want = NULL;
                        if (pay && pay->kind==IRT_STRUCT && j < pay->n_fields) want = pay->fields[j];
                        else if (pay && n==1) want = pay;
                        fs[j] = ir_coerce_repr(c, fs[j], want, a->expr);
                    }
                    IrValue *made = ir_sum_new(c->f, c->cur, ty, k, fs, n);
                    for (int w=0; w<n; w++) ir_lend_operand(c, at, w, n, fs[nc_at ? nc_k[w] : w], c->cur->instrs_tail, aend);
                    return made;
                }
            }
            IrValue *fnv = indirect ? ir_lower_expr(c, e->as.call_expr.callee) : NULL;
            // What a call PRODUCES is the callee's signature, not the call site's inferred
            // type. Reading only the latter lost the result of every INFERRED generic call:
            // monomorphization rewrites `map(s, triple)` to name the instance but leaves the
            // expression's own type unresolved, so the call was emitted with no result and a
            // `const 0` placeholder took its place — `Option_i32 = int32_t` in the C. The
            // callee is the authority; the expression type is the fallback for a callee we
            // cannot resolve (indirect calls, declless builtins).
            IrType *cret = NULL;
            if (callee && (callee->kind==DECL_FUNCTION
                        || callee->kind==DECL_EXTERN_FUNCTION))
                cret = ir_lower_borrow_binding_type(c, callee->as.function_decl.return_type);
            IrType *rty = ((e->type && e->type->kind!=TYPE_SIMPLE) || (ty->kind!=IRT_UNIT)) ? ty
                        : (cret && cret->kind!=IRT_UNIT ? cret : NULL);
            // A call to a function returning a BORROW yields a pointer, and the generic
            // expression type above does not know that — `ty` came from ir_lower_type, which
            // deliberately does not apply the borrow rule. Prefer the callee's binding type
            // whenever it says pointer: that is the signature speaking, and the signature is
            // what the callee will actually return.
            if (cret && cret->kind==IRT_PTR && (!rty || rty->kind!=IRT_PTR)) rty = cret;
            IrInstr *ins = ir_instr(c->f, IR_CALL, rty, indirect ? n + 1 : n);
            Id *cnm = callee ? callee->as.function_decl.name : NULL;   // intern the callee name
            if (!indirect && !cnm && e->as.call_expr.callee && e->as.call_expr.callee->kind==EXPR_IDENTIFIER)
                cnm = e->as.call_expr.callee->as.identifier_expr.id;   // declless builtin (e.g. `panic`)
            // ★ THE CALL SITE MUST NAME THE CALLEE THE SAME WAY THE DEFINITION DOES, or every
            // lookup misses — and a MISS is worse than a wrong hit here, because an
            // unattributable call is treated as opaque and the analyses fall back to the worst
            // case. `callee` is the resolved Decl, so its `defining_module` is the right one
            // even for a qualified call across modules, which is the whole point of D-54.
            //
            // The declless-builtin fallback (`panic`) has no Decl and no module: it qualifies
            // to itself, which matches how it is DEFINED — the emitter writes it into the
            // preamble under the bare name.
            ins->aux.callee = (!indirect && cnm) ? ir_qualified_name(c->a, callee, cnm) : NULL;
            if (indirect) ins->operands[0] = fnv;
            DeclList *pp = callee ? callee->as.function_decl.params : NULL;
            int i=0;
            if (indirect) i = 1;                       // operand 0 is the callee value
            TypeList *ap0 = NULL, *ap = NULL;                       // ...and the arrow's parameters are its
            if (indirect) {
                Expr *ce = e->as.call_expr.callee;
                Type *ct = ce ? ce->type : NULL;
                if ((!ct || ct->kind != TYPE_FUNC) && ce && ce->decl && ce->decl->kind == DECL_VARIABLE)
                    ct = ce->decl->as.variable_decl.type;
                while (ct && ct->kind == TYPE_COMPTIME) ct = ct->element_type;
                ct = resolve_type_alias(ct);
                if (ct && ct->kind == TYPE_FUNC) ap = ap0 = ct->func_params;
            }
            IrArgAt *at = arena_push_many_aligned(c->a, IrArgAt, n + 2);
            for (ExprList *a=e->as.call_expr.args; a; a=a->next,i++) {
                at[i] = (IrArgAt){ c->cur, c->cur->instrs_tail, false };
                { int k = indirect ? i - 1 : i;          // which parameter this argument binds
                  if (a->expr && a->expr->ro_root && k >= 0 && k < 64) ins->ro_args |= (uint64_t)1 << k; }
                // ── A SHARED BORROW OF AN AGGREGATE IS PASSED BY ADDRESS ────────────────
                // The callee's parameter is a pointer (see the param loop and
                // `ir_shared_agg_by_address`), so the argument has to be one. Taken BEFORE
                // lowering the expression as a value, because `ir_lower_addr` handles the
                // rvalue case itself — `f(mk())` materialises the temporary into a slot and
                // addresses that, which is the ordinary C rule for a temporary's lifetime.
                //
                // Through a function pointer the arrow's parameter says it (ir_param_type).
                // a destructuring parameter (`peek({a, b} Two)`) is a parameter of its type too
                Type *pdt = indirect ? (ap ? ap->type : NULL)
                          : !pp || !pp->decl ? NULL
                          : pp->decl->kind==DECL_VARIABLE ? pp->decl->as.variable_decl.type
                          : pp->decl->kind==DECL_DESTRUCT ? pp->decl->as.destruct_decl.type : NULL;
                if (ap) ap = ap->next;
                at[i].shared = pdt && pdt->mode == MODE_SHARED;
                if (pdt) {
                    IrType *plt = ir_lower_type(c, pdt);
                    // An EXTERN keeps C's convention: its parameter is the struct itself (its declaration is
                    // lowered so), and the argument is the value, loaded below. Given the address, the C
                    // called `take_p(P)` with a `P *` and gcc refused it.
                    bool ext = !indirect && callee && callee->kind == DECL_EXTERN_FUNCTION;
                    if (!ext && ir_shared_agg_by_address(plt, pdt) && a->expr) {
                        // ★ ONLY A PLACE HAS AN ADDRESS. `name(Color.Green)` passes an RVALUE —
                        // a freshly constructed sum — and `ir_lower_addr` answers a
                        // non-addressable expression with an OPAQUE pointer, which is honest
                        // and fatal: three programs segfaulted on a pointer nothing had ever
                        // pointed anywhere. A variant reference is an `EXPR_MEMBER` like a
                        // field access and has to be told apart by its DECL, not its shape.
                        //
                        // Anything that is not a place is materialised into a slot and the
                        // slot's address is passed — the ordinary C rule for a temporary's
                        // lifetime, and exactly what the parameter loop does for a by-value
                        // struct. It costs the copy this change exists to remove, but only
                        // where the value had to be built anyway.
                        Expr *ax = a->expr;
                        bool is_variant = (ax->kind==EXPR_MEMBER && ax->decl
                                           && ax->decl->kind==DECL_ENUM);
                        bool place = !is_variant &&
                                     (ax->kind==EXPR_IDENTIFIER || ax->kind==EXPR_DEREF
                                      || ax->kind==EXPR_INDEX   || ax->kind==EXPR_MEMBER);
                        IrValue *addr = NULL;
                        if (place) {
                            addr = ir_lower_addr(c, ax);
                            if (!addr || !addr->type || addr->type->kind!=IRT_PTR) addr = NULL;
                        }
                        if (!addr) {                       // an rvalue: give it storage
                            IrValue *tv = ir_lower_expr(c, ax);
                            if (tv && tv->type && (tv->type->kind==IRT_STRUCT || tv->type->kind==IRT_SUM)) {
                                IrValue *slot = ir_alloca(c->f, c->cur, tv->type);
                                ir_store(c->f, c->cur, slot, tv);
                                addr = slot;
                            } else {
                                ins->operands[i] = tv;      // not an aggregate after all
                                if (pp) pp = pp->next;
                                continue;
                            }
                        }
                        ins->operands[i] = addr;
                        if (pp) pp = pp->next;
                        continue;
                    }
                }
                IrValue *av = ir_lower_expr(c, a->expr);
                // a fixed array decays to a slice where the callee expects one, and a slice to its
                // data pointer where a `*T` is declared (`libc_printf("x")`) — ir_coerce_repr,
                // the relation every boundary shares.
                if (pp && pp->decl && pp->decl->kind==DECL_VARIABLE) {
                    IrType *ptype = ir_lower_type(c, pp->decl->as.variable_decl.type);
                    av = ir_coerce_repr(c, av, ptype, a->expr);
                } else if (indirect && fnv->type && fnv->type->kind == IRT_FUNC && i - 1 < fnv->type->n_fields)
                    // Through a function pointer the ARROW says what the parameter is (fa2): with no
                    // declaration to read, a fixed array went to a `T[]` parameter as its base
                    // pointer, and the callee read a slice's length and data out of it.
                    av = ir_coerce_repr(c, av, fnv->type->fields[i - 1], a->expr);
                ins->operands[i] = av;
                if (pp) pp = pp->next;
            }
            // An argument lent as shared is TAKEN here, before the ones after it are evaluated: stated where one
            // of those calls something, for the borrow check (`two(b, bump(var b) +% 0)` read the changed b).
            for (int k = indirect ? 1 : 0; k + 1 < i; k++) if (at[k].shared) ir_lend_operand(c, at, k, i, ins->operands[k], ins, c->cur);
            ir_lower_call_requires(c, callee, ins);   // contracts: prove the callee's scalar preconditions
            ir_lower_call_slice_len_requires(c, callee, ins);  // …and its sized-slice length preconditions
            if (!indirect)                                     // …and its constant-length arrays
                ir_lower_call_fixed_len_requires(c, callee, ins, e->as.call_expr.args);
            else if (ap0) {                                    // operand 0 is the pointer
                int k = 1;
                TypeList *q = ap0;
                for (ExprList *x = e->as.call_expr.args; x && q; x = x->next, q = q->next, k++)
                    ir_lower_fixed_len_arg(c, ins, k, q->type, x->expr);
            }
            Expr **ct_oe; IrValue **ct_ov;                     // `requires`/`ensures` (spec 12)
            int ct_n = indirect ? 0 : ir_ct_call_pre(c, callee, ins, &ct_oe, &ct_ov);
            ir_emit(c->cur, ins);
            if (!indirect) ir_ct_call_post(c, callee, ins, ct_oe, ct_ov, ct_n);
            if (ins->result) ir_lower_return_ensures(c, callee, ins->result, ins);  // contracts: learn the ensures
            return ins->result ? ins->result : ir_const_int(c->f,c->cur,0,ir_type_int(c->a,32,true));
        }
        case EXPR_CAST: {
            IrValue *x = ir_lower_expr(c, e->as.cast_expr.expr);
            IrType  *dt = ir_lower_type(c, e->as.cast_expr.target_type);
            // `as|` into a refined type clamps at the base's width, then to the refinement (rf1)
            IrType  *refined = e->as.cast_expr.kind == CAST_SATURATING && dt && dt->kind == IRT_INT && dt->has_refine ? dt : NULL;
            if (refined) { IrType *bt = ir_type_new(c->a, IRT_INT); *bt = *dt; bt->has_refine = bt->has_ne = false; dt = bt; }
            // `x as R` out of anything that is no integer, a float (ff1) or an address: into the base type, then into R, which owes both ends and the
            // excluded value as an integer's cast does. The conversion's own proof never spoke of the latter.
            IrType  *landing = NULL;
            if (x && x->type && x->type->kind != IRT_INT && x->type->kind != IRT_BOOL && ir_unrefined(c, dt) != dt) { landing = dt; dt = ir_unrefined(c, dt); }
            if (x && x->type && dt && x->type->kind == IRT_SLICE && dt->kind == IRT_SLICE && x->type->linear && !dt->linear) {
                Expr *ce = e->as.cast_expr.expr;
                if (ce && (ce->kind == EXPR_IDENTIFIER || ce->kind == EXPR_MEMBER || ce->kind == EXPR_INDEX)) {
                    IrType *u64t = ir_type_int(c->a, 64, false);         // the shape of a part, `s[0..s.len]`
                    IrValue *n = ir_slice_len(c->f, c->cur, x), *d = ir_slice_data(c->f, c->cur, x, dt->elem);
                    IrValue *z = ir_const_int(c->f, c->cur, 0, u64t);
                    IrValue *len = ir_binop(c->f, c->cur, IR_SUB, n, z, u64t);          // first: C leaves the order of arguments open
                    IrValue *v = ir_make_slice(c->f, c->cur, ir_elem_ptr(c->f, c->cur, d, z, dt->elem), len, dt->elem);
                    v->type = dt;
                    return v;
                }
            }
            IrInstr *ins = ir_instr(c->f, IR_CAST, dt, 1);
            ins->operands[0]=x; ins->source_as = true;
            // ★ The cast KIND, from the types and the tier — every source-level `as` used to
            // be labelled BITCAST regardless.
            //
            // Two things went wrong with one label. The narrowing obligation fires only on
            // IR_CAST_TRUNC, so `500 as u8` silently produced 244 — while
            // spec/chapters/08-expressions.tex says of the proven tier: "narrows only if VRA
            // proves it fits, else E086". The compiler was not implementing its own
            // specification, and the whole promise of the language is that a narrowing
            // cannot silently lose information. And in the other direction a widening was
            // labelled BITCAST too, so nothing downstream could tell that it preserves its
            // operand's value (see vra_range, which now decides that from the types).
            //
            // Only the PROVEN tier owes the obligation. `as%` truncates modularly and `as|`
            // clamps: both are total, and asking them to prove they fit would be asking them
            // to prove they are unnecessary.
            //
            // ★ THE TIER TRAVELS ON THE CAST'S WRAP MODE, and the kind is only the widths. The
            // tier used to survive as nothing but "not TRUNC", so nothing downstream could tell
            // the policies apart: `as|` was emitted as the plain C conversion and did not clamp
            // (300 as| u8 was 44), `as%` to an odd width did not wrap (300 as% u4 was 44), and
            // the range analysis copied the SOURCE value through all three. And the PROVEN tier
            // owed its obligation only when the width shrank, so a signedness change —
            // `4294967295 as i32`, `u8 200 as i8` — reinterpreted silently, though spec 07 makes
            // it a narrowing like any other. The obligation now follows the VALUES (any cast that
            // may lose one, vra_check_narrow), not the kind.
            IrType *st = x ? x->type : NULL;
            CastKind tier = e->as.cast_expr.kind;
            if (st && dt && st->kind==IRT_INT && dt->kind==IRT_INT) {
                if (st->bits > dt->bits)      ins->aux.cast_kind = IR_CAST_TRUNC;
                else if (st->bits < dt->bits) ins->aux.cast_kind = st->is_signed ? IR_CAST_SEXT : IR_CAST_ZEXT;
                else                          ins->aux.cast_kind = IR_CAST_BITCAST;   // same width
                ins->wrap = tier == CAST_WRAPPING   ? IR_WRAP_MODULAR
                          : tier == CAST_SATURATING ? IR_WRAP_SATURATE : IR_WRAP_CHECK;
            } else if (st && dt && st->kind==IRT_FLOAT && dt->kind==IRT_INT) {
                // ★ OUT OF A FLOAT, the tier travels too (I.157). It was dropped, as it was for the
                // integers once: `bh as| i16` emitted the plain C conversion, undefined for a
                // value past 32767, like `bh as i16`. `as` owes the proof, `as|` clamps (a NaN
                // is 0); `as%` from a float is refused before here.
                ins->aux.cast_kind = IR_CAST_FTOI;
                ins->wrap = tier == CAST_SATURATING ? IR_WRAP_SATURATE : IR_WRAP_CHECK;
            } else if (st && dt && st->kind==IRT_INT && dt->kind==IRT_FLOAT) {
                ins->aux.cast_kind = IR_CAST_ITOF;
            } else {
                ins->aux.cast_kind = IR_CAST_BITCAST;
            }
            ir_emit(c->cur,ins);
            if (landing) {
                IrInstr *in2 = ir_instr(c->f, IR_CAST, landing, 1);
                in2->operands[0] = ins->result; in2->source_as = true; in2->aux.cast_kind = IR_CAST_BITCAST;
                ir_emit(c->cur, in2);
                return in2->result;
            }
            return refined ? ir_clamp_refined(c, ins->result, refined) : ins->result;
        }
        case EXPR_MOVE: {                               // `mov x`: read the value, then INVALIDATE
            Expr *src = e->as.move_expr.expr;            // the source PLACE (linearity)
            IrValue *v = ir_lower_expr(c, src);
            if (src && src->kind==EXPR_IDENTIFIER) {
                IrLocal *l = ir_env_find(c, src->as.identifier_expr.id);
                // `mov r` on a REFERENCE BINDING moves what r refers to — the consume must name
                // that place, not r's slot. Naming the slot marked the binding "moved" while the
                // owner stayed live, so `var r = var t.a; rfree(mov r); split(mov t)` freed t.a
                // twice. (The linearity pass then refuses the move itself: r is a borrow, E020.)
                IrType *rp = ir_ref_binding_ptr(l);
                if (rp) ir_consume(c->f, c->cur, ir_load(c->f, c->cur, l->slot, rp));
                else if (l && l->slot) ir_consume(c->f, c->cur, l->slot);   // slot is now moved-from
            } else if (src && (src->kind==EXPR_MEMBER || src->kind==EXPR_INDEX)) {
                // `mov r.handle` consumes a FIELD, and emitting nothing for it lost the fact
                // entirely — the struct then looked unconsumed at every return. A move
                // consumes the PLACE it names, whatever its depth; the place lattice is what
                // relates `r.handle` back to `r` (per-field linear state, design §2).
                IrValue *a = ir_lower_addr(c, src);
                if (a) ir_consume(c->f, c->cur, a);
            }
            return v;
        }
        case EXPR_MUT: {                                // `var lv`: a mutable borrow
            Expr *inner = e->as.mut_expr.expr;
            IrType *it = inner ? ir_lower_type(c, inner->type) : NULL;
            // A local that is already a borrow (`var r = var p.x`, `var r = pick(var a, var b)`)
            // holds the pointer; `use_ref(var r)` passes it, not the address of r's slot.
            // ir_lower_addr does that for every reference binding (ir_ref_binding_ptr).
            // a COPIED type (struct or scalar) must travel as its ADDRESS or the callee's
            // writes are lost; a slice/array/ptr already shares its data, so pass the value.
            if (ir_mut_by_address(it)) return ir_lower_addr(c, inner);
            return ir_lower_expr(c, inner);
        }
        case EXPR_ADDR:                                 // &lvalue
            // ★ `&` OF AN ARRAY IS A POINTER TO THE ARRAY (ad1). An array expression lowers to the address of its
            // first element, so that is the address, and the cast says what it points to. It was stored as it
            // was, a `*u8` in a `*u8[5]` slot, or, for a field, an array where a pointer goes: `(*p)[1]` through
            // `p = &s.v` read another place.
            // Of a PLACE: a temporary has no address to keep (E100, below).
            if (ty && ty->kind == IRT_PTR && ty->elem && ty->elem->kind == IRT_ARRAY && e->as.addr_expr.expr &&
                (e->as.addr_expr.expr->kind == EXPR_IDENTIFIER || e->as.addr_expr.expr->kind == EXPR_MEMBER ||
                 e->as.addr_expr.expr->kind == EXPR_INDEX || e->as.addr_expr.expr->kind == EXPR_DEREF))
                return ir_ptr_as(c, ir_lower_expr(c, e->as.addr_expr.expr), ty);
            return ir_lower_addr(c, e->as.addr_expr.expr);
        case EXPR_DEREF: {                              // *ptr
            IrValue *p = e == c->once_place ? c->once_addr : ir_lower_expr(c, e->as.deref_expr.expr);
            if (ty && ty->kind == IRT_ARRAY && ty->elem && p && p->type && p->type->kind == IRT_PTR &&
                p->type->elem && p->type->elem->kind == IRT_ARRAY) {       // the array: its first element's address
                IrType *et = ir_type_new(c->a, IRT_PTR); *et = *p->type; et->elem = ty->elem;
                return ir_ptr_as(c, p, et);
            }
            return ir_load(c->f, c->cur, p, ty);
        }
        case EXPR_BUILTIN: {
            // The SCALAR bit intrinsics are ordinary integer ops; the SIMD ones (@load/@store/
            // @splat/@movemask/@shuffle) lower below, on IRT_VECTOR.
            BuiltinKind bk = e->as.builtin_expr.builtin_kind;
            if (bk==BUILTIN_CTZ || bk==BUILTIN_CLZ || bk==BUILTIN_POPCOUNT) {
                IrValue *x = ir_lower_expr(c, e->as.builtin_expr.arg);
                IrOp op = bk==BUILTIN_CTZ ? IR_CTZ : bk==BUILTIN_CLZ ? IR_CLZ : IR_POPCOUNT;
                return ir_bitcount(c->f, c->cur, op, x, ty && ty->kind==IRT_INT ? ty
                                                       : ir_type_int(c->a,32,false));
            }
            // `@likely(x)` / `@unlikely(x)` are branch HINTS with the value of their
            // argument — semantically the identity, so lowering them away is faithful. As a
            // branch's condition they mark the branch instead (ir_lower_cond_br, bh1).
            if (bk==BUILTIN_LIKELY || bk==BUILTIN_UNLIKELY)
                return ir_lower_expr(c, e->as.builtin_expr.arg);
            if (bk==BUILTIN_SIZEOF || bk==BUILTIN_ALIGNOF) {
                IrType *qt = ir_lower_type(c, e->as.builtin_expr.vec_type);
                if (!qt || qt->kind == IRT_UNIT)
                    return ir_opaque_expr(c, ty, false, "sizeof-of-unknown-type", NULL, NULL);
                return ir_sizeof(c->f, c->cur, qt, bk==BUILTIN_ALIGNOF);
            }
            // Fall through to the same placeholder the default case uses. A bare `break`
            // here exited the switch and ran off the end of a non-void function — undefined
            // behaviour that returned a garbage IrValue*, which the VRA then dereferenced
            // (a segfault on any @movemask/@load/@store/@shuffle program). gcc DID warn
            // ("control reaches end of non-void function"); the build output was being
            // grepped for `error` only.
            // SIMD, now that IRT_VECTOR exists. @load and @store are ordinary memory
            // accesses that happen to be WIDE — which is the whole point of recording the
            // width on the element pointer: the bounds obligation for a 32-lane load at `i`
            // is `i + 32 <= len`, and stating it that way means the existing numeric analysis
            // proves or refuses it with no SIMD-specific reasoning at all.
            if (bk==BUILTIN_LOAD || bk==BUILTIN_STORE) {
                Type *vt = e->as.builtin_expr.vec_type;
                IrType *vecty = (bk==BUILTIN_LOAD) ? ir_lower_type(c, vt) : NULL;
                IrValue *basev = ir_lower_expr(c, e->as.builtin_expr.arg);
                IrValue *offv  = e->as.builtin_expr.arg2 ? ir_lower_expr(c, e->as.builtin_expr.arg2)
                                                         : ir_const_int(c->f,c->cur,0,ir_type_int(c->a,64,false));
                IrValue *val = NULL;
                if (bk==BUILTIN_STORE) {
                    val = e->as.builtin_expr.arg3 ? ir_lower_expr(c, e->as.builtin_expr.arg3) : NULL;
                    vecty = val ? val->type : NULL;
                }
                if (vecty && vecty->kind==IRT_VECTOR && basev) {
                    IrType *lane = vecty->elem ? vecty->elem : ir_type_int(c->a,8,false);
                    // The element pointer is typed with the BUFFER's element, which sema has made
                    // the lane's type (one lane per element); it was the lane, `*u32` into a `u8`
                    // array. The lane stays where the buffer's type does not say (a `*void`).
                    {
                        IrType *bty = basev->type, *bel = NULL;
                        if (bty && (bty->kind == IRT_SLICE || bty->kind == IRT_ARRAY)) bel = bty->elem;
                        else if (bty && bty->kind == IRT_PTR)
                            bel = (bty->elem && bty->elem->kind == IRT_ARRAY) ? bty->elem->elem : bty->elem;
                        if (bel && bel->kind == lane->kind) lane = bel;
                    }
                    if (basev->type && basev->type->kind==IRT_SLICE)
                        basev = ir_slice_data(c->f, c->cur, basev, lane);
                    IrValue *p = ir_elem_ptr_wide(c->f, c->cur, basev, offv, lane, (int)vecty->array_len);
                    p->line = e->line; p->col = e->col;
                    if (bk==BUILTIN_LOAD) return ir_load(c->f, c->cur, p, vecty);
                    if (val) ir_store(c->f, c->cur, p, val);
                    return ir_const_int(c->f, c->cur, 0, ir_type_int(c->a,32,true));
                }
            }
            if (bk==BUILTIN_SPLAT) {
                IrType *vecty = ir_lower_type(c, e->as.builtin_expr.vec_type);
                IrValue *x = e->as.builtin_expr.arg ? ir_lower_expr(c, e->as.builtin_expr.arg) : NULL;
                if (vecty && vecty->kind==IRT_VECTOR && x) {
                    x = ir_lane_as(c, x, vecty->elem, e->as.builtin_expr.arg);       // uw1e
                    int n = (int)vecty->array_len;
                    IrValue **lanes = arena_push_many_aligned(c->a, IrValue*, n > 0 ? n : 1);
                    for (int k=0;k<n;k++) lanes[k] = x;      // every lane is the same value
                    return ir_struct_new(c->f, c->cur, vecty, lanes, n);
                }
            }
            if (bk==BUILTIN_MOVEMASK) {
                IrValue *v = e->as.builtin_expr.arg ? ir_lower_expr(c, e->as.builtin_expr.arg) : NULL;
                if (v && v->type && v->type->kind==IRT_VECTOR)
                    return ir_vec_movemask(c->f, c->cur, v,
                                           ty && ty->kind==IRT_INT ? ty : ir_type_int(c->a,32,false));
            }
            if (bk==BUILTIN_SHUFFLE) {
                IrValue *tv = e->as.builtin_expr.arg  ? ir_lower_expr(c, e->as.builtin_expr.arg)  : NULL;
                IrValue *iv = e->as.builtin_expr.arg2 ? ir_lower_expr(c, e->as.builtin_expr.arg2) : NULL;
                if (tv && iv && tv->type && tv->type->kind==IRT_VECTOR &&
                    iv->type && iv->type->kind==IRT_VECTOR) {
                    IrValue *r = ir_vec_shuffle(c->f, c->cur, tv, iv);
                    // An index spelled `e & K`, K a constant below N, is in range in every lane:
                    // an unsigned `& K` is at most K. That is the classifier idiom
                    // (`(x >> 4) & 15`), and gcc keeps the zeroing's three instructions next to
                    // pshufb unless told. Per-lane ranges in the analysis would generalise this.
                    Expr *ie = e->as.builtin_expr.arg2;
                    if (ie && ie->kind == EXPR_BINARY && ie->as.binary_expr.op == TOKEN_AMPERSAND) {
                        Expr *kx = ie->as.binary_expr.right->kind == EXPR_LITERAL ? ie->as.binary_expr.right
                                 : ie->as.binary_expr.left->kind  == EXPR_LITERAL ? ie->as.binary_expr.left : NULL;
                        if (kx && kx->as.literal_expr.value >= 0 &&
                            kx->as.literal_expr.value < (int64_t)tv->type->array_len)
                            c->cur->instrs_tail->aux.imm = 1;
                    }
                    return r;
                }
            }
            // Anything else here is unmodelled. A @store WRITES memory, so declare the footprint.
            return ir_opaque_expr(c, ty, true, "simd-builtin",
                                  e->as.builtin_expr.arg ? ir_lower_expr(c, e->as.builtin_expr.arg) : NULL, NULL);
        }
        default:
            // Unknown shape ⇒ assume the worst footprint (it may write).
            return ir_opaque_expr(c, ty, true, "unhandled-expr", NULL, NULL);
    }
}

// Lower a boolean condition as a branch cur→tb (true) / cur→fb (false), expanding
// short-circuit `and`/`or` into NESTED guards. This keeps the octagon refining BOTH
// operands along the taken path — a materialized bool cell (the expression lowering of
// `A and B`) hides the numeric refinement from the analysis, so `if a<n and b<n {arr[a]}`
// wouldn't prove. (Guard context only; the expression form still uses the bool cell.)
// An OPTIONAL-SHAPED sum: exactly one variant with a payload and exactly one without.
// `*u8 | none`, Rust's `Option<T>`, Zig's `?T`, a nullable pointer — all the same shape, which
// is why this is a property of the TYPE and not a Lain spelling. Returns false for anything
// else (a three-way union is not an optional and has no truth value).
static bool ir_sum_optional_shape(IrType *t, int *some_k, int *none_k) {
    if (!t || t->kind!=IRT_SUM || t->n_fields!=2) return false;
    int s=-1, n=-1;
    for (int i=0;i<2;i++) { if (t->fields[i]) { if (s>=0) return false; s=i; } else { if (n>=0) return false; n=i; } }
    if (s<0 || n<0) return false;
    *some_k = s; *none_k = n; return true;
}
// The payload of an optional sum, as the narrowed value `if x` makes available.
static IrValue *ir_sum_optional_payload(LowerCtx *c, IrValue *v, int some_k) {
    IrType *pay = v->type->fields[some_k];
    if (pay && pay->kind==IRT_STRUCT && pay->n_fields==1)      // single-field payloads are
        return ir_sum_payload(c->f, c->cur, v, some_k, 0, pay->fields[0]);   // wrapped in a struct
    return ir_sum_payload(c->f, c->cur, v, some_k, 0, pay);
}
// The value of an integer constant, through casts of one: false for anything computed.
static bool ir_const_through_casts(LowerCtx *c, IrValue *v, __int128 *k) {
    IrInstr *d = v ? ir_cmp_def(c, v) : NULL;
    int64_t lo64, hi64;
    if (!d || !v->type || v->type->kind != IRT_INT || !irtype_int_range(v->type, &lo64, &hi64)) return false;
    bool u64 = !v->type->is_signed && v->type->bits == 64;
    if (d->op == IR_CONST) { *k = u64 ? (__int128)(uint64_t)d->aux.imm : (__int128)d->aux.imm; return true; }
    if (d->op != IR_CAST || d->aux.cast_kind == IR_CAST_FTOI || !ir_const_through_casts(c, d->operands[0], k)) return false;
    __int128 lo = lo64, hi = u64 ? (__int128)UINT64_MAX : (__int128)hi64;
    if (*k >= lo && *k <= hi) return true;
    if (d->wrap == IR_WRAP_SATURATE) { *k = *k < lo ? lo : hi; return true; }
    return false;                                             // wraps, or owes a proof it does not have
}
// v clamped to the range of the refined type t, whose base is v's type (`as|`, rf1). Each store owes the
// refinement, and each is proved: the ends are constants, and v is stored where both tests put it inside.
static IrValue *ir_clamp_refined(LowerCtx *c, IrValue *v, IrType *t) {
    __int128 k, lo, hi, tlo, thi;
    if (!ir_int_ends(v->type, &lo, &hi) || !ir_int_ends(t, &tlo, &thi)) return v;
    if (ir_const_through_casts(c, v, &k))                        // a constant's clamp is a constant
        return ir_const_int(c->f, c->cur, (int64_t)(k < tlo ? tlo : k > thi ? thi : k), t);
    IrValue *cell = ir_alloca(c->f, c->cur, t);
    IrBlock *join = ir_new_block(c->f);
    for (int top = 0; top < 2; top++) {
        if (top ? thi >= hi : tlo <= lo) continue;            // the base's own end
        int64_t end = (int64_t)(top ? thi : tlo);
        IrBlock *out = ir_new_block(c->f), *in = ir_new_block(c->f);
        IrCmp cc = top ? (v->type->is_signed ? IR_CMP_SGT : IR_CMP_UGT) : (v->type->is_signed ? IR_CMP_SLT : IR_CMP_ULT);
        ir_set_br_cond(c->cur, ir_icmp(c->f, c->cur, cc, v, ir_const_int(c->f, c->cur, end, v->type)), out, in);
        c->cur = out;
        ir_store(c->f, c->cur, cell, ir_const_int(c->f, c->cur, end, t));
        ir_set_br(c->cur, join);
        c->cur = in;
    }
    ir_store(c->f, c->cur, cell, v);
    ir_set_br(c->cur, join);
    c->cur = join;
    return ir_load(c->f, c->cur, cell, t);
}
// Lower an expression used as a TRUTH VALUE. A sum has no truth value of its own; an OPTIONAL
// one does — `if x` asks whether it is the payload variant. Without this the branch tested the
// whole struct, which is not even well-typed in C.
static IrValue *ir_lower_truth(LowerCtx *c, Expr *cond) {
    IrValue *v = ir_lower_expr(c, cond);
    if (v && v->type && v->type->kind == IRT_SUM) { c->truth_src = cond; c->truth_val = v; }
    int sk, nk;
    if (v && v->type && ir_sum_optional_shape(v->type, &sk, &nk)) {
        IrValue *tag = ir_sum_tag(c->f, c->cur, v);
        IrValue *nc  = ir_const_int(c->f, c->cur, nk, tag->type);
        return ir_icmp(c->f, c->cur, IR_CMP_NE, tag, nc);
    }
    // ★ `if x` ON ANY UNION IS A PRESENCE TEST (I.128). Only the one-marker shape above was
    // recognised; a union of TWO or more markers fell through, and its raw value became the C
    // condition: in `*u8 | NotFound | Denied` the Denied sentinel is non-null, so it read as
    // present, and a `Small | NotFound | Denied` holding the VALUE 0 read as absent while both
    // markers read as present (Documentation). The interpreter could not run it (NOT MODELLED), so
    // nothing judged it. A union's value is its payload variant, `__payload`, variant 0.
    if (v && v->type && v->type->kind == IRT_SUM && v->type->n_fields >= 2 && v->type->field_names &&
        v->type->field_names[0] && v->type->field_names[0]->length == 9 &&
        memcmp(v->type->field_names[0]->name, "__payload", 9) == 0) {
        IrValue *tag = ir_sum_tag(c->f, c->cur, v);
        return ir_icmp(c->f, c->cur, IR_CMP_EQ, tag, ir_const_int(c->f, c->cur, 0, tag->type));
    }
    // An integer is true when it is not 0, and says so: branching on the integer itself told the
    // analyses nothing, and `while i { i = i - 1 }` was E086 where `while i != 0` is proved (vc1).
    if (v && v->type && v->type->kind == IRT_INT) {
        isize sv_line = ir_cur_line, sv_col = ir_cur_col;
        if (cond->line > 0) { ir_cur_line = cond->line; ir_cur_col = cond->col; }
        IrValue *r = ir_icmp(c->f, c->cur, IR_CMP_NE, v, ir_const_int(c->f, c->cur, 0, v->type));
        ir_cur_line = sv_line; ir_cur_col = sv_col;
        return r;
    }
    return v;
}

// `x in lo..hi` / `x in lo..=hi` (DECIDE-X, I.77): x, lo and hi are each evaluated once, in that
// order, and the test is `lo <= x` then `x < hi` (`<=` for `..=`), two comparisons on two branches,
// so guard refinement narrows x on each exactly as it does for the `and` spelled out. Each is an
// ordinary comparison (I.88: mathematical, whatever the operands' signedness). `0 <= x` on an
// unsigned x always holds and is not emitted, so `i in 0..n` is exactly `i < n`.
static void ir_lower_range_member(LowerCtx *c, Expr *e, IrBlock *tb, IrBlock *fb) {
    ir_range_member_br(c, e->as.binary_expr.right, ir_lower_expr(c, e->as.binary_expr.left), tb, fb);
}
// The tests of `x in R` with x already lowered (it is evaluated exactly once, first).
static void ir_range_member_br(LowerCtx *c, Expr *R, IrValue *x, IrBlock *tb, IrBlock *fb) {
    Expr *lo = R->as.range_expr.start, *hi = R->as.range_expr.end;
    bool lo_trivial = lo && lo->kind == EXPR_LITERAL && lo->as.literal_expr.value == 0 &&
                      x->type && x->type->kind == IRT_INT && !x->type->is_signed;
    IrValue *lv = (lo && !lo_trivial) ? ir_lower_expr(c, lo) : NULL;   // a literal: no effect to keep
    IrValue *hv = hi ? ir_lower_expr(c, hi) : NULL;
    // The upper test follows in the SAME block when the lower one is skipped: a loop's header must
    // end in its test, or it has no exit test at all (I.85) and `while i in 0..n` is refused.
    if (lv) {
        IrBlock *hitest = ir_new_block(c->f);
        ir_cmp_br(c, TOKEN_ANGLE_BRACKET_LEFT_EQUAL, lv, x, ir_nonneg_lit(lo), false, true, hitest, fb);
        c->cur = hitest;
    }
    // ★ PAST A LOWER BOUND THAT IS A NON-NEGATIVE LITERAL, x >= 0 (I.78). A non-negative value
    // converts exactly to any unsigned type, so against an unsigned upper bound ONE unsigned compare
    // is exact in the IR, the interpreter and C: no sign test. That test was not only redundant, it
    // hid the bound from termination: its block keeps both branches inside a loop, so it is not an
    // exit test (I.85) and the chain stopped before the real one. `while (i + 15) in 0..src.len`
    // (the guard computed widened, so signed) was E011 in the SIMD lexer. The retired `i in a`
    // lowered to exactly this unsigned compare.
    bool x_nonneg = lo_trivial || (lo && ir_nonneg_lit(lo));
    if (hv && x_nonneg && x->type && x->type->kind == IRT_INT && x->type->is_signed &&
        hv->type && hv->type->kind == IRT_INT && !hv->type->is_signed) {
        ir_set_br_cond(c->cur, ir_icmp(c->f, c->cur, R->as.range_expr.inclusive ? IR_CMP_ULE : IR_CMP_ULT,
                                       x, hv), tb, fb);
        return;
    }
    if (hv) ir_cmp_br(c, R->as.range_expr.inclusive ? TOKEN_ANGLE_BRACKET_LEFT_EQUAL : TOKEN_ANGLE_BRACKET_LEFT,
                      x, hv, false, ir_nonneg_lit(hi), true, tb, fb);
    else    ir_set_br(c->cur, tb);
}

// `x in [a, b, c]` (DECIDE-X, I.79): x evaluated once, then `x == a`, `x == b`, ... each on its own
// branch, the first that holds going to tb. Each element is a constant, so evaluating them in turn
// changes nothing; each comparison is mathematical whatever the types (I.88). On the edge into tb, x
// is one of the elements, so the analysis narrows it to their hull.
static void ir_list_member_br(LowerCtx *c, Expr *R, IrValue *x, IrBlock *tb, IrBlock *fb) {
    for (ExprList *el = R->as.array_literal_expr.elements; el; el = el->next) {
        IrBlock *next = el->next ? ir_new_block(c->f) : fb;
        IrValue *v = ir_lower_expr(c, el->expr);
        ir_cmp_br(c, TOKEN_EQUAL_EQUAL, x, v, false, ir_nonneg_lit(el->expr), true, tb, next);
        if (el->next) c->cur = next;
    }
}

// ★ A BRANCH HINT REACHES THE C (bh1). `@likely(c)` and `@unlikely(c)` were lowered as the identity,
// so no __builtin_expect was ever emitted. A hint names the edge that is not expected; each branch
// the condition is lowered to whose one edge is that one leans the other way. For `@likely(a and b)`
// both of its branches lean away from the false target; for `@likely(a or b)` only b's does, which
// is all the hint says (a may well be false). A branch that leaves for neither is left alone.
static void ir_hint_br(LowerCtx *c, IrBlock *b) {
    if (!c->hint_avoid || !b || b->term.kind != IR_TERM_BR_COND) return;
    if (b->term.b == c->hint_avoid && b->term.a != c->hint_avoid) b->term.hint = 1;
    else if (b->term.a == c->hint_avoid && b->term.b != c->hint_avoid) b->term.hint = -1;
}
static void ir_lower_cond_br(LowerCtx *c, Expr *cond, IrBlock *tb, IrBlock *fb) {
    if (cond && cond->kind==EXPR_BUILTIN && cond->as.builtin_expr.arg &&
        (cond->as.builtin_expr.builtin_kind==BUILTIN_LIKELY || cond->as.builtin_expr.builtin_kind==BUILTIN_UNLIKELY)) {
        IrBlock *saved = c->hint_avoid;
        c->hint_avoid = cond->as.builtin_expr.builtin_kind==BUILTIN_LIKELY ? fb : tb;
        ir_lower_cond_br(c, cond->as.builtin_expr.arg, tb, fb);
        c->hint_avoid = saved;
        return;
    }
    // ★ `!A` BRANCHES AS A WITH THE TARGETS SWAPPED. As a value, `!A` is `A == 0`, and `A and B` as a
    // value is a bool cell, so `if !((lo <= y) and (y <= hi)) { return 0 }` kept neither of y's
    // facts on the edge that goes on: the value of `y <= hi` was stored with no relation to y.
    // That is how an SV-COMP `assume(lo <= y && y <= hi)` reads once translated (14 of the 127
    // PE.11 ports), and `y + 1` after it was E086 under the judge and VRA alike, while `if y < lo or
    // y > hi { return 0 }` proved. A's truth value decides the branch either way (ir_lower_truth),
    // and A's operands are evaluated in the same order, short-circuit included.
    if (cond && cond->kind==EXPR_UNARY && cond->as.unary_expr.op==TOKEN_BANG && cond->as.unary_expr.right) {
        ir_lower_cond_br(c, cond->as.unary_expr.right, fb, tb);
        return;
    }
    if (cond && cond->kind==EXPR_BINARY && cond->as.binary_expr.op==TOKEN_KEYWORD_IN &&
        cond->as.binary_expr.right && cond->as.binary_expr.right->kind==EXPR_RANGE) {
        ir_lower_range_member(c, cond, tb, fb);
        return;
    }
    if (cond && cond->kind==EXPR_BINARY && cond->as.binary_expr.op==TOKEN_KEYWORD_IN &&
        cond->as.binary_expr.right && cond->as.binary_expr.right->kind==EXPR_ARRAY_LITERAL) {
        ir_list_member_br(c, cond->as.binary_expr.right, ir_lower_expr(c, cond->as.binary_expr.left), tb, fb);
        return;
    }
    // A comparison of a signed value with a 64-bit unsigned one branches on the sign and then on
    // the unsigned compare (I.86), so each edge keeps its fact rather than a bool's join.
    if (cond && cond->kind==EXPR_BINARY) {
        TokenKind op = cond->as.binary_expr.op; IrCmp probe;
        Expr *L = cond->as.binary_expr.left, *R = cond->as.binary_expr.right;
        if (ir_cmp_op(op, true, &probe) && L && R && L->type && R->type) {
            IrType *lt = ir_lower_type(c, L->type), *rt = ir_lower_type(c, R->type);
            if (lt && rt && lt->kind==IRT_INT && rt->kind==IRT_INT && lt->is_signed != rt->is_signed) {
                IrValue *x = ir_lower_expr(c, L), *y = ir_lower_expr(c, R);
                // The comparison's instructions carry the COMPARISON's position, as they do when
                // ir_lower_expr lowers one; the branches keep the statement's, as every other
                // condition's do. ir_lower_expr restores the caller's position on the way out, so
                // these icmps were placed at the `if` (found by the Lain Debugger, which could
                // not link `r == 2` to its instruction).
                isize sv_line = ir_cur_line, sv_col = ir_cur_col;
                IrBlock *b0 = c->cur;
                if (cond->line) { ir_cur_line = cond->line; ir_cur_col = cond->col; }
                ir_cmp_br(c, op, x, y, ir_nonneg_lit(L), ir_nonneg_lit(R), true, tb, fb);
                ir_cur_line = sv_line; ir_cur_col = sv_col;
                b0->term.line = sv_line; b0->term.col = sv_col;            // the sign test's branch
                c->cur->term.line = sv_line; c->cur->term.col = sv_col;    // and the compare's
                ir_hint_br(c, b0); ir_hint_br(c, c->cur);
                return;
            }
        }
    }
    if (cond && cond->kind==EXPR_BINARY &&
        (cond->as.binary_expr.op==TOKEN_KEYWORD_AND || cond->as.binary_expr.op==TOKEN_KEYWORD_OR)) {
        bool is_and = cond->as.binary_expr.op==TOKEN_KEYWORD_AND;
        IrBlock *mid = ir_new_block(c->f);
        if (is_and) ir_lower_cond_br(c, cond->as.binary_expr.left, mid, fb);  // A false ⇒ short-circuit to fb
        else        ir_lower_cond_br(c, cond->as.binary_expr.left, tb, mid);  // A true  ⇒ short-circuit to tb
        c->cur = mid;
        ir_lower_cond_br(c, cond->as.binary_expr.right, tb, fb);
        return;
    }
    irc_br_cond(c, ir_lower_truth(c, cond), tb, fb);
    ir_hint_br(c, c->cur);
}

// Can control skip the rest of THIS loop's body, or rebind its counter? A `break` or
// `continue` that binds to this loop (not to a nested one), or an assignment to the counter.
// FAIL-CLOSED: a statement kind not listed answers yes. (sema's stmts_have_toplevel_break
// answers no for an unknown kind, which is right for its question and wrong for this one.)
static bool ir_fill_body_may_skip(StmtList *l, Id *ctr);
static bool ir_fill_stmt_may_skip(Stmt *s, Id *ctr) {
    if (!s) return false;
    switch (s->kind) {
        case STMT_BREAK: case STMT_CONTINUE: return true;
        case STMT_IF:
            return ir_fill_body_may_skip(s->as.if_stmt.then_body, ctr) ||
                   ir_fill_body_may_skip(s->as.if_stmt.else_branch, ctr);
        case STMT_MATCH:
            for (StmtMatchCase *mc = s->as.match_stmt.cases; mc; mc = mc->next)
                if (ir_fill_body_may_skip(mc->body, ctr)) return true;
            return false;
        case STMT_UNSAFE: return ir_fill_body_may_skip(s->as.unsafe_stmt.body, ctr);
        case STMT_WHILE: case STMT_FOR: return false;   // their break/continue are their own
        case STMT_ASSIGN: {
            // The counter is immutable (E009) and cannot be shadowed (E013); this is a second
            // line, so a later language change cannot silently make the fact false.
            Expr *t = s->as.assign_stmt.target;
            return ctr && t && t->kind==EXPR_IDENTIFIER && id_bytes_equal(t->as.identifier_expr.id, ctr);
        }
        case STMT_VAR: case STMT_EXPR: case STMT_RETURN: case STMT_ASSERT: case STMT_DEFER:
            return false;                           // a return leaves the function: no exit edge
        default: return true;
    }
}
static bool ir_fill_body_may_skip(StmtList *l, Id *ctr) {
    for (; l; l = l->next) if (ir_fill_stmt_may_skip(l->stmt, ctr)) return true;
    return false;
}
// The arrays a loop's body stores at `a[k]` in a TOP-LEVEL statement, for a counter that takes every value
// of `0..hi`: each is written whole when the range covers its length. Nothing in the body may skip the
// rest of an iteration or rebind k (the caller asks ir_fill_body_may_skip), so every trip reaches the
// store with k = the trip's index; a `return` leaves the function, so the exit edge is never taken
// without it. One loop may fill several arrays: `k[i] = 0; u[i] = false`.
static IrInstr *ir_dynamic_of(LowerCtx *c, IrValue *slot) {       // the allocation `var a u8[n]` names, or NULL
    IrValue *held = NULL; int stores = 0;
    for (IrBlock *b = c->f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next)
            if (i->op == IR_STORE && i->n_operands >= 2 && i->operands[0] == slot) { held = i->operands[1]; stores++; }
    IrInstr *ms = NULL, *al = NULL;
    for (IrBlock *b = c->f->blocks; b && stores == 1; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next) if (i->result == held && i->op == IR_MAKE_SLICE) ms = i;
    for (IrBlock *b = c->f->blocks; b && ms; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next)
            if (i->result == ms->operands[0] && i->op == IR_ALLOCA && i->n_operands == 1) al = i;
    return al;
}
static bool ir_is_cast_of(LowerCtx *c, const IrValue *v, const IrValue *of) {
    for (IrBlock *b = c->f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next)
            if (i->result == v) return i->op == IR_CAST && i->n_operands == 1 && i->operands[0] == of;
    return false;
}
static void ir_fill_facts(LowerCtx *c, StmtList *bodyl, Id *ctr, Expr *hi_e, bool inclusive) {
    for (StmtList *q = bodyl; q; q = q->next) {
        if (!q->stmt || q->stmt->kind != STMT_ASSIGN) continue;
        Expr *tg = q->stmt->as.assign_stmt.target;
        if (!tg || tg->kind != EXPR_INDEX) continue;
        Expr *base = tg->as.index_expr.target, *ix = tg->as.index_expr.index;
        if (!base || base->kind != EXPR_IDENTIFIER) continue;
        if (!ix || ix->kind != EXPR_IDENTIFIER) continue;
        if (!id_bytes_equal(ix->as.identifier_expr.id, ctr)) continue;   // indexed BY the counter
        // The array must be a fixed-length local or parameter whose length the range exactly covers. A
        // slice PARAMETER counts too, over its own `len`: it is the value it was given, all through.
        IrLocal *loc = ir_env_find(c, base->as.identifier_expr.id);
        if (!loc || !(loc->slot || loc->param)) continue;
        // The LENGTH comes from the AST type, not from the slot's: an array alloca is typed `*T`
        // (a pointer to the ELEMENT), so the element count is nowhere on the value — it lives in
        // the alloca instruction's aux, which is not reachable from here.
        IrType *at = base->type ? ir_lower_type(c, base->type) : NULL;
        bool view = at && at->kind == IRT_SLICE && !loc->slot;
        IrValue *dyn = NULL;
        IrInstr *al = at && at->kind == IRT_SLICE && loc->slot ? ir_dynamic_of(c, loc->slot) : NULL;
        if (al && (dyn = al->result)) view = true;                 // `var a u8[n]`: over `0..a.len` or `0..n`
        if (!view && (!at || at->kind != IRT_ARRAY || at->array_len <= 0)) continue;
        if (hi_e->kind == EXPR_LITERAL) {
            int64_t top = (int64_t)hi_e->as.literal_expr.value + (inclusive ? 1 : 0);
            if (view || top != at->array_len) continue;
        } else if (hi_e->kind == EXPR_MEMBER) {
            // `0..a.len` on the SAME array is the length by definition.
            Expr *ob = hi_e->as.member_expr.target;
            Id   *mn = hi_e->as.member_expr.member;
            if (inclusive || !ob || ob->kind != EXPR_IDENTIFIER || !mn) continue;
            if (!id_bytes_equal(ob->as.identifier_expr.id, base->as.identifier_expr.id)) continue;
            if (mn->length != 3 || memcmp(mn->name, "len", 3) != 0) continue;
        } else if (dyn && !inclusive && hi_e->kind == EXPR_IDENTIFIER) {
            IrLocal *n = ir_env_find(c, hi_e->as.identifier_expr.id);     // the parameter that gave its length
            IrValue *cnt = al->operands[0];
            if (!n || !n->param || (cnt != n->param && !ir_is_cast_of(c, cnt, n->param))) continue;
        } else continue;
        ir_init_fact(c->f, c->cur, dyn ? dyn : loc->slot ? loc->slot : loc->param);
    }
}

// Does `for <k> in 0..N { body }` fill every element of one local array? If so, hand the
// definite-init pass the same IR_INIT fact a comprehension states. Deliberately narrow — see
// the call site for why each condition is load-bearing.
static void ir_forloop_init_fact(LowerCtx *c, Stmt *s, Expr *lo_e, Expr *hi_e, bool inclusive) {
    if (!s || !lo_e || !hi_e) return;
    if (lo_e->kind != EXPR_LITERAL || lo_e->as.literal_expr.value != 0) return;
    Id *ctr = s->as.for_stmt.value_name;
    if (!ctr) return;
    // Nothing in the body may skip the rest of an iteration or rebind k (ir_fill_facts). This was
    // "exactly one statement", which refused `run = run +% h[k]; cum[k] = run`.
    StmtList *bodyl = s->as.for_stmt.body;
    if (!bodyl || ir_fill_body_may_skip(bodyl, ctr)) return;
    ir_fill_facts(c, bodyl, ctr, hi_e, inclusive);
}

// `var k = 0` ... `while k < N { a[k] = e; k = k + 1 }` is the same fill. The counter is an ordinary
// variable here, so that it runs through 0, 1, .., N - 1 is read off its slot: declared 0 earlier in the
// SAME statement list, it has no store but that one and the body's last statement, which adds 1, and
// nothing holds its address. The guard is false at the exit, and `break` is excluded as above.
static void ir_while_init_fact(LowerCtx *c, Stmt *s) {
    Expr *g = s->as.while_stmt.cond;
    if (!g || g->kind != EXPR_BINARY || g->as.binary_expr.op != TOKEN_ANGLE_BRACKET_LEFT) return;
    Expr *k = g->as.binary_expr.left, *hi = g->as.binary_expr.right;
    if (!k || k->kind != EXPR_IDENTIFIER || !hi) return;
    Id *ctr = k->as.identifier_expr.id;
    StmtList *body = s->as.while_stmt.body, *last = body;
    if (!body) return;
    for (; last->next; last = last->next) if (ir_fill_stmt_may_skip(last->stmt, ctr)) return;
    Stmt *up = last->stmt;
    if (!up || up->kind != STMT_ASSIGN || !up->as.assign_stmt.target || !up->as.assign_stmt.expr) return;
    Expr *ut = up->as.assign_stmt.target, *ue = up->as.assign_stmt.expr;
    if (ut->kind != EXPR_IDENTIFIER || !id_bytes_equal(ut->as.identifier_expr.id, ctr)) return;
    if (ue->kind != EXPR_BINARY || (ue->as.binary_expr.op != TOKEN_PLUS && ue->as.binary_expr.op != TOKEN_PLUS_PERCENT)) return;
    Expr *ul = ue->as.binary_expr.left, *ur = ue->as.binary_expr.right;
    if (!ul || ul->kind != EXPR_IDENTIFIER || !id_bytes_equal(ul->as.identifier_expr.id, ctr)) return;
    if (!ur || ur->kind != EXPR_LITERAL || ur->as.literal_expr.value != 1) return;
    bool zero = false;
    for (StmtList *q = c->stmt_list; q && q->stmt != s; q = q->next) {
        Stmt *v = q->stmt;
        if (!v || v->kind != STMT_VAR || !v->as.var_stmt.name || !id_bytes_equal(v->as.var_stmt.name, ctr)) continue;
        Expr *e = v->as.var_stmt.expr;
        zero = e && e->kind == EXPR_LITERAL && e->as.literal_expr.value == 0;
    }
    IrLocal *loc = zero ? ir_env_find(c, ctr) : NULL;
    if (!loc || !loc->slot) return;
    int stores = 0;
    for (IrBlock *b = c->f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next)
            for (int o = 0; o < i->n_operands; o++) {
                if (i->operands[o] != loc->slot) continue;
                if (o != 0 || !(i->op == IR_LOAD || i->op == IR_STORE)) return;      // its address goes somewhere
                stores += i->op == IR_STORE;
            }
    if (stores != 2) return;
    ir_fill_facts(c, body, ctr, hi, false);
}

static void ir_lower_stmt(LowerCtx *c, Stmt *s);
// Where `continue` goes: a `for` loop's latch (made on first use), a `while` loop's header.
static IrBlock *ir_loop_continue_target(LowerCtx *c) {
    if (!c->loop_step_cell) return c->loop_head;
    if (!c->loop_latch) c->loop_latch = ir_new_block(c->f);
    return c->loop_latch;
}
// The end of a `for` body: step the counter and go back to the header — inline when nothing
// continued (the shape every loop had), else in the latch every `continue` reached.
static void ir_lower_for_step(LowerCtx *c, IrBlock *head) {
    if (c->loop_latch) {
        if (!ir_is_set_term(c->cur)) ir_set_br(c->cur, c->loop_latch);
        c->cur = c->loop_latch;
    } else if (ir_is_set_term(c->cur)) return;
    IrValue *ci = ir_load(c->f, c->cur, c->loop_step_cell, c->loop_step_ty);
    ir_store(c->f, c->cur, c->loop_step_cell,
             ir_binop(c->f, c->cur, IR_ADD, ci, ir_const_int(c->f, c->cur, 1, c->loop_step_ty), c->loop_step_ty));
    ir_set_br(c->cur, head);
}
// Run ONE deferred statement. It is a scope of its own: a `defer` directly in it (`defer defer
// f()`) registers above the ones being replayed and runs when the statement ends, as at the end
// of any block, and a block inside it replays its own (ir_lower_stmts). Both used to be DROPPED:
// registration was simply skipped while replaying. Control cannot leave a deferred statement
// (spec 9, E138 in the front end), so a replay never meets a `return`.
// ★ ITS NAMES ARE THOSE OF THE PLACE IT IS WRITTEN (hole 53). Replayed among the names live at the exit,
// `defer show(p)` before `if p { return p }` passed the narrowed payload as the union it was typed to be.
static void ir_lower_deferred(LowerCtx *c, int at) {
    int mark = c->ndefers; bool o = c->in_defer;
    IrLocal *live = c->locals;
    c->in_defer = true;
    c->locals = c->defer_env[at];
    bool at_exit = ir_cur_unsafe; ir_cur_unsafe = c->defer_unsafe[at];
    ir_lower_stmt(c, c->defers[at]);
    for (int i = c->ndefers - 1; i >= mark; i--) ir_lower_deferred(c, i);
    ir_cur_unsafe = at_exit;
    c->ndefers = mark;
    c->locals = live;
    c->in_defer = o;
}
// Replay the deferred statements registered at or above `from`, newest first, without popping
// them: an early exit runs the defers registered SO FAR, and a later exit runs them too. One
// dynamic execution reaches exactly one exit, so replaying at each is faithful, and it is what
// makes `defer drop(mov r); drop(mov r)` visible as the double consume it is.
static void ir_lower_replay_defers(LowerCtx *c, int from) {
    for (int i = c->ndefers - 1; i >= from; i--) ir_lower_deferred(c, i);
}
// A `return` (or a `try` that propagates) leaves every scope at once.
static void ir_lower_flush_defers(LowerCtx *c) {
    // Inside a replay this would run the statement being replayed again. The front end refuses
    // it (E138); refuse here too rather than skip the rest of the replay, which this used to do.
    if (c->in_defer) { ir_incomplete(c, "control leaving a deferred statement"); return; }
    ir_lower_replay_defers(c, 0);
}

// ★ A STORE TO A FIELD MUST KEEP THE STRUCT'S INVARIANT. `pos usize in 0..text.len` is read as a
// FACT (every load of `pos` assumes `pos < text.len`, which is what proves `c.text[c.pos]`), so every
// write that could break it must pay for it. Construction asserted it; ASSIGNMENT did not — the
// legacy front-end E121 covered fixed-array containers only and accepted a slice container
// unconditionally — so `c.pos = 5` over a 4-byte slice compiled and the proven read overflowed
// the buffer (ASan). Two ways to break it, both asserted below by the relational rules:
//   · storing the constrained field itself: the new value must satisfy the relation;
//   · storing the field it names (the container): every field related to it must still hold.
static IrInstr *ir_def_in_block(IrBlock *b, IrValue *v);   // fwd
static IrInstr *ir_def_in_func(LowerCtx *c, IrValue *v) {   // this block first; the address of `x op= e` may be older
    IrInstr *i = ir_def_in_block(c->cur, v);
    for (IrBlock *b = c->f->blocks; !i && v == c->once_addr && b; b = b->next) i = ir_def_in_block(b, v);
    return i;
}
static IrInstr *ir_def_in_block(IrBlock *b, IrValue *v) {
    for (IrInstr *i = b ? b->instrs : NULL; i; i = i->next) if (i->result == v) return i;
    return NULL;
}
// `fp` is the target's defining instruction, captured BEFORE the right-hand side was lowered: an
// `and`/`or` or a conditional there opens new blocks, and a lookup afterwards would miss it and
// silently emit no assert — fail-open.
static void ir_lower_field_invariant_asserts(LowerCtx *c, IrInstr *fp, IrValue *v) {
    if (!fp || fp->op != IR_FIELD_PTR || fp->n_operands < 1 || !v || !v->type) return;
    IrValue *base = fp->operands[0];
    IrType *bt = base && base->type ? base->type : NULL;
    IrType *sty = ir_struct_of(bt && bt->kind == IRT_PTR ? bt->elem : bt);
    if (!sty || sty->kind != IRT_STRUCT) return;
    int fi = fp->aux.field_idx;
    if (fi < 0 || fi >= sty->n_fields) return;
    // The FIELD's declared type, never the assigned value's: `b.pos = 3` assigns an i32 literal
    // to a usize field, and a field pointer typed from the value was `int32_t *` over a
    // `uint64_t` field — C that gcc rejects.
    IrType *ft = sty->fields[fi];
    ir_field_len_bound_fact(c, sty, fi, v, true);                // a new slice keeps its length bound
    // RELATIONAL invariants. The field written is either the constrained one (its new value must
    // satisfy the relation against the other's CURRENT value) or the one a relation names (every
    // field constrained against it must satisfy the relation against the NEW value). In both, the
    // relation held before the store — every write that could break it is asserted — so it is
    // assumed on the old values first: that is what proves `b.len = b.len + 1` under
    // `if b.len < b.cap`, and `l.pos = l.pos + 1` under `if l.pos < l.src.len`.
    { IrFieldRel *rels = NULL;
      int nr = (ft && ft->kind == IRT_INT) ? ir_field_relations(c, sty, fi, &rels) : 0;
      for (int q = 0; q < nr; q++) {
          IrValue *rv = ir_field_rel_rhs_at(c, base, sty, &rels[q], ft);
          if (!rv) continue;
          IrValue *old = ir_load(c->f, c->cur, ir_field_ptr(c->f, c->cur, base, fi, ft), ft);
          ir_assume_field(c, ir_icmp(c->f, c->cur, rels[q].cmp, old, rv));
          if (v->type->kind == IRT_INT)
              ir_assert_coded(c->f, c->cur, ir_icmp(c->f, c->cur, rels[q].cmp, v, rv), 121);
      } }
    for (int j = 0; j < sty->n_fields; j++) {
        if (j == fi) continue;
        IrFieldRel *rels = NULL;
        IrType *jt = sty->fields[j];
        int nr = (jt && jt->kind == IRT_INT) ? ir_field_relations(c, sty, j, &rels) : 0;
        for (int q = 0; q < nr; q++) {
            if (rels[q].other != fi) continue;
            IrValue *jv = ir_load(c->f, c->cur, ir_field_ptr(c->f, c->cur, base, j, jt), jt);
            IrValue *orv = ir_field_rel_rhs_at(c, base, sty, &rels[q], jt);
            if (orv) ir_assume_field(c, ir_icmp(c->f, c->cur, rels[q].cmp, jv, orv));
            IrValue *nrv = ir_field_rel_rhs(c, v, sty->fields[fi], rels[q].is_len, jt);
            if (nrv) ir_assert_coded(c->f, c->cur, ir_icmp(c->f, c->cur, rels[q].cmp, jv, nrv), 121);
        }
    }
}

static void ir_lower_stmt_body(LowerCtx *c, Stmt *s);
static void ir_lower_stmt(LowerCtx *c, Stmt *s) {
    if (s && s->kind == STMT_VAR && !s->as.var_stmt.is_mutable && c->f && !ir_is_set_term(c->cur)) {
        IrSealMark m = ir_seal_open(c);
        ir_lower_stmt_body(c, s);
        ir_seal_close(c, m);
        return;
    }
    ir_lower_stmt_body(c, s);
}
static void ir_lower_stmt_body(LowerCtx *c, Stmt *s) {
    if (s && s->line) { ir_cur_line = s->line; ir_cur_col = s->col; }
    if (!s || ir_is_set_term(c->cur)) return;   // dead code after a terminator
    switch (s->kind) {
        case STMT_VAR: {
            IrType *slot_ty = s->as.var_stmt.type ? ir_lower_borrow_binding_type(c, s->as.var_stmt.type)
                            : (s->as.var_stmt.expr ? ir_lower_borrow_binding_type(c, s->as.var_stmt.expr->type)
                                                   : ir_type_int(c->a,32,true));
            if (ir_type_is_agg(slot_ty)) {
                IrValue *agg = slot_ty->kind==IRT_ARRAY ? ir_alloca_array(c->f, c->cur, slot_ty)
                                                        : ir_alloca(c->f, c->cur, slot_ty);
                IrLocal *l = arena_push_aligned(c->a, IrLocal);
                *l = (IrLocal){ .name = s->as.var_stmt.name, .slot = agg, .param_at = -1 };
                if (l->name && !agg->src_name) agg->src_name = ir_intern(c->a, l->name->name, l->name->length);
                l->aggregate = true; l->next = c->locals; c->locals = l;
                // array-literal initializer: store each element at its index
                Expr *init = s->as.var_stmt.expr;
                if (init && init->kind == EXPR_ARRAY_LITERAL && slot_ty->kind==IRT_ARRAY) {
                    int k = 0;
                    for (ExprList *el = init->as.array_literal_expr.elements; el; el = el->next, k++) {
                        IrValue *idx = ir_const_int(c->f, c->cur, k, ir_type_int(c->a,64,false));
                        IrValue *p   = ir_elem_ptr(c->f, c->cur, agg, idx, slot_ty->elem);
                        Expr *x = el->expr;
                        irc_store(c, p, ir_coerce_repr(c, ir_lower_expr(c, x), p->type->elem, x));
                    }
                } else if (init && init->kind == EXPR_ARRAY_COMPREHENSION && slot_ty->kind==IRT_ARRAY) {
                    // [ body for i in range ] ⇒ i=lo; while i<hi { agg[i]=body; i+=1 }
                    Expr *rng=init->as.array_comprehension_expr.range, *bod=init->as.array_comprehension_expr.body;
                    IrType *ity=ir_type_int(c->a,64,false);
                    bool isr = rng && rng->kind==EXPR_RANGE;
                    IrValue *icell=ir_alloca(c->f,c->cur,ity), *pcell=ir_alloca(c->f,c->cur,ity);
                    irc_store(c, icell, (isr&&rng->as.range_expr.start)?ir_lower_expr(c,rng->as.range_expr.start):ir_const_int(c->f,c->cur,0,ity));
                    ir_store(c->f,c->cur,pcell, ir_const_int(c->f,c->cur,0,ity));
                    ir_env_add(c, init->as.array_comprehension_expr.idx, icell, NULL);
                    IrBlock *head=ir_new_block(c->f),*bb=ir_new_block(c->f),*ex=ir_new_block(c->f);
                    ir_set_br(c->cur,head); c->cur=head;
                    IrValue *iv=ir_load(c->f,head,icell,ity);
                    IrValue *hi=(isr&&rng->as.range_expr.end)?ir_lower_expr(c,rng->as.range_expr.end):ir_const_int(c->f,head,slot_ty->array_len,ity);
                    ir_set_br_cond(head, ir_icmp(c->f,head,(isr&&rng->as.range_expr.inclusive)?IR_CMP_ULE:IR_CMP_ULT,iv,hi), bb, ex);
                    c->cur=bb;
                    // The element INDEX is the POSITION, not the loop variable: `[x + 1 for x
                    // in 1..=3]` runs x over 1..3 and fills positions 0..2. Storing at `x`
                    // left inc[0] unwritten and wrote one past the end — reading garbage from
                    // an array the comprehension claims to fill completely.
                    // The position is its own counter p, from 0 and stepped beside x, so p = x - lo:
                    // the finder bounds an element filled so far by `each(a) below a counter`,
                    // which `agg[x - lo]` never fit (inc[0] had no bound after the fill).
                    IrValue *pos=ir_load(c->f,bb,pcell,ity);
                    IrValue *bv = ir_coerce_repr(c, ir_lower_expr(c,bod), slot_ty->elem, bod);
                    // ★ WHERE THE BODY ENDED, not where it began: `and`, `or`, `case` and `else` open blocks, and a store left in `bb`
                    // ran before its value was made. a[0] was never written, and a[k] held the value of turn k - 1.
                    ir_store(c->f,c->cur, ir_elem_ptr(c->f,c->cur,agg,pos,slot_ty->elem), bv);
                    IrValue *ci=ir_load(c->f,c->cur,icell,ity);
                    ir_store(c->f,c->cur,icell, ir_binop(c->f,c->cur,IR_ADD,ci,ir_const_int(c->f,c->cur,1,ity),ity));
                    IrValue *cp=ir_load(c->f,c->cur,pcell,ity);
                    ir_store(c->f,c->cur,pcell, ir_binop(c->f,c->cur,IR_ADD,cp,ir_const_int(c->f,c->cur,1,ity),ity));
                    ir_set_br(c->cur,head); c->cur=ex;
                    // A comprehension fills EVERY element by definition. State it: the fill
                    // LOOP's zero-iteration path would otherwise intersect the fact away.
                    ir_init_fact(c->f, c->cur, agg);
                } else if (init && slot_ty->kind==IRT_ARRAY && slot_ty->array_len > 0
                           && ir_lower_type(c, init->type)
                           && ir_lower_type(c, init->type)->kind==IRT_ARRAY) {
                    // WHOLE-ARRAY COPY. `var a i32[4] = b` has VALUE semantics — C forbids
                    // array `=`, so it must be a copy, and it was falling to the unmodelled
                    // opaque instead: `a` held garbage and mutating `b` afterwards was
                    // indistinguishable from not copying at all. Element-wise rather than a
                    // memcpy op, because the length is a compile-time constant and every
                    // element store is a fact definite-assignment can use.
                    ir_copy_array(c, agg, init, slot_ty);
                    ir_init_fact(c->f, c->cur, agg);
                } else if (init && init->kind == EXPR_STRING && slot_ty->kind==IRT_ARRAY
                           && slot_ty->elem && slot_ty->elem->kind==IRT_INT
                           && slot_ty->elem->bits==8) {
                    // `src u8[5] = "hello"` — a byte array initialised from a string LITERAL.
                    // It fell to the opaque, so the array held garbage and the program printed
                    // nothing where it should print `h`. The bytes are known at compile time,
                    // so write them: one store per element makes every element DEFINITELY
                    // INITIALISED, which the opaque could only approximate.
                    int32_t n = init->as.string_expr.length;
                    if (n > slot_ty->array_len) n = (int32_t)slot_ty->array_len;
                    for (int32_t q = 0; q < n; q++) {
                        IrValue *idx = ir_const_int(c->f, c->cur, q, ir_type_int(c->a,64,false));
                        IrValue *p   = ir_elem_ptr(c->f, c->cur, agg, idx, slot_ty->elem);
                        ir_store(c->f, c->cur, p,
                                 ir_const_int(c->f, c->cur,
                                              (unsigned char)init->as.string_expr.value[q],
                                              slot_ty->elem));
                    }
                    // A shorter literal leaves the tail zero, exactly as C does.
                    for (int64_t q = n; q < slot_ty->array_len; q++) {
                        IrValue *idx = ir_const_int(c->f, c->cur, q, ir_type_int(c->a,64,false));
                        IrValue *p   = ir_elem_ptr(c->f, c->cur, agg, idx, slot_ty->elem);
                        ir_store(c->f, c->cur, p, ir_const_int(c->f, c->cur, 0, slot_ty->elem));
                    }
                    ir_init_fact(c->f, c->cur, agg);
                } else if (init) {
                    // An initialiser shape we do not model. The aggregate IS initialised —
                    // that is what an initialiser means — but with content we cannot describe.
                    // Say exactly that: an opaque write over it, then the init fact. Marking
                    // the whole function incomplete threw away every unrelated proof too.
                    { IrValue *rd[1]; rd[0] = agg;
                      ir_opaque(c->f, c->cur, NULL, true, "aggregate-init", rd, 1);
                      ir_init_fact(c->f, c->cur, agg); }
                }
                break;
            }
            IrValue *slot = ir_alloca(c->f, c->cur, slot_ty);
            // A VECTOR local initialised from a bracket literal. Not the array path — a vector
            // is a VALUE, so it is built once and stored, not filled lane by lane. The literal
            // itself types as an array; the vector comes from the DECLARED slot type, which is
            // why this cannot be decided from the initializer alone.
            if (slot_ty->kind == IRT_VECTOR && s->as.var_stmt.expr
                && s->as.var_stmt.expr->kind == EXPR_ARRAY_LITERAL) {
                Expr *vi = s->as.var_stmt.expr;
                int n = 0; for (ExprList *el = vi->as.array_literal_expr.elements; el; el = el->next) n++;
                IrValue **lanes = arena_push_many_aligned(c->a, IrValue*, n > 0 ? n : 1);
                int k = 0;
                for (ExprList *el = vi->as.array_literal_expr.elements; el; el = el->next, k++)
                    { Expr *x = el->expr; lanes[k] = ir_lane_as(c, ir_lower_expr(c, x), slot_ty->elem, x); }
                ir_store(c->f, c->cur, slot, ir_struct_new(c->f, c->cur, slot_ty, lanes, n));
                IrLocal *vl = arena_push_aligned(c->a, IrLocal);
                *vl = (IrLocal){ .name = s->as.var_stmt.name, .slot = slot, .param_at = -1 };
                vl->next = c->locals; c->locals = vl;
                break;
            }
            // A stack VLA — `var a u8[n]`. It lowered to a SLICE SLOT WITH NO STORAGE and an
            // ASSUME that its length is n: the length was then known to the prover while the
            // data pointer stayed null, so `a[i] = 1` wrote through null and the program
            // SEGFAULTED on a program the analysis had just proven safe. An assumed fact with
            // no allocation behind it is exactly the shape this project treats as a hole.
            //
            // Allocate it. IR_ALLOCA with a COUNT operand is a dynamic frame allocation — a C
            // VLA, LLVM's `alloca T, n`, a Zig stack buffer — and the slice built over it
            // carries the length as a VALUE, so nothing has to be assumed at all.
            {   Type *dt = s->as.var_stmt.type;
                if (dt && dt->kind==TYPE_ARRAY && dt->array_len<0 && dt->size_expr
                    && slot_ty->kind==IRT_SLICE && !s->as.var_stmt.expr) {
                    IrValue *nv = ir_lower_expr(c, dt->size_expr);
                    if (nv && nv->type && nv->type->kind==IRT_INT) {
                        // ★ THE LENGTH IS AN OBLIGATION, NOT AN ASSUMPTION (I.118). A negative n
                        // was allocated as (size_t)n bytes and the slice given len (size_t)n:
                        // `var a u8[n]` with n = -1, then `if 5 < a.len { a[5] = 7 }`, was
                        // proven in bounds and wrote past the frame (ASan:
                        // dynamic-stack-buffer-overflow; -O2 silently). A signed length must be
                        // proven >= 0 here, where the storage is made; an unsigned one is.
                        if (nv->type->is_signed)
                            ir_assert_coded(c->f, c->cur, ir_icmp(c->f, c->cur, IR_CMP_SGE, nv,
                                            ir_const_int(c->f, c->cur, 0, nv->type)), 85);
                        IrType *el = slot_ty->elem ? slot_ty->elem : ir_type_int(c->a,8,false);
                        // ★ THE BYTE SIZE MUST NOT WRAP (I.121), AND MUST FIT AN isize (rz1). The
                        // storage is n * sizeof(T) bytes, computed in size_t: 2^62 + 1 i32 elements
                        // wrapped to 4 bytes while the slice kept len 2^62 + 1, so a guarded write
                        // was proven in bounds (Handwriting; ASan dynamic-stack-buffer-overflow). And
                        // a size past 2^63 - 1 is no object's: taken from the stack pointer it wraps
                        // the address, so `var a u8[n]` with n = 2^64 - 16 lay ABOVE the frame, and
                        // `a[40] = 7` under `if a.len > 40` wrote into it. A size that fits lies below,
                        // where the probe (emit_c.h) meets the guard page first. Lain does not compute
                        // C layouts, so the element's size is an UPPER bound (exact for a primitive);
                        // the obligation n <= ISIZE_MAX / bound is emitted only where n's own width
                        // times that bound could pass it.
                        {   __int128 esz = ir_size_upper(el, 0);
                            int nb = nv->type->bits - (nv->type->is_signed ? 1 : 0);
                            __int128 nmax = ((__int128)1 << nb) - 1;
                            __int128 lim = (__int128)INT64_MAX / (esz > 0 ? esz : 1);     // by division: no product overflows
                            if (nmax > lim) {
                                ir_assert_coded(c->f, c->cur, ir_icmp(c->f, c->cur,
                                                nv->type->is_signed ? IR_CMP_SLE : IR_CMP_ULE, nv,
                                                ir_const_int(c->f, c->cur, (int64_t)(uint64_t)lim, nv->type)), 1085);
                            } }
                        IrValue *base = ir_alloca_dyn(c->f, c->cur, el, nv);
                        ir_store(c->f, c->cur, slot, ir_make_slice(c->f, c->cur, base, nv, el));
                    }
                }
            }
            Expr *vinit = s->as.var_stmt.expr;
            // `var s = "hello"` — a MUTABLE binding initialised from a string literal needs
            // its OWN writable storage. IR_STR_CONST points at IMMUTABLE STATIC bytes (that
            // is the primitive's meaning, and the emitter honours it as a C string literal),
            // so binding a writable slice straight to it is a lie: the first `s[0] = c`
            // faulted. Materialise the copy the source semantics ask for.
            //
            // Two things fall out. The slice now roots in an ALLOCA, so escape analysis sees
            // the truth when one is returned; and an IMMUTABLE binding still points at the
            // static bytes, costing nothing — which is the right default under a
            // performance-first design law.
            if (vinit && vinit->kind == EXPR_STRING && s->as.var_stmt.is_mutable
                && slot_ty->kind == IRT_SLICE) {
                int32_t n = (int32_t)vinit->as.string_expr.length;
                const char *bytes = vinit->as.string_expr.value;
                IrType *u8t = ir_type_int(c->a, 8, false);
                IrType *arr = ir_type_new(c->a, IRT_ARRAY); arr->elem = u8t; arr->array_len = n+1;
                IrValue *buf = ir_alloca_array(c->f, c->cur, arr);
                IrType *idxt = ir_type_int(c->a, 64, false);
                for (int32_t k = 0; k <= n; k++) {         // includes the NUL sentinel
                    IrValue *ix = ir_const_int(c->f, c->cur, k, idxt);
                    IrValue *ch = ir_const_int(c->f, c->cur, k<n ? (unsigned char)bytes[k] : 0, u8t);
                    ir_store(c->f, c->cur, ir_elem_ptr(c->f, c->cur, buf, ix, u8t), ch);
                }
                IrValue *ln = ir_const_int(c->f, c->cur, n, idxt);
                IrValue *sl = ir_make_slice(c->f, c->cur, buf, ln, u8t);
                sl->type->sentinel = true;                     // its last store, above, is the 0
                ir_store(c->f, c->cur, slot, sl);
            } else if (vinit) {
                // `s u8[] = buf` — the DECLARED type's representation (see ir_coerce_repr). The
                // array's base pointer was stored into the slice slot: C that gcc rejects.
                irc_store(c, slot, ir_coerce_repr(c, ir_lower_expr(c, vinit), slot_ty, vinit));
            }
            ir_env_add(c, s->as.var_stmt.name, slot, NULL);
            break;
        }
        case STMT_ASSIGN: {   // (an `unsafe` store carries the same waiver — see below)
            // ★ `x op= e` FINDS x ONCE: the place, then e, then the old value read there, then the write. It is
            // `x = x op e` in the tree, over one node x; lowered as written, `a[next(var i)] += 1` called
            // next twice, read one element and wrote another. e runs before the read only where the order can
            // be seen (ir_may_act).
            { Expr *px = s->as.assign_stmt.target, *op = s->as.assign_stmt.expr;
              if (px && op && op->kind == EXPR_BINARY && op->as.binary_expr.left == px && !c->once_place) {
                  IrValue *pa = ir_lower_addr(c, px);
                  IrInstr *fp = ir_def_in_block(c->cur, pa);
                  IrValue *rv = ir_may_act(op->as.binary_expr.right) ? ir_lower_expr(c, op->as.binary_expr.right) : NULL;
                  if (ir_is_set_term(c->cur)) break;                     // e left the function
                  c->once_place = px; c->once_addr = pa;
                  c->once_base = fp && fp->op == IR_FIELD_PTR ? fp->operands[0] : NULL;
                  c->once_rhs = rv ? op->as.binary_expr.right : NULL; c->once_val = rv;
                  ir_lower_stmt(c, s);
                  c->once_place = c->once_rhs = NULL; c->once_addr = c->once_base = c->once_val = NULL;
                  break;
              } }
            // A write to a volatile place: one call (ir_volatile_access), never a plain store.
            if (sema_place_volatile(s->as.assign_stmt.target)) {
                Expr *tg = s->as.assign_stmt.target;
                IrType *tty = ir_lower_type(c, tg->type);
                if (!ir_vol_scalar(tty)) sema_volatile_refuse(tg, "a whole value written to");
                IrValue *addr = ir_lower_addr(c, tg);
                IrValue *rv = ir_lower_expr(c, s->as.assign_stmt.expr);
                rv = ir_coerce_repr(c, rv, tty, s->as.assign_stmt.expr);
                ir_volatile_access(c, tg, addr, tty, rv);
                break;
            }
            // WHOLE-ARRAY ASSIGNMENT has VALUE semantics — `c = a` copies, and C forbids array
            // `=`, so a single store would emit either broken C or a pointer aliasing the
            // source. Same element-wise copy as the copy-initialiser, for the same reason:
            // the length is a compile-time constant and every store is a fact.
            { Type *tt = s->as.assign_stmt.target ? s->as.assign_stmt.target->type : NULL;
              IrType *at = tt ? ir_lower_type(c, tt) : NULL;
              // sema does not always type an assignment's LHS, and the RHS is the same array
              // type by construction — so ask it when the target has nothing to say. ONLY then:
              // a target typed as a SLICE (`w.s = buf`) is not an array copy but a decay, and
              // asking the RHS here turned it into an element-wise copy into a slice of
              // unknown length — refused as E085 on a correct program.
              if (!at) {
                  Type *st2 = s->as.assign_stmt.expr ? s->as.assign_stmt.expr->type : NULL;
                  IrType *st3 = st2 ? ir_lower_type(c, st2) : NULL;
                  if (st3 && st3->kind == IRT_ARRAY) at = st3;
              }
              if (at && at->kind==IRT_ARRAY && at->array_len > 0) {
                  IrValue *dst = ir_lower_expr(c, s->as.assign_stmt.target);
                  // NOT keyed on the values' IR types: an array LOCAL decays to a base
                  // pointer typed `*T`, while an array FIELD carries `[N]T` — the model is
                  // uniform in behaviour, not in spelling. The DECLARED type is what says
                  // this is an array assignment.
                  if (dst && ir_copy_array(c, dst, s->as.assign_stmt.expr, at)) break;
              } }
            IrValue *addr = ir_lower_addr(c, s->as.assign_stmt.target);
            // Writing through a reference binding (`var r = f(var c); r = 42`) stores into the
            // referent, not over the pointer in r's slot: ir_lower_addr already resolves r to
            // the address it holds (ir_ref_binding_ptr). Without that the owner never saw the
            // write — D-38, which the AST emitter fixed first and the IR then reproduced.
            { IrInstr *tdef = (addr && c->cur) ? ir_def_in_func(c, addr) : NULL;
              IrValue *rv0 = ir_lower_expr(c, s->as.assign_stmt.expr);
              // The target's representation, read from the address: sema does not always type
              // an assignment's LHS, and the slot or field the address names always has one.
              // `w.s = buf` stored the array's base pointer into a slice.
              if (addr && addr->type && addr->type->kind==IRT_PTR && addr->type->elem)
                  rv0 = ir_coerce_repr(c, rv0, addr->type->elem, s->as.assign_stmt.expr);
              // ★ NOT WAIVED BY `unsafe`. Every read of the field ASSUMES the invariant (that is
              // what proves `b.cap - b.len` and `text[pos]`), and the C hands each assume to gcc
              // as `__builtin_unreachable`. Skipping the assert inside `unsafe` let
              // `unsafe { b.len = 4 }` over `cap = 2` compile, and a later `b.cap - b.len`
              // segfaulted at -O2 while -O0 printed the underflow (Handwriting, M15). Spec 18
              // waives only operations through a raw pointer in `unsafe` (uw1); an invariant is
              // part of the struct's type, which `unsafe` does not suspend.
              ir_lower_field_invariant_asserts(c, tdef, rv0);
              ir_store(c->f, c->cur, addr, rv0); }
            break;
        }
        case STMT_EXPR: {
            Expr *x = s->as.expr_stmt.expr;
            (void)ir_lower_expr(c, x);
            // ★ A `panic(...)` STATEMENT ENDS ITS PATH, and so does a call to a [noreturn]
            // function. `else panic(...)` set the block unreachable, but the statement form fell
            // through like any call, so after
            //     if s.len == 0 { panic("empty") }
            // the analysis still had s.len == 0 at `s[0]` and refused it (E085), while the spec
            // says panic never returns (its helper calls abort()).
            //
            // A [noreturn] callee was excluded as "an unchecked claim". Since 9cbe203 a body's
            // [noreturn] IS checked (E135: every return of it must be unreachable), so trusting
            // it is sound; partial correctness, and a cycle of [noreturn] functions never
            // returns either. An `extern [noreturn]` is BELIEVED, exactly as its effect row is,
            // and gcc already treats the code after it as unreachable. Without this, a
            // [noreturn] function could not end in `exit(1)` or in another [noreturn] function,
            // which E135's own message offers ("a call that does not return").
            if (x && x->kind == EXPR_CALL && x->as.call_expr.callee &&
                x->as.call_expr.callee->kind == EXPR_IDENTIFIER && !ir_is_set_term(c->cur)) {
                Decl *cd = x->as.call_expr.callee->decl;
                Id *nm = x->as.call_expr.callee->as.identifier_expr.id;
                if (!cd && nm && nm->length == 5 && strncmp(nm->name, "panic", 5) == 0)
                    ir_set_unreachable(c->cur);
                else if (cd && (cd->kind == DECL_FUNCTION || cd->kind == DECL_EXTERN_FUNCTION) &&
                         cd->as.function_decl.is_noreturn)
                    ir_set_unreachable(c->cur);
            }
            break;
        }
        case STMT_DEFER:
            // Recorded, not emitted: the body runs at every exit of this block, newest first.
            // Inside a deferred statement too, which is a scope like any other.
            if (c->ndefers == c->defers_cap) {
                int nc = c->defers_cap ? 2 * c->defers_cap : 16;
                Stmt **nd = arena_push_many_aligned(c->a, Stmt *, nc);
                IrLocal **ne = arena_push_many_aligned(c->a, IrLocal *, nc);
                bool *nu = arena_push_many_aligned(c->a, bool, nc);
                if (c->ndefers) memcpy(nd, c->defers, (size_t)c->ndefers * sizeof *nd);
                if (c->ndefers) memcpy(ne, c->defer_env, (size_t)c->ndefers * sizeof *ne);
                if (c->ndefers) memcpy(nu, c->defer_unsafe, (size_t)c->ndefers * sizeof *nu);
                c->defers = nd; c->defer_env = ne; c->defer_unsafe = nu; c->defers_cap = nc;
            }
            c->defer_env[c->ndefers] = c->locals;
            c->defer_unsafe[c->ndefers] = ir_cur_unsafe;
            c->defers[c->ndefers++] = s->as.defer_stmt.stmt;
            break;
        case STMT_RETURN: {
            // ★ THE VALUE FIRST, THEN THE DEFERS (df1), as `else return` and `try` below do,
            // and as Go, Zig and Swift do. The deferred statements ran first, so the cleanup
            // idiom read what its own defer had released:
            //     var f = F(fopen(p, "w"))
            //     defer close_f(mov f)
            //     return fputs("x", f.h)      // the C closed the FILE, then wrote to it
            // A defer that writes a variable the return reads no longer changes the result:
            // `var acc = 5; defer acc = acc + 1; return acc` returns 5.
            ir_return_expr(c, s->as.return_stmt.value);
            break;
        }
        case STMT_IF: {
            IrBlock *tb = ir_new_block(c->f), *jb = ir_new_block(c->f);
            IrBlock *eb = s->as.if_stmt.else_branch ? ir_new_block(c->f) : jb;
            c->truth_src = NULL; c->truth_val = NULL;
            ir_lower_cond_br(c, s->as.if_stmt.cond, tb, eb);   // expands `and`/`or` (refinement-preserving)
            Expr *tsrc = c->truth_src; IrValue *tval = c->truth_val;
            c->truth_src = NULL; c->truth_val = NULL;
            c->cur = tb;
            // NARROWING. `if x { use_it(x) }` over an optional sum makes `x` the PAYLOAD
            // inside the branch — the language's whole point in replacing `!= nil` guards.
            // The lowering passed the sum straight through, so the callee received a
            // two-variant struct where a pointer was declared. Rebinding the name for the
            // duration of the then-branch is what the front end's flow-narrowing means, said
            // in the IR: the env is a prepend-only list, so restoring the head unbinds it.
            IrLocal *saved = c->locals;
            Id *nid = NULL; IrLocal *norig = NULL;      // the narrowed name and its own binding (nr1)
            { Expr *cx = s->as.if_stmt.cond;
              if (cx && nr_narrowable(cx)) {
                  nid = cx->as.identifier_expr.id; norig = ir_env_find(c, nid);
                  // ★ THE VALUE, NOT ITS CELL (I.163). This read the local's SLOT, a pointer to
                  // the sum, so for a local nothing was rebound: invisible on a niche union, whose
                  // payload has the union's own C type, and wrong on a tagged one: `r i32 | Err(code
                  // i32) = ...; if r { return r }` returned the union where an i32 was declared
                  // (gcc refused it; --interpret returned 0 for 9). A union's value is its payload,
                  // variant 0, whenever `if x` holds (I.128); an optional sum's is its `some` variant.
                  // Only a sum is read here: `if b` on a bool rebinds nothing, and a read of it would
                  // be a dead load in the emitted C.
                  // And only a UNION is its value there (nb1; spec 7, `T | markers`): a declared sum is tested by
                  // `if o` and stays a sum, as sema types it. Rebound too, `if o { return g(o) }` passed g the payload.
                  // ★ THE VALUE THE TEST READ (ou1). Reading x again here was a second load of a
                  // local, and the test's own read had already taken an owned sum apart (a `case`
                  // escapes its scrutinee at the tag): `q mov *u8 | none = acquire()` then
                  // `if q { release(mov q) }` was a false E001 at the `if`, so an owned optional in a
                  // local could not be released. A `case` binds its payload from the value it
                  // tested; so does this, and the C reads the union once.
                  IrType *ct = cx->type && type_is_union(cx->type) ? ir_lower_type(c, cx->type) : NULL;
                  IrValue *cv = (ct && ct->kind == IRT_SUM) ? (tsrc == cx && tval ? tval : ir_lower_expr(c, cx)) : NULL;
                  int sk, nk;
                  if (cv && cv->type && ir_sum_optional_shape(cv->type, &sk, &nk))
                      ir_env_add(c, cx->as.identifier_expr.id, NULL,
                                 ir_sum_optional_payload(c, cv, sk));
                  else if (cv && cv->type && cv->type->kind == IRT_SUM && cv->type->n_fields >= 2 &&
                           cv->type->fields[0] && cv->type->field_names && cv->type->field_names[0] &&
                           cv->type->field_names[0]->length == 9 &&
                           memcmp(cv->type->field_names[0]->name, "__payload", 9) == 0)
                      ir_env_add(c, cx->as.identifier_expr.id, NULL,
                                 ir_sum_optional_payload(c, cv, 0));
                  else nid = NULL;
              } }
            if (nid && c->locals != saved) ir_lower_narrowed(c, s->as.if_stmt.then_body, nid, norig);
            else ir_lower_stmts(c, s->as.if_stmt.then_body);
            c->locals = saved;
            if (!ir_is_set_term(c->cur)) ir_set_br(c->cur, jb);
            if (s->as.if_stmt.else_branch) {
                c->cur = eb; ir_lower_stmts(c, s->as.if_stmt.else_branch);
                if (!ir_is_set_term(c->cur)) ir_set_br(c->cur, jb);
            }
            c->cur = jb;
            break;
        }
        case STMT_WHILE: {
            IrBlock *head = ir_new_block(c->f), *body = ir_new_block(c->f), *exit = ir_new_block(c->f);
            IrBlock *w_pre = c->cur;                 // the entry edge's block, for the invariants
            ir_set_br(c->cur, head);
            c->cur = head;
            // ★ THE CONDITION IS LOWERED AS CONTROL FLOW, NOT AS A VALUE — the same helper
            // `if` uses, and for the same reason. Materialising `A and B` as a bool builds a
            // temp slot written on two paths and a JOIN before the branch, so the fact from A
            // (established on the edge into B's block) is hulled against the path where A is
            // false. Measured: `while i < 100 { a[i] }` proves check-free and
            // `while i < 100 and s < 5 { a[i] }` does not — ANY `and` in a while guard lost
            // BOTH conjuncts, while the identical `and` in an `if` proved, because `if` was
            // already going through here. Short-circuiting through blocks puts each conjunct's
            // fact on its own edge, where a guard refinement can see it.
            //
            // The helper sets the terminator on the block the condition FINISHES in, which is
            // also what the previous code had to do by hand: a short-circuit condition leaves
            // `c->cur` past the header, and setting the terminator on `head` overwrote the edge
            // INTO those blocks — the loop then branched on a value nothing had computed, an
            // infinite loop, silently. `head` remains the loop header: the back edge from the
            // body still targets it, which is what the natural-loop detection keys on.
            // D-44: carry the SOURCE's `decreasing` clause onto the header. A written measure
            // is a claim the compiler defends wherever it appears — including in a `proc`,
            // where totality is not required and the sovereign engine would otherwise raise no
            // obligation at all. Without this the fact reached no analysis and three corpus
            // programs asserting a bad measure compiled.
            head->has_measure = s->as.while_stmt.measure_written;
            // D-49: record the guard's values so the measure can reuse them (see LowerCtx).
            int cse_save = c->cse_n; bool cse_rec_save = c->cse_recording;
            c->cse_n = 0; c->cse_recording = (s->as.while_stmt.measure_written != false);
            ir_lower_cond_br(c, s->as.while_stmt.cond, body, exit);
            c->cse_recording = false;
            IrBlock *oh=c->loop_head, *oe=c->loop_exit; int om=c->loop_defer_mark;
            IrValue *osc=c->loop_step_cell; IrType *ost=c->loop_step_ty; IrBlock *olt=c->loop_latch;
                c->loop_head=head; c->loop_exit=exit; c->loop_defer_mark=c->ndefers;
                c->loop_step_cell=NULL; c->loop_step_ty=NULL; c->loop_latch=NULL;   // continue: the header
            c->cur = body;
            // ── D-49: THE MEASURE IS AN EXPRESSION, AND IT HAS TO BE WELL-DEFINED ────────
            // A written `decreasing` is a claim the compiler defends (D-44), and a claim that
            // is not well-defined defends nothing: `while i > 0 decreasing n - i` UNDERFLOWS at
            // n == 0, and `n - i` is SIZE_MAX rather than a measure. The IR recorded only THAT
            // a measure existed, never WHAT it was, so the sovereign engine had nothing to say
            // and the legacy overflow path was the only thing catching it.
            //
            // Lowering it puts the expression under the ordinary arithmetic obligations with no
            // special case. Two things about WHERE and HOW, both measured rather than guessed:
            //
            //   IN THE BODY, UNDER THE GUARD. At the header the measure had to be well-defined
            //   on the EXIT path too, where `i < n` does not hold — 8 over-rejections, since
            //   `decreasing n - i` is the commonest measure in the corpus. A measure's job is
            //   to fall on each ITERATION, so where it must be defined is where one happens.
            //
            //   REUSING THE GUARD'S VALUES. Lowering it fresh re-computes shared subexpressions
            //   (`while i < n / 2 decreasing n / 2 - i` builds a SECOND `n / 2`), and a
            //   relational domain relates VALUES, not syntax — so the octagon could not connect
            //   the measure's copy to the one the guard bounds `i` against. The cse memo above
            //   makes both spellings denote one value.
            //
            // The value is discarded; only its obligations matter. Nothing is stored, so no
            // analysis sees a new write and the loop's shape is unchanged.
            // NOT WAIVED BY `unsafe`. The measure is compile-time only (LANGUAGE.md), a value for
            // the proof: inside an `unsafe` block the block's waive pass made `decreasing 4 - i`
            // a WRAPPING subtraction, which no judge reads as a measure (E082), while the same
            // loop with the clause dropped ranked. Its instructions are marked, and STMT_UNSAFE
            // skips them: the subtraction stays checked, its no-underflow obligation the
            // measure's non-negativity, as in safe code. (Since uw1 the pass waives no arithmetic;
            // a measure through a raw pointer stays owed all the same.)
            if (s->as.while_stmt.measure_written && s->as.while_stmt.measure) {
                IrBlock *mb0 = c->cur; IrInstr *mt0 = mb0 ? mb0->instrs_tail : NULL;
                int32_t mnb0 = c->f->next_block_id;
                bool unsafe_was = c->unsafe; c->unsafe = false;   // nor flagged as it is built
                head->measure_val = ir_lower_expr(c, s->as.while_stmt.measure);   // I.74: kept
                c->unsafe = unsafe_was;
                for (IrInstr *i = (mt0 ? mt0->next : (mb0 ? mb0->instrs : NULL)); i; i = i->next) i->measure = true;
                for (IrBlock *b = c->f->blocks; b; b = b->next)
                    if (b->id >= mnb0) for (IrInstr *i = b->instrs; i; i = i->next) i->measure = true;
            }
            c->cse_n = cse_save; c->cse_recording = cse_rec_save;
            ir_lower_stmts(c, s->as.while_stmt.body);
            if (!ir_is_set_term(c->cur)) ir_set_br(c->cur, head);
            c->loop_head=oh; c->loop_exit=oe; c->loop_defer_mark=om;
            c->loop_step_cell=osc; c->loop_step_ty=ost; c->loop_latch=olt;
            ir_ct_loop(c, w_pre, head, s->as.while_stmt.invariants);   // `invariant` clauses (spec 09)
            c->cur = exit;
            ir_while_init_fact(c, s);
            break;
        }
        case STMT_FOR: {
            Expr *it = s->as.for_stmt.iterable;
            Id *vn = s->as.for_stmt.value_name, *xn = s->as.for_stmt.index_name;
            if (s->as.for_stmt.invariants && !(it && it->kind == EXPR_RANGE)) {   // fail closed
                Expr *at = s->as.for_stmt.invariants->expr;
                fprintf(stderr, "[E141] Error Ln %li, Col %li: an `invariant` is supported on a `while` loop and on a "
                        "`for` over a range in this version, not on a `for` over an array or a slice\n",
                        (long)at->line, (long)at->col);
                diagnostic_show_line(at->line, at->col);
                exit(1);
            }
            IrType *usz = ir_type_int(c->a, 64, false);
            if (it && it->kind == EXPR_RANGE) {
                // for i in lo..hi { body }  ⇒  i=lo; while i <(=) hi { body; i=i+1 }
                Expr *lo_e=it->as.range_expr.start, *hi_e=it->as.range_expr.end;
                // ★ The counter takes the type of the BOUND, not of the start. `for i in
                // 0..out.len` was typing `i` from the literal `0`, so an i32 counter got
                // compared against a usize length; nothing bounds a length below INT32_MAX,
                // so `i + 1` can genuinely leave i32 and the overflow check refuses it —
                // correctly, on the most ordinary loop in the language. The A1 survey
                // measured this shape at 12% of every unproven obligation in the corpus.
                // The bound already carries the right type; the counter just was not asking.
                IrType *ity = hi_e ? ir_lower_type(c, hi_e->type) : NULL;
                if (!ity || ity->kind!=IRT_INT)
                    ity = lo_e ? ir_lower_type(c, lo_e->type) : usz;
                if (!ity || ity->kind!=IRT_INT) ity = usz;
                // ...without the bound's REFINEMENT: over `0..p.n`, p.n `u32 <= 8`, the counter ends at p.n, and at 9 over
                // `0..=p.n`. `i + 1` was a value of the refined type that nothing established (rf2c). `i < p.n` says the rest.
                ity = ir_unrefined(c, ity);
                IrValue *icell = ir_alloca(c->f, c->cur, ity);
                irc_store(c, icell, lo_e ? ir_lower_expr(c, lo_e) : ir_const_int(c->f,c->cur,0,ity));
                ir_env_add(c, vn, icell, NULL);                 // i reads/writes its cell
                // `for i, val in 0..5` binds BOTH names to the counter — over a range the
                // index and the value are the same quantity, which is what the old backend
                // emits (`size_t i = __i0; int val = (int)__i0;`). The second name was simply
                // never bound, so it read whatever `i` meant outside the loop and printed 0
                // every iteration.
                if (xn) ir_env_add(c, xn, icell, NULL);
                // The upper bound is evaluated ONCE, before the loop, after the lower (spec 8.3), as
                // `lo` is: lowered inside `head` it ran on every trip, so `for i in 0..n { n = n -% 1 }`
                // ran 3 trips of 6, an extern bound (`strlen`) ran per trip, and a bound by a call was
                // no loop-invariant value to the termination engine (E011 on `0..cnt(t)`).
                IrValue *hi = hi_e ? ir_lower_expr(c, hi_e) : ir_const_int(c->f,c->cur,0,ity);
                IrBlock *head=ir_new_block(c->f), *body=ir_new_block(c->f), *exit=ir_new_block(c->f);
                IrBlock *f_pre = c->cur;             // the entry edge's block, for the invariants
                ir_set_br(c->cur, head); c->cur = head;
                IrValue *iv = ir_load(c->f, head, icell, ity);
                // ★ THE COUNTER'S SIGNEDNESS PICKS THE PREDICATE. This was ULT/ULE for every counter,
                // and a counter takes the bounds' type (i32 for literals). The interpreter, the IR's
                // meaning, compares a ULT as uint64, so `for i in -3..2` never ran there, and the
                // analysis agreed: `a[i]` in the body was proven in bounds. The C compared signed and
                // ran it from -3 (a[-3] read, ASan stack-buffer-overflow).
                bool sgn = ity->kind == IRT_INT && ity->is_signed;
                IrCmp lt = it->as.range_expr.inclusive ? (sgn ? IR_CMP_SLE : IR_CMP_ULE) : (sgn ? IR_CMP_SLT : IR_CMP_ULT);
                IrValue *cond = ir_icmp(c->f, head, lt, iv, hi);
                ir_set_br_cond(head, cond, body, exit);
                IrBlock *oh=c->loop_head, *oe=c->loop_exit; int om=c->loop_defer_mark;
                IrValue *osc=c->loop_step_cell; IrType *ost=c->loop_step_ty; IrBlock *olt=c->loop_latch;
                c->loop_head=head; c->loop_exit=exit; c->loop_defer_mark=c->ndefers;
                c->loop_step_cell=icell; c->loop_step_ty=ity; c->loop_latch=NULL;
                c->cur = body; ir_lower_stmts(c, s->as.for_stmt.body);
                ir_lower_for_step(c, head);
                c->loop_head=oh; c->loop_exit=oe; c->loop_defer_mark=om;
                c->loop_step_cell=osc; c->loop_step_ty=ost; c->loop_latch=olt;
                ir_ct_loop(c, f_pre, head, s->as.for_stmt.invariants);    // `invariant` clauses (spec 09)
                c->cur = exit;
                // ★ A LOOP THAT FILLS EVERY ELEMENT IS A WHOLE-INITIALISATION.
                // `for k in 0..8 { a[k] = e }` over `a i32[8]` writes every slot, but
                // definite-init is a MUST analysis over a per-element lattice and the store is
                // at a symbolic index, so it learned nothing and `a[7]` afterwards was [E005].
                // The comprehension form already states the fact with IR_INIT; a fill loop is
                // the same fact written differently, and fuzz_init.sh measured it as the ONLY
                // over-strict shape it could produce (8 of 8 in a 60-program run).
                //
                // Recognised narrowly, because the fact is unconditional: the range must start
                // at 0 and end at the array's own length, a top-level statement of the body
                // must assign that array indexed by the loop counter, and nothing in the body
                // may break or continue this loop. A conditional store, a `break`, a `continue`
                // or a different index all fall out and the loop stays unproven — which is the
                // safe direction.
                ir_forloop_init_fact(c, s, lo_e, hi_e, it->as.range_expr.inclusive);
                break;
            }
            // for v in arr { body }  ⇒  i=0; while i<arr.len { v=arr[i]; body; i=i+1 }
            IrValue *av = ir_lower_expr(c, it);
            IrType  *aty = it ? ir_lower_type(c, it->type) : NULL;
            IrType  *elem = aty && aty->elem ? aty->elem : ir_type_int(c->a,32,true);
            bool is_slice = av->type && av->type->kind==IRT_SLICE;
            int64_t alen = (it && it->type && it->type->kind==TYPE_ARRAY) ? it->type->array_len : -1;
            IrValue *icell = ir_alloca(c->f, c->cur, usz);
            ir_store(c->f, c->cur, icell, ir_const_int(c->f,c->cur,0,usz));
            IrValue *vcell = ir_alloca(c->f, c->cur, elem);
            ir_env_add(c, vn, vcell, NULL);
            if (xn) ir_env_add(c, xn, icell, NULL);
            IrBlock *head=ir_new_block(c->f), *body=ir_new_block(c->f), *exit=ir_new_block(c->f);
            ir_set_br(c->cur, head); c->cur = head;
            IrValue *iv = ir_load(c->f, head, icell, usz);
            IrValue *len = is_slice ? ir_slice_len(c->f, head, av)
                         : ir_const_int(c->f, head, alen>=0?alen:0, usz);
            ir_set_br_cond(head, ir_icmp(c->f,head,IR_CMP_ULT,iv,len), body, exit);
            IrBlock *oh=c->loop_head, *oe=c->loop_exit; int om=c->loop_defer_mark;
            IrValue *osc=c->loop_step_cell; IrType *ost=c->loop_step_ty; IrBlock *olt=c->loop_latch;
                c->loop_head=head; c->loop_exit=exit; c->loop_defer_mark=c->ndefers;
                c->loop_step_cell=icell; c->loop_step_ty=usz; c->loop_latch=NULL;
            c->cur = body;
            IrValue *iv2 = ir_load(c->f, body, icell, usz);
            IrValue *dat = is_slice ? ir_slice_data(c->f, body, av, elem) : av;
            IrValue *ep  = ir_elem_ptr(c->f, body, dat, iv2, elem);
            ir_store(c->f, body, vcell, ir_load(c->f, body, ep, elem));   // v = arr[i]
            ir_lower_stmts(c, s->as.for_stmt.body);
            ir_lower_for_step(c, head);
            c->loop_head=oh; c->loop_exit=oe; c->loop_defer_mark=om;
            c->loop_step_cell=osc; c->loop_step_ty=ost; c->loop_latch=olt; c->cur = exit;
            break;
        }
        case STMT_MATCH: {
            // Integer/char match on literal + range patterns, or a SUM match on the tag —
            // both lower to the same if-chain, because a sum's discriminant is an
            // ordinary integer (local/internal/design/ir_sum_types.md §3). That is the
            // whole point of not modelling the niche: arm selection is a comparison the
            // numeric domain can reason about.
            Expr *val = s->as.match_stmt.value;
            Type *vt = val ? val->type : NULL;
            IrValue *v = NULL; IrType *sumty = NULL; bool scalar_ok = false;
            IrType *vty = ir_lower_type(c, vt);
            bool string_ok = ir_is_u8_string_type(vty);
            { if (vty && vty->kind == IRT_SUM) sumty = vty;
              // ★ ASK THE LOWERED TYPE, NOT THE AST SHAPE. This read `int_width_cache>0`, so a
              // `bool` scrutinee — not an integer, no width — made the whole function
              // `incomplete`, which SUPPRESSES EVERY PROOF OVER IT. It was the last incomplete
              // function in the corpus (`bool_exhaustive_pass.ln`, spec §15.4). The arm chain
              // below needs nothing special: a scalar arm is an `IR_CMP_EQ`, which a bool
              // supports. Asking the IR type is also the question lowering should ask — what can
              // be matched on is a property of the IR, and re-deriving it from AST fields is how
              // the two drift apart.
              scalar_ok = vty && (vty->kind == IRT_INT || vty->kind == IRT_BOOL); }
            if (!sumty && !scalar_ok && !string_ok) {
                ir_incomplete(c, "a `case` on a scrutinee of this type"); break;
            }
            v = ir_lower_expr(c, val);
            IrValue *mborrow = s->as.match_stmt.is_borrowed ? ir_mark_lent_scrutinee(c, v, val) : NULL;
            if (sumty && !(v && v->type && v->type->kind==IRT_SUM)) { ir_incomplete(c,"enum-match"); break; }
            IrStrScrut ss = {0};
            if (string_ok) ir_string_scrutinee(c, v, vty, &ss);
            // `case &x` is a NON-CONSUMING match: it borrows the scrutinee for the whole
            // construct. Nothing in the arms reads that borrow, so a liveness-derived region
            // would be empty and `42: x = 99` would look legal — the loan has to be stated.
            if (!mborrow && s->as.match_stmt.is_borrowed && val && val->kind == EXPR_IDENTIFIER) {
                IrLocal *ml = ir_env_find(c, val->as.identifier_expr.id);
                if (ml && ml->slot) mborrow = ml->slot;
            }
            if (mborrow) ir_borrow_begin(c->f, c->cur, mborrow);
            IrValue *tagv = sumty ? ir_sum_tag(c->f, c->cur, v) : NULL;
            IrBlock *join = ir_new_block(c->f);
            StmtMatchCase *elsec = NULL;
            uint64_t matched = 0;          // which variants the arms selected (for `else`)
            IrBlock *last = NULL;          // the body of the last arm with a pattern
            for (StmtMatchCase *cs = s->as.match_stmt.cases; cs; cs = cs->next) {
                if (!cs->patterns) { elsec = cs; continue; }
                IrBlock *body = last = ir_new_block(c->f);
                int bound_k = -1, bare_k = -1; Expr *bound_pat = NULL;
                for (ExprList *p = cs->patterns; p; p = p->next) {   // OR of this case's patterns
                    Expr *pe = p->expr;
                    IrBlock *nxt = ir_new_block(c->f);
                    if (sumty) {
                        // `Circle(rad)` / `Point` — select on the tag. The payload bindings are
                        // materialised in the BODY, where the tag is known, so IR_SUM_PAYLOAD
                        // is only ever emitted under its own variant.
                        Expr *pv = (pe->kind==EXPR_CALL) ? pe->as.call_expr.callee : pe;
                        Decl *ed = NULL;
                        if (sumty->sname) { Id tn; tn.name=sumty->sname->name; tn.length=sumty->sname->length;
                                            ed = ir_find_enum_decl(c, &tn); }
                        int k = ed ? ir_variant_index(ed, ir_variant_name_of(pv), true) : -1;
                        if (k < 0) {
                            if (pe->line) { ir_cur_line = pe->line; ir_cur_col = pe->col; }
                            ir_incomplete(c, "a pattern that names no variant of the scrutinee"); ir_set_br(c->cur, body); c->cur = nxt; continue;
                        }
                        Variant *vk = ed->as.enum_decl.variants; for (int q = 0; vk && q < k; q++) vk = vk->next;
                        int na; ExprList **arms = case_arms_of_stmt(s->as.match_stmt.cases, &na);
                        if (k < 64 && vk && case_variant_covered(vk, arms, na, NULL, NULL)) matched |= (uint64_t)1 << k;   // all of it, not a part (hole 112)
                        if (pe->kind==EXPR_CALL && !cs->patterns->next) { bound_k = k; bound_pat = pe; } else bare_k = k;
                        IrValue *kc = ir_const_int(c->f, c->cur, k, ir_type_int(c->a,32,true));
                        IrValue *eq = ir_icmp(c->f, c->cur, IR_CMP_EQ, tagv, kc);
                        ir_match_branch(c, sumty, k, pe, v, eq, body, nxt);
                        c->cur = nxt;
                        continue;
                    }
                    if (string_ok) {   // the front end allows only string literals here (E012)
                        if (pe->kind == EXPR_STRING) ir_match_string(c, &ss, pe, body, nxt);
                        else { ir_incomplete(c, "a pattern that is not a string literal"); ir_set_br(c->cur, nxt); }
                        c->cur = nxt;
                        continue;
                    }
                    if (pe->kind == EXPR_RANGE) {
                        Expr *loe=pe->as.range_expr.start, *hie=pe->as.range_expr.end;
                        IrBlock *hitest = ir_new_block(c->f);
                        if (loe){ IrValue *ge=irc_icmp(c,IR_CMP_SGE,v,ir_lower_expr(c,loe)); ir_set_br_cond(c->cur,ge,hitest,nxt); }
                        else ir_set_br(c->cur, hitest);
                        c->cur = hitest;
                        if (hie){ IrCmp cc=pe->as.range_expr.inclusive?IR_CMP_SLE:IR_CMP_SLT; IrValue *le=irc_icmp(c,cc,v,ir_lower_expr(c,hie)); ir_set_br_cond(c->cur,le,body,nxt); }
                        else ir_set_br(c->cur, body);
                    } else {
                        IrValue *eq=irc_icmp(c,IR_CMP_EQ,v,ir_lower_expr(c,pe));
                        ir_set_br_cond(c->cur,eq,body,nxt);
                    }
                    c->cur = nxt;
                }
                IrBlock *ftblk = c->cur;   // where control lands if no pattern matched
                c->cur = body;
                IrLocal *saved = c->locals;             // arm-local payload bindings
                if (sumty && bare_k >= 0 && !cs->patterns->next) ir_project_unbound_payload(c, sumty, v, bare_k, 0);
                if (bound_k >= 0 && bound_pat) {
                    IrType *pl = (bound_k < sumty->n_fields) ? sumty->fields[bound_k] : NULL;
                    int j=0;
                    for (ExprList *a = bound_pat->as.call_expr.args; a; a = a->next, j++) {
                        Id *bn = a->expr && a->expr->kind==EXPR_IDENTIFIER
                               ? a->expr->as.identifier_expr.id : NULL;
                        if (!bn || !pl || j >= pl->n_fields) continue;
                        // a nested variant NAME tested the payload; binding it here would
                        // shadow the variant with the value it was testing for
                        if (ir_nested_variant_index(c, pl->fields[j], a->expr) >= 0) continue;
                        IrValue *pvv = ir_sum_payload(c->f, c->cur, v, bound_k, j, pl->fields[j]);
                        ir_env_add(c, bn, NULL, pvv);   // a read-only binding, not a slot
                    }
                    if (ir_scrutinee_lent(c, val, s->as.match_stmt.is_borrowed)) ir_lend_payloads(c, saved);
                    else if (ir_scrutinee_owned(c, val)) ir_home_payloads(c, saved);
                    if (!cs->patterns->next) ir_project_unbound_payload(c, sumty, v, bound_k, j);
                }
                ir_lower_stmts(c, cs->body);
                c->locals = saved;
                if (!ir_is_set_term(c->cur)) ir_set_br(c->cur, join);
                c->cur = ftblk;
            }
            if (elsec) {
                // ★ NARROWING IN THE `else` ARM. Once every other variant has its own arm, the
                // scrutinee here can only be the remaining one — so `case r { NotFound: … 
                // Denied: … else: printf("%s", r) }` means the PAYLOAD, and passing the whole
                // sum printed `(null)`. Same rule as `if x` over an optional, arrived at from
                // the other side: exclusion is narrowing too. Only when exactly ONE variant is
                // left and it carries a payload; anything else is still the sum.
                IrLocal *esaved = c->locals;
                IrLocal *eorig = (val && nr_narrowable(val)) ? ir_env_find(c, val->as.identifier_expr.id) : NULL;
                if (sumty && val && nr_narrowable(val) && sumty->n_fields <= 64) {
                    int rem = -1, nrem = 0;
                    for (int q=0; q<sumty->n_fields; q++)
                        if (!((matched >> q) & 1u)) { rem = q; nrem++; }
                    if (nrem == 1 && rem == 0 && sumty->fields[rem] && ir_sum_is_union(c, sumty))
                        ir_env_add(c, val->as.identifier_expr.id, NULL,
                                   ir_sum_optional_payload(c, v, rem));
                }
                if (c->locals != esaved) ir_lower_narrowed(c, elsec->body, val->as.identifier_expr.id, eorig);
                else ir_lower_stmts(c, elsec->body);
                c->locals = esaved;
            }
            // Without an `else` the arms cover every value (E014), so there is no path past them. There was one: a
            // pointer released in every arm was "consumed on some paths but not others" (E016).
            else if (last && !ir_is_set_term(c->cur)) ir_set_no_arm(c->cur, last, sumty);
            if (!ir_is_set_term(c->cur)) ir_set_br(c->cur, join);
            c->cur = join;
            if (mborrow) ir_borrow_end(c->f, c->cur, mborrow);   // the scoped loan ends here
            break;
        }
        case STMT_BREAK: case STMT_CONTINUE: {
            // Both LEAVE the loop body, so both run the defers it registered — in reverse,
            // like any other block exit. Without this a `continue` skipped them entirely.
            // Inside a deferred statement the loop is inside it too (E138), so its mark is above
            // the statement's own and this replays only what that loop's body registered.
            if (c->ndefers > c->loop_defer_mark) ir_lower_replay_defers(c, c->loop_defer_mark);
            IrBlock *tgt = (s->kind==STMT_BREAK) ? c->loop_exit : ir_loop_continue_target(c);
            if (tgt) ir_set_br(c->cur, tgt);
            break;
        }
        case STMT_ASSERT: {
            // The two IR primitives the language could not previously reach. An `assert` is an
            // OBLIGATION the numeric analysis must discharge (and reports if it cannot); an
            // `assume` is a GIVEN it may use. Same node, opposite directions.
            // ★ Its predicate is a CONTRACT, stated as ghost code: proved or trusted, never run (ap1).
            // It was lowered as an expression of the program, so `assert say(1) == 1` printed and
            // `assert set(var x) == 0` changed x, against spec 6.8 ("costs nothing at run time").
            if (ir_no_asserts) break;
            IrCtEnv E; memset(&E, 0, sizeof E); E.fn = c->fdecl;
            ir_ct_state(c, &E, s->as.assert_stmt.cond, s->as.assert_stmt.is_assume ? -1 : 112, true);
            break;
        }
        case STMT_UNSAFE: {
            // The body is lowered as anywhere else, and then its operations through a raw pointer
            // are WAIVED (ir_waive, ir_waivable; uw1), and nothing else. `unsafe` is lexical, so
            // the region is "this block from here on, plus every block created while inside".
            // A narrowing, an overflow, an index into an array or a slice, a divisor and a
            // return's narrowing are owed in it as outside it.
            bool o=c->unsafe; c->unsafe=true;
            bool outer = ir_cur_unsafe; ir_cur_unsafe = true;
            IrBlock *b0 = c->cur; IrInstr *t0 = b0 ? b0->instrs_tail : NULL;
            int32_t nb0 = c->f->next_block_id;
            ir_lower_stmts(c, s->as.unsafe_stmt.body);
            ir_cur_unsafe = outer;
            int nvar = c->f->next_value_id > 0 ? c->f->next_value_id : 1;
            IrInstr **def = calloc((size_t)nvar, sizeof(IrInstr *));
            if (!def) { fprintf(stderr, "internal error: out of memory lowering an `unsafe` block\n"); exit(70); }
            for (IrBlock *b = c->f->blocks; b; b = b->next)
                for (IrInstr *i = b->instrs; i; i = i->next)
                    if (i->result && i->result->id >= 0 && i->result->id < nvar) def[i->result->id] = i;
            isize wl0 = ir_waive_line; ir_waive_line = s->line > 0 ? s->line : 1;
            for (IrInstr *i = (t0 ? t0->next : (b0 ? b0->instrs : NULL)); i; i = i->next)
                if (!i->measure && ir_waivable(def, nvar, i)) ir_waive(i);
            for (IrBlock *b = c->f->blocks; b; b = b->next)
                if (b->id >= nb0) for (IrInstr *i = b->instrs; i; i = i->next)
                    if (!i->measure && ir_waivable(def, nvar, i)) ir_waive(i);
            ir_waive_line = wl0;
            free(def);
            c->unsafe=o; break;
        }
        // ── comptime `if`: the FRONT END already chose, and lowering must honour the choice ──
        // Dead-branch elimination, decided by sema (`is_taken`) and mirrored by the old emitter
        // since it existed. The IR had no case at all, so the statement fell into the default
        // below and made the whole function `incomplete` — which is fail-closed and therefore
        // sound, but it meant the SELECTED BRANCH WAS ABSENT FROM THE IR. The new backend then
        // faithfully emitted a program missing a line the old one printed (`emit_gate`'s
        // `comptime_if_pass`: old prints "Running on Linux\nDone", new prints "Done").
        //
        // It is not a codegen bug and it was never in the emitter: an IR that claims to be the
        // semantic authority cannot omit a statement the program executes. Lowering the taken
        // branch INLINE is also the honest representation — after the choice there is no
        // branch left, which is exactly what `comptime` means.
        case STMT_COMPTIME_IF: {
            if (!s->as.comptime_if_stmt.evaluated) {   // sema must have decided; say so if not
                ir_incomplete(c, "comptime-if-unevaluated"); break;
            }
            StmtList *taken = s->as.comptime_if_stmt.is_taken
                            ? s->as.comptime_if_stmt.then_body
                            : s->as.comptime_if_stmt.else_branch;   // NULL else ⇒ nothing at all
            if (taken) ir_lower_stmts(c, taken);
            break;
        }
        // `use path as name` in a function body: implementation-defined in spec 16, and this
        // implementation does not model it (the alias resolved to a C name, an AST-emitter
        // leftover). Refused at the statement (ir_emit_refuse_opaque).
        case STMT_USE: ir_incomplete(c, "a `use` statement in a function body"); break;
        default: ir_incomplete(c, "unhandled-stmt"); break;
    }
}
// `defer` is BLOCK-scoped, not function-scoped. The old backend emits the deferred call at
// the end of the block that registered it — `defer printf("2")` inside an `if` prints before
// the statement after the `if` — and the lowering was written on the opposite assumption, so
// every nested defer ran too late and in the wrong order (`12-3` became `1-23`, and a defer
// inside a loop body ran once at the end instead of once per iteration).
//
// A block records the stack depth it started at, replays what IT registered on the way out,
// and pops back. A `return` still flushes EVERYTHING (an exit leaves every scope at once), so
// the replay here is skipped when control has already left.
static void ir_lower_stmts(LowerCtx *c, StmtList *body) {
    int mark = c->ndefers;
    StmtList *outer = c->stmt_list;
    c->stmt_list = body;
    for (StmtList *b = body; b && !ir_is_set_term(c->cur); b = b->next) ir_lower_stmt(c, b->stmt);
    c->stmt_list = outer;
    if (c->ndefers > mark && !ir_is_set_term(c->cur)) ir_lower_replay_defers(c, mark);
    if (c->ndefers > mark) c->ndefers = mark;
}
// A narrowed body (nr1): `id` is bound to its payload from the entry, and from the first statement
// that may write it (nr_stmt_writes, the front end's predicate) to its own binding `orig` again, so
// a read after the write reads the variable, not the payload taken at the entry.
static void ir_lower_narrowed(LowerCtx *c, StmtList *body, Id *id, IrLocal *orig) {
    int mark = c->ndefers;
    bool ended = !id || !orig;
    for (StmtList *b = body; b && !ir_is_set_term(c->cur); b = b->next) {
        if (!ended && nr_stmt_writes(b->stmt, id)) {
            IrLocal *l = arena_push_aligned(c->a, IrLocal);
            *l = *orig; l->next = c->locals; c->locals = l;
            ended = true;
        }
        ir_lower_stmt(c, b->stmt);
    }
    if (c->ndefers > mark && !ir_is_set_term(c->cur)) ir_lower_replay_defers(c, mark);
    if (c->ndefers > mark) c->ndefers = mark;
}

// Emit `assume(param OP const)` for a scalar param's refinement (`n u32 < 4096`).
// This is where a front-end refinement ENTERS the IR as a verifiable fact — the IR
// then owns it; no analysis re-reads the AST. (Sovereignty: lowering is the adapter.)
static void ir_lower_param_refinements(LowerCtx *c, IrValue *pv, Type *pty, Decl *pdecl, int pk) {
    if (!pv || !pv->type || pv->type->kind != IRT_INT || !pdecl) return;
    (void)pty;
    bool sgn = pv->type->is_signed;
    int cj = -1;
    for (ExprList *cn = pdecl->as.variable_decl.constraints; cn; cn = cn->next) {
        Expr *con = cn->expr;
        cj++;
        int32_t mk = (pk >= 0 && pk < 256 && cj < 256) ? IR_CT_POS(IR_CT_REF, (pk << 8) | cj) : 0;
        if (!con || con->kind != EXPR_BINARY) continue;
        Expr *rhs = con->as.binary_expr.right;
        IrCmp cmp;
        // `b i32 != 0` — a DISEQUALITY refinement. It was skipped along with `==`, so the
        // commonest precondition in the language (`!= 0` on a divisor) never reached the IR at
        // all. The numeric domain cannot hold a hole in an interval, but the IR can still
        // STATE the fact, and the division check reads it — the same shape as a guard, said at
        // the entry instead of on an edge.
        if (con->as.binary_expr.op == TOKEN_BANG_EQUAL) {
            IrValue *rvn = ir_lower_refinement_rhs(c, rhs, pv->type);
            if (rvn && rvn->type && rvn->type->kind==IRT_INT)
                { IrValue *cv = ir_icmp(c->f, c->cur, IR_CMP_NE, pv, rvn);
                  ir_ct_mark = mk; ir_assume(c->f, c->cur, cv); ir_ct_mark = 0; }
            continue;
        }
        if (con->as.binary_expr.op == TOKEN_EQUAL_EQUAL) {           // `n u32 == 4`: the dual of
            IrValue *rve = ir_lower_refinement_rhs(c, rhs, pv->type);   // the call-site EQ assert
            if (rve && rve->type && rve->type->kind==IRT_INT)
                { IrValue *cv = ir_icmp(c->f, c->cur, IR_CMP_EQ, pv, rve);
                  ir_ct_mark = mk; ir_assume(c->f, c->cur, cv); ir_ct_mark = 0; }
            continue;
        }
        if (!ir_tok_cmp(con->as.binary_expr.op, sgn, &cmp)) continue;
        IrValue *rv = ir_lower_refinement_rhs(c, rhs, pv->type);   // literal / a.len / param
        if (rv && rv->type && rv->type->kind==IRT_INT)
            { IrValue *cv = ir_icmp(c->f, c->cur, ir_bound_cmp(cmp, pv, rv), pv, rv);
              ir_ct_mark = mk; ir_assume(c->f, c->cur, cv); ir_ct_mark = 0; }
    }
}

// A written row, as the IR's: bit by bit, so a future difference between the two enums is a
// compile error or a missing effect here, never a wrong one.
static IrEffect ir_row_of(EffectSet e) {
    IrEffect r = 0;
    if (e & EFFECT_DIVERGE) r |= IR_EFFECT_DIVERGE;
    if (e & EFFECT_RAISES)  r |= IR_EFFECT_RAISES;
    if (e & EFFECT_IO)      r |= IR_EFFECT_IO;
    if (e & EFFECT_ALLOC)   r |= IR_EFFECT_ALLOC;
    return r;
}


// ── I.206: a written FUNCTION measure, as a ghost tree over the entry parameters ────────────
// IrFunc.measure_val says why it is a ghost. Lowered by hand rather than by ir_lower_expr: the
// general lowering may open blocks (a short-circuit, an `if` expression) and reads a parameter
// through its slot when it has one, and neither belongs outside the CFG. What it states is the
// arithmetic a measure is made of, over ONE integer type (a literal takes its partner's type),
// every operation CHECKED, as the source's own arithmetic is: the judge owes each one well-defined
// at a recursive call. Anything else returns NULL, and the function's measure is not stated.
static bool ir_ghost_same_int(const IrType *a, const IrType *b) {
    return a && b && a->kind == IRT_INT && b->kind == IRT_INT && a->bits == b->bits && a->is_signed == b->is_signed;
}
static IrValue *ir_lower_ghost_measure(LowerCtx *c, Expr *e, IrType *want) {
    if (!e) return NULL;
    switch (e->kind) {
        case EXPR_IDENTIFIER: {
            IrLocal *l = ir_env_find(c, e->as.identifier_expr.id);
            IrValue *v = l ? l->param : NULL;
            return v && v->type && v->type->kind == IRT_INT ? v : NULL;
        }
        case EXPR_LITERAL: {
            IrType *t = want ? want : ir_type_int(c->a, 64, true);
            if (e->as.literal_expr.is_bool || t->kind != IRT_INT || !ir_int_const_fits(e->as.literal_expr.value, t)) return NULL;
            return ir_const_int(c->f, c->cur, e->as.literal_expr.value, t);
        }
        case EXPR_MEMBER: {                                  // a slice parameter's `.len`
            Expr *t = e->as.member_expr.target; Id *m = e->as.member_expr.member;
            if (!t || t->kind != EXPR_IDENTIFIER || !m || m->length != 3 || memcmp(m->name, "len", 3)) return NULL;
            IrLocal *l = ir_env_find(c, t->as.identifier_expr.id);
            IrValue *sv = l ? l->param : NULL;
            return sv && sv->type && sv->type->kind == IRT_SLICE ? ir_slice_len(c->f, c->cur, sv) : NULL;
        }
        case EXPR_UNARY: {
            if (e->as.unary_expr.op != TOKEN_MINUS) return NULL;
            IrValue *x = ir_lower_ghost_measure(c, e->as.unary_expr.right, want);
            if (!x || !x->type->is_signed) return NULL;
            return ir_binop(c->f, c->cur, IR_SUB, ir_const_int(c->f, c->cur, 0, x->type), x, x->type);
        }
        case EXPR_BINARY: {
            Expr *L = e->as.binary_expr.left, *R = e->as.binary_expr.right;
            if (!L || !R) return NULL;
            IrValue *x, *y;
            if (L->kind == EXPR_LITERAL && R->kind != EXPR_LITERAL) {     // `n - 1` and `1 + n` alike
                y = ir_lower_ghost_measure(c, R, want);
                x = y ? ir_lower_ghost_measure(c, L, y->type) : NULL;
            } else {
                x = ir_lower_ghost_measure(c, L, want);
                y = x ? ir_lower_ghost_measure(c, R, x->type) : NULL;
            }
            if (!x || !y || !ir_ghost_same_int(x->type, y->type)) return NULL;
            bool sg = x->type->is_signed;
            IrOp op;
            switch (e->as.binary_expr.op) {
                case TOKEN_PLUS:    op = IR_ADD; break;
                case TOKEN_MINUS:   op = IR_SUB; break;
                case TOKEN_ASTERISK: op = IR_MUL; break;
                case TOKEN_SLASH:   op = sg ? IR_SDIV : IR_UDIV; break;
                case TOKEN_PERCENT: op = sg ? IR_SREM : IR_UREM; break;
                default: return NULL;
            }
            return ir_binop(c->f, c->cur, op, x, y, x->type);
        }
        default: return NULL;
    }
}

// ── entry: lower one function ────────────────────────────────────────────────
IrFunc *ir_lower_function(Decl *fn, DeclList *globals, Arena *a) {
    IrType tmp; LowerCtx cc = {0}; cc.a = a; cc.globals = globals; (void)tmp;
    Id *fnm = fn->as.function_decl.name;
    IrFunc *f = ir_func_new(a, ir_qualified_name(a, fn, fnm), NULL,
                            fn->kind==DECL_FUNCTION ? IR_FUNC_PURE : IR_FUNC_PROC);
    f->src_decl = fn;   // opaque provenance (void*) — the IR never derefs it
    if (fnm) f->src_name = ir_intern(a, fnm->name, fnm->length);   // as written, for diagnostics
    // The exception to "everything terminates", written by the function that wants it. The
    // effect row already had a `diverge` bit and a parser for it; this is the one place that
    // had to start reading it, so the opt-out needed no new syntax.
    // E.1: the ROW grants divergence, and only the row (`@diverges` was removed, I.67).
    f->is_cold      = fn->as.function_decl.is_cold;
    f->is_hot       = fn->as.function_decl.is_hot;
    f->is_noreturn  = fn->as.function_decl.is_noreturn;
    f->is_allocator = fn->as.function_decl.is_allocator;
    f->may_diverge = fn->as.function_decl.effects_declared
                  && (fn->as.function_decl.effects_bound & EFFECT_DIVERGE);
    cc.fdecl = fn;      // for callee-side return-ensures asserts
    cc.f = f; cc.cur = f->entry;
    // ★ THE POSITION CURSOR IS GLOBAL, so it must be re-anchored per function. Instructions take
    // their line from `ir_cur_line`, which only statements and expressions advance — so the
    // parameter spills at the top of a function inherited whatever the PREVIOUSLY lowered
    // function left there. `func ignore(T type, mov x T) { }` instantiated for a linear T
    // reported its unconsumed `x` (E003) at `return 0` in main, a line of a different function;
    // the concrete spelling had no position at all. The function's header is where it starts,
    // and each parameter's own declaration is where an obligation on it originates.
    if (fn->line) { ir_cur_line = fn->line; ir_cur_col = fn->col; }
    f->ret_type = ir_lower_borrow_binding_type(&cc, fn->as.function_decl.return_type);
    // the owned linear parameters given a home below, whose stores wait for the entry assumes
    int nparams = 0;
    for (DeclList *p = fn->as.function_decl.params; p; p = p->next) nparams++;
    IrValue **home_slot = nparams ? arena_push_many_aligned(a, IrValue*, nparams) : NULL;
    IrValue **home_pv   = nparams ? arena_push_many_aligned(a, IrValue*, nparams) : NULL;
    Decl    **home_decl = nparams ? arena_push_many_aligned(a, Decl*, nparams) : NULL;
    int nhome = 0;
    int at = -1;
    for (DeclList *p = fn->as.function_decl.params; p; p = p->next) {
        at++;
        if (!p->decl) continue;
        if (p->decl->line) { ir_cur_line = p->decl->line; ir_cur_col = p->decl->col; }
        // A DESTRUCTURING parameter — `close_file(mov {handle} File)` — is one parameter that
        // binds field names directly. It was dropped ENTIRELY: the function lowered with no
        // parameters at all while its call sites still passed an argument, so the IR
        // disagreed with itself on arity and no pass could judge what the call transferred
        // (the ownership analysis had to guess, and guessed permissively). Lower it as the
        // ordinary owned struct parameter it is, with each name bound to its field.
        if (p->decl->kind == DECL_DESTRUCT) {
            Type   *dty = p->decl->as.destruct_decl.type;
            IrType *dt  = ir_lower_type(&cc, dty);
            // A destructure that does not own (`peek({a, b} Two)`) is a SHARED borrow: like a
            // shared struct parameter it takes the caller's place by address (the call site reads
            // the same rule), and each name is the field's address, as `t.a` is on a `t Two`
            // parameter. Lowered by value, it copied a linear struct it does not own (the E020
            // class); a `mov` of a field out of it is E020 through the borrowed pointer.
            if (ir_shared_agg_by_address(dt, dty)) {
                IrType *bptr = ir_type_new(cc.a, IRT_PTR); bptr->elem = dt;
                bptr->ptr_mut = false;
                bptr->borrowed = true;
                IrValue *bp = ir_add_param(f, bptr, NULL);
                bp->owns = false;
                for (IdList *nm = p->decl->as.destruct_decl.names; nm; nm = nm->next) {
                    IrType *fty = NULL;
                    int idx = ir_field_index(dt, nm->id, &fty);
                    if (idx < 0) { ir_incomplete(&cc, "destructure-field"); continue; }
                    ir_env_add_field(&cc, nm->id, ir_field_ptr(f, cc.cur, bp, idx, fty), fty); cc.locals->param_at = at; cc.locals->param_field = nm->id;
                }
                continue;
            }
            IrValue *pv = ir_add_param(f, dt, NULL);
            IrValue *slot = ir_alloca(f, cc.cur, dt);
            pv->owns = (dty && dty->mode == MODE_OWNED);
            // ...but the SLOT does not own it. Lain's rule for a destructuring parameter is
            // that taking the value APART is the disposal — `func drop(mov {id} Resource) { }`
            // is the idiomatic destructor, and both corpus tests say so in their comments
            // ("destructure to consume"). The struct has no existence as a unit past the
            // pattern, so there is no struct-level obligation to discharge.
            //
            // A FIELD that is itself a linear aggregate is another matter: LANGUAGE 4.3, "holding
            // a linear value in another struct passes the obligation outward", so taking the
            // struct apart passes it back. `both(mov {a, b} Two)` with `mov a Res, mov b Res`
            // owns a and b: each gets its own OWNING home slot, so dropping one is E003 and
            // releasing each once is accepted. They were field pointers into the unowned slot,
            // which reported nothing when both leaked and E002 "moved twice" when both were
            // released (a soundness hole found by porting rustc's borrowck tests, 2026-12-20).
            // ★ AND SO DOES EVERY OWNED LEAF. A pointer or scalar leaf (`mov p
            // *u8`, `mov fd i32`) was disposed of by the destructure itself, LANGUAGE 4.3's old
            // `close_it(mov {raw} Handle) {}` idiom: `drop_it(mov {p} Buf) { }` compiled and leaked
            // the block, `drop_fd(mov {fd} Fd) { }` the descriptor, and `one(mov {a} Two)` with
            // pointer fields dropped b. An owned resource dies only at a call that releases it, so
            // every owned field, named or not and of any kind, gets an owning slot here.
            slot->owns = false;
            ir_store(f, cc.cur, slot, pv);
            ir_param_mark_homed(f, pv);
            for (IdList *nm = p->decl->as.destruct_decl.names; nm; nm = nm->next) {
                IrType *fty = NULL;
                int idx = ir_field_index(dt, nm->id, &fty);
                if (idx < 0) { ir_incomplete(&cc, "destructure-field"); continue; }
                IrValue *fp = ir_field_ptr(f, cc.cur, slot, idx, fty);
                if (pv->owns && fty && fty->linear) {
                    ir_env_add_field(&cc, nm->id, ir_destructure_own_copy(&cc, fp, fty), fty); cc.locals->param_at = at; cc.locals->param_field = nm->id;
                    continue;
                }
                ir_env_add_field(&cc, nm->id, fp, fty); cc.locals->param_at = at; cc.locals->param_field = nm->id;
            }
            // An owned field the pattern does NOT name holds its obligation all the same:
            // `one(mov {a} Two)` that releases a must not drop b on the floor. It gets an owning
            // slot of its own with no name, so the end of the function reports it (E003).
            if (pv->owns && dt && dt->kind == IRT_STRUCT) {
                for (int q = 0; q < dt->n_fields; q++) {
                    IrType *qt = dt->fields[q];
                    if (!qt || !qt->linear) continue;
                    bool named = false;
                    for (IdList *nm = p->decl->as.destruct_decl.names; nm && !named; nm = nm->next)
                        named = ir_field_index(dt, nm->id, NULL) == q;
                    if (named) continue;
                    ir_destructure_own_copy(&cc, ir_field_ptr(f, cc.cur, slot, q, qt), qt);
                }
            }
            continue;
        }
        if (p->decl->kind != DECL_VARIABLE) continue;
        Type   *pty = p->decl->as.variable_decl.type;
        IrType *pt  = ir_lower_type(&cc, pty);
        Id     *pnm = p->decl->as.variable_decl.name;
        IrName *pin = pnm ? ir_intern(a, pnm->name, pnm->length) : NULL;   // IR-owned param name
        // OWNERSHIP of the binding (IrValue.owns): a parameter owns its argument only when
        // the declaration transfers it. A borrow — shared or mutable — does not, and must
        // never be leak-checked or consumed by the callee. This is the declared mode, the
        // same category of front-end fact as the type itself; what the IR does with it is
        // decided by analysis, not asked of the front end.
        bool p_owns = pty && pty->mode == MODE_OWNED;
        bool mut_addr = ir_mut_by_address(pt) && pty && pty->mode == MODE_MUTABLE;
        bool shr_addr = ir_shared_agg_by_address(pt, pty);
        // ★ A REFINEMENT IS A TYPE (contracts decision 3, 2026-11-29), inline or aliased. On a
        // `var` integer parameter the inline form (`var x i32 <= 10`) was lowered as nothing at
        // all: the entry assumes below take a VALUE parameter, and this one is an address. So
        // `x = 11` in the callee was never checked, while `var x Small` (the same set as an
        // alias) was [E086]. It refines the pointee here, exactly as the alias does: every write
        // through x is a landing in it and every read assumes it. A clause whose bound is not a
        // literal (`var n usize <= m`) is per-value, not the type's, and refine_apply_clauses
        // skips it, which here would be the same fail-open: refused instead.
        if (mut_addr && pt->kind == IRT_INT && p->decl->as.variable_decl.constraints) {
            for (ExprList *cn = p->decl->as.variable_decl.constraints; cn; cn = cn->next) {
                Expr *ce = cn->expr;
                Expr *cr = (ce && ce->kind == EXPR_BINARY) ? ce->as.binary_expr.right : NULL;
                if (!cr || cr->kind != EXPR_LITERAL)
                    ir_incomplete(&cc, "a `var` parameter's refinement whose bound is not a literal "
                                       "(a refinement is a type; name the bound with a type alias)");
            }
            pt = ir_refine_int_type_from(&cc, pt, p->decl->as.variable_decl.constraints);
        }
        if (mut_addr || shr_addr) {
            // A BORROW OF A COPIED TYPE TRAVELS AS AN ADDRESS, mutable or shared.
            //   mutable — so the callee's writes reach the caller's storage;
            //   shared  — so no copy is made (P1), and so the backend has a POINTER parameter
            //             to attach `nonnull` and `access(read_only, n, m)` to.
            // Either way the pointer IS the slot. (A slice/array/pointer already shares its
            // data, so it stays by value; a scalar is cheaper in a register.)
            IrType *ptr = ir_type_new(cc.a, IRT_PTR); ptr->elem = pt;
            ptr->ptr_mut = mut_addr;     // a shared borrow is a pointer to CONST
            ptr->borrowed = true;        // a REFERENCE into the caller's storage — see below
            IrValue *pv = ir_add_param(f, ptr, pin);
            if (mut_addr) ir_param_set_var(f, pv);
            pv->owns = false;                       // a borrow never owns, shared or mutable
            ir_env_add(&cc, pnm, pv, NULL); cc.locals->param_at = at;
        } else if (pt->kind == IRT_STRUCT ||
                   (pt->kind == IRT_ARRAY && p_owns && pt->elem && !pt->elem->linear)) {
            // a by-value struct param: materialize to a slot so its fields address. An OWNED
            // array of plain elements too (`mov a u8[4]`): with no slot, `sink(mov a)` lowered to
            // a call with no CONSUME and `a[2]` after it was accepted, reading the moved-out copy
            // (spec 4.2: "the source variable is invalidated"); a local array was E001. An array
            // of LINEAR elements is tracked as the parameter value itself, which already refuses
            // a use after `mov` and discharges `mov a[0]; mov a[1]` element by element.
            IrValue *pv = ir_add_param(f, pt, pin);
            IrValue *slot = ir_alloca(f, cc.cur, pt);
            pv->owns = slot->owns = p_owns;         // the home slot inherits the binding's mode
            ir_store(f, cc.cur, slot, pv);
            ir_env_add(&cc, pnm, slot, NULL); cc.locals->param_at = at;
            ir_param_mark_homed(f, pv);
        } else if (p_owns && pt->linear && pt->kind != IRT_ARRAY && home_slot && nhome < nparams) {
            // ★ AN OWNED LINEAR PARAMETER HAS A HOME (holes 17 and 18). A pointer, a sum, a linear
            // scalar or a slice of linear elements was the incoming value itself: `mov p` named it
            // with no CONSUME, so the IR never said it moved, and linearity tracked it as its own
            // slot only while no store of it into a slot existed anywhere. `var q = mov p;
            // libc_free(mov q); libc_free(mov p)` made one, and the parameter was tracked no more:
            // a double free in safe code (-O0 abort, -O2 silent);
            // `Two(mov x, mov x)` and `return mov p` after a release went the same way. Now it is
            // spilled at entry, as a struct parameter is, and every `mov` of it is a load and a
            // CONSUME of the slot. The store waits for the entry assumes on the incoming value
            // (its refinement, a dependent length), so the slot holds the refined value; gcc
            // removes the spill. (An ARRAY parameter is its own home: its value is the base address
            // that `a[k]`, `mov a[k]` and `mov a` name, so every move of it is already in the IR.)
            IrValue *pv = ir_add_param(f, pt, pin);
            IrValue *slot = ir_alloca(f, cc.cur, pt);
            pv->owns = slot->owns = true;
            ir_env_add(&cc, pnm, slot, NULL); cc.locals->param_at = at;
            ir_param_mark_homed(f, pv);
            home_slot[nhome] = slot; home_pv[nhome] = pv; home_decl[nhome] = p->decl; nhome++;
        } else {
            IrValue *pv = ir_add_param(f, pt, pin);
            pv->owns = p_owns;
            if (pty && pty->mode == MODE_MUTABLE) ir_param_set_var(f, pv);
            ir_env_add(&cc, pnm, NULL, pv); cc.locals->param_at = at;
            if (p_owns && pt->kind == IRT_ARRAY) ir_param_mark_homed(f, pv);   // its own base address
        }
    }
    cc.params = cc.locals;
    // second pass (all params now in scope, so RHS `m`/`a.len` resolve): scalar refinements
    // (`n < 4096`, `i < a.len`) and dependent-length constraints (`out i32[m]`) → entry assumes.
    for (DeclList *p = fn->as.function_decl.params; p; p = p->next) {
        if (!p->decl || p->decl->kind != DECL_VARIABLE) continue;
        Type *pty = p->decl->as.variable_decl.type;
        IrLocal *l = ir_env_find(&cc, p->decl->as.variable_decl.name);
        IrValue *pv = l ? l->param : NULL;
        for (int h = 0; !pv && h < nhome; h++) if (home_decl[h] == p->decl) pv = home_pv[h];
        if (pv && pv->type && pv->type->kind==IRT_INT)
            ir_lower_param_refinements(&cc, pv, pty, p->decl, l->param_at);
        if (pv && pty && pty->kind==TYPE_ARRAY && pty->array_len<0 && pty->size_expr) {
            ir_lower_slice_len_refinement(&cc, pv, pty, l ? l->param_at : -1);
            ir_lower_region_shape(&cc, pv, pty);      // S2: rank-N shape when len is a product
        }
    }
    for (int h = 0; h < nhome; h++) {                 // the homes, holding the refined values
        if (home_decl[h]->line) { ir_cur_line = home_decl[h]->line; ir_cur_col = home_decl[h]->col; }
        ir_store(f, cc.cur, home_slot[h], home_pv[h]);
    }
    // B5: record only the SIGNATURE fact — this function returns a reference, so its result
    // borrows something of the caller's. WHICH parameter is a body fact, inferred later by
    // analysis/borrow.h (see IrFunc.ret_borrow_mask). Lowering does not analyse.
    f->has_decreasing = fn->as.function_decl.decreasing_written;   // WRITTEN, not inferred (I.130)
    { // WHETHER the return is a reference is now on the TYPE (`ret_type->borrowed`, set by
      // ir_lower_borrow_binding_type), so there is nothing to record here but the annotation.
      int bi = ir_param_index_by_name(fn, fn->as.function_decl.ret_borrow_of);
      if (bi >= 0 && bi < 64) { f->ret_borrow_annot = true; f->ret_borrow_annot_mask = 1ull<<bi; } }
    ir_ct_entry(&cc, fn);             // `requires` assumed, `old e` read (spec 12)
    ir_lower_stmts(&cc, fn->as.function_decl.body);
    if (!ir_is_set_term(cc.cur)) {
        ir_lower_flush_defers(&cc);   // falling off the end is an exit too
        if (!ir_is_set_term(cc.cur)) ir_ct_return(&cc);   // …and owes the `ensures` like a return
        // ★ FALLING OFF A FUNCTION THAT RETURNS A VALUE IS A PATH THE FRONT END PROVED ABSENT
        // (I.117): every path returns, and a `case` without `else:` covers its scrutinee. It was
        // closed with a valueless `return` (a C constraint violation in a non-void function), so a
        // WRONG proof returned garbage in silence: I.105's `case` missing an arm returned 0 past C
        // at -O0 and -O2, UBSan and the interpreter. Unreachable says what was proved; the
        // interpreter checks it (PROOF FAILED) and the C states it as __builtin_unreachable(),
        // which UBSan reports. `main` keeps C's implicit `return 0`.
        bool is_main = f->name && f->name->length == 4 && strncmp(f->name->name, "main", 4) == 0;
        bool valued  = f->ret_type && f->ret_type->kind != IRT_UNIT && f->ret_type->kind != IRT_NEVER;
        if (!ir_is_set_term(cc.cur)) {   // unless a defer ended it
            if (valued && !is_main) ir_set_unreachable(cc.cur);
            else ir_set_ret(cc.cur, NULL);
        }
    }
    // ★ `[noreturn]` IS AN OBLIGATION. It becomes `__attribute__((noreturn))`, and returning from
    // such a function is undefined behaviour: `[noreturn] func f(x i32) i32 { return x }` was
    // accepted, and at -O2 its caller ran off the end of the code into a segfault — a program
    // with no `unsafe` in it. Every return of a [noreturn] function asserts false (E135): one
    // the analysis proves unreachable costs nothing, any other is refused where it is.
    if (f->is_noreturn) {
        for (IrBlock *b = f->blocks; b; b = b->next) {
            if (b->term.kind != IR_TERM_RET) continue;
            if (b->term.line) { ir_cur_line = b->term.line; ir_cur_col = b->term.col; }
            else if (fn->line) { ir_cur_line = fn->line; ir_cur_col = fn->col; }
            IrValue *z = ir_const_int(f, b, 0, ir_type_int(a, 32, false));
            ir_assert_coded(f, b, ir_icmp(f, b, IR_CMP_NE, z, z), 135);
        }
    }
    // The written measure's value, a ghost tree (I.206). WRITTEN only: the front end installs an
    // INFERRED measure in the same `decreasing_measure` field, and an inferred one is no claim to
    // defend. LAST, after the body: its values take the function's last ids, so the body's are
    // numbered as they were and the emitted C does not move.
    if (fn->as.function_decl.decreasing_written && fn->as.function_decl.decreasing_measure) {
        f->measure_blk = cc.cur = ir_new_ghost_block(f);
        f->measure_val = ir_lower_ghost_measure(&cc, fn->as.function_decl.decreasing_measure, NULL);
    }
    ir_finalize_cfg(f);
    return f;
}

// Lower a whole program to a module IrFunc list: every func/proc body, PLUS a
// declaration-only stub (is_extern, no body) for each extern func/proc so an
// interprocedural pass (effects, and later borrow/linearity) can classify calls to them
// WITHOUT consulting the AST — the module is self-contained. Returns the list head.
static IrSAExpr *ir_lower_static_expr(LowerCtx *c, Expr *e) {
    if (!e) return NULL;
    if (e->kind == EXPR_CAST) return ir_lower_static_expr(c, e->as.cast_expr.expr);
    if (e->kind == EXPR_IDENTIFIER && e->decl && e->decl->kind == DECL_VARIABLE &&
        !e->decl->as.variable_decl.is_mutable && e->decl->as.variable_decl.init &&
        c->const_depth < 16) {                         // a named constant: its initialiser
        c->const_depth++;
        IrSAExpr *x = ir_lower_static_expr(c, e->decl->as.variable_decl.init);
        c->const_depth--;
        return x;
    }
    IrSAExpr *x = arena_push_aligned(c->a, IrSAExpr);
    memset(x, 0, sizeof *x);
    switch (e->kind) {
        case EXPR_LITERAL: x->kind = IR_SA_CONST; x->value = e->as.literal_expr.value; break;
        case EXPR_CHAR:    x->kind = IR_SA_CONST; x->value = (unsigned char)e->as.char_expr.value; break;
        case EXPR_BUILTIN:
            x->kind = e->as.builtin_expr.builtin_kind == BUILTIN_SIZEOF ? IR_SA_SIZEOF : IR_SA_ALIGNOF;
            x->type = ir_lower_type(c, e->as.builtin_expr.vec_type);
            break;
        case EXPR_UNARY: {
            // `~` of an UNSIGNED N-bit value is 2^N - 1 - x (sema's sa_eval says why), and the C
            // here computes in `long long`, where `~0` is -1: write the width in.
            Type *ot = e->as.unary_expr.op == TOKEN_TILDE ? e->as.unary_expr.right->type : NULL;
            while (ot && ot->kind == TYPE_COMPTIME) ot = ot->element_type;
            int ub = 0; bool us = true;
            if (ot && parse_iN_uN(ot, &ub, &us) && !us && ub >= 1 && ub < 64) {
                IrSAExpr *m = arena_push_aligned(c->a, IrSAExpr);
                memset(m, 0, sizeof *m);
                m->kind = IR_SA_CONST; m->value = (int64_t)((((uint64_t)1) << ub) - 1);
                x->kind = IR_SA_BINARY; x->op = "-";
                x->l = m;
                x->r = ir_lower_static_expr(c, e->as.unary_expr.right);
                break;
            }
            x->kind = IR_SA_UNARY;
            x->op = e->as.unary_expr.op == TOKEN_MINUS ? "-" : e->as.unary_expr.op == TOKEN_BANG ? "!" : "~";
            x->l = ir_lower_static_expr(c, e->as.unary_expr.right);
            break;
        }
        case EXPR_BINARY: {
            x->kind = IR_SA_BINARY;
            switch (e->as.binary_expr.op) {
                case TOKEN_KEYWORD_AND: x->op = "&&"; break;
                case TOKEN_KEYWORD_OR:  x->op = "||"; break;
                default: x->op = token_kind_to_str(e->as.binary_expr.op); break;   // + - * / % & | ^ == != < <= > >=
            }
            x->l = ir_lower_static_expr(c, e->as.binary_expr.left);
            x->r = ir_lower_static_expr(c, e->as.binary_expr.right);
            break;
        }
        default: x->kind = IR_SA_CONST; x->value = 0; break;   // sema refused anything else (E133)
    }
    return x;
}

// Does a module assert MEASURE a type? Only such an assert reaches the C: sema decided every
// other one (E134 when false), and re-checking it in C's `long long` arithmetic can only
// disagree. It did: `assert ~(0 as u32) == 4294967295`, true in Lain, failed as `~0LL == ...`.
static bool ir_sa_has_layout(const IrSAExpr *x) {
    if (!x) return false;
    if (x->kind == IR_SA_SIZEOF || x->kind == IR_SA_ALIGNOF) return true;
    return ir_sa_has_layout(x->l) || ir_sa_has_layout(x->r);
}
// ★ A VALUE OF AN ENUM THAT C MADE MAY BE NO VARIANT: `extern func pick() K` may return 7. Past the last arm of a
// `case` used as a value stood an `unreachable`, and safe code ran into it: a smashed stack. Where C may have
// made the value, the last arm takes it without a test, as an `else:` does; nothing is undefined, and a
// comparison goes. Where only Lain can have (no cast reaches an enum), the value is a variant for certain, and
// `unreachable` says so to the analyses and to gcc.
// The answer has to be YES whenever it is not certain. A type is C's if an extern's signature reaches it
// (ir_iface_mark), and also if any raw pointer, any pointer cast or any argument of an extern does: through
// those C holds an address of it that no signature names (`&k as *void`). The set is the layout's only while it is asked here.
static bool ir_c_may_make(const IrType *t, int d) {
    if (!t) return false;
    if (d > 24) return true;
    if (t->kind == IRT_SUM && (!t->sname || ir_layout_iface(t))) return true;
    if (t->kind == IRT_ARRAY) return ir_c_may_make(t->elem, d + 1);
    if (t->kind != IRT_SUM && t->kind != IRT_STRUCT) return false;
    for (int k = 0; k < t->n_fields; k++) if (ir_c_may_make(t->fields[k], d + 1)) return true;
    return false;
}
static void ir_mark_pointee(const IrType *t) {
    if (t && (t->kind == IRT_PTR || t->kind == IRT_SLICE || t->kind == IRT_FUNC)) ir_iface_mark((IrType *)t, 0);
}
static void ir_settle_strays(IrFunc *funcs) {
    bool any = false;
    for (IrFunc *f = funcs; f && !any; f = f->next) for (IrBlock *b = f->blocks; b && !any; b = b->next) any = b->stray != NULL;
    if (!any) return;
    IrName *keep[IR_IFACE_MAX]; int nkeep = ir_iface_n;
    memcpy(keep, ir_iface_name, sizeof keep);
    ir_iface_collect(funcs);
    for (IrFunc *f = funcs; f; f = f->next) for (IrBlock *b = f->blocks; b; b = b->next) for (IrInstr *i = b->instrs; i; i = i->next) {
        const IrFunc *g = NULL;
        if (i->op == IR_CALL && i->aux.callee)
            for (g = funcs; g && !(g->name && g->name->length == i->aux.callee->length &&
                                   !memcmp(g->name->name, i->aux.callee->name, (size_t)g->name->length)); g = g->next) ;
        bool c = i->op == IR_CAST || (i->op == IR_CALL && (!g || g->is_extern));
        if (i->result && i->result->type && (c || (i->result->type->kind == IRT_PTR && i->result->type->is_raw))) ir_mark_pointee(i->result->type);
        for (int k = 0; k < i->n_operands; k++) { const IrType *t = i->operands[k] ? i->operands[k]->type : NULL;
            if (t && (c || (t->kind == IRT_PTR && t->is_raw))) ir_mark_pointee(t); }
    }
    for (IrFunc *f = funcs; f; f = f->next) {
        bool moved = false;
        for (IrBlock *b = f->blocks; b; b = b->next) if (b->stray) {
            if (ir_c_may_make(b->stray_ty, 0)) {
                moved = true;
                ir_set_br(b, b->stray);
                // the test that leads here, or to the same body, decides nothing
                for (IrBlock *p = f->blocks; p && !b->instrs; p = p->next)
                    if (p->term.kind == IR_TERM_BR_COND && p->term.a == b->stray && p->term.b == b) ir_set_br(p, b->stray);
            }
            b->stray = NULL; b->stray_ty = NULL;
        }
        if (!moved) continue;
        for (IrBlock *b = f->blocks; b; b = b->next) { b->preds = NULL; b->is_loop_header = false; }
        ir_finalize_cfg(f);
    }
    ir_iface_n = nkeep; memcpy(ir_iface_name, keep, sizeof keep);
}

static IrFunc *ir_lower_module(DeclList *program, Arena *a) {
    IrFunc *head=NULL, *tail=NULL;
    // DECIDE-O: the module-scope asserts, in source order, for the emitter. Reset first: the
    // driver may lower a module more than once.
    ir_static_asserts = NULL;
    ir_data_objects = NULL; ir_data_n = 0;             // module constant tables, made on first use
    ir_vol_n = 0;                                      // the volatile intrinsics, made on first use
    { IrStaticAssert **sa_tail = &ir_static_asserts;
      LowerCtx sc = {0}; sc.a = a; sc.globals = program;
      for (DeclList *d = program; d; d = d->next) {
          if (!d->decl || d->decl->kind != DECL_STATIC_ASSERT) continue;
          IrSAExpr *cond = ir_lower_static_expr(&sc, d->decl->as.static_assert_decl.cond);
          if (!ir_sa_has_layout(cond)) continue;          // decided by sema, not by C
          IrStaticAssert *s = arena_push_aligned(a, IrStaticAssert);
          s->cond = cond;
          s->line = d->decl->line; s->col = d->decl->col; s->next = NULL;
          *sa_tail = s; sa_tail = &s->next;
      } }
    for (DeclList *d = program; d; d = d->next) {
        if (!d->decl) continue;
        IrFunc *f = NULL;
        DeclKind k = d->decl->kind;
        // A generic TEMPLATE has no runtime existence — only its instances do, and sema has
        // already appended those to this same list. Lowering the template anyway produced a
        // function whose type parameter is a `unit` VALUE parameter, i.e. `void* pick(void,
        // void*, void*)`, which no C compiler accepts: every generic program in the corpus
        // failed to build for this one reason. (It is also unanalysable by construction —
        // `T` has no representation — so every proof over it was noise.)
        if (decl_is_generic_template(d->decl)) continue;
        // ...and an EMPTY body is still a body. `func drop(mov {id} Resource) { }` — the
        // idiomatic Lain destructor — parses to a NULL statement list, so requiring one
        // skipped the function ENTIRELY: no definition in the emitted C, and every call to it
        // an undefined symbol at link time. A Lain function always has a body (an extern is a
        // different DeclKind), so the presence of statements is not the question.
        if (k==DECL_FUNCTION) {
            f = ir_lower_function(d->decl, program, a);
        } else if (k==DECL_EXTERN_FUNCTION) {
            Id *nm = d->decl->as.function_decl.name;
            f = ir_func_new(a, nm ? ir_intern(a, nm->name, nm->length) : NULL, NULL,
                            k==DECL_EXTERN_FUNCTION ? IR_FUNC_PURE : IR_FUNC_PROC);
            f->is_extern = true; f->src_decl = d->decl;
            { Id *ln = d->decl->as.function_decl.link_name; if (ln) f->link_name = ir_intern(a, ln->name, ln->length); }
            f->src_line = d->decl->line; f->src_col = d->decl->col;
            f->is_cold      = d->decl->as.function_decl.is_cold;       // believed, as the row is
            f->is_hot       = d->decl->as.function_decl.is_hot;
            f->is_allocator = d->decl->as.function_decl.is_allocator;
            f->is_noreturn  = d->decl->as.function_decl.is_noreturn;
            // E.5: carry the DECLARED row across the seam. Mapped bit by bit on purpose — the
            // two enums are parallel today, and a silent `(IrEffect)eff` would turn any future
            // divergence between them into a wrong effect rather than a compile error.
            if (d->decl->as.function_decl.effects_declared) {
                f->declared_row = ir_row_of(d->decl->as.function_decl.effects_bound); f->has_declared_row = true;
            }
            f->is_variadic = d->decl->as.function_decl.is_variadic;
            // An extern returning a REFERENCE lends something of the caller's, exactly as a
            // Lain function does — and this fact was recorded only in ir_lower_function, which
            // runs for BODIES. So `extern func pick(a var Data) var i32` lent nothing and every
            // conflict on its result was invisible, while the identical signature WITH a body
            // was caught. The mask cannot be inferred here (there is no body to read), so the
            // fallback is every reference parameter — the sound direction, and the concrete
            // place where a LIFETIME ANNOTATION would buy precision (Stage V F1).
            { int bi = ir_param_index_by_name(d->decl, d->decl->as.function_decl.ret_borrow_of);
              if (bi >= 0 && bi < 64) { f->ret_borrow_annot = true; f->ret_borrow_annot_mask = 1ull<<bi; } }
            // An extern was lowered as a NAME and nothing else — no return type, no
            // parameters. Analyses that ask what a call transfers got no answer, and the new
            // emitter could not declare it, so every call to one was an implicit declaration
            // in the generated C: 102 of the corpus's 141 backend build failures, one cause.
            { LowerCtx ec = {0}; ec.a = a; ec.globals = program; ec.f = f; ec.cur = f->entry;
              f->ret_type = ir_lower_borrow_binding_type(&ec, d->decl->as.function_decl.return_type);
              for (DeclList *p = d->decl->as.function_decl.params; p; p = p->next) {
                  if (!p->decl || p->decl->kind != DECL_VARIABLE) continue;
                  Type *pty = p->decl->as.variable_decl.type;
                  Id   *pnm = p->decl->as.variable_decl.name;
                  IrType *pt = ir_lower_type(&ec, pty);
                  // ★ A `var` PARAMETER OF A COPIED TYPE IS AN ADDRESS, BODY OR NOT (I.115). The
                  // call passes the caller's slot, as it does to a bodied function, but the
                  // extern was declared by value: `frexp(8.0, var e)` handed `double frexp(double,
                  // int32_t)` the address of e, and frexp wrote through its low 32 bits. Every C
                  // out-parameter (frexp, modf, strtol's end) crashed, and only the wrong spelling,
                  // `bump(n)`, gave well-typed C. A shared borrow stays by value: that is how C
                  // takes a struct.
                  if (ir_mut_by_address(pt) && pty && pty->mode == MODE_MUTABLE) {
                      IrType *ptr = ir_type_new(a, IRT_PTR); ptr->elem = pt;
                      ptr->ptr_mut = true; ptr->borrowed = true;
                      pt = ptr;
                  }
                  IrValue *pv = ir_add_param(f, pt, pnm ? ir_intern(a, pnm->name, pnm->length) : NULL);
                  pv->owns = pty && pty->mode == MODE_OWNED;
                  if (pty && pty->mode == MODE_MUTABLE) ir_param_set_var(f, pv);
              } }
        }
        if (f) { if (!head) head=tail=f; else { tail->next=f; tail=f; } }
    }
    ir_settle_strays(head);
    for (IrFunc *f = head; f; f = f->next) ir_volatile_backstop(f);
    for (int i = 0; i < ir_vol_n; i++) {               // the intrinsics the bodies call
        ir_vol_fn[i]->next = NULL;
        if (!head) head = tail = ir_vol_fn[i]; else { tail->next = ir_vol_fn[i]; tail = ir_vol_fn[i]; }
    }
    return head;
}

// A function written in an IMPORTED module reports against that module's file (I.98), and its
// module is a boundary the judge's facts do not cross (I.181: jg_same_module, fd_same_module): its
// module path `a.b` is the file `a/b.ln`, relative to where the compile runs, which is where the
// module was loaded from. Once, for the compiler and judge_vc_driver, which left every
// src_file NULL, so it proved across the boundary what the compiler refuses, and judge_gate checked
// a configuration the compiler does not compile (Documentation, 2026-10-26).
static void ir_mark_imported(IrFunc *mod, const char *modname) {
    for (IrFunc *f = mod; f; f = f->next) {
        Decl *sd = (Decl *)f->src_decl;
        if (!sd || !sd->defining_module || strcmp(sd->defining_module, modname) == 0) continue;
        size_t ml = strlen(sd->defining_module);
        char *pf = malloc(ml + 4);
        if (!pf) continue;
        for (size_t k = 0; k < ml; k++) pf[k] = sd->defining_module[k] == '.' ? '/' : sd->defining_module[k];
        memcpy(pf + ml, ".ln", 4);
        f->src_file = pf;
    }
}
#endif // LAIN_IR_LOWER_H
