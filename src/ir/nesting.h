#ifndef LAIN_IR_NESTING_H
#define LAIN_IR_NESTING_H

// ★ A TYPE NESTS AT MOST LAIN_TYPE_NEST_MAX LEVELS BY VALUE, AND PAST IT THE PROGRAM IS REFUSED.
//
// Every analysis that asks a question about a TYPE walks it level by level, and each walk had its
// own cap: 8 levels in linearity, 16 in borrow and in the `restrict` rule. Past its cap each one
// answered "nothing here", so a resource nested 8 structs deep was never released (a leak and a
// double free in safe code), a slice of a local wrapped in 17 structs escaped its frame, and a raw
// pointer 17 levels down got a `restrict` parameter. A cap is needed (a walk must end), but a cap
// that is not stated is a hole: the program is accepted on an answer nobody computed.
//
// So the limit is stated once, here, and is the LANGUAGE's: a type may hold at most
// LAIN_TYPE_NEST_MAX levels of struct, enum, array or vector by value, and a program using a type
// that holds more is refused (E100) where it first uses it. A pointer, a slice and a function hold
// no level: what they point at is not held, so a recursive type (`next *Node`) is not deep. But
// what they point at is a type the program uses (a place below a pointer parameter walks its
// fields), so it is checked too. Every analysis's own cap on a by-value walk is above the limit
// (a place's path: 24; a type walk: 64), so no accepted program reaches one, and past its cap each
// answers the conservative way.
//
// It is measured on the LOWERED module, where every type is concrete (a generic is instantiated,
// an alias is its type), so it sees what the analyses see. Memos make it linear in the number of
// types; the type of a value holding itself by value (sema refuses it) reads as too deep.
#define LAIN_TYPE_NEST_MAX 16

typedef struct { const IrType **key; int8_t *val; size_t cap, n; bool abandon; } IrNestMemo;
typedef struct { IrNestMemo depth, seen; const IrType **work; size_t nwork, capwork; } IrNest;

static int8_t *ir_nest_slot(IrNestMemo *m, const IrType *t) {
    if (m->n * 2 >= m->cap) {                               // grow: keep the table half empty
        size_t nc = m->cap ? m->cap * 2 : 256;
        const IrType **nk = calloc(nc, sizeof *nk); int8_t *nv = calloc(nc, 1);
        if (!nk || !nv) { free(nk); free(nv); return NULL; }
        for (size_t i = 0; i < m->cap; i++) if (m->key[i]) {
            size_t h = ((uintptr_t)m->key[i] >> 4) & (nc - 1);
            while (nk[h]) h = (h + 1) & (nc - 1);
            nk[h] = m->key[i]; nv[h] = m->val[i];
        }
        free(m->key); free(m->val); m->key = nk; m->val = nv; m->cap = nc;
    }
    size_t h = ((uintptr_t)t >> 4) & (m->cap - 1);
    while (m->key[h] && m->key[h] != t) h = (h + 1) & (m->cap - 1);
    if (!m->key[h]) { m->key[h] = t; m->val[h] = -2; m->n++; }   // -2 not yet measured
    return &m->val[h];
}
// The levels of struct, enum, array and vector a value of t holds by value, at most
// LAIN_TYPE_NEST_MAX + 1 ("too deep"). A scalar, a pointer, a slice and a function hold none.
static int ir_nest_depth(IrNestMemo *m, const IrType *t, int d) {
    if (!t || m->abandon) return m->abandon ? LAIN_TYPE_NEST_MAX + 1 : 0;
    switch (t->kind) {
        case IRT_STRUCT: case IRT_SUM: case IRT_ARRAY: case IRT_VECTOR: break;
        case IRT_INT: case IRT_BOOL: case IRT_FLOAT: case IRT_PTR: case IRT_SLICE: case IRT_FUNC:
        default: return 0;
    }
    // A chain this long is too deep at its root, whatever lies below: stop here and refuse it.
    if (d > 4096) { m->abandon = true; return LAIN_TYPE_NEST_MAX + 1; }
    int8_t *s = ir_nest_slot(m, t);
    if (!s) { m->abandon = true; return LAIN_TYPE_NEST_MAX + 1; }   // out of memory: refuse
    if (*s == -1) return LAIN_TYPE_NEST_MAX + 1;            // on the walk's own path: holds itself
    if (*s >= 0) return *s;
    *s = -1;
    int best = 0;
    if (t->kind == IRT_ARRAY || t->kind == IRT_VECTOR) best = ir_nest_depth(m, t->elem, d + 1);
    else for (int k = 0; k < t->n_fields; k++) {
        int x = t->fields ? ir_nest_depth(m, t->fields[k], d + 1) : 0;
        if (x > best) best = x;
    }
    int r = best + 1 > LAIN_TYPE_NEST_MAX + 1 ? LAIN_TYPE_NEST_MAX + 1 : best + 1;
    s = ir_nest_slot(m, t);                                 // the table may have grown below
    if (s) *s = (int8_t)r;
    return r;
}
// Does t, or a type it reaches through a pointer, a slice, a function or a field, hold more than
// the limit by value? Each type is visited once in the whole module (the `seen` memo), so a
// recursive type ends, and the walk keeps its own stack, so a long chain of types cannot
// overflow the C one.
static bool ir_nest_too_deep(IrNest *N, const IrType *t) {
    if (!t) return false;
    N->nwork = 0;
    bool bad = false;
    for (const IrType *x = t; x && !bad; x = N->nwork ? N->work[--N->nwork] : NULL) {
        int8_t *s = ir_nest_slot(&N->seen, x);
        if (!s) return true;                                  // out of memory: refuse
        if (*s != -2) continue;                               // already checked
        *s = 0;
        if (ir_nest_depth(&N->depth, x, 0) > LAIN_TYPE_NEST_MAX || N->depth.abandon) { bad = true; break; }
        size_t need = N->nwork + 1 + (size_t)(x->n_fields > 0 ? x->n_fields : 0);
        if (need > N->capwork) {
            size_t nc = need * 2 + 64;
            const IrType **nw = realloc(N->work, nc * sizeof *nw);
            if (!nw) return true;
            N->work = nw; N->capwork = nc;
        }
        if (x->elem) N->work[N->nwork++] = x->elem;
        for (int k = 0; x->fields && k < x->n_fields; k++) if (x->fields[k]) N->work[N->nwork++] = x->fields[k];
    }
    return bad;
}
static void ir_nest_refuse(IrFunc *f, const char *file, isize line, isize col) {
    const IrFunc *was = ir_diag_fn; ir_diag_fn = f;
    char msg[256];
    snprintf(msg, sizeof msg, "a type used here holds more than %d levels of struct, enum, array or "
             "vector by value, a limit of this implementation (not of the program): hold a level "
             "through a pointer, or flatten it", LAIN_TYPE_NEST_MAX);
    ir_diag(file, line, col, "E100", msg);
    ir_diag_fn = was;
}
// Every function's parameters, return type and values, and every local's storage. The first
// value too deep in each function is reported; the count is returned.
static int ir_type_nest_verify_module(IrFunc *mod, const char *file) {
    IrNest m; memset(&m, 0, sizeof m);
    int n = 0;
    for (IrFunc *f = mod; f; f = f->next) {
        isize fl = 0, fc = 0;                               // the function's first located line
        for (IrBlock *b = f->blocks; b && !fl; b = b->next)
            for (IrInstr *i = b->instrs; i && !fl; i = i->next) if (i->line) { fl = i->line; fc = i->col; }
        bool bad = false;
        for (IrParam *p = f->params; p && !bad; p = p->next)
            if (p->value && ir_nest_too_deep(&m, p->value->type)) {
                bad = true;
                ir_nest_refuse(f, file, p->value->line ? p->value->line : fl, p->value->line ? p->value->col : fc);
            }
        if (!bad && ir_nest_too_deep(&m, f->ret_type)) { bad = true; ir_nest_refuse(f, file, fl, fc); }
        for (IrBlock *b = f->blocks; b && !bad; b = b->next)
            for (IrInstr *i = b->instrs; i && !bad; i = i->next) {
                const IrType *t = i->result ? i->result->type : NULL;
                if (ir_nest_too_deep(&m, t) ||
                    (i->op == IR_ALLOCA && ir_nest_too_deep(&m, i->aux.alloca_ty))) {
                    bad = true;
                    ir_nest_refuse(f, file, i->line ? i->line : fl, i->line ? i->col : fc);
                }
            }
        if (bad) n++;
    }
    free(m.depth.key); free(m.depth.val); free(m.seen.key); free(m.seen.val); free(m.work);
    return n;
}

#endif // LAIN_IR_NESTING_H
