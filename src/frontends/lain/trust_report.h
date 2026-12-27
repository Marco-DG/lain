// trust_report.h — `lain --trust-report` (contracts plan 5.5): what an accepted program's guarantees
// rest on that the compiler did not prove.
//
// Three things are BELIEVED, and the language confines each to a place the programmer wrote:
//   - an `extern`'s C body and its effect row: the body cannot be read, so the row it declares is
//     taken as given (spec 17.2), and a row narrower than all effects is a belief, such as that the
//     function ends;
//   - an `assume`, a fact taken without proof, allowed only inside `unsafe` (spec 9);
//   - an `unsafe` block's waived proofs: its arithmetic is defined modulo 2^N, its indexing and
//     conversions are not proved, and every pointer it dereferences is believed valid (spec 18).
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

// The proof a waived operation would have owed, or NULL when it owed none.
static const char *tr_waived_kind(const IrInstr *i) {
    const IrType *rt = i->result ? i->result->type : NULL;
    switch (i->op) {
        case IR_ADD: case IR_SUB: case IR_MUL: case IR_NEG: case IR_SHL:
            return rt && rt->kind == IRT_INT ? "arithmetic" : NULL;
        case IR_SDIV: case IR_UDIV: case IR_SREM: case IR_UREM:
            return rt && rt->kind == IRT_INT ? "division" : NULL;
        case IR_ELEM_PTR: case IR_SUBSLICE:
            return "indexing";
        case IR_CAST: {
            const IrType *st = i->n_operands == 1 && i->operands[0] ? i->operands[0]->type : NULL;
            if (!rt || !st || rt->kind != IRT_INT || st->kind != IRT_INT) return NULL;
            bool fits = st->is_signed == rt->is_signed ? st->bits <= rt->bits : (!st->is_signed && st->bits < rt->bits);
            return fits ? NULL : "conversion";
        }
        default: return NULL;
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
    if (!nbel) fprintf(o, "  believed  nothing\n");

    // waived: every `unsafe` block (its line), and how many of its operations owed a proof, by kind
    int nw = 0;
    static const char *kinds[] = { "arithmetic", "division", "indexing", "conversion" };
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
                int count[4] = { 0, 0, 0, 0 };
                for (IrBlock *b2 = f->blocks; b2; b2 = b2->next)
                    for (IrInstr *j = b2->instrs; j; j = j->next) {
                        const char *kj = j->waived == i->waived ? tr_waived_kind(j) : NULL;
                        for (int k = 0; kj && k < 4; k++) if (!strcmp(kj, kinds[k])) count[k]++;
                    }
                fprintf(o, "  %s unsafe at %s%sLn %ld in %.*s:", nw++ ? "         " : "waived   ",
                        f->src_file ? f->src_file : "", f->src_file ? " " : "", (long)i->waived,
                        (int)(f->src_name ? f->src_name : f->name)->length, (f->src_name ? f->src_name : f->name)->name);
                int k2 = 0;
                for (int k = 0; k < 4; k++)
                    if (count[k]) fprintf(o, "%s %d %s", k2++ ? "," : "", count[k], kinds[k]);
                fprintf(o, "%s%s; any pointer it dereferences is believed valid\n",
                        k2 ? "" : " no checked operation", count[0] ? " (arithmetic defined modulo 2^N)" : "");
            }
    }
    if (!nw) fprintf(o, "  waived    nothing\n");
    fprintf(o, "  trusted code: the front end, the lowering, the obligation generator, the checker, and the C compiler\n");
}

#endif /* LAIN_TRUST_REPORT_H */
