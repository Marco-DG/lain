#ifndef LAIN_IR_REPORT_H
#define LAIN_IR_REPORT_H
// report.h — render the sovereign IR analyses' findings as user-facing diagnostics.
//
// Stage 3.5's split needs one thing the differential harnesses never did: MESSAGES. A gate
// compares verdicts, so it never noticed that every finding pointed at line 0 and named a
// slot number rather than anything a person could act on. An engine that cannot say WHERE
// and WHAT is not one a user can run, whatever it can prove.
//
// The codes are the same E-numbers the old engine uses, so a program's diagnosis does not
// change identity when the authority behind it does.
#include "../ir/ir.h"
#include "linearity.h"
#include "borrow.h"
#include "definite_init.h"
#include "vra.h"
#include "effects.h"
#include <stdio.h>

// The front end's source-line printer, set by the driver for a function in the file whose text it
// holds: it prints the `-->` line, the source line and a caret. Front-end errors always showed the
// line and the analyses' never did, so E130 had an excerpt and E085 beside it did not. NULL (a
// function from an imported module, or a tool without a front end) keeps the bare `-->` line.
static void (*ir_diag_excerpt)(isize line, isize col) = NULL;
// ...and a test on E011's path, its line and a caret saying what it decided (sema.h)
static void (*ir_diag_mark)(isize line, isize col, const char *label, int w, bool show_line) = NULL;

// The function being reported, for a finding that has no position (I.68): `[E086] Error:` with no
// place at all was printed for `func f(a i32) i8 { return a }`, and the gate that requires every
// coded error to be placed grepped for a LITERAL code, while this helper passes the code as a
// format argument, so no rule saw it. With no line it now names the function, as ir_diag_locus
// does for the emitter's errors.
static const IrFunc *ir_diag_fn = NULL;
// --try-invariants=L:C:N (frontends/lain/assert_hint.h): the run that tries an assert as its loop's
// invariant watches two positions, the assert's and its condition's (the invariant's), and keeps
// the code of a finding at each: E012 at the first, E146, E147 or E148 at the second.
static isize ir_diag_watch[4] = { 0, 0, 0, 0 };
static int   ir_diag_watch_code[2] = { 0, 0 };
// Is the E012 at (line, col) an `assert`? -1 no; 0 yes, in no loop; otherwise the line of the
// innermost loop around it. Asked only for a function of the main file (main.c).
static isize (*ir_diag_assert_loop)(isize line, isize col) = NULL;
// That assert's note, held until the finding's own lines are out (the judge adds its reason after
// ir_report_check returns): printed when the next finding starts, or when the function's end.
static isize ir_diag_note_loop = 0;
static void ir_diag_flush_note(void) {
    if (ir_diag_note_loop > 0)
        fprintf(stderr, "       inside a loop an assert is proved only from what is inferred about the loop; if it\n"
                        "       holds at every test of the loop (Ln %lld), state that as `invariant` there, which is\n"
                        "       owed on entry and on each way back and is a fact in the body (--try-invariants tries it)\n",
                (long long)ir_diag_note_loop);
    ir_diag_note_loop = 0;
}
static void ir_diag(const char *file, isize line, isize col, const char *code, const char *msg) {
    if (ir_diag_fn && ir_diag_fn->src_file) file = ir_diag_fn->src_file;   // an imported module (I.98)
    for (int w = 0; w < 2; w++)
        if (line && line == ir_diag_watch[2*w] && col == ir_diag_watch[2*w + 1] && !ir_diag_watch_code[w]) {
            int v = 0;
            for (const char *q = code + 1; *q >= '0' && *q <= '9'; q++) v = v * 10 + (*q - '0');
            ir_diag_watch_code[w] = v ? v : 1;
        }
    fprintf(stderr, "[%s] Error", code);
    ir_diag_locus(line, col, ir_diag_fn);
    fprintf(stderr, ": %s\n", msg);
    if (line && ir_diag_excerpt) ir_diag_excerpt(line, col);
    else if (file && line) fprintf(stderr, "  --> %s:%lld:%lld\n", file, (long long)line, (long long)col);
}

// One unproved check, as its diagnostic: the code, the message, and the notes. `V` is VRA's analysis
// of the function, for the source names of a loop's witness (I.165, I.200), under the judge too, whose
// records take VRA's words where VRA checks the same place (jau_vra_twin); NULL when VRA did not run.
// 1 when printed.
static int ir_report_check(const char *file, Vra *V, VraCheck *c) {
    int n = 0;
    ir_diag_flush_note();
    switch (c->kind) {
        case VRA_BOUNDS:
            ir_diag(file, c->line, c->col, "E085",
                    c->has_len ? "index is not provably within bounds"
                               : "index is not provably within bounds (no length is known here)");
            n++; break;
        case VRA_OVERFLOW:
            if (c->accum) {
                // B1 computed all of this in order to fail. Saying only "not provably free
                // of overflow" leaves the user to guess which of three things to change,
                // on a loop they wrote in the obvious way.
                ir_diag(file, c->line, c->col, "E086",
                        "this running total can overflow the type it is stored in");
                fprintf(stderr, "       it starts in [%lld, %lld] and each iteration adds "
                                "between %lld and %lld\n",
                        (long long)c->accum_s0lo, (long long)c->accum_s0hi,
                        (long long)c->accum_dlo, (long long)c->accum_dhi);
                // accum_T: -1 when the range analysis found no bound on the trip count, which
                // is its search's result, not the program's ("the loop has no bounded trip
                // count" was false of `while i < n and i < a.len`, and of a loop the judge
                // shows to end); -2 when another proof shows the loop ends: no count to give
                if (c->accum_T == -1)
                    fprintf(stderr, "       and no bound on the loop's trip count was found, so "
                                    "none was found on the total\n");
                else if (c->accum_T >= 0)
                    fprintf(stderr, "       over up to %lld iterations\n",
                            (long long)c->accum_T);
                fprintf(stderr,
                    "       a tighter bound on any ONE of the three may prove this:\n"
                    "         the count    a length with a refinement, e.g. "
                    "`f(a i32[n], n usize < 4096)`\n"
                    "         the element  a narrower element type, or a refinement on it\n"
                    "         the total    a wider accumulator, widening the addend too\n"
                    "       or say which arithmetic you meant: `+%%` wraps, `+|` saturates\n");
            } else if (c->shift == 1) {
                ir_diag(file, c->line, c->col, "E086",
                        "shift amount is not provably within the operand's width (valid 0..width-1)");
            } else if (c->shift == 3) {
                ir_diag(file, c->line, c->col, "E086",
                        "signed division may overflow — TYPE_MIN / -1 is undefined at this width; "
                        "prove the dividend is not TYPE_MIN or the divisor is not -1, or say what "
                        "you mean: `/%` wraps (MIN), `/|` saturates (MAX)");
            } else if (c->shift == 5) {
                ir_diag(file, c->line, c->col, "E086",
                        "the quotient TYPE_MIN / -1 does not fit here (a divisor that is not 0 "
                        "may still be -1); prove the dividend is not TYPE_MIN or the divisor is "
                        "not -1 (e.g. `b > 0`), or say what you mean: `/%` wraps (MIN), `/|` "
                        "saturates (MAX)");
            } else if (c->shift == 4) {
                ir_diag(file, c->line, c->col, "E086",
                        "unsigned left shift may lose bits — the result may not fit the left "
                        "operand's type; prove it fits, or say you mean to discard them: `<<%` wraps");
            } else if (c->shift == 6) {
                ir_diag(file, c->line, c->col, "E086",
                        "this float is not provably a number whose integral part fits the "
                        "integer type, and converting any other float is undefined");
                fprintf(stderr,
                    "       a float's range is read from a constant or from comparisons that "
                    "guard it, e.g. `if x >= 0.0 and x < 256.0`\n"
                    "       or say what you mean: `as|` clamps (a NaN becomes 0), `as?` takes "
                    "its `else` arm\n");
            } else if (c->shift == 2) {
                ir_diag(file, c->line, c->col, "E086",
                        "signed left shift may overflow — a bit can reach the sign (`1 << 31` on an i32 is UB)");
            } else if (c->refine) {
                char msg[200], top[24];       // no upper end given: the width's, which an int64 does not hold
                if (c->ref_open) snprintf(top, sizeof top, "%llu", (unsigned long long)UINT64_MAX);
                else snprintf(top, sizeof top, "%lld", (long long)c->ref_hi);
                if (c->refine == 2)
                    snprintf(msg, sizeof msg, "this value is not provably different from %lld, "
                             "which the refined type it lands in excludes", (long long)c->ref_ne);
                else
                    snprintf(msg, sizeof msg, "this value is not provably within [%lld, %s]%s, "
                             "the refinement of the type it lands in", (long long)c->ref_lo, top,
                             c->refine == 3 ? " (and not the excluded value)" : "");
                ir_diag(file, c->line, c->col, "E086", msg);
            } else if (c->narrow) {
                // The target's range from its width: a u64's top is 2^64 - 1, which the
                // analysis's int64_t bounds cannot hold and must not print as INT64_MAX. No
                // type name: the IR's u64 may be the source's usize.
                char rng[64], msg[240];
                int nb = c->nar_bits < 1 ? 1 : c->nar_bits > 64 ? 64 : c->nar_bits;
                if (c->nar_signed)
                    snprintf(rng, sizeof rng, "[%lld, %lld]",
                             nb == 64 ? (long long)INT64_MIN : -(1LL << (nb - 1)),
                             nb == 64 ? (long long)INT64_MAX : (1LL << (nb - 1)) - 1);
                else
                    snprintf(rng, sizeof rng, "[0, %llu]",
                             nb == 64 ? (unsigned long long)UINT64_MAX : (1ULL << nb) - 1);
                if (c->narrow == 1)
                    snprintf(msg, sizeof msg, "this `as` may lose the value: it is not provably "
                             "within %s, the range of its target type; `as%%` wraps, `as|` "
                             "clamps", rng);
                else
                    snprintf(msg, sizeof msg, "this value is not provably within %s, the range "
                             "of the type it lands in", rng);
                ir_diag(file, c->line, c->col, "E086", msg);
            } else {
                ir_diag(file, c->line, c->col, "E086",
                        "arithmetic is not provably free of overflow");
            }
            n++; break;
        case VRA_DIVZERO:
            if (c->bitcount)
                ir_diag(file, c->line, c->col, "E015",
                        "the argument of @ctz/@clz is not provably non-zero (counting the zero bits of 0 is undefined)");
            else
                ir_diag(file, c->line, c->col, "E015", "divisor is not provably non-zero");
            n++; break;
        case VRA_PRECOND:
            if (c->diag == 86)
                ir_diag(file, c->line, c->col, "E086",
                        "return value cannot be proven to satisfy the function's return refinement");
            else if (c->diag == 1086)
                ir_diag(file, c->line, c->col, "E086",
                        "the slice returned here is not provably of the length written in the function's result type");
            else if (c->diag == 2086)
                ir_diag(file, c->line, c->col, "E086",
                        "the slice returned here is not provably as long as the argument: a type parameter `T` given `a[0..3]` is a slice of exactly 3 elements, and a result `T` is one too. For a slice of any length, write `s T[]` and `T[]`");
            else if (c->diag == 1087)
                ir_diag(file, c->line, c->col, "E087",
                        "the slices given for one type parameter are not provably of one length: a type parameter `T` given `a[0..2]` is a slice of exactly 2 elements, for every argument of type `T`. For slices of any length, write `a T[]` and `b T[]`");
            else if (c->diag == 121)
                ir_diag(file, c->line, c->col, "E121",
                        "a struct field invariant is not proven here — an index field (`pos usize in 0..src.len`) must stay below its container's length, and a relation between fields (`pos <= src.len`, `len <= cap`) must hold; both at construction and after every write to either field. A cursor that may rest at the END of its container, or start on an empty one, is `pos usize in 0..=src.len` (or `pos usize <= src.len`); `in 0..src.len` is an index, always below the length");
            else if (c->diag == 85)
                ir_diag(file, c->line, c->col, "E085",
                        "the length of this runtime-sized array is not provably non-negative: `var a T[n]` allocates n elements on the stack, so test `n >= 0` (or use an unsigned length) first");
            else if (c->diag == 1085)
                ir_diag(file, c->line, c->col, "E085",
                        "the length of this runtime-sized array is not provably small enough: its size, n * sizeof(element) bytes, may pass 2^63 - 1, the most an object has. Bound n where it is declared (`n usize <= 4096`), or test it first (`if n > 4096 { return ... }`)");
            else if (c->diag == 2085)             // the judge's objsize (--judge=authority): VRA has no such check
                ir_diag(file, c->line, c->col, "E085",
                        "this slice's length is not provably small enough for an object: its size in bytes would wrap around. A slice of T holds at most ISIZE_MAX / sizeof(T) elements");
            else if (c->diag == 87)
                ir_diag(file, c->line, c->col, "E087",
                        "argument does not satisfy the parameter's sized-slice constraint");
            else if (c->diag == 137)
                ir_diag(file, c->line, c->col, "E137",
                        "this call cannot be checked against the callee's parameter refinement: its right-hand side is something the call site cannot evaluate (a call, a cast), so the callee would assume a fact nobody established. Write it with literals, constants and parameters");
            else if (c->diag == 146)
                ir_diag(file, c->line, c->col, "E146",
                        "this loop invariant is not provably true when the loop is entered");
            else if (c->diag == 147)
                ir_diag(file, c->line, c->col, "E147",
                        "this loop invariant is not provably kept by the loop's body: it may be false when the body comes back to the loop's test");
            else if (c->diag == 144)
                ir_diag(file, c->line, c->col, "E144",
                        "this function's `ensures` is not established here: it is owed at every return");
            else if (c->diag == 148)
                ir_diag(file, c->line, c->col, "E148",
                        "this contract is not well-defined here: the index is not provably within its array or slice. "
                        "A guard to its left counts (`i >= a.len or a[i] > 0`), as do the parameters' types and the `requires` before it");
            else if (c->diag == 186)
                ir_diag(file, c->line, c->col, "E086",
                        "this `as` may lose the value: it is not provably within the range of its target type; "
                        "`as%` wraps, `as|` clamps");
            else if (c->diag == 135)
                ir_diag(file, c->line, c->col, "E135",
                        "a [noreturn] function can return here — every path must end in a panic, a call that does not return, or a loop that does not end (with `effects diverge`)");
            else if (c->diag == 112) {            // an `assert`'s own predicate; 12 is a call's `requires`
                ir_diag(file, c->line, c->col, "E012", "this `assert` is not provably true here");
                if (ir_diag_excerpt && ir_diag_assert_loop && ir_diag_assert_loop(c->line, c->col) >= 0)
                    ir_diag_note_loop = ir_diag_assert_loop(c->line, c->col);   // printed after the finding's own lines
            } else
                ir_diag(file, c->line, c->col, "E012", "a required precondition is not established here");
            n++; break;
        case VRA_TERMINATION:
            // One obligation, two arguments, two codes — the identity a user already knows.
            // E082 is a loop whose measure does not decrease; E011 is a `func` whose
            // recursion has no well-founded ranking. Both come from the sovereign engine
            // now; both used to come from src/sema/.
            if (c->recursion) {
                // Annex B, normatively: E011 is a self-recursion for which NO measure can
                // be inferred; a measure that is present and fails is E082. The engine
                // carries the source fact (`IrFunc.has_decreasing`) so it can tell them
                // apart rather than picking one and being wrong about half the programs.
                // the judge, a WRITTEN measure (I.206): which part of it failed at this call
                if (c->by_judge && c->had_measure && c->judge_measure) {
                    ir_diag(file, c->line, c->col, "E082",
                            c->judge_measure == 1 ? "the `decreasing` measure written is not provably smaller at this call than at the caller's entry"
                          : c->judge_measure == 4 ? "the `decreasing` measure written may be larger at this call than at the caller's entry"
                          : c->judge_measure == 2 ? "the `decreasing` measure written is not provably at least 0 where this call is made"
                          : "the `decreasing` measure written is not provably well-defined here: its arithmetic may overflow at this call");
                    // spec 12: a self-call is its own cycle, so it falls; a cycle through several
                    // functions asks only that no call grow it and that it fall on every way round
                    if (c->mutual)
                        fprintf(stderr, "       write a quantity that never grows at a call back into the recursion "
                                        "and falls on every way round, or drop the clause\n");
                    else
                        fprintf(stderr, "       write the quantity that falls at every self-call, or drop the clause\n");
                    n++; break;
                }
                ir_diag(file, c->line, c->col, c->had_measure ? "E082" : "E011",
                        c->via_pointer
                          ? "this call through a function pointer can reach its own function "
                            "again, and no ranking over the cycle can be inferred"
                          : c->mutual
                          ? "this call closes a mutual-recursion cycle, and no ranking over the "
                            "cycle can be inferred"
                          : c->had_measure
                          ? "the `decreasing` measure is not provably well-founded here"
                          : "this recursion is not provably terminating");
                // the JUDGE decided (--judge=authority): its advice, not VRA's account of VRA's search
                // (one parameter per function, its 16-function cap), which did not make this verdict
                if (c->by_judge && c->mutual)
                    fprintf(stderr, "       no measure was found that is at least 0 and does not grow at any call "
                                    "around this cycle, falling on every way round it;\n"
                                    "       write one with `decreasing` on each function of the cycle, or write "
                                    "`effects diverge` to say it may not terminate\n");
                else if (c->by_judge)
                    fprintf(stderr, "       no measure was found that is at least 0 and falls at every self-call; "
                                    "guard the base case, name one with `decreasing`,\n"
                                    "       or write `effects diverge` to say it may not terminate\n");
                // a limit of the SEARCH is not a missing measure: say which (Documentation, spec 12)
                else if (c->mutual && c->cycle_cap == 1)
                    fprintf(stderr, "       the cycle has %d functions, and this implementation's search ranks cycles "
                                    "of at most %d: a limit of the search, not of the program\n", c->cycle_n, CERT_SCC_MAX);
                else if (c->mutual && c->cycle_cap == 2)
                    fprintf(stderr, "       the cycle has more than %d calls between its functions, and this "
                                    "implementation's search ranks no larger one: a limit of the search, not of the program\n", VRA_CYC_CALLS);
                else if (c->mutual && c->cycle_cap == 3)
                    fprintf(stderr, "       a function on the cycle has more than 64 parameters, and this implementation's "
                                    "search ranks no such cycle: a limit of the search, not of the program\n");
                else if (c->mutual && c->cycle_cap == 4)
                    fprintf(stderr, "       the search for a ranking over the cycle ran out of its budget: a limit of the "
                                    "search, not of the program\n");
                else if (c->mutual)
                    fprintf(stderr,
                        "       the engine ranks a cycle by one parameter per function: no call "
                        "in the cycle may make it grow,\n"
                        "       and every way round the cycle must make it fall; give the cycle "
                        "such a measure, at least 0, or write `effects diverge`\n");
                else
                fprintf(stderr, "       a function is total by default, so some parameter has "
                                "to shrink toward a base case on every self-call\n"
                                "       the engine looks for one that strictly decreases "
                                "AND is bounded below (`>= 0`, or an unsigned type)\n"
                                "       name it with `decreasing <param>`, guard the base "
                                "case, or write `effects diverge` to say it may not "
                                "terminate\n");
                if (c->wit_input && !c->had_measure) fprintf(stderr, "       %s\n", c->wit_input);   // PE.12 w5
            } else {
                // Annex B again, and the same rule as the recursive case above: E011 is a
                // loop "whose measure is neither given nor inferable", E082 one whose
                // measure is PRESENT and fails. `IrBlock.has_measure` carries whether the
                // programmer wrote `decreasing` — recorded at PARSE time, because sema's
                // inference installs its candidate in the same AST field and by lowering
                // the two are indistinguishable.
                if (c->judge_measure && !c->measure_mismatch) {
                    // --judge=authority: which part of the WRITTEN measure the judge could not show
                    ir_diag(file, c->line, c->col, "E082", c->judge_measure == 1
                            ? "the `decreasing` measure written does not provably fall on every iteration"
                            : "the `decreasing` measure written is not provably at least 0 where the loop runs");
                    fprintf(stderr, "       write the quantity that falls (for a counter rising "
                                    "toward a bound, `bound - counter`), or drop the clause\n");
                } else
                if (c->measure_mismatch) {
                    // I.74: the loop DOES end, by a measure the engine found; the one written
                    // is the claim that is wrong, and was accepted unread until now.
                    ir_diag(file, c->line, c->col, "E082",
                            "this loop ends, but not by the `decreasing` measure written: it "
                            "does not fall on every iteration");
                    fprintf(stderr, "       write the quantity that falls (for a counter rising "
                                    "toward a bound, `bound - counter`), or drop the clause\n");
                } else
                ir_diag(file, c->line, c->col, c->had_measure ? "E082" : "E011",
                        c->had_measure
                          ? "the `decreasing` measure is not provably well-founded here"
                          : "this loop is not provably terminating, and no measure could "
                            "be inferred");
                // I.165: the path on which the counter does not move, and (I.200) where it
                // goes on the others: "`days` falls toward 365", "`i` rises toward `n`". The
                // path is shown as its tests' source lines, each with what it decided, so
                // nobody has to look up a line number; a function from another file, which has
                // no excerpt, names them inline instead.
                if (V && c->wit_counter && c->wit_n > 0 && !c->had_measure) {
                    char nm[64]; vra_src_expr(V, c->wit_counter, nm, sizeof nm, 0);
                    char bd[64] = "", bq[72] = "the loop's bound";
                    const char *verb = "moves";
                    if (c->wit_bound) {
                        vra_src_expr(V, c->wit_bound, bd, sizeof bd, 0);
                        if (bd[0] && bd[0] != '%' && bd[0] != '?') {
                            int bid = c->wit_bound->id;
                            bool num = bid >= 0 && bid < V->nvar && V->cknown[bid];
                            snprintf(bq, sizeof bq, num ? "%s" : "`%s`", bd);
                            verb = c->wit_rising ? "rises" : "falls";
                        }
                    }
                    if (ir_diag_mark) {
                        fprintf(stderr, "       `%s` %s toward %s on some paths through the loop, but not on this one:\n", nm, verb, bq);
                        int w = 1;
                        for (int j = 0; j < c->wit_n; j++) {
                            int d = 1; for (int64_t t = c->wit_line[j]; t >= 10; t /= 10) d++;
                            if (d > w) w = d;
                        }
                        fprintf(stderr, " %*s |\n", w, "");
                        for (int j = 0; j < c->wit_n; j++)
                            ir_diag_mark(c->wit_line[j], c->wit_col[j], c->wit_true[j] ? "true" : "false", w,
                                         j == 0 || c->wit_line[j] != c->wit_line[j - 1]);
                    } else {
                        fprintf(stderr, "       `%s` %s toward %s on some paths through the loop, but not on the one where\n      ", nm, verb, bq);
                        for (int j = 0; j < c->wit_n; j++)
                            fprintf(stderr, "%s the test at Ln %lld, Col %lld is %s", j == 0 ? "" : (j == c->wit_n - 1 ? " and" : ","),
                                    (long long)c->wit_line[j], (long long)c->wit_col[j], c->wit_true[j] ? "true" : "false");
                        fprintf(stderr, "\n");
                    }
                }
                if (c->wit_input && !c->had_measure) fprintf(stderr, "       %s\n", c->wit_input);   // PE.12
                if (c->wit_input && c->wit_pre && !c->had_measure) fprintf(stderr, "       %s\n", c->wit_pre);   // D1
            }
            n++; break;
    }
    // D.1: a refused check's evidence, an input the function was run on and failed it here
    if (n && c->wit_input && c->kind != VRA_TERMINATION) fprintf(stderr, "       %s\n", c->wit_input);
    return n;
}

// --judge=authority (PE.10; the default since 2426d11): when set, the numeric obligations of a
// function are reported from the judge's records (analysis/judge_authority.h); VRA's checks decide
// nothing. VRA still runs for the borrow pass's disjointness queries (phase D), until those are owed
// as asserts, its one analysis a function shared with the judge's run (f47).
// VRA's analysis of the function is passed for the DESCRIPTION of a check (a loop's witness, a
// running total's numbers, the range a value lands in) where VRA has a check at the same place: the
// judge decides whether anything is reported, VRA's record only says it in the same words.
static int (*ir_report_numeric_hook)(IrFunc *f, const char *file, Vra *V) = NULL;
// ...and while static evaluation analyses a function it is about to run, under the judge: its numeric
// and termination checks are not reported here, the judge decides them with the module, after.
// Otherwise VRA decided them: `K u32 = lexi(3, 4)` was E011 for a loop the judge proves
// (Documentation, 2026-10-26). VRA still runs, for the borrow pass's disjointness queries.
static bool ir_report_numeric_later = false;
// ...and when set, VRA's analysis of f made before (the judge's run reads its header states; the
// judge decides nothing here from it), handed over once, NULL when there is none: run again, the
// same analysis of the same IR cost the judge's compiles twice VRA's time (Handwriting's lexer,
// 3.1 of 6.8 s).
static Vra *(*ir_report_vra_hook)(IrFunc *f) = NULL;

// Run every sovereign analysis over one function and print what it finds.
// Returns the number of ERRORS (warnings and notes do not count).
// `mod` is passed EXPLICITLY rather than read from bor_loan_mod: borrow_analyze_mod sets that
// global on entry and NULLS IT ON EXIT, so reading it here gave the first function a module
// and every one after it nothing — the co-argument aliasing check silently stopped running
// after the first callee, which is exactly where `mix(var x, var x)` lives.
static int ir_report_own_prior;             // linearity.h's and the borrow pass's findings in the last function reported
static int ir_report_findings(IrFunc *f, IrFunc *mod, const char *file, bool numeric) {
    ir_report_own_prior = 0;
    ir_diag_fn = f;
    int n = 0;

    // The borrow pass runs FIRST so the linearity pass can defer to it. `f(var d, mov d)`
    // produces two findings at one position: linearity sees `var d` as a use of a value the
    // same call moved (E001), and the borrow pass sees the real constraint — you may not
    // borrow and move the same place in one call (E008). Both are true; only the second says
    // what the programmer did wrong, and the first is an artefact of `mov` being lowered as a
    // use. Emission order is unchanged; only the analysis order and this suppression are new.
    // One range analysis serves the borrow pass's disjointness queries and the report below.
    if (numeric) vra_cert_next = f;          // this is the analysis a certificate states (C.2)
    Vra *V = numeric && ir_report_vra_hook ? ir_report_vra_hook(f) : NULL;
    if (V) vra_cert_next = NULL;
    else if (numeric) V = vra_analyze(f);
    vra_shared_f = V ? f : NULL; vra_shared_V = V;
    Borrow *B = borrow_analyze_mod(f, mod);
    vra_shared_f = NULL; vra_shared_V = NULL;

    Lin *L = lin_analyze(f);
    for (int i = 0; i < L->nfinds; i++) {
        LinFinding *fi = &L->finds[i];
        if (fi->code == 1) {
            bool superseded = false;
            for (int q = 0; q < B->nfinds && !superseded; q++)
                superseded = (B->finds[q].code == 8 &&
                              B->finds[q].line == fi->line && B->finds[q].col == fi->col);
            if (superseded) continue;
        }
        const char *code, *msg;
        lin_finding_text(fi->code, &code, &msg);
        char back[300], where[80];
        if (fi->code == 24) {
            const IrName *pn = NULL;
            for (IrParam *q = f->params; q; q = q->next) if (q->value && q->value->id == fi->slot) pn = q->value->src_name;
            if (fi->exit > 0) snprintf(where, sizeof where, "on the path that leaves the function at Ln %ld", (long)fi->exit);
            else              snprintf(where, sizeof where, "before the function ends");
            snprintf(back, sizeof back, "moved out of `%.*s`, which is lent to this function, and not put back %s: store a new value "
                     "there first", pn ? (int)(pn->length < 80 ? pn->length : 80) : 9, pn ? pn->name : "the place", where);
            msg = back;
        }
        ir_diag(file, fi->line, fi->col, code, msg);
        n++;
    }
    // ok2: the ownership kernel reports a refusal of this function only where neither linearity.h
    // nor the borrow pass found anything in it (main.c), so one error is never reported twice
    ir_report_own_prior = L->nfinds + (B ? B->nfinds : 0);
    lin_free(L);

    di_mod = mod;                 // the shared-borrow read rule needs callee signatures
    Di *D = di_analyze(f);
    for (int i = 0; i < D->nfinds; i++) {
        DiFinding *fi = &D->finds[i];
        // `cap`: the read is of an array longer than definite-init lays out element by
        // element, so a store to one element of it was not counted. Say so, and say what
        // IS counted, rather than blame the program for a limit of the analysis.
        const char *dmsg =
            fi->code==100 ? "this store reaches a place nested deeper than definite "
                            "initialisation can follow (an implementation limit), so it is not "
                            "counted and the function is refused: store an enclosing value whole"
          : fi->cap ? (fi->code==19
                ? "this value is only partially initialised (an array this long is tracked "
                  "whole, so a store to one element counts for that element alone: initialise it whole, by a "
                  "comprehension, or by a `for k in 0..len` loop storing a[k])"
                : "read of an uninitialised value (an array this long is tracked whole, so a "
                  "store to one element counts for that element alone: initialise it whole, by a "
                  "comprehension, or by a `for k in 0..len` loop storing a[k])")
          : fi->code==19 ? "this value is only partially initialised"
          :                "read of an uninitialised value";
        char why[640];
        // An array written at an index the program computes: the reader has a loop in mind that fills it.
        if (fi->why == DI_READ && !fi->cap && (fi->code == 5 || fi->code == 19)) {
            const IrInstr *bd = D->def[fi->base];
            bool filled = false;
            if (bd && bd->op == IR_ALLOCA && bd->aux.alloca_ty && bd->aux.alloca_ty->kind == IRT_ARRAY)
                for (IrBlock *b = f->blocks; b && !filled; b = b->next)
                    for (IrInstr *i = b->instrs; i && !filled; i = i->next) {
                        IrInstr *e = i->op == IR_STORE && i->operands[0] ? D->def[i->operands[0]->id] : NULL;
                        filled = e && e->op == IR_ELEM_PTR && e->n_operands > 1 && e->operands[0] == bd->result
                              && !(D->def[e->operands[1]->id] && D->def[e->operands[1]->id]->op == IR_CONST);
                    }
            const IrName *an = filled ? bd->result->src_name : NULL;
            if (an) {
                snprintf(why, sizeof why, "%s: no loop is seen to write all of '%.*s'. Write %.*s[k] for every k from 0 to the "
                         "length, in a `for k in 0..n` or a `while k < n` that steps by 1", dmsg,
                         (int)an->length, an->name, (int)an->length, an->name);
                dmsg = why;
            }
        }
        if (fi->why != DI_READ) {
            const IrName *bn = D->def[fi->base] && D->def[fi->base]->result ? D->def[fi->base]->result->src_name : NULL;
            const IrName *gn = fi->by ? (fi->by->src_name ? fi->by->src_name : fi->by->name) : NULL;
            char pl[80]; snprintf(pl, sizeof pl, "%.*s", bn ? (int)(bn->length < 70 ? bn->length : 70) : 5, bn ? bn->name : "place");
            const char *part = fi->code==19 ? "only partly written" : "not written yet";
            if (fi->why == DI_VAR_READ && fi->by_line > 0)
                snprintf(why, sizeof why, "'%s' is %s, and '%.*s' reads it before writing it (Ln %ld): write it "
                         "before the call", pl, part, gn ? (int)gn->length : 1, gn ? gn->name : "?", (long)fi->by_line);
            else if (fi->why == DI_VAR_READ)
                snprintf(why, sizeof why, "'%s' is %s, and '%.*s' may read it before writing it: write it before "
                         "the call", pl, part, gn ? (int)gn->length : 1, gn ? gn->name : "?");
            else if (fi->why == DI_VAR_VALUE)
                snprintf(why, sizeof why, "'%s' is %s, and a call through a function value may read it: write it "
                         "before the call", pl, part);
            else if (fi->why == DI_VAR_EXTERN)
                snprintf(why, sizeof why, "'%s' is %s, and nothing says that extern '%.*s' writes it before reading "
                         "it: make the call inside `unsafe` if it does", pl, part, gn ? (int)gn->length : 1, gn ? gn->name : "?");
            else
                snprintf(why, sizeof why, "the address of '%s' is taken, and it is %s: pass `&%s` inside `unsafe` if "
                         "the function fills all of it", pl, part, pl);
            dmsg = why;
        }
        ir_diag(file, fi->line, fi->col,
                fi->code==100 ? "E100" : fi->code==19 ? "E019" : "E005", dmsg);
        n++;
    }
    di_free(D);

    for (int i = 0; i < B->nfinds; i++) {
        BorrowFinding *fi = &B->finds[i];
        // borrow.h emits 4 (conflicting co-argument borrows), 10 (dangling return) and
        // 11 (`in` clause understates the body). 10 had NO branch here and fell through to
        // E004, so every dangling return was reported as a borrow conflict — the analysis
        // knew, and the last step threw it away.
        const char *bcode = fi->code==10 ? "E010" : fi->code==11 ? "E124"
                          : fi->code==87 ? "E139" : fi->code==8 ? "E008" : fi->code==9 ? "E009" : "E004";
        const char *bmsg  = fi->code==10 ? "this reference would outlive the value it borrows"
                          : fi->code==9  ? "this writes storage declared immutable (a binding without "
                                           "`var`, or a module constant), reached through a reference"
                          : fi->code==11 ? "the `in` clause claims this result borrows less "
                                           "than the body actually does"
                          : fi->code==87 ? "this array reaches two parameters of the same call"
                          : fi->code==8  ? "cannot move this value because it is also borrowed here"
                          :                "conflicting borrows of the same value";
        char vmsg[400];
        if (fi->view) {                                       // view.h: say which slice, and the way out
            char own[80], hold[110], use[96];
            if (fi->owner)  snprintf(own, sizeof own, "`%.*s`", (int)fi->owner->length, fi->owner->name);
            else            snprintf(own, sizeof own, "this memory");
            if (fi->holder) { snprintf(hold, sizeof hold, "`%.*s`, %s,", (int)fi->holder->length, fi->holder->name,
                                       fi->holds ? "which holds a slice of it" : "a slice of it");
                              snprintf(use, sizeof use, "end the use of `%.*s` first", (int)fi->holder->length, fi->holder->name); }
            else            { snprintf(hold, sizeof hold, "a slice of it"); snprintf(use, sizeof use, "end the use of the slice first"); }
            if (fi->view == 5) {                              // `read(var l, var b)`, l left with a slice of b
                char it[160]; const char *l = fi->holder->name; int ln = (int)fi->holder->length;
                if (fi->field) snprintf(it, sizeof it, "give `%.*s.%.*s` another slice", ln, l, (int)fi->field->length, fi->field->name);
                else           snprintf(it, sizeof it, "store a new value in all of `%.*s`", ln, l);
                snprintf(vmsg, sizeof vmsg, "`%.*s` still holds a slice of %s%s, and this call is given both: make `%.*s` new %s, or %s first",
                         ln, l, own, fi->loop ? " from the turn before" : "", ln, l, fi->loop ? "inside the loop" : "before the call", it);
            } else if (fi->loop && fi->view != 1 && fi->view != 4) { // ea1: `for x in v.items { grow(var v) }`
                snprintf(vmsg, sizeof vmsg, "this %s %s%s inside a loop that still reads its elements: do this after the loop, or "
                         "loop over an index and compare it with the length on every turn",
                         fi->view == 2 ? "lends" : "moves", own, fi->view == 2 ? " as `var`" : "");
            } else if (fi->pay) {                             // a payload left in its sum, or something made from it
                if (fi->holder && !fi->self) snprintf(hold, sizeof hold, "`%.*s`, which comes from a payload of it,", (int)fi->holder->length, fi->holder->name);
                else snprintf(hold, sizeof hold, "a payload of it");
                snprintf(vmsg, sizeof vmsg, "this %s %s%s while %s is still used: do this before that use begins, or after it ends",
                         fi->view == 2 ? "lends" : "moves", own, fi->view == 2 ? " as `var`" : "", hold);
            } else if (fi->addr) {                            // ea1: an address into the owner's buffer
                if (fi->holder && !fi->self) snprintf(hold, sizeof hold, "`%.*s`, a reference into its buffer,", (int)fi->holder->length, fi->holder->name);
                else snprintf(hold, sizeof hold, "a reference into its buffer");
                snprintf(vmsg, sizeof vmsg, "this %s %s%s while %s is still used: do this before that use begins, or after it ends",
                         fi->view == 2 ? "lends" : "moves", own, fi->view == 2 ? " as `var`" : "", hold);
            } else if (fi->self && fi->holds) {
                snprintf(hold, sizeof hold, "it holds a slice of itself"); snprintf(use, sizeof use, "give that slice another value first");
                snprintf(vmsg, sizeof vmsg, "this %s %s%s while %s: %s, or copy the value",
                         fi->view == 1 ? "changes" : fi->view == 2 ? "lends" : "moves", own, fi->view == 2 ? " as `var`" : "", hold, use);
            } else if (fi->view == 4) {                       // an array in a payload: a copy that ends with its arm
                if (!fi->holder) snprintf(hold, sizeof hold, "a slice of it");
                else             snprintf(hold, sizeof hold, "`%.*s`, %s,", (int)fi->holder->length, fi->holder->name, fi->holds ? "which holds a slice of it" : "a slice of it");
                snprintf(vmsg, sizeof vmsg, "the array in a payload of %s is a copy that is there only inside its arm of the `case`, and %s is still used after the arm: "
                         "use the slice inside the arm, or copy the value", fi->owner ? own : "this value", hold);
            } else if (fi->view == 3 && fi->owns && fi->holder && fi->owner)       // the one that looks ends before the one it looks at
                snprintf(vmsg, sizeof vmsg, "this moves %s while %s is still used: end the use of `%.*s` first and release it before %s, or copy the value",
                         own, hold, (int)fi->holder->length, fi->holder->name, own);
            else snprintf(vmsg, sizeof vmsg, "this %s %s%s while %s is still used: %s, or copy the value",
                          fi->view == 1 ? "changes" : fi->view == 2 ? "lends" : "moves", own, fi->view == 2 ? " as `var`" : "", hold, use);
            if (fi->view == 6)
                snprintf(vmsg, sizeof vmsg, "this changes %s, which an earlier argument of the same call lends: compute this "
                         "argument first, into a local", own);
            bmsg = vmsg;
        }
        ir_diag(file, fi->line, fi->col, bcode, bmsg);
        n++;
    }
    borrow_free(B);

    if (!numeric) return n;   // NOT judged: the numeric obligations were never reported
    if (ir_report_numeric_later) { vra_free(V); return n; }   // nor here: the judge's, after (not judged yet)
    if (ir_report_numeric_hook) {               // the judge decides (--judge=authority)
        n += ir_report_numeric_hook(f, file, V);
        ir_diag_flush_note();
        vra_free(V);
        f->judged = true;
        return n;
    }
    // ★ A CONSEQUENCE IS NOT A SECOND ERROR (I.159). A running total in a loop that may not end has
    // no bound because the loop has no trip count, so Zune 30's ConvertDays, which hangs on the
    // last day of a leap year, was reported as two E086 on `year = year + 1` and then the E011
    // at the `while`: the reader met the consequence first, and in the real hang `year` never
    // moves. Such an E086 is not reported at all while its loop's E011 or E082 stands (I.205): the
    // program is refused by that error anyway, and once the loop is shown to end (or opts out with
    // `effects diverge`) the total is proven or comes back as its own E086, where it can be acted
    // on. A note in its place ("`year` grows by 1 ... only if the loop runs a limited number of
    // times", I.200) read as though a type's range depended on the run and asked nothing of the
    // reader the E011 did not. A total whose loop IS shown to end, but has no trip count, is not
    // this case: it keeps its E086.
    char *noterm = calloc((size_t)(V->f->next_block_id > 0 ? V->f->next_block_id : 1) + 1, 1);
    for (int i = 0; noterm && i < V->nchecks; i++) {
        VraCheck *c = &V->checks[i];
        if (c->kind == VRA_TERMINATION && !c->ok && !c->recursion && c->loop1 > 0) noterm[c->loop1] = 1;
    }
    for (int i = 0; i < V->nchecks; i++) {
        VraCheck *c = &V->checks[i];
        if (c->ok) continue;                       // proved check-free: nothing to say
        if (c->kind == VRA_OVERFLOW && c->accum && c->accum_T < 0 && c->loop1 > 0 && noterm && noterm[c->loop1])
            continue;                              // a consequence of its loop's E011 (I.159, I.205)
        n += ir_report_check(file, V, c);
    }
    ir_diag_flush_note();
    free(noterm);
    vra_free(V);
    f->judged = true;
    return n;
}

// ★ EMISSION REQUIRES A VERDICT, BY CONSTRUCTION. Three fail-open paths in two days had one shape:
// something skipped the analyses (a contract the resolver could not read, a borrow root it could
// not name, an `incomplete` function whose "checks are skipped") and the program was emitted
// anyway. Each was fixed where it was found; this refuses the class. Every function that is
// emitted or interpreted must have been judged by ir_report_findings.
static int ir_require_verdicts(IrFunc *mod) {
    int n = 0;
    for (IrFunc *f = mod; f; f = f->next) {
        if (f->is_extern || f->judged) continue;
        fprintf(stderr, "internal error: '%.*s' would be emitted without being analysed; refusing "
                "the program (a path skipped the analyses)\n", (int)f->name->length, f->name->name);
        n++;
    }
    return n;
}

// ── THE WRITTEN ROW IS CHECKED HERE (ef1) ────────────────────────────────────────────────────
// E011 (no row, or an empty one: a function is pure and total by default) and E130 (a non-empty row
// that omits an effect). The front end decided both with a walk of its own over the AST, which
// skipped the kinds it did not name: a call in a comprehension, an `assert`, a builtin's argument,
// under `&` or `*`, or in the chosen branch of `comptime if` had no effect, so a function with no
// row printed, allocated, panicked or never returned (hole 41).
//
// `diverge` is charged only where it is BELIEVED: an extern's row (⊤ when silent), an arrow's, and
// a callee's WRITTEN one, which nothing checks. A loop and a self-call are the termination
// analysis's own obligations, and it reports them at the loop or the call.
static IrEffect ir_owed_effect(const IrInstr *ins, IrFunc *mod) {
    IrEffect e = ir_instr_effect(ins, mod) & ~IR_EFFECT_DIVERGE;
    if (ins->op != IR_CALL) return e;
    if (!ins->aux.callee) return e | (ir_instr_effect(ins, mod) & IR_EFFECT_DIVERGE);
    IrFunc *g = ireff_find(mod, ins->aux.callee);
    if (g && (g->is_extern ? (ir_effects(g, mod) & IR_EFFECT_DIVERGE) != 0 : g->may_diverge)) e |= IR_EFFECT_DIVERGE;
    return e;
}
// 1 when the function's written `row` (0 when it wrote none) is refused. (dl, dc) is its declaration's position, for an effect that
// no instruction brings in (`alloc` by adopting a pointer).
static int ir_report_effects(IrFunc *f, IrFunc *mod, IrEffect row, const char *file, isize dl, isize dc) {
    static const struct { IrEffect bit; const char *name; } K[] = {
        { IR_EFFECT_UNMODELLED_WRITE, "write" }, { IR_EFFECT_IO, "io" }, { IR_EFFECT_DIVERGE, "diverge" },
        { IR_EFFECT_RAISES, "raises" }, { IR_EFFECT_ALLOC, "alloc" } };
    enum { NK = 5 };
    IrEffect missing = ir_effects(f, mod) & ~row & ~IR_EFFECT_DIVERGE;
    const IrInstr *at[NK] = { 0 }, *first = NULL;
    for (IrBlock *b = f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next) {
            IrEffect e = ir_owed_effect(i, mod) & ~row;
            if (!e) continue;
            missing |= e;
            if (!i->line) continue;
            for (int k = 0; k < NK; k++)      // the first in the source, whatever the block order
                if ((e & K[k].bit) && (!at[k] || i->line < at[k]->line || (i->line == at[k]->line && i->col < at[k]->col)))
                    at[k] = i;
        }
    if (!missing) return 0;
    char names[64]; int o = 0; names[0] = 0;
    for (int k = 0; k < NK; k++) {
        if (!(missing & K[k].bit)) continue;
        o += snprintf(names + o, sizeof names - (size_t)o, "%s%s", o ? ", " : "", K[k].name);
        if (at[k] && (!first || at[k]->line < first->line || (at[k]->line == first->line && at[k]->col < first->col)))
            first = at[k];
    }
    const IrName *n = f->src_name ? f->src_name : f->name;
    char msg[512]; int nl = n ? (int)n->length : 1; const char *ns = n ? n->name : "?";
    if (row) snprintf(msg, sizeof msg, "'%.*s' declares `effects` that do not cover what its body does — it also has: %s.",
                      nl, ns, names);
    else     snprintf(msg, sizeof msg, "`func` '%.*s' has an unacknowledged effect (%s) — a `func` is pure and total by "
                      "default.\n       write `effects %s` on it to say so.", nl, ns, names, names);
    ir_diag_fn = f;
    ir_diag(file, first ? first->line : dl, first ? first->col : dc, row ? "E130" : "E011", msg);
    for (int k = 0; k < NK; k++)
        if (at[k] && (missing & K[k].bit) && !(ir_owed_effect(first, mod) & K[k].bit))
            fprintf(stderr, "       `%s` comes from Ln %lld, Col %lld\n", K[k].name, (long long)at[k]->line, (long long)at[k]->col);
    ir_diag_fn = NULL;
    return 1;
}

#endif // LAIN_IR_REPORT_H
