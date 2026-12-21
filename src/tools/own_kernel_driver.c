// own_kernel_driver.c — the ownership kernel's shadow on one file, without the rest of the compiler
// (ok1). Lowers FILE.ln as linearity_driver does and runs analysis/own_shadow.h on the module: the
// same lines `lain --own-kernel=shadow` prints, in a fraction of its time (no proof search), which
// is what lets scripts/gates/own_kernel_gate.sh run the whole corpus.
//   own_kernel_driver FILE.ln              the shadow report, on stderr
//   own_kernel_driver FILE.ln --all        and a line for every function where the two agree
//   own_kernel_driver FILE.ln --witness    also each function's witness (own-witness v2), on stdout
//   own_kernel_driver FILE.ln --mutate     for each function the kernel accepts, weaken the witness
//                                          one step at a time (up to 200 per function, reachable
//                                          blocks only): clear one bit of a state (W1), or narrow a
//                                          reference's provenance (W2: a range loses its last leaf,
//                                          anything else becomes "points nowhere"), and print
//                                          `MUTATE <fn> tried N refused M`. The least witness has
//                                          nothing to spare, so every weakening must be refused
//   gcc -std=c99 -O1 -o /tmp/okd src/tools/own_kernel_driver.c -I src
#include "utils/common/def.h"
#include "utils/arena.h"
#include "utils/file.h"
#include "utils/common/system.h"
#include "utils/panic.h"
#include <unistd.h>
#include "frontends/lain/lexer.h"
#include "frontends/lain/parser.h"
#include "frontends/lain/ast.h"
#include "frontends/lain/module.h"
#include "target.h"
#include "frontends/lain/sema.h"
#include "frontends/lain/lower.h"
#include "tools/drv_lower.h"
#include "analysis/own_shadow.h"

// The module name and the root file exactly as main.c's filepath_to_modname and module_root_file
// make them: a name made another way changes which declarations the front end sees (E105 on
// tests/generics/generic_type_alias_pass), and the gate's check 4 compares this driver with the
// compiler file by file.
static char *drv_modname(Arena *a, const char *path) {
    const char *p = path;
    while ((p[0] == '.' && (p[1] == '/' || p[1] == '\\')) || p[0] == '/' || p[0] == '\\')
        p += (p[0] == '/' || p[0] == '\\') ? 1 : 2;
    size_t n = strlen(p), end = (n > 3 && strcmp(p + n - 3, ".ln") == 0) ? n - 3 : n;
    char *t = arena_push_many(a, char, 2 * end + 1);
    size_t o = 0; bool seg_start = true;
    for (size_t i = 0; i < end; i++) {
        char c = p[i];
        if (c == '/' || c == '\\') { t[o++] = '.'; seg_start = true; continue; }
        bool ident = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        if (seg_start && c >= '0' && c <= '9') t[o++] = '_';
        t[o++] = ident ? c : '_';
        seg_start = false;
    }
    t[o] = '\0';
    return t;
}

// The text form: one line per block, a hex digit per leaf (bit 1 U, 2 L, 4 M, 8<<k live as variant k), roots listed once.
static void own_witness_print(const OkK *K, const OkWitness *w, FILE *o) {
    fprintf(o, "own-witness v2 %.*s leaves %d blocks %d\n", K->f->name ? (int)K->f->name->length : 1,
            K->f->name ? K->f->name->name : "?", K->nleaf, K->nb);
    for (int32_t v = 0; v < K->nv; v++)
        if (K->root[v].kind) fprintf(o, "  root %%%d %s leaves %d..%d%s\n", v, K->root[v].kind == OKR_PLACE ? "place" : "owner",
                                     K->root[v].first, K->root[v].first + K->root[v].n - 1, K->root[v].linear ? " linear" : "");
    for (int32_t b = 0; b < w->nb; b++) {
        fprintf(o, "  bb%d ", b);
        for (int32_t i = 0; i < w->nleaf; i++) fprintf(o, "%s%x", i ? "." : "", (unsigned)w->in[b][i]);
        for (int32_t i = 0; i < w->nleaf; i++) {         // W2: the references' provenance, where set
            OkP q = w->pin[b][i];
            if (!K->leaf[i].ref || q.t == OKT_BOT) continue;
            if (q.t == OKT_TOP) fprintf(o, " p%d=?", i);
            else if (q.t == OKT_STATIC) fprintf(o, " p%d=static", i);
            else if (q.t <= OKT_PARAM0) fprintf(o, " p%d=param%d", i, OKT_PARAM0 - q.t);
            else fprintf(o, " p%d=%%%d[%d..%d]", i, q.t, q.lo, q.lo + q.n - 1);
        }
        fputc('\n', o);
    }
    fputs("end\n", o);
}
int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s FILE.ln [--all] [--witness] [--mutate]\n", argv[0]); return 2; }
    bool wit = false, mut = false, all = false;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--witness")) wit = true;
        else if (!strcmp(argv[i], "--mutate")) mut = true;
        else if (!strcmp(argv[i], "--all")) all = true;
        else { fprintf(stderr, "%s: unknown option '%s'\n", argv[0], argv[i]); return 2; }
    }
    Arena aa = arena_new(memory_alloc, MEMORY_PAGE_MINIMUM_SIZE*4096), sa = arena_new(memory_alloc, MEMORY_PAGE_MINIMUM_SIZE*4096),
          ia = arena_new(memory_alloc, MEMORY_PAGE_MINIMUM_SIZE*4096);
    target_init_for(NULL);
    const char *path = argv[1];
    char *mod = drv_modname(&aa, path);
    module_root_file = path;            // the program is read from the path given (main.c)
    DeclList *program = load_module(&aa, mod);
    if (!program) return 0;             // a module with nothing in it, as the compiler takes it
    sema_resolve_module(program, mod, &sa);
    // the compiler's own check before lowering (main.c): a program it refuses here never reaches the IR
    if (sema_check_undeclared(program, path)) return 1;
    IrFunc *m = drv_lower_module(program, path, &ia);
    own_shadow_module(m, all);
    if (!wit && !mut) return 0;
    void *buf = malloc(2 * OWN_SHADOW_REGION);
    if (!buf) { fprintf(stderr, "%s: no memory\n", argv[0]); return 2; }
    lin_mod = m;
    for (IrFunc *f = m; f; f = f->next) {
        if (f->is_extern || f->incomplete || !f->entry) continue;
        JMem jm = jmem_over(buf, OWN_SHADOW_REGION);
        OkK K; OkWitness w; char why[400];
        if (!ok_setup(&K, f, m, &jm, OWN_SHADOW_BUDGET) || !own_find(&K, &w)) continue;
        bool ok = own_kernel_check(&K, &w, why, sizeof why);
        if (wit) own_witness_print(&K, &w, stdout);
        if (!mut || !ok) continue;
        int tried = 0, refused = 0;
        for (int32_t b = 0; b < w.nb && tried < 200; b++) {
            if (ok_dead(&K, w.in[b])) continue;
            for (int32_t i = 0; i < w.nleaf && tried < 200; i++)
                for (int k = 0; k < 32 && tried < 200; k++) {
                    OkS bit = (OkS)1 << k;
                    if (!(w.in[b][i] & bit)) continue;
                    w.in[b][i] &= ~bit; tried++;
                    OkK K2; JMem j2 = jmem_over((char *)buf + OWN_SHADOW_REGION, OWN_SHADOW_REGION);
                    if (ok_setup(&K2, f, m, &j2, OWN_SHADOW_BUDGET) && !own_kernel_check(&K2, &w, why, sizeof why)) refused++;
                    w.in[b][i] |= bit;
                }
            for (int32_t i = 0; i < w.nleaf && tried < 200; i++) {
                OkP keep = w.pin[b][i];
                if (keep.t == OKT_BOT) continue;
                if (keep.t >= 0 && keep.n > 1) w.pin[b][i].n--; else w.pin[b][i] = OK_PBOT;
                tried++;
                OkK K2; JMem j2 = jmem_over((char *)buf + OWN_SHADOW_REGION, OWN_SHADOW_REGION);
                if (ok_setup(&K2, f, m, &j2, OWN_SHADOW_BUDGET) && !own_kernel_check(&K2, &w, why, sizeof why)) refused++;
                w.pin[b][i] = keep;
            }
        }
        printf("MUTATE %.*s tried %d refused %d\n", (int)f->name->length, f->name->name, tried, refused);
    }
    free(buf);
    return 0;
}
