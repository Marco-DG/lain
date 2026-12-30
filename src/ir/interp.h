// interp.h — THE CONCRETE SEMANTICS OF LAIN-IR, EXECUTABLE (DECIDE-W, endgame step 1).
//
// One definition of what a program means, written once: this file. It is used as a TEST ORACLE
// first (`lain --interpret`, compared with the C the backend emits), and it is the specification
// the analyses are abstractions of. Two properties make it more than a second backend:
//
//  · VALUES ARE ABSTRACT. A sum is a tag and its payload, a struct its fields, an array its
//    elements; nothing here knows a niche, a [packed] container or a field order. So a disagreement
//    with the emitted C on the same program is a fact about the BACKEND's representation choices —
//    the class (D-62, the half-size f64 vector) that behaviour-based gates kept missing.
//
//  · EVERY PROOF IS CHECKED AS IT IS USED. The analyses accepted the program, so each obligation
//    they discharged must hold on every execution: an operation proven free of overflow does not
//    overflow, a proven index is in bounds, a divisor is not zero, an `assert` holds, an assume the
//    compiler established holds, a value is initialised when read, a pointer's storage is alive.
//    When one fails here, a proof was false: the interpreter stops and names the site. That is a
//    sanitizer that sees what ASan and UBSan cannot (an overflow inside a struct's array field, a
//    read past a slice's length that stays inside the underlying array), at the IR's own level.
//
// Exit status: the program's own (main's value & 255, `exit`'s code, 134 for a panic), or
//   99  a proof failed (soundness bug) — or a TRUSTED assumption was violated (a lying contract)
//   96  undefined behaviour inside `unsafe` (the programmer's assertion, not a proof, was false)
//   98  the interpreter does not model something here yet (coverage, not a verdict)
//   97  the step budget ran out (LAIN_INTERP_STEPS, default 200M)
#ifndef LAIN_IR_INTERP_H
#define LAIN_IR_INTERP_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <setjmp.h>
#include <sys/resource.h>   // getrlimit: the stack the interpreter may use
#include "ir.h"
#include "layout.h"
#include "lap_only.h"   // PE.12: the part of a loop's state a repeat may leave out

typedef enum { IV_UNINIT, IV_INT, IV_FLT, IV_PTR, IV_SLICE, IV_AGG, IV_SUM, IV_FUNC, IV_UNIT } IvKind;

typedef struct IObj IObj;
#define IP_MAX 12
// A pointer: an object and a PATH into its value tree (each step an element or field index). The
// LAST step may move (ELEM_PTR); `lo`/`hi` bound it — a slice's data pointer carries the slice's
// own bounds, so a read past the slice is caught even inside the array it views. hi < 0: the
// enclosing aggregate's length.
// sent: the data pointer of a SENTINEL slice (`T[:0]`), which may also READ at hi, the 0 storage
// holds after the last element (PE.16); a store there is refused as before.
typedef struct { IObj *o; int8_t d; int32_t p[IP_MAX]; int32_t lo, hi; bool sent; } IPtr;

typedef struct IVal {
    uint8_t  k;
    int32_t  n;            // IV_AGG: element count; IV_SUM: the tag
    uint64_t i;            // IV_INT: the value's two's-complement bits (the type says how to read)
    double   f;            // IV_FLT
    IPtr     p;            // IV_PTR, IV_SLICE's data
    int64_t  len;          // IV_SLICE
    struct IVal *e;        // IV_AGG: fields / elements / vector lanes; IV_SUM: payload fields
    IrName  *fn;           // IV_FUNC
    __int128 z;            // IV_INT of IRT_ZINT (ghost, --check-contracts): the exact value
    // A CELL's type: the one it was shaped with (iv_shape), or the last raw store's. NULL when
    // unknown (heap storage before its first write). A raw access of another representation stops
    // as not modelled (ii_cell_same): the model holds one value per cell, not bytes.
    const struct IrType *t;
} IVal;
// --check-contracts (spec 12): run ghost code (contracts) as the program runs, over exact integers.
static bool ii_check_contracts = false;
static bool ii_forall_has_wit = false;   // a FORALL was false on this run: ii_forall_wit is its first k
static long long ii_forall_wit = 0;

struct IObj { IVal root; bool live, ro, heap, raw; const char *what; struct IObj *frame_next;
              int32_t seal; };   // an immutable binding's storage: written only by its seal (ir.h)

typedef struct IFrame { IrFunc *f; IVal *v; int nv; IObj *objs; struct IFrame *up; } IFrame;

typedef struct IState {
    IrFunc *mod;
    long long steps, budget;
    jmp_buf stop;
    int status;
    const char *file;
    const char *who;          // the failure prefix: `lain --interpret`, or compile-time evaluation
    bool budget_is_callers;   // the caller reports an exhausted budget itself, with its total
} IState;
static IState *ist = NULL;
// PE.12: a non-termination witness's run (ir_interpret_witness), NULL otherwise. Read at every
// block entry and at every call: one test each.
typedef struct { IrFunc *f; int32_t header; int laps, maxlaps; char **snap; size_t *slen; uint64_t *shash; size_t bytes; int status;
                 const int32_t *keys; int nkeys; uint64_t *kval; uint8_t *kgot;
                 const uint8_t *lap; int32_t nlap;            // lap[id]: lap_only.h's, left out of the state
                 // w5 (header < 0): the calls in progress, each one's state (iw_call_push)
                 bool rec; char **cs; size_t *cslen; uint64_t *cshash; IrFunc **csf; int ncs, ccs; size_t csbytes; } IWit;
// b's successor q (0, 1, ...), NULL past the last: the target, the else target, each case's
static IrBlock *iw_succ(const IrBlock *b, int q) {
    if (q == 0) return b->term.kind == IR_TERM_BR || b->term.kind == IR_TERM_BR_COND || b->term.kind == IR_TERM_SWITCH ? b->term.a : NULL;
    if (b->term.kind == IR_TERM_BR_COND) return q == 1 ? b->term.b : NULL;
    IrSwitchCase *c = b->term.kind == IR_TERM_SWITCH ? b->term.cases : NULL;
    for (int k = 1; c && k < q; k++) c = c->next;
    return c ? c->target : NULL;
}
// whether value id is one of block b's phi results
static bool iw_is_phi(const IrBlock *b, int32_t id) {
    for (IrInstr *p = b->phis; p; p = p->next) if (p->result && p->result->id == id) return true;
    return false;
}
// Values dead at the loop's header hb: not live on entry to it, so what one held there never
// reaches the future (its slot is written again before any read), and a snapshot leaves it out
// (marked 3 in w.lap). Kept in, an earlier lap's temporaries made the state on arrival differ from
// the same state one lap later, and every repeat read a lap late: Zune's note said "from the second
// lap on" for days = 366, which comes back after every lap; and a checked `x -? y`, whose result is
// stored in the block after its overflow test, did the same (Documentation, ch4 finding 6). Backward
// liveness over the blocks: an operand or a terminator's value is a use in its block, a phi's
// argument a use at the end of its predecessor, and a result (an instruction's, a phi's) is defined
// in its block; a value used where it is not defined is live on that block's entry. hb's own phis
// are its state on arrival and stay. Nothing is marked when the scratch cannot be had.
static void iw_mark_dead(IrFunc *f, const IrBlock *hb, uint8_t *mark, int32_t n) {
    int32_t nb = 0, maxid = 0;
    for (IrBlock *b = f->blocks; b; b = b->next) { nb++; if (b->id > maxid) maxid = b->id; }
    size_t W = ((size_t)n + 63) / 64;
    uint64_t *live = calloc((size_t)nb * W, sizeof *live), *out = calloc(W, sizeof *out);
    int32_t *def = malloc(sizeof *def * (size_t)n), *at = malloc(sizeof *at * (size_t)(maxid + 1));
    IrBlock **bl = malloc(sizeof *bl * (size_t)nb);
    if (!live || !out || !def || !at || !bl) { free(live); free(out); free(def); free(at); free(bl); return; }
    #define IW_SET(s, v) ((s)[(size_t)(v) / 64] |= (uint64_t)1 << ((size_t)(v) % 64))
    #define IW_HAS(s, v) (((s)[(size_t)(v) / 64] >> ((size_t)(v) % 64)) & 1)
    for (int32_t v = 0; v < n; v++) def[v] = -1;
    int32_t k = 0;
    for (IrBlock *b = f->blocks; b; b = b->next, k++) {
        bl[k] = b; at[b->id] = k;
        for (IrInstr *p = b->phis; p; p = p->next) if (p->result && p->result->id >= 0 && p->result->id < n) def[p->result->id] = k;
        for (IrInstr *i = b->instrs; i; i = i->next) if (i->result && i->result->id >= 0 && i->result->id < n) def[i->result->id] = k;
    }
    for (bool grew = true; grew; ) {
        grew = false;
        for (k = nb - 1; k >= 0; k--) {
            IrBlock *b = bl[k];
            memset(out, 0, W * sizeof *out);
            for (int q = 0; ; q++) {                         // live out: each successor's live-in, and its
                IrBlock *s = iw_succ(b, q);                  // phis' arguments from b
                if (!s) break;
                if (!s || s->id < 0 || s->id > maxid) continue;
                for (size_t w = 0; w < W; w++) out[w] |= live[(size_t)at[s->id] * W + w];
                for (IrInstr *p = s->phis; p; p = p->next)
                    for (IrPhiArg *a = p->phi_args; a; a = a->next)
                        if (a->pred == b && a->value && a->value->id >= 0 && a->value->id < n) IW_SET(out, a->value->id);
            }
            for (int32_t v = 0; v < n; v++) if (IW_HAS(out, v) && def[v] == k) out[(size_t)v / 64] &= ~((uint64_t)1 << ((size_t)v % 64));
            for (IrInstr *i = b->instrs; i; i = i->next)    // uses here of values defined elsewhere
                for (int q = 0; q < i->n_operands; q++)
                    if (i->operands[q] && i->operands[q]->id >= 0 && i->operands[q]->id < n && def[i->operands[q]->id] != k) IW_SET(out, i->operands[q]->id);
            if (b->term.cond && b->term.cond->id >= 0 && b->term.cond->id < n && def[b->term.cond->id] != k) IW_SET(out, b->term.cond->id);
            uint64_t *li = &live[(size_t)k * W];
            for (size_t w = 0; w < W; w++) if ((li[w] | out[w]) != li[w]) { li[w] |= out[w]; grew = true; }
        }
    }
    if (hb && hb->id >= 0 && hb->id <= maxid) {
        const uint64_t *lh = &live[(size_t)at[hb->id] * W];
        int32_t h = at[hb->id];
        for (int32_t v = 0; v < n; v++) if (!mark[v] && !IW_HAS(lh, v) && !(def[v] == h && iw_is_phi(hb, v))) mark[v] = 3;
        // ...and the CELLS dead there: a scalar local whose address only loads and stores take, and
        // which every path of the loop's region (lap_only.h's: the blocks the header reaches that
        // reach it again) stores before it loads (Rotation180's `oldx = x`, first thing each lap). A
        // run that repeats never leaves the region, so what such a cell held at the header is never
        // read, and on arrival it held nothing yet.
        uint8_t *fw = calloc((size_t)nb, 1), *bw = calloc((size_t)nb, 1), *rd = calloc((size_t)nb, 1);
        int32_t *stk = malloc(sizeof *stk * (size_t)nb);
        if (fw && bw && rd && stk) {
            int32_t sp = 0;
            fw[h] = 1; stk[sp++] = h;
            while (sp) {
                IrBlock *b = bl[stk[--sp]], *s;
                for (int q = 0; (s = iw_succ(b, q)); q++)
                    if (s->id >= 0 && s->id <= maxid && !fw[at[s->id]]) { fw[at[s->id]] = 1; stk[sp++] = at[s->id]; }
            }
            bw[h] = 1; stk[sp++] = h;
            while (sp) {
                IrBlock *b = bl[stk[--sp]];
                for (IrEdge *e = b->preds; e; e = e->next)
                    if (e->block && e->block->id >= 0 && e->block->id <= maxid && !bw[at[e->block->id]]) { bw[at[e->block->id]] = 1; stk[sp++] = at[e->block->id]; }
            }
            for (IrBlock *ab = f->blocks; ab; ab = ab->next)
                for (IrInstr *a = ab->instrs; a; a = a->next) {
                    if (a->op != IR_ALLOCA || !a->result || a->result->id < 0 || a->result->id >= n || mark[a->result->id] ||
                        !a->aux.alloca_ty || (a->aux.alloca_ty->kind != IRT_INT && a->aux.alloca_ty->kind != IRT_BOOL)) continue;
                    const IrValue *av = a->result;
                    bool esc = false;                        // its address only a load's or a store's
                    for (IrBlock *c = f->blocks; c && !esc; c = c->next) {
                        for (IrInstr *p = c->phis; p && !esc; p = p->next)
                            for (IrPhiArg *pa = p->phi_args; pa && !esc; pa = pa->next) esc = pa->value == av;
                        for (IrInstr *u = c->instrs; u && !esc; u = u->next)
                            for (int q = 0; q < u->n_operands && !esc; q++)
                                esc = u->operands[q] == av && !(q == 0 && (u->op == IR_LOAD || u->op == IR_STORE));
                        esc = esc || c->term.cond == av;
                    }
                    if (esc) continue;
                    memset(rd, 0, (size_t)nb);               // rd: a load may come before a store from the block's entry
                    for (bool grew = true; grew; ) {
                        grew = false;
                        for (int32_t q = 0; q < nb; q++) {
                            if (!fw[q] || !bw[q] || rd[q]) continue;
                            int first = 0;                   // 1: a load first, 2: a store first
                            for (IrInstr *u = bl[q]->instrs; u && !first; u = u->next)
                                if (u->n_operands >= 1 && u->operands[0] == av) first = u->op == IR_LOAD ? 1 : u->op == IR_STORE ? 2 : 0;
                            bool r = first == 1;
                            IrBlock *s;
                            for (int k2 = 0; !first && !r && (s = iw_succ(bl[q], k2)); k2++)
                                r = s->id >= 0 && s->id <= maxid && fw[at[s->id]] && bw[at[s->id]] && rd[at[s->id]];
                            if (r) { rd[q] = 1; grew = true; }
                        }
                    }
                    if (!rd[h]) mark[av->id] = 3;
                }
        }
        free(fw); free(bw); free(rd); free(stk);
    }
    #undef IW_SET
    #undef IW_HAS
    free(live); free(out); free(def); free(at); free(bl);
}
// the repeat a loop witness's run found, read by the caller after IW_HANG: the state at header visit
// `stem` (0: on arrival) came back at visit stem + period. The note says these, not the proposal's
// shape: the finder's model may assume what an unclaimed call returns (step(5) = 5 where it is 6, so
// y alternates 5, 6 and the proposal's period 1 was false; Documentation, 2026-10-26).
static struct { int stem, period; } iw_cyc;
// the call a recursion witness's run found made again, read by the caller after IW_HANG
static struct { IrFunc *f, *caller; IrInstr *at; int n; uint64_t arg[16]; uint8_t isint[16]; } iw_rep;
// PE.12 w6: an INPUT TAPE. An extern whose parameters and result are all integers or bools is
// reached by no pointer of the program's, so it changes nothing the program holds; a run in which
// it returns the same value every time is deterministic again, and a repeat there is a hang ON
// THAT CONDITION, which the note states. Only an extern declared `effects io`, whose result the
// environment chooses (input, a sensor), and only values its result type admits: a pure extern is
// a function of its arguments, and "returns 0 whatever its argument" no real one may meet
// (Documentation). fn/v: the tape (n entries, set by
// ir_interpret_witness_taped); the run marks each entry it used and names the extern that stopped
// it (one with no entry, or one no tape can stand for); steps: what the run spent.
static struct { int n; IrFunc *fn[2]; uint64_t v[2]; bool used[2]; IrFunc *stopped; long long steps; } iw_tape;
static bool iw_tape_ok(const IrFunc *g) {
    if (!g || !g->is_extern || g->is_variadic || !g->ret_type || (g->ret_type->kind != IRT_INT && g->ret_type->kind != IRT_BOOL))
        return false;
    if (!g->has_declared_row || !(g->declared_row & IR_EFFECT_IO)) return false;
    for (IrParam *p = g->params; p; p = p->next) {
        const IrType *t = p->value ? p->value->type : NULL;
        if (!t || (t->kind != IRT_INT && t->kind != IRT_BOOL)) return false;
    }
    return true;
}
// a value the extern's result type admits: its range, a bool's 0 and 1, a refinement's bounds
static bool it_admits(const IrType *t, __int128 x, char *why);
static bool iw_tape_fits(const IrType *t, int64_t v) {
    if (!t) return false;
    if (t->kind == IRT_BOOL) return v == 0 || v == 1;
    return it_admits(t, v, NULL);
}
static IWit *ii_wit = NULL;
// D.1: where a witness's run failed, and whether a CHECK failed there (a PROOF FAILED, not a
// budget, a model's limit or memory): a refused obligation's evidence is a run that fails AT it.
// iw_fail_at is compared, never read: a landing's check passes a stand-in on the stack (a return's)
static const IrInstr *iw_fail_at; static bool iw_fail_check; static long long iw_fail_line, iw_fail_col;
// D.1: the integer and bool fields a witness gives the struct a parameter points to (param k,
// field j); every other field stays 0. Set by the caller around one run, then cleared.
typedef struct { int k, j; __int128 v; } IwField;
static IwField iw_fields[16]; static int iw_nfields;

// ── stopping ─────────────────────────────────────────────────────────────────────────────
static IrFunc *ii_cur_f = NULL;

// ★ THE INTERPRETER RECURSES ON lain's OWN STACK: each interpreted call is an ii_call and an
// ii_exec. With nothing to bound it, a program recursing a few hundred calls deep crashed lain
// itself (SIGSEGV, exit 139): `K = f(300)` while COMPILING (a module constant is computed here),
// and `lain --interpret` at run time, where the native binary went 10000 deep (Documentation).
// The calls are now measured against the stack itself, from where this run of the interpreter
// was ENTERED (each module run and each compile-time thunk enters afresh, at its own native
// depth), and a run that would overflow stops with status 97, a resource like the step budget.
// The budget is 3/4 of RLIMIT_STACK, leaving lain's own frames below the entry their quarter;
// an unlimited stack gets a fixed 64 MB, since 3/4 of RLIM_INFINITY is no bound at all. It is a
// measure of bytes, not a count of calls: an ASan or -O0 build of lain has larger frames.
static uintptr_t ii_stack_base = 0;      // the address of a local of the entry
static size_t    ii_stack_budget = 0;    // bytes the interpreted calls may use beyond it
static int       ii_depth = 0;           // interpreted calls in progress (for the message)
static bool      ii_depth_exhausted = false;   // why a 97 happened, for compile-time evaluation
static void ii_stack_enter(uintptr_t here) {
    ii_stack_base = here; ii_depth = 0; ii_depth_exhausted = false;
    if (!ii_stack_budget) {
        struct rlimit rl; size_t lim = (size_t)8 << 20;
        if (getrlimit(RLIMIT_STACK, &rl) == 0)
            lim = rl.rlim_cur == RLIM_INFINITY ? ((size_t)64 << 20) / 3 * 4 : (size_t)rl.rlim_cur;
        ii_stack_budget = lim / 4 * 3;
    }
}
static void ii_stop(int status) __attribute__((noreturn));
static void ii_stop(int status) { ist->status = status; longjmp(ist->stop, 1); }
static void ii_fail(int status, const char *kind, IrInstr *at, const char *fmt, ...) __attribute__((noreturn));
// A caller that classifies failures itself (the soundness harness) sets ii_quiet and reads ii_why,
// the last failure's message: its kind, then what happened ("PROOF FAILED: division by zero ...").
static bool ii_quiet = false;
static char ii_why[256];
// Called when the run fails (`status` 96..99, ii_why already written), BEFORE anything leaves the
// frames: ii_frame and its `up` chain, and every frame's values, are still live, which a debugger
// needs to stop there with the stack and the locals. `at` may be NULL (control reaching a point the
// compiler marked unreachable has no instruction). Not called for a compile-time evaluation's own
// step budget, which its caller reports. NULL by default.
static void (*ii_on_fail)(int status, IrInstr *at) = NULL;
static void ii_fail(int status, const char *kind, IrInstr *at, const char *fmt, ...) {
    if (status == 97 && ist->budget_is_callers) ii_stop(status);
    int n = snprintf(ii_why, sizeof ii_why, "%s", kind);
    if (fmt && n >= 0 && n < (int)sizeof ii_why) {
        va_list ap; va_start(ap, fmt);
        snprintf(ii_why + n, sizeof ii_why - (size_t)n, ": ");
        vsnprintf(ii_why + n + 2, sizeof ii_why - (size_t)n - 2, fmt, ap); va_end(ap);
    }
    if (ii_wit) { iw_fail_at = at; iw_fail_line = at ? (long long)at->line : 0; iw_fail_col = at ? (long long)at->col : 0;
                  iw_fail_check = status == 99 && !strcmp(kind, "PROOF FAILED"); }
    if (ii_on_fail) ii_on_fail(status, at);
    if (ii_quiet) ii_stop(status);
    fprintf(stderr, "%s: %s", ist->who ? ist->who : "lain --interpret", kind);
    if (at && at->line) fprintf(stderr, " at %s:%lld:%lld", ist->file ? ist->file : "?",
                                (long long)at->line, (long long)at->col);
    if (ii_cur_f && ii_cur_f->name) fprintf(stderr, " (in %.*s)", (int)ii_cur_f->name->length, ii_cur_f->name->name);
    if (fmt) { va_list ap; va_start(ap, fmt); fputs(": ", stderr); vfprintf(stderr, fmt, ap); va_end(ap); }
    fputc('\n', stderr);
    ii_stop(status);
}
#define II_PROOF(at, ...)   ii_fail(99, "PROOF FAILED", at, __VA_ARGS__)
#define II_UNSUP(at, ...)   ii_fail(98, "NOT MODELLED", at, __VA_ARGS__)
#define II_UB(at, ...)      ii_fail(96, "UNDEFINED BEHAVIOUR IN UNSAFE CODE", at, __VA_ARGS__)

// ── integers: the mathematical value, and what a type does to it ──────────────────────────
static int  it_bits(const IrType *t) { if (!t) return 64; if (t->kind == IRT_BOOL) return 1; return t->bits > 0 ? t->bits : 32; }
static bool it_signed(const IrType *t) { return t && t->kind == IRT_INT && t->is_signed; }
// A WIDE type's ends (Phase 7, ir/wide.h): `(__int128)1 << 127` is undefined, so the 128-bit and
// u127 ends are spelled from the unsigned top. A u128 value from 2^127 up has no __int128: the run
// stops as NOT MODELLED where one would be made (ii_settle), so u128's end here is 2^127 - 1.
#define IT_I128_MAX ((__int128)(((unsigned __int128)1 << 127) - 1))
static __int128 it_min(const IrType *t) {
    int b = it_bits(t);
    if (!it_signed(t)) return 0;
    return b >= 128 ? -IT_I128_MAX - 1 : -((__int128)1 << (b - 1));
}
static __int128 it_max(const IrType *t) {
    int b = it_bits(t);
    if (it_signed(t)) return b >= 128 ? IT_I128_MAX : ((__int128)1 << (b - 1)) - 1;
    return b >= 127 ? IT_I128_MAX : (((__int128)1 << b) - 1);
}
static bool it_fits(__int128 x, const IrType *t) { return x >= it_min(t) && x <= it_max(t); }
// ★ IS x A VALUE OF THE INTEGER TYPE t? The interpreter's own answer, from what a type means: x is in the width, not
// below a lower end, not above an upper end where one was written, and not the value excluded. The judge's facts come
// from ir_int_ends (ir.h), and this must not call it or be copied from it: a run checks those facts only as long as the
// two are read apart. test_judge_gen.c's case 113 compares them. `why`, of IT_WHY bytes or NULL, gets the clause x fails.
#define IT_WHY 80
static bool it_admits(const IrType *t, __int128 x, char *why) {
    if (!t || t->kind != IRT_INT) return false;
    bool in_width = it_fits(x, t), above_lower = true, below_upper = true, excluded = false;
    if (t->has_refine) {
        above_lower = !(x < (__int128)t->refine_lo);
        if (!t->refine_open) below_upper = !(x > (__int128)t->refine_hi);
    }
    if (t->has_ne) excluded = x == (__int128)t->refine_ne;
    if (why) {
        why[0] = 0;
        if (!in_width) snprintf(why, IT_WHY, "of %d bits", t->bits);
        else if (!(above_lower && below_upper) && t->refine_open) snprintf(why, IT_WHY, "refined to >= %lld", (long long)t->refine_lo);
        else if (!(above_lower && below_upper)) snprintf(why, IT_WHY, "refined to [%lld, %lld]", (long long)t->refine_lo, (long long)t->refine_hi);
        else if (excluded) snprintf(why, IT_WHY, "refined to != %lld", (long long)t->refine_ne);
    }
    return in_width && above_lower && below_upper && !excluded;
}
static __int128 it_wrap_bits(__int128 x, int b, bool sgn) {
    unsigned __int128 u = (unsigned __int128)x;
    if (b < 128) u &= (((unsigned __int128)1) << b) - 1;
    if (sgn && b > 0 && b < 128 && ((u >> (b - 1)) & 1)) return (__int128)u - ((__int128)1 << b);
    return (__int128)u;
}
static __int128 it_wrap(__int128 x, const IrType *t) { return it_wrap_bits(x, it_bits(t), it_signed(t)); }
static __int128 it_clamp(__int128 x, const IrType *t) { __int128 lo = it_min(t), hi = it_max(t); return x < lo ? lo : x > hi ? hi : x; }

// Every integer keeps its exact value in z too: a WIDE one (Phase 7) is read from there.
static void iv_int(IVal *v, __int128 x) { memset(v, 0, sizeof *v); v->k = IV_INT; v->i = (uint64_t)x; v->z = x; }
static __int128 iv_get(const IVal *v, const IrType *t, IrInstr *at) {
    if (v->k == IV_UNINIT) II_PROOF(at, "read of an uninitialised value");
    if (v->k == IV_PTR || v->k == IV_FUNC) II_UNSUP(at, "a pointer used as an integer");
    if (v->k != IV_INT) II_UNSUP(at, "an integer operand of kind %d", v->k);
    if (t && t->kind == IRT_ZINT) return v->z;          // an exact value (ghost)
    if (t && t->kind == IRT_INT && t->bits > 64) return v->z;   // a wide value (Phase 7)
    bool uns = t && ((t->kind == IRT_INT && !t->is_signed) || t->kind == IRT_BOOL);
    return uns ? (__int128)v->i : (__int128)(int64_t)v->i;
}
static void iv_zint(IVal *v, __int128 x) { memset(v, 0, sizeof *v); v->k = IV_INT; v->z = x; v->i = (uint64_t)x; }
static bool iv_is_null(const IVal *v) { return v->k == IV_INT && v->i == 0; }

// ── allocation: frame temporaries are released with their frame; object trees with the object ──
typedef struct IAlloc { void *p; struct IAlloc *next; } IAlloc;
static IAlloc *ii_frame_allocs = NULL;     // the current frame's temporaries
// Out of memory, a run stops as it does for an object it cannot make (ii_new_obj): NOT MODELLED, a
// resource like the step budget. Unchecked, a run that filled memory wrote through NULL and took the
// compiler down with it (SIGSEGV at 4.1 GB under prlimit --as=4G, TCW), and a witness's run is the
// compiler's own.
static void *ii_tmp(size_t n) {
    IAlloc *a = malloc(sizeof *a);
    if (!a) ii_fail(98, "NOT MODELLED", NULL, "out of memory for a frame's temporaries");
    a->p = calloc(1, n ? n : 1);
    if (!a->p) { free(a); ii_fail(98, "NOT MODELLED", NULL, "out of memory for a frame's temporaries (%zu bytes)", n); }
    a->next = ii_frame_allocs; ii_frame_allocs = a;
    return a->p;
}
static void iv_copy(IVal *dst, const IVal *src, bool owned);   // owned: the tree belongs to an object
static IVal *iv_elems(int n, bool owned) {
    if (!owned) return ii_tmp(sizeof(IVal) * (size_t)(n > 0 ? n : 1));
    IVal *e = calloc((size_t)(n > 0 ? n : 1), sizeof(IVal));
    if (!e) ii_fail(98, "NOT MODELLED", NULL, "out of memory for %d elements", n);
    return e;
}
static void iv_copy(IVal *dst, const IVal *src, bool owned) {
    *dst = *src;
    if ((src->k == IV_AGG || src->k == IV_SUM) && src->e && src->n >= 0) {
        int n = src->k == IV_AGG ? src->n : (int)src->len;
        dst->e = iv_elems(n, owned);
        for (int k = 0; k < n; k++) iv_copy(&dst->e[k], &src->e[k], owned);
    }
}
static void iv_free_owned(IVal *v) {
    if ((v->k == IV_AGG || v->k == IV_SUM) && v->e) {
        int n = v->k == IV_AGG ? v->n : (int)v->len;
        for (int k = 0; k < n; k++) iv_free_owned(&v->e[k]);
        free(v->e); v->e = NULL;
    }
}

// The storage a slot of type `t` starts as: aggregates as their parts, everything else uninitialised.
static void iv_shape(IVal *v, IrType *t, bool owned) {
    memset(v, 0, sizeof *v);
    if (!t) { v->k = IV_UNINIT; return; }
    v->t = t;
    if (t->kind == IRT_STRUCT && !ir_struct_layout(t).packed) {
        v->k = IV_AGG; v->n = t->n_fields; v->e = iv_elems(t->n_fields, owned);
        for (int k = 0; k < t->n_fields; k++) iv_shape(&v->e[k], t->fields[k], owned);
    } else if (t->kind == IRT_STRUCT) {          // [packed]: abstract fields as well
        v->k = IV_AGG; v->n = t->n_fields; v->e = iv_elems(t->n_fields, owned);
        for (int k = 0; k < t->n_fields; k++) iv_shape(&v->e[k], t->fields[k], owned);
    } else if (t->kind == IRT_ARRAY && t->array_len >= 0) {
        v->k = IV_AGG; v->n = (int32_t)t->array_len; v->e = iv_elems(v->n, owned);
        for (int k = 0; k < v->n; k++) iv_shape(&v->e[k], t->elem, owned);
    } else if (t->kind == IRT_VECTOR) {
        v->k = IV_AGG; v->n = (int32_t)t->array_len; v->e = iv_elems(v->n, owned);
        for (int k = 0; k < v->n; k++) { v->e[k].k = IV_UNINIT; v->e[k].t = t->elem; }
    } else v->k = IV_UNINIT;
}
// A cell's sub-cells take their types from `t` again after a store: a stored value's fields are
// copies of the operands', and a constant has no type, so `var s = P(1, 2)` left `s.a` untyped and
// a raw `i64` write over it unchecked. A sum's payload keeps the value's own.
static void iv_retag(IVal *v, const IrType *t, int depth) {
    if (!t || depth > 64) return;
    v->t = t;
    if (v->k != IV_AGG || !v->e) return;
    if (t->kind == IRT_STRUCT && v->n == t->n_fields)
        for (int k = 0; k < v->n; k++) iv_retag(&v->e[k], t->fields[k], depth + 1);
    else if ((t->kind == IRT_ARRAY || t->kind == IRT_VECTOR) && v->n == t->array_len)
        for (int k = 0; k < v->n; k++) iv_retag(&v->e[k], t->elem, depth + 1);
}

// ── objects and pointers ────────────────────────────────────────────────────────────────
static IFrame *ii_frame = NULL;
// The seal whose initialisation is running a CALL: its callee may write that binding's storage.
static int32_t ii_open_seal = 0;
// The cells iv_shape builds for one value of type `t`, saturating at 2^31.
static int64_t iv_cells(const IrType *t) {
    const int64_t cap = (int64_t)1 << 31;
    if (!t) return 1;
    if (t->kind == IRT_STRUCT) {
        int64_t s = 1;
        for (int k = 0; k < t->n_fields; k++) { s += iv_cells(t->fields[k]); if (s >= cap) return cap; }
        return s;
    }
    if (t->kind == IRT_ARRAY && t->array_len >= 0) {
        int64_t e = iv_cells(t->elem);
        if (t->array_len > 0 && e > (cap - 1) / t->array_len) return cap;
        return 1 + t->array_len * e;
    }
    if (t->kind == IRT_VECTOR) return t->array_len >= 0 && t->array_len < cap ? 1 + t->array_len : cap;
    return 1;
}
static IObj *ii_new_obj(IrType *elem, int64_t count, const char *what) {
    // A count the interpreter's cells cannot hold is answered, not crashed on (I.121): the count
    // was truncated to int for the cells while the shaping loop ran to the full 64-bit count,
    // and a failed calloc was never checked.
    if (count < 0 || count > ((int64_t)1 << 24))
        ii_fail(98, "NOT MODELLED", NULL, "an object of %lld elements (%s)", (long long)count, what ? what : "?");
    // ...and so is an ELEMENT too big to shape (I.195): the count capped the elements, not the cells
    // under each one, and a struct of `u64[2147483647]` fields was shaped field by field until a
    // calloc failed unchecked and the shaping wrote through NULL. The same budget for the whole tree.
    int64_t per = iv_cells(elem);
    if (count > 0 && per > (((int64_t)1 << 24) / count))
        ii_fail(98, "NOT MODELLED", NULL, "an object of %lld elements of %lld cells each (%s)",
                (long long)count, (long long)per, what ? what : "?");
    IObj *o = calloc(1, sizeof *o);
    if (!o) ii_fail(98, "NOT MODELLED", NULL, "out of memory for an object (%s)", what ? what : "?");
    o->live = true; o->what = what;
    o->root.k = IV_AGG; o->root.n = (int32_t)count; o->root.e = iv_elems((int)count, true);
    if (!o->root.e) ii_fail(98, "NOT MODELLED", NULL, "out of memory for %lld elements (%s)", (long long)count, what ? what : "?");
    for (int64_t k = 0; k < count; k++) iv_shape(&o->root.e[k], elem, true);
    if (ii_frame) { o->frame_next = ii_frame->objs; ii_frame->objs = o; }
    return o;
}
static IPtr ip_of(IObj *o, int32_t idx) { IPtr p; memset(&p, 0, sizeof p); p.o = o; p.d = 1; p.p[0] = idx; p.lo = 0; p.hi = -1; return p; }

// The aggregate the pointer's last step indexes, and the cell itself.
static IVal *ip_parent(const IPtr *p, IrInstr *at) {
    if (!p->o) II_PROOF(at, "dereference of a null pointer");
    if (!p->o->live) II_PROOF(at, "use of storage that is no longer live (%s)", p->o->what ? p->o->what : "?");
    IVal *cur = &p->o->root;
    for (int k = 0; k < p->d - 1; k++) {
        if (cur->k != IV_AGG || p->p[k] < 0 || p->p[k] >= cur->n) II_UNSUP(at, "a pointer path that does not fit the value it points into");
        cur = &cur->e[p->p[k]];
    }
    if (cur->k != IV_AGG) II_UNSUP(at, "a pointer into a non-aggregate");
    return cur;
}
static IVal *ip_cell(const IPtr *p, IrInstr *at) {
    IVal *par = ip_parent(p, at);
    int32_t ix = p->p[p->d - 1];
    int32_t hi = p->hi >= 0 ? p->hi : par->n;
    if (ix < p->lo || ix >= hi || ix >= par->n) {
        if (at && at->unchecked) II_UB(at, "access at index %d outside [%d, %d)", ix, p->lo, hi);   // `unsafe`: no proof was claimed
        II_PROOF(at, "access at index %d outside [%d, %d)", ix, p->lo, hi);
    }
    return &par->e[ix];
}
// A READ's cell: through a sentinel slice's pointer, its one past the end is the sentinel storage
// holds there; anything else as ip_cell
static IVal *ip_cell_read(const IPtr *p, IrInstr *at) {
    if (p->sent) {
        IVal *par = ip_parent(p, at);
        int32_t ix = p->p[p->d - 1], hi = p->hi >= 0 ? p->hi : par->n;
        if (ix == hi && ix < par->n) return &par->e[ix];
    }
    return ip_cell(p, at);
}
static IPtr iv_ptr(const IVal *v, IrInstr *at) {
    if (v->k == IV_PTR) return v->p;
    if (v->k == IV_SLICE) return v->p;
    if (iv_is_null(v)) { IPtr p; memset(&p, 0, sizeof p); return p; }
    if (v->k == IV_UNINIT) II_PROOF(at, "read of an uninitialised pointer");
    II_UNSUP(at, "a value of kind %d used as a pointer", v->k);
    IPtr p; memset(&p, 0, sizeof p); return p;
}

// ── the frame ───────────────────────────────────────────────────────────────────────────
static IVal *ii_val(IrValue *v, IrInstr *at) {
    if (!v || v->id < 0 || v->id >= ii_frame->nv) II_UNSUP(at, "a value outside the frame");
    return &ii_frame->v[v->id];
}
static void ii_set(IrValue *r, const IVal *x) { if (r && r->id >= 0 && r->id < ii_frame->nv) iv_copy(&ii_frame->v[r->id], x, false); }

// A value LANDING in a place of another integer type: a store into a slot, an argument into its
// parameter, a returned value into the result, a field, a payload. The IR states no cast there
// (the conversion is implicit, and so is C's), but the analysis owes it as a narrowing
// (vra_check_narrow), so it is a discharged proof like any other and is checked here. Without
// this the interpreter carried the out-of-range value on unchecked: `(x as% i32) - 2147483646`
// returned from an i32 function printed -2147483651 here and 2147483645 from the C, and as an
// exit status both were 253, so the false proof showed only where a program happened to print it
// (found with the per-operation soundness harness). Now it stops at the line that owed the
// proof. Inside `unsafe` too, which waives no narrowing (uw1), so a value that reaches here unfit
// owed its proof, a refined slot's included (I.60; the wrap that stood here skipped that slot's
// check).
static void ii_land_refined(IVal *v, const IrType *dt, IrInstr *at);   // below
static void ii_land(IVal *v, const IrType *vt, const IrType *dt, IrInstr *at) {
    if (!v || v->k != IV_INT || !vt || !dt || vt->kind != IRT_INT || dt->kind != IRT_INT) return;
    if (vt->bits == dt->bits && vt->is_signed == dt->is_signed) { ii_land_refined(v, dt, at); return; }
    __int128 x = iv_get(v, (IrType *)vt, at);
    if (it_fits(x, dt)) { ii_land_refined(v, dt, at); return; }
    char b[48]; int n = 0, j = 0; unsigned __int128 u = x < 0 ? -(unsigned __int128)x : (unsigned __int128)x;
    char t[48]; do { t[n++] = (char)('0' + (int)(u % 10)); u /= 10; } while (u);
    if (x < 0) b[j++] = '-';
    while (n) b[j++] = t[--n];
    b[j] = 0;
    II_PROOF(at, "%s lands in a %s%d, which cannot hold it (proven to fit)", b, dt->is_signed ? "i" : "u", dt->bits);
}

// ★ A REFINED SLOT IS PART OF THE OBLIGATION. The analysis proves a value fits `i32 >= 0 and <= 3`
// (vra_check_narrow reads the refined range), and the check above compared only the BITS: it
// returned at once for an i32 landing in a refined i32, so a false proof of a refinement was
// never caught where it was owed, only by whatever it broke later. A narrowing into a refined
// type is never waived, inside `unsafe` either (I.60), so a value outside the refinement here is
// a false proof wherever it lands: a store, a field, a payload, an argument, a result.
static void ii_land_refined(IVal *v, const IrType *dt, IrInstr *at) {
    if (!v || v->k != IV_INT || !dt || dt->kind != IRT_INT || !(dt->has_refine || dt->has_ne)) return;
    __int128 x = iv_get(v, (IrType *)dt, at);
    char why[IT_WHY];
    if (!it_admits(dt, x, why)) II_PROOF(at, "%lld lands in a type %s, which does not hold it (proven to fit)", (long long)x, why);
}

static IrFunc *ii_find(const IrName *n) {
    if (!n) return NULL;
    for (IrFunc *g = ist->mod; g; g = g->next)
        if (g->name && g->name->length == n->length && memcmp(g->name->name, n->name, (size_t)n->length) == 0) return g;
    return NULL;
}
static bool ii_name_is(const IrName *n, const char *s) { size_t l = strlen(s); return n && (size_t)n->length == l && memcmp(n->name, s, l) == 0; }

static void ii_call(IrFunc *f, IVal *args, int nargs, IVal *ret, IrInstr *at);
static void iw_call_push(IrFunc *g, const IVal *args, int na, IrInstr *at);   // PE.12 w5 (below)
static void iw_call_pop(void);

// ── C's `printf`, over interpreted values ────────────────────────────────────────────────
static void ii_cstring(const IVal *v, char *buf, size_t cap, IrInstr *at) {
    IPtr p = iv_ptr(v, at);
    p.lo = 0; p.hi = -1;      // C reads raw memory to the NUL, past a slice's own end (u8[:0])
    size_t n = 0;
    for (;;) {
        IVal *c = ip_cell(&p, at);
        __int128 ch = iv_get(c, NULL, at);
        if ((ch & 0xff) == 0 || n + 1 >= cap) break;
        buf[n++] = (char)(ch & 0xff);
        p.p[p.d - 1]++;
    }
    buf[n] = 0;
}
// Out of line, and so is ii_extern: their buffers (~28 KB here, ~4 KB there) were inlined into
// ii_exec and so paid by EVERY interpreted call, which is what made 300 calls overflow 8 MB.
__attribute__((noinline))
static void ii_printf(IVal *args, int nargs, IrValue **avals, IrInstr *at, IVal *ret) {
    char fmt[4096]; ii_cstring(&args[0], fmt, sizeof fmt, at);
    char out[16384]; size_t on = 0; int ai = 1;
    for (const char *s = fmt; *s; s++) {
        if (*s != '%') { if (on + 1 < sizeof out) out[on++] = *s; continue; }
        if (s[1] == '%') { if (on + 1 < sizeof out) out[on++] = '%'; s++; continue; }
        char spec[64]; int sl = 0; spec[sl++] = '%'; s++;
        while (*s && strchr("-+ #0123456789.", *s) && sl < 40) spec[sl++] = *s++;
        while (*s && strchr("hlLqjzt", *s)) s++;                  // length: re-spelled below
        char conv = *s; if (!conv) break;
        if (ai >= nargs) II_UNSUP(at, "printf: fewer arguments than conversions");
        IVal *a = &args[ai]; IrType *t = avals[ai] ? avals[ai]->type : NULL; ai++;
        char piece[4096]; int pn = 0;
        if (strchr("diouxXc", conv)) {
            spec[sl++] = 'l'; spec[sl++] = 'l'; spec[sl++] = conv; spec[sl] = 0;
            __int128 x = a->k == IV_FLT ? (__int128)a->f : iv_get(a, t, at);
            if (conv == 'c') { spec[sl - 3] = 'c'; spec[sl - 2] = 0; pn = snprintf(piece, sizeof piece, spec, (int)x); }
            else if (strchr("di", conv)) pn = snprintf(piece, sizeof piece, spec, (long long)x);
            else pn = snprintf(piece, sizeof piece, spec, (unsigned long long)x);
        } else if (strchr("fFeEgGaA", conv)) {
            spec[sl++] = conv; spec[sl] = 0;
            double x = a->k == IV_FLT ? a->f : (double)iv_get(a, t, at);
            pn = snprintf(piece, sizeof piece, spec, x);
        } else if (conv == 's') {
            spec[sl++] = 's'; spec[sl] = 0;
            char str[4096]; ii_cstring(a, str, sizeof str, at);
            pn = snprintf(piece, sizeof piece, spec, str);
        } else II_UNSUP(at, "printf conversion %%%c", conv);
        for (int k = 0; k < pn && on + 1 < sizeof out; k++) out[on++] = piece[k];
    }
    fwrite(out, 1, on, stdout);
    if (ret) iv_int(ret, (__int128)on);
}

// HEAP storage: `malloc` returns RAW bytes, typed by the first cast to `*T` (n / sizeof T cells).
// Freeing kills the object: a use after free, a double free and a free of an interior pointer
// are each what single ownership (the linearity proof) promises cannot happen.
static int64_t ii_c_size(IrType *t);
static IObj *ii_heap(int64_t bytes, bool zero) {
    IObj *saved = NULL; IFrame *fr = ii_frame; ii_frame = NULL;      // not a frame's: lives until freed
    IObj *o = ii_new_obj(NULL, bytes, "heap storage");
    ii_frame = fr; (void)saved;
    o->heap = true; o->raw = true;
    if (zero) for (int64_t k = 0; k < bytes; k++) iv_int(&o->root.e[k], 0);
    return o;
}
// Is p the address its allocation begins at? The address of the field stored first is that address too, and so is that of
// element 0 of an array there: `free(b.data)`, b = q.d[0..4] with d the first field of the block q.
static int64_t ii_field_offset(const IrType *st, int k);
static bool ii_at_start(const IPtr *p) {
    const IVal *v = &p->o->root;
    for (int k = 0; k < p->d; k++) {
        if (v->k != IV_AGG || !v->e || p->p[k] < 0 || p->p[k] >= v->n) return false;
        if (k && v->t && v->t->kind == IRT_STRUCT ? ii_field_offset(v->t, p->p[k]) != 0 : p->p[k] != 0) return false;
        v = &v->e[p->p[k]];
    }
    return true;
}
static void ii_free(IVal *a, IrInstr *at) {
    if (iv_is_null(a)) return;
    IPtr p = iv_ptr(a, at);
    if (!p.o || !p.o->heap) II_PROOF(at, "free of storage that was not allocated");
    if (!p.o->live) II_PROOF(at, "double free (single ownership was proven)");
    if (!(p.d == 1 && p.p[0] == 0) && !ii_at_start(&p)) II_PROOF(at, "free of a pointer into the middle of an allocation");
    p.o->live = false; p.o->what = "freed heap storage"; iv_free_owned(&p.o->root); p.o->root.n = 0;
}

// ── a volatile access's alignment (spec 18, decided 2026-12-22) ─────────────────────────────
// An access through a raw pointer is a copy of its bytes (emit_c.h): it may be misaligned. A
// `*volatile` access stays ONE typed access, and a misaligned one is undefined. The model's
// pointers are paths into objects, not addresses, so the address is reasoned from the IR: from the
// pointer back through pointer casts, field addresses, element addresses at a constant index and
// an immutable binding's slot (its one sealed store) to a local slot, adding the byte offsets of the
// emitted C's layout. The access is CERTAINLY
// misaligned when that slot's alignment is a multiple of the access's and the offset is not. Any
// other origin (a load, a parameter, an integer, a [packed] struct, an index not constant), or a
// slot less aligned than the access (a u8 array's element, which C may place anywhere), depends on
// where the C puts the object: no verdict, and the access stays not modelled.
static IrInstr *ii_def_of(const IrFunc *f, const IrValue *v) {
    if (!f || !v) return NULL;
    for (IrBlock *b = f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next) if (i->result == v) return i;
    return NULL;
}
// field k's byte offset in struct st as the emitter stores it, or -1 (a field before it whose size
// the model does not know). ir_fixed_size is 0 for a bool, a float, a pointer or a struct, so the
// sizes are ii_c_size's.
static int64_t ii_field_offset(const IrType *st, int k) {
    if (!st || st->kind != IRT_STRUCT || k < 0 || k >= st->n_fields || ir_struct_layout(st).packed) return -1;
    int n = st->n_fields, *ord = malloc(sizeof(int) * (size_t)(n > 0 ? n : 1));
    if (!ord) return -1;
    for (int q = 0; q < n; q++) ord[q] = q;
    if (n <= IR_REORDER_MAX_FIELDS) ir_struct_storage_order(st, ir_layout_iface((IrType *)st), ord);
    int64_t off = 0, r = -1;
    for (int q = 0; q < n; q++) {
        IrType *ft = st->fields[ord[q]];
        int a = ir_order_align(ft); int64_t sz = ii_c_size(ft);
        off = (off + a - 1) / a * a;
        if (ord[q] == k) { r = off; break; }
        if (sz <= 0) break;
        off += sz;
    }
    free(ord);
    return r;
}
// the byte offset an access through `v` has inside a local slot whose alignment is a multiple of
// `a`, when it is not a multiple of `a` itself: true only when certain
static bool ii_certainly_misaligned(const IrFunc *f, IrValue *v, int a, int64_t *at) {
    int64_t off = 0;
    for (int steps = 0; v && steps < 64; steps++) {
        IrInstr *d = ii_def_of(f, v);
        if (!d) return false;
        if (d->op == IR_CAST) {
            IrType *st = d->n_operands == 1 ? (d->operands[0] ? d->operands[0]->type : NULL) : NULL;
            if (!st || st->kind != IRT_PTR) return false;          // an integer's address: unknown
            v = d->operands[0]; continue;
        }
        if (d->op == IR_FIELD_PTR) {
            IrType *bt = (d->operands[0] ? d->operands[0]->type : NULL);
            int64_t o = bt && bt->kind == IRT_PTR ? ii_field_offset(bt->elem, d->aux.field_idx) : -1;
            if (o < 0) return false;
            off += o; v = d->operands[0]; continue;
        }
        if (d->op == IR_ELEM_PTR) {
            IrType *bt = (d->operands[0] ? d->operands[0]->type : NULL);
            IrType *e = bt && bt->kind == IRT_PTR && bt->elem && bt->elem->kind == IRT_ARRAY ? bt->elem->elem : NULL;
            IrInstr *ix = d->n_operands >= 2 ? ii_def_of(f, d->operands[1]) : NULL;
            int64_t sz = e ? ii_c_size(e) : 0;
            if (sz <= 0 || !ix || ix->op != IR_CONST) return false;
            off += ix->aux.imm * sz; v = d->operands[0]; continue;
        }
        if (d->op == IR_LOAD && d->n_operands == 1) {   // an immutable binding's slot: its seal's value
            IrInstr *sl = ii_def_of(f, d->operands[0]), *w = NULL;
            if (!sl || sl->op != IR_ALLOCA || !sl->seal) return false;
            for (IrBlock *b = f->blocks; b && !w; b = b->next)
                for (IrInstr *i = b->instrs; i; i = i->next)
                    if (i->op == IR_STORE && i->n_operands == 2 && i->operands[0] == sl->result && i->seal == sl->seal) { w = i; break; }
            if (!w) return false;
            v = w->operands[1]; continue;
        }
        if (d->op == IR_ALLOCA) {
            int b = ir_order_align(d->aux.alloca_ty);
            *at = off;
            return b > 0 && b % a == 0 && off % a != 0;
        }
        return false;
    }
    return false;
}

// An EXTERN: the few the corpus calls are modelled; anything else is not a verdict.
__attribute__((noinline))
static void ii_extern(IrFunc *f, IVal *args, int nargs, IrValue **avals, IVal *ret, IrInstr *at) {
    const IrName *n = f->link_name ? f->link_name : f->name;
    if (f->volatile_access) {                            // lower.h, ir_volatile_access
        // the access's type: a read returns it, a write takes it as its second parameter
        IrType *t = f->volatile_access == 1 ? f->ret_type
                  : (f->params && f->params->next && f->params->next->value ? f->params->next->value->type : NULL);
        int a = t ? ir_order_align(t) : 0; int64_t off = 0;
        if (a > 1 && nargs >= 1 && avals && ii_frame && ii_certainly_misaligned(ii_frame->f, avals[0], a, &off))
            II_UB(at, "a volatile %s of %d bytes at byte offset %lld of its object: not a multiple of its alignment",
                  f->volatile_access == 1 ? "read" : "write", a, (long long)off);
        II_UNSUP(at, "a volatile %s: no device stands behind the pointer", f->volatile_access == 1 ? "read" : "write");
    }
    if (ii_name_is(n, "libc_printf") || ii_name_is(n, "printf")) { ii_printf(args, nargs, avals, at, ret); return; }
    if (ii_name_is(n, "libc_puts") || ii_name_is(n, "puts")) {
        char s[4096]; ii_cstring(&args[0], s, sizeof s, at); fputs(s, stdout); fputc('\n', stdout);
        if (ret) iv_int(ret, 0);
        return;
    }
    if (ii_name_is(n, "putchar") || ii_name_is(n, "libc_putchar")) {
        __int128 c = iv_get(&args[0], avals[0] ? avals[0]->type : NULL, at); fputc((int)(c & 0xff), stdout);
        if (ret) iv_int(ret, c);
        return;
    }
    if (ii_name_is(n, "exit") || ii_name_is(n, "libc_exit")) {
        fflush(stdout); ii_stop((int)(iv_get(&args[0], avals[0] ? avals[0]->type : NULL, at) & 0xff));
    }
    if (ii_name_is(n, "abort") || ii_name_is(n, "libc_abort")) { fflush(stdout); ii_stop(134); }
    bool cal = ii_name_is(n, "libc_calloc") || ii_name_is(n, "calloc");
    if (cal || ii_name_is(n, "libc_malloc") || ii_name_is(n, "malloc")) {
        __int128 cnt = iv_get(&args[0], avals[0] ? avals[0]->type : NULL, at);
        __int128 sz = cal ? iv_get(&args[1], avals[1] ? avals[1]->type : NULL, at) : 1;
        if (cnt * sz > (1 << 26)) II_UNSUP(at, "an allocation of %lld bytes", (long long)(cnt * sz));
        IObj *o = ii_heap((int64_t)(cnt * sz), cal);
        if (ret) { memset(ret, 0, sizeof *ret); ret->k = IV_PTR; ret->p = ip_of(o, 0); }
        return;
    }
    if (ii_name_is(n, "libc_free") || ii_name_is(n, "free")) { ii_free(&args[0], at); if (ret) ret->k = IV_UNIT; return; }
    if (ii_name_is(n, "abs") || ii_name_is(n, "libc_abs")) {
        __int128 x = iv_get(&args[0], avals[0] ? avals[0]->type : NULL, at);
        if (x == -2147483648LL) II_PROOF(at, "abs of INT_MIN (undefined)");
        if (ret) iv_int(ret, x < 0 ? -x : x);
        return;
    }
    II_UNSUP(at, "extern function %.*s", (int)n->length, n->name);
}

// ── one instruction ─────────────────────────────────────────────────────────────────────
static IrType *ii_ty(IrValue *v) { return v ? v->type : NULL; }

// Two types a call's signature treats as the same: kind, width, signedness and float width,
// through pointees and elements, structs and sums by name and fields, function types by their
// parameters and result. Refinements, a pointer's `var`, and effect bounds are facts about a
// value, not its representation, and do not take part. NULL (no type, as for a void result) is the
// unit type.
static bool ii_sig_same(const IrType *a, const IrType *b, int depth) {
    if (a == b) return true;
    if (!a || !b) { const IrType *t = a ? a : b; return t->kind == IRT_UNIT; }
    if (a->kind != b->kind) return false;
    if (depth > 16) return true;
    switch (a->kind) {
        case IRT_INT:    return a->bits == b->bits && a->is_signed == b->is_signed;
        case IRT_FLOAT:  return a->float_bits == b->float_bits;
        case IRT_PTR: case IRT_SLICE: return ii_sig_same(a->elem, b->elem, depth + 1);
        case IRT_ARRAY: case IRT_VECTOR:
            return a->array_len == b->array_len && ii_sig_same(a->elem, b->elem, depth + 1);
        case IRT_STRUCT: case IRT_SUM:      // the IR may hold one struct as several type objects
            if (a->sname && b->sname && (a->sname->length != b->sname->length ||
                memcmp(a->sname->name, b->sname->name, (size_t)a->sname->length) != 0)) return false;
            if (a->n_fields != b->n_fields) return false;
            for (int k = 0; k < a->n_fields; k++)
                if (!ii_sig_same(a->fields[k], b->fields[k], depth + 1)) return false;
            return true;
        case IRT_FUNC:
            if (a->n_fields != b->n_fields || !ii_sig_same(a->elem, b->elem, depth + 1)) return false;
            for (int k = 0; k < a->n_fields; k++)
                if (!ii_sig_same(a->fields[k], b->fields[k], depth + 1)) return false;
            return true;
        default: return true;    // bool, unit, never, an exact integer: the kind says it all
    }
}
// Whether a raw access of type `b` reads or writes a cell of type `a` as the model holds it: the
// same representation (ii_sig_same: kind, width, signedness, float width), or any two pointers,
// or a bool and a byte (the cell holds the byte's value either way; whether a bool's byte is 0 or
// 1 is the bool load's own check). An `i32` cell read as `u32`, an `f32` as `u32`, a `u8` as `i32`
// or an `i32` written into a `u8` would give the cell's value, not its bytes (found porting Miri's
// unaligned-pointer tests, 2026-12-21). Unknown (NULL) is not a verdict.
static bool ii_cell_same(const IrType *a, const IrType *b) {
    if (!a || !b || a == b) return true;
    if (a->kind == IRT_ZINT || b->kind == IRT_ZINT) return true;
    bool ap = a->kind == IRT_PTR || a->kind == IRT_FUNC, bp = b->kind == IRT_PTR || b->kind == IRT_FUNC;
    if (ap || bp) return ap && bp;
    bool a1 = a->kind == IRT_BOOL || (a->kind == IRT_INT && a->bits == 8);
    bool b1 = b->kind == IRT_BOOL || (b->kind == IRT_INT && b->bits == 8);
    if (a1 && b1 && (a->kind == IRT_BOOL || b->kind == IRT_BOOL)) return true;
    return ii_sig_same(a, b, 0);
}
static const char *ii_tyname(const IrType *t, char *buf, size_t n) {
    if (!t) snprintf(buf, n, "?");
    else if (t->kind == IRT_INT) snprintf(buf, n, "%c%d", t->is_signed ? 'i' : 'u', t->bits);
    else if (t->kind == IRT_FLOAT) snprintf(buf, n, "f%d", t->float_bits);
    else if (t->kind == IRT_BOOL) snprintf(buf, n, "bool");
    else if ((t->kind == IRT_STRUCT || t->kind == IRT_SUM) && t->sname) snprintf(buf, n, "%.*s", (int)t->sname->length, t->sname->name);
    else snprintf(buf, n, "%s", t->kind == IRT_PTR ? "pointer" : t->kind == IRT_ARRAY ? "array" : t->kind == IRT_VECTOR ? "vector" : "value");
    return buf;
}
// Two raw WRITES of an integer the model holds as the C does, though the cell's type is another:
// an integer of a sum's tag width into the sum, which its load then reads as the tag (none of the
// variants is undefined, a valid one over payload bytes is not modelled), and a zero of pointer
// width into a pointer, which is the null pointer (a nonzero one would compare equal to null).
static bool ii_raw_write_held(const IrType *cell, const IrType *t, const IVal *v) {
    if (!cell || !t || !v || t->kind != IRT_INT) return false;
    if (cell->kind == IRT_SUM)
        return ir_int_storage_bits(t->bits) == ir_sum_tag_bits(cell);
    if (cell->kind == IRT_PTR || cell->kind == IRT_FUNC)
        return t->bits == 64 && v->k == IV_INT && v->i == 0;
    return false;
}
static void ii_cell_check(const IVal *c, const IrType *t, const char *what, const IVal *w, IrInstr *at) {
    if (ii_cell_same(c->t, t) || (w && ii_raw_write_held(c->t, t, w))) return;
    char a[64], b[64];
    II_UNSUP(at, "a raw %s of a %s through a pointer to a %s cell (it reinterprets memory: the model holds one value per cell, not bytes)",
             what, ii_tyname(t, a, sizeof a), ii_tyname(c->t, b, sizeof b));
}

// Why the function pointer `ft` (an IRT_FUNC: `fields` its parameter types, `elem` its result) is
// not the type of its target `g`, or NULL. The POINTER's type, not the arguments': an argument
// keeps its own type at an indirect call (an `i32` passed where the pointer's parameter is `i64`,
// which C converts by the prototype), so comparing argument values would fault correct programs.
// A parameter or result passed by address (a shared struct `p P` is a borrowed `*P` in the
// function's own values, a `P` in its function-pointer type): the type it stands for.
static const IrType *ii_by_value(const IrType *t) {
    return t && t->kind == IRT_PTR && t->borrowed && !t->is_raw ? t->elem : t;
}
static const char *ii_sig_mismatch(const IrType *ft, const IrFunc *g) {
    static char why[160];
    if (!ft || ft->kind != IRT_FUNC) return NULL;
    int np = 0;
    for (const IrParam *pp = g->params; pp; pp = pp->next) np++;
    if (ft->n_fields != np) {
        snprintf(why, sizeof why, "the pointer's type has %d parameter%s, the function %d", ft->n_fields, ft->n_fields == 1 ? "" : "s", np);
        return why;
    }
    int k = 0;
    for (const IrParam *pp = g->params; pp; pp = pp->next, k++)
        if (!ii_sig_same(ii_by_value(ft->fields[k]), ii_by_value(pp->value ? pp->value->type : NULL), 0)) {
            snprintf(why, sizeof why, "parameter %d's type is not the function's", k + 1);
            return why;
        }
    if (!ii_sig_same(ii_by_value(ft->elem), ii_by_value(g->ret_type), 0)) {
        snprintf(why, sizeof why, "the result type is not the function's");
        return why;
    }
    return NULL;
}

// Integer arithmetic on two mathematical values, by the instruction's wrap mode. A CHECK-mode
// result outside its type is a FALSE PROOF: the analysis accepted it as free of overflow.
static __int128 ii_settle(__int128 x, bool ovf, IrType *rt, IrInstr *ins) {
    // A u128 result past __int128 (u64 * u64 from 2^127 up) is a value of its type, which this
    // model cannot hold: NOT MODELLED, never a false "overflows" (Phase 7).
    if (ovf && rt && rt->kind == IRT_INT && !rt->is_signed && rt->bits >= 128)
        II_UNSUP(ins, "a u128 value from 2^127 up");
    if (ins->wrap == IR_WRAP_MODULAR) return it_wrap(x, rt);
    // Only an unsigned 64-bit product can overflow 128 bits, and it is positive.
    if (ins->wrap == IR_WRAP_SATURATE) return ovf ? it_max(rt) : it_clamp(x, rt);
    if (ovf || !it_fits(x, rt)) {
        if (ins->unchecked && !it_signed(rt)) return it_wrap(x, rt);   // at the TYPE's width (I.185)
        if (ins->unchecked) II_UB(ins, "signed arithmetic overflows its type");
        II_PROOF(ins, "arithmetic overflows its type (proven free of overflow)");
    }
    return x;
}

static double ii_fround(double x, IrType *t) { return (t && t->kind == IRT_FLOAT && t->float_bits == 32) ? (double)(float)x : x; }

static void ii_binop_scalar(IrInstr *ins, IVal *a, IVal *b, IrType *ta, IrType *tb, IrType *rt, IVal *r) {
    if (rt && rt->kind == IRT_FLOAT) {
        double x = a->k == IV_FLT ? a->f : (double)iv_get(a, ta, ins);
        double y = b->k == IV_FLT ? b->f : (double)iv_get(b, tb, ins);
        double z;
        switch (ins->op) {
            case IR_ADD: z = x + y; break; case IR_SUB: z = x - y; break; case IR_MUL: z = x * y; break;
            case IR_SDIV: case IR_UDIV: z = x / y; break;
            default: II_UNSUP(ins, "float operation %d", ins->op); z = 0;
        }
        memset(r, 0, sizeof *r); r->k = IV_FLT; r->f = ii_fround(z, rt); return;
    }
    __int128 x = iv_get(a, ta, ins), y = iv_get(b, tb, ins), z = 0; bool ovf = false;
    switch (ins->op) {
        case IR_ADD: ovf = __builtin_add_overflow(x, y, &z); break;
        case IR_SUB: ovf = __builtin_sub_overflow(x, y, &z); break;
        case IR_MUL:
            ovf = __builtin_mul_overflow(x, y, &z);
            if (ovf && ins->wrap == IR_WRAP_MODULAR) { z = (__int128)((unsigned __int128)x * (unsigned __int128)y); ovf = false; }
            break;
        case IR_SDIV: case IR_UDIV:
            // Inside `unsafe` the obligation was waived, so no proof was claimed: a zero divisor
            // there is the program's undefined behaviour, as an out-of-range index is (above).
            if (y == 0 && ins->unchecked) II_UB(ins, "division by zero");
            if (y == 0) II_PROOF(ins, "division by zero (proven nonzero)");
            z = x / y; break;
        case IR_SREM: case IR_UREM: {
            if (y == 0 && ins->unchecked) II_UB(ins, "remainder by zero");
            if (y == 0) II_PROOF(ins, "remainder by zero (proven nonzero)");
            // ★ C makes `a % b` undefined when `a / b` is not representable (C11 6.5.5p6): TYPE_MIN %
            // -1 traps on x86 at an operation type of int or wider (I.185). In 128 bits it is 0, so
            // the interpreter ran past what the native program dies on. Only where the operands'
            // C type IS their type: a narrower or odd-width operand is computed in a wider C type.
            IrType *ot = ii_ty(ins->operands[0]);
            // a LANE's remainder wraps, as every lane operation does (spec 07; I.203): TYPE_MIN % -1
            // in a lane is 0, which the emitter spells out, so there is no trap to model there
            bool lane = ins->result && ins->result->type && ins->result->type->kind == IRT_VECTOR;
            if (!lane && y == -1 && it_signed(ot) && it_bits(ot) >= 32 && it_bits(ot) == ir_int_storage_bits(it_bits(ot)) && x == it_min(ot)) {
                // Worded as an overflow, as it is one (the quotient), and as every reader of a
                // trap classifies them: fuzz_soundness files a trap by "overflows" or "outside".
                if (ins->unchecked) II_UB(ins, "the remainder of the type's minimum by -1 overflows (its quotient does not fit)");
                II_PROOF(ins, "the remainder of the type's minimum by -1 overflows (proven free of overflow)");
            }
            z = x % y; break;
        }
        case IR_AND: z = (__int128)((int64_t)x & (int64_t)y); if (!it_signed(rt)) z = it_wrap(z, rt); break;
        case IR_OR:  z = (__int128)((int64_t)x | (int64_t)y); if (!it_signed(rt)) z = it_wrap(z, rt); break;
        case IR_XOR: z = (__int128)((int64_t)x ^ (int64_t)y); if (!it_signed(rt)) z = it_wrap(z, rt); break;
        case IR_SHL: case IR_LSHR: case IR_ASHR: {
            int w = it_bits(ta);
            // The amount is an obligation in every wrap mode: `<<%` wraps the bits shifted out,
            // not the amount, and the C `<<` by the width or more is undefined. A LANE's too
            // (I.202): spec 07 owes a vector's amount as a scalar's, and the C shifts lane by
            // lane, undefined past the width. Lanes shifted past it used to read 0 here.
            if (y < 0 || y >= w) {
                if (ins->unchecked) II_UB(ins, "shift by %lld, outside [0, %d)", (long long)y, w);
                II_PROOF(ins, "shift by %lld, outside [0, %d) (proven in range)", (long long)y, w);
            }
            if (ins->op == IR_SHL) {
                // exact for |x| < 2^63; ii_settle wraps `<<%` and checks `<<`, which may not lose
                // a bit for either sign (vra_check_shift)
                z = (__int128)((unsigned __int128)x << (int)y);
            } else if (ins->op == IR_LSHR) {
                z = (__int128)((unsigned __int128)it_wrap_bits(x, w, false) >> (int)y);
            } else z = x >> (int)y;
            break;
        }
        default: II_UNSUP(ins, "integer operation %d", ins->op);
    }
    iv_int(r, ii_settle(z, ovf, rt, ins));
}

// Lane-wise, wrapping: vector arithmetic carries no overflow obligation (spec 7.5).
static void ii_binop(IrInstr *ins, IVal *r) {
    IVal *a = ii_val(ins->operands[0], ins), *b = ii_val(ins->operands[1], ins);
    IrType *ta = ii_ty(ins->operands[0]), *tb = ii_ty(ins->operands[1]), *rt = ii_ty(ins->result);
    if (rt && rt->kind == IRT_VECTOR) {
        int n = (int)rt->array_len; IrType *lt = rt->elem;
        memset(r, 0, sizeof *r); r->k = IV_AGG; r->n = n; r->e = iv_elems(n, false);
        for (int k = 0; k < n; k++) {
            IVal *x = (a->k == IV_AGG) ? &a->e[k] : a, *y = (b->k == IV_AGG) ? &b->e[k] : b;
            IrType *lx = (ta && ta->kind == IRT_VECTOR) ? ta->elem : ta, *ly = (tb && tb->kind == IRT_VECTOR) ? tb->elem : tb;
            IrInstr lane = *ins; lane.wrap = (lt && lt->kind == IRT_INT) ? IR_WRAP_MODULAR : ins->wrap;
            ii_binop_scalar(&lane, x, y, lx, ly, lt, &r->e[k]);
        }
        return;
    }
    ii_binop_scalar(ins, a, b, ta, tb, rt, r);
}

static bool ii_cmp_scalar(IrInstr *ins, IVal *a, IVal *b, IrType *ta, IrType *tb) {
    IrCmp c = ins->aux.cmp;
    if (a->k == IV_FLT || b->k == IV_FLT) {
        double x = a->k == IV_FLT ? a->f : (double)iv_get(a, ta, ins), y = b->k == IV_FLT ? b->f : (double)iv_get(b, tb, ins);
        switch (c) { case IR_CMP_EQ: return x == y; case IR_CMP_NE: return x != y;
            case IR_CMP_SLT: case IR_CMP_ULT: return x < y;  case IR_CMP_SLE: case IR_CMP_ULE: return x <= y;
            case IR_CMP_SGT: case IR_CMP_UGT: return x > y;  default: return x >= y; }
    }
    if (a->k == IV_PTR || b->k == IV_PTR || a->k == IV_SLICE || b->k == IV_SLICE) {
        bool an = a->k != IV_PTR, bn = b->k != IV_PTR;        // an integer here is the null pointer
        bool eq = (an && bn) || (!an && !bn && a->p.o == b->p.o && a->p.d == b->p.d &&
                                 memcmp(a->p.p, b->p.p, sizeof(int32_t) * (size_t)a->p.d) == 0);
        if (c == IR_CMP_EQ) return eq;
        if (c == IR_CMP_NE) return !eq;
        II_UNSUP(ins, "an ordering comparison of pointers");
    }
    __int128 x = iv_get(a, ta, ins), y = iv_get(b, tb, ins);
    // as unsigned 64-bit; a WIDE operand's (Phase 7) exact value is compared as it is, both being
    // values of unsigned types or one a non-negative constant
    bool wide = (ta && ta->kind == IRT_INT && ta->bits > 64) || (tb && tb->kind == IRT_INT && tb->bits > 64);
    if (c >= IR_CMP_ULT && !wide) { x = (__int128)(uint64_t)x; y = (__int128)(uint64_t)y; }
    switch (c) {
        case IR_CMP_EQ: return x == y; case IR_CMP_NE: return x != y;
        case IR_CMP_SLT: case IR_CMP_ULT: return x < y; case IR_CMP_SLE: case IR_CMP_ULE: return x <= y;
        case IR_CMP_SGT: case IR_CMP_UGT: return x > y; default: return x >= y;
    }
}

static void ii_cast(IrInstr *ins, IVal *r) {
    IVal *a = ii_val(ins->operands[0], ins);
    IrType *st = ii_ty(ins->operands[0]), *dt = ii_ty(ins->result);
    if (!dt) { *r = *a; return; }
    if (dt->kind == IRT_VECTOR && a->k == IV_AGG) {          // a lane-wise reinterpretation
        memset(r, 0, sizeof *r); r->k = IV_AGG; r->n = a->n; r->e = iv_elems(a->n, false);
        for (int k = 0; k < a->n; k++) {
            if (a->e[k].k == IV_FLT || (dt->elem && dt->elem->kind == IRT_FLOAT)) { r->e[k] = a->e[k]; continue; }
            iv_int(&r->e[k], it_wrap(iv_get(&a->e[k], st && st->kind == IRT_VECTOR ? st->elem : NULL, ins), dt->elem));
        }
        return;
    }
    if (dt->kind == IRT_FLOAT) {
        double x = a->k == IV_FLT ? a->f
                 : it_signed(st) ? (dt->float_bits == 32 ? (double)(float)(int64_t)iv_get(a, st, ins) : (double)(int64_t)iv_get(a, st, ins))
                 : (dt->float_bits == 32 ? (double)(float)(uint64_t)iv_get(a, st, ins) : (double)(uint64_t)iv_get(a, st, ins));
        memset(r, 0, sizeof *r); r->k = IV_FLT; r->f = ii_fround(x, dt); return;
    }
    if (dt->kind == IRT_INT && a->k == IV_FLT && ins->wrap == IR_WRAP_SATURATE) {   // `as|` (I.157)
        double x = a->f;
        if (x != x) { iv_int(r, 0); return; }
        if (x <= (double)it_min(dt)) { iv_int(r, it_min(dt)); return; }
        if (x >= (double)it_max(dt) + 1.0) { iv_int(r, it_max(dt)); return; }
        iv_int(r, (__int128)x); return;
    }
    if (dt->kind == IRT_INT && a->k == IV_FLT) {
        double x = a->f;
        // Exactly: the integral part fits. `(double)it_min - 1.0` rounds back to -2^63 at 64 bits,
        // which refused the i64 that a guard `x >= -9223372036854775808.0` proves (I.157). A
        // `bool` target is C's _Bool conversion below, not a truncation: 0.5 is true.
        bool fits = x == x && x > -0x1p64 && x < 0x1p64 && it_fits((__int128)x, dt);
        if (!fits && ins->unchecked) II_UB(ins, "conversion of a float outside the integer type");
        if (!fits) II_PROOF(ins, "a float out of the integer type's range");
        iv_int(r, (__int128)x); return;
    }
    if (dt->kind == IRT_BOOL && (a->k == IV_INT || a->k == IV_FLT)) {     // C's _Bool: nonzero is 1
        iv_int(r, a->k == IV_FLT ? a->f != 0.0 : iv_get(a, st, ins) != 0); return;
    }
    if ((dt->kind == IRT_INT || dt->kind == IRT_BOOL) && a->k == IV_INT) {
        __int128 x = iv_get(a, st, ins);
        if (ins->wrap == IR_WRAP_MODULAR) { iv_int(r, it_wrap(x, dt)); return; }
        if (ins->wrap == IR_WRAP_SATURATE) { iv_int(r, it_clamp(x, dt)); return; }
        if (!it_fits(x, dt))      // flagged unchecked or not: a wrap is a modular cast (I.69)
            II_PROOF(ins, "conversion of %lld to a type that cannot hold it (proven to fit)", (long long)x);
        iv_int(r, x); return;
    }
    if (dt->kind == IRT_PTR || dt->kind == IRT_FUNC) {
        if (a->k == IV_PTR && a->p.o && a->p.o->raw && dt->kind == IRT_PTR && dt->elem &&
            dt->elem->kind != IRT_UNIT && !(dt->elem->kind == IRT_INT && dt->elem->bits <= 8) &&
            ii_c_size(dt->elem) > 0) {                          // `*void` has no size: it passes through
            IObj *o = a->p.o; int64_t es = ii_c_size(dt->elem), bytes = o->root.n;
            if (bytes % es != 0 || a->p.d != 1 || a->p.p[0] != 0) II_UNSUP(ins, "raw heap bytes viewed as a type that does not tile them");
            iv_free_owned(&o->root);
            IFrame *fr = ii_frame; ii_frame = NULL;
            IVal nr; memset(&nr, 0, sizeof nr); nr.k = IV_AGG; nr.n = (int32_t)(bytes / es); nr.e = iv_elems(nr.n, true);
            for (int32_t k = 0; k < nr.n; k++) iv_shape(&nr.e[k], dt->elem, true);
            ii_frame = fr; o->root = nr; o->raw = false;
        }
        if (a->k == IV_PTR || a->k == IV_FUNC || iv_is_null(a)) { *r = *a; return; }
        II_UNSUP(ins, "an integer converted to a pointer");
    }
    if ((dt->kind == IRT_INT) && (a->k == IV_PTR)) II_UNSUP(ins, "a pointer converted to an integer");
    *r = *a;   // same representation (a struct to itself, a sum to itself)
}

// The C layout model, for @sizeof/@alignof of a type whose size C decides (an ordinary struct):
// natural alignment, fields in the order the layout chooses. A disagreement with the emitted C
// is a layout bug in one of the two, which is what the differential is for.
static int64_t ii_c_align(IrType *t);
static int64_t ii_c_size(IrType *t);
// A struct's fields at natural alignment, in storage order `ord` (0 past the reorder limit).
static int64_t ii_c_fields_size(IrType *t, const int *ord) {
    if (t->n_fields > IR_REORDER_MAX_FIELDS) return 0;
    int64_t off = 0, al = 1;
    for (int q = 0; q < t->n_fields; q++) {
        IrType *ft = t->fields[ord[q]]; int64_t a = ii_c_align(ft), z = ii_c_size(ft);
        if (a > al) al = a;
        off = (off + a - 1) / a * a + z;
    }
    return (off + al - 1) / al * al;
}
static int64_t ii_c_size(IrType *t) {
    int64_t s = ir_fixed_size(t);
    if (s > 0) return s;
    if (!t) return 0;
    switch (t->kind) {
        case IRT_BOOL: return 1;
        case IRT_FLOAT: return t->float_bits == 32 ? 4 : 8;
        case IRT_PTR: case IRT_FUNC: return 8;
        case IRT_SLICE: return 16;
        case IRT_ARRAY: return t->array_len * ii_c_size(t->elem);
        case IRT_STRUCT: {
            int ord[IR_REORDER_MAX_FIELDS + 1];
            if (t->n_fields > IR_REORDER_MAX_FIELDS) return 0;
            ir_struct_storage_order(t, ir_layout_iface(t), ord);
            return ii_c_fields_size(t, ord);
        }
        case IRT_SUM: {
            IrLayout L = ir_layout_of(t);
            if (L.packed && L.backing) return L.backing->kind == IRT_BOOL ? 1 : ii_c_size(L.backing);
            int64_t tb = ir_sum_tag_bits(t) / 8, al = tb, pay = 0;
            for (int k = 0; k < t->n_fields; k++) if (t->fields[k]) {
                // the payload in the SUM's order: its own name is its variant's
                int ord[IR_REORDER_MAX_FIELDS + 1];
                if (t->fields[k]->n_fields > IR_REORDER_MAX_FIELDS) return 0;
                ir_sum_payload_order(t, k, ir_layout_iface(t), ord);
                int64_t a = ii_c_align(t->fields[k]), z = ii_c_fields_size(t->fields[k], ord);
                if (a > al) al = a;
                if (z > pay) pay = z;
            }
            int64_t off = (tb + al - 1) / al * al + pay;
            return (off + al - 1) / al * al;
        }
        default: return 0;
    }
}
// ir_order_align is C's natural alignment. The size stood in for it here, and a slice, two words,
// was aligned to 16: @sizeof of a struct holding one was 48 where the C's is 40.
static int64_t ii_c_align(IrType *t) { return ir_order_align(t); }

static void ii_var_alias(IrFunc *g, IVal *args, int na, IrInstr *ins);   // a call's aliased var arguments (below)
// Ghost code over exact integers (--check-contracts): a contract's constants, its conversions into
// IRT_ZINT, its arithmetic and its comparisons. True when handled; the rest of ghost code (loads,
// fields, lengths, bool logic) is ordinary and runs as any instruction does. Past 128 bits the run
// stops as NOT MODELLED rather than guess a contract's value.
static bool ii_exec_exact(IrInstr *ins, IVal *r) {
    IrType *rt = ii_ty(ins->result);
    bool zres = rt && rt->kind == IRT_ZINT;
    if (ins->op == IR_CONST && zres) { iv_zint(r, (__int128)ins->aux.imm); return true; }
    if (ins->op == IR_CAST && ins->aux.cast_kind == IR_CAST_EXACT) {
        iv_zint(r, iv_get(ii_val(ins->operands[0], ins), ii_ty(ins->operands[0]), ins));
        return true;
    }
    if (zres && ins->n_operands == 2) {
        IrType *zt = rt;
        __int128 x = iv_get(ii_val(ins->operands[0], ins), zt, ins), y = iv_get(ii_val(ins->operands[1], ins), zt, ins), v = 0;
        bool over = false;
        switch (ins->op) {
            case IR_ADD: over = __builtin_add_overflow(x, y, &v); break;
            case IR_SUB: over = __builtin_sub_overflow(x, y, &v); break;
            case IR_MUL: over = __builtin_mul_overflow(x, y, &v); break;
            case IR_SDIV: case IR_SREM:
                if (y == 0) II_UNSUP(ins, "a contract divides by zero");
                v = ins->op == IR_SDIV ? x / y : x % y;              // truncating, as Lain's `/`
                break;
            default: return false;
        }
        if (over) II_UNSUP(ins, "a contract's exact arithmetic past 128 bits");
        iv_zint(r, v);
        return true;
    }
    if (ins->op == IR_ICMP && ins->n_operands == 2) {
        IrType *ta = ii_ty(ins->operands[0]), *tb = ii_ty(ins->operands[1]);
        if (!(ta && ta->kind == IRT_ZINT) && !(tb && tb->kind == IRT_ZINT)) return false;
        __int128 x = iv_get(ii_val(ins->operands[0], ins), ta, ins), y = iv_get(ii_val(ins->operands[1], ins), tb, ins);
        bool c = false;
        switch (ins->aux.cmp) {
            case IR_CMP_EQ: c = x == y; break;  case IR_CMP_NE: c = x != y; break;
            case IR_CMP_SLT: case IR_CMP_ULT: c = x < y; break;  case IR_CMP_SLE: case IR_CMP_ULE: c = x <= y; break;
            case IR_CMP_SGT: case IR_CMP_UGT: c = x > y; break;  case IR_CMP_SGE: case IR_CMP_UGE: c = x >= y; break;
            default: return false;
        }
        iv_int(r, c ? 1 : 0);
        return true;
    }
    return false;
}
// Does p stand on the FIRST ELEMENT of an array of type t, which is how an array's storage is pointed
// at? Otherwise its cell is the whole array.
static bool ii_at_base(IrType *t, IPtr *p, IrInstr *ins) {
    if (t->kind != IRT_ARRAY || t->array_len < 0 || !t->elem) return false;
    IrTypeKind ek = t->elem->kind;
    return ek == IRT_STRUCT || ek == IRT_ARRAY || ek == IRT_VECTOR || ip_cell(p, ins)->k != IV_AGG;
}
static void ii_exec_1(IrInstr *ins);
static bool ii_result_trusted;     // the last result came from what the program or an extern vouched for
// ★ EVERY RESULT OF A REFINED TYPE IS IN IT (rf2), whatever gave it: the generator states so of each (gen.h, jb_type), and no
// instruction asked. A cast into `i32 != 0` gave 0 and nothing here stopped. Where the word was the program's in `unsafe` (a
// read through a raw pointer that names a refinement the place does not have, an unchecked payload) or an extern's
// declaration, the fault is theirs; else it is a false proof.
static void ii_exec(IrInstr *ins) {
    const IrType *rt = ii_ty(ins->result);
    ii_result_trusted = false;
    ii_exec_1(ins);
    if (ins->ghost || ins->op == IR_CONST || !ir_is_refined(rt) || rt->bits > 64) return;
    IVal *v = ii_val(ins->result, ins);
    if (!v || v->k != IV_INT) return;
    __int128 x = iv_get(v, (IrType *)rt, ins);
    if (it_admits(rt, x, NULL)) return;
    IrFunc *g = ins->op == IR_CALL && ins->aux.callee ? ii_find(ins->aux.callee) : NULL;
    if ((ins->op == IR_LOAD && ii_result_trusted) || (ins->op == IR_SUM_PAYLOAD && ins->unchecked) || (g && g->is_extern))
        II_UB(ins, "%lld read as a refined type that does not hold it (vouched for by the program, not proven)", (long long)x);
    II_PROOF(ins, "a result of a refined type is %lld, which the type does not hold (proven to be in it)", (long long)x);
}
static void ii_exec_1(IrInstr *ins) {
    IVal r; memset(&r, 0, sizeof r);
    IrType *rt = ii_ty(ins->result);
    if (ins->ghost && ii_exec_exact(ins, &r)) {
        if (ins->result) ii_set(ins->result, &r);
        return;
    }
    switch (ins->op) {
        case IR_CONST:
            if (rt && rt->kind == IRT_FLOAT) { r.k = IV_FLT; r.f = ii_fround(ins->aux.fimm, rt); }
            else iv_int(&r, (__int128)ins->aux.imm);
            break;
        case IR_ADD: case IR_SUB: case IR_MUL: case IR_SDIV: case IR_UDIV: case IR_SREM: case IR_UREM:
        case IR_AND: case IR_OR: case IR_XOR: case IR_SHL: case IR_LSHR: case IR_ASHR:
            ii_binop(ins, &r); break;
        case IR_NEG: {
            IVal *a = ii_val(ins->operands[0], ins); IrType *ta = ii_ty(ins->operands[0]);
            if (rt && rt->kind == IRT_VECTOR) {
                r.k = IV_AGG; r.n = a->n; r.e = iv_elems(a->n, false);
                for (int k = 0; k < a->n; k++) {
                    if (a->e[k].k == IV_FLT) { r.e[k] = a->e[k]; r.e[k].f = -a->e[k].f; }
                    else iv_int(&r.e[k], it_wrap(-iv_get(&a->e[k], ta->elem, ins), rt->elem));
                }
            } else if (a->k == IV_FLT) { r.k = IV_FLT; r.f = -a->f; }
            else iv_int(&r, ii_settle(-iv_get(a, ta, ins), false, rt, ins));
            break;
        }
        case IR_BNOT: {
            IVal *a = ii_val(ins->operands[0], ins); IrType *ta = ii_ty(ins->operands[0]);
            if (rt && rt->kind == IRT_VECTOR) {
                r.k = IV_AGG; r.n = a->n; r.e = iv_elems(a->n, false);
                for (int k = 0; k < a->n; k++) iv_int(&r.e[k], it_wrap(~iv_get(&a->e[k], ta->elem, ins), rt->elem));
            } else iv_int(&r, it_wrap(~iv_get(a, ta, ins), rt));
            break;
        }
        case IR_CTZ: case IR_CLZ: case IR_POPCOUNT: {
            IVal *a = ii_val(ins->operands[0], ins); IrType *ta = ii_ty(ins->operands[0]);
            uint64_t x = (uint64_t)it_wrap_bits(iv_get(a, ta, ins), it_bits(ta), false); int w = it_bits(ta), n = 0;
            if (ins->op == IR_POPCOUNT) n = __builtin_popcountll(x);
            else if (x == 0) II_PROOF(ins, "%s of zero (undefined; proven nonzero)", ins->op == IR_CTZ ? "@ctz" : "@clz");
            else if (ins->op == IR_CTZ) n = __builtin_ctzll(x);
            else n = __builtin_clzll(x) - (64 - w);
            iv_int(&r, n);
            break;
        }
        case IR_SIZEOF: case IR_ALIGNOF: {
            int64_t s = ins->op == IR_SIZEOF ? ii_c_size(ins->aux.alloca_ty) : ii_c_align(ins->aux.alloca_ty);
            if (s <= 0) II_UNSUP(ins, "the size of this type");
            iv_int(&r, s);
            break;
        }
        case IR_ICMP: {
            IVal *a = ii_val(ins->operands[0], ins), *b = ii_val(ins->operands[1], ins);
            IrType *ta = ii_ty(ins->operands[0]), *tb = ii_ty(ins->operands[1]);
            if (rt && rt->kind == IRT_VECTOR) {
                int n = (int)rt->array_len; r.k = IV_AGG; r.n = n; r.e = iv_elems(n, false);
                for (int k = 0; k < n; k++) {
                    IVal *x = a->k == IV_AGG ? &a->e[k] : a, *y = b->k == IV_AGG ? &b->e[k] : b;
                    IrType *lx = (ta && ta->kind == IRT_VECTOR) ? ta->elem : ta, *ly = (tb && tb->kind == IRT_VECTOR) ? tb->elem : tb;
                    iv_int(&r.e[k], ii_cmp_scalar(ins, x, y, lx, ly) ? -1 : 0);   // a mask lane: every bit
                }
            } else iv_int(&r, ii_cmp_scalar(ins, a, b, ta, tb) ? 1 : 0);
            break;
        }
        case IR_CAST: ii_cast(ins, &r); break;
        case IR_ALLOCA: {
            if (ins->data) {            // a module constant table: ONE read-only object, ever
                IrData *d = ins->data;
                IObj *o = (IObj *)d->interp_obj;
                if (!o) {
                    o = ii_new_obj(d->type->elem, d->n, "a module constant table");
                    if (ii_frame) { ii_frame->objs = o->frame_next; o->frame_next = NULL; }   // static: never dies
                    for (int k = 0; k < d->n; k++) iv_int(&o->root.e[k], (uint64_t)d->vals[k]);
                    o->ro = true;
                    d->interp_obj = o;
                }
                r.k = IV_PTR; r.p = ip_of(o, 0);
                break;
            }
            int64_t count = 1;
            IrType *at = ins->aux.alloca_ty;
            if (ins->n_operands >= 1) count = (int64_t)iv_get(ii_val(ins->operands[0], ins), ii_ty(ins->operands[0]), ins);
            if (at && at->kind == IRT_ARRAY && ins->n_operands == 0) {
                IObj *o = ii_new_obj(at->elem, at->array_len, "an array in a frame");
                o->seal = ins->seal;
                r.k = IV_PTR; r.p = ip_of(o, 0);
            } else {
                IObj *o = ii_new_obj(at, count, "a local in a frame");
                o->seal = ins->seal;
                r.k = IV_PTR; r.p = ip_of(o, 0);
            }
            break;
        }
        case IR_LOAD: {
            if (ins->ghost && ii_val(ins->operands[0], ins)->k != IV_PTR) { iv_int(&r, 0); break; }   // read outside (ELEM_PTR)
            IPtr p = iv_ptr(ii_val(ins->operands[0], ins), ins);
            IrType *pt = ii_ty(ins->operands[0]);
            if (rt && ii_at_base(rt, &p, ins)) { r.k = IV_PTR; r.p = p; break; }
            if (rt && rt->kind == IRT_VECTOR && pt && pt->elem && pt->elem->kind != IRT_VECTOR) {   // a wide load
                int n = (int)rt->array_len; r.k = IV_AGG; r.n = n; r.e = iv_elems(n, false);
                for (int k = 0; k < n; k++) {
                    IPtr q = p; q.p[q.d - 1] += k; IVal *c = ip_cell(&q, ins);
                    if (pt->is_raw && !ins->ghost) ii_cell_check(c, rt->elem, "read", NULL, ins);
                    iv_copy(&r.e[k], c, false);
                }
                break;
            }
            IVal *c = ip_cell_read(&p, ins);
            if (pt && pt->is_raw && !ins->ghost) ii_cell_check(c, rt, "read", NULL, ins);
            // the program's word, unless the place's own type, of the same width and sign, denies its value already
            bool same = c->k == IV_INT && c->t && rt && c->t->kind == IRT_INT && rt->kind == IRT_INT && c->t->bits == rt->bits && c->t->is_signed == rt->is_signed;
            ii_result_trusted = pt && pt->is_raw && !(same && !it_admits(c->t, iv_get(c, c->t, ins), NULL));
            // a contract may name a cell no code has written yet: its value is unspecified, read as 0
            if (ins->ghost && c->k == IV_UNINIT && rt && rt->kind != IRT_STRUCT && rt->kind != IRT_ARRAY && rt->kind != IRT_VECTOR) {
                iv_int(&r, 0); break;
            }
            if (c->k == IV_UNINIT && rt && rt->kind != IRT_STRUCT && rt->kind != IRT_ARRAY && rt->kind != IRT_VECTOR) {
                // Heap storage is reached only through raw pointers, inside `unsafe`, where the
                // initialisation analysis promises nothing: reading it unwritten is the program's UB.
                if (p.o && p.o->heap) II_UB(ins, "read of heap memory never written (malloc does not initialise)");
                II_PROOF(ins, "read of an uninitialised value (definite initialisation)");
            }
            iv_copy(&r, c, false);
            // A bool's storage holds 0 or 1, and only Lain's own values reach it, except a raw write
            // in `unsafe` (`*(&v as *var u8) = 2`) or a read of other bytes through a `*bool`: spec 18
            // makes a byte other than 0 or 1 undefined (the C's `_Bool` may then be neither true
            // nor false, and a sum that keeps an empty variant in the bool's spare values reads it
            // as that variant).
            if (rt && rt->kind == IRT_BOOL && r.k == IV_INT && r.i > 1)
                II_UB(ins, "a bool holds %llu, a byte other than 0 or 1 (raw bytes reached it through a pointer)", (unsigned long long)r.i);
            // A plain enumeration's storage holds its ordinal, and only Lain's own values reach it,
            // except a raw write in `unsafe` (`*(&k as *var u8) = 3`). A value that is none of the
            // variants is undefined: a sum that stores its empty variants in the enum's spare
            // values (layout.h) reads it as one of THEM, `Some(k)` as `None`.
            if (rt && rt->kind == IRT_SUM && r.k == IV_INT && ir_layout_of(rt).all_empty) {
                if (r.i >= (uint64_t)rt->n_fields)
                    II_UB(ins, "an enumeration holds %llu, which is none of its %d variants (written as raw bytes)",
                          (unsigned long long)r.i, rt->n_fields);
                int32_t ord = (int32_t)r.i;
                memset(&r, 0, sizeof r); r.k = IV_SUM; r.n = ord;
            }
            // A tagged sum's storage written as raw bytes, which reach its tag first: a tag that
            // is none of the variants is undefined, as an enumeration's is (the C's `case` takes
            // no arm). A valid one over payload bytes the model does not hold is not modelled.
            if (rt && rt->kind == IRT_SUM && r.k == IV_INT && !ir_layout_of(rt).packed) {
                if (r.i >= (uint64_t)rt->n_fields)
                    II_UB(ins, "a tagged sum's tag holds %llu, which is none of its %d variants (written as raw bytes)",
                          (unsigned long long)r.i, rt->n_fields);
                II_UNSUP(ins, "a tagged sum written as raw bytes");
            }
            break;
        }
        case IR_STORE: {
            IPtr p = iv_ptr(ii_val(ins->operands[0], ins), ins);
            IVal *v = ii_val(ins->operands[1], ins);
            IrType *pt = ii_ty(ins->operands[0]), *vt = ii_ty(ins->operands[1]);
            if (p.o && p.o->ro) II_PROOF(ins, "a write to read-only storage");
            // An immutable binding's storage, written from outside its initialisation: the
            // check E009 makes statically (borrow.h), held to account here.
            if (p.o && p.o->seal && p.o->seal != ins->seal && p.o->seal != ii_open_seal) {
                if (ins->unchecked) II_UB(ins, "a write to immutable storage");
                II_PROOF(ins, "a write to immutable storage (a binding without `var`, or a module constant) outside its initialisation");
            }
            if (vt && vt->kind == IRT_VECTOR && pt && pt->elem && pt->elem->kind != IRT_VECTOR) {   // a wide store
                for (int k = 0; k < v->n; k++) {
                    IPtr q = p; q.p[q.d - 1] += k; IVal *c = ip_cell(&q, ins);
                    if (pt->is_raw && !ins->ghost) ii_cell_check(c, vt->elem, "write", &v->e[k], ins);
                    const IrType *keep = c->t;
                    iv_free_owned(c); iv_copy(c, &v->e[k], true);
                    c->t = pt->is_raw && vt->elem ? vt->elem : keep;
                }
                return;
            }
            if (vt && v->k == IV_PTR && ii_at_base(vt, &p, ins)) {
                for (int64_t k = 0; k < vt->array_len; k++) {
                    IPtr q = p, s = v->p; q.p[q.d - 1] += (int32_t)k; s.p[s.d - 1] += (int32_t)k;
                    IVal *c = ip_cell(&q, ins), *src = ip_cell(&s, ins);
                    if (c != src) { iv_free_owned(c); iv_copy(c, src, true); }
                }
                return;
            }
            IVal *c = ip_cell(&p, ins);
            // An ARRAY value is its decayed base: storing one copies the elements it points at.
            if (vt && vt->kind == IRT_ARRAY && v->k == IV_PTR && c->k == IV_AGG) {
                IPtr s = v->p;
                for (int k = 0; k < c->n; k++) { IPtr q = s; q.p[q.d - 1] += k; IVal *src = ip_cell(&q, ins); iv_free_owned(&c->e[k]); iv_copy(&c->e[k], src, true); }
                iv_retag(c, c->t, 0);
                return;
            }
            IrType *at = pt && pt->kind == IRT_PTR ? pt->elem : NULL;     // the access's type
            bool raw = pt && pt->is_raw && !ins->ghost;
            if (raw) ii_cell_check(c, at, "write", v, ins);
            const IrType *keep = c->t;
            // A store through a pointer to the PLAIN type, of a value the place's own refined type does not hold, is
            // undefined (rf2): whoever reads the place is told by its type that it holds one. A pointer whose own type
            // names the refinement owes it (ii_land below), in `unsafe` too.
            bool held = raw && ir_is_refined(keep) && at && at->kind == IRT_INT && at->bits == keep->bits;
            __int128 x = held && v->k == IV_INT ? iv_get(v, vt, ins) : 0;
            if (held && v->k == IV_INT && !it_admits(keep, x, NULL) && it_admits(at, x, NULL))
                II_UB(ins, "%lld stored through a plain pointer into a place whose refined type does not hold it", (long long)iv_get(v, vt, ins));
            iv_free_owned(c); iv_copy(c, v, true);
            ii_land(c, vt, at, ins);
            c->t = raw && at && !held ? at : (keep ? keep : at);   // a raw store's type; otherwise the cell's own
            if (c->k == IV_AGG) iv_retag(c, c->t, 0);
            return;
        }
        case IR_FIELD_PTR: {
            IPtr p = iv_ptr(ii_val(ins->operands[0], ins), ins);
            if (p.d + 2 > IP_MAX) II_UNSUP(ins, "a pointer path deeper than %d", IP_MAX);
            (void)ip_cell(&p, ins);                               // the struct itself must be there
            p.p[p.d++] = ins->aux.field_idx; p.lo = 0; p.hi = -1;
            if (rt && rt->kind == IRT_ARRAY) p.p[p.d++] = 0;      // an array field decays to its base
            r.k = IV_PTR; r.p = p;
            break;
        }
        case IR_ELEM_PTR: {
            IVal *b = ii_val(ins->operands[0], ins);
            __int128 ix = iv_get(ii_val(ins->operands[1], ins), ii_ty(ins->operands[1]), ins);
            IrType *bt = ii_ty(ins->operands[0]);
            IPtr p;
            if (b->k == IV_AGG && bt && bt->kind == IRT_VECTOR) {   // a lane of a vector VALUE
                IObj *o = ii_new_obj(NULL, 1, "a vector temporary");
                iv_free_owned(&o->root.e[0]); iv_copy(&o->root.e[0], b, true);
                p = ip_of(o, 0); p.p[p.d++] = 0; p.lo = 0; p.hi = -1;
            } else p = iv_ptr(b, ins);
            if (bt && bt->kind == IRT_PTR && bt->elem && bt->elem->kind == IRT_VECTOR) {   // a lane through a pointer
                if (p.d + 1 > IP_MAX) II_UNSUP(ins, "a pointer path too deep");
                p.p[p.d++] = 0; p.lo = 0; p.hi = -1;
            }
            int64_t ni = (int64_t)p.p[p.d - 1] + (int64_t)ix;
            IVal *par = ip_parent(&p, ins);
            int32_t hi = p.hi >= 0 ? p.hi : par->n;
            // ONE PAST THE END is a pointer, not an access (C 6.5.6p8): the start of an empty
            // subslice at the end, `s[s.len..s.len]`, is exactly that, and was a "PROOF FAILED"
            // here although the program is defined and the C returns 0. A load or store through it
            // is still refused, by ip_cell, at the access.
            if (ni == hi && !(ins->result && ins->result->type && ins->result->type->kind == IRT_VECTOR)) {
                p.p[p.d - 1] = (int32_t)ni;
                r.k = IV_PTR; r.p = p;
                break;
            }
            if (ni < p.lo || ni >= hi) {
                // A CONTRACT'S READ IS TOTAL (contracts plan, phase 3): an index outside its array
                // reads some value. Its being inside is the E148 assert's, which runs first where it
                // is owed; a guard (`i >= a.len or a[i] > 0`) makes the value irrelevant. The read
                // gives no address, and its load gives 0.
                if (ins->ghost) { iv_int(&r, 0); break; }
                if (ins->unchecked) II_UB(ins, "index %lld outside [0, %d)", (long long)(ni - p.lo), hi - p.lo);
                II_PROOF(ins, "index %lld outside [0, %d) (proven in bounds)", (long long)(ni - p.lo), hi - p.lo);
            }
            p.p[p.d - 1] = (int32_t)ni;
            r.k = IV_PTR; r.p = p;
            break;
        }
        case IR_SLICE_LEN: { IVal *s = ii_val(ins->operands[0], ins); if (s->k != IV_SLICE) II_UNSUP(ins, "len of a non-slice"); iv_int(&r, s->len); break; }
        case IR_SLICE_DATA: {
            IVal *s = ii_val(ins->operands[0], ins); if (s->k != IV_SLICE) II_UNSUP(ins, "data of a non-slice");
            r.k = IV_PTR; r.p = s->p;
            IrType *st = ii_ty(ins->operands[0]);
            r.p.sent = st && st->kind == IRT_SLICE && st->sentinel;   // its 0 is readable (PE.16)
            break;
        }
        case IR_MAKE_SLICE: {
            IVal *d = ii_val(ins->operands[0], ins);
            __int128 n = iv_get(ii_val(ins->operands[1], ins), ii_ty(ins->operands[1]), ins);
            r.k = IV_SLICE; r.len = (int64_t)n;
            if (iv_is_null(d)) { memset(&r.p, 0, sizeof r.p); if (n != 0) II_PROOF(ins, "a slice of %lld elements over a null pointer", (long long)n); break; }
            r.p = iv_ptr(d, ins);
            int32_t base = r.p.p[r.p.d - 1];
            IVal *par = ip_parent(&r.p, ins);
            int32_t hi = r.p.hi >= 0 ? r.p.hi : par->n;
            if (n < 0 || base + n > hi) II_PROOF(ins, "a slice of %lld elements from index %d of %d", (long long)n, base, hi);
            r.p.lo = base; r.p.hi = (int32_t)(base + n);
            break;
        }
        case IR_SEQ_EQ: {
            IVal *a = ii_val(ins->operands[0], ins), *b = ii_val(ins->operands[1], ins);
            bool eq = a->len == b->len;
            for (int64_t k = 0; eq && k < a->len; k++) {
                IPtr pa = a->p, pb = b->p; pa.p[pa.d - 1] += (int32_t)k; pb.p[pb.d - 1] += (int32_t)k;
                IVal *x = ip_cell(&pa, ins), *y = ip_cell(&pb, ins);
                if (x->k == IV_UNINIT || y->k == IV_UNINIT) II_PROOF(ins, "read of an uninitialised value");
                eq = x->k == IV_INT && y->k == IV_INT && x->i == y->i;
            }
            iv_int(&r, eq);
            break;
        }
        case IR_STR_CONST: {
            IObj *o = ii_new_obj(NULL, ins->aux.str.len + 1, "a string literal");
            if (ii_frame) { ii_frame->objs = o->frame_next; o->frame_next = NULL; }   // static: never dies
            for (int k = 0; k <= ins->aux.str.len; k++) iv_int(&o->root.e[k], k < ins->aux.str.len ? (unsigned char)ins->aux.str.bytes[k] : 0);
            o->ro = true;
            r.k = IV_PTR; r.p = ip_of(o, 0);
            break;
        }
        case IR_STRUCT_NEW: {
            int n = ins->n_operands;
            r.k = IV_AGG; r.n = n; r.e = iv_elems(n, false);
            for (int k = 0; k < n; k++) {
                IVal *v = ii_val(ins->operands[k], ins);
                IrType *ft = (rt && rt->kind == IRT_STRUCT && k < rt->n_fields) ? rt->fields[k] : NULL;
                if (ft && ft->kind == IRT_ARRAY && v->k == IV_PTR) {        // copy the array it points at
                    IVal *f = &r.e[k]; f->k = IV_AGG; f->n = (int32_t)ft->array_len; f->e = iv_elems(f->n, false);
                    for (int j = 0; j < f->n; j++) { IPtr q = v->p; q.p[q.d - 1] += j; iv_copy(&f->e[j], ip_cell(&q, ins), false); }
                } else { iv_copy(&r.e[k], v, false); ii_land(&r.e[k], ii_ty(ins->operands[k]), ft, ins); }
            }
            break;
        }
        case IR_SUM_NEW: {
            int n = ins->n_operands;
            r.k = IV_SUM; r.n = ins->aux.sum.variant; r.len = n; r.e = iv_elems(n, false);
            const IrType *pl = (rt && rt->kind == IRT_SUM && r.n >= 0 && r.n < rt->n_fields) ? rt->fields[r.n] : NULL;
            for (int k = 0; k < n; k++) {
                IVal *v = ii_val(ins->operands[k], ins);
                const IrType *ft = !pl ? NULL : pl->kind == IRT_STRUCT ? (k < pl->n_fields ? pl->fields[k] : NULL) : (k == 0 ? pl : NULL);
                if (ft && ft->kind == IRT_ARRAY && v->k == IV_PTR) {        // the payload's own copy,
                    IVal *f = &r.e[k]; f->k = IV_AGG; f->n = (int32_t)ft->array_len;   // as IR_STRUCT_NEW
                    f->e = iv_elems(f->n, false);
                    for (int j = 0; j < f->n; j++) { IPtr q = v->p; q.p[q.d - 1] += j; iv_copy(&f->e[j], ip_cell(&q, ins), false); }
                    continue;
                }
                iv_copy(&r.e[k], v, false);
                ii_land(&r.e[k], ii_ty(ins->operands[k]), ft, ins);
            }
            break;
        }
        case IR_SUM_TAG: {
            IVal *s = ii_val(ins->operands[0], ins);
            if (s->k == IV_UNINIT) II_PROOF(ins, "the tag of an uninitialised sum");
            IrType *st = ii_ty(ins->operands[0]);    // raw bytes, however they reached the tag (IR_LOAD)
            if (s->k == IV_INT && st && st->kind == IRT_SUM && s->i >= (uint64_t)st->n_fields)
                II_UB(ins, "a tagged sum's tag holds %llu, which is none of its %d variants (written as raw bytes)",
                      (unsigned long long)s->i, st->n_fields);
            if (s->k != IV_SUM) II_UNSUP(ins, "the tag of a non-sum value");
            iv_int(&r, s->n);
            break;
        }
        case IR_SUM_PAYLOAD: {
            IVal *s = ii_val(ins->operands[0], ins);
            if (s->k != IV_SUM) II_UNSUP(ins, "the payload of a non-sum value");
            if (s->n != ins->aux.sum.variant) II_PROOF(ins, "payload of variant %d read from a value of variant %d", ins->aux.sum.variant, s->n);
            if (ins->aux.sum.field < 0 || ins->aux.sum.field >= s->len) II_UNSUP(ins, "a payload field out of range");
            IVal *fv = &s->e[ins->aux.sum.field];
            if (rt && rt->kind == IRT_ARRAY && fv->k == IV_AGG) {
                // An array value is its decayed base: the C reads `v.data.V.xs` out of the sum's
                // local copy, so the base of a copy that lives as long as this frame.
                IObj *o = ii_new_obj(rt->elem, rt->array_len, "an array read from a sum's payload");
                for (int j = 0; j < fv->n && j < o->root.n; j++) { iv_free_owned(&o->root.e[j]); iv_copy(&o->root.e[j], &fv->e[j], true); }
                r.k = IV_PTR; r.p = ip_of(o, 0);
                break;
            }
            iv_copy(&r, fv, false);
            break;
        }
        case IR_FUNC_REF: r.k = IV_FUNC; r.fn = ins->aux.callee; break;
        case IR_VEC_MOVEMASK: {
            IVal *v = ii_val(ins->operands[0], ins); IrType *vt = ii_ty(ins->operands[0]);
            uint64_t m = 0;
            for (int k = 0; k < v->n; k++) { uint64_t lane = (uint64_t)it_wrap_bits(iv_get(&v->e[k], vt->elem, ins), 8, false); if (lane & 0x80) m |= 1ULL << k; }
            iv_int(&r, (__int128)m);
            break;
        }
        case IR_VEC_SHUFFLE: {
            IVal *t = ii_val(ins->operands[0], ins), *x = ii_val(ins->operands[1], ins);
            IrType *xt = ii_ty(ins->operands[1]);
            int n = (int)rt->array_len; r.k = IV_AGG; r.n = n; r.e = iv_elems(n, false);
            for (int k = 0; k < n; k++) {
                __int128 j = iv_get(&x->e[k], xt->elem, ins);
                if (j >= 0 && j < n) iv_copy(&r.e[k], &t->e[j], false); else iv_int(&r.e[k], 0);
            }
            break;
        }
        case IR_CALL: {
            int a0 = ins->aux.callee ? 0 : 1;
            IrFunc *g = ins->aux.callee ? ii_find(ins->aux.callee) : NULL;
            if (!ins->aux.callee) {
                IVal *fv = ii_val(ins->operands[0], ins);
                if (fv->k != IV_FUNC) II_PROOF(ins, "an indirect call through a value that is not a function");
                g = ii_find(fv->fn);
                // Spec 18: a call through a function pointer whose type is not the function's own
                // (its parameters, their types or its result type differ) is undefined. Only a
                // cast through `*void` inside `unsafe` makes one. The arguments would otherwise
                // land in the callee's parameters converted, as no C call does.
                const char *why = g && !g->is_variadic ? ii_sig_mismatch(ii_ty(ins->operands[0]), g) : NULL;
                if (why) II_UB(ins, "a call through a function pointer whose type is not the function's own: %s", why);
            }
            int na = ins->n_operands - a0;
            IVal *args = ii_tmp(sizeof(IVal) * (size_t)(na > 0 ? na : 1));
            for (int k = 0; k < na; k++) iv_copy(&args[k], ii_val(ins->operands[a0 + k], ins), false);
            if (g) {                                               // each argument lands in its parameter
                int k = 0;
                for (IrParam *pp = g->params; pp && k < na; pp = pp->next, k++)
                    ii_land(&args[k], ii_ty(ins->operands[a0 + k]), pp->value ? pp->value->type : NULL, ins);
            }
            if (!g) {
                if (ins->aux.callee && ii_name_is(ins->aux.callee, "panic")) {
                    // Spec 12, as the emitted C does it (I.132): `panic: <message>` on stderr, by the
                    // message's length, then the abort status.
                    fflush(stdout);
                    if (!ii_quiet) {
                        fputs("panic: ", stderr);
                        if (na >= 1 && args[0].k == IV_SLICE) {
                            IPtr p = args[0].p;
                            for (int64_t k = 0; k < args[0].len; k++) {
                                __int128 ch = iv_get(ip_cell(&p, ins), NULL, ins);
                                fputc((int)(ch & 0xff), stderr);
                                p.p[p.d - 1]++;
                            }
                        }
                        fputc('\n', stderr); fflush(stderr);
                    }
                    ii_stop(134);
                }
                II_UNSUP(ins, "a call to %.*s, which the module does not define", ins->aux.callee ? (int)ins->aux.callee->length : 1, ins->aux.callee ? ins->aux.callee->name : "?");
            }
            if (ii_wit && g->is_extern) {           // IW_EXTERN: not deterministic, unless the tape stands for it
                int t = -1;
                for (int q = 0; q < iw_tape.n && t < 0; q++) if (iw_tape.fn[q] == g) t = q;
                IrType *xt = ins->result ? ins->result->type : NULL;
                __int128 x = t >= 0 ? (__int128)(int64_t)iw_tape.v[t] : 0;
                if (t < 0 || !iw_tape_ok(g) || (xt && !it_fits(x, xt))) { iw_tape.stopped = g; ii_wit->status = 4; ii_stop(95); }
                iw_tape.used[t] = true;
                if (ins->result) { IVal tv; memset(&tv, 0, sizeof tv); iv_int(&tv, x); ii_set(ins->result, &tv); }
                return;
            }
            if (!g->is_extern) ii_var_alias(g, args, na, ins);
            IVal ret; memset(&ret, 0, sizeof ret); ret.k = IV_UNIT;
            int32_t open_saved = ii_open_seal;
            if (ins->seal) ii_open_seal = ins->seal;              // part of a binding's initialiser
            if (g->is_extern) ii_extern(g, args, na, ins->operands + a0, &ret, ins);
            else if (ii_wit && ii_wit->rec) { iw_call_push(g, args, na, ins); ii_call(g, args, na, &ret, ins); iw_call_pop(); }
            else ii_call(g, args, na, &ret, ins);
            ii_open_seal = open_saved;
            if (ins->result) ii_set(ins->result, &ret);
            return;
        }
        case IR_ASSERT: {
            IVal *c = ii_val(ins->operands[0], ins);
            if (iv_get(c, NULL, ins) != 0) { if (ins->ghost) ii_forall_has_wit = false; return; }
            {
                if (ins->ghost && ii_forall_has_wit)   // a quantified contract: the first value it fails for
                    ii_fail(95, "CONTRACT FAILED", ins, "%s (first failing value of its `forall`: %lld)",
                            ins->aux.imm == 12  ? "a `requires` or an `assert` does not hold here"
                          : ins->aux.imm == 144 ? "an `ensures` does not hold at this return"
                          : ins->aux.imm == 146 ? "a loop invariant does not hold where the loop is entered"
                          : ins->aux.imm == 147 ? "a loop invariant is not kept: it is false at the end of a trip"
                          : ins->aux.imm == 148 ? "a contract reads outside its array or slice"
                          : "a contract does not hold here", ii_forall_wit);
                if (ins->ghost)                  // a contract that does not hold on this run
                    ii_fail(95, "CONTRACT FAILED", ins, "%s",
                            ins->aux.imm == 12  ? "a `requires` does not hold at this call"
                          : ins->aux.imm == 144 ? "an `ensures` does not hold at this return"
                          : ins->aux.imm == 148 ? "a contract reads outside its array or slice"
                          : ins->aux.imm == 146 ? "a loop invariant does not hold where the loop is entered"
                          : ins->aux.imm == 147 ? "a loop invariant is not kept: it is false at the end of a trip"
                          : "a contract does not hold here");
                II_PROOF(ins, "an obligation the analysis discharged does not hold (assert, code %lld)", (long long)ins->aux.imm);
            }
            return;
        }
        case IR_ASSUME: {
            if (ins->n_operands < 1) return;
            IVal *c = ii_val(ins->operands[0], ins);
            if (c->k == IV_INT && c->i == 0) {
                if (ins->aux.imm == 1) ii_fail(99, "TRUSTED ASSUMPTION VIOLATED", ins, "an `assume` or a contract believed without proof is false here");
                II_PROOF(ins, "an assumption the compiler established is false here");
            }
            return;
        }
        case IR_SHAPE: case IR_INIT: case IR_BORROW: case IR_BORROW_END: case IR_CONSUME: return;
        case IR_OPAQUE: II_UNSUP(ins, "an unmodelled construct (%s)", ins->aux.opaque.why ? ins->aux.opaque.why : "?");
        default: II_UNSUP(ins, "instruction %d", ins->op);
    }
    if (ins->result) ii_set(ins->result, &r);
}

// ── a call ──────────────────────────────────────────────────────────────────────────────
// Two `var` arguments of one call (checked mutable pointers) that name the same storage, one's
// path a prefix of the other's in one object: the exclusive borrow the analysis discharged (E087
// refuses it) does not hold, and the callee's facts, which model the two as distinct, are false by
// construction. The emitted C passes them as two restrict pointers (undefined behaviour), so the
// run stops here, as at a failed assert. A miss (a whole array decayed to its element 0 against
// another element) runs on, as before; no two arguments that do not overlap ever stop it.
// ★ THE RULE, NOT AN APPROXIMATION OF IT. Spec 11 makes two arguments that reach
// overlapping storage ill-formed when the callee WRITES through at least one of them. This
// compared `var` pointers with each other only, and by their path alone: `m(var foo, var foo)` to
// a callee that writes neither (legal, and accepted) stopped with PROOF FAILED, while a written
// `var v` beside a by-value `v` the callee reads, or a slice beside the array it views, ran on.
// Now every argument that carries storage (a pointer, a struct or array passed by reference, a
// slice) is compared with every other, when the callee writes at least one of the two: the write
// footprint the analysis uses (ii_param_writes_fn, set by the driver), else the parameter's type.
// Raw pointers may alias (spec 11) and are left out.
static uint64_t (*ii_param_writes_fn)(IrFunc *f, IrFunc *mod) = NULL;
// The storage an argument reaches: its object, its path, and the index range its last step covers.
static bool ii_arg_extent(const IVal *a, const IrType *t, int64_t *lo, int64_t *hi) {
    if (!t || (t->kind == IRT_PTR && t->is_raw)) return false;
    if ((a->k != IV_PTR && a->k != IV_SLICE) || !a->p.o || a->p.d < 1) return false;
    int64_t last = a->p.p[a->p.d - 1];
    *lo = last;
    *hi = a->k == IV_SLICE ? last + (a->len > 0 ? a->len : 0)
        : t->kind == IRT_ARRAY ? last + (t->array_len > 0 ? t->array_len : 1) : last + 1;
    return true;
}
static bool ii_args_overlap(const IVal *a, int64_t alo, int64_t ahi, const IVal *b, int64_t blo, int64_t bhi) {
    if (a->p.o != b->p.o) return false;
    int m = a->p.d < b->p.d ? a->p.d : b->p.d;
    for (int q = 0; q < m - 1; q++) if (a->p.p[q] != b->p.p[q]) return false;
    // At the shorter path's last step, a deeper path is one index inside the step it continues.
    if (a->p.d > m) { alo = a->p.p[m - 1]; ahi = alo + 1; }
    if (b->p.d > m) { blo = b->p.p[m - 1]; bhi = blo + 1; }
    return alo < bhi && blo < ahi && alo < ahi && blo < bhi;    // an empty slice reaches nothing
}
static void ii_var_alias(IrFunc *g, IVal *args, int na, IrInstr *ins) {
    uint64_t w = ii_param_writes_fn && ist && ist->mod ? ii_param_writes_fn(g, ist->mod) : ~0ull;
    const IrParam *pi = g->params;
    for (int i = 0; i < na && pi; i++, pi = pi->next) {
        const IrType *ti = pi->value ? pi->value->type : NULL;
        int64_t ilo, ihi;
        if (!ii_arg_extent(&args[i], ti, &ilo, &ihi)) continue;
        bool wi = i >= 64 ? true : ((w >> i) & 1u) != 0;
        if (!ii_param_writes_fn) wi = ti->kind == IRT_PTR && ti->ptr_mut;   // no footprint: the type
        const IrParam *pj = pi->next;
        for (int j = i + 1; j < na && pj; j++, pj = pj->next) {
            const IrType *tj = pj->value ? pj->value->type : NULL;
            int64_t jlo, jhi;
            if (!ii_arg_extent(&args[j], tj, &jlo, &jhi)) continue;
            bool wj = j >= 64 ? true : ((w >> j) & 1u) != 0;
            if (!ii_param_writes_fn) wj = tj->kind == IRT_PTR && tj->ptr_mut;
            if (!wi && !wj) continue;
            if (ii_args_overlap(&args[i], ilo, ihi, &args[j], jlo, jhi))
                II_PROOF(ins, "arguments %d and %d of one call reach the same storage and the callee writes "
                         "through %s: the exclusive borrow the analysis discharged does not hold",
                         i + 1, j + 1, wi && wj ? "both" : wi ? "the first" : "the second");
        }
    }
}
// Called at every block entry with the frame's values, when set: the analysis's invariant at
// that block must contain them (src/analysis/containment.h, `lain --interpret --check-invariants`).
// A hook rather than a call, so the semantics does not depend on the analysis it checks.
static void (*ii_on_block)(IrFunc *f, IrBlock *b, IVal *v, int nv) = NULL;
// Called before every instruction runs, and once more with `i` NULL before the block's
// terminator runs (`b->term`; a `return` has no instruction of its own, and its line is the
// terminator's). This is what a stepping debugger stops on: the call stack is `ii_frame` and its
// `up` links, and the frame's values are `v[0..nv)` by IrValue id. NULL by default: the cost is
// one test per instruction. It is also called while a module constant is evaluated at compile
// time (ir_interpret_call, static_eval.h), before `main` runs; `ist->who` is set then.
static void (*ii_on_instr)(IrFunc *f, IrBlock *b, IrInstr *i, IVal *v, int nv) = NULL;
// ── PE.12: a non-termination witness, run ─────────────────────────────────────────────────
// The finder proposes an input for a loop the judge refused; it is untrusted (a model of the loop's
// paths, which do not say what an unclaimed call returns). It is a WITNESS only if, run here, the
// loop's header in the witness's own frame comes back to a state it was in. The run is
// deterministic (a call to an extern ends it unconfirmed), so the same state runs the same laps
// again, forever. The state is serialized EXACTLY, never hashed: every value of the frame and every
// object reachable from them, each object numbered in the order the walk first meets it (so which
// values alias which is part of the state, and two isomorphic heaps are one state), a sum's payload
// included. Every object a later lap can read is reachable from the frame's values: no callee
// frame is live at the header, and module constants are read-only. An object reachable from none
// (an earlier lap's `var r = var i`, its alloca run again) is not state: walked, the frame's list
// of objects grew every lap and no state ever repeated. A value an earlier lap left in the frame
// is never read before it is defined again, so it can only delay a repeat, never fake one.
// A value lap_only.h finds only the loop's own counting reads (`n = n +% 1`, nothing in the loop depends on n)
// is left out: lap_only.h says why a repeat of the rest is a hang.
typedef struct { char *b; size_t n, cap; IObj **seen; int ns, cs; bool oom; } IwBuf;
static void iw_put(IwBuf *s, const void *p, size_t n) {
    if (s->oom) return;
    if (s->n + n > s->cap) {
        size_t c = s->cap ? 2 * s->cap : 256;
        while (c < s->n + n) c *= 2;
        char *x = realloc(s->b, c);
        if (!x) { s->oom = true; return; }
        s->b = x; s->cap = c;
    }
    memcpy(s->b + s->n, p, n); s->n += n;
}
static void iw_val(IwBuf *s, const IVal *v);
static void iw_obj(IwBuf *s, IObj *o) {
    int32_t ix = -1;
    for (int i = 0; o && i < s->ns && ix < 0; i++) if (s->seen[i] == o) ix = i;
    if (!o || ix >= 0) { iw_put(s, &ix, sizeof ix); return; }   // NULL (-1), or met before
    if (s->ns == s->cs) {
        int c = s->cs ? 2 * s->cs : 16;
        IObj **x = realloc(s->seen, sizeof *x * (size_t)c);
        if (!x) { s->oom = true; return; }
        s->seen = x; s->cs = c;
    }
    s->seen[s->ns] = o; ix = s->ns++;
    iw_put(s, &ix, sizeof ix);
    // what a write or a read may check: whether it lives, is read-only, is heap memory (read
    // unwritten: UB), raw, and the seal of an immutable binding's storage (written only by it)
    uint8_t flags = (uint8_t)(o->live | (o->ro << 1) | (o->heap << 2) | (o->raw << 3)); iw_put(s, &flags, 1);
    iw_put(s, &o->seal, sizeof o->seal);
    iw_val(s, &o->root);
}
static void iw_val(IwBuf *s, const IVal *v) {
    iw_put(s, &v->k, sizeof v->k);
    switch (v->k) {
        case IV_INT: iw_put(s, &v->i, sizeof v->i); break;
        case IV_FLT: iw_put(s, &v->f, sizeof v->f); break;
        case IV_PTR: case IV_SLICE: {
            iw_obj(s, v->p.o);
            iw_put(s, &v->p.d, sizeof v->p.d);
            for (int k = 0; k < v->p.d && k < IP_MAX; k++) iw_put(s, &v->p.p[k], sizeof v->p.p[k]);
            iw_put(s, &v->p.lo, sizeof v->p.lo); iw_put(s, &v->p.hi, sizeof v->p.hi);
            if (v->k == IV_SLICE) iw_put(s, &v->len, sizeof v->len);
            break;
        }
        case IV_AGG: case IV_SUM: {
            int n = v->k == IV_AGG ? v->n : (int)v->len;        // a sum: its tag, then its payload
            iw_put(s, &v->n, sizeof v->n);
            if (v->k == IV_SUM) iw_put(s, &v->len, sizeof v->len);
            for (int k = 0; v->e && k < n; k++) iw_val(s, &v->e[k]);
            break;
        }
        case IV_FUNC: iw_put(s, &v->fn, sizeof v->fn); break;
        default: break;                                          // uninitialised, unit: the kind says it
    }
}
static void iw_visit(IFrame *fr) {
    IwBuf s; memset(&s, 0, sizeof s);
    for (int i = 0; i < fr->nv; i++)
        if (!(i < ii_wit->nlap && ii_wit->lap[i])) iw_val(&s, &fr->v[i]);
    free(s.seen);
    if (s.oom) { free(s.b); ii_wit->status = 3; ii_stop(95); }                 // IW_STOPPED
    uint64_t h = 1469598103934665603ull;                     // a filter only: equal states are equal BYTES
    for (size_t i = 0; i < s.n; i++) { h ^= (unsigned char)s.b[i]; h *= 1099511628211ull; }
    for (int k = 0; k < ii_wit->laps; k++)
        if (ii_wit->shash[k] == h && ii_wit->slen[k] == s.n && !memcmp(ii_wit->snap[k], s.b, s.n)) {
            for (int q = 0; q < ii_wit->nkeys; q++) {            // IW_HANG: what each named cell holds
                int32_t id = ii_wit->keys[q];
                bool lap = id >= 0 && id < ii_wit->nlap && ii_wit->lap[id];   // changes: not reported as coming back
                const IVal *v = id >= 0 && id < fr->nv && !lap ? &fr->v[id] : NULL, *c = NULL;
                if (v && v->k == IV_INT) c = v;
                else if (v && v->k == IV_PTR && v->p.o && v->p.o->live && v->p.d == 1 && v->p.p[0] >= 0 &&
                         v->p.o->root.k == IV_AGG && v->p.p[0] < v->p.o->root.n) c = &v->p.o->root.e[v->p.p[0]];
                if (c && c->k == IV_INT) { ii_wit->kval[q] = c->i; ii_wit->kgot[q] = 1; }
            }
            iw_cyc.stem = k; iw_cyc.period = ii_wit->laps - k;
            free(s.b); ii_wit->status = 1; ii_stop(95);
        }
    if (ii_wit->laps == ii_wit->maxlaps) { free(s.b); ii_wit->status = 5; ii_stop(95); }   // IW_LAPS
    if (ii_wit->bytes + s.n > ((size_t)64 << 20)) { free(s.b); ii_wit->status = 3; ii_stop(95); }   // IW_STOPPED: 64 MB of states kept
    ii_wit->snap[ii_wit->laps] = s.b; ii_wit->slen[ii_wit->laps] = s.n; ii_wit->shash[ii_wit->laps] = h;
    ii_wit->bytes += s.n; ii_wit->laps++;
}
// PE.12 w5: a CALL made while a call with the same state is still running never returns. The state
// is the callee, the seal its caller opened (a binding's initialiser may write that storage:
// ii_open_seal), its arguments and every object they reach, numbered as iw_visit numbers them. A
// callee reads nothing else: no caller's frame but through those objects, no mutable global (module
// constants are read-only), and an extern call ends the run. So the inner call runs as the outer
// one did up to here, makes the same call again, and so on forever. Exact bytes, as iw_visit's.
static void iw_call_push(IrFunc *g, const IVal *args, int na, IrInstr *at) {
    IwBuf s; memset(&s, 0, sizeof s);
    iw_put(&s, &g, sizeof g); iw_put(&s, &ii_open_seal, sizeof ii_open_seal); iw_put(&s, &na, sizeof na);
    for (int k = 0; k < na; k++) iw_val(&s, &args[k]);
    free(s.seen);
    if (s.oom) { free(s.b); ii_wit->status = 3; ii_stop(95); }                 // IW_STOPPED
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < s.n; i++) { h ^= (unsigned char)s.b[i]; h *= 1099511628211ull; }
    for (int k = 0; k < ii_wit->ncs; k++)
        if (ii_wit->csf[k] == g && ii_wit->cshash[k] == h && ii_wit->cslen[k] == s.n && !memcmp(ii_wit->cs[k], s.b, s.n)) {
            memset(&iw_rep, 0, sizeof iw_rep);
            iw_rep.f = g; iw_rep.caller = ii_cur_f; iw_rep.at = at; iw_rep.n = na < 16 ? na : 16;
            for (int q = 0; q < iw_rep.n; q++) { iw_rep.isint[q] = args[q].k == IV_INT; iw_rep.arg[q] = args[q].i; }
            free(s.b); ii_wit->status = 1; ii_stop(95);                          // IW_HANG
        }
    if (ii_wit->csbytes + s.n > ((size_t)64 << 20)) { free(s.b); ii_wit->status = 3; ii_stop(95); }
    if (ii_wit->ncs == ii_wit->ccs) {
        int c = ii_wit->ccs ? 2 * ii_wit->ccs : 64;
        char **a = realloc(ii_wit->cs, sizeof *a * (size_t)c); if (a) ii_wit->cs = a;
        size_t *l = realloc(ii_wit->cslen, sizeof *l * (size_t)c); if (l) ii_wit->cslen = l;
        uint64_t *hh = realloc(ii_wit->cshash, sizeof *hh * (size_t)c); if (hh) ii_wit->cshash = hh;
        IrFunc **ff = realloc(ii_wit->csf, sizeof *ff * (size_t)c); if (ff) ii_wit->csf = ff;
        if (!a || !l || !hh || !ff) { free(s.b); ii_wit->status = 3; ii_stop(95); }
        ii_wit->ccs = c;
    }
    ii_wit->cs[ii_wit->ncs] = s.b; ii_wit->cslen[ii_wit->ncs] = s.n; ii_wit->cshash[ii_wit->ncs] = h;
    ii_wit->csf[ii_wit->ncs] = g; ii_wit->csbytes += s.n; ii_wit->ncs++;
}
static void iw_call_pop(void) {
    if (ii_wit->ncs <= 0) return;
    ii_wit->ncs--; ii_wit->csbytes -= ii_wit->cslen[ii_wit->ncs]; free(ii_wit->cs[ii_wit->ncs]);
}
// --check-contracts, a quantifier (contracts plan, phase 3): a FORALL is P for every k in its range,
// so its slice is run once per k with the QVAR's result set to k. Its lo and hi were computed
// before the QVAR (ir/ghost.h). The first k for which P is false is kept, and the contract that
// fails on it names it. Returns the FORALL, after which the block goes on.
static IrInstr *ii_forall(IrInstr *qv) {
    IrInstr *fa = qv->next;
    for (int depth = 0; fa; fa = fa->next) {
        if (fa->op == IR_QVAR) depth++;
        else if (fa->op == IR_FORALL) { if (depth == 0) break; depth--; }
    }
    if (!fa || fa->n_operands != 4) II_UNSUP(qv, "a qvar no forall binds");
    __int128 lo = iv_get(ii_val(fa->operands[1], fa), ii_ty(fa->operands[1]), fa);
    __int128 hi = iv_get(ii_val(fa->operands[2], fa), ii_ty(fa->operands[2]), fa);
    if (fa->aux.imm) hi += 1;                                      // `..=`
    if (hi - lo > ((__int128)1 << 24)) II_UNSUP(fa, "a forall over more than 2^24 values");
    bool all = true;
    for (__int128 k = lo; k < hi && all; k++) {
        IVal kv; iv_int(&kv, k);
        ii_set(qv->result, &kv);
        for (IrInstr *j = qv->next; j && j != fa; j = j->next) {
            if (++ist->steps > ist->budget) ii_fail(97, "STEP BUDGET EXHAUSTED", j, "%lld steps", ist->budget);
            if (j->op == IR_QVAR) { j = ii_forall(j); continue; }
            ii_exec(j);
        }
        if (iv_get(ii_val(fa->operands[3], fa), NULL, fa) == 0) { all = false; ii_forall_has_wit = true; ii_forall_wit = (long long)k; }
    }
    IVal r; iv_int(&r, all ? 1 : 0);
    ii_set(fa->result, &r);
    return fa;
}
static void ii_call(IrFunc *f, IVal *args, int nargs, IVal *ret, IrInstr *at) {
    { char here; uintptr_t h = (uintptr_t)&here;
      size_t used = ii_stack_base > h ? ii_stack_base - h : h - ii_stack_base;
      if (ii_stack_base && used > ii_stack_budget) {
          ii_depth_exhausted = true;
          ii_fail(97, "RECURSION TOO DEEP", at, "%d interpreted calls in progress; one more would "
                  "overflow lain's own stack", ii_depth);
      } }
    ii_depth++;
    IFrame fr; memset(&fr, 0, sizeof fr);
    fr.f = f; fr.nv = f->next_value_id > 0 ? f->next_value_id : 1; fr.up = ii_frame;
    IAlloc *saved_allocs = ii_frame_allocs; ii_frame_allocs = NULL;
    fr.v = ii_tmp(sizeof(IVal) * (size_t)fr.nv);
    IFrame *caller = ii_frame; ii_frame = &fr;
    IrFunc *caller_f = ii_cur_f; ii_cur_f = f;
    int k = 0;
    for (IrParam *p = f->params; p; p = p->next, k++) {
        if (k >= nargs) II_UNSUP(at, "a call with fewer arguments than parameters");
        if (p->value) iv_copy(&fr.v[p->value->id], &args[k], false);
    }
    IrBlock *b = f->entry, *prev = NULL;
    for (;;) {
        if (!b) II_UNSUP(at, "a function without an entry block");
        for (IrInstr *phi = b->phis; phi; phi = phi->next)
            for (IrPhiArg *pa = phi->phi_args; pa; pa = pa->next)
                if (pa->pred == prev) { ii_set(phi->result, ii_val(pa->value, phi)); break; }
        if (ii_on_block) ii_on_block(f, b, fr.v, fr.nv);
        if (ii_wit && f == ii_wit->f && b->id == ii_wit->header && ii_depth == 1) iw_visit(&fr);
        for (IrInstr *i = b->instrs; i; i = i->next) {
            // Ghost code (contracts, spec 12) is not part of the program's run: it computes over
            // exact integers and writes nothing, so skipping it changes no value and no step count.
            if (i->ghost && !ii_check_contracts) continue;
            if (++ist->steps > ist->budget) ii_fail(97, "STEP BUDGET EXHAUSTED", i, "%lld steps", ist->budget);
            if (ii_on_instr) ii_on_instr(f, b, i, fr.v, fr.nv);
            if (i->op == IR_QVAR) { i = ii_forall(i); continue; }      // ghost: --check-contracts only
            ii_exec(i);
        }
        if (ii_on_instr) ii_on_instr(f, b, NULL, fr.v, fr.nv);
        prev = b;
        IrTerm *t = &b->term;
        if (t->kind == IR_TERM_BR) { b = t->a; continue; }
        if (t->kind == IR_TERM_BR_COND) {
            __int128 c = iv_get(ii_val(t->cond, NULL), NULL, NULL);
            b = c ? t->a : t->b; continue;
        }
        if (t->kind == IR_TERM_SWITCH) {
            __int128 c = iv_get(ii_val(t->cond, NULL), ii_ty(t->cond), NULL);
            IrBlock *to = t->a;
            for (IrSwitchCase *sc = t->cases; sc; sc = sc->next) if (sc->key == (int64_t)c) { to = sc->target; break; }
            b = to; continue;
        }
        if (t->kind == IR_TERM_RET) {
            if (t->cond) {
                iv_copy(ret, ii_val(t->cond, NULL), false);
                IrInstr where; memset(&where, 0, sizeof where); where.line = t->line; where.col = t->col;
                ii_land(ret, t->cond->type, f->ret_type, &where);   // the result lands in the return type
            } else ret->k = IV_UNIT;
            break;
        }
        ii_fail(99, "PROOF FAILED", NULL, "control reached a point the compiler marked unreachable");
    }
    // The return value outlives this frame's temporaries: copy it into the caller's.
    IVal out; IAlloc *mine = ii_frame_allocs;
    ii_frame_allocs = saved_allocs;
    iv_copy(&out, ret, false); *ret = out;
    for (IObj *o = fr.objs; o; o = o->frame_next) {               // its storage is gone; the
        o->live = false; iv_free_owned(&o->root); o->root.n = 0;     // shell stays, so a dangling
    }                                                                // pointer is caught, not followed
    while (mine) { IAlloc *n = mine->next; free(mine->p); free(mine); mine = n; }
    ii_frame = caller; ii_cur_f = caller_f;
    ii_depth--;
}

// Run `main`. Returns the process status the emitted C program should also have.
static IrFunc *ii_prepare(IrFunc *mod) __attribute__((noinline));
static IrFunc *ii_prepare(IrFunc *mod) {
    // The layout model reads which structs C sees (an extern's signature pins its order).
    ir_iface_n = 0;
    for (IrFunc *f = mod; f; f = f->next) {
        if (!f->is_extern) continue;
        ir_iface_mark(f->ret_type, 0);
        for (IrParam *p = f->params; p; p = p->next) if (p->value) ir_iface_mark(p->value->type, 0);
    }
    IrFunc *m = NULL;
    for (IrFunc *f = mod; f; f = f->next)
        if (!f->is_extern && f->name && f->name->length == 4 && memcmp(f->name->name, "main", 4) == 0) m = f;
    return m;
}
static int ir_interpret_module(IrFunc *mod, const char *file) {
    static IState s; memset(&s, 0, sizeof s);
    s.mod = mod; s.file = file; s.budget = 200000000LL;
    const char *b = getenv("LAIN_INTERP_STEPS"); if (b) s.budget = atoll(b);
    ist = &s;
    { char base; ii_stack_enter((uintptr_t)&base); }
    IrFunc *volatile m = ii_prepare(mod);
    if (!m) { fprintf(stderr, "lain --interpret: no `main`\n"); return 98; }
    if (setjmp(s.stop)) { fflush(stdout); ist = NULL; return s.status; }
    IVal ret; memset(&ret, 0, sizeof ret);
    // `main(argc i32, argv **u8)` (I.153) runs as a program started with no arguments: argc 1,
    // argv[0] the source's path, argv[1] null.
    IVal args[2]; memset(args, 0, sizeof args); int nargs = 0;
    if (m->params && m->params->next) {
        const char *nm = file ? file : "lain"; int len = (int)strlen(nm);
        IObj *s0 = ii_new_obj(NULL, len + 1, "argv[0]"), *vec = ii_new_obj(NULL, 2, "argv");
        for (int k = 0; k <= len; k++) iv_int(&s0->root.e[k], k < len ? (unsigned char)nm[k] : 0);
        s0->ro = true;
        vec->root.e[0].k = IV_PTR; vec->root.e[0].p = ip_of(s0, 0);
        vec->root.e[1].k = IV_PTR; memset(&vec->root.e[1].p, 0, sizeof vec->root.e[1].p);
        iv_int(&args[0], 1);
        args[1].k = IV_PTR; args[1].p = ip_of(vec, 0);
        nargs = 2;
    }
    ii_call(m, nargs ? args : NULL, nargs, &ret, NULL);
    fflush(stdout);
    int status = 0;
    if (ret.k == IV_INT) status = (int)(ret.i & 0xff);
    ist = NULL;
    return status;
}

// Run one function on given arguments: a compile-time THUNK (DECIDE-W step 2,
// src/frontends/lain/static_eval.h). On success *out holds the value, deep-copied into storage
// that outlives the run, and 0 is returned; otherwise the failure status (99 a proof failed,
// 98 not modelled, 97 the step budget, 96 undefined behaviour), after printing why. The budget is
// a STEP count, not time, so a constant that builds on one machine builds on every machine; *used
// receives the steps taken, so a caller can spread one budget over several calls.
static int ir_interpret_call(IrFunc *f, IrFunc *mod, const char *file, IVal *args, int nargs,
                             IVal *out, long long budget, long long *used) {
    static IState s; memset(&s, 0, sizeof s);
    s.mod = mod; s.file = file; s.budget = budget;
    s.who = "compile-time evaluation"; s.budget_is_callers = true;
    ist = &s;
    { char base; ii_stack_enter((uintptr_t)&base); }
    (void)ii_prepare(mod);
    // A failure leaves by longjmp from inside a call, past every ii_call epilogue, so the frame
    // globals still name a frame on a stack that is gone. The next call (compile-time evaluation
    // runs many) then attached its objects to it: stack-use-after-return under ASan (found by the
    // soundness harness's memory shapes). Reset them as a normal return would.
    if (setjmp(s.stop)) { ist = NULL; ii_frame = NULL; ii_cur_f = NULL; ii_frame_allocs = NULL; ii_open_seal = 0;
                          *used = s.steps; return s.status ? s.status : 98; }
    IVal ret; memset(&ret, 0, sizeof ret);
    ii_call(f, args, nargs, &ret, NULL);
    iv_copy(out, &ret, true);
    ist = NULL;
    *used = s.steps;
    return 0;
}

// Run f on a proposed input and watch loop `header` (PE.12). An integer or bool parameter takes
// val[k] where given[k] (else 0); a parameter pointing at a struct, an array or an integer takes a
// fresh object, its integers 0; any other parameter, or a value its type does not hold, cannot be
// given (IW_ARGS). Nothing is printed: a failed check, a panic, an unmodelled operation and the
// step budget all end the run unconfirmed (IW_STOPPED), as do a call to an extern (IW_EXTERN) and
// more than `maxlaps` visits of the header without a repeat (IW_LAPS). IW_HANG only when a visit's
// state equals an earlier one's. The states kept are capped at 64 MB (IW_STOPPED past it).
// IW_FAILED (D.1): a check failed (iw_fail_at, the instruction; ii_why, what failed).
enum { IW_HANG = 1, IW_RETURNED, IW_STOPPED, IW_EXTERN, IW_LAPS, IW_ARGS, IW_FAILED };
static void iw_zero(IVal *v, const IrType *t) {
    if (!t) return;
    if (t->kind == IRT_INT || t->kind == IRT_BOOL) { iv_int(v, 0); return; }
    // D.1: a plain enumeration (every variant payload-less) starts at its first variant
    if (t->kind == IRT_SUM && t->n_fields > 0 && ir_layout_of((IrType *)t).all_empty) { memset(v, 0, sizeof *v); v->k = IV_SUM; v->n = 0; return; }
    if (t->kind == IRT_FLOAT) { memset(v, 0, sizeof *v); v->k = IV_FLT; return; }
    if ((t->kind == IRT_STRUCT || (t->kind == IRT_ARRAY && t->array_len >= 0)) && v->k == IV_AGG)
        for (int k = 0; v->e && k < v->n; k++) iw_zero(&v->e[k], t->kind == IRT_STRUCT ? t->fields[k] : t->elem);
}
// D.1: give the fields iw_fields names for parameter k to sv, a value of struct type st (zeroed
// by iw_zero first); false when one is not an integer or bool field or its type does not admit the
// value (its width, its refinement, its excluded value).
static bool iw_give_fields(IVal *sv, const IrType *st, int k) {
    for (int g = 0; g < iw_nfields; g++) {
        if (iw_fields[g].k != k || iw_fields[g].j < 0) continue;   // a slice's length, an array's fill: not fields
        int j = iw_fields[g].j;
        const IrType *ft = st && st->kind == IRT_STRUCT && j >= 0 && j < st->n_fields && st->fields ? st->fields[j] : NULL;
        __int128 x = iw_fields[g].v;
        if (!ft || sv->k != IV_AGG || !sv->e || j >= sv->n) return false;
        if (ft->kind == IRT_SUM) {                       // a plain enumeration: its variant's index
            if (ft->n_fields <= 0 || !ir_layout_of((IrType *)ft).all_empty || x < 0 || x >= ft->n_fields) return false;
            memset(&sv->e[j], 0, sizeof sv->e[j]); sv->e[j].k = IV_SUM; sv->e[j].n = (int32_t)x;
            continue;
        }
        if (ft->kind == IRT_BOOL ? (x != 0 && x != 1) : !it_admits(ft, x, NULL)) return false;
        iv_int(&sv->e[j], x);
    }
    return true;
}
// D.4: every integer element of parameter k's array or slice (e[0 .. n)) the value an iw_fields entry
// with j = -3 gives it; false when the element type does not admit it
static bool iw_fill_elems(IVal *e, int32_t n, const IrType *et, int k) {
    for (int g = 0; g < iw_nfields; g++) {
        if (iw_fields[g].k != k || iw_fields[g].j != -3) continue;
        __int128 x = iw_fields[g].v;
        if (!it_admits(et, x, NULL)) return false;
        for (int32_t q = 0; e && q < n; q++) iv_int(&e[q], x);
    }
    return true;
}
// At IW_HANG, kval[q] receives the bits the cell (or value) keys[q] holds in the repeated state, and
// kgot[q] 1, for an integer one; the rest 0.
static int ir_interpret_witness(IrFunc *f, IrFunc *mod, int32_t header, const __int128 *val, const uint8_t *given,
                                int nparam, long long budget, int maxlaps,
                                const int32_t *keys, int nkeys, uint64_t *kval, uint8_t *kgot) {
    static IState s; memset(&s, 0, sizeof s);
    s.mod = mod; s.file = "witness"; s.budget = budget;
    s.who = "a witness's run"; s.budget_is_callers = true;
    static IWit w; memset(&w, 0, sizeof w);                 // static: changed between setjmp and longjmp
    w.f = f; w.header = header; w.maxlaps = maxlaps; w.rec = header < 0;   // < 0: a recursion's run (w5)
    memset(&iw_rep, 0, sizeof iw_rep);
    memset(iw_tape.used, 0, sizeof iw_tape.used); iw_tape.stopped = NULL; iw_tape.steps = 0;
    iw_fail_at = NULL; iw_fail_check = false; iw_fail_line = iw_fail_col = 0;
    w.keys = keys; w.nkeys = keys ? nkeys : 0; w.kval = kval; w.kgot = kgot;
    for (int q = 0; q < w.nkeys; q++) { kval[q] = 0; kgot[q] = 0; }
    w.snap = calloc((size_t)(maxlaps > 0 ? maxlaps : 1), sizeof *w.snap);
    w.slen = calloc((size_t)(maxlaps > 0 ? maxlaps : 1), sizeof *w.slen);
    w.shash = calloc((size_t)(maxlaps > 0 ? maxlaps : 1), sizeof *w.shash);
    static int na; na = 0;                                    // static: read after a longjmp
    for (IrParam *p = f->params; p; p = p->next) na++;
    IVal *args = calloc((size_t)(na ? na : 1), sizeof *args);
    IObj **made = calloc((size_t)(na ? na : 1), sizeof *made);   // the arguments' objects: no frame frees them
    static uint8_t *byval; byval = calloc((size_t)(na ? na : 1), 1);   // D.1: args[k] owns its tree (static: read after a longjmp)
    int32_t nlap = f->next_value_id > 0 ? f->next_value_id : 1;
    uint8_t *lap = calloc((size_t)nlap, 1);
    if (!w.snap || !w.slen || !w.shash || !args || !made || !lap || !byval) { free(w.snap); free(w.slen); free(w.shash); free(args); free(made); free(lap); free(byval); return IW_STOPPED; }
    const IrBlock *hb = NULL;
    for (const IrBlock *b = f->blocks; b && !hb; b = b->next) if (b->id == header) hb = b;
    if (ir_lap_only(f, hb, lap)) { w.lap = lap; w.nlap = nlap; }
    if (hb) { iw_mark_dead(f, hb, lap, nlap); w.lap = lap; w.nlap = nlap; }
    bool quiet = ii_quiet; ii_quiet = true;
    ist = &s;
    { char base; ii_stack_enter((uintptr_t)&base); }
    (void)ii_prepare(mod);
    volatile int r = IW_ARGS;
    if (setjmp(s.stop)) {                                    // as ir_interpret_call: the frames are gone
        ii_frame = NULL; ii_cur_f = NULL; ii_frame_allocs = NULL; ii_open_seal = 0;
        r = w.status ? w.status : iw_fail_check && iw_fail_at ? IW_FAILED : IW_STOPPED;
        goto out;
    }
    {
        int k = 0;
        for (IrParam *p = f->params; p; p = p->next, k++) {
            const IrType *ty = p->value ? p->value->type : NULL;
            if (ty && (ty->kind == IRT_INT || ty->kind == IRT_BOOL)) {
                __int128 x = k < nparam && given && given[k] ? val[k] : 0;
                if (!it_fits(x, ty)) goto out;               // IW_ARGS
                iv_int(&args[k], x);
                continue;
            }
            if (ty && ty->kind == IRT_PTR && ty->elem && ty->elem->kind == IRT_ARRAY && ty->elem->array_len >= 0 && ty->elem->elem) {
                // a `var` array: its storage, array_len elements as a frame's (D.4), filled
                const IrType *at = ty->elem;
                IObj *o = ii_new_obj(at->elem, at->array_len > 0 ? at->array_len : 1, "a witness's argument");
                made[k] = o;
                for (int32_t e = 0; e < o->root.n; e++) iw_zero(&o->root.e[e], at->elem);
                if (!iw_fill_elems(o->root.e, at->array_len < o->root.n ? (int32_t)at->array_len : o->root.n, at->elem, k)) goto out;   // IW_ARGS
                args[k].k = IV_PTR; args[k].p = ip_of(o, 0);
                continue;
            }
            if (ty && ty->kind == IRT_PTR && ty->elem &&
                (ty->elem->kind == IRT_STRUCT || ty->elem->kind == IRT_INT || ty->elem->kind == IRT_BOOL)) {
                IObj *o = ii_new_obj(ty->elem, 1, "a witness's argument");
                made[k] = o;
                iw_zero(&o->root.e[0], ty->elem);
                if (!iw_give_fields(&o->root.e[0], ty->elem, k)) goto out;   // IW_ARGS (D.1)
                args[k].k = IV_PTR; args[k].p = ip_of(o, 0);
                continue;
            }
            if (ty && ty->kind == IRT_SUM && ty->n_fields > 0 && ir_layout_of((IrType *)ty).all_empty) {   // D.1: a plain enumeration
                __int128 x = k < nparam && given && given[k] ? val[k] : 0;
                if (x < 0 || x >= ty->n_fields) goto out;     // IW_ARGS
                memset(&args[k], 0, sizeof args[k]); args[k].k = IV_SUM; args[k].n = (int32_t)x;
                continue;
            }
            if (ty && ty->kind == IRT_SLICE && ty->elem) {      // D.1: a slice of the given length, its integers 0
                int64_t L = 0;
                for (int g = 0; g < iw_nfields; g++) if (iw_fields[g].k == k && iw_fields[g].j == -2) L = (int64_t)iw_fields[g].v;
                if (L < 0 || L > 64) goto out;                 // IW_ARGS
                int32_t cnt = (int32_t)L + (ty->sentinel ? 1 : 0);   // a sentinel slice's 0 after its last element
                if (cnt < 1) cnt = 1;
                IObj *o = ii_new_obj(ty->elem, cnt, "a witness's argument");
                made[k] = o;
                for (int32_t e = 0; e < cnt && e < o->root.n; e++) iw_zero(&o->root.e[e], ty->elem);
                if (!iw_fill_elems(o->root.e, (int32_t)L < o->root.n ? (int32_t)L : o->root.n, ty->elem, k)) goto out;   // IW_ARGS (D.4)
                args[k].k = IV_SLICE; args[k].p = ip_of(o, 0); args[k].p.hi = (int32_t)L; args[k].len = L;
                continue;
            }
            if (ty && ty->kind == IRT_ARRAY && ty->array_len >= 0) {   // D.1: a fixed array is passed as its storage
                IObj *o = ii_new_obj(ty->elem, ty->array_len > 0 ? ty->array_len : 1, "a witness's argument");
                made[k] = o;
                for (int32_t e = 0; e < o->root.n; e++) iw_zero(&o->root.e[e], ty->elem);
                if (!iw_fill_elems(o->root.e, ty->array_len < o->root.n ? (int32_t)ty->array_len : o->root.n, ty->elem, k)) goto out;   // IW_ARGS (D.4)
                args[k].k = IV_PTR; args[k].p = ip_of(o, 0);
                continue;
            }
            if (ty && ty->kind == IRT_STRUCT && !ir_struct_layout(ty).packed) {
                iv_shape(&args[k], (IrType *)ty, true);      // D.1: a struct by value, its integers 0
                byval[k] = 1;
                iw_zero(&args[k], ty);
                if (!iw_give_fields(&args[k], ty, k)) goto out;
                continue;
            }
            goto out;                                        // IW_ARGS: a parameter the witness cannot give
        }
        ii_wit = &w;
        IVal ret; memset(&ret, 0, sizeof ret);
        if (w.rec) iw_call_push(f, args, na, NULL);        // the run's own call is the outermost one
        ii_call(f, args, na, &ret, NULL);
        r = IW_RETURNED;
    }
out:
    ii_wit = NULL; ii_quiet = quiet; ist = NULL;
    for (int i = 0; i < w.laps; i++) free(w.snap[i]);
    for (int i = 0; i < w.ncs; i++) free(w.cs[i]);
    free(w.cs); free(w.cslen); free(w.cshash); free(w.csf);
    iw_tape.steps = s.steps;
    for (int i = 0; i < na; i++) if (made[i]) { iv_free_owned(&made[i]->root); free(made[i]); }
    for (int i = 0; i < na; i++) if (byval[i]) iv_free_owned(&args[i]);
    free(w.snap); free(w.slen); free(w.shash); free(args); free(made); free(lap); free(byval);
    return r;
}
// PE.12 w6: ir_interpret_witness, and when an extern a tape can stand for stops the run, again with
// that extern returning 0, 1, -1, then 2 every time (two externs at most, each tried under the
// other's values). Every run's steps come out of *left, the caller's allowance for this loop or
// recursion; per is one run's budget. After an IW_HANG, iw_tape holds the tape it rests on.
static int iw_taped(IrFunc *f, IrFunc *mod, int32_t header, const __int128 *val, const uint8_t *given, int nparam,
                    long long per, int maxlaps, const int32_t *keys, int nkeys, uint64_t *kval, uint8_t *kgot, long long *left) {
    if (*left <= 0) return IW_STOPPED;
    int r = ir_interpret_witness(f, mod, header, val, given, nparam, per < *left ? per : *left, maxlaps, keys, nkeys, kval, kgot);
    *left -= iw_tape.steps > 0 ? iw_tape.steps : 1;
    IrFunc *e = iw_tape.stopped;
    if (r != IW_EXTERN || !iw_tape_ok(e) || iw_tape.n >= 2) return r;
    for (int q = 0; q < iw_tape.n; q++) if (iw_tape.fn[q] == e) return r;   // on the tape already
    static const int64_t tv[] = { 0, 1, -1, 2 };
    int k = iw_tape.n++;
    for (int q = 0; q < 4 && *left > 0; q++) {
        if (!iw_tape_fits(e->ret_type, tv[q])) continue;
        iw_tape.fn[k] = e; iw_tape.v[k] = (uint64_t)tv[q];
        r = iw_taped(f, mod, header, val, given, nparam, per, maxlaps, keys, nkeys, kval, kgot, left);
        if (r == IW_HANG) return r;
    }
    iw_tape.n = k;
    return r;
}
static int ir_interpret_witness_taped(IrFunc *f, IrFunc *mod, int32_t header, const __int128 *val, const uint8_t *given,
                                      int nparam, long long per, int maxlaps, const int32_t *keys, int nkeys,
                                      uint64_t *kval, uint8_t *kgot, long long *left) {
    iw_tape.n = 0;
    return iw_taped(f, mod, header, val, given, nparam, per, maxlaps, keys, nkeys, kval, kgot, left);
}

#endif // LAIN_IR_INTERP_H
