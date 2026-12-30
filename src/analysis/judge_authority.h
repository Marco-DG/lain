// judge_authority.h — `--judge=authority` (PE.10, phase 4 of the proof-engine plan). The judge's
// records DECIDE every obligation its generator owes: bounds, overflow and narrowing, division,
// asserts, object sizes, and the termination of every loop and recursion. VRA's checks are read for
// no verdict. Design: local/internal/design/judge_authority.md.
//
// NO FALLBACK. A record that is not `proved` refuses the program: `not-implied`, `outside`, `budget`
// and `capacity` with the obligation's own code (outside and budget say why on a second line);
// `solver-bug`, `uncertified` and `refused` as an internal error (exit 70), since each is a compiler
// bug, in the solver, the proposer or the generator. A fallback to VRA would keep VRA's soundness
// bugs authoritative, which is what the switch exists to end.
//
// AN ADAPTER, NOT A SECOND REPORTER. Each unproved obligation becomes the check record report.h
// already prints (ir_report_check), placed where VRA files it, so a code and its text are one thing
// in both modes. A record has no words of its own for E011's path excerpt (I.200): VRA's witness
// gives them (jau_vra_twin, for the words only); and an accumulator's E086 in a loop the judge did
// not show to end is dropped as that E011's consequence (I.159, judge_authority_report).
//
// The default since PE.9's flip (2426d11); --judge=vra makes VRA decide instead. VRA still runs, once a
// function (f47), for the finder's candidates (untrusted), the borrow pass's disjointness queries
// (phase D) until those are owed as asserts, and the words of a record (jau_vra_twin). The effect row's DIVERGE is
// read from the row alone (effects.h, ir_effects_row_only): an accepted program has every loop and
// recursion obligation of a function without `diverge` proved.
#ifndef LAIN_ANALYSIS_JUDGE_AUTHORITY_H
#define LAIN_ANALYSIS_JUDGE_AUTHORITY_H
#include <stdarg.h>                  // jau_put
#include "analysis/judge_shadow.h"   // the untrusted callbacks (solver, finder) and VRA's header states

// The records kept: every one but `proved`, and every recursion's (its site is its first call).
typedef struct {
    IrFunc *fn; IrInstr *at; IrBlock *blk; int32_t idx;
    JRecordKind k;
    char kind[32];                   // the obligation's kind: bounds.hi, rank.fall, assert.121, ...
    char reason[200];                // an outside's, a budget's
} JauRec;
static JauRec *jau_r; static int64_t jau_n, jau_cap;
static int64_t jau_nproved;          // obligations proved (--trust-report counts them)
// PE.12: a loop the judge refused, and the input it never ends for (the note's line), run first
// (a recursion's: header -1, one a function; a loop's: at NULL)
typedef struct { IrFunc *fn; int32_t header; IrInstr *at; char note[200]; char pre[200]; } JauWit;
static JauWit *jau_w; static int32_t jau_nw;
static bool jau_oom;
static char jau_internal[400];       // the first compiler bug the judge reported, if any
// VRA's analysis of each function, made for its header states and kept for the report
// (report.h's ir_report_vra_hook), which would make the same one again. Not kept when a certificate
// is written or checked: that is the report's own run (vra_cert_next), as it was.
typedef struct { IrFunc *fn; Vra *V; } JauVra;
static JauVra *jau_vra; static int32_t jau_nvra;
static void jau_vra_release(void) {
    for (int32_t i = 0; i < jau_nvra; i++) vra_free(jau_vra[i].V);
    free(jau_vra); jau_vra = NULL; jau_nvra = 0;
}
static Vra *jau_take_vra(IrFunc *f) {
    for (int32_t i = 0; i < jau_nvra; i++)
        if (jau_vra[i].fn == f) { Vra *V = jau_vra[i].V; jau_vra[i].V = NULL; return V; }
    return NULL;
}

static void jau_sink(void *ctx, const JRecord *r) {
    (void)ctx;
    if (r->k == JREC_NO_CLAIMS) return;              // judged without claims: each record says the rest
    if (r->k == JREC_SOLVER_BUG || r->k == JREC_UNCERTIFIED || r->k == JREC_REFUSED) {
        if (!jau_internal[0])
            snprintf(jau_internal, sizeof jau_internal, "%s%s%.*s%s%s",
                     jsh_kind_name(r->k), r->fn ? " in " : "", r->fn ? (int)r->fn->name->length : 0,
                     r->fn ? r->fn->name->name : "", r->reason ? ": " : "", r->reason ? r->reason : "");
        return;
    }
    if (!r->id || !r->id->kind || !r->fn) return;
    if (r->k == JREC_PROVED) jau_nproved++;
    bool rec = !strncmp(r->id->kind, "rec.", 4);
    if (r->k == JREC_PROVED && !rec) return;
    if (jau_n == jau_cap) {
        int64_t nc = jau_cap ? 2 * jau_cap : 256;
        JauRec *x = realloc(jau_r, sizeof *x * (size_t)nc);
        if (!x) { jau_oom = true; return; }
        jau_r = x; jau_cap = nc;
    }
    JauRec *q = &jau_r[jau_n++];
    memset(q, 0, sizeof *q);
    q->fn = r->fn; q->at = r->at; q->blk = r->blk; q->idx = r->idx; q->k = r->k;
    snprintf(q->kind, sizeof q->kind, "%s", r->id->kind);
    if (r->reason) snprintf(q->reason, sizeof q->reason, "%s", r->reason);
}

// --dump-measures under --judge=authority: each ranking the judge CERTIFIED (the finder proposed it,
// and no rank.*, measure.* or rec.* record of its loop or function is unproved), in the source's
// names. VRA's own measure is not printed in this mode: it decides nothing here (Documentation found
// "no measure found" printed for loops the judge had proved, 2026-10-20). A ranking is the finder's,
// untrusted and not unique: what is printed is the one this build proved, not THE measure.
static bool jau_dump_measures;
static IrInstr *jau_def(IrFunc *f, IrValue *v);
static IrBlock *jau_header(const JauRec *q);
static void jau_site(IrFunc *f, const JauRec *q, bool loop, isize *line, isize *col);
// A term in the program's names, as VRA's --dump-measures spells them (vra_src_expr): a cell by its
// variable, a field by its path (`l.pos`), a slice's length as `s.len`, through loads and casts;
// an IR number (%N) only where no name exists.
// jau_src's writes into its caller's buffer: a name longer than the buffer is CUT, as it always was.
// Through vsnprintf, so gcc's truncation analysis, which sees the recursion's 200-byte buffers and
// warned on four of the literal formats below, is not in play; the formats and the text are the same.
static void jau_put(char *b, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void jau_put(char *b, size_t n, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, n, fmt, ap);
    va_end(ap);
}
// ...and appended to what the buffer holds (PE.12's note is built from parts)
static void jau_cat(char *b, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void jau_cat(char *b, size_t n, const char *fmt, ...) {
    size_t at = strlen(b);
    if (at + 1 >= n) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b + at, n - at, fmt, ap);
    va_end(ap);
}
static void jau_src(IrFunc *f, IrValue *v, char *b, size_t n, int depth) {
    if (!v || n < 2) { jau_put(b, n, "?"); return; }
    if (depth > 8) { jau_put(b, n, "%%%d", v->id); return; }
    IrInstr *d = jau_def(f, v);
    if (!d || d->op == IR_ALLOCA) {                          // a parameter or a local
        if (v->src_name && v->src_name->length > 0) jau_put(b, n, "%.*s", (int)v->src_name->length, v->src_name->name);
        else jau_put(b, n, "%%%d", v->id);
        return;
    }
    char x[200], y[200];
    switch (d->op) {
        case IR_CONST: jau_put(b, n, "%lld", (long long)d->aux.imm); return;
        case IR_LOAD: case IR_CAST: jau_src(f, d->n_operands >= 1 ? d->operands[0] : NULL, b, n, depth + 1); return;
        case IR_SLICE_LEN: jau_src(f, d->operands[0], x, sizeof x, depth + 1); jau_put(b, n, "%s.len", x); return;
        case IR_FIELD_PTR: {
            jau_src(f, d->n_operands >= 1 ? d->operands[0] : NULL, x, sizeof x, depth + 1);
            IrType *bt = d->n_operands >= 1 ? d->operands[0]->type : NULL;
            if (bt && bt->kind == IRT_PTR && bt->elem) bt = bt->elem;
            int k = (int)d->aux.field_idx;
            IrName *fn = (bt && bt->kind == IRT_STRUCT && k >= 0 && k < bt->n_fields && bt->field_names) ? bt->field_names[k] : NULL;
            if (fn) jau_put(b, n, "%s.%.*s", x, (int)fn->length, fn->name); else jau_put(b, n, "%s.%d", x, k);
            return;
        }
        case IR_ADD: case IR_SUB:
            jau_src(f, d->operands[0], x, sizeof x, depth + 1); jau_src(f, d->operands[1], y, sizeof y, depth + 1);
            jau_put(b, n, "(%s %c %s)", x, d->op == IR_ADD ? '+' : '-', y);
            return;
        default:
            if (v->src_name && v->src_name->length > 0) jau_put(b, n, "%.*s", (int)v->src_name->length, v->src_name->name);
            else jau_put(b, n, "%%%d", v->id);
            return;
    }
}
static IrValue *jau_value_of(IrFunc *f, int32_t key) {
    IrValue *v = NULL;
    for (IrParam *p = f->params; p && !v; p = p->next) if (p->value && p->value->id == key) v = p->value;
    for (IrBlock *bb = f->blocks; bb && !v; bb = bb->next)
        for (IrInstr *i = bb->instrs; i && !v; i = i->next) if (i->result && i->result->id == key) v = i->result;
    return v;
}
static void jau_name(IrFunc *f, int32_t key, char *b, size_t n) {
    IrValue *v = NULL;
    for (IrParam *p = f->params; p && !v; p = p->next) if (p->value && p->value->id == key) v = p->value;
    for (IrBlock *bb = f->blocks; bb && !v; bb = bb->next)
        for (IrInstr *i = bb->instrs; i && !v; i = i->next) if (i->result && i->result->id == key) v = i->result;
    if (v) jau_src(f, v, b, n, 0); else snprintf(b, n, "%%%d", (int)key);
}
// A transition invariant in the shape fd_max_as_ti restates a MAX (1) or MIN (2) of its rows in, else
// 0. Its VCs then say that max (min) falls and is >= 0: a trip in T_a leaves every row (row a) below
// row a (every row) before, which is >= 0 (each is).
static int jau_ti_group(const JRank *r) {
    int32_t m = r->ti, n = 0; bool mx = r->ncomp == m, mn = r->ncomp == m + 1 && r->c0[m] == 0;
    for (int32_t t = 0; mn && t < r->nt; t++) mn = r->coef[m][t] == 0;
    for (int32_t a = 0; a < m; a++)
        for (int32_t b = 0; b < m; b++) {
            if (b == a) continue;
            mx = mx && n < r->nx && r->xrel[n] == a && r->xa[n] == b && r->xb[n] == a && r->xk[n] == -1;
            mn = mn && n + 1 < r->nx && r->xrel[n] == a && r->xa[n] == a && r->xb[n] == b && r->xk[n] == -1
                    && r->xrel[n + 1] == a && r->xa[n + 1] == m && r->xb[n + 1] == b && r->xk[n + 1] == 0;
            n += mn ? 2 : 1;
        }
    return mx && n == r->nx ? 1 : mn && n == r->nx ? 2 : 0;
}
static void jau_row(IrFunc *f, const JRank *r, int32_t j, char *b, size_t n) {
    size_t at = 0; b[0] = 0;
    long long k = (long long)r->c0[j];
    bool pos = false;
    for (int32_t t = 0; t < r->nt; t++) pos |= r->coef[j][t] > 0;
    if (!pos && k > 0) { at += (size_t)snprintf(b, n, "%lld", k); k = 0; }   // `2147483647 - q`
    for (int32_t pass = 0; pass < 2; pass++)                 // the positive terms first: `n - i`
    for (int32_t t = 0; t < r->nt; t++) {
        __int128 c = r->coef[j][t];
        if (c == 0 || (pass == 0) != (c > 0)) continue;
        char nm[80], term[120];
        jau_name(f, r->key[t], nm, sizeof nm);
        const char *fmt = r->tk[t] == JTERM_LEN ? "%s.len" : r->tk[t] == JTERM_ENTRY ? "entry(%s)" : "%s";
        char tn[100];
        if (r->tk[t] == JTERM_MOD) snprintf(tn, sizeof tn, "mod(%s, %d)", nm, (int)r->targ[t]);   // x's floor-mod k
        else snprintf(tn, sizeof tn, fmt, nm);
        long long a = (long long)(c < 0 ? -c : c);
        if (a == 1) snprintf(term, sizeof term, "%s%s", at ? (c < 0 ? " - " : " + ") : (c < 0 ? "-" : ""), tn);
        else snprintf(term, sizeof term, "%s%lld*%s", at ? (c < 0 ? " - " : " + ") : (c < 0 ? "-" : ""), a, tn);
        at += (size_t)snprintf(b + at, at < n ? n - at : 0, "%s", term);
    }
    if (k || !at) at += (size_t)snprintf(b + at, at < n ? n - at : 0, at ? (k < 0 ? " - %lld" : " + %lld") : "%lld", at ? (k < 0 ? -k : k) : k);
}
static void jau_print_measures(const JRank *rk, int32_t nrk) {
    // a loop or recursion the judge did not show to end: "no measure found", as the default mode
    // says it, once per header and per function's recursion
    for (int64_t q = 0; q < jau_n; q++) {
        const JauRec *x = &jau_r[q];
        if (x->k == JREC_PROVED || !x->fn) continue;
        bool rec = !strcmp(x->kind, "rec.fall"), loop = !strcmp(x->kind, "rank.fall") || !strcmp(x->kind, "measure.fall");
        if (!rec && !loop) continue;
        IrBlock *H = loop ? jau_header(x) : NULL;
        if (loop && !H) continue;
        bool seen = false;
        for (int64_t p2 = 0; p2 < q && !seen; p2++) {
            const JauRec *y = &jau_r[p2];
            if (y->fn != x->fn || y->k == JREC_PROVED || strcmp(y->kind, x->kind)) continue;
            seen = rec || (jau_header(y) == H);
        }
        if (seen) continue;
        isize line = 0, col = 0;
        jau_site(x->fn, x, loop, &line, &col);
        fprintf(stderr, "[measure] %.*s: %s at line %lld: no measure found\n", (int)x->fn->name->length, x->fn->name->name,
                rec ? "recursion" : "loop", (long long)line);
    }
    for (int32_t i = 0; i < nrk; i++) {
        const JRank *r = &rk[i];
        IrFunc *f = r->fn;
        if (!f) continue;
        bool rec = r->blk == JRANK_ENTRY, ok = true;
        for (int64_t q = 0; q < jau_n && ok; q++) {
            const JauRec *x = &jau_r[q];
            if (x->fn != f || x->k == JREC_PROVED) continue;
            if (rec ? !strncmp(x->kind, "rec.", 4)
                    : (!strncmp(x->kind, "rank.", 5) || !strncmp(x->kind, "measure.", 8)) && jau_header(x) && jau_header(x)->id == r->blk) ok = false;
        }
        if (!ok) continue;
        isize line = 0;
        IrBlock *H = NULL;
        if (rec) {                                           // the first call that may close the cycle
            for (int64_t q = 0; q < jau_n && !line; q++)
                if (jau_r[q].fn == f && !strncmp(jau_r[q].kind, "rec.", 4)) { isize col = 0; jau_site(f, &jau_r[q], false, &line, &col); }
        } else {
            for (IrBlock *b = f->blocks; b && !H; b = b->next) if (b->id == r->blk) H = b;
            IrInstr *hc = H && H->term.cond ? jau_def(f, H->term.cond) : NULL;
            line = hc && hc->line ? hc->line : H ? H->term.line : 0;
        }
        char row[600], all[2000]; size_t at = 0; all[0] = 0;
        const IrName *fn = f->name;                          // as VRA's line names it, in both modes
        // A WRITTEN measure is the one the judge's VCs prove (`decreasing n`), whatever the finder
        // proposed beside it: it printed the finder's `n + 2147483648` for fib (Documentation).
        IrValue *wm = rec ? (f->has_decreasing ? f->measure_val : NULL) : (H && H->has_measure ? H->measure_val : NULL);
        if (!wm && r->unroll) {                              // bounded unrolling: no measure, a count of trips
            fprintf(stderr, "[measure] %.*s: loop at line %lld: no run takes %d trips in a row (the judge's)\n",
                    fn ? (int)fn->length : 1, fn ? fn->name : "?", (long long)line, (int)r->unroll);
            continue;
        }
        if (!wm && r->ti) {                                  // a transition invariant: one of its rows falls between any two states of a run
            int grp = jau_ti_group(r);
            for (int32_t j = 0; j < r->ti; j++) {            // a row after them only bounds (fd_max_as_ti's min)
                jau_row(f, r, j, row, sizeof row);
                at += (size_t)snprintf(all + at, at < sizeof all ? sizeof all - at : 0, "%s%s", j ? (grp ? ", " : "`, `") : "", row);
            }
            if (grp) fprintf(stderr, "[measure] %.*s: loop at line %lld: `%s(%s)` decreases (the judge's)\n",
                             fn ? (int)fn->length : 1, fn ? fn->name : "?", (long long)line, grp == 1 ? "max" : "min", all);
            else fprintf(stderr, "[measure] %.*s: loop at line %lld: between any two states of a run one of `%s` decreases (the judge's)\n",
                         fn ? (int)fn->length : 1, fn ? fn->name : "?", (long long)line, all);
            continue;
        }
        if (wm || r->nreg == 0) {
            // the components: a row continuing a MAX (cont 1) or a MIN (cont 2) joins the rows before
            // it into one, `max(x, y)`; a tuple is of components, not of rows (a MAX group printed as
            // `<x, y>` "lexicographically" said what this loop does not do: Documentation)
            int32_t nc = 0;
            if (wm) { jau_src(f, wm, all, sizeof all, 0); nc = 1; }
            for (int32_t j = 0; !wm && j < r->ncomp; j++) {
                bool starts = r->cont[j] == 0, grouped = j + 1 < r->ncomp && r->cont[j + 1] != 0;
                jau_row(f, r, j, row, sizeof row);
                if (starts) nc++;
                at += (size_t)snprintf(all + at, at < sizeof all ? sizeof all - at : 0, "%s%s%s%s", starts && j ? ", " : !starts ? ", " : "",
                                       starts && grouped ? (r->cont[j + 1] == 1 ? "max(" : "min(") : "", row,
                                       !starts && !(j + 1 < r->ncomp && r->cont[j + 1] != 0) ? ")" : "");
            }
            // a function whose calls are listed (rec.le, spec 12's cut) only keeps its measure from
            // rising at them: what falls is every cycle, not every call
            if (rec) fprintf(stderr, "[measure] %.*s: recursion at line %lld: `%s%s%s` %s (the judge's)\n",
                             fn ? (int)fn->length : 1, fn ? fn->name : "?", (long long)line, nc > 1 ? "<" : "", all, nc > 1 ? ">" : "",
                             r->nle ? "does not rise at any call that may close the cycle, and every cycle of calls lowers it"
                                    : "decreases at every call that may close the cycle");
            else fprintf(stderr, "[measure] %.*s: loop at line %lld: `%s%s%s` decreases%s (the judge's)\n",
                         fn ? (int)fn->length : 1, fn ? fn->name : "?", (long long)line, nc > 1 ? "<" : "", all,
                         nc > 1 ? ">" : "", nc > 1 ? " lexicographically" : "");
            continue;
        }
        for (int32_t j = 0; j < r->npre; j++) {               // a prefix first, lexicographically
            jau_row(f, r, j, row, sizeof row);
            at += (size_t)snprintf(all + at, at < sizeof all ? sizeof all - at : 0, "%s%s%s", j ? ", " : "first <", row, j + 1 == r->npre ? ">, then " : "");
        }
        for (int32_t k = 0; k < r->nreg; k++) {                // piecewise: each region's guard and tuple
            at += (size_t)snprintf(all + at, at < sizeof all ? sizeof all - at : 0, "%swhere ", k ? "; " : "");
            for (int32_t g = r->reg[k].g0; g < r->reg[k].g0 + r->reg[k].ng; g++) {
                jau_row(f, r, g, row, sizeof row);
                at += (size_t)snprintf(all + at, at < sizeof all ? sizeof all - at : 0, "%s%s >= 0", g > r->reg[k].g0 ? " and " : "", row);
            }
            at += (size_t)snprintf(all + at, at < sizeof all ? sizeof all - at : 0, ": <");
            for (int32_t t = r->reg[k].t0; t < r->reg[k].t0 + r->reg[k].nt; t++) {
                jau_row(f, r, t, row, sizeof row);
                at += (size_t)snprintf(all + at, at < sizeof all ? sizeof all - at : 0, "%s%s", t > r->reg[k].t0 ? ", " : "", row);
            }
            at += (size_t)snprintf(all + at, at < sizeof all ? sizeof all - at : 0, ">");
        }
        fprintf(stderr, "[measure] %.*s: loop at line %lld: piecewise, %s (the judge's)\n",
                fn ? (int)fn->length : 1, fn ? fn->name : "?", (long long)line, all);
    }
}
// The finder's accounts that ran out in the last run (finder.h's FD_WORK, one per function and one
// for the module): a refusal there may be the search's limit, and says so (spec 13: a refusal a
// budget caused names the budget, Documentation 2026-10-20)
static IrFunc *jau_out_fn[16]; static int32_t jau_nout_fn; static bool jau_out_more, jau_out_module;
static const char *jau_out_where(const IrFunc *f) {
    if (jau_out_module || jau_out_more) return "in this module";
    for (int32_t i = 0; i < jau_nout_fn; i++) if (jau_out_fn[i] == f) return "in this function";
    return NULL;
}
// Run the judge on `mod`. False with jau_internal set when it could not run, or reported a compiler
// bug: the caller refuses the program with exit 70, never emits it.
// PE.12: for each loop the judge refused, inputs the finder proposes (fd_witness, untrusted), each
// RUN (ir_interpret_witness) until one brings the header back to a state it was in; that one is
// E011's last note. The generator is offered again over the judge's region, which the judge is
// done with, with the claims the finder proposed. Only refused loops pay for it.
// " for f(366, t)" and ", with t zeroed": an integer or bool argument by value, any other by its
// parameter's name, said zeroed; nothing for a function without parameters (Documentation's words)
static void jau_call_text(IrFunc *f, const __int128 *val, char *call, size_t ncall, char *zero, size_t nzero) {
    const IrName *fnm = f->src_name ? f->src_name : f->name;
    int k = 0, nz = 0, nzall = 0;
    for (IrParam *p = f->params; p; p = p->next) {
        const IrType *ty = p->value ? p->value->type : NULL;
        if (!(ty && (ty->kind == IRT_INT || ty->kind == IRT_BOOL))) nzall++;
    }
    if (f->params) jau_cat(call, ncall, " for %.*s(", (int)fnm->length, fnm->name);
    for (IrParam *p = f->params; p; p = p->next, k++) {
        const IrType *ty = p->value ? p->value->type : NULL;
        const IrName *pn = p->value ? p->value->src_name : NULL;
        __int128 x = k < FD_WMAXP ? val[k] : 0;
        if (ty && ty->kind == IRT_BOOL) jau_cat(call, ncall, "%s%s", k ? ", " : "", x ? "true" : "false");
        else if (ty && ty->kind == IRT_INT && ty->is_signed) jau_cat(call, ncall, "%s%lld", k ? ", " : "", (long long)x);
        else if (ty && ty->kind == IRT_INT) jau_cat(call, ncall, "%s%llu", k ? ", " : "", (unsigned long long)x);
        else {
            jau_cat(call, ncall, "%s%.*s", k ? ", " : "", pn ? (int)pn->length : 1, pn ? pn->name : "_");
            jau_cat(zero, nzero, "%s%.*s", nz == 0 ? ", with " : nz == nzall - 1 ? " and " : ", ",
                    pn ? (int)pn->length : 1, pn ? pn->name : "_");
            nz++;
        }
    }
    if (f->params) jau_cat(call, ncall, ")");
    if (nz) jau_cat(zero, nzero, " zeroed");
}
// D1: the PRECONDITION the module's calls satisfy, suggested, never assumed (a function is judged
// on every input it accepts, LANGUAGE 5.1; an inferred precondition would make its verdict hang on
// every caller). Parameter pi of f: true where f is called at least once, every call is direct with
// a constant at pi, and nothing names f as a value (a call through a pointer could pass anything);
// lo and hi the least and greatest constant passed.
static bool jau_call_consts(IrFunc *mod, IrFunc *f, int32_t pi, int64_t *lo, int64_t *hi) {
    int32_t n = 0;
    const IrName *fn = f->name;
    for (IrFunc *g = mod; g; g = g->next)
        for (IrBlock *b = g->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next) {
                if ((i->op != IR_CALL && i->op != IR_FUNC_REF) || !i->aux.callee) continue;
                if (i->aux.callee->length != fn->length || memcmp(i->aux.callee->name, fn->name, (size_t)fn->length)) continue;
                if (i->op == IR_FUNC_REF || pi >= i->n_operands) return false;
                IrInstr *d = jau_def(g, i->operands[pi]);
                if (!d || d->op != IR_CONST) return false;
                int64_t v = d->aux.imm;
                if (!n || v < *lo) *lo = v;
                if (!n || v > *hi) *hi = v;
                n++;
            }
    return n > 0;
}
// ...a note line after the witness's: for the first integer parameter whose value there no call passes,
// AND whose nearest value the calls do pass ends the run (the witness run again with that one value
// changed: drain(1, 0) hangs for n = 10 too, so n is not the reason, d is), "no call in this module
// passes d = 0 (each passes 1 to 3): if d is never below 1, write `d i32 >= 1`"
static void jau_suggest_pre(IrFunc *mod, IrFunc *f, int32_t H, const FdWitness *cw, int np, long long *left, char *note, size_t n) {
    const __int128 *val = cw->val;
    int32_t k = 0;
    for (IrParam *p = f->params; p && k < FD_WMAXP; p = p->next, k++) {
        const IrType *ty = p->value ? p->value->type : NULL;
        const IrName *pn = p->value ? p->value->src_name : NULL;
        if (!ty || ty->kind != IRT_INT || !pn || pn->length < 1) continue;
        int64_t lo = 0, hi = 0;
        if (!jau_call_consts(mod, f, k, &lo, &hi)) continue;
        __int128 w = val[k];
        if (w >= lo && w <= hi) continue;                    // a call passes a value around it: no suggestion
        FdWitness alt = *cw;                                 // the same run, this parameter at the calls' nearest
        alt.val[k] = w < lo ? lo : hi;
        uint64_t kv[FD_WMAXK]; uint8_t kg[FD_WMAXK];
        int r = ir_interpret_witness_taped(f, mod, H, alt.val, alt.given, np < FD_WMAXP ? np : FD_WMAXP,
                                           2000000LL, 4096, alt.key, alt.nkey, kv, kg, left);
        if (r == IW_HANG) continue;                          // it still hangs: not this parameter's doing
        char ws[24], los[24], his[24], tn[8];
        if (ty->is_signed) { snprintf(ws, sizeof ws, "%lld", (long long)w); snprintf(los, sizeof los, "%lld", (long long)lo); snprintf(his, sizeof his, "%lld", (long long)hi); }
        else { snprintf(ws, sizeof ws, "%llu", (unsigned long long)w); snprintf(los, sizeof los, "%llu", (unsigned long long)(uint64_t)lo); snprintf(his, sizeof his, "%llu", (unsigned long long)(uint64_t)hi); }
        snprintf(tn, sizeof tn, "%s%d", ty->is_signed ? "i" : "u", ty->bits);
        char each[64];
        if (lo == hi) snprintf(each, sizeof each, "each passes %s", los); else snprintf(each, sizeof each, "each passes %s to %s", los, his);
        if (w < lo) jau_put(note, n, "no call in this module passes %.*s = %s (%s): if %.*s is never below %s, write `%.*s %s >= %s`",
                            (int)pn->length, pn->name, ws, each, (int)pn->length, pn->name, los, (int)pn->length, pn->name, tn, los);
        else jau_put(note, n, "no call in this module passes %.*s = %s (%s): if %.*s is never above %s, write `%.*s %s <= %s`",
                     (int)pn->length, pn->name, ws, each, (int)pn->length, pn->name, his, (int)pn->length, pn->name, tn, his);
        return;
    }
}
// " if nondet() returns 0 every time": the condition the last run rests on (w6), in Documentation's
// words: each extern by name ("()" when it takes nothing) with the value it returned, and "whatever
// its arguments" when one takes any. After a zeroed argument (", with t zeroed") it opens with a comma.
static void jau_tape_text(char *b, size_t n, bool comma) {
    int k = 0, nu = 0; bool args = false;
    for (int q = 0; q < iw_tape.n; q++) nu += iw_tape.used[q];
    for (int q = 0; q < iw_tape.n; q++) {
        if (!iw_tape.used[q]) continue;
        const IrFunc *g = iw_tape.fn[q]; const IrName *gn = g->src_name ? g->src_name : g->name;
        const IrType *rt = g->ret_type;
        args |= g->params != NULL;
        jau_cat(b, n, "%s%.*s%s returns ", k == 0 ? (comma ? ", if " : " if ") : k == nu - 1 ? " and " : ", ",
                (int)gn->length, gn->name, g->params ? "" : "()");
        if (rt->kind == IRT_BOOL) jau_cat(b, n, "%s", iw_tape.v[q] ? "true" : "false");
        else if (rt->is_signed) jau_cat(b, n, "%lld", (long long)(int64_t)iw_tape.v[q]);
        else jau_cat(b, n, "%llu", (unsigned long long)iw_tape.v[q]);
        k++;
    }
    if (k) jau_cat(b, n, " every time%s", args ? (nu == 1 ? ", whatever its arguments" : ", whatever their arguments") : "");
}
// PE.12 w5: a recursion the judge refused, run on fd_witness_enum's inputs until a call is made
// again while the same call is still running (ir_interpret_witness with header -1). The note goes
// on the recursion E011 (one a function) of the function that made that call when the judge refused
// one of its calls, else of f.
static void jau_rec_witness(IrFunc *mod, IrFunc *f) {
    FdWitness cand[49];
    int32_t nc = fd_witness_enum(f, cand, 49);
    int np = 0;
    for (IrParam *p = f->params; p; p = p->next) np++;
    long long left = 10000000LL;                       // the steps all of f's runs may spend
    for (int32_t c = 0; c < nc && left > 0; c++) {
        int r = ir_interpret_witness_taped(f, mod, -1, cand[c].val, cand[c].given, np < FD_WMAXP ? np : FD_WMAXP,
                                           100000LL, 0, NULL, 0, NULL, NULL, &left);
        if (r != IW_HANG || !iw_rep.f) continue;
        const JauRec *on = NULL;
        for (int64_t j = 0; j < jau_n && !on; j++)
            if (jau_r[j].k != JREC_PROVED && !strncmp(jau_r[j].kind, "rec.", 4) && jau_r[j].fn == iw_rep.caller) on = &jau_r[j];
        for (int64_t j = 0; j < jau_n && !on; j++)
            if (jau_r[j].k != JREC_PROVED && !strncmp(jau_r[j].kind, "rec.", 4) && jau_r[j].fn == f) on = &jau_r[j];
        if (!on) return;
        JauWit *x = realloc(jau_w, sizeof *x * (size_t)(jau_nw + 1));
        if (!x) return;
        jau_w = x;
        JauWit *w = &jau_w[jau_nw++]; memset(w, 0, sizeof *w);
        w->fn = on->fn; w->header = -1; w->at = on->at;
        char call[112] = "", zero[64] = "", again[112] = "", tape[96] = "";
        jau_call_text(f, cand[c].val, call, sizeof call, zero, sizeof zero);
        jau_tape_text(tape, sizeof tape, zero[0] != 0);
        // the call made again, as a user would type it when every argument is an integer or bool
        const IrName *gn = iw_rep.f->src_name ? iw_rep.f->src_name : iw_rep.f->name;
        bool scalar = true; int k = 0;
        for (IrParam *p = iw_rep.f->params; p; p = p->next, k++) {
            const IrType *ty = p->value ? p->value->type : NULL;
            if (k >= iw_rep.n || !iw_rep.isint[k] || !ty || (ty->kind != IRT_INT && ty->kind != IRT_BOOL)) scalar = false;
        }
        if (scalar) {
            jau_cat(again, sizeof again, "%.*s(", (int)gn->length, gn->name);
            k = 0;
            for (IrParam *p = iw_rep.f->params; p; p = p->next, k++) {
                const IrType *ty = p->value->type; uint64_t b = iw_rep.arg[k];
                if (ty->kind == IRT_BOOL) jau_cat(again, sizeof again, "%s%s", k ? ", " : "", b ? "true" : "false");
                else if (ty->is_signed) jau_cat(again, sizeof again, "%s%lld", k ? ", " : "", (long long)(int64_t)b);
                else jau_cat(again, sizeof again, "%s%llu", k ? ", " : "", (unsigned long long)b);
            }
            jau_cat(again, sizeof again, ") is called again before it returns");
        } else jau_cat(again, sizeof again, "%.*s is called again, with the same arguments, before it returns", (int)gn->length, gn->name);
        jau_put(w->note, sizeof w->note, "this recursion never returns%s%s%s: %s", call, zero, tape, again);
        return;
    }
}
// ── D.1: a refused check's EVIDENCE ─────────────────────────────────────────────────────────
// An input f fails a refused check on (an overflow, a value its type cannot hold, an index out of
// bounds, a division by zero), found by RUNNING f (ir_interpret_witness_taped, no loop watched).
// f's integer and bool parameters, and the integer and bool fields of a struct a parameter points
// to, take small and boundary values: 0 (or the least value the type admits), then one slot at a
// time at its greatest and least value, 1, 2, -1 and the integer constants f computes with, give
// or take one; then two slots, then three. The run is the trusted semantics: a note is written
// only when the interpreter's own check fails AT an obligation the judge refused, on an input the
// types admit (widths and refinements; a relation between fields is assumed where it is read, and
// a run that breaks it fails at that assume, which no record is). Untrusted search, confirmed by
// the run, within an allowance of steps and runs per function. Refused programs only.
// the instruction a record's check is at: its own, or a return's value (a `return x * k`'s narrow)
static IrInstr *jau_rec_at(const JauRec *q) {
    if (q->at) return q->at;
    if (q->fn && q->blk && q->blk->term.kind == IR_TERM_RET && q->blk->term.cond) return jau_def(q->fn, q->blk->term.cond);
    return NULL;
}
#define JAU_FSLOT 8
#define JAU_FVAL 12
typedef struct { int k, j; const IrType *t; } JauSlot;
static bool jau_check_kind(const char *k) {
    return !strncmp(k, "bounds", 6) || !strncmp(k, "narrow", 6) || !strcmp(k, "shift") ||
           !strcmp(k, "divovf") || !strcmp(k, "divzero") || !strcmp(k, "nonzero");
}
static bool jau_enum(const IrType *t) { return t && t->kind == IRT_SUM && t->n_fields > 0 && ir_layout_of((IrType *)t).all_empty; }
static bool jau_fits(const IrType *t, __int128 v) {
    if (!t) return false;
    if (jau_enum(t)) return v >= 0 && v < t->n_fields;
    if (t->kind == IRT_BOOL) return v == 0 || v == 1;
    if (t->kind != IRT_INT || !it_fits(v, t)) return false;
    if (t->has_refine && (v < t->refine_lo || v > t->refine_hi)) return false;
    return !(t->has_ne && v == t->refine_ne);
}
// the values slot type t is tried at besides its base: extremes first, then f's constants
static int jau_fvals(const IrType *t, __int128 base, const int64_t *ks, int nk, __int128 *out) {
    if (t->kind == IRT_BOOL) { if (base == 0) out[0] = 1; else out[0] = 0; return 1; }
    if (jau_enum(t)) { int n = 0; for (int v = 0; v < t->n_fields && n < JAU_FVAL; v++) if (v != base) out[n++] = v; return n; }
    __int128 lo = it_min(t), hi = it_max(t);
    if (t->has_refine) { if ((__int128)t->refine_lo > lo) lo = t->refine_lo; if ((__int128)t->refine_hi < hi) hi = t->refine_hi; }
    __int128 c[6 + 3 * 16]; int nc = 0, n = 0;
    c[nc++] = hi; c[nc++] = lo; c[nc++] = 1; c[nc++] = hi - 1; c[nc++] = 2; c[nc++] = -1;
    for (int q = 0; q < nk; q++) { c[nc++] = ks[q]; c[nc++] = (__int128)ks[q] + 1; c[nc++] = (__int128)ks[q] - 1; }
    for (int q = 0; q < nc && n < JAU_FVAL; q++) {
        if (c[q] == base || !jau_fits(t, c[q])) continue;
        bool dup = false;
        for (int r = 0; r < n && !dup; r++) dup = out[r] == c[q];
        if (!dup) out[n++] = c[q];
    }
    return n;
}
// D.4: the values an array's or slice's elements are filled with besides 0: the type's extremes,
// then middle magnitudes (+-2^(3w/4), +-2^(w/2), +-2^(w/4): a product of two of them, or a sum of
// a few, may fit where the extremes' overflow first), 1 and -1
static int jau_fill_vals(const IrType *t, __int128 base, __int128 *out) {
    if (!t || t->kind != IRT_INT || t->bits < 4 || t->bits > 64) return 0;
    __int128 c[12]; int nc = 0, n = 0;
    c[nc++] = it_max(t); c[nc++] = it_min(t);
    for (int q = 3; q >= 1; q--) { __int128 p = (__int128)1 << (t->bits * q / 4); c[nc++] = p; c[nc++] = -p; }
    c[nc++] = 1; c[nc++] = -1;
    for (int q = 0; q < nc && n < JAU_FVAL; q++) {
        if (c[q] == base || !jau_fits(t, c[q])) continue;
        bool dup = false;
        for (int r = 0; r < n && !dup; r++) dup = out[r] == c[q];
        if (!dup) out[n++] = c[q];
    }
    return n;
}
static void jau_fval_text(const IrType *t, __int128 v, char *b, size_t n) {
    if (jau_enum(t) && v >= 0 && v < t->n_fields && t->field_names && t->field_names[v] && t->sname)
        jau_put(b, n, "%.*s.%.*s", (int)t->sname->length, t->sname->name, (int)t->field_names[v]->length, t->field_names[v]->name);
    else if (t && t->kind == IRT_BOOL) jau_put(b, n, "%s", v ? "true" : "false");
    else if (t && t->kind == IRT_INT && !t->is_signed) jau_put(b, n, "%llu", (unsigned long long)v);
    else jau_put(b, n, "%lld", (long long)v);
}
// "this overflows for coin(m, 5), with m.credit = 1000 and m.change_out = 4294967295": the call
// with each integer or bool argument by value and any other by its parameter's name; then what
// those hold: a struct's fields that are not 0 (one with none, "m zeroed"), a slice's elements
static void jau_fail_note(IrFunc *f, const JauRec *q, const JauSlot *sl, int ns, const __int128 *cur, char *b, size_t n) {
    const char *verb;
    const IrInstr *qa = jau_rec_at(q);
    int op = qa ? (int)qa->op : -1;
    if (!strncmp(q->kind, "bounds", 6)) verb = "this index is out of bounds";
    else if (!strcmp(q->kind, "divzero")) verb = "this divides by 0";
    else if (!strcmp(q->kind, "nonzero")) verb = "this argument is 0";
    else if (!strcmp(q->kind, "shift") || op == IR_SHL) verb = "this shift loses bits";
    else if (!strcmp(q->kind, "divovf")) verb = "this division overflows";
    else if (op == IR_CAST) verb = "this value does not fit its target type";
    else verb = "this overflows";
    const IrName *fnm = f->src_name ? f->src_name : f->name;
    char call[160] = "", part[8][64]; int np = 0, k = 0;
    jau_put(call, sizeof call, "%s for %.*s(", verb, (int)fnm->length, fnm->name);
    for (IrParam *p = f->params; p; p = p->next, k++) {
        const IrType *ty = p->value ? p->value->type : NULL;
        const IrName *pn = p->value ? p->value->src_name : NULL;
        int pl = pn ? (int)pn->length : 1; const char *ps = pn ? pn->name : "_";
        if (ty && (ty->kind == IRT_INT || ty->kind == IRT_BOOL || jau_enum(ty))) {
            __int128 v = 0;
            for (int s = 0; s < ns; s++) if (sl[s].k == k && sl[s].j == -1) v = cur[s];
            char t[48]; jau_fval_text(ty, v, t, sizeof t);
            jau_cat(call, sizeof call, "%s%s", k ? ", " : "", t);
            continue;
        }
        jau_cat(call, sizeof call, "%s%.*s", k ? ", " : "", pl, ps);
        __int128 fv = 0;                                 // D.4: the elements' fill
        for (int s = 0; s < ns; s++) if (sl[s].k == k && sl[s].j == -3) fv = cur[s];
        if (ty && ty->kind == IRT_SLICE) {
            __int128 L = 0;
            for (int s = 0; s < ns; s++) if (sl[s].k == k && sl[s].j == -2) L = cur[s];
            if (np < 8) {
                char t[48]; jau_fval_text(ty->elem, fv, t, sizeof t);
                jau_put(part[np], sizeof part[np], "%.*s = [", pl, ps);
                for (int e = 0; e < (int)L; e++) jau_cat(part[np], sizeof part[np], "%s%s", e ? ", " : "", t);
                jau_cat(part[np], sizeof part[np], "]");
                np++;
            }
            continue;
        }
        if (ty && (ty->kind == IRT_ARRAY || (ty->kind == IRT_PTR && ty->elem && ty->elem->kind == IRT_ARRAY)) && fv != 0) {
            if (np < 8) { char t[48]; jau_fval_text(ty->elem, fv, t, sizeof t); jau_put(part[np++], sizeof part[0], "every element of %.*s = %s", pl, ps, t); }
            continue;
        }
        const IrType *st = ty && ty->kind == IRT_PTR ? ty->elem : ty;
        bool any = false;
        for (int s = 0; s < ns && np < 8; s++) {
            if (sl[s].k != k || sl[s].j < 0 || cur[s] == 0 || !st || !st->field_names) continue;
            const IrName *fl = st->field_names[sl[s].j];
            char t[48]; jau_fval_text(sl[s].t, cur[s], t, sizeof t);
            jau_put(part[np++], sizeof part[0], "%.*s.%.*s = %s", pl, ps, fl ? (int)fl->length : 1, fl ? fl->name : "?", t);
            any = true;
        }
        if (!any && np < 8) jau_put(part[np++], sizeof part[0], "%.*s zeroed", pl, ps);
    }
    jau_cat(call, sizeof call, ")");
    jau_put(b, n, "%s", call);
    for (int q2 = 0; q2 < np; q2++)
        jau_cat(b, n, "%s%s", q2 == 0 ? ", with " : q2 == np - 1 ? " and " : ", ", part[q2]);
}
// a run's failure is at record q: the same instruction; a returned value that does not fit, at the
// return (its check's place is the return's: interp.h ii_land); or (an access checked at its load)
// the same place and the same class of check. fa is compared, never read (iw_fail_at).
static bool jau_fail_matches(const JauRec *q, const IrInstr *fa) {
    const IrInstr *qa = jau_rec_at(q);
    if (!qa || !fa) return false;
    if (qa == fa) return true;
    if (!q->at && q->blk && q->blk->term.kind == IR_TERM_RET && !strncmp(q->kind, "narrow", 6))
        return iw_fail_line && iw_fail_line == (long long)q->blk->term.line && iw_fail_col == (long long)q->blk->term.col &&
               strstr(ii_why, "lands in") != NULL;
    if (!iw_fail_line || iw_fail_line != (long long)qa->line || iw_fail_col != (long long)qa->col) return false;
    if (!strncmp(q->kind, "bounds", 6)) return strstr(ii_why, "access at index") != NULL;
    if (!strcmp(q->kind, "divzero")) return strstr(ii_why, "by zero") != NULL;
    return false;
}
static void jau_fail_witness(IrFunc *mod, IrFunc *f) {
    JauSlot sl[JAU_FSLOT]; int ns = 0, k = 0, np = 0;
    JauSlot fl[JAU_FSLOT]; int nfl = 0;                   // D.4: the fill slots, after every other
    for (IrParam *p = f->params; p; p = p->next, k++) {
        np++;
        const IrType *ty = p->value ? p->value->type : NULL;
        if (ty && (ty->kind == IRT_INT || ty->kind == IRT_BOOL || jau_enum(ty))) {
            if (k < FD_WMAXP && ns < JAU_FSLOT) sl[ns++] = (JauSlot){ k, -1, ty };
            continue;
        }
        const IrType *st = ty && ty->kind == IRT_PTR ? ty->elem : ty;
        if (st && st->kind == IRT_STRUCT && !(ty->kind == IRT_STRUCT && ir_struct_layout(st).packed)) {
            for (int j = 0; j < st->n_fields && ns < JAU_FSLOT; j++) {
                const IrType *ft = st->fields ? st->fields[j] : NULL;
                if (ft && (ft->kind == IRT_INT || ft->kind == IRT_BOOL || jau_enum(ft))) sl[ns++] = (JauSlot){ k, j, ft };
            }
            continue;
        }
        if (ty && ty->kind == IRT_PTR && ty->elem && ty->elem->kind == IRT_ARRAY && ty->elem->array_len >= 0) {   // an array's storage: a fill (D.4)
            if (ty->elem->elem && ty->elem->elem->kind == IRT_INT && nfl < JAU_FSLOT) fl[nfl++] = (JauSlot){ k, -3, ty->elem->elem };
            continue;
        }
        if (ty && ty->kind == IRT_PTR && ty->elem && (ty->elem->kind == IRT_INT || ty->elem->kind == IRT_BOOL)) continue;
        if (ty && ty->kind == IRT_ARRAY && ty->array_len >= 0) {   // by value: its elements one fill slot (D.4)
            if (ty->elem && ty->elem->kind == IRT_INT && nfl < JAU_FSLOT) fl[nfl++] = (JauSlot){ k, -3, ty->elem };
            continue;
        }
        if (ty && ty->kind == IRT_SLICE && ty->elem) {     // its length a slot (j = -2), its elements a fill
            if (ns < JAU_FSLOT) sl[ns++] = (JauSlot){ k, -2, ty };
            if (ty->elem->kind == IRT_INT && nfl < JAU_FSLOT) fl[nfl++] = (JauSlot){ k, -3, ty->elem };
            continue;
        }
        return;                                          // a parameter the runner cannot give
    }
    int nold = ns;                                       // the slots D.1 searched; the fills after
    for (int q = 0; q < nfl && ns < JAU_FSLOT; q++) sl[ns++] = fl[q];
    int64_t ks[16]; int nk = 0;                           // the constants f computes with
    for (IrBlock *b = f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next) {
            if (i->n_operands < 2 || (i->op != IR_ICMP && i->op != IR_ADD && i->op != IR_SUB && i->op != IR_MUL)) continue;
            for (int o = 0; o < 2; o++) {
                IrInstr *d = fd_def_in(f, i->operands[o]);
                if (!d || d->op != IR_CONST) continue;
                __int128 cv = fd_const(d);
                if (cv > INT64_MAX || cv < INT64_MIN) continue;
                bool have = false;
                for (int q = 0; q < nk && !have; q++) have = ks[q] == (int64_t)cv;
                if (!have && nk < 16) ks[nk++] = (int64_t)cv;
            }
        }
    __int128 base[JAU_FSLOT], vals[JAU_FSLOT][JAU_FVAL]; int nv[JAU_FSLOT];
    for (int s = 0; s < ns; s++) {
        base[s] = 0;
        if (sl[s].j == -2) { nv[s] = 3; vals[s][0] = 1; vals[s][1] = 2; vals[s][2] = 3; continue; }   // a slice's length
        if (sl[s].j == -3) { nv[s] = jau_fill_vals(sl[s].t, 0, vals[s]); continue; }                      // its elements' fill
        if (!jau_fits(sl[s].t, 0)) {
            __int128 lo = sl[s].t->has_refine && (__int128)sl[s].t->refine_lo > it_min(sl[s].t) ? sl[s].t->refine_lo : it_min(sl[s].t);
            if (!jau_fits(sl[s].t, lo)) return;
            base[s] = lo;
        }
        nv[s] = jau_fvals(sl[s].t, base[s], ks, nk, vals[s]);
    }
    int want = 0;
    for (int64_t j = 0; j < jau_n; j++) {
        const JauRec *q = &jau_r[j];
        if (q->fn == f && q->k != JREC_PROVED && jau_rec_at(q) && jau_check_kind(q->kind)) want++;
    }
    long long left = 10000000LL;                          // the steps all of f's runs may spend
    int runs = 0;
    __int128 cur[JAU_FSLOT];
    int pick[3], at[3];
    // pass 0: the slots D.1 searched, as it did; pass 1 (D.4), for what is still wanted: every choice
    // that sets a fill slot
    for (int pass = 0; pass < 2; pass++) {
    int nsl = pass ? ns : nold;
    if (pass && (nsl == nold || want <= 0)) break;
    for (int depth = pass; depth <= 3 && depth <= nsl && want > 0 && left > 0 && runs < 4000; depth++) {
        for (int d = 0; d < depth; d++) pick[d] = d;
        for (;;) {                                       // each set of `depth` slots...
            int lim[3];
            for (int d = 0; d < depth; d++) { lim[d] = nv[pick[d]] < (depth == 3 ? 6 : JAU_FVAL) ? nv[pick[d]] : (depth == 3 ? 6 : JAU_FVAL); at[d] = 0; }
            bool empty = false, fill = !pass;
            for (int d = 0; d < depth; d++) { empty = empty || lim[d] == 0; fill = fill || pick[d] >= nold; }
            while (!empty && fill && want > 0 && left > 0 && runs < 4000) {   // ...at each choice of values
                for (int s = 0; s < ns; s++) cur[s] = base[s];
                for (int d = 0; d < depth; d++) cur[pick[d]] = vals[pick[d]][at[d]];
                __int128 val[FD_WMAXP]; uint8_t given[FD_WMAXP];
                memset(val, 0, sizeof val); memset(given, 0, sizeof given);
                iw_nfields = 0;
                for (int s = 0; s < ns; s++) {
                    if (sl[s].j == -1) { val[sl[s].k] = cur[s]; given[sl[s].k] = 1; }
                    else if (iw_nfields < 16) iw_fields[iw_nfields++] = (IwField){ sl[s].k, sl[s].j, cur[s] };   // a field, or a slice's length (j = -2)
                }
                runs++;
                int r = ir_interpret_witness_taped(f, mod, INT32_MAX, val, given, np < FD_WMAXP ? np : FD_WMAXP,
                                                   200000LL, 1, NULL, 0, NULL, NULL, &left);
                iw_nfields = 0;
                const IrInstr *fa = iw_fail_at;
                for (int64_t j = 0; r == IW_FAILED && j < jau_n; j++) {
                    const JauRec *q = &jau_r[j];
                    if (q->fn != f || q->k == JREC_PROVED || !jau_check_kind(q->kind) || !jau_fail_matches(q, fa)) continue;
                    bool done = false;
                    for (int32_t w = 0; w < jau_nw && !done; w++) done = jau_w[w].fn == f && jau_w[w].header == -2 && jau_w[w].at == jau_rec_at(q);
                    if (done) continue;
                    JauWit *x = realloc(jau_w, sizeof *x * (size_t)(jau_nw + 1));
                    if (!x) return;
                    jau_w = x;
                    JauWit *w = &jau_w[jau_nw++]; memset(w, 0, sizeof *w);
                    w->fn = f; w->header = -2; w->at = jau_rec_at(q);
                    jau_fail_note(f, q, sl, ns, cur, w->note, sizeof w->note);
                    for (int64_t j2 = 0; j2 < jau_n; j2++)            // bounds.lo and .hi at one access: one note
                        if (jau_r[j2].fn == f && jau_rec_at(&jau_r[j2]) == jau_rec_at(q) && jau_r[j2].k != JREC_PROVED && jau_check_kind(jau_r[j2].kind)) want--;
                }
                int d = depth - 1;                           // the next choice of values
                while (d >= 0 && ++at[d] == lim[d]) { at[d] = 0; d--; }
                if (d < 0) break;
            }
            int d = depth - 1;                               // the next set of slots
            while (d >= 0 && pick[d] == nsl - depth + d) d--;
            if (d < 0) break;
            pick[d]++;
            for (int e = d + 1; e < depth; e++) pick[e] = pick[e - 1] + 1;
        }
    }
    }
}
static void jau_fail_witnesses(IrFunc *mod) {
    IrFunc *tried[64]; int32_t ntried = 0;
    for (int64_t j = 0; j < jau_n && ntried < 64; j++) {
        const JauRec *q = &jau_r[j];
        if (q->k == JREC_PROVED || !q->fn || q->fn->is_extern || !jau_check_kind(q->kind) || !jau_rec_at(q)) continue;
        bool seen = false;
        for (int32_t t = 0; t < ntried && !seen; t++) seen = tried[t] == q->fn;
        if (seen) continue;
        tried[ntried++] = q->fn;
        jau_fail_witness(mod, q->fn);
    }
}
// D.3: a refused narrowing `as` of a PARAMETER slice's length, with no run-based note, says how long
// the slice can be: any length up to MAX_LEN(T) (jg_len_max, the object-size model) is an input the
// types admit, and D.1 cannot run on one past the target type (2^32 bytes and more). The note states
// the type-level fact only; the refusal is the judge's.
static void jau_len_notes(void) {
    for (int64_t j = 0; j < jau_n; j++) {
        const JauRec *q = &jau_r[j];
        if (q->k == JREC_PROVED || !q->fn || q->fn->is_extern || strncmp(q->kind, "narrow", 6)) continue;
        IrInstr *at = jau_rec_at(q);
        if (!at || at->op != IR_CAST || at->n_operands < 1 || !at->result || !at->result->type ||
            at->result->type->kind != IRT_INT) continue;
        bool done = false;
        for (int32_t w = 0; w < jau_nw && !done; w++) done = jau_w[w].fn == q->fn && jau_w[w].header == -2 && jau_w[w].at == at;
        if (done) continue;
        IrInstr *ln = jau_def(q->fn, at->operands[0]);
        if (!ln || ln->op != IR_SLICE_LEN || ln->n_operands < 1) continue;
        IrValue *s = ln->operands[0];
        bool param = false;
        for (IrParam *p = q->fn->params; p && !param; p = p->next) param = p->value == s;
        if (!param || !s->type || s->type->kind != IRT_SLICE) continue;
        int64_t mx = jg_len_max(s->type);
        if ((__int128)mx <= it_max(at->result->type)) continue;
        JauWit *x = realloc(jau_w, sizeof *x * (size_t)(jau_nw + 1));
        if (!x) return;
        jau_w = x;
        JauWit *w = &jau_w[jau_nw++]; memset(w, 0, sizeof *w);
        w->fn = q->fn; w->header = -2; w->at = at;
        int nl = s->src_name && s->src_name->length > 0 && s->src_name->length < 40 ? (int)s->src_name->length : 0;
        snprintf(w->note, sizeof w->note, "`%.*s.len` can be up to %lld (a slice holds at most "
                 "ISIZE_MAX / sizeof(element) elements), past the target type",
                 nl ? nl : 1, nl ? s->src_name->name : "s", (long long)mx);
    }
}
static void jau_witnesses(IrFunc *mod, JFinder *F, char *region, size_t cap, const JClaim *cl, int32_t ncl) {
    JGenOffer offer; memset(&offer, 0, sizeof offer);
    offer.buf = region; offer.cap = cap; offer.mod = mod;
    JudgeGen gen = jgen_offer(&offer);
    const JudgeGen *saved = F->gen; F->gen = &gen;
    IrFunc *tried[64]; int32_t ntried = 0;              // the recursions run (w5), once a function
    for (int64_t j = 0; j < jau_n; j++) {
        const JauRec *q = &jau_r[j];
        if (q->k != JREC_PROVED && !strncmp(q->kind, "rec.", 4) && q->fn && !q->fn->is_extern) {
            bool seen = false;
            for (int32_t t = 0; t < ntried && !seen; t++) seen = tried[t] == q->fn;
            bool noted = false;                         // a call of this function's is already noted
            for (int32_t w = 0; w < jau_nw && !noted; w++) noted = jau_w[w].header == -1 && jau_w[w].fn == q->fn;
            if (!seen && !noted && ntried < 64) { tried[ntried++] = q->fn; jau_rec_witness(mod, q->fn); }
            continue;
        }
        if (q->k == JREC_PROVED || strncmp(q->kind, "rank.", 5)) continue;
        IrBlock *H = jau_header(q);
        if (!H || !q->fn || q->fn->is_extern) continue;
        bool done = false;
        for (int32_t w = 0; w < jau_nw && !done; w++) done = jau_w[w].fn == q->fn && jau_w[w].header == H->id;
        if (done) continue;
        IrFunc *f = q->fn;
        FdWitness cand[4 + 64];
        int32_t nc = fd_witness(F, f, H->id, cl, ncl, cand, 4);
        nc += fd_witness_probe(f, H->id, nc ? &cand[0] : NULL, cand + nc, 64);   // then small inputs and its constants (w7)
        int np = 0;
        for (IrParam *p = f->params; p; p = p->next) np++;
        bool found = false;
        long long left = 30000000LL;                   // the steps all of this loop's runs may spend
        for (int32_t c0 = 0; c0 < nc && !found; c0++)
          for (int vk = 0; vk < 3 && !found; vk++) {
            FdWitness one;
            if (!fd_witness_variant(&cand[c0], f, vk, &one)) continue;
            FdWitness *cw = &one;
            uint64_t kv[FD_WMAXK]; uint8_t kg[FD_WMAXK];
            int r = ir_interpret_witness_taped(f, mod, H->id, cw->val, cw->given, np < FD_WMAXP ? np : FD_WMAXP,
                                               2000000LL, 4096, cw->key, cw->nkey, kv, kg, &left);
            if (r != IW_HANG) continue;
            found = true;
            JauWit *x = realloc(jau_w, sizeof *x * (size_t)(jau_nw + 1));
            if (!x) break;
            jau_w = x;
            JauWit *w = &jau_w[jau_nw++]; memset(w, 0, sizeof *w);
            w->fn = f; w->header = H->id;
            // The note, in Documentation's words (2026-10-25): the call as a user would type it, an
            // integer or bool argument by value, any other by its parameter's NAME and said zeroed;
            // no call for a function without parameters; the variables of the repeated state by their
            // source names; the period and the stem. No "checked by running it": it is printed only
            // on a repeated state, so it is a fact; the documentation says how it is known.
            char call[112] = "", zero[64] = "", st[112] = "", tape[96] = "";
            jau_call_text(f, cw->val, call, sizeof call, zero, sizeof zero);
            jau_tape_text(tape, sizeof tape, zero[0] != 0);
            int shown = 0, nshow = 0;
            for (int32_t q2 = 0; q2 < cw->nkey; q2++) {
                char nm[48]; jau_name(f, cw->key[q2], nm, sizeof nm);
                if (kg[q2] && nm[0] != '%' && nm[0] != '?') nshow++;
            }
            for (int32_t q2 = 0; q2 < cw->nkey; q2++) {
                if (!kg[q2]) continue;
                char nm[48]; jau_name(f, cw->key[q2], nm, sizeof nm);
                if (nm[0] == '%' || nm[0] == '?') continue;
                IrValue *kvv = jau_value_of(f, cw->key[q2]);
                const IrType *ct = kvv ? kvv->type : NULL;
                if (ct && ct->kind == IRT_PTR) ct = ct->elem;
                char val[32];
                if (ct && ct->kind == IRT_BOOL) snprintf(val, sizeof val, "%s", kv[q2] ? "true" : "false");
                else if (ct && ct->kind == IRT_INT && !ct->is_signed) snprintf(val, sizeof val, "%llu", (unsigned long long)kv[q2]);
                else snprintf(val, sizeof val, "%lld", (long long)(int64_t)kv[q2]);
                jau_cat(st, sizeof st, "%s%s = %s", shown == 0 ? "" : shown == nshow - 1 ? " and " : ", ", nm, val);
                shown++;
            }
            // the cells the run left out of the state (lap_only.h): they change, and the note says so
            char lapn[96] = ""; int nl = 0, nlall = 0;
            uint8_t *lap = calloc((size_t)(f->next_value_id > 0 ? f->next_value_id : 1), 1);
            if (lap && ir_lap_only(f, H, lap))
                for (int pass = 0; pass < 2; pass++)
                    for (int32_t v = 0; v < f->next_value_id; v++) {
                        if (lap[v] != IR_LAP_CELL) continue;
                        char nm[48]; jau_name(f, v, nm, sizeof nm);
                        if (nm[0] == '%' || nm[0] == '?') continue;
                        if (pass == 0) { nlall++; continue; }
                        jau_cat(lapn, sizeof lapn, "%s%s", nl == 0 ? "" : nl == nlall - 1 ? " and " : ", ", nm);
                        nl++;
                    }
            free(lap);
            // the run's repeat (iw_cyc), not the proposal's shape (cw->stem, cw->period)
            static const char *const nth[] = { "first", "second", "third", "fourth", "fifth", "sixth", "seventh", "eighth", "ninth", "tenth" };
            static const char *const num[] = { "zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten" };
            char period[40], stem[48] = "";
            if (iw_cyc.period == 1) snprintf(period, sizeof period, "after every lap");
            else if (iw_cyc.period <= 10) snprintf(period, sizeof period, "every %s laps", num[iw_cyc.period]);
            else snprintf(period, sizeof period, "every %d laps", iw_cyc.period);
            if (iw_cyc.stem >= 1 && iw_cyc.stem < 10) snprintf(stem, sizeof stem, ", from the %s lap on", nth[iw_cyc.stem]);
            else if (iw_cyc.stem >= 10) snprintf(stem, sizeof stem, ", from lap %d on", iw_cyc.stem + 1);
            isize ln = 0, cl0 = 0; jau_site(f, q, true, &ln, &cl0);
            char head[200];
            jau_put(head, sizeof head, "this loop never ends%s%s%s", call, zero, tape);
            if (shown) jau_put(w->note, sizeof w->note, "%s: at line %lld, %s %s %s%s", head, (long long)ln, st,
                               shown == 1 ? "comes back" : "come back", period, stem);
            else if (nl) jau_put(w->note, sizeof w->note, "%s: at line %lld, no lap changes anything but %s%s", head, (long long)ln, lapn, stem);
            else jau_put(w->note, sizeof w->note, "%s: at line %lld, no lap changes anything%s", head, (long long)ln, stem);   // no variable to name (Documentation)
            if (nl && shown) jau_cat(w->note, sizeof w->note, "; %s %s too, but nothing in the loop depends on %s", lapn,
                                     nl == 1 ? "changes" : "change", nl == 1 ? "it" : "them");
            else if (nl) jau_cat(w->note, sizeof w->note, ", and nothing in the loop depends on %s", nl == 1 ? "it" : "them");
            w->pre[0] = 0;
            jau_suggest_pre(mod, f, H->id, cw, np, &left, w->pre, sizeof w->pre);
          }
    }
    F->gen = saved;
}
static bool judge_authority_run(IrFunc *mod) {
    free(jau_r); jau_r = NULL; jau_n = jau_cap = 0; jau_oom = false; jau_internal[0] = 0;
    free(jau_w); jau_w = NULL; jau_nw = 0;
    jau_nout_fn = 0; jau_out_more = jau_out_module = false;
    jsh_nhdr = 0;                                     // VRA's header states: the finder's candidates
    jau_vra_release();
    bool keep = !vra_cert_out && !vra_check_mode;
    int32_t nf = 0;
    for (IrFunc *f = mod; f; f = f->next) nf++;
    if (keep && !(jau_vra = calloc((size_t)(nf ? nf : 1), sizeof *jau_vra))) keep = false;
    for (IrFunc *f = mod; f; f = f->next) {
        if (f->is_extern || !f->entry) continue;
        vra_header_sink = jsh_hdr_sink; vra_header_ctx = NULL;
        Vra *VH = vra_analyze(f);
        vra_header_sink = NULL;
        if (VH && keep) { jau_vra[jau_nvra].fn = f; jau_vra[jau_nvra].V = VH; jau_nvra++; }
        else if (VH) vra_free(VH);
    }
    size_t cap = (size_t)1 << 28, wcap = (size_t)1 << 26;
    char *buf = malloc(cap), *work = malloc(wcap);
    JFinder F; memset(&F, 0, sizeof F);
    F.work = work; F.worksz = wcap; F.use_vra = true; F.hdr = jsh_hdr; F.nhdr = jsh_nhdr;
    F.lim.pivot = 100000; F.lim.node = 4096; F.lim.leaf = 4096;
    JshCtx jc = { work, wcap, &F, NULL, NULL, NULL, 0 };
    JudgeCalls calls = { &jc, jsh_solve, jsh_propose };
    JudgeLimits lim; lim.lim = F.lim;
    char err[200] = "";
    bool ran = buf && work;
    if (ran) {
        JMem m = jmem_over(buf, cap);
        ran = judge_module(mod, &lim, &calls, jau_sink, NULL, &m, err, sizeof err);
    } else snprintf(err, sizeof err, "no memory for the judge's region");
    if (!ran && !jau_internal[0]) snprintf(jau_internal, sizeof jau_internal, "the judge could not run: %s", err);
    if (jau_oom && !jau_internal[0]) snprintf(jau_internal, sizeof jau_internal, "out of memory keeping the judge's records");
    if (ran && jau_dump_measures) jau_print_measures(jc.last_rk, jc.last_rk ? F.nrk : 0);
    if (ran && !jau_internal[0]) jau_witnesses(mod, &F, buf, cap, jc.last, jc.last ? jc.nlast : 0);
    if (ran && !jau_internal[0]) jau_fail_witnesses(mod);      // D.1
    if (ran && !jau_internal[0]) jau_len_notes();              // D.3
    jau_nout_fn = F.nout_fn; jau_out_more = F.out_more; jau_out_module = F.out_module;
    for (int32_t i = 0; i < F.nout_fn; i++) jau_out_fn[i] = F.out_fn[i];
    free(buf); free(work); free(jc.last); free(jc.last_rk); free(jc.last_gc);
    for (int i = 0; i < jsh_nhdr; i++) free((void *)jsh_hdr[i].r);
    free(jsh_hdr); jsh_hdr = NULL; jsh_nhdr = jsh_chdr = 0;
    return !jau_internal[0];
}

// Where VRA would put a record's diagnostic. An instruction's position; a return's landing at the
// returned value's definition (VRA files a returned quotient's narrowing at the division), else at
// the return; a loop's termination at its header's test (the predecessor of a back edge branches to
// the header; an `outside` sits at the header itself).
static IrInstr *jau_def(IrFunc *f, IrValue *v) {
    for (IrBlock *b = f->blocks; v && b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next) if (i->result == v) return i;
    return NULL;
}
static IrBlock *jau_header(const JauRec *q) {
    IrBlock *b = q->blk;
    if (!b) return NULL;
    if (!q->at && b->is_loop_header && strstr(q->kind, ".fall") && q->k == JREC_OUTSIDE) return b;
    if (b->term.a && b->term.a->is_loop_header) return b->term.a;
    if (b->term.b && b->term.b->is_loop_header) return b->term.b;
    return b->is_loop_header ? b : NULL;
}
static void jau_site(IrFunc *f, const JauRec *q, bool loop, isize *line, isize *col) {
    *line = 0; *col = 0;
    if (loop) {
        IrBlock *H = jau_header(q);
        if (!H) return;
        IrInstr *hc = H->term.cond ? jau_def(f, H->term.cond) : NULL;
        if (hc && hc->line) { *line = hc->line; *col = hc->col; }
        else { *line = H->term.line; *col = H->term.col; }
        return;
    }
    if (q->at) { *line = q->at->line; *col = q->at->col; return; }
    if (q->blk && q->blk->term.kind == IR_TERM_RET && q->blk->term.cond) {
        IrInstr *d = jau_def(f, q->blk->term.cond);
        if (d && d->line) { *line = d->line; *col = d->col; return; }
    }
    if (q->blk) { *line = q->blk->term.line; *col = q->blk->term.col; }
}

// An `outside` reason as the user reads it. The generator's reasons name its own steps ("atom.mul
// ... step A", "F1 and F2"), which mean nothing outside it. NULL: no second line at all, because the
// first already says it (E011 is "no measure could be inferred").
static const char *jau_reason_text(const char *r) {
    if (!r || !r[0]) return "this is beyond what the prover can state yet";
    if (strstr(r, "no ranking function proposed") || strstr(r, "no measure proposed")) return NULL;
    if (strstr(r, "atom.mul")) return "the prover cannot yet bound a product of two variables";
    if (strstr(r, "float converted")) return "the prover cannot yet bound a float converted to an integer";
    if (strstr(r, "pointer that may close a recursion")) return "a call through a function pointer may close this recursion, and the prover cannot rank such a call yet";
    if (strstr(r, "written measure")) return "the prover cannot read the `decreasing` measure written as a sum of terms it tracks";
    if (strstr(r, "no length is known")) return "the prover knows no length for what is indexed here";
    if (strstr(r, "per lane")) return "the prover cannot yet check a value given per vector lane here";
    return "this is beyond what the prover can state yet";
}
// VRA's check at the place and of the class a record is about, for its WORDS only: the witness of a
// loop that does not end, a running total's numbers, the range a value lands in, which division case.
// The judge has decided; this says it as the default mode does. NULL when VRA checks nothing there.
static VraCheck *jau_vra_twin(Vra *V, IrFunc *f, const JauRec *q, const VraCheck *c) {
    if (!V) return NULL;
    IrInstr *at = q->at;
    if (!at && q->blk && q->blk->term.kind == IR_TERM_RET && q->blk->term.cond) at = jau_def(f, q->blk->term.cond);
    for (int i = 0; i < V->nchecks; i++) {
        VraCheck *v = &V->checks[i];
        if (v->kind != c->kind) continue;
        if (c->kind == VRA_TERMINATION) {
            if (c->recursion ? v->recursion : (!v->recursion && v->loop1 == c->loop1)) return v;
            continue;
        }
        if (at && v->at == at) return v;
    }
    return NULL;
}
// f's unproved obligations as diagnostics, in source order; the count printed. Installed as
// report.h's ir_report_numeric_hook; `V` is VRA's analysis of f, read for words only.
static int judge_authority_report(IrFunc *f, const char *file, Vra *V) {
    typedef struct { VraCheck c; const JauRec *q; } Item;
    int64_t cap = 16, n = 0;
    Item *it = malloc(sizeof *it * (size_t)cap);
    int nb = f->next_block_id > 0 ? f->next_block_id : 1;
    char *noterm = calloc((size_t)nb + 1, 1);           // loops (header id + 1) the judge did not show to end
    if (!it || !noterm) { free(it); free(noterm); fprintf(stderr, "internal error: out of memory reporting the judge's records; refusing to emit\n"); return 1; }
    for (int64_t j = 0; j < jau_n; j++) {
        const JauRec *q = &jau_r[j];
        if (q->fn != f || q->k == JREC_PROVED || (strncmp(q->kind, "rank.", 5) && strncmp(q->kind, "measure.", 8))) continue;
        IrBlock *H = jau_header(q);
        if (H && H->id + 1 <= nb) noterm[H->id + 1] = 1;
    }
    // a recursion: ONE diagnostic for the function, at the first call whose obligation FAILS (the
    // call that may close the cycle, not a self-call that falls)
    const JauRec *rsite = NULL; bool rptr = false;
    for (int64_t j = 0; j < jau_n; j++) {
        const JauRec *q = &jau_r[j];
        if (q->fn != f || strncmp(q->kind, "rec.", 4) || q->k == JREC_PROVED) continue;
        if (q->k == JREC_OUTSIDE && strstr(q->reason, "pointer")) rptr = true;
        isize l, c, rl, rc;
        jau_site(f, q, false, &l, &c);
        if (rsite) jau_site(f, rsite, false, &rl, &rc);
        if (!rsite || l < rl || (l == rl && c < rc)) rsite = q;
    }
    for (int64_t j = 0; j < jau_n; j++) {
        const JauRec *q = &jau_r[j];
        if (q->fn != f || q->k == JREC_PROVED) continue;
        bool rec = !strncmp(q->kind, "rec.", 4);
        if (rec && q != rsite) continue;
        VraCheck c; memset(&c, 0, sizeof c);
        bool loop = !strncmp(q->kind, "rank.", 5) || !strncmp(q->kind, "measure.", 8);
        if (rec) {
            c.kind = VRA_TERMINATION; c.recursion = true; c.had_measure = f->has_decreasing;
            // a written measure's failing part (I.206): rec.fall its descent, rec.le that it does
            // not grow (a call off the cut), rec.bound its bound, rec.def its definedness. By exact
            // name (`.le` was a substring of rec.lex, c42's), and FAIL CLOSED on any other: a written
            // measure is one row, so it owes none (rec.lex is a measure of several rows')
            if (f->has_decreasing) {
                const char *k = q->kind;
                c.judge_measure = !strcmp(k, "rec.fall") ? 1 : !strcmp(k, "rec.bound") ? 2 : !strcmp(k, "rec.def") ? 3 : !strcmp(k, "rec.le") ? 4 : 0;
                if (!c.judge_measure) {
                    snprintf(jau_internal, sizeof jau_internal, "a written measure's obligation of a kind --judge=authority does not map (%s, in %.*s)",
                             k, (int)f->name->length, f->name->name);
                    fprintf(stderr, "internal error: the judge: %s; refusing to emit\n", jau_internal);
                    free(it); free(noterm); return 1;     // main.c exits 70 on jau_internal
                }
            }
            c.via_pointer = rptr;
            IrCallGraph G; memset(&G, 0, sizeof G);
            int kf = ir_cg_build(&G, vra_mod) ? ir_cg_index(&G, f) : -1;
            c.mutual = rptr || (kf >= 0 && ir_cg_members(&G, kf, NULL, 0) > 1);
            ir_cg_free(&G);
        } else if (loop) {
            IrBlock *H = jau_header(q);
            c.kind = VRA_TERMINATION; c.loop1 = H ? H->id + 1 : 0; c.had_measure = H && H->has_measure;
            if (!strncmp(q->kind, "measure.", 8)) c.judge_measure = strstr(q->kind, "bound") ? 2 : 1;
        } else if (!strncmp(q->kind, "bounds", 6)) {
            c.kind = VRA_BOUNDS; c.has_len = !(q->k == JREC_OUTSIDE && strstr(q->reason, "no length"));
        } else if (!strncmp(q->kind, "narrow", 6) || !strcmp(q->kind, "shift")) {
            c.kind = VRA_OVERFLOW; if (!strcmp(q->kind, "shift")) c.shift = 1;
        } else if (!strcmp(q->kind, "divovf")) {
            c.kind = VRA_OVERFLOW; c.shift = 3;
        } else if (!strcmp(q->kind, "divzero")) {
            c.kind = VRA_DIVZERO; c.bitcount = q->at && (q->at->op == IR_CTZ || q->at->op == IR_CLZ);
        } else if (!strcmp(q->kind, "nonzero")) {     // @ctz/@clz's argument
            c.kind = VRA_DIVZERO; c.bitcount = true;
        } else if (!strncmp(q->kind, "assert.", 7)) {
            c.kind = VRA_PRECOND; c.diag = atoi(q->kind + 7);
        } else if (!strcmp(q->kind, "objsize")) {
            c.kind = VRA_PRECOND; c.diag = 2085;
        } else if (!strcmp(q->kind, "post") || !strcmp(q->kind, "hull") || !strncmp(q->kind, "inv.", 4)) {
            continue;                                 // a claim's own VC: if it fails, the judge says
                                                      // `uncertified` for every obligation (an internal error)
        } else {
            // FAIL CLOSED: a kind this adapter does not map is refused, never skipped. `nonzero` was
            // skipped in the first draft, and `@ctz(0)` compiled.
            snprintf(jau_internal, sizeof jau_internal, "an obligation of a kind --judge=authority does not map (%s, in %.*s)",
                     q->kind, (int)f->name->length, f->name->name);
            fprintf(stderr, "internal error: the judge: %s; refusing to emit\n", jau_internal);
            free(it); free(noterm); return 1;         // main.c exits 70 on jau_internal
        }
        jau_site(f, q, loop, &c.line, &c.col);
        // VRA's words for the same check, where it has one; the decision stays the judge's
        VraCheck *tw = jau_vra_twin(V, f, q, &c);
        if (tw) {
            VraCheck d = *tw;
            d.ok = false; d.judge_measure = c.judge_measure;
            // VRA's PROGRAM facts only (a witness path, a range, a running total's numbers, a site);
            // what VRA says of its own search (its cycle cap, "the loop ends by another measure") is
            // not the reason the judge refused, and is dropped (Documentation, 2026-10-13)
            d.cycle_cap = 0; d.cycle_n = 0; d.measure_mismatch = false;
            if (c.kind == VRA_BOUNDS) d.has_len = c.has_len && tw->has_len;
            if (c.kind == VRA_PRECOND) d.diag = c.diag;
            if (c.kind == VRA_TERMINATION && c.recursion) { d.via_pointer = c.via_pointer || tw->via_pointer; d.mutual = c.mutual || tw->mutual; }
            if (c.kind == VRA_TERMINATION && !c.recursion && !tw->ok) { /* VRA's witness and its site */ }
            else if (c.kind == VRA_TERMINATION && !c.recursion) { d.wit_counter = NULL; d.wit_n = 0; }
            c = d;
            // ...but the CLASS is the judge's record's. A `narrow` record at a left shift is bits lost
            // (4, or 2 signed), never the shift amount VRA's check there may be about: `(1 as u64)
            // << 63` read "shift amount is not provably within the operand's width" (TCW, 2026-10-26).
            if (!strncmp(q->kind, "narrow", 6)) {
                const IrType *rt = q->at && q->at->result ? q->at->result->type : NULL;
                c.shift = q->at && q->at->op == IR_SHL ? (rt && rt->kind == IRT_INT && rt->is_signed ? 2 : 4) : (d.shift == 1 ? 0 : d.shift);
            }
        }
        if (c.kind == VRA_TERMINATION && c.recursion)    // PE.12 w5: the function's one recursion E011
            for (int32_t w = 0; w < jau_nw && !c.wit_input; w++)
                if (jau_w[w].header == -1 && jau_w[w].fn == f) c.wit_input = jau_w[w].note;
        if (loop && c.kind == VRA_TERMINATION && !c.recursion) {   // PE.12: its input that never ends
            IrBlock *H = jau_header(q);
            for (int32_t w = 0; H && w < jau_nw && !c.wit_input; w++)
                if (jau_w[w].fn == f && jau_w[w].header == H->id) { c.wit_input = jau_w[w].note; c.wit_pre = jau_w[w].pre[0] ? jau_w[w].pre : NULL; }
        }
        if (!loop && (c.kind == VRA_OVERFLOW || c.kind == VRA_BOUNDS || c.kind == VRA_DIVZERO) && jau_rec_at(q))   // D.1
            for (int32_t w = 0; w < jau_nw && !c.wit_input; w++)
                if (jau_w[w].fn == f && jau_w[w].header == -2 && jau_w[w].at == jau_rec_at(q)) c.wit_input = jau_w[w].note;
        c.by_judge = true;
        // I.159: a running total in a loop the judge did not show to end is a consequence of that
        // E011, not a second error (Zune's `year = year + 1`); the loop's E011 is reported
        if (c.kind == VRA_OVERFLOW && c.accum && c.accum_T < 0 && c.loop1 > 0 && c.loop1 <= nb && noterm[c.loop1]) continue;
        // ...and in a loop the judge shows to end, VRA's "no bound on the trip count was found"
        // is its own search's result again (field_bound_accumulator_grows: 1000 trips, a u8 total)
        if (c.kind == VRA_OVERFLOW && c.accum && c.accum_T < 0) c.accum_T = -2;
        // one diagnostic per place and rule: bounds.lo and bounds.hi at one access are one E085
        bool dup = false;
        for (int64_t k = 0; k < n && !dup; k++)
            dup = it[k].c.line == c.line && it[k].c.col == c.col && it[k].c.kind == c.kind && it[k].c.diag == c.diag;
        if (dup) continue;
        if (n == cap) { Item *x = realloc(it, sizeof *x * (size_t)(cap *= 2)); if (!x) break; it = x; }
        it[n].c = c; it[n].q = q; n++;
    }
    free(noterm);
    for (int64_t a = 1; a < n; a++)                   // source order (insertion: the lists are short)
        for (int64_t b = a; b > 0 && (it[b].c.line < it[b-1].c.line ||
                                      (it[b].c.line == it[b-1].c.line && it[b].c.col < it[b-1].c.col)); b--) {
            Item t = it[b]; it[b] = it[b-1]; it[b-1] = t;
        }
    int printed = 0;
    for (int64_t k = 0; k < n; k++) {
        if (!ir_report_check(file, V, &it[k].c)) continue;
        printed++;
        const JauRec *q = it[k].q;
        const char *why = q->k == JREC_OUTSIDE ? jau_reason_text(q->reason) : NULL;
        if (why) fprintf(stderr, "       %s\n", why);
        else if (q->k == JREC_BUDGET) fprintf(stderr, "       the proof ran out of its budget here\n");
        else if (q->k == JREC_CAPACITY) fprintf(stderr, "       the proof is too large for the prover here: its limit, not a fault it found\n");
        else if (jau_out_where(f))
            fprintf(stderr, "       the prover's search for facts %s ran out of its budget, so this may be a limit "
                            "of the search, not of the program\n", jau_out_where(f));
    }
    free(it);
    return printed;
}

#endif // LAIN_ANALYSIS_JUDGE_AUTHORITY_H
