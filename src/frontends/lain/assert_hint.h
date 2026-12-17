// assert_hint.h — contracts plan 2.5: an `assert` inside a loop that is not proved, and would be
// as the loop's `invariant`.
//
// An `assert` is proved from what is known where it stands, and inside a loop that is only what
// the analysis infers about the loop. An `invariant` is a fact at every test of the loop, owed
// where the loop is entered and at the end of every way back (spec 9, Loop invariants). A
// condition that holds at every test and is not inferred is the common reason an assert in a loop
// is refused, and the fix is to state it.
//
// Two levels. Every refused assert inside a loop gets a note naming the loop (report.h asks
// ah_assert_loop). With --try-invariants, each one (eight at most) is TRIED: the compiler runs
// again on the program with the assert's condition added to the innermost loop's invariants
// (--try-invariants=L:C:N), and says what that run found: proved, false on entry, not kept, or
// proved without proving the assert. The run is a new process (`system`, C99), not a second pass
// in this one: the analyses keep state in globals, and the invariant must pass sema's contract
// rules (E141, E142) like one the programmer wrote, which a fresh run from the source gives. It
// costs a compile per assert, as much as the user's own next try would, so it is asked for, not
// default. A hint changes nothing the compiler decides: the program is refused either way.
#ifndef LAIN_ASSERT_HINT_H
#define LAIN_ASSERT_HINT_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include "ast.h"
#include "ast_clone.h"

// The innermost loop around the `assert` whose statement is at (line, col), within `body`.
static bool ah_find(StmtList *body, isize line, isize col, Stmt *loop, Stmt **out_assert, Stmt **out_loop) {
    for (StmtList *l = body; l; l = l->next) {
        Stmt *s = l->stmt;
        if (!s) continue;
        switch (s->kind) {
            case STMT_ASSERT:
                if (!s->as.assert_stmt.is_assume && s->line == line && s->col == col) {
                    *out_assert = s; *out_loop = loop; return true;
                }
                break;
            case STMT_IF:
                if (ah_find(s->as.if_stmt.then_body, line, col, loop, out_assert, out_loop) ||
                    ah_find(s->as.if_stmt.else_branch, line, col, loop, out_assert, out_loop)) return true;
                break;
            case STMT_COMPTIME_IF:
                if (ah_find(s->as.comptime_if_stmt.then_body, line, col, loop, out_assert, out_loop) ||
                    ah_find(s->as.comptime_if_stmt.else_branch, line, col, loop, out_assert, out_loop)) return true;
                break;
            case STMT_FOR:
                if (ah_find(s->as.for_stmt.body, line, col, s, out_assert, out_loop)) return true;
                break;
            case STMT_WHILE:
                if (ah_find(s->as.while_stmt.body, line, col, s, out_assert, out_loop)) return true;
                break;
            case STMT_UNSAFE:
                if (ah_find(s->as.unsafe_stmt.body, line, col, loop, out_assert, out_loop)) return true;
                break;
            case STMT_MATCH:
                for (StmtMatchCase *mc = s->as.match_stmt.cases; mc; mc = mc->next)
                    if (ah_find(mc->body, line, col, loop, out_assert, out_loop)) return true;
                break;
            case STMT_DEFER:
                if (s->as.defer_stmt.stmt) {
                    StmtList one = { s->as.defer_stmt.stmt, NULL };
                    if (ah_find(&one, line, col, loop, out_assert, out_loop)) return true;
                }
                break;
            default: break;
        }
    }
    return false;
}

// The assert at (line, col) in a function the main file defines, and its innermost loop (NULL
// when it is in none). A generic function is found as written; its instances are its clones.
static bool ah_lookup(DeclList *program, const char *modname, isize line, isize col,
                      Stmt **out_assert, Stmt **out_loop) {
    for (DeclList *dl = program; dl; dl = dl->next) {
        Decl *d = dl->decl;
        if (!d || d->kind != DECL_FUNCTION || !d->as.function_decl.body) continue;
        if (d->defining_module && modname && strcmp(d->defining_module, modname) != 0) continue;
        *out_assert = NULL; *out_loop = NULL;
        if (ah_find(d->as.function_decl.body, line, col, NULL, out_assert, out_loop)) return true;
    }
    return false;
}

// ── this run: the asserts report.h refused, by position ──────────────────────────────────────
#define AH_MAX 8
static DeclList   *ah_program = NULL;
static const char *ah_modname = NULL;
static isize       ah_fail[AH_MAX][2];
static int         ah_nfail = 0;

// report.h's question for an E012 at (line, col) in the main file (ir_diag_assert_loop): -1 when
// it is not an `assert`, 0 when it is one in no loop, else the line of its innermost loop. An
// assert in a loop is remembered, for --try-invariants.
static isize ah_assert_loop(isize line, isize col) {
    Stmt *a, *lp;
    if (!ah_program || !ah_lookup(ah_program, ah_modname, line, col, &a, &lp)) return -1;
    if (!lp) return 0;
    bool seen = false;
    for (int i = 0; i < ah_nfail; i++) if (ah_fail[i][0] == line && ah_fail[i][1] == col) seen = true;
    if (!seen && ah_nfail < AH_MAX) { ah_fail[ah_nfail][0] = line; ah_fail[ah_nfail][1] = col; ah_nfail++; }
    return lp->line > 0 ? lp->line : 1;
}

// ── the run that tries one assert (--try-invariants=L:C:N) ───────────────────────────────────
// Adds the assert's condition, cloned with its position, to its loop's invariants, and watches
// both positions (report.h). False when L:C is not an assert inside a loop.
static bool ah_inject(DeclList *program, const char *modname, const char *spec, Arena *arena,
                      long *n_parent) {
    long L = 0, C = 0, N = 0;
    if (sscanf(spec, "%ld:%ld:%ld", &L, &C, &N) != 3 || L <= 0 || C <= 0 || N <= 0) return false;
    Stmt *a, *lp;
    if (!ah_lookup(program, modname, (isize)L, (isize)C, &a, &lp) || !lp) return false;
    Expr *cond = clone_expr(arena, a->as.assert_stmt.cond);
    if (!cond) return false;
    ExprList *node = arena_push_aligned(arena, ExprList);
    node->expr = cond; node->next = NULL; node->name = NULL; node->order = 0;
    ExprList **tail = lp->kind == STMT_WHILE ? &lp->as.while_stmt.invariants : &lp->as.for_stmt.invariants;
    while (*tail) tail = &(*tail)->next;
    *tail = node;
    ir_diag_watch[0] = a->line;    ir_diag_watch[1] = a->col;      // the assert (E012)
    ir_diag_watch[2] = cond->line; ir_diag_watch[3] = cond->col;   // the invariant (E146, E147, E148)
    *n_parent = N;
    return true;
}

// That run's answer, as its exit status. 0: the invariant and the assert are both proved, and the
// run found less than the one that asked (N); 5, 6, 8: the invariant is not true on entry (E146),
// not kept (E147), not well-defined (E148); 7: the invariant is proved and the assert is not;
// 3: anything else.
static int ah_verdict(int found, long n_parent) {
    int inv = ir_diag_watch_code[1], as = ir_diag_watch_code[0];
    if (inv == 146) return 5;
    if (inv == 147) return 6;
    if (inv == 148) return 8;
    if (inv) return 3;
    if (as) return 7;
    return found < n_parent ? 0 : 3;
}

// ── the asking run: one run per remembered assert ────────────────────────────────────────────
static bool ah_quote(char *buf, size_t cap, size_t *len, const char *s) {
    if (*len + 1 >= cap) return false;
    buf[(*len)++] = '\'';
    for (; *s; s++) {
        bool q = *s == '\'';
        size_t pl = q ? 4 : 1;
        if (*len + pl + 2 >= cap) return false;
        if (q) { memcpy(buf + *len, "'\\''", 4); *len += 4; } else buf[(*len)++] = *s;
    }
    buf[(*len)++] = '\'';
    buf[*len] = '\0';
    return true;
}

// The flags the run passes on: those that decide what is proved (-o, --target=, --judge=, --wide)
// and the source. A flag that writes a file, runs the program, or prints a dump is left out.
static bool ah_drop_arg(const char *a, bool *takes_next) {
    static const char *with_arg[] = { "--emit-certificate", "--check-certificate", "--certificate-roundtrip" };
    static const char *alone[] = { "--interpret", "--check-contracts", "--check-invariants", "--check-erasure",
                                   "--try-invariants", "--dump-ast", "--dump-niche", "--dump-effects",
                                   "--dump-octagon", "--dump-measures" };
    *takes_next = false;
    for (size_t k = 0; k < sizeof with_arg / sizeof *with_arg; k++)
        if (!strcmp(a, with_arg[k])) { *takes_next = true; return true; }
    for (size_t k = 0; k < sizeof alone / sizeof *alone; k++) if (!strcmp(a, alone[k])) return true;
    return false;
}

// `cd` to where this compiler was started, so the arguments mean what they meant (main changes
// directory to the source's), and every argument single-quoted for the shell.
static void ah_try_all(int argc, char **argv, const char *start_cwd, int found) {
    if (!start_cwd || !start_cwd[0]) return;
    for (int k = 0; k < ah_nfail; k++) {
        Stmt *a, *lp;
        if (!ah_lookup(ah_program, ah_modname, ah_fail[k][0], ah_fail[k][1], &a, &lp) || !lp) continue;
        static char cmd[16384];
        size_t len = (size_t)snprintf(cmd, sizeof cmd, "cd ");
        bool ok = ah_quote(cmd, sizeof cmd, &len, start_cwd) && len + 4 < sizeof cmd;
        if (ok) { memcpy(cmd + len, " && ", 5); len += 4; }
        for (int i = 0; ok && i < argc; i++) {
            bool next = false;
            if (i > 0 && ah_drop_arg(argv[i], &next)) { if (next) i++; continue; }
            if (len + 2 >= sizeof cmd) { ok = false; break; }
            if (i > 0) { cmd[len++] = ' '; cmd[len] = '\0'; }
            ok = ah_quote(cmd, sizeof cmd, &len, argv[i]);
        }
        int w = ok ? snprintf(cmd + len, sizeof cmd - len, " --try-invariants=%ld:%ld:%d > /dev/null 2>&1",
                              (long)a->line, (long)a->col, found) : -1;
        if (w < 0 || (size_t)w >= sizeof cmd - len) continue;
        fflush(stdout); fflush(stderr);
        int st = system(cmd);
        int rc = st != -1 && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        long L = (long)a->line, C = (long)a->col, N = (long)lp->line;
        switch (rc) {
            case 0: fprintf(stderr, "note: Ln %ld, Col %ld: as an `invariant` of the loop at Ln %ld this condition is proved,"
                                    " and the assert with it\n", L, C, N); break;
            case 5: fprintf(stderr, "note: Ln %ld, Col %ld: as an `invariant` of the loop at Ln %ld this condition is not"
                                    " provably true where the loop is entered (E146)\n", L, C, N); break;
            case 6: fprintf(stderr, "note: Ln %ld, Col %ld: as an `invariant` of the loop at Ln %ld this condition is not"
                                    " provably kept by the loop (E147)\n", L, C, N); break;
            case 7: fprintf(stderr, "note: Ln %ld, Col %ld: as an `invariant` of the loop at Ln %ld this condition is proved,"
                                    " and the assert still is not: something between the loop's test and the assert"
                                    " may change it\n", L, C, N); break;
            case 8: fprintf(stderr, "note: Ln %ld, Col %ld: as an `invariant` of the loop at Ln %ld this condition is not"
                                    " well-defined: an index it reads is not provably in bounds there (E148)\n", L, C, N); break;
            case 1: fprintf(stderr, "note: Ln %ld, Col %ld: this condition cannot be an `invariant` of the loop at Ln %ld:"
                                    " it is not a contract over names visible at the loop (the try was refused before"
                                    " its analyses)\n", L, C, N); break;
            default: fprintf(stderr, "note: Ln %ld, Col %ld: trying this condition as an `invariant` of the loop at Ln %ld"
                                     " gave no answer\n", L, C, N); break;
        }
    }
}

#endif /* LAIN_ASSERT_HINT_H */
