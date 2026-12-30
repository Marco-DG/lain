#ifndef LAIN_ANALYSIS_OWN_SHADOW_H
#define LAIN_ANALYSIS_OWN_SHADOW_H
// own_shadow.h — `--own-kernel=shadow`: the OWNERSHIP KERNEL (src/judge/own_kernel.h) beside
// linearity.h, every disagreement reported; no verdict changes (ok1, the certification track:
// local/internal/design/ownership_certificates.md, step M1).
//
// For each function with a body, two verdicts:
//   - the analyses': linearity.h's findings (E001 E002 E003 E016 E020 E021 E140) and borrow.h's;
//   - the kernel's, on the witness own_finder.h writes (the least one in the kernel's lattice, so a
//     refusal means that no witness exists, not that the finder missed one).
// They are compared, and every function where they differ gets one line on stderr:
//   own-kernel: kernel-only <fn> Ln <n>: <rule>: <what>   the kernel refuses, both analyses accept:
//                                                         a hole in them, or a kernel rule
//                                                         stricter than the spec
//   own-kernel: analysis-only <fn> Ln <n>: <codes>        an analysis refuses for a reason the
//                                                         kernel covers, and the kernel accepts: a
//                                                         gap in the kernel, or an analysis rule
//                                                         that is not about safety
//   own-kernel: incomplete <fn>: <why>                    the kernel could not decide (its region,
//                                                         its work budget, an IR form it refuses
//                                                         to model): in authority mode, a refusal
// then one line of counts. scripts/gates/own_kernel_gate.sh fails on any line that its exceptions
// file does not name and explain. With `all` (the driver's --all), the functions where the two
// agree get a line too (`both-accept`, `both-refuse` with the kernel's rule), so a probe can pin
// the kernel's verdict whatever the analyses say. The classes are over what the kernel covers:
// `both-accept` is a function the kernel accepts and no covered finding refuses, so it may still
// be refused for something else (a live-region E004, an overflow).
//
// It runs after the report, on refused programs too: a hole matters exactly where linearity.h
// accepts, and a kernel gap where it refuses. The analyses run again here, per function, because
// the report sums every analysis's findings into one count.
//
// The kernel checks linearity and, since ob1, co-arguments (R-COARG). So a function either analysis
// refuses, for any reason, is not `kernel-only`; but `analysis-only` counts only the findings the
// kernel is meant to make: linearity.h's, and borrow.h's co-argument codes E008 and E139. Its E004
// (shared by co-arguments and live regions), E009 and E010 wait for the rules that cover them.
// borrow.h runs here without the range analysis, so it may see two elements `a[i]`, `a[j]` as one
// where the report, with it, does not.
#include "linearity.h"
#include "borrow.h"
#include "own_finder.h"
#include <stdlib.h>

#define OWN_SHADOW_REGION ((size_t)64 << 20)   // the kernel's memory per function, reset each time
#define OWN_SHADOW_BUDGET ((uint64_t)50000000) // the corpus's largest function needs 31,367 units

typedef struct { int fns, both_ok, both_refuse, kernel_only, analysis_only, incomplete; } OwnShadowCounts;

// One function: 0 both accept, 1 both refuse, 2 kernel only, 3 linearity.h only, 4 incomplete.
// `why` gets the kernel's reason (2, 4) or linearity.h's codes (3).
static int own_shadow_func(IrFunc *f, IrFunc *mod, void *buf, size_t cap, char *why, size_t whycap,
                           isize *line) {
    why[0] = 0; *line = 0;
    Lin *L = lin_analyze(f);
    int nl = 0; char codes[160] = "";
    for (int i = 0; L && i < L->nfinds; i++) {
        int c = L->finds[i].code;
        const char *s = c == 1 ? "E001" : c == 2 ? "E002" : c == 16 ? "E016" : c == 20 ? "E020" :
                        (c == 21 || c == 22) ? "E021" : c == 40 ? "E140" : c == 41 ? "E012" : c == 100 ? "E100" : "E003";
        if (!*line) *line = L->finds[i].line;
        if (!strstr(codes, s) && nl < (int)sizeof codes - 8)
            nl += snprintf(codes + nl, sizeof codes - (size_t)nl, "%s%s", nl ? " " : "", s);
    }
    bool lin_refuses = L && L->nfinds > 0;
    if (L) lin_free(L);
    Borrow *B = borrow_analyze_mod(f, mod);
    bool bor_any = false, bor_coarg = false;
    for (int i = 0; B && i < B->nfinds; i++) {
        int c = B->finds[i].code;
        const char *s = c == 87 ? "E139" : c == 8 ? "E008" : c == 9 ? "E009" : c == 10 ? "E010" : "E004";
        bor_any = true;
        if (c == 87 || c == 8) {
            bor_coarg = true;
            if (!*line) *line = B->finds[i].line;
            if (!strstr(codes, s) && nl < (int)sizeof codes - 8)
                nl += snprintf(codes + nl, sizeof codes - (size_t)nl, "%s%s", nl ? " " : "", s);
        }
    }
    borrow_free(B);
    bool an_refuses = lin_refuses || bor_any, an_owed = lin_refuses || bor_coarg;
    JMem jm = jmem_over(buf, cap);
    OkK K; OkWitness w;
    if (!ok_setup(&K, f, mod, &jm, OWN_SHADOW_BUDGET)) {
        snprintf(why, whycap, "the kernel cannot lay out this function (its region, or an IR form it does not model)");
        return 4;
    }
    if (!own_find(&K, &w)) {
        snprintf(why, whycap, "the finder wrote no witness (its region, or the kernel's work budget)");
        return 4;
    }
    char kwhy[400] = "";
    bool ok = own_kernel_check(&K, &w, kwhy, sizeof kwhy);
    if (!ok && (strncmp(kwhy, "MEMORY", 6) == 0 || strstr(kwhy, "work budget"))) {
        snprintf(why, whycap, "%s", kwhy); return 4;
    }
    if (ok && !an_owed) return 0;
    if (!ok) {
        const char *ln = strstr(kwhy, ", line ");
        if (ln) *line = (isize)strtoll(ln + 7, NULL, 10);
        snprintf(why, whycap, "%s", kwhy);
        return an_refuses ? 1 : 2;
    }
    snprintf(why, whycap, "the analyses report %s", codes); return 3;
}

// ── ok2: ENFORCING, beside linearity.h ────────────────────────────────────────────────────────────
// The default. After a function's report (main.c), the kernel checks it, and a refusal by one of
// its LINEARITY rules is a diagnostic, with linearity.h's code and message for the class
// (lin_finding_text): a program either of the two refuses is refused, so the kernel can only add
// refusals. Printed only where neither linearity.h nor the borrow pass found anything in the
// function (`prior`): one error is never reported twice. A leak, or a release on only some paths,
// points at where the value was made, the line to change, not at the return. Not enforced:
// R-COARG, which refuses one correct program until W5 (`swap2(var a[i], var a[j])` with i != j
// proven by the octagon), and is skipped so the check goes on. Where the kernel CANNOT SEE (a
// linear value handed to a call it does not know, R-CALL, or with no owner it knows, R-ESCAPE;
// its region or work budget; no witness), the function is refused as past an implementation
// limit (E100), never taken as owing nothing. The corpus has no such function (own_kernel_gate).
// `--own-kernel=shadow` turns enforcing off for one compile and reports every disagreement
// instead (above).
static bool own_diag_of(const char *rule, const char **code, const char **msg) {
    static const struct { const char *rule; int lin; } map[] = {
        { "R-READ (11.3 E001)", 1 },     { "R-MOVE (11.3 E002)", 2 },      { "R-LEAK (11.3 E003)", 3 },
        { "R-LEAK (11.13 E016)", 16 },   { "R-SCOPE (11.3 E003)", 3 },     { "R-BRANCH (11.13 E016)", 16 },
        { "R-BORROW (11.8 E020)", 20 },  { "R-OVERWRITE (11.8 E021)", 21 }, { "R-BORROW (11.8 E021)", 22 },
        { "R-RETURN (11.3 E140)", 40 },
    };
    // The kernel's rules for what OTHER analyses decide: their code and the message they print
    // (report.h). A link that adds a rule adds its row here, or the rule's refusal reads as a limit.
    static const struct { const char *rule, *code, *msg; } other[] = {
        { NULL, NULL, NULL },
    };
    for (size_t i = 0; rule && i < sizeof map / sizeof map[0]; i++)
        if (strcmp(rule, map[i].rule) == 0) { lin_finding_text(map[i].lin, code, msg); return true; }
    for (size_t i = 0; rule && other[i].rule; i++)
        if (strcmp(rule, other[i].rule) == 0) { *code = other[i].code; *msg = other[i].msg; return true; }
    return false;
}
static int own_enforce_func(IrFunc *f, IrFunc *mod, const char *file, int prior) {
    if (f->is_extern || f->incomplete || !f->entry) return 0;
    static void *buf;
    if (!buf) buf = malloc(OWN_SHADOW_REGION);
    if (!buf) return 0;
    JMem jm = jmem_over(buf, OWN_SHADOW_REGION);
    OkK K; OkWitness w; char why[400];
    static const char *limit = "the ownership check cannot follow this function here (an implementation "
                               "limit), so it is refused rather than judged on a partial view";
    isize line = 0, col = 0;
    for (const IrBlock *b = f->entry; b && !line; b = b->next)    // where the function begins
        for (const IrInstr *x = b->instrs; x && !line; x = x->next) if (x->line > 0) { line = x->line; col = x->col; }
    bool seen = ok_setup(&K, f, mod, &jm, OWN_SHADOW_BUDGET) && own_find(&K, &w);
    if (seen) {
        K.enforce = true;
        if (own_kernel_check(&K, &w, why, sizeof why)) return 0;
    }
    if (prior) return 0;                                          // linearity.h refused it: its diagnostics only
    const char *code, *msg;
    if (seen && K.fail_rule && ok_root_capped(&K, K.fail_v)) {   // the value is past a limit: where it is made
        const IrInstr *d = K.def[K.fail_v];
        if (d && d->line > 0) { line = d->line; col = d->col; }
        ir_diag(file, line, col, "E100", "this value is nested deeper, or has more elements, than the ownership check "
                                         "follows one by one (an implementation limit), so the function is refused "
                                         "rather than judged on a partial view");
        return 1;
    }
    if (!seen || !own_diag_of(K.fail_rule, &code, &msg)) {
        if (seen && K.fail_line > 0) { line = K.fail_line; col = K.fail_col; }
        ir_diag(file, line, col, "E100", limit);
        return 1;
    }
    line = K.fail_line; col = K.fail_col;
    bool at_value = strncmp(K.fail_rule, "R-LEAK", 6) == 0 || strncmp(K.fail_rule, "R-BRANCH", 8) == 0 ||
                    strncmp(K.fail_rule, "R-SCOPE", 7) == 0;          // a value lost: where it was made
    const IrInstr *d = (at_value && K.fail_v >= 0 && K.fail_v < K.nv) ? K.def[K.fail_v] : NULL;
    if (d && d->line > 0) { line = d->line; col = d->col; }
    ir_diag(file, line, col, code, msg);
    return 1;
}
static OwnShadowCounts own_shadow_module(IrFunc *mod, bool all) {
    OwnShadowCounts n; memset(&n, 0, sizeof n);
    void *buf = malloc(OWN_SHADOW_REGION);
    if (!buf) { fprintf(stderr, "own-kernel: no memory for the kernel's region; nothing was compared\n"); return n; }
    IrFunc *saved = lin_mod; lin_mod = mod;
    for (IrFunc *f = mod; f; f = f->next) {
        if (f->is_extern || f->incomplete || !f->entry) continue;
        char why[480]; isize line;
        int k = own_shadow_func(f, mod, buf, OWN_SHADOW_REGION, why, sizeof why, &line);
        n.fns++;
        int fl = f->name ? (int)f->name->length : 1; const char *fn = f->name ? f->name->name : "?";
        switch (k) {
            case 0: n.both_ok++;
                if (all) fprintf(stderr, "own-kernel: both-accept %.*s\n", fl, fn);
                break;
            case 1: n.both_refuse++;
                if (all) fprintf(stderr, "own-kernel: both-refuse %.*s Ln %lld: %s\n", fl, fn, (long long)line, why);
                break;
            case 2: n.kernel_only++;
                fprintf(stderr, "own-kernel: kernel-only %.*s Ln %lld: %s\n", fl, fn, (long long)line, why); break;
            case 3: n.analysis_only++;
                fprintf(stderr, "own-kernel: analysis-only %.*s Ln %lld: %s, the kernel accepts\n", fl, fn, (long long)line, why); break;
            default: n.incomplete++;
                fprintf(stderr, "own-kernel: incomplete %.*s: %s\n", fl, fn, why); break;
        }
    }
    lin_mod = saved;
    free(buf);
    fprintf(stderr, "own-kernel: %d function%s: %d both accept, %d both refuse, %d only the kernel refuses, "
            "%d only the analyses refuse, %d not decided\n", n.fns, n.fns == 1 ? "" : "s", n.both_ok, n.both_refuse,
            n.kernel_only, n.analysis_only, n.incomplete);
    return n;
}
#endif // LAIN_ANALYSIS_OWN_SHADOW_H
