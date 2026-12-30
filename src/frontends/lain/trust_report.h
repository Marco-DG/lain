// trust_report.h — `lain --trust-report` (contracts plan 5.5): what an accepted program's guarantees
// rest on that the compiler did not prove.
//
// Three things are BELIEVED, and the language confines each to a place the programmer wrote:
//   - an `extern`'s C body and its effect row: the body cannot be read, so the row it declares is
//     taken as given (spec 17.2), and a row narrower than all effects is a belief, such as that the
//     function ends;
//   - an `assume`, a fact taken without proof, allowed only inside `unsafe` (spec 9);
//   - an `unsafe` block's operations through a raw pointer: every pointer it reads, writes or
//     indexes through is believed valid, and a variant it reads directly is believed to be the
//     one the value holds (spec 18). Nothing else is waived in it (uw1): its arithmetic, indexes
//     into arrays and slices, conversions and divisions are proved as anywhere.
// Everything else is an obligation the compiler proved, which the report counts. No mathematical
// fact is believed anywhere: the contracts plan's acceptance for phase 5 is that this report lists
// none, and it has no section for one.
//
// The report reads the IR the analyses read: an extern is listed when a function calls it or takes
// its address, an `assume` is an IR_ASSUME the programmer wrote (aux.imm 1), and a waived operation
// carries the line of the `unsafe` block whose waive pass marked it (IrInstr.waived, lower.h).
#ifndef LAIN_TRUST_REPORT_H
#define LAIN_TRUST_REPORT_H

#include <stdio.h>
#include <string.h>
#include "ir/ir.h"

static bool tr_name_is(const IrName *n, const IrName *m) {
    return n && m && n->length == m->length && memcmp(n->name, m->name, (size_t)n->length) == 0;
}

// Is extern `e` called, or its address taken, by a function with a body?
static bool tr_used(IrFunc *mod, IrFunc *e) {
    for (IrFunc *f = mod; f; f = f->next) {
        if (f->is_extern) continue;
        for (IrBlock *b = f->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next)
                if ((i->op == IR_CALL || i->op == IR_FUNC_REF) && tr_name_is(i->aux.callee, e->name)) return true;
    }
    return false;
}

// Line `line` of `path`, trimmed, into buf ("" when it cannot be read).
static void tr_source_line(const char *path, isize line, char *buf, size_t cap) {
    buf[0] = '\0';
    FILE *fp = path ? fopen(path, "r") : NULL;
    if (!fp) return;
    char row[512];
    for (isize k = 1; fgets(row, sizeof row, fp); k++) {
        if (k < line) { if (!strchr(row, '\n')) { int ch; while ((ch = fgetc(fp)) != EOF && ch != '\n') {} } continue; }
        char *s = row; while (*s == ' ' || *s == '\t') s++;
        size_t n = strcspn(s, "\r\n");
        while (n > 0 && (s[n-1] == ' ' || s[n-1] == '\t')) n--;
        snprintf(buf, cap, "%.*s", (int)n, s);
        break;
    }
    fclose(fp);
}

// What a waived operation is (lower.h ir_waivable, uw1): the index of tr_kinds, or -1.
static const char *tr_kinds[][2] = {
    { "dereference", "dereferences" },                       // a read or a write through a raw pointer
    { "index into a raw pointer", "indexes into a raw pointer" },
    { "pointer cast", "pointer casts" },
    { "direct variant read", "direct variant reads" },
    { "slice ownership cast", "slice ownership casts" },     // `s as mov T[]`, `mov s as T[]`
};
static int tr_waived_kind(const IrInstr *i) {
    switch (i->op) {
        case IR_LOAD: case IR_STORE: case IR_CALL: return 0;      // a call: a volatile access
        case IR_ELEM_PTR: case IR_MAKE_SLICE:      return 1;
        case IR_CAST:                              return i->result && i->result->type && i->result->type->kind == IRT_SLICE ? 4 : 2;
        case IR_SUM_PAYLOAD:                       return 3;
        default:                                   return -1;
    }
}

// `file` is the main source as main.c opens it; `proved` the obligations the judge proved, or -1
// when the range analysis decided them (--judge=vra).
static void ir_trust_report(IrFunc *mod, const char *file, long long proved, FILE *o) {
    fprintf(o, "trust report: %s\n", file ? file : "(input)");
    if (proved >= 0)
        fprintf(o, "  proved    %lld obligations, each by a certificate the checker accepted\n", proved);
    else
        fprintf(o, "  proved    every obligation, by the range analysis without certificates (--judge=vra)\n");

    int nbel = 0;
    for (IrFunc *e = mod; e; e = e->next) {
        if (!e->is_extern || e->volatile_access || !tr_used(mod, e)) continue;
        IrEffect row = e->has_declared_row ? e->declared_row : IR_EFFECT_TOP;
        const Decl *d = (const Decl *)e->src_decl;
        char at[160] = "";
        if (d && d->line > 0 && d->defining_module)
            snprintf(at, sizeof at, " (%.100s, Ln %ld)", d->defining_module, (long)d->line);
        else if (d && d->line > 0) snprintf(at, sizeof at, " (Ln %ld)", (long)d->line);
        fprintf(o, "  %s extern %.*s%s: its C body, and ", nbel++ ? "         " : "believed ",
                (int)e->name->length, e->name->name, at);
        if ((row & IR_EFFECT_TOP) == IR_EFFECT_TOP) { fprintf(o, "no effect beyond all of them\n"); continue; }
        fprintf(o, "that it");
        int k = 0;
        if (!(row & IR_EFFECT_DIVERGE)) fprintf(o, "%s ends", k++ ? "," : "");
        if (!(row & IR_EFFECT_IO))      fprintf(o, "%s does no input or output", k++ ? "," : "");
        if (!(row & IR_EFFECT_RAISES))  fprintf(o, "%s raises nothing", k++ ? "," : "");
        if (!(row & IR_EFFECT_ALLOC))   fprintf(o, "%s allocates nothing", k++ ? "," : "");
        fprintf(o, " (its declared row)\n");
    }
    for (IrFunc *f = mod; f; f = f->next) {
        if (f->is_extern) continue;
        isize ll = 0, lc = 0;                       // the last one listed: `assume P and Q` states two facts
        for (IrBlock *b = f->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next) {
                if (i->op != IR_ASSUME || i->aux.imm != 1 || (i->line == ll && i->col == lc)) continue;
                ll = i->line; lc = i->col;
                char src[200];
                const char *path = f->src_file ? f->src_file : file;
                tr_source_line(path, i->line, src, sizeof src);
                const IrName *fn = f->src_name ? f->src_name : f->name;
                fprintf(o, "  %s %s%sLn %ld, Col %ld in %.*s: %s\n", nbel++ ? "         " : "believed ",
                        f->src_file ? f->src_file : "", f->src_file ? " " : "", (long)i->line, (long)i->col,
                        (int)fn->length, fn->name, src[0] ? src : "an `assume`");
            }
    }
    for (IrFunc *f = mod; f; f = f->next) {                // the unwritten places `unsafe` handed out
        if (f->is_extern || f->incomplete) continue;
        di_mod = mod;
        Di *D = di_analyze(f);
        const IrName *fn = f->src_name ? f->src_name : f->name;
        for (int i = 0; i < D->nclaims; i++) {
            const DiClaim *c = &D->claims[i];
            const IrName *pn = c->base ? c->base->src_name : NULL;
            const IrFunc *g = c->callee ? di_find_func(c->callee) : NULL;
            const IrName *gn = g && g->src_name ? g->src_name : c->callee;
            fprintf(o, "  %s %s%sLn %ld, Col %ld in %.*s: ", nbel++ ? "         " : "believed ",
                    f->src_file ? f->src_file : "", f->src_file ? " " : "", (long)c->line, (long)c->col,
                    (int)fn->length, fn->name);
            fprintf(o, "%s'%.*s'", c->writes ? "" : "the address of ", pn ? (int)pn->length : 5, pn ? pn->name : "place");
            if (c->writes) fprintf(o, " is written by %.*s\n", gn ? (int)gn->length : 23, gn ? gn->name : "a call through a value");
            else fprintf(o, " is taken before it is written\n");
        }
        di_free(D);
    }
    if (!nbel) fprintf(o, "  believed  nothing\n");

    // waived: every `unsafe` block that waived an operation (its line), and how many, by kind
    int nw = 0;
    for (IrFunc *f = mod; f; f = f->next) {
        if (f->is_extern) continue;
        int32_t done[256]; int ndone = 0;
        for (IrBlock *b = f->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next) {
                if (!i->waived) continue;
                bool seen = false;
                for (int k = 0; k < ndone; k++) if (done[k] == i->waived) seen = true;
                if (seen || ndone == 256) continue;
                done[ndone++] = i->waived;
                int count[5] = { 0, 0, 0, 0, 0 };
                for (IrBlock *b2 = f->blocks; b2; b2 = b2->next)
                    for (IrInstr *j = b2->instrs; j; j = j->next) {
                        int kj = j->waived == i->waived ? tr_waived_kind(j) : -1;
                        if (kj >= 0) count[kj]++;
                    }
                fprintf(o, "  %s unsafe at %s%sLn %ld in %.*s:", nw++ ? "         " : "waived   ",
                        f->src_file ? f->src_file : "", f->src_file ? " " : "", (long)i->waived,
                        (int)(f->src_name ? f->src_name : f->name)->length, (f->src_name ? f->src_name : f->name)->name);
                int k2 = 0;
                for (int k = 0; k < 5; k++)
                    if (count[k]) fprintf(o, "%s %d %s", k2++ ? "," : "", count[k], tr_kinds[k][count[k] > 1]);
                bool ptr = count[0] || count[1] || count[2];
                fprintf(o, ";%s%s%s%s%s\n", ptr ? " each pointer is believed valid" : "", ptr && count[3] ? "," : "",
                        count[3] ? " each variant read is believed to be the one the value holds" : "",
                        (ptr || count[3]) && count[4] ? "," : "",
                        count[4] ? " the storage of each such slice is believed to be released exactly once" : "");
            }
    }
    if (!nw) fprintf(o, "  waived    nothing\n");
    fprintf(o, "  trusted code: the front end, the lowering, the analyses (linearity, borrow, definite initialisation, "
               "effects, footprint, and VRA for the disjointness of two borrows), the obligation generator, the checker, "
               "the layout and the C emitter, and the C compiler\n");
}

#endif /* LAIN_TRUST_REPORT_H */
