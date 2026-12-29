#include "utils/common/def.h"
#include "utils/arena.h"
#include "utils/file.h"
#include "utils/common/system.h"
#include "utils/panic.h"

#include <unistd.h> /* chdir */

#include "lexer.h"
#include "parser.h"
#include "ast.h"
#include "ast_print.h"
#include "module.h"
#include "error.h"
#include "args.h"
#include "target.h"
#include "sema.h"
#include "frontends/lain/lower.h"
#include "analysis/linearity.h"
#include "analysis/borrow.h"
#include "analysis/definite_init.h"
#include "analysis/vra.h"
#include "analysis/report.h"
#include "ir/emit_c.h"
#include "ir/ghost.h"
#include "ir/wide.h"
#include "ir/nesting.h"   // a type nests at most LAIN_TYPE_NEST_MAX levels by value (E100)
#include "ir/interp.h"   // --interpret: the IR's semantics, executable (DECIDE-W step 1)
#include "ir/verify.h"   // tv1: the IR typing judgement, after lowering and before C
#include "analysis/judge_shadow.h"   // --judge=shadow: the proof engine's judge beside VRA (PE.6)
#include "analysis/own_shadow.h"     // --own-kernel=shadow: the ownership kernel beside linearity.h (ok1)
#include "ir/exchange.h"             // --emit-ir: the module's IR in the exchange grammar (ix1)
#include "analysis/judge_authority.h"   // --judge=authority: the judge decides (PE.10)
#include "static_eval.h"  // DECIDE-W step 2: module constants computed at compile time
#include "analysis/containment.h"   // --check-invariants: the analysis's states against a real run
#include "trust_report.h"   // --trust-report (contracts 5.5)
#include "assert_hint.h"   // an `assert` in a loop that would be proved as an `invariant` (contracts 2.5)

void expr_print_ast(Expr *expr, int depth);
void stmt_print_ast(Stmt *stmt, int depth);
void decl_print_ast(Decl *decl, int depth);
void print_ast(DeclList* decl_list, int depth); // Function prototype

// utility: turn "foo/bar/baz.ln" or "./foo/bar.ln" or "/foo/bar.ln"
//          → "foo.bar.baz"
static char *filepath_to_modname(Arena *arena, const char *path) {
    // 1) skip any leading "./", ".\", "/" or "\"
    const char *p = path;
    while ((p[0] == '.' && (p[1] == '/' || p[1] == '\\')) 
        || p[0] == '/' || p[0] == '\\') {
        if (p[0] == '/' || p[0] == '\\') {
            p += 1;
        } else {
            p += 2;  // skip "./" or ".\"
        }
    }

    // 2) determine length without the ".ln" extension
    size_t n = strlen(p);
    size_t end = (n > 3 && strcmp(p + n - 3, ".ln") == 0)
                 ? n - 3
                 : n;

    // 3) one dotted segment per path component, each an identifier. ★ The name was the path
    // with '/' turned into '.', and a dot INSIDE a component survived, so the name could not be
    // turned back into the path: `v1.2/a.ln` became `v1.2.a`, whose file is `v1/2/a.ln`, and the
    // root file was read from that (a different file, if one existed). The root is now read from
    // the path as given (module_root_file); the name only has to be a valid, distinct identifier
    // path, so any other character becomes '_' and a component starting with a digit gets one
    // in front (`1prog.ln` was refused: its constants mangled to C names starting with a digit).
    char *tmp = arena_push_many(arena, char, 2 * end + 1);
    size_t o = 0; bool seg_start = true;
    for (size_t i = 0; i < end; i++) {
        char c = p[i];
        if (c == '/' || c == '\\') { tmp[o++] = '.'; seg_start = true; continue; }
        bool ident = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        if (seg_start && c >= '0' && c <= '9') tmp[o++] = '_';
        tmp[o++] = ident ? c : '_';
        seg_start = false;
    }
    tmp[o] = '\0';
    return tmp;
}


int main(int argc, char **argv) {
    ii_param_writes_fn = vw_param_writes;   // the interpreter's exclusivity check: what the borrow check says f writes
    Arena ast_arena  = arena_new(memory_alloc, MEMORY_PAGE_MINIMUM_SIZE*4096);
    Arena _sema_arena = arena_new(memory_alloc, MEMORY_PAGE_MINIMUM_SIZE*4096);

    Args args = args_parse(argc, argv);
    // where this compiler was started, for the runs --try-invariants makes: main changes directory below
    static char start_cwd[4096];
    if (!getcwd(start_cwd, sizeof start_cwd)) start_cwd[0] = '\0';

    // C.2: read a certificate and print it back. The format's own test: emitting, parsing and
    // re-emitting must give the same text (tests/codegen/certificate_roundtrip.sh), because the
    // checker (C.3) reads what the compiler writes.
    if (args.certificate_roundtrip) {
        FILE *in = fopen(args.certificate_roundtrip, "r");
        if (!in) { fprintf(stderr, "lain: cannot open '%s'\n", args.certificate_roundtrip); return 1; }
        char err[256]; CertFunc *c = cert_parse(in, err, sizeof err); fclose(in);
        if (!c) { fprintf(stderr, "lain: %s: %s\n", args.certificate_roundtrip, err); return 1; }
        cert_print(c, stdout); cert_free(c);
        return 0;
    }
    // C.3a: the analysis checks these certificates instead of searching (vra.h, vra_check_rebuild).
    if (args.check_certificate) {
        FILE *in = fopen(args.check_certificate, "r");
        if (!in) { fprintf(stderr, "lain: cannot open '%s'\n", args.check_certificate); return 1; }
        char err[256]; vra_check_certs = cert_parse(in, err, sizeof err); fclose(in);
        if (!vra_check_certs && err[0]) { fprintf(stderr, "lain: %s: %s\n", args.check_certificate, err); return 1; }
        vra_check_mode = true;
    }
    // Opened before anything changes directory, so a relative path is the caller's.
    if (args.emit_certificate) {
        vra_cert_out = fopen(args.emit_certificate, "w");
        if (!vra_cert_out) { fprintf(stderr, "lain: cannot write '%s'\n", args.emit_certificate); return 1; }
    }
    // --emit-ir (ix1): opened here for the same reason; written after the analyses. A program the
    // front end refuses never has an IR, and leaves the file empty.
    static FILE *ir_x_out = NULL;
    if (args.emit_ir) {
        ir_x_out = fopen(args.emit_ir, "w");
        if (!ir_x_out) { fprintf(stderr, "lain: cannot write '%s'\n", args.emit_ir); return 1; }
    }

    // Initialize target config (host auto-detect unless --target= specified).
    target_init_for(args.target_triple);

    // A relative path that CLIMBS (`../m.ln`, `sub/../m.ln`) cannot name a module: the name is
    // the path with `/` turned into `.`, so `../m.ln` became the module `...m`, whose file is
    // `///m.ln`, and the driver could not open the program it was given. Made absolute against
    // the working directory, it takes the branch below exactly as `lain /abs/m.ln` does: the
    // same module name, the same emitted C.
    ir_emit_main_file = args.filename;              // #line names the program as given (I.100)
    ir_emit_line_directives = !args.no_line_directives;
    if (args.filename && args.filename[0] != '/' && args.filename[0] != '\\') {
        bool climbs = false;
        for (const char *p = args.filename; *p && !climbs; ) {
            const char *q = p;
            while (*q && *q != '/' && *q != '\\') q++;
            if (q - p == 2 && p[0] == '.' && p[1] == '.') climbs = true;
            p = *q ? q + 1 : q;
        }
        static char in_abs[4096];
        char cwd[4096];
        if (climbs && getcwd(cwd, sizeof cwd) &&
            (size_t)snprintf(in_abs, sizeof in_abs, "%s/%s", cwd, args.filename) < sizeof in_abs)
            args.filename = in_abs;
    }

    // C.1 fix: if the user passed an **absolute** path, chdir to its directory
    // so import-based module resolution keeps working. Relative paths are left
    // untouched — the project convention is to invoke lain from the repo root
    // with a relative path so that std/ resolves correctly.
    if (args.filename && args.filename[0] == '/') {
        // ★ ...but `-o` names a file relative to where the user IS, not to where the source is.
        // Resolved after the chdir, `lain /abs/src/x.ln -o out.c` wrote /abs/src/out.c — into
        // the source tree (probe files landed in tests/types/ this way, twice). Every other
        // compiler resolves -o against the working directory; so does this one now.
        static char out_abs[4096];
        if (args.output_file && args.output_file[0] != '/') {
            char cwd[4096];
            if (getcwd(cwd, sizeof cwd) &&
                (size_t)snprintf(out_abs, sizeof out_abs, "%s/%s", cwd, args.output_file) < sizeof out_abs)
                args.output_file = out_abs;
        }
        const char *fname = args.filename;
        const char *last_sep = NULL;
        for (const char *p = fname; *p; p++) {
            if (*p == '/' || *p == '\\') last_sep = p;
        }
        if (last_sep && last_sep != fname) {
            size_t dirlen = (size_t)(last_sep - fname);
            char dirbuf[4096];
            if (dirlen < sizeof(dirbuf)) {
                memcpy(dirbuf, fname, dirlen);
                dirbuf[dirlen] = '\0';
                if (chdir(dirbuf) != 0) {
                    fprintf(stderr, "lain: cannot chdir to '%s' for module resolution.\n", dirbuf);
                    return 1;
                }
                // An import's file is now relative to this directory, not to the C compiler's.
                static char import_dir[4096];
                memcpy(import_dir, dirbuf, dirlen + 1);
                ir_emit_import_dir = import_dir;
                args.filename = (char *)(last_sep + 1);
            }
        }
    }

    // derive a nice “foo.bar” module‑name from the filename
    // (strip “.ln” and turn “/” into “.”)
    char *modname = filepath_to_modname(&ast_arena, args.filename);

    module_root_file = args.filename;   // read the program from the path given, not from its name
    // NULL is the program with no declarations: a file it cannot open has already been reported,
    // and the root module is never one already loaded. It compiles to a module with nothing in it,
    // as a program without `main` compiles. It was refused as "Could not load root module", with
    // no code, which blamed a file that loaded fine.
    DeclList *program = load_module(&ast_arena, modname);

    if (args.dump_ast) {
        printf("\n\n#### AST ####\n");
        print_ast(program, 0);
        return 0;
    }
    // ── THE LEGACY SEAMS, NOW PERMANENT ──────────────────────────────────────────────────
    // These used to be conditional on `--engine=ir`, standing the old AST checks down so the
    // sovereign engine could speak (the old one exit()s first, so leaving both on meant the
    // new verdict was never heard). The old checks are DELETED as of 2026-09-23 — ownership,
    // borrows, definite assignment, bounds, overflow and termination are the IR's, and have
    // been the default since 2026-09-08.
    //
    // The flags remain only because a few blocks inside sema.h and typecheck.h still read
    // them; they are set unconditionally, so those blocks are now unreachable. They are the
    // last of the old engine and are marked for removal as a unit.
    //
    // ★ `--engine=legacy` IS GONE, and removing it was not tidiness. The flag selected passes
    // that no longer exist, so it would have silently compiled with NO ownership, bounds or
    // overflow checking at all — a fail-open with a friendly name. A flag whose implementation
    // has been deleted must be deleted with it.

    vra_dump_enabled = args.dump_octagon;
    vra_dump_measures_enabled = args.dump_measures && !args.judge_authority;   // VRA decides nothing then
    jau_dump_measures = args.dump_measures && args.judge_authority;           // the judge's rankings


    // sema = resolve identifiers → you’d call:
    // --try-invariants=L:C:N (assert_hint.h): this run tries an assert as its loop's invariant,
    // written into the AST before sema so that it is checked as one the programmer wrote
    long try_n = 0;
    if (args.try_invariant && !ah_inject(program, modname, args.try_invariant, &ast_arena, &try_n)) return 4;
    ah_program = program; ah_modname = modname;
    ir_diag_assert_loop = ah_assert_loop;
    sema_resolve_module(program, modname, &_sema_arena);

    // ── E106, AND IT USED TO LIVE IN THE BACKEND ─────────────────────────────────────────
    // "use of undeclared identifier" was raised by src/emit/expr.h, which was fine only while
    // the AST emitter was the one backend: with the C emitted from the IR, that code never
    // runs, the program is ACCEPTED, and `void v0;` goes to the C compiler. A guarantee that
    // holds in one backend and not the other is not a guarantee of the language.
    //
    // It runs HERE — after resolution, monomorphization and UFCS, before any analysis — for
    // the reason its old comment gave: earlier than this, an unbound name is not yet evidence.
    // Before the analyses, because an undeclared name makes a function unjudgeable, and the
    // sovereign engine was reporting `return x + missing` as "arithmetic is not provably free
    // of overflow" — a confusing message about the wrong thing (src/ir/lower.h marks the
    // function incomplete for exactly this, and that seam stays as the fail-closed backstop).
    // The same walk enforces spec 9's rule that control cannot leave a deferred statement (E138).
    if (sema_check_undeclared(program, args.filename)) { sema_destroy(); return 1; }
    // W001, W002 (sema/unused.h): a name never read, a `var` never changed. Warnings only.
    sema_warn_unused(program, modname, args.filename);

    // ── STAGE 3.5, THE SPLIT ─────────────────────────────────────────────────────────────
    // `--engine=ir` makes the SOVEREIGN IR analyses authoritative for what they actually
    // cover — ownership/linearity, borrows, definite assignment, and the numeric obligations
    // (bounds, overflow, division) — by standing the legacy checks down and reporting the new
    // engine's findings instead. Resolution and typing still come from sema, and the backend
    // is still the old emitter: this is deliberately a SPLIT, not a switchover. The analyses
    // are ready to be authoritative; the backend has not yet earned the proofs (Stage IV).
    static Arena ir_arena;
    IrFunc *ir_mod = NULL;
    bool layout_reported = false;
    if (args.engine_ir) {
        ir_arena = arena_new(memory_alloc, MEMORY_PAGE_MINIMUM_SIZE*4096);
        // DECIDE-W step 2: a module constant that calls a function is computed now, by the
        // program's own semantics, and becomes a literal before the module is lowered for real.
        // --judge=authority (PE.10): DIVERGE is read from the effect row, before static evaluation
        // asks for it (effects.h, ir_effects_row_only)
        if (args.judge_authority) ir_effects_row_only = true;
        { static Arena se_arena; se_arena = arena_new(memory_alloc, MEMORY_PAGE_MINIMUM_SIZE*4096);
          // under the judge, what static evaluation runs is the judge's to decide, with the module:
          // a run from one input that traps or does not end refuses it anyway, and one that ends
          // gives the constant, while the judge's verdict on the function stands (report.h)
          ir_report_numeric_later = args.judge_authority;
          int se = ir_static_eval_module(program, args.filename, &se_arena);
          ir_report_numeric_later = false;
          if (se) { sema_destroy(); return 1; } }
        IrFunc *mod = ir_lower_module(program, &ir_arena);
        ir_mod = mod;
        // Before anything walks a type: every walk's cap is above this limit.
        if (ir_type_nest_verify_module(mod, args.filename)) { sema_destroy(); return 1; }
        if (ir_ghost_verify_module(mod)) { sema_destroy(); return 70; }   // contracts: non-interference
        if (ir_wide_verify_module(mod))  { sema_destroy(); return 70; }   // Phase 7: a wide value stays in its expression
        if (ir_type_verify_module(mod))  { sema_destroy(); return 70; }   // tv1: every instruction is well typed
        if (getenv("LAIN_TV_STOP")) { sema_destroy(); return 0; }       // measurement: lowering and its check only
        // How each sum is represented, from the one decision (layout.h), before any analysis:
        // a `T | markers` union that would need a tag is refused here (E064).
        if (ir_emit_layout_report(mod, &ir_arena, args.dump_niche, args.filename)) { sema_destroy(); return 1; }
        if (ir_check_readonly_args(mod, args.filename)) { sema_destroy(); return 1; }
        if (ir_check_extern_callbacks(mod, args.filename)) { sema_destroy(); return 1; }
        layout_reported = true;
        lin_mod = mod; bor_loan_mod = mod; vra_mod = mod;
        // ★ AN UNMODELLED CONSTRUCT IS REPORTED FIRST. Lowering turns one into an OPAQUE — an
        // unknown value — so the function is still analysed, and every finding that depends on
        // that unknown is reported: an overflow, a loop that cannot be shown to end, an index.
        // The opaque itself was refused only at emission, which a program with findings never
        // reaches, so the cause was never printed. A module-scope `[0 for i in 0..256]` made
        // E011 and E086 appear on correct loops elsewhere in the file and said nothing at its own
        // line. Nothing can be emitted for such a program anyway: name the cause and stop. The
        // same holds for a function lowering marked `incomplete` (unmodelled control flow); it
        // used to be skipped here with a note and then EMITTED, its checks never run.
        // A function written in an IMPORTED module reports against that module's file (I.98): its
        // module path `a.b` is the file `a/b.ln`, relative to where the compile runs, which is
        // where the module was loaded from.
        ir_mark_imported(mod, modname);
        if (ir_emit_refuse_opaque(mod, args.filename)) { sema_destroy(); return 1; }
        // The written rows (E011, E130), first: what a function may do decides what its callers owe.
        { int rows = 0;
          for (IrFunc *f = mod; f; f = f->next) {
              if (f->is_extern) continue;
              Decl *sd = (Decl *)f->src_decl;
              ir_diag_excerpt = (sd && (!sd->defining_module || strcmp(sd->defining_module, modname) == 0))
                                ? diagnostic_show_line : NULL;
              rows += ir_report_effects(f, mod, sd && sd->as.function_decl.effects_declared
                                                    ? ir_row_of(sd->as.function_decl.effects_bound) : 0,
                                        args.filename, sd ? sd->line : 0, sd ? sd->col : 0);
          }
          ir_diag_excerpt = NULL;
          if (rows) { sema_destroy(); return 1; } }
        int found = 0;
        // --judge=authority (PE.10): the judge runs once on the module, and its records, not VRA's
        // checks, are each function's numeric and termination findings (report.h's hook). A compiler
        // bug it reports (a refused function, a certificate it cannot check, unstable claims) refuses
        // the program as an internal error: nothing it has not proved is emitted.
        if (args.judge_authority) {
            if (!judge_authority_run(mod)) {
                fprintf(stderr, "internal error: the judge: %s; refusing to emit\n", jau_internal);
                sema_destroy(); return 70;
            }
            ir_report_numeric_hook = judge_authority_report;
            ir_report_vra_hook = jau_take_vra;
        }
        for (IrFunc *f = mod; f; f = f->next) {
            if (f->is_extern) continue;
            // The source excerpt reads the main file's text, so only a function defined there
            // gets one; an imported module's finding keeps the bare `-->` line, not a wrong line.
            Decl *sd = (Decl *)f->src_decl;
            ir_diag_excerpt = (sd && (!sd->defining_module || strcmp(sd->defining_module, modname) == 0))
                              ? diagnostic_show_line : NULL;
            ir_diag_mark = ir_diag_excerpt ? diagnostic_show_mark : NULL;
            found += ir_report_findings(f, mod, args.filename, args.engine_ir_numeric);
            // ok2: the ownership kernel enforces its linearity rules beside linearity.h (own_shadow.h)
            if (!args.own_kernel_shadow) found += own_enforce_func(f, mod, args.filename, ir_report_own_prior);
        }
        ir_diag_excerpt = NULL; ir_diag_mark = NULL;
        if (args.judge_authority) { ir_report_vra_hook = NULL; jau_vra_release(); }   // any the report did not take
        // --judge=shadow (PE.6): the judge on the same module, every disagreement with VRA reported;
        // on refused programs too, which is where a replacement prover's wrong facts would matter
        if (args.judge_shadow) judge_shadow_module(mod);
        // --own-kernel=shadow (ok1): the ownership kernel on the same module, every function where it
        // and linearity.h disagree reported; on refused programs too, as the judge's shadow is
        if (args.own_kernel_shadow) own_shadow_module(mod, false);
        // --emit-ir (ix1): the module as the analyses and the kernels judged it, refused or not
        if (ir_x_out) {
            bool wrote = ir_exchange_write(mod, ir_data_objects, ir_x_out);
            if (fclose(ir_x_out) != 0) wrote = false;
            ir_x_out = NULL;
            if (!wrote) { fprintf(stderr, "lain: cannot write the IR to '%s'\n", args.emit_ir); sema_destroy(); return 1; }
        }
        // --dump-effects: the IR's row (I.143), for what this file defines and the instances it
        // made of generic functions defined elsewhere, after the analyses that decide DIVERGE.
        if (args.dump_effects)
            for (IrFunc *f = mod; f; f = f->next) {
                Decl *sd = (Decl *)f->src_decl;
                bool here = !sd || !sd->defining_module || strcmp(sd->defining_module, modname) == 0;
                for (MonoInst *mi = g_mono_insts; !here && mi; mi = mi->next) if (mi->inst == sd) here = true;
                if (here) ir_dump_effects_row(f, mod);
            }
        if (args.judge_authority && jau_internal[0]) { sema_destroy(); return 70; }   // a compiler bug, not a verdict
        // the run that tries an assert as an invariant answers here, in its exit status (assert_hint.h)
        if (args.try_invariant) { sema_destroy(); return ah_verdict(found, try_n); }
        if (found && args.try_invariants) ah_try_all(argc, argv, start_cwd, found);
        if (found && !args.check_contracts) { sema_destroy(); return 1; }
        if (found) fprintf(stderr, "lain --check-contracts: the program is refused (above); it runs anyway, "
                                   "every operation and every contract checked as it goes\n");
        if (!found && ir_require_verdicts(mod)) { sema_destroy(); return 70; }
        if (!found && args.trust_report)
            ir_trust_report(mod, args.filename, args.judge_authority ? (long long)jau_nproved : -1, stdout);
        if (args.interpret) {             // run it instead of emitting it; the status is the program's
            ii_check_contracts = args.check_contracts;
            if (args.check_invariants) { vra_mod = mod; ii_on_block = ct_on_block; }
            int st = ir_interpret_module(mod, args.filename);
            if (args.check_invariants && getenv("LAIN_CONTAINMENT_TRACE"))
                fprintf(stderr, "check-invariants: %ld block entries checked against %ld constraints\n", ct_checked, ct_constraints);
            sema_destroy();
            return st;
        }
    }

    // ── THE BACKEND ──────────────────────────────────────────────────────────────────────
    // The C is emitted from the IR (src/ir/emit_c.h). `src/emit/`, the AST emitter, was
    // DELETED on 2026-09-23 after its answers were recorded: tests/BASELINE.txt holds, for
    // every corpus program, what it printed, its exit code, and how every type it declared was
    // REPRESENTED — generated from that backend while it still existed, then verified against
    // this one (behaviour identical; two programs this backend compiles and that one could
    // not). `baseline_gate.sh` keeps asking those questions with the implementation gone.
    if (!ir_mod) {
        ir_arena = arena_new(memory_alloc, MEMORY_PAGE_MINIMUM_SIZE*4096);
        ir_mod = ir_lower_module(program, &ir_arena);
        if (ir_type_nest_verify_module(ir_mod, args.filename)) { sema_destroy(); return 1; }
    }
    if (!layout_reported && ir_emit_layout_report(ir_mod, &ir_arena, args.dump_niche, args.filename)) {
        sema_destroy(); return 1;
    }
    // Refuse BEFORE opening the file: a backend that cannot represent a construct says so,
    // rather than leaving a half-written .c that happens to compile (see ir_emit_refuse_opaque
    // — a zero of the right type is not a diagnosable failure).
    if (ir_emit_refuse_opaque(ir_mod, args.filename)) { sema_destroy(); return 1; }
    FILE *out = fopen(args.output_file, "w");
    if (!out) { fprintf(stderr, "lain: cannot open '%s' for writing.\n", args.output_file); sema_destroy(); return 1; }
    ir_erase_lemma_calls(ir_mod);     // and so are lemma calls (contracts plan 4.3, analysis/effects.h)
    ir_strip_ghost(ir_mod);           // contracts are erased: the C is the program's without them
    if (ir_type_verify_module(ir_mod)) { fclose(out); sema_destroy(); return 70; }   // tv1: what the backend gets is well typed
    if (!args.check_erasure) {
        ir_emit_module_c(ir_mod, out, &ir_arena);
        fclose(out);
    } else {
        // --check-erasure: the C is emitted once into a temporary file and copied to the output
        // from there. The same program without its contracts is lowered again (no analysis runs on
        // it) and emitted into a second; the two must be byte-identical. Comparing the temporary
        // files, never the output, keeps the check right for any `-o` (a pipe, /dev/null).
        FILE *t1 = tmpfile(), *t2 = tmpfile();
        if (!t1 || !t2) { fprintf(stderr, "internal error: --check-erasure: no temporary file\n"); sema_destroy(); return 70; }
        ir_emit_module_c(ir_mod, t1, &ir_arena);
        rewind(t1);
        for (int ch; (ch = fgetc(t1)) != EOF; ) fputc(ch, out);
        fclose(out);
        for (DeclList *dl = program; dl; dl = dl->next)
            if (dl->decl && (dl->decl->kind == DECL_FUNCTION || dl->decl->kind == DECL_EXTERN_FUNCTION)) {
                dl->decl->as.function_decl.pre_contracts = NULL;
                dl->decl->as.function_decl.post_contracts = NULL;
            }
        static Arena ar2; ar2 = arena_new(memory_alloc, MEMORY_PAGE_MINIMUM_SIZE*4096);
        ir_no_asserts = true;
        IrFunc *m2 = ir_lower_module(program, &ar2);
        ir_no_asserts = false;
        ir_mark_imported(m2, modname);  // as the first lowering was: an imported function's #line
        ir_erase_lemma_calls(m2);
        ir_strip_ghost(m2);
        if (ir_type_verify_module(m2)) { fclose(t1); fclose(t2); sema_destroy(); return 70; }   // tv1, as for the output
        ir_emit_module_c(m2, t2, &ar2);
        rewind(t1); rewind(t2);
        bool same = true;
        for (int c1 = 0, c2 = 0; same && (c1 != EOF || c2 != EOF); ) {
            c1 = fgetc(t1); c2 = fgetc(t2);
            if (c1 != c2) same = false;
        }
        fclose(t1); fclose(t2);
        if (!same) { fprintf(stderr, "internal error: --check-erasure: the C differs from the program's without its contracts\n");
                     sema_destroy(); return 70; }
    }
    sema_destroy();

    return 0;
}
