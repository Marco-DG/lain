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
                        (c == 21 || c == 22) ? "E021" : c == 40 ? "E140" : "E003";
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
