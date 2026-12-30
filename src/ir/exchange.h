#ifndef LAIN_IR_EXCHANGE_H
#define LAIN_IR_EXCHANGE_H
// exchange.h — `--emit-ir <file>`: the module's Lain-IR as text, COMPLETE, in a versioned grammar
// meant to be read by programs (ix1). dump.h is for people and leaves things out (struct fields,
// every ownership flag, most of `aux`). This one prints every field of the program that any check
// or the interpreter reads, so that a second implementation can judge the same IR: first the Lean
// reference checkers of local/internal/design/lean_model.md, which parse this grammar.
//
// What is NOT printed: facts the analyses COMPUTE (effect rows, write and retain footprints,
// return-borrow masks, loop headers, ranges). They are claims about the program, not the program,
// and a checker gets them as witnesses it checks. A field that only diagnostics read (a value's
// column) is printed where cheap, never relied on.
//
// THE GRAMMAR, version 1. Tokens are separated by one space; a line is one item. STR is a quoted
// string: `"`, `\` and every byte outside 0x20..0x7e are written as `\"`, `\\` and `\xHH`. N is a
// decimal integer (int64), H a C99 hexadecimal float (`%a`). T is a type `t<k>`, V a value
// `v<id>` (ids are the IR's own, dense per function), B a block `b<id>`. `-` stands for "none".
// A type line is one IR type OBJECT: two equal types made apart (each use of a struct can make
// its own) are two lines, so a reader compares types by their lines, never by their names.
//
//   file   := "lain-ir 1" NL type* data* func* "end-module" NL
//   type   := "type" T KIND tattr* NL            (a type may name types defined after it)
//     KIND := int | bool | float | ptr | slice | array | struct | sum | func | vector | unit
//           | never | zint
//     tattr:= "bits" N | "signed" | "fbits" N | "elem" T | "mut" | "raw" | "volatile"
//           | "borrowed" | "linear" | "sentinel" | "row" ROW | "modes" MODES | "len" N
//           | "refine" N N | "ne" N
//           | "name" STR | "packed" | "ordered" | "backing" N | "niche"
//           | "fields" N (STR|-) (T|-) ...       (struct: its fields; sum: its variants and each
//                                                 variant's payload struct, `-` for none; func:
//                                                 its parameter types, names `-`)
//     ROW  := "-" | EFF ("," EFF)*,  EFF := write | diverge | raises | io | alloc
//     MODES:= "-" | MODE ("," MODE)*,  MODE := mov | shared | var   (func: each parameter's mode,
//                                                 in order; a call through the pointer moves or
//                                                 lends each argument as it says: fm1)
//   data   := "data" STR T "lo" N "hi" N "vals" N N*      (a static array: its name, its type,
//                                                          the least and greatest element, then
//                                                          the count and the elements)
//   func   := "func" STR fattr* NL param* block* "end" NL
//     fattr:= "pure" | "proc" | "extern" | "variadic" | "noreturn" | "cold" | "hot"
//              (an `extern` function has no `entry` and no blocks)
//           | "allocator" | "volatile" N | "declared-row" ROW | "ret" T | "values" N
//           | "blocks" N | "entry" B | "incomplete" STR | "retborrow" N   (a written annotation)
//   param  := "  param" VAL ["var"] NL       (`var`: declared so; the type of an array or a slice
//                                             does not say it)
//   VAL    := V T ["owns"] ["ghost"] ["name" STR]
//   block  := "  block" B NL instr* term
//   instr  := "    " [VAL "="] OP "(" V* ")" iattr* "@" N ":" N NL
//     OP   := the names of ir_x_op below
//     iattr:= "imm" N | "fimm" H | "cmp" CMP | "cast" CAST | "ty" T | "field" N | "width" N
//           | "callee" STR | "str" STR "len" N | "variant" N "pfield" N | "writes" (0|1)
//           | "why" STR | "phi" (V B)+ | "wrap" WRAP | "unchecked" | "measure" | "waived" N
//           | "in-unsafe" | "ghost" | "source-as" | "seal" N | "data" STR | "ro" N
//     CMP  := eq | ne | slt | sle | sgt | sge | ult | ule | ugt | uge
//     CAST := zext | sext | trunc | itof | ftoi | bitcast | ptr | exact
//     WRAP := modular | saturate | exact            (`check`, the default, is not written)
//   term   := "    term" (br B | br_cond V B B | ret (V|-) | unreachable | switch V B (N B)*)
//              ["unchecked"] ["hint" N] "@" N ":" N NL
// A φ node is an instr whose OP is `phi`, with its (value, predecessor) pairs in `phi`.
// `callee -` on a `call`: an indirect call, the callee value is the first operand.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ir.h"

typedef struct { const IrType **key; int32_t *id; int32_t n, cap; const IrType **order; int32_t norder; bool oom; } IrXTypes;

static uint64_t ir_x_hash(const void *p) { uint64_t h = (uint64_t)(uintptr_t)p; h ^= h >> 33; h *= 0xff51afd7ed558ccdULL; h ^= h >> 33; return h; }
static int32_t ir_x_type_id(IrXTypes *T, const IrType *t);
static void ir_x_type_add(IrXTypes *T, const IrType *t) { if (t) (void)ir_x_type_id(T, t); }
// The type's number, given on first sight; its parts are numbered after it.
static int32_t ir_x_type_id(IrXTypes *T, const IrType *t) {
    if (!t || T->oom) return -1;
    if (2 * (T->n + 1) > T->cap) {
        int32_t cap = T->cap ? 2 * T->cap : 256;
        const IrType **k = calloc((size_t)cap, sizeof *k); int32_t *v = calloc((size_t)cap, sizeof *v);
        const IrType **o = realloc(T->order, sizeof *o * (size_t)cap);
        if (!k || !v || !o) { free(k); free(v); if (o) T->order = o; T->oom = true; return -1; }
        T->order = o;
        for (int32_t i = 0; i < T->cap; i++) if (T->key[i]) {
            uint64_t j = ir_x_hash(T->key[i]) & (uint64_t)(cap - 1);
            while (k[j]) j = (j + 1) & (uint64_t)(cap - 1);
            k[j] = T->key[i]; v[j] = T->id[i];
        }
        free(T->key); free(T->id); T->key = k; T->id = v; T->cap = cap;
    }
    uint64_t j = ir_x_hash(t) & (uint64_t)(T->cap - 1);
    while (T->key[j]) { if (T->key[j] == t) return T->id[j]; j = (j + 1) & (uint64_t)(T->cap - 1); }
    T->key[j] = t; T->id[j] = T->norder; T->n++;
    T->order[T->norder++] = t;
    int32_t me = T->id[j];
    ir_x_type_add(T, t->elem);
    for (int i = 0; i < t->n_fields && t->fields; i++) ir_x_type_add(T, t->fields[i]);
    return me;
}

static void ir_x_str(FILE *o, const char *s, isize n) {
    fputc('"', o);
    for (isize i = 0; s && i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') { fputc('\\', o); fputc(c, o); }
        else if (c < 0x20 || c > 0x7e) fprintf(o, "\\x%02X", c);
        else fputc(c, o);
    }
    fputc('"', o);
}
static void ir_x_name(FILE *o, const IrName *n) { if (n) ir_x_str(o, n->name, n->length); else fputc('-', o); }
static void ir_x_row(FILE *o, IrEffect r) {
    if (!r) { fputc('-', o); return; }
    static const struct { unsigned bit; const char *name; } E[] = {
        { IR_EFFECT_UNMODELLED_WRITE, "write" }, { IR_EFFECT_DIVERGE, "diverge" },
        { IR_EFFECT_RAISES, "raises" }, { IR_EFFECT_IO, "io" }, { IR_EFFECT_ALLOC, "alloc" } };
    bool first = true;
    for (size_t i = 0; i < sizeof E / sizeof E[0]; i++)
        if (r & E[i].bit) { fprintf(o, "%s%s", first ? "" : ",", E[i].name); first = false; }
}
// A function type's parameter modes (fm1, ir_fn_param_mode), one per parameter: `-` for none.
static void ir_x_modes(FILE *o, const IrType *t) {
    if (t->n_fields <= 0) { fputc('-', o); return; }
    for (int k = 0; k < t->n_fields; k++) {
        IrParamMode m = ir_fn_param_mode(t, k);
        fprintf(o, "%s%s", k ? "," : "", m == IR_PMODE_VAR ? "var" : m == IR_PMODE_SHARED ? "shared" : "mov");
    }
}
static void ir_x_type_ref(FILE *o, IrXTypes *T, const IrType *t) {
    int32_t k = ir_x_type_id(T, t);
    if (k < 0) fputc('-', o); else fprintf(o, "t%d", k);
}
static const char *ir_x_kind(IrTypeKind k) {
    switch (k) {
        case IRT_INT: return "int"; case IRT_BOOL: return "bool"; case IRT_FLOAT: return "float";
        case IRT_PTR: return "ptr"; case IRT_SLICE: return "slice"; case IRT_ARRAY: return "array";
        case IRT_STRUCT: return "struct"; case IRT_SUM: return "sum"; case IRT_FUNC: return "func";
        case IRT_VECTOR: return "vector"; case IRT_UNIT: return "unit"; case IRT_NEVER: return "never";
        case IRT_ZINT: return "zint";
    }
    return "?";
}
static void ir_x_type_line(FILE *o, IrXTypes *T, int32_t k) {
    const IrType *t = T->order[k];
    fprintf(o, "type t%d %s", k, ir_x_kind(t->kind));
    if (t->kind == IRT_INT) fprintf(o, " bits %d%s", t->bits, t->is_signed ? " signed" : "");
    if (t->kind == IRT_FLOAT) fprintf(o, " fbits %d", t->float_bits);
    if (t->elem) { fputs(" elem ", o); ir_x_type_ref(o, T, t->elem); }
    if (t->ptr_mut) fputs(" mut", o);
    if (t->is_raw) fputs(" raw", o);
    if (t->is_volatile) fputs(" volatile", o);
    if (t->borrowed) fputs(" borrowed", o);
    if (t->linear) fputs(" linear", o);
    if (t->sentinel) fputs(" sentinel", o);
    if (t->kind == IRT_FUNC) { fputs(" row ", o); ir_x_row(o, t->fn_row); fputs(" modes ", o); ir_x_modes(o, t); }
    if (t->kind == IRT_ARRAY || t->kind == IRT_VECTOR) fprintf(o, " len %lld", (long long)t->array_len);
    __int128 lo, hi;
    if (t->has_refine && ir_int_ends(t, &lo, &hi)) {
        fprintf(o, " refine %lld ", (long long)lo);
        if (hi < 0) fprintf(o, "%lld", (long long)hi); else fprintf(o, "%llu", (unsigned long long)hi);
    }
    if (t->has_ne) fprintf(o, " ne %lld", (long long)t->refine_ne);
    if (t->sname) { fputs(" name ", o); ir_x_name(o, t->sname); }
    if (t->packed_decl) fputs(" packed", o);
    if (t->ordered_decl) fputs(" ordered", o);
    if (t->sum_backing_bits) fprintf(o, " backing %d", t->sum_backing_bits);
    if (t->sum_niche_mandatory) fputs(" niche", o);
    if (t->n_fields > 0 && t->fields) {
        fprintf(o, " fields %d", t->n_fields);
        for (int i = 0; i < t->n_fields; i++) {
            fputc(' ', o); ir_x_name(o, t->field_names ? t->field_names[i] : NULL);
            fputc(' ', o); ir_x_type_ref(o, T, t->fields[i]);
        }
    }
    fputc('\n', o);
}

static const char *ir_x_op(IrOp op) {
    switch (op) {
        case IR_CONST: return "const"; case IR_CAST: return "cast";
        case IR_ADD: return "add"; case IR_SUB: return "sub"; case IR_MUL: return "mul";
        case IR_SDIV: return "sdiv"; case IR_UDIV: return "udiv"; case IR_SREM: return "srem";
        case IR_UREM: return "urem"; case IR_NEG: return "neg"; case IR_AND: return "and";
        case IR_OR: return "or"; case IR_XOR: return "xor"; case IR_SHL: return "shl";
        case IR_LSHR: return "lshr"; case IR_ASHR: return "ashr"; case IR_BNOT: return "bnot";
        case IR_CTZ: return "ctz"; case IR_CLZ: return "clz"; case IR_POPCOUNT: return "popcount";
        case IR_SIZEOF: return "sizeof"; case IR_ALIGNOF: return "alignof"; case IR_ICMP: return "icmp";
        case IR_ALLOCA: return "alloca"; case IR_LOAD: return "load"; case IR_STORE: return "store";
        case IR_VEC_MOVEMASK: return "vec_movemask"; case IR_VEC_SHUFFLE: return "vec_shuffle";
        case IR_FIELD_PTR: return "field_ptr"; case IR_ELEM_PTR: return "elem_ptr";
        case IR_SLICE_LEN: return "slice_len"; case IR_SLICE_DATA: return "slice_data";
        case IR_MAKE_SLICE: return "make_slice"; case IR_SEQ_EQ: return "seq_eq";
        case IR_SUBSLICE: return "subslice"; case IR_ARRAY_NEW: return "array_new";
        case IR_STR_CONST: return "str_const"; case IR_STRUCT_NEW: return "struct_new";
        case IR_SUM_NEW: return "sum_new"; case IR_SUM_TAG: return "sum_tag";
        case IR_SUM_PAYLOAD: return "sum_payload"; case IR_FUNC_REF: return "func_ref";
        case IR_CALL: return "call"; case IR_SHAPE: return "shape"; case IR_INIT: return "init";
        case IR_BORROW: return "borrow"; case IR_BORROW_END: return "borrow_end";
        case IR_OPAQUE: return "opaque"; case IR_ASSUME: return "assume"; case IR_ASSERT: return "assert";
        case IR_CONSUME: return "consume"; case IR_QVAR: return "qvar"; case IR_FORALL: return "forall";
        case IR_PHI: return "phi";
    }
    return "?";
}
static const char *ir_x_cmp(IrCmp c) {
    switch (c) {
        case IR_CMP_EQ: return "eq"; case IR_CMP_NE: return "ne"; case IR_CMP_SLT: return "slt";
        case IR_CMP_SLE: return "sle"; case IR_CMP_SGT: return "sgt"; case IR_CMP_SGE: return "sge";
        case IR_CMP_ULT: return "ult"; case IR_CMP_ULE: return "ule"; case IR_CMP_UGT: return "ugt";
        case IR_CMP_UGE: return "uge";
    }
    return "?";
}
static const char *ir_x_cast(IrCastKind c) {
    switch (c) {
        case IR_CAST_ZEXT: return "zext"; case IR_CAST_SEXT: return "sext"; case IR_CAST_TRUNC: return "trunc";
        case IR_CAST_ITOF: return "itof"; case IR_CAST_FTOI: return "ftoi"; case IR_CAST_BITCAST: return "bitcast";
        case IR_CAST_PTR: return "ptr"; case IR_CAST_EXACT: return "exact";
    }
    return "?";
}
static void ir_x_val(FILE *o, IrXTypes *T, const IrValue *v) {
    if (!v) { fputc('-', o); return; }
    fprintf(o, "v%d ", v->id); ir_x_type_ref(o, T, v->type);
    if (v->owns) fputs(" owns", o);
    if (v->ghost) fputs(" ghost", o);
    if (v->src_name) { fputs(" name ", o); ir_x_name(o, v->src_name); }
}
static void ir_x_instr(FILE *o, IrXTypes *T, const IrInstr *x) {
    fputs("    ", o);
    if (x->result) { ir_x_val(o, T, x->result); fputs(" = ", o); }
    fprintf(o, "%s (", ir_x_op(x->op));
    for (int k = 0; k < x->n_operands; k++) {
        if (k) fputc(' ', o);
        if (x->operands && x->operands[k]) fprintf(o, "v%d", x->operands[k]->id); else fputc('-', o);
    }
    fputc(')', o);
    switch (x->op) {
        case IR_CONST:
            if (x->result && x->result->type && x->result->type->kind == IRT_FLOAT) fprintf(o, " fimm %a", x->aux.fimm);
            else fprintf(o, " imm %lld", (long long)x->aux.imm);
            break;
        case IR_CAST: fprintf(o, " cast %s", ir_x_cast(x->aux.cast_kind)); break;
        case IR_ICMP: fprintf(o, " cmp %s", ir_x_cmp(x->aux.cmp)); break;
        case IR_ALLOCA: case IR_SIZEOF: case IR_ALIGNOF: fputs(" ty ", o); ir_x_type_ref(o, T, x->aux.alloca_ty); break;
        case IR_FIELD_PTR: fprintf(o, " field %d", x->aux.field_idx); break;
        case IR_ELEM_PTR: fprintf(o, " width %d", x->aux.elem_width); break;
        case IR_CALL: case IR_FUNC_REF: fputs(" callee ", o); ir_x_name(o, x->aux.callee); break;
        case IR_STR_CONST: fputs(" str ", o); ir_x_str(o, x->aux.str.bytes, x->aux.str.len); fprintf(o, " len %d", x->aux.str.len); break;
        case IR_SUM_NEW: case IR_SUM_PAYLOAD: fprintf(o, " variant %d pfield %d", x->aux.sum.variant, x->aux.sum.field); break;
        case IR_OPAQUE:
            fprintf(o, " writes %d why ", x->aux.opaque.writes ? 1 : 0);
            if (x->aux.opaque.why) ir_x_str(o, x->aux.opaque.why, (isize)strlen(x->aux.opaque.why)); else fputc('-', o);
            break;
        case IR_PHI:
            fputs(" phi", o);
            for (const IrPhiArg *p = x->phi_args; p; p = p->next)
                fprintf(o, " v%d b%d", p->value ? p->value->id : -1, p->pred ? p->pred->id : -1);
            break;
        case IR_ADD: case IR_SUB: case IR_MUL: case IR_SDIV: case IR_UDIV: case IR_SREM: case IR_UREM:
        case IR_NEG: case IR_AND: case IR_OR: case IR_XOR: case IR_SHL: case IR_LSHR: case IR_ASHR:
        case IR_BNOT: case IR_CTZ: case IR_CLZ: case IR_POPCOUNT: case IR_LOAD: case IR_STORE:
        case IR_VEC_MOVEMASK: case IR_VEC_SHUFFLE: case IR_SLICE_LEN: case IR_SLICE_DATA:
        case IR_MAKE_SLICE: case IR_SEQ_EQ: case IR_SUBSLICE: case IR_ARRAY_NEW: case IR_STRUCT_NEW:
        case IR_SUM_TAG: case IR_SHAPE: case IR_INIT: case IR_BORROW: case IR_BORROW_END:
        case IR_ASSUME: case IR_ASSERT: case IR_CONSUME: case IR_QVAR: case IR_FORALL:
            break;                               // no `aux`: the operands are the whole instruction
    }
    if (x->wrap != IR_WRAP_CHECK)
        fprintf(o, " wrap %s", x->wrap == IR_WRAP_MODULAR ? "modular" : x->wrap == IR_WRAP_SATURATE ? "saturate" : "exact");
    if (x->unchecked) fputs(" unchecked", o);
    if (x->measure) fputs(" measure", o);
    if (x->waived) fprintf(o, " waived %d", x->waived);
    if (x->in_unsafe) fputs(" in-unsafe", o);
    if (x->ghost) fputs(" ghost", o);
    if (x->source_as) fputs(" source-as", o);
    if (x->seal) fprintf(o, " seal %d", x->seal);
    if (x->data) { fputs(" data ", o); ir_x_name(o, x->data->name); }
    if (x->ro_args) fprintf(o, " ro %llu", (unsigned long long)x->ro_args);
    fprintf(o, " @%lld:%lld\n", (long long)x->line, (long long)x->col);
}
static void ir_x_term(FILE *o, const IrTerm *t) {
    fputs("    term ", o);
    switch (t->kind) {
        case IR_TERM_BR: fprintf(o, "br b%d", t->a ? t->a->id : -1); break;
        case IR_TERM_BR_COND: fprintf(o, "br_cond v%d b%d b%d", t->cond ? t->cond->id : -1,
                                      t->a ? t->a->id : -1, t->b ? t->b->id : -1); break;
        case IR_TERM_RET: if (t->cond) fprintf(o, "ret v%d", t->cond->id); else fputs("ret -", o); break;
        case IR_TERM_UNREACHABLE: fputs("unreachable", o); break;
        case IR_TERM_SWITCH:
            fprintf(o, "switch v%d b%d", t->cond ? t->cond->id : -1, t->a ? t->a->id : -1);
            for (const IrSwitchCase *c = t->cases; c; c = c->next)
                fprintf(o, " %lld b%d", (long long)c->key, c->target ? c->target->id : -1);
            break;
    }
    if (t->unchecked) fputs(" unchecked", o);
    if (t->hint) fprintf(o, " hint %d", t->hint);
    fprintf(o, " @%lld:%lld\n", (long long)t->line, (long long)t->col);
}

// Writes the module; false (and nothing promised about `o`) when memory runs out.
static bool ir_exchange_write(const IrFunc *mod, const IrData *data, FILE *o) {
    IrXTypes T; memset(&T, 0, sizeof T);
    // every type the module names, numbered in the order first met
    for (const IrData *d = data; d; d = d->next) ir_x_type_add(&T, d->type);
    for (const IrFunc *f = mod; f; f = f->next) {
        ir_x_type_add(&T, f->ret_type);
        for (const IrParam *p = f->params; p; p = p->next) if (p->value) ir_x_type_add(&T, p->value->type);
        for (const IrBlock *b = f->blocks; b; b = b->next)
            for (int pass = 0; pass < 2; pass++)
                for (const IrInstr *x = pass ? b->instrs : b->phis; x; x = x->next) {
                    if (x->result) ir_x_type_add(&T, x->result->type);
                    if (x->op == IR_ALLOCA || x->op == IR_SIZEOF || x->op == IR_ALIGNOF) ir_x_type_add(&T, x->aux.alloca_ty);
                }
    }
    bool ok = !T.oom;
    int32_t ntypes = T.norder;
    if (ok) {
        fputs("lain-ir 1\n", o);
        for (int32_t k = 0; k < ntypes; k++) ir_x_type_line(o, &T, k);
        for (const IrData *d = data; d; d = d->next) {
            fputs("data ", o); ir_x_name(o, d->name); fputc(' ', o); ir_x_type_ref(o, &T, d->type);
            fprintf(o, " lo %lld hi %lld vals %d", (long long)d->lo, (long long)d->hi, d->n);
            for (int32_t i = 0; i < d->n; i++) fprintf(o, " %lld", (long long)d->vals[i]);
            fputc('\n', o);
        }
        for (const IrFunc *f = mod; f; f = f->next) {
            fputs("func ", o); ir_x_name(o, f->name);
            fputs(f->kind == IR_FUNC_PURE ? " pure" : " proc", o);
            if (f->is_extern) fputs(" extern", o);
            if (f->is_variadic) fputs(" variadic", o);
            if (f->is_noreturn) fputs(" noreturn", o);
            if (f->is_cold) fputs(" cold", o);
            if (f->is_hot) fputs(" hot", o);
            if (f->is_allocator) fputs(" allocator", o);
            if (f->volatile_access) fprintf(o, " volatile %d", f->volatile_access);
            if (f->has_declared_row) { fputs(" declared-row ", o); ir_x_row(o, f->declared_row); }
            if (f->ret_borrow_annot) fprintf(o, " retborrow %llu", (unsigned long long)f->ret_borrow_annot_mask);
            fputs(" ret ", o); ir_x_type_ref(o, &T, f->ret_type);
            fprintf(o, " values %d blocks %d", f->next_value_id, f->next_block_id);
            if (f->entry && !f->is_extern) fprintf(o, " entry b%d", f->entry->id);
            if (f->incomplete) {
                fputs(" incomplete ", o);
                if (f->incomplete_why) ir_x_str(o, f->incomplete_why, (isize)strlen(f->incomplete_why)); else fputc('-', o);
            }
            fputc('\n', o);
            for (const IrParam *p = f->params; p; p = p->next) { fputs("  param ", o); ir_x_val(o, &T, p->value); fputs(p->is_var ? " var\n" : "\n", o); }
            // an extern has no body: lowering gives it an entry block it never fills
            for (const IrBlock *b = f->is_extern ? NULL : f->blocks; b; b = b->next) {
                fprintf(o, "  block b%d\n", b->id);
                for (const IrInstr *x = b->phis; x; x = x->next) ir_x_instr(o, &T, x);
                for (const IrInstr *x = b->instrs; x; x = x->next) ir_x_instr(o, &T, x);
                ir_x_term(o, &b->term);
            }
            fputs("end\n", o);
        }
        fputs("end-module\n", o);
        // every type printed was in the table printed first: one met only now would be named and
        // never defined, so the walk above missed a place that holds a type
        ok = !T.oom && T.norder == ntypes && !ferror(o);
    }
    free(T.key); free(T.id); free(T.order);
    return ok;
}
#endif // LAIN_IR_EXCHANGE_H
