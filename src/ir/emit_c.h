// src/ir/emit_c.h — IR → C backend (Phase 1.3), faithful & dumb.
//
// Blocks become labels + gotos; SSA values become C locals declared at function top
// (so a value defined in one block and used in another is in scope, and label-followed
// -by-declaration is avoided). The alloca/load/store memory form emits real slot
// pointers — the C compiler optimizes them away. Checks were discharged by analysis
// (none yet in this phase), so no runtime checks are emitted. Scalar core first
// (int/bool + arithmetic/cmp/call/branch); arrays/slices/structs grow later.
#ifndef LAIN_IR_EMIT_C_H
#define LAIN_IR_EMIT_C_H

#include <stdio.h>
#include "ir.h"
#include "annot.h"   // Stage IV: the proofs, expressed as C the optimizer can use
#include "layout.h"  // D-62: how a sum is REPRESENTED — decided once, below the IR

static void ir_emit_decl_attrs(const IrFunc *f, FILE *o);   // fwd: [cold]/[hot]/[allocator]/[noreturn]

// round a non-standard integer width up to a standard C width
static int ir_c_stdbits(int bits) { return ir_int_storage_bits(bits); }

// mangle a slice element type into a valid C identifier suffix (for Slice_<tag>)
static int ir_slice_tag(const IrType *e, char *buf, int n) {
    if (n <= 1 || !e) { if (n>0) buf[0]=0; return 0; }
    switch (e->kind) {
        case IRT_INT:   return snprintf(buf, n, "%c%d", e->is_signed?'i':'u', e->bits);
        case IRT_BOOL:  return snprintf(buf, n, "b");
        case IRT_PTR:   { int k=snprintf(buf,n,"p"); return k + ir_slice_tag(e->elem, buf+k, n-k); }
        case IRT_FLOAT: return snprintf(buf, n, "f%d", e->float_bits);
        case IRT_VECTOR: { int k=snprintf(buf,n,"v%d", (int)e->array_len);
                           return k + ir_slice_tag(e->elem, buf+k, n-k); }
        case IRT_SLICE: { int k=snprintf(buf,n,"s"); return k + ir_slice_tag(e->elem, buf+k, n-k); }
        case IRT_STRUCT: case IRT_SUM:
                        if (e->sname) { IrName *nm=e->sname;
                            return snprintf(buf, n, "%.*s", (int)nm->length, nm->name); }
                        return snprintf(buf, n, "v");
        case IRT_ARRAY: { int k=snprintf(buf,n,"a%lld_", (long long)e->array_len); return k + ir_slice_tag(e->elem, buf+k, n-k); }
        case IRT_FUNC: {     // F, the number of parameters, the result, the parameters, E
            int k = snprintf(buf, n, "F%d", e->n_fields);
            k += e->elem ? ir_slice_tag(e->elem, buf+k, n-k) : snprintf(buf+k, k < n ? (size_t)(n-k) : 0, "v");
            for (int i = 0; i < e->n_fields && k < n; i++) { k += snprintf(buf+k, (size_t)(n-k), "_"); k += ir_slice_tag(e->fields[i], buf+k, n-k); }
            return k < n ? k + snprintf(buf+k, (size_t)(n-k), "E") : k;
        }
        default:        return snprintf(buf, n, "v");
    }
}

static void ir_ctype(const IrType *t, FILE *o) {
    if (!t) { fputs("void", o); return; }
    switch (t->kind) {
        // A WIDE value (Phase 7, ir/wide.h) is a 128-bit C integer, on a target whose C compiler has one.
        case IRT_INT:  if (t->bits > 64) fputs(t->is_signed ? "__int128" : "unsigned __int128", o);
                       else fprintf(o, "%sint%d_t", t->is_signed?"":"u", ir_c_stdbits(t->bits));
                       break;
        case IRT_BOOL: fputs("_Bool", o); break;
        case IRT_FLOAT: fputs(t->float_bits==32 ? "float" : "double", o); break;
        case IRT_FUNC: {     // the function-pointer typedef declared in ir_emit_type_decls.
            // Named from the SIGNATURE rather than a counter, so two independent mentions of
            // the same type produce the same name without sharing state.
            char b[192]; int k = snprintf(b, sizeof b, "Fn_");
            k += t->elem ? ir_slice_tag(t->elem, b+k, (int)sizeof b - k) : snprintf(b+k, sizeof b - (size_t)k, "v");
            for (int i2=0;i2<t->n_fields;i2++) {
                k += snprintf(b+k, sizeof b - (size_t)k, "_");
                k += ir_slice_tag(t->fields[i2], b+k, (int)sizeof b - k);
            }
            fputs(b, o);
            break;
        }
        case IRT_VECTOR: {   // the GCC/Clang vector_size typedef declared in ir_emit_type_decls
            char tag[64]; ir_slice_tag(t->elem, tag, sizeof tag);
            fprintf(o, "Vec_%d_%s", (int)t->array_len, tag);
            break;
        }
        // A pointer to an array is the address of its first element, which is how an array's own type is spelled.
        case IRT_PTR:  ir_ctype(t->elem, o); if (!t->elem || t->elem->kind != IRT_ARRAY) fputc('*', o); break;
        case IRT_SLICE:{ char tag[128]; ir_slice_tag(t->elem, tag, sizeof tag); fprintf(o, "Slice_%s", tag); } break;
        case IRT_STRUCT: case IRT_SUM:
            if (t->sname) { IrName *n = t->sname;
                                  fprintf(o, "%.*s", (int)n->length, n->name); }
            else fputs("void*", o);
            break;
        case IRT_UNIT: case IRT_NEVER: fputs("void", o); break;
        case IRT_ZINT:       // ghost-only: ir_strip_ghost removes every value of it before this
            fprintf(stderr, "internal error: an exact (ghost) integer reached the C backend\n");
            exit(70);
        // An ARRAY in a value position is a parameter that has DECAYED, so it must carry its
        // element type: emitted as `void*` it fell into GCC's byte-arithmetic extension, and
        // `a[i]` on an `i32[100]` parameter advanced by BYTES — every element read past the
        // first landed on a misaligned address inside the array. It was not rare at all; it
        // was every fixed-array parameter in the new pipeline, and nothing could see it until
        // there was a fuzzer that EXECUTED what the new engine had proved.
        case IRT_ARRAY: ir_ctype(t->elem, o); fputc('*', o); break;
        default:       fputs("void*", o); break;
    }
}

// ★ THE BACKING TYPE MUST BE ABLE TO HOLD ITS OWN SENTINELS, and for `bool` the obvious
// choice cannot. C's `_Bool` normalises every nonzero store to 1, so a niche over a bool —
// whose spare patterns are 2..255 — writes sentinel 2 and reads back 1, which is `true`.
// It even looks right on the marker path, because the comparison normalises identically:
// `x == (_Bool)2` is `x == 1`. The collision only shows when the payload IS true, and the
// corpus happened to test only the other path. The old backend widens to uint8_t; so does
// this. (`ir_ctype` prints the SEMANTIC type, which is still bool — this is storage.)
static void ir_layout_backing_ctype(const IrType *back, FILE *o) {
    if (back && back->kind == IRT_BOOL) { fputs("uint8_t", o); return; }
    ir_ctype(back, o);
}

// A Lain name that happens to be a C KEYWORD cannot be emitted verbatim: `func double(x i32)`
// produced `int32_t double(int32_t)`, which is not a declaration at all. The old backend hid
// this behind module-qualified mangling; the new one emits the IR name, so the escape belongs
// here. An EXTERN can never need it — no C symbol is named `double` — so escaping every
// keyword is safe without knowing whether the callee has a body, which is what lets call
// sites (where the module is not in hand) agree with definitions.
static int ir_name_is_c_keyword(const IrName *n) {
    static const char *kw[] = {
        "auto","break","case","char","const","continue","default","do","double","else","enum",
        "extern","float","for","goto","if","inline","int","long","register","restrict","return",
        "short","signed","sizeof","static","struct","switch","typedef","union","unsigned","void",
        "volatile","while","bool","true","false","complex","imaginary","alignas","alignof",
        "atomic","generic","noreturn","static_assert","thread_local","main",NULL };
    if (!n) return 0;
    for (int i=0; kw[i]; i++) {
        int L = (int)strlen(kw[i]);
        if (n->length==L && memcmp(n->name, kw[i], (size_t)L)==0) return 1;
    }
    return 0;
}
// The C name of a function. A foreign one (and `main`) keeps its own; a Lain function `m.f` is `lain_f_f`,
// a prefix no other name the emitter writes begins with. It was `m_f`, so `memalign` of a module `posix`
// DEFINED C's posix_memalign, and a C library linked with the program called it (hole 54).
static const char *ir_lain_fname(const IrName *n, int *len) {
    for (isize i = n ? n->length : 0; i > 0; i--)
        if (n->name[i - 1] == '.') { *len = (int)(n->length - i); return n->name + i; }
    return NULL;
}
// A Lain function is `static`: the program is one C file, and nothing outside it may bind to the name.
static void ir_emit_linkage(const IrFunc *f, FILE *o) {
    int len;
    if (!f->is_extern && ir_lain_fname(f->name, &len)) fputs("static ", o);
}
static IrFunc *ir_emit_find(const IrName *n);          // below
static bool ir_emit_linked = false;                    // does an extern of this module have a link_name?
static void ir_emit_fname(const IrName *n, FILE *o) {
    if (!n) { fputs("__anon", o); return; }
    if (ir_emit_linked) { IrFunc *g = ir_emit_find(n); if (g && g->link_name) n = g->link_name; }
    int len; const char *own = ir_lain_fname(n, &len);
    if (own) { fprintf(o, "lain_f_%.*s", len, own); return; }
    fprintf(o, "%.*s%s", (int)n->length, n->name, ir_name_is_c_keyword(n) ? "_" : "");
}

// AN EXTERN AS A FUNCTION VALUE. A function value has Lain's convention, whoever made it: a struct
// lent to it travels as its address (its type says so, `P *`). An extern takes the struct itself. So
// the value of such an extern is an adapter, `lain_c_NAME`, that is given the address and passes what
// is there. Which parameters: those the value's type has as an address and the extern as a struct.
static bool ir_ref_by_value(const IrType *ft, const IrParam *p, int k) {
    return ft && k < ft->n_fields && ft->fields[k] && ft->fields[k]->kind == IRT_PTR && p && p->value && p->value->type &&
           p->value->type->kind == IRT_STRUCT;
}
static const IrType *ir_ref_type(const IrInstr *i) {
    const IrType *t = i->result ? i->result->type : NULL;
    if (t && t->kind == IRT_PTR) t = t->elem;
    return t && t->kind == IRT_FUNC ? t : NULL;
}
static IrFunc *ir_ref_adapted(IrFunc *mod, const IrInstr *i) {   // the extern i names, if it needs one
    if (i->op != IR_FUNC_REF || !i->aux.callee) return NULL;
    for (IrFunc *g = mod; g; g = g->next) {
        if (!g->is_extern || !g->name || g->name->length != i->aux.callee->length ||
            memcmp(g->name->name, i->aux.callee->name, (size_t)g->name->length)) continue;
        int k = 0;
        for (IrParam *p = g->params; p; p = p->next, k++) if (ir_ref_by_value(ir_ref_type(i), p, k)) return g;
        return NULL;
    }
    return NULL;
}
static IrFunc *ir_ref_mod = NULL;                 // the module being emitted
// ...AND A FUNCTION HANDED TO C. An extern's parameter `f *func(P) i32` is C's `int32_t (*)(P)`: C passes
// the struct. A Lain function named there goes as an adapter, `lain_b_NAME`, that is given the struct and
// lends its address; an extern named there goes as itself. Any other value was refused
// (ir_check_extern_callbacks): made at run time, nothing says whose convention it has.
static const IrType *ir_c_callback(const IrType *t) {   // the function type, if it lends a struct
    if (t && t->kind == IRT_PTR) t = t->elem;
    if (!t || t->kind != IRT_FUNC) return NULL;
    for (int k = 0; k < t->n_fields; k++) if (ir_lent_struct(t->fields[k])) return t;
    return NULL;
}
static const IrInstr *ir_ref_of(const IrValue *v) {     // the FUNC_REF that makes v
    for (IrFunc *f = ir_ref_mod; v && f; f = f->next)
        for (IrBlock *b = f->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next) if (i->result == v) return i->op == IR_FUNC_REF ? i : NULL;
    return NULL;
}

// value-table: id → IrValue* (ids are dense per function)
typedef struct { IrValue **v; int n; } IrValTab;
static void ir_vt_put(IrValTab *t, IrValue *v) { if (v && v->id < t->n) t->v[v->id] = v; }
static void ir_collect_vals(IrFunc *f, IrValTab *t) {
    for (IrParam *p=f->params; p; p=p->next) ir_vt_put(t, p->value);
    for (IrBlock *b=f->blocks; b; b=b->next) {
        for (IrInstr *i=b->phis;  i; i=i->next) ir_vt_put(t, i->result);
        for (IrInstr *i=b->instrs; i; i=i->next) ir_vt_put(t, i->result);
    }
}

static const char *ir_cmp_c(IrCmp c) {
    switch (c) { case IR_CMP_EQ:return "=="; case IR_CMP_NE:return "!=";
        case IR_CMP_SLT: case IR_CMP_ULT:return "<"; case IR_CMP_SLE: case IR_CMP_ULE:return "<=";
        case IR_CMP_SGT: case IR_CMP_UGT:return ">"; case IR_CMP_SGE: case IR_CMP_UGE:return ">="; }
    return "==";
}
// ── C'S INTEGER PROMOTIONS ARE PART OF THE TARGET, NOT AN OPTIMIZATION DETAIL ────────────
// `uint16_t a = 60000, b = 60000; uint32_t p = a * b;` is UNDEFINED in C: both operands
// promote to `int`, and 3.6e9 does not fit there. The value Lain proved — a u32 product that
// fits — is never computed; UBSan traps on it, and that is how the trust harness found this
// the day the IR backend became the default.
//
// A WIDENING operation must therefore be spelled as one: cast each operand up to the result
// type so the multiply happens in the type the IR says it happens in. The same-width case
// needs nothing — the engine has already proven the result fits, so the promoted computation
// and the declared one agree — and narrowing arithmetic is not produced.
static void ir_arith_operand_c(IrInstr *i, int k, FILE *o) {
    IrType *rt = i->result ? i->result->type : NULL;
    IrType *ot = i->operands[k]->type;
    if (rt && ot && rt->kind == IRT_INT && ot->kind == IRT_INT && rt->bits > ot->bits) {
        fputc('(', o); ir_ctype(rt, o); fputc(')', o);
    }
    // A SCALAR operand of a vector operation takes the LANE type, as the vector comparison's
    // does: `(x >> 4) & 15` on a u8x16 held the 15 in an int32_t, and gcc and clang both refuse
    // "conversion of scalar int32_t to vector involves truncation" for a variable operand.
    // A float scalar too: a float literal is an f64, so `v * 2.0` on an f32x4 put a `double`
    // beside a float vector, and gcc refuses that the same way.
    if (rt && ot && rt->kind == IRT_VECTOR && rt->elem &&
        (ot->kind == IRT_INT || ot->kind == IRT_FLOAT)) {
        fputc('(', o); ir_ctype(rt->elem, o); fputc(')', o);
    }
    fprintf(o, "v%d", i->operands[k]->id);
}

// The unsigned vector type of a vector's shape, spelled inline: `uint32_t
// __attribute__((vector_size(16)))`. Used to make a signed lane's arithmetic wrap.
static void ir_vec_unsigned_ctype(const IrType *vt, FILE *o) {
    int bits = vt->elem ? vt->elem->bits : 32;
    fprintf(o, "uint%d_t __attribute__((vector_size(%d)))", bits, (int)vt->array_len * bits / 8);
}
static const char *ir_arith_c(IrOp op) {
    switch (op) { case IR_ADD:return "+"; case IR_SUB:return "-"; case IR_MUL:return "*";
        case IR_SDIV: case IR_UDIV:return "/"; case IR_SREM: case IR_UREM:return "%";
        case IR_AND:return "&"; case IR_OR:return "|"; case IR_XOR:return "^";
        case IR_SHL:return "<<"; case IR_LSHR: case IR_ASHR:return ">>"; default:return "+"; }
}

// ── WRAPPING ARITHMETIC MUST NOT BE C SIGNED OVERFLOW ───────────────────────────────────────
// `+% -% *%` promise the result modulo 2^N. They were emitted as a plain `(a + b)`, which on a
// signed C type is UNDEFINED when it overflows — UBSan: "2147483647 + 1 cannot be represented
// in type 'int'" — so the operator that exists to make overflow defined compiled to the one
// construct C leaves undefined; gcc may assume it never happens (loop reasoning, `x + 1 > x`).
// The emitted C is compiled with no `-fwrapv` (the documented recipe is a plain `gcc`). An
// unsigned u16 `*%` was undefined too: both operands promote to `int` and 60000 * 60000 does not
// fit there.
//
// So: compute in an UNSIGNED type at least as wide as `unsigned int` (where C defines wrap
// around), then bring the bits back — a plain conversion for a standard width (modular in every
// compiler this targets: gcc and clang define it), a mask for an odd unsigned width (u4), and a
// mask plus sign extension for an odd signed one (i7).
// ★ INSIDE `unsafe` A WRAP LANDS AT THE TYPE'S WIDTH (I.185). An operation whose check `unsafe`
// waived wraps, and the range analysis reads it so (vra_wraps); but at an ODD width the C type is
// wider than the Lain type, and a plain C conversion or store wrapped at the STORAGE width: `x as
// u12` with x = 70000 held 4464 in its uint16_t, and safe code that relied on u12's range indexed
// a 4096-element array with it. A type's range is a fact the rest of the program is entitled to
// assume (spec 18), so these spellings go through the modular path, masked and sign-extended.
static bool ir_c_odd_int(const IrType *t) {
    return t && t->kind == IRT_INT && t->bits > 0 && t->bits != 8 && t->bits != 16 && t->bits != 32 && t->bits != 64;
}
// A value landing in a slot of type `dst` (a field, a payload, a parameter): spelled as itself.
// A narrowing there is proven to fit, inside `unsafe` too (uw1).
static void ir_emit_landed(const IrValue *v, const IrType *dst, FILE *o) {
    (void)dst;
    fprintf(o, "v%d", v->id);
}
static void ir_emit_modular(IrInstr *i, FILE *o) {
    IrType *rt = i->result->type;
    int n = rt->bits > 0 ? rt->bits : 32;
    if (n > 64) {                        // the exact sum or difference of a comparison: its type holds every result.
        fprintf(o, "  v%d = (", i->result->id); ir_ctype(rt, o);           // Masked in 64 bits, 1 - 2 was above 3
        fprintf(o, ")((unsigned __int128)v%d %s (unsigned __int128)v%d);\n", i->operands[0]->id, ir_arith_c(i->op), i->operands[1]->id);
        return;
    }
    const char *U = n > 32 ? "uint64_t" : "uint32_t";
    bool std_w = (n == 8 || n == 16 || n == 32 || n == 64);
    unsigned long long mask = (n >= 64) ? ~0ULL : ((1ULL << n) - 1);
    unsigned long long sb = 1ULL << (n - 1);
    char core[160];
    snprintf(core, sizeof core, "(%s)v%d %s (%s)v%d", U, i->operands[0]->id, ir_arith_c(i->op),
             U, i->operands[1]->id);
    fprintf(o, "  v%d = (", i->result->id); ir_ctype(rt, o); fputs(")", o);
    if (std_w)                 fprintf(o, "(%s);\n", core);                              // (T)(a op b)
    else if (!rt->is_signed)   fprintf(o, "((%s) & 0x%llxULL);\n", core, mask);        // mask to N bits
    else                       fprintf(o, "((((%s) & 0x%llxULL) ^ 0x%llxULL) - 0x%llxULL);\n",
                                       core, mask, sb, sb);                             // + sign-extend
}

// `as%` and `as|` (F3.5): a cast with a POLICY for the value that does not fit. Both were the
// plain C conversion, which is neither: it does not clamp, and at an odd width it does not wrap
// either — the container is wider than the type (300 as% u4 stored 44).
//   as%  modular: through uint64_t (defined), masked and sign-extended at an odd width;
//   as|  clamp:   compared in the SOURCE's signedness, so no comparison mixes signs.
static void ir_emit_c_int128(__int128 v, FILE *o) {
    if (v > (__int128)INT64_MAX)      fprintf(o, "%lluULL", (unsigned long long)v);
    else if (v == (__int128)INT64_MIN) fputs("(-9223372036854775807LL - 1)", o);
    else                              fprintf(o, "%lldLL", (long long)v);
}
static void ir_emit_cast_policy(IrInstr *i, FILE *o) {
    IrType *st = i->operands[0]->type, *dt = i->result->type;
    int sb = st->bits > 0 ? st->bits : 32, db = dt->bits > 0 ? dt->bits : 32;
    int v = i->operands[0]->id, r = i->result->id;
    if (i->wrap == IR_WRAP_MODULAR) {
        if (db > 64) {                   // an operand widened for an exact comparison: C's own conversion keeps its value
            fprintf(o, "  v%d = (", r); ir_ctype(dt, o); fprintf(o, ")v%d;\n", v);
            return;
        }
        bool std_w = (db == 8 || db == 16 || db == 32 || db == 64);
        unsigned long long mask = db >= 64 ? ~0ULL : ((1ULL << db) - 1), sbit = 1ULL << (db - 1);
        fprintf(o, "  v%d = (", r); ir_ctype(dt, o); fputs(")", o);
        if (std_w)              fprintf(o, "(uint64_t)v%d;\n", v);
        else if (!dt->is_signed) fprintf(o, "((uint64_t)v%d & 0x%llxULL);\n", v, mask);
        else                    fprintf(o, "((((uint64_t)v%d & 0x%llxULL) ^ 0x%llxULL) - 0x%llxULL);\n",
                                        v, mask, sbit, sbit);
        return;
    }
    __int128 smin = st->is_signed ? -((__int128)1 << (sb - 1)) : 0;
    __int128 smax = st->is_signed ? ((__int128)1 << (sb - 1)) - 1 : ((__int128)1 << sb) - 1;
    __int128 tmin = dt->is_signed ? -((__int128)1 << (db - 1)) : 0;
    __int128 tmax = dt->is_signed ? ((__int128)1 << (db - 1)) - 1 : ((__int128)1 << db) - 1;
    const char *cmp_t = st->is_signed ? "(int64_t)" : "(uint64_t)";
    fprintf(o, "  v%d = ", r);
    if (tmax < smax) {
        fprintf(o, "(%sv%d > ", cmp_t, v); ir_emit_c_int128(tmax, o); fputs(") ? (", o);
        ir_ctype(dt, o); fputs(")", o); ir_emit_c_int128(tmax, o); fputs(" : ", o);
    }
    if (tmin > smin) {                         // only a signed source reaches below 0
        fprintf(o, "(%sv%d < ", cmp_t, v); ir_emit_c_int128(tmin, o); fputs(") ? (", o);
        ir_ctype(dt, o); fputs(")", o); ir_emit_c_int128(tmin, o); fputs(" : ", o);
    }
    fputs("(", o); ir_ctype(dt, o); fprintf(o, ")v%d;\n", v);
}

// emit bytes as a C string literal (3-digit octal for anything unsafe, so a
// following digit can never extend the escape)
static void ir_emit_cstr(const char *s, int len, FILE *o) {
    fputc('"', o);
    for (int i=0;i<len;i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch=='"' || ch=='\\') { fputc('\\', o); fputc(ch, o); }
        else if (ch=='\n') fputs("\\n", o);
        else if (ch=='\t') fputs("\\t", o);
        else if (ch=='\r') fputs("\\r", o);
        else if (ch>=0x20 && ch<=0x7e) fputc(ch, o);
        else fprintf(o, "\\%03o", ch);   // 3 digits: never ambiguous next to a digit
    }
    fputc('"', o);
}



// ── THE SLICE CALLING CONVENTION: (length, pointer), not a fat struct ────────────────────
// A slice is two machine words either way, so this costs nothing at the ABI — both forms pass
// in two registers on every target that matters. What it BUYS is the one annotation the fat
// struct makes unreachable: `access(read_only, p, n)` names PARAMETER POSITIONS, telling gcc
// that parameter p is a pointer to n elements and is only read. With the length hidden inside
// a struct there is no position to name, and `annot_gate` measured the result — 38 of them in
// the old backend, zero here.
//
// It is also what README §8 documents as the product's C interface, and what the old emitter
// has always produced. The IR is untouched: a slice stays a first-class fat value there, and
// this is purely the backend's choice about how one crosses a function boundary — which is
// exactly where a calling convention belongs.
//
// The rule is UNIFORM, which is what makes it implementable without every call site looking up
// its callee: a slice PARAMETER becomes two parameters, and a slice ARGUMENT becomes two
// arguments. The two halves cannot disagree because neither consults anything but the type in
// front of it.
static bool ir_c_slice_split(const IrType *t) { return t && t->kind == IRT_SLICE; }

// The module, so a CALL can ask whether its callee is an `extern`. See ir_c_extern_slice.
static IrFunc *ir_emit_mod = NULL;
static IrFunc *ir_emit_find(const IrName *n) {
    if (!n || !ir_emit_mod) return NULL;
    for (IrFunc *g=ir_emit_mod; g; g=g->next)
        if (g->name && g->name->length==n->length
            && memcmp(g->name->name, n->name, (size_t)n->length)==0) return g;
    return NULL;
}

// ── AN EXTERN'S ABI IS NOT OURS TO CHOOSE ───────────────────────────────────────────────
// The (length, pointer) convention is Lain's, and it applies to functions Lain emits. An
// `extern` is a declaration of something the foreign world already defines, so its shape is
// fixed by whoever wrote it — and a slice parameter there means a plain pointer, which is what
// `extern proc printf(fmt u8[:0], ...)` denotes.
//
// Getting this wrong was a SEGFAULT, and instructively so: splitting `printf`'s parameter
// passed the LENGTH as the format string. It had also been latently wrong BEFORE the split —
// the fat struct was passed by value and `Slice_u8` happens to store `data` first, so the right
// word landed in the right register BY ACCIDENT. The convention only became visible when it
// changed.
static bool ir_c_extern_slice(IrFunc *callee) { return callee && callee->is_extern; }


// ── EMITTING A PACKED SUM ────────────────────────────────────────────────────────────────
// When ir_layout_of says a sum is packed, the VALUE IS THE PAYLOAD and the payload-less
// variants are spare bit patterns of it. So the three sum instructions stop being struct
// accesses and become, respectively: a comparison chain, the value itself, and a constant.
//
// The comparison goes through `uintptr_t` for a pointer backing because a sentinel is an
// integer and C will not compare it to a pointer otherwise — the same cast the old backend
// uses, and the same one a null-pointer store needs (D-38 tier 1).
static void ir_emit_sentinel_cmp(IrType *back, int vid, long long sent, FILE *o) {
    if (back && (back->kind == IRT_PTR || back->kind == IRT_SLICE))
        fprintf(o, "(uintptr_t)v%d == (uintptr_t)%lldull", vid, sent);
    else
        fprintf(o, "v%d == (", vid), ir_layout_backing_ctype(back, o), fprintf(o, ")%lldll", sent);
}

static IrInstr *ir_pk_of(IrValue *p);                  // [packed] field access (below)
static bool ir_rd_of(IrValue *p);                      // an address a raw pointer reached (below)
// ★ clang TAKES THE ALIGNMENT OF A memcpy FROM THE POINTER'S TYPE, gcc does not. An access through a raw pointer is a copy of
// bytes and its address need not be aligned (spec 18): `__builtin_memcpy(&lain_m, v2, 16)`, v2 a `Vec_16_u8 *`, became an aligned
// load and crashed one byte off. So an address a raw pointer reached goes there as a pointer to char. Any other is aligned, and
// its type may say so.
static const char *ir_rd_cast(IrValue *p, bool write) { return !ir_rd_of(p) ? "" : write ? "(char *)" : "(const char *)"; }
static bool ir_c_byte_copy(const IrType *t);
static void ir_emit_packed_load(IrInstr *i, FILE *o);
static void ir_emit_packed_store(IrInstr *i, FILE *o);
// ★ A FACT THE COMPILER ESTABLISHED IS HANDED TO GCC. A refinement is checked at every call, a
// struct invariant at every construction and store, a callee's return range in the callee: at
// the assume it holds, and `if (!c) __builtin_unreachable()` lets gcc use it (a removed `n == 0`
// guard, a dropped defensive branch). From cf702c5 until this, nothing was emitted: the
// comparison went into a temporary nobody read, while README's "Where no optimiser can follow"
// quoted the deleted backend's hint. A TRUSTED assume (the programmer's `assume`, an extern's
// return range) is not handed on: a wrong one stays a wrong answer instead of becoming undefined
// behaviour gcc exploits, which is what the deleted backend did too.
// ONE HINT PER RUN, conjoined. gcc 13 turns an unreachable guard into a range only when no use
// of the variable precedes the guard, so after `if (!(len <= n)) unreachable` a following
// `if (!(n >= 4)) unreachable` was ignored and the zero-trip test stayed in `dot`; as one
// `if (!(a & b & c))` all three are used. A hint about SSA values may move LATER in its block,
// never earlier, so deferring it to the end of the run is sound.
static void ir_emit_hints(int *hint, int *nh, FILE *o) {
    if (*nh == 0) return;
    fputs("  if (!(", o);
    for (int k = 0; k < *nh; k++) fprintf(o, "%sv%d", k ? " & " : "", hint[k]);
    fputs(")) __builtin_unreachable();\n", o);
    *nh = 0;
}
// ★ AN EXACT COMPARISON IN 64 BITS (contracts plan, Phase 7). A comparison's operand is exact:
// `i + 32 <= data.len` compares the true sum, so the IR computes it in 128 bits, and clang kept
// that: bench/simd_whitespace's loop test became add, setb, cmp, sbb, five more instructions in an
// eleven-instruction loop and 10% slower (gcc already found the narrow form). For operands that
// are unsigned, or non-negative constants, of at most 64 bits, the same comparison is exact in 64:
//   x + n REL y   is   n <= y and x REL y - n     (n > y: the sum is past y)
//   x - n REL y   is   x >= n and x - n REL y     (x < n: the difference is below every y)
// with the other case's answer fixed by REL. Both subtractions are then in range, and y is often
// loop-invariant, so the C compiler hoists the guard. Only the C changes: the analyses and the
// interpreter read the 128-bit form, and the sum, still emitted, is dead.
static IrBlock *ir_emit_blk;   // the block being emitted: a wide value is defined in it (ir/wide.h)
static const IrInstr *ir_wc_def(const IrValue *v, const IrInstr *before) {
    if (!ir_emit_blk || !v) return NULL;
    for (const IrInstr *d = ir_emit_blk->instrs; d && d != before; d = d->next)
        if (d->result == v) return d;
    return NULL;
}
// A cast that keeps every value of its source: its type holds the source's type. The emitter
// writes a cast as a C conversion, which keeps the value exactly then.
static bool ir_wc_keeps(const IrInstr *d) {
    if (!d || d->op != IR_CAST || d->n_operands < 1 || !d->operands[0] || !d->result) return false;
    if (d->aux.cast_kind != IR_CAST_ZEXT && d->aux.cast_kind != IR_CAST_SEXT) return false;
    const IrType *s = d->operands[0]->type, *t = d->result->type;
    if (!s || !t || s->kind != IRT_INT || t->kind != IRT_INT) return false;
    if (t->is_signed) return s->is_signed ? t->bits >= s->bits : t->bits > s->bits;
    return !s->is_signed && t->bits >= s->bits;
}
// v as a value of at most 64 bits that is never negative, looking through kept casts; else NULL.
static const IrValue *ir_wc_narrow(const IrValue *v, const IrInstr *before, int depth) {
    if (!v || !v->type || v->type->kind != IRT_INT || depth > 4) return NULL;
    const IrInstr *d = ir_wc_def(v, before);
    if (v->type->bits <= 64) {
        if (!v->type->is_signed) return v;
        return (d && d->op == IR_CONST && d->aux.imm >= 0) ? v : NULL;
    }
    return ir_wc_keeps(d) ? ir_wc_narrow(d->operands[0], d, depth + 1) : NULL;
}
// The `+` or `-` that wide value v is, through kept casts; else NULL. A `-` must have a signed
// type: an unsigned one would wrap below 0 in the 128-bit C, and the rewrite must say the same.
static const IrInstr *ir_wc_arith(const IrValue *v, const IrInstr *before) {
    for (int depth = 0; v && v->type && v->type->kind == IRT_INT && v->type->bits > 64 && depth < 4; depth++) {
        const IrInstr *d = ir_wc_def(v, before);
        if (!d) return NULL;
        if ((d->op == IR_ADD || (d->op == IR_SUB && v->type->is_signed)) && d->n_operands >= 2 &&
            d->result == v) return d;
        if (!ir_wc_keeps(d)) return NULL;
        v = d->operands[0]; before = d;
    }
    return NULL;
}
static IrCmp ir_wc_flip(IrCmp c) {
    switch (c) {
        case IR_CMP_SLT: return IR_CMP_SGT; case IR_CMP_SLE: return IR_CMP_SGE;
        case IR_CMP_SGT: return IR_CMP_SLT; case IR_CMP_SGE: return IR_CMP_SLE;
        case IR_CMP_ULT: return IR_CMP_UGT; case IR_CMP_ULE: return IR_CMP_UGE;
        case IR_CMP_UGT: return IR_CMP_ULT; case IR_CMP_UGE: return IR_CMP_ULE;
        default: return c;
    }
}
// True when it emitted `i` (a comparison of a wide `x + n` or `x - n` with y).
static bool ir_emit_wide_cmp(const IrInstr *i, FILE *o) {
    if (i->n_operands < 2 || !i->result || !i->result->type || i->result->type->kind != IRT_BOOL) return false;
    for (int side = 0; side < 2; side++) {
        const IrValue *w = i->operands[side], *y0 = i->operands[1 - side];
        const IrInstr *d = ir_wc_arith(w, i);
        if (!d) continue;
        const IrValue *x = ir_wc_narrow(d->operands[0], d, 0), *n = ir_wc_narrow(d->operands[1], d, 0);
        const IrValue *y = ir_wc_narrow(y0, i, 0);
        if (!x || !n || !y) continue;
        IrCmp c = side == 0 ? i->aux.cmp : ir_wc_flip(i->aux.cmp);   // now `w c y`
        // the answer where the narrow form is out of range: a sum past y, a difference below 0
        bool past_true = d->op == IR_ADD
            ? (c == IR_CMP_NE || c == IR_CMP_SGT || c == IR_CMP_SGE || c == IR_CMP_UGT || c == IR_CMP_UGE)
            : (c == IR_CMP_NE || c == IR_CMP_SLT || c == IR_CMP_SLE || c == IR_CMP_ULT || c == IR_CMP_ULE);
        int X = x->id, N = n->id, Y = y->id;
        fprintf(o, "  v%d = ", i->result->id);
        if (d->op == IR_ADD)
            fprintf(o, "((uint64_t)v%d %s (uint64_t)v%d) %s ((uint64_t)v%d %s (uint64_t)v%d - (uint64_t)v%d);\n",
                    N, past_true ? ">" : "<=", Y, past_true ? "||" : "&&", X, ir_cmp_c(c), Y, N);
        else
            fprintf(o, "((uint64_t)v%d %s (uint64_t)v%d) %s ((uint64_t)v%d - (uint64_t)v%d %s (uint64_t)v%d);\n",
                    X, past_true ? "<" : ">=", N, past_true ? "||" : "&&", X, N, ir_cmp_c(c), Y);
        return true;
    }
    return false;
}

// An owned array parameter's home slot (`mov a T[N]`) names the parameter's storage when nothing here
// can write it: the caller gave the array up, so a copy would be work for nothing. `st` is the store
// that fills the slot. Every use must be a whole read, a `mov`, or an element's address that is only
// read through. Any other use (a write, a call that may write, a `return`, a phi) keeps the copy: the
// attributes this function is given say it does not write its parameter.
static IrFunc *ir_emit_cur = NULL;
static bool ir_home_named(const IrInstr *st) {
    IrFunc *f = ir_emit_cur;
    IrValue *slot = st->operands[0], *pv = st->operands[1];
    bool param = false;
    for (IrParam *p = f ? f->params : NULL; p; p = p->next) if (p->value == pv) param = true;
    if (!param) return false;
    enum { MAXV = 64 };
    IrValue *base[MAXV], *elem[MAXV]; int nb = 0, ne = 0;     // the array itself; addresses in it
    base[nb++] = slot;
    for (bool grew = true; grew; ) {
        grew = false;
        for (IrBlock *b = f->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next) {
                if (i->op != IR_LOAD && i->op != IR_ELEM_PTR) continue;
                bool of = false, have = false;
                for (int k = 0; k < nb; k++) { of = of || i->operands[0] == base[k]; have = have || i->result == base[k]; }
                for (int k = 0; k < ne; k++) have = have || i->result == elem[k];
                if (!of || have) continue;
                if (nb == MAXV || ne == MAXV) return false;
                if (i->op == IR_ELEM_PTR) elem[ne++] = i->result;
                else if (i->result->type && i->result->type->kind == IRT_ARRAY) base[nb++] = i->result;
                else continue;
                grew = true;
            }
    }
    for (IrBlock *b = f->blocks; b; b = b->next) {
        for (int k = 0; k < nb; k++) if (b->term.cond == base[k]) return false;
        for (int k = 0; k < ne; k++) if (b->term.cond == elem[k]) return false;
        for (IrInstr *i = b->instrs; i; i = i->next) {
            if (i == st) continue;
            for (IrPhiArg *a = i->op == IR_PHI ? i->phi_args : NULL; a; a = a->next) {
                for (int k = 0; k < nb; k++) if (a->value == base[k]) return false;
                for (int k = 0; k < ne; k++) if (a->value == elem[k]) return false;
            }
            for (int j = 0; j < i->n_operands; j++) {
                bool is_b = false, is_e = false;
                for (int k = 0; k < nb; k++) is_b = is_b || i->operands[j] == base[k];
                for (int k = 0; k < ne; k++) is_e = is_e || i->operands[j] == elem[k];
                if (!is_b && !is_e) continue;
                bool reads = j == 0 && (i->op == IR_LOAD || i->op == IR_CONSUME || (is_b && i->op == IR_ELEM_PTR));
                if (!reads) return false;
            }
        }
    }
    return true;
}
// `*p` read or written as one C value: the types whose C spelling is a value of that type. An array is
// its base address, and the rest have no value; each has its own case or is a bug here.
static void ir_c_value_only(const IrType *t, const char *what) {
    if (t) switch (t->kind) {
        case IRT_INT: case IRT_BOOL: case IRT_FLOAT: case IRT_FUNC: case IRT_VECTOR:
        case IRT_PTR: case IRT_SLICE: case IRT_STRUCT: case IRT_SUM: return;
        case IRT_ARRAY: case IRT_UNIT: case IRT_NEVER: case IRT_ZINT: break;
    }
    fprintf(stderr, "internal error: the C backend has no %s of a value of type kind %d\n", what, t ? (int)t->kind : -1);
    exit(70);
}
// ★ `==` AND `!=` ARE EXACT TOO. C compares -1 and 4294967295 as two u32, equal; the IR, the judge and the interpreter compare
// the numbers. A bound `n u32 != a` is a hint for the C compiler, and there the hint was false in a right program. The operand
// that has to be asked for its sign: the signed one, unless C's own conversion keeps it or it is a constant not below 0.
static const IrValue *ir_c_eq_sign(const IrInstr *i) {
    const IrType *a = i->operands[0]->type, *b = i->operands[1]->type;
    if ((i->aux.cmp != IR_CMP_EQ && i->aux.cmp != IR_CMP_NE) || !a || !b || a->kind != IRT_INT || b->kind != IRT_INT || a->is_signed == b->is_signed) return NULL;
    const IrValue *s = i->operands[a->is_signed ? 0 : 1], *u = i->operands[a->is_signed ? 1 : 0];
    int su = u->type->bits > 64 ? 128 : ir_c_stdbits(u->type->bits), ss = s->type->bits > 64 ? 128 : ir_c_stdbits(s->type->bits);
    if (su < 32 || ss > su) return NULL;
    const IrInstr *d = ir_wc_def(s, i);
    return d && d->op == IR_CONST && d->aux.imm >= 0 ? NULL : s;
}
// Does a value of this type need more than 16 bytes of alignment? Only a vector of more than 16 bytes does, and what holds one.
static bool ir_c_over_16(const IrType *t, int d) {
    if (!t || d > 64) return t != NULL;                        // types nest less deep than that (nesting.h)
    if (t->kind == IRT_VECTOR) return (int64_t)t->array_len * (t->elem && t->elem->bits > 8 ? t->elem->bits : 8) / 8 > 16;
    if (t->kind == IRT_ARRAY) return ir_c_over_16(t->elem, d + 1);
    if (t->kind != IRT_STRUCT && t->kind != IRT_SUM) return false;
    for (int k = 0; t->fields && k < t->n_fields; k++) if (ir_c_over_16(t->fields[k], d + 1)) return true;
    return false;
}
// ★ EVERY VALUE GETS A VARIABLE OF ITS OWN TYPE, AND NONE IS FOLDED INTO A LARGER EXPRESSION. `(a - b) == c` on u8 is 8 bits wide
// in Lain; written as one C expression the difference is an int, and -1 is not 255. The assignment to a uint8_t is what cuts it.
// gcc and clang make registers of the variables, so it costs nothing. A result written straight to its place has to keep this,
// and if two values ever share one slot, the loans say where the first one ends, not the names.
static void ir_emit_instr_c(IrInstr *i, FILE *o) {
    switch (i->op) {
        case IR_CONST:
            if (i->result->type && i->result->type->kind==IRT_FLOAT)
                 if (i->aux.fimm > 1.7976931348623157e308 || i->aux.fimm < -1.7976931348623157e308)
                     fprintf(o, "  v%d = %s__builtin_inf();\n", i->result->id, i->aux.fimm < 0 ? "-" : "");
                 else fprintf(o, "  v%d = %.17g;\n", i->result->id, i->aux.fimm);
            // INT64_MIN has no C literal: `-9223372036854775808` negates an UNSIGNED constant
            // (gcc: "integer constant is so large that it is unsigned"), and reaches an int64_t
            // only through an implementation-defined conversion (I.119: the bit pattern of
            // 9223372036854775808 as a u64, and of 0x8000000000000000).
            else if (i->aux.imm == INT64_MIN) fprintf(o, "  v%d = (-9223372036854775807LL - 1);\n", i->result->id);
            else fprintf(o, "  v%d = %lld;\n", i->result->id, (long long)i->aux.imm);
            break;
        case IR_ALLOCA: // array decays to its element base; scalar takes the slot address
            if (i->data) {              // a module constant table: the static array itself
                fprintf(o, "  v%d = (", i->result->id); ir_ctype(i->data->type->elem, o);
                fprintf(o, "*)%.*s;\n", (int)i->data->name->length, i->data->name->name);
                break;
            }
            if (i->n_operands >= 1) {   // DYNAMIC: `count` elements, allocated in this frame
                fprintf(o, "  v%d = (", i->result->id);
                ir_ctype(i->aux.alloca_ty, o);
                // clang's __builtin_alloca aligns to 16, gcc's to the largest alignment there is: `var a S[n]`, S with a u8x32, was
                // a crash in every second run. The alignment is said where 16 do not suffice.
                bool wide = ir_c_over_16(i->aux.alloca_ty, 0);
                fprintf(o, "*)__builtin_alloca%s(v%d * sizeof(", wide ? "_with_align" : "", i->operands[0]->id);
                ir_ctype(i->aux.alloca_ty, o); fputs(wide ? "), 8 * _Alignof(" : "));\n", o);
                if (wide) { ir_ctype(i->aux.alloca_ty, o); fputs("));\n", o); }
                // ★ STACK-CLASH PROBING (I.121). An allocation larger than the stack's guard gap
                // could skip it, and the first write land in whatever lies below. Touch the new
                // region page by page from its top (next to the old stack pointer) down, as gcc's
                // -fstack-clash-protection does: an oversized array faults AT the guard, like any
                // stack overflow, before anything beyond it is written.
                fprintf(o, "  { size_t _n%d = (size_t)v%d * sizeof(", i->result->id, i->operands[0]->id);
                ir_ctype(i->aux.alloca_ty, o);
                fprintf(o, "); volatile char *_p%d = (volatile char *)v%d;\n", i->result->id, i->result->id);
                fprintf(o, "    while (_n%d > 0) { _p%d[_n%d - 1] = 0; _n%d = _n%d > 4096 ? _n%d - 4096 : 0; } }\n",
                        i->result->id, i->result->id, i->result->id, i->result->id, i->result->id, i->result->id);
                break;
            }
            if (i->aux.alloca_ty && i->aux.alloca_ty->kind==IRT_ARRAY)
                 fprintf(o, "  v%d = slot%d;\n",  i->result->id, i->result->id);
            else fprintf(o, "  v%d = &slot%d;\n", i->result->id, i->result->id);
            break;
        case IR_ELEM_PTR: {
            // A LANE of a vector: the base points at the vector, and `&p[k]` would be the k-th
            // VECTOR. The lane is `(lane *)p + k` (a vector type aliases its lane type in gcc
            // and clang). `&v[k]` on a vector VALUE is a gcc extension clang refuses.
            IrType *bt = i->operands[0]->type;
            IrType *vt = (bt && bt->kind==IRT_PTR && bt->elem && bt->elem->kind==IRT_VECTOR) ? bt->elem
                       : (bt && bt->kind==IRT_VECTOR) ? bt : NULL;
            if (vt && vt->elem) {
                fprintf(o, "  v%d = (", i->result->id); ir_ctype(vt->elem, o);
                fprintf(o, " *)%sv%d + v%d;\n", bt->kind==IRT_VECTOR ? "&" : "",
                        i->operands[0]->id, i->operands[1]->id);
                break;
            }
            fprintf(o, "  v%d = &v%d[v%d];\n", i->result->id, i->operands[0]->id, i->operands[1]->id);
            break;
        }
        case IR_FIELD_PTR: {   // base is a struct pointer; name the field from its type
            IrType *st = i->operands[0]->type ? i->operands[0]->type->elem : NULL;
            if (st && ir_struct_layout(st).packed) break;   // bits, not an address: see ir_pk_of
            IrName *fn = (st && st->kind==IRT_STRUCT && i->aux.field_idx < st->n_fields)
                     ? st->field_names[i->aux.field_idx] : NULL;
            // An ARRAY field is already a base pointer once named — C decays it — so taking
            // its address would be one indirection too many.
            const char *amp = (i->result->type && i->result->type->kind==IRT_ARRAY) ? "" : "&";
            if (fn) fprintf(o, "  v%d = %sv%d->%.*s;\n", i->result->id, amp, i->operands[0]->id,
                            (int)fn->length, fn->name);
            else    fprintf(o, "  v%d = %sv%d->f%d;\n", i->result->id, amp, i->operands[0]->id, i->aux.field_idx);
            break;
        }
        case IR_ASSUME: case IR_ASSERT: case IR_CONSUME: break;  // verification-only; an established
                                                                 // assume's HINT: see ir_emit_hints
        // A WIDE access reads/writes more than the pointer's element type: a 16-lane vector
        // load through a `uint8_t*`. `*p` is a type error there, and a cast would assert an
        // alignment the address need not have — memcpy is the well-defined spelling and gcc
        // turns it into the single instruction anyway.
        case IR_LOAD:
            if (ir_pk_of(i->operands[0])) { ir_emit_packed_load(i, o); break; }
            // An array's C value is its base, so reading the whole of one names its storage (fa2).
            if (i->result->type && i->result->type->kind == IRT_ARRAY) {
                fprintf(o, "  v%d = v%d;\n", i->result->id, i->operands[0]->id); break;
            }
            ir_c_value_only(i->result->type, "load");
            if (i->result->type && i->result->type->kind==IRT_VECTOR
                && i->operands[0]->type && i->operands[0]->type->elem
                && i->operands[0]->type->elem->kind != IRT_VECTOR)
                 fprintf(o, "  __builtin_memcpy(&v%d, %sv%d, sizeof v%d);\n",
                         i->result->id, ir_rd_cast(i->operands[0], false), i->operands[0]->id, i->result->id);
            // Through a raw pointer: a copy of the bytes, in the type `*p` would read (ir_rd_of).
            else if (ir_rd_of(i->operands[0]) && i->operands[0]->type
                     && ir_c_byte_copy(i->operands[0]->type->elem)) {
                fputs("  { ", o); ir_ctype(i->operands[0]->type->elem, o);
                fprintf(o, " lain_m; __builtin_memcpy(&lain_m, %sv%d, sizeof lain_m); v%d = lain_m; }\n",
                        ir_rd_cast(i->operands[0], false), i->operands[0]->id, i->result->id);
            }
            else fprintf(o, "  v%d = *v%d;\n", i->result->id, i->operands[0]->id);
            break;
        case IR_STORE:
            if (ir_pk_of(i->operands[0])) { ir_emit_packed_store(i, o); break; }
            // ★ A WHOLE ARRAY IS COPIED (fa2). `mov a i32[4]` stores its parameter into a home slot,
            // and `*v1 = v0` wrote the pointer into the slot's first element: the callee read `a[1]`
            // through an element taken for an address (SEGV; the interpreter was right).
            // memmove, not memcpy: `a = a` and `s[i].a = s[j].a` with i == j copy an array onto itself, and C
            // defines no memcpy for that. Where the compiler can see two places it writes the same code for both.
            if (i->operands[1]->type && i->operands[1]->type->kind == IRT_ARRAY) {
                if (i->operands[1]->type->array_len > 0 && !ir_home_named(i))
                    fprintf(o, "  __builtin_memmove(%sv%d, %sv%d, %lld * sizeof *v%d);\n", ir_rd_cast(i->operands[0], true), i->operands[0]->id,
                            ir_rd_cast(i->operands[1], false), i->operands[1]->id, (long long)i->operands[1]->type->array_len, i->operands[0]->id);
                else fprintf(o, "  v%d = v%d;\n", i->operands[0]->id, i->operands[1]->id);
                break;
            }
            ir_c_value_only(i->operands[1]->type, "store");
            if (i->operands[1]->type && i->operands[1]->type->kind==IRT_VECTOR
                && i->operands[0]->type && i->operands[0]->type->elem
                && i->operands[0]->type->elem->kind != IRT_VECTOR)
                 fprintf(o, "  __builtin_memcpy(%sv%d, &v%d, sizeof v%d);\n",
                         ir_rd_cast(i->operands[0], true), i->operands[0]->id, i->operands[1]->id, i->operands[1]->id);
            else {
                // ── A POINTER SLOT WRITTEN FROM AN INTEGER NEEDS THE CAST SPELLED ────────
                // `var p *i32 = 0` is a null pointer, and the IR says so exactly: a `const 0`
                // of integer type stored into a `*i32` slot. C does not accept that silently
                // — it is `-Wint-conversion`, "makes pointer from integer without a cast", and
                // this corpus promotes that warning to an ERROR on purpose, because the same
                // class WAS a live miscompile once (D-38 tier 1: a pointer stored in an int).
                //
                // The IR is right and the C spelling was incomplete. The cast is written from
                // the SLOT's type — the destination is what the value must become — and only
                // where the kinds actually disagree, so nothing else acquires a cast it does
                // not need.
                IrType *slot = i->operands[0]->type ? i->operands[0]->type->elem : NULL;
                IrType *val  = i->operands[1]->type;
                bool needs = slot && val && slot->kind != val->kind
                          && (slot->kind==IRT_PTR || slot->kind==IRT_FUNC);
                // Through a raw pointer: the value converted as `*p = v` would convert it, then
                // copied as bytes (ir_rd_of).
                bool bytes = ir_rd_of(i->operands[0]) && ir_c_byte_copy(slot);
                if (bytes) { fputs("  { ", o); ir_ctype(slot, o); fputs(" lain_m = ", o); }
                else { fputs("  *", o); fprintf(o, "v%d = ", i->operands[0]->id); }
                // Through `uintptr_t`, because the integer is typically narrower than a
                // pointer and a direct cast is `-Wint-to-pointer-cast`. The old emitter has
                // always spelled it this way — `(const uint8_t *)(uintptr_t)0LL` is how a
                // niche-packed `none` is written — so this is the same idiom, not a new one.
                if (needs) { fputc('(', o); ir_ctype(slot, o); fputs(")(uintptr_t)", o); }
                if (bytes) fprintf(o, "v%d; __builtin_memcpy((char *)v%d, &lain_m, sizeof lain_m); }\n",
                                   i->operands[1]->id, i->operands[0]->id);
                else fprintf(o, "v%d;\n", i->operands[1]->id);
            }
            break;
        case IR_SLICE_LEN:  fprintf(o, "  v%d = v%d.len;\n",  i->result->id, i->operands[0]->id); break;
        case IR_SLICE_DATA: fprintf(o, "  v%d = v%d.data;\n", i->result->id, i->operands[0]->id); break;
        case IR_MAKE_SLICE: fprintf(o, "  v%d = (", i->result->id); ir_ctype(i->result->type, o);
                            fprintf(o, "){ v%d, v%d };\n", i->operands[0]->id, i->operands[1]->id); break;
        case IR_STR_CONST:  fprintf(o, "  v%d = (uint8_t*)", i->result->id);
                            ir_emit_cstr(i->aux.str.bytes, i->aux.str.len, o); fputs(";\n", o); break;
        case IR_SIZEOF: case IR_ALIGNOF: {
            // An ARRAY type has no C name to put inside sizeof(); its size is N elements, with
            // no padding between them, and its alignment is its element's.
            IrType *qt = i->aux.alloca_ty;
            int64_t n = 1;
            while (qt && qt->kind == IRT_ARRAY) { n *= (qt->array_len > 0 ? qt->array_len : 0); qt = qt->elem; }
            // ★ CHECK THE NUMBER THE PROOFS USE (I.192). Where the type's C spelling has an exact
            // size (ir_fixed_size), the range analysis and the judge state @sizeof AS that number,
            // and the C compiler computes sizeof() on its own. The two agree by construction (the
            // C type comes from the same layout decision, and C fixes an exact-width type's size),
            // so the compiler is told to check it: a layout that drifted is a build error here,
            // never a proof about a size the program does not have.
            int64_t fx = i->op == IR_SIZEOF ? ir_fixed_size(i->aux.alloca_ty) : 0;
            if (fx > 0) {
                fprintf(o, "  _Static_assert(%lld * sizeof(", (long long)n); ir_ctype(qt, o);
                fprintf(o, ") == %lld, \"@sizeof: the size the analyses use is the C compiler's\");\n", (long long)fx);
            }
            fprintf(o, "  v%d = (uint64_t)", i->result->id);
            if (i->op == IR_SIZEOF) fprintf(o, "%lld * ", (long long)n);
            fputs(i->op == IR_SIZEOF ? "sizeof(" : "_Alignof(", o);
            ir_ctype(qt, o); fputs(");\n", o);
            break;
        }
        case IR_CTZ: case IR_CLZ: case IR_POPCOUNT: {
            // ★ AT THE OPERAND'S WIDTH (bi1). `__builtin_clz((unsigned)x)` counted at 32 bits for every
            // operand: a u8 or u16 was PROMOTED (@clz of u8 1 was 31, @popcount of i8 -1 counted the
            // sign extension, 32) and a u64 was TRUNCATED (@ctz of 1 << 40 was ctz(0), undefined),
            // while the interpreter and the analyses count at the real width (interp.h): `t[@clz(x)]`
            // on a u8 was proved in [0, 7] and read t[31] (hole 36). Now the value's own w bits,
            // zero-extended to 64 (a signed operand read as its unsigned pattern), go to the 64-bit
            // builtins, and @clz subtracts the 64 - w leading zeros the extension adds.
            const IrType *ot = i->operands[0]->type;
            int w = (ot && ot->kind == IRT_INT && ot->bits > 0) ? ot->bits : 32;
            if (w > 64) {
                fprintf(stderr, "internal error: @%s of a %d-bit operand reached the C backend\n",
                        i->op == IR_CTZ ? "ctz" : i->op == IR_CLZ ? "clz" : "popcount", w);
                exit(70);
            }
            unsigned long long mask = w >= 64 ? ~0ULL : ((1ULL << w) - 1);
            fprintf(o, "  v%d = (uint32_t)(%s((uint64_t)v%d & 0x%llxULL)", i->result->id,
                    i->op==IR_CTZ ? "__builtin_ctzll" : i->op==IR_CLZ ? "__builtin_clzll" : "__builtin_popcountll",
                    i->operands[0]->id, mask);
            if (i->op == IR_CLZ && w < 64) fprintf(o, " - %d", 64 - w);
            fputs(");\n", o);
            break;
        }
        case IR_SHAPE: case IR_INIT:
        case IR_BORROW: case IR_BORROW_END: break;   // FACTS about a place; no runtime effect
        case IR_OPAQUE:
            // The construct was not modelled, so there is nothing faithful to emit. Produce a
            // zero of the right type and SAY SO in the output — a silent placeholder is how
            // `mk(i).x` came to read uninitialised memory. Codegen through this path is not
            // trustworthy; the IR records that, and the analyses havoc around it.
            if (i->result) {
                fprintf(o, "  v%d = 0;  /* OPAQUE: %s (unmodelled) */\n", i->result->id,
                        i->aux.opaque.why ? i->aux.opaque.why : "?");
            } else {
                fprintf(o, "  /* OPAQUE: %s (unmodelled) */\n",
                        i->aux.opaque.why ? i->aux.opaque.why : "?");
            }
            break;

        case IR_SUM_TAG: {
            IrType *st = i->operands[0]->type;
            IrLayout L = ir_layout_of(st);
            if (L.packed && L.all_empty) {            // the value already IS the ordinal
                fprintf(o, "  v%d = (int32_t)v%d;\n", i->result->id, i->operands[0]->id);
                break;
            }
            if (L.packed) {
                // tag = (v == s_a) ? a : (v == s_b) ? b : <the payload variant>
                fprintf(o, "  v%d = ", i->result->id);
                for (int k = 0; k < st->n_fields; k++) {
                    if (!L.has_sentinel[k]) continue;
                    fputc('(', o);
                    ir_emit_sentinel_cmp(L.backing, i->operands[0]->id, L.sentinel[k], o);
                    fprintf(o, ") ? %d : ", k);
                }
                fprintf(o, "%d;\n", L.primary);
                break;
            }
            fprintf(o, "  v%d = v%d.tag;\n", i->result->id, i->operands[0]->id);
            break;
        }
        case IR_SUM_PAYLOAD: {
            IrType *st = i->operands[0]->type;
            int k = i->aux.sum.variant, fi = i->aux.sum.field;
            {   IrLayout L = ir_layout_of(st);
                if (L.packed) {                        // the value is the payload
                    fprintf(o, "  v%d = (", i->result->id);
                    ir_ctype(i->result->type, o);
                    fprintf(o, ")v%d;\n", i->operands[0]->id);
                    break;
                } }
            IrType *pl = (st && k < st->n_fields) ? st->fields[k] : NULL;
            IrName *vn = (st && k < st->n_fields) ? st->field_names[k] : NULL;
            IrName *fn = (pl && fi < pl->n_fields) ? pl->field_names[fi] : NULL;
            fprintf(o, "  v%d = v%d.data.%.*s.", i->result->id, i->operands[0]->id,
                    vn?(int)vn->length:0, vn?vn->name:"");
            if (fn) fprintf(o, "%.*s;\n", (int)fn->length, fn->name);
            else    fprintf(o, "f%d;\n", fi);
            break;
        }
        case IR_SUM_NEW: {
            IrType *st = i->result->type;
            int k = i->aux.sum.variant;
            {   IrLayout L = ir_layout_of(st);
                if (L.packed && L.all_empty) {         // a plain enumeration: the ordinal
                    fprintf(o, "  v%d = (", i->result->id); ir_ctype(st, o); fprintf(o, ")%lldll;\n", (long long)k);
                    break;
                }
                if (L.packed) {
                    fprintf(o, "  v%d = (", i->result->id); ir_ctype(st, o); fputs(")", o);
                    if (L.has_sentinel[k]) {
                        // a payload-less variant: its spare bit pattern, as an integer the
                        // backing type can hold
                        if (L.backing && (L.backing->kind==IRT_PTR || L.backing->kind==IRT_SLICE))
                            fprintf(o, "(uintptr_t)%lldull;\n", L.sentinel[k]);
                        else fprintf(o, "%lldll;\n", L.sentinel[k]);
                    } else if (i->n_operands > 0) {
                        // the payload's own type, so an unchecked narrowing cannot reach the niche
                        IrType *pv = (st && k < st->n_fields) ? st->fields[k] : NULL;
                        IrType *p0 = (pv && pv->kind == IRT_STRUCT && pv->n_fields > 0) ? pv->fields[0] : pv;
                        ir_emit_landed(i->operands[0], p0, o); fputs(";\n", o);
                    } else {
                        fputs("0;\n", o);
                    }
                    break;
                } }
            IrType *pl = (st && k < st->n_fields) ? st->fields[k] : NULL;
            IrName *vn = (st && k < st->n_fields) ? st->field_names[k] : NULL;
            fprintf(o, "  v%d = (", i->result->id); ir_ctype(st, o);
            fprintf(o, "){ .tag = %d", k);
            if (pl && i->n_operands > 0) {
                fprintf(o, ", .data.%.*s = { ", vn?(int)vn->length:0, vn?vn->name:"");
                for (int j=0;j<i->n_operands;j++) {
                    IrName *fn = (j < pl->n_fields) ? pl->field_names[j] : NULL;
                    IrType *ft = (j < pl->n_fields) ? pl->fields[j] : NULL;
                    if (j) fputs(", ", o);
                    if (fn) fprintf(o, ".%.*s = ", (int)fn->length, fn->name);
                    else    fprintf(o, ".f%d = ", j);
                    if (ft && ft->kind == IRT_ARRAY) fputs("{0}", o);
                    else ir_emit_landed(i->operands[j], ft, o);
                }
                fputs(" }", o);
            }
            fputs(" };\n", o);
            // An array operand is its decayed base: COPY the elements into the payload's own
            // storage, as IR_STRUCT_NEW does.
            for (int j=0; pl && j<i->n_operands && j<pl->n_fields; j++) {
                if (!pl->fields[j] || pl->fields[j]->kind != IRT_ARRAY) continue;
                IrName *fn = pl->field_names[j];
                char m[160];
                if (fn) snprintf(m, sizeof m, "v%d.data.%.*s.%.*s", i->result->id, vn?(int)vn->length:0, vn?vn->name:"", (int)fn->length, fn->name);
                else    snprintf(m, sizeof m, "v%d.data.%.*s.f%d", i->result->id, vn?(int)vn->length:0, vn?vn->name:"", j);
                fprintf(o, "  __builtin_memcpy(%s, %sv%d, sizeof %s);\n", m, ir_rd_cast(i->operands[j], false), i->operands[j]->id, m);
            }
            break;
        }
        case IR_VEC_MOVEMASK: {   // the ISA's own lane-predicate reduction, where there is one
            IrType *vt = i->operands[0]->type;
            int lanes = vt ? (int)vt->array_len : 16;
            if (lanes == 16 || lanes == 32)
                fprintf(o, "  v%d = LAIN_MOVEMASK_%d(v%d);\n", i->result->id, lanes, i->operands[0]->id);
            else
                fprintf(o, "  v%d = lain_movemask_bytes((const unsigned char *)&v%d, %d);\n",
                        i->result->id, i->operands[0]->id, lanes);
            break;
        }
        case IR_VEC_SHUFFLE: {
            // Lane i = idx[i] < N ? t[idx[i]] : 0. GCC's __builtin_shuffle reads an index modulo
            // N, so the mask zeroes exactly the out-of-range lanes (with SSSE3 that is pshufb and
            // a compare). Clang has no variable-index __builtin_shuffle; the lane loop is the same
            // function, written out. The ISA is the C compiler's flag, never the language's.
            IrType *vt = i->result->type; int nl = vt ? (int)vt->array_len : 0;
            int r = i->result->id, t = i->operands[0]->id, x = i->operands[1]->id;
            if (i->aux.imm == 1) {     // every index is below N (lower.h): no zeroing to do
                fputs("#if defined(__GNUC__) && !defined(__clang__)\n", o);
                fprintf(o, "  v%d = __builtin_shuffle(v%d, v%d);\n", r, t, x);
                fputs("#else\n", o);
                fprintf(o, "  for (int lk = 0; lk < %d; lk++) v%d[lk] = v%d[v%d[lk]];\n", nl, r, t, x);
                fputs("#endif\n", o);
                break;
            }
            fputs("#if defined(__GNUC__) && !defined(__clang__)\n", o);
            fprintf(o, "  v%d = (", r); ir_ctype(vt, o);
            fprintf(o, ")(__builtin_shuffle(v%d, v%d) & (", t, x); ir_ctype(vt, o);
            fprintf(o, ")(v%d < %d));\n", x, nl);
            fputs("#else\n", o);
            fprintf(o, "  for (int lk = 0; lk < %d; lk++) v%d[lk] = v%d[lk] < %d ? v%d[v%d[lk]] : 0;\n",
                    nl, r, x, nl, t, x);
            fputs("#endif\n", o);
            break;
        }
        case IR_FUNC_REF: fprintf(o, "  v%d = %s", i->result->id, ir_ref_adapted(ir_ref_mod, i) ? "lain_c_" : "");
                          ir_emit_fname(i->aux.callee, o); fputs(";\n", o); break;
        // Two slices are equal iff same length and same bytes. `memcmp` is the C spelling of
        // the primitive; the length test comes first so a zero-length compare never reads.
        case IR_SEQ_EQ:
            fprintf(o, "  v%d = (v%d.len == v%d.len && __builtin_memcmp(v%d.data, v%d.data, "
                       "(size_t)v%d.len * sizeof *v%d.data) == 0);\n",
                    i->result->id, i->operands[0]->id, i->operands[1]->id,
                    i->operands[0]->id, i->operands[1]->id, i->operands[0]->id, i->operands[0]->id);
            break;
        case IR_STRUCT_NEW: {
            { IrStructLayout PL = ir_struct_layout(i->result->type);
              if (PL.packed) {                  // OR the fields, each masked, into place
                  fprintf(o, "  v%d = (uint%d_t)(0", i->result->id, PL.container_bits);
                  for (int k = 0; k < i->n_operands && k < PL.n; k++)
                      fprintf(o, " | (((uint64_t)v%d & 0x%llxULL) << %d)", i->operands[k]->id,
                              PL.width[k] >= 64 ? ~0ULL : ((1ULL << PL.width[k]) - 1), PL.off[k]);
                  fputs(");\n", o);
                  break;
              } }
            // An ARRAY field cannot be initialised from a pointer in a C compound literal, and
            // the IR's uniform model gives every array value as its decayed base. So brace the
            // array fields empty and COPY them in — which is what `M([10,20,30,40], 4)` means.
            // Every field is initialised BY NAME (`.pos = v1`): operand k is declared field k,
            // and the C struct's member order is the layout's to choose (DECIDE-U), so a
            // positional initialiser would assign whatever field happens to be stored k-th.
            IrType *sty = i->result->type;
            fprintf(o, "  v%d = (", i->result->id); ir_ctype(sty, o); fputs("){ ", o);
            for (int k=0;k<i->n_operands;k++){
                if (k) fputs(", ", o);
                IrType *ft = (sty && sty->kind==IRT_STRUCT && k < sty->n_fields) ? sty->fields[k] : NULL;
                IrName *fn = (sty && sty->kind==IRT_STRUCT && k < sty->n_fields && sty->field_names)
                           ? sty->field_names[k] : NULL;
                if (fn) fprintf(o, ".%.*s = ", (int)fn->length, fn->name);   // a VECTOR's lanes stay positional
                if (ft && ft->kind==IRT_ARRAY) fputs("{0}", o);
                else ir_emit_landed(i->operands[k], ft, o);
            }
            fputs(" };\n", o);
            for (int k=0;k<i->n_operands;k++){
                IrType *ft = (sty && sty->kind==IRT_STRUCT && k < sty->n_fields) ? sty->fields[k] : NULL;
                if (!ft || ft->kind!=IRT_ARRAY) continue;
                IrName *fn = sty->field_names ? sty->field_names[k] : NULL;
                fputs("  __builtin_memcpy(v", o); fprintf(o, "%d.", i->result->id);
                if (fn) fprintf(o, "%.*s", (int)fn->length, fn->name); else fprintf(o, "f%d", k);
                fprintf(o, ", %sv%d, sizeof v%d.", ir_rd_cast(i->operands[k], false), i->operands[k]->id, i->result->id);
                if (fn) fprintf(o, "%.*s", (int)fn->length, fn->name); else fprintf(o, "f%d", k);
                fputs(");\n", o);
            }
            break;
        }
        case IR_ICMP: {
            if (ir_emit_wide_cmp(i, o)) break;
            // Comparing a vector to a SCALAR broadcasts it, but gcc requires the scalar to be
            // at the LANE type: `v == 3` with an i32 literal against a u8 vector is rejected
            // as a truncating conversion. Cast it.
            IrType *lt = i->operands[0]->type, *rt2 = i->operands[1]->type;
            fprintf(o, "  v%d = ", i->result->id);
            // A VECTOR comparison in gcc yields a SIGNED integer vector of the same width,
            // whatever the operands' lane signedness — so a `u8x16` compare produces
            // `__vector(16) signed char` and the next `|` against the declared `Vec_16_u8` is
            // a hard type error. The IR is right that the result is a lane-shaped mask; the
            // SIGNEDNESS of gcc's mask is a backend detail, so the backend converts it.
            if (i->result->type && i->result->type->kind==IRT_VECTOR) {
                fputc('(', o); ir_ctype(i->result->type, o); fputc(')', o);
            }
            fputc('(', o);
            if (lt && lt->kind==IRT_VECTOR && rt2 && rt2->kind!=IRT_VECTOR) {
                fprintf(o, "v%d %s (", i->operands[0]->id, ir_cmp_c(i->aux.cmp));
                ir_ctype(lt->elem, o); fprintf(o, ")v%d);\n", i->operands[1]->id);
            } else if (rt2 && rt2->kind==IRT_VECTOR && lt && lt->kind!=IRT_VECTOR) {
                fputc('(', o); ir_ctype(rt2->elem, o);
                fprintf(o, ")v%d %s v%d);\n", i->operands[0]->id, ir_cmp_c(i->aux.cmp), i->operands[1]->id);
            } else if (i->aux.cmp >= IR_CMP_SLT && lt && rt2 && lt->kind==IRT_INT && rt2->kind==IRT_INT &&
                       lt->is_signed != rt2->is_signed && (i->aux.cmp < IR_CMP_ULT || lt->bits > 64 || rt2->bits > 64)) {
                // A SIGNED predicate compares the mathematical values (interp.h, ii_cmp_scalar), and
                // where a side is wider than 64 bits an unsigned one does too. With
                // one unsigned operand C would convert the signed one to unsigned, so it is spelled
                // out: the signed side's sign first, then both unsigned, exact at every width.
                int sa = lt->is_signed ? i->operands[0]->id : i->operands[1]->id;
                bool s_left = lt->is_signed, lessish = (i->aux.cmp == IR_CMP_SLT || i->aux.cmp == IR_CMP_SLE ||
                                                        i->aux.cmp == IR_CMP_ULT || i->aux.cmp == IR_CMP_ULE);
                // a negative signed side is below every unsigned value
                bool neg_makes_true = (s_left == lessish);
                const char *U = lt->bits > 64 || rt2->bits > 64 ? "unsigned __int128" : "uint64_t";
                fprintf(o, "(v%d %s 0) %s ((%s)v%d %s (%s)v%d));\n", sa, neg_makes_true ? "<" : ">=",
                        neg_makes_true ? "||" : "&&", U, i->operands[0]->id, ir_cmp_c(i->aux.cmp), U, i->operands[1]->id);
            } else if (i->aux.cmp >= IR_CMP_ULT && lt && rt2 && lt->kind==IRT_INT && rt2->kind==IRT_INT &&
                       (lt->is_signed || rt2->is_signed) &&   // two unsigned operands compare unsigned in C already
                       lt->bits <= 64 && rt2->bits <= 64) {   // as uint64 `w * h > 4096` forgot the product's high half
                // ★ AN UNSIGNED PREDICATE COMPARES AS uint64, as the interpreter does (interp.h,
                // ii_cmp_scalar). C's own conversions decided before, so a signed operand under a
                // U predicate compared signed in C and unsigned in the IR's meaning: the two
                // disagreed on `for i in -3..2`, and the analysis sided with the IR.
                fprintf(o, "(uint64_t)v%d %s (uint64_t)v%d);\n", i->operands[0]->id, ir_cmp_c(i->aux.cmp), i->operands[1]->id);
            } else if (lt && rt2 && lt->kind == IRT_PTR && rt2->kind == IRT_PTR &&
                       (i->aux.cmp == IR_CMP_EQ || i->aux.cmp == IR_CMP_NE || !i->in_unsafe)) {
                // ★ TWO POINTERS COMPARE BY THEIR ADDRESSES. In C one past the end of one array may or may not equal the start of
                // the next (gcc answers "no" from -O1 on where it sees both arrays), and `<` between two objects is undefined.
                // Safe code may write both. Only inside `unsafe` does `<` keep C's form: the program states there that the two are
                // in one object. As numbers gcc -O3 puts a second loop, for a pointer that passes the end of memory, before each
                // loop that runs up to an end.
                fprintf(o, "(uintptr_t)v%d %s (uintptr_t)v%d);\n", i->operands[0]->id, ir_cmp_c(i->aux.cmp), i->operands[1]->id);
            } else {
                const IrValue *s = ir_c_eq_sign(i);
                if (s) fprintf(o, i->aux.cmp == IR_CMP_EQ ? "v%d >= 0 && " : "v%d < 0 || ", s->id);
                fprintf(o, "v%d %s v%d);\n", i->operands[0]->id, ir_cmp_c(i->aux.cmp), i->operands[1]->id);
            }
            break;
        }
        case IR_NEG:
            if (i->result->type && i->result->type->kind == IRT_VECTOR && i->result->type->elem &&
                i->result->type->elem->kind == IRT_INT && i->result->type->elem->is_signed) {
                fprintf(o, "  v%d = (", i->result->id); ir_ctype(i->result->type, o);
                fputs(")(-(", o); ir_vec_unsigned_ctype(i->result->type, o);
                fprintf(o, ")v%d);\n", i->operands[0]->id);         // lane-wise wrap, as above
                break;
            }
            fprintf(o, "  v%d = -v%d;\n", i->result->id, i->operands[0]->id); break;
        case IR_BNOT:
            // bi1: at an odd UNSIGNED width the C container is wider than the type, and `~` set its
            // spare high bits: `~x` of a u4 1 was 254, not 14, outside the type's range that every
            // proof about it assumes. Mask to the type's bits (a signed odd width stays sign-extended).
            if (i->result->type && ir_c_odd_int(i->result->type) && !i->result->type->is_signed) {
                fprintf(o, "  v%d = (", i->result->id); ir_ctype(i->result->type, o);
                fprintf(o, ")(~(uint64_t)v%d & 0x%llxULL);\n", i->operands[0]->id,
                        (1ULL << i->result->type->bits) - 1);
                break;
            }
            fprintf(o, "  v%d = ~v%d;\n", i->result->id, i->operands[0]->id); break;
        case IR_CAST:   if (i->wrap == IR_WRAP_SATURATE && i->n_operands == 1 && i->operands[0]->type &&
                            i->operands[0]->type->kind == IRT_FLOAT && i->result->type &&
                            i->result->type->kind == IRT_INT && i->result->type->bits >= 1 &&
                            i->result->type->bits <= 64) {
                            // `x as| T` from a float (I.157): a NaN is 0, and x clamps to T's ends
                            // BEFORE the C conversion, which is undefined outside them. Both ends are
                            // powers of two, exact as hex literals; in between, the conversion
                            // truncates to a value of T.
                            IrType *dt = i->result->type; int nb = dt->bits;
                            __int128 tmin = dt->is_signed ? -((__int128)1 << (nb - 1)) : 0;
                            __int128 tmax = dt->is_signed ? ((__int128)1 << (nb - 1)) - 1 : ((__int128)1 << nb) - 1;
                            int x = i->operands[0]->id, r = i->result->id, top = dt->is_signed ? nb - 1 : nb;
                            fprintf(o, "  v%d = (v%d != v%d) ? (", r, x, x); ir_ctype(dt, o); fputs(")0 : ", o);
                            if (dt->is_signed) fprintf(o, "(v%d <= -0x1p%d) ? (", x, nb - 1);
                            else               fprintf(o, "(v%d <= 0.0) ? (", x);
                            ir_ctype(dt, o); fputs(")", o); ir_emit_c_int128(tmin, o);
                            fprintf(o, " : (v%d >= 0x1p%d) ? (", x, top);
                            ir_ctype(dt, o); fputs(")", o); ir_emit_c_int128(tmax, o);
                            fputs(" : (", o); ir_ctype(dt, o); fprintf(o, ")v%d;\n", x);
                            break;
                        }
                        if (i->wrap != IR_WRAP_CHECK &&
                            i->n_operands == 1 && i->operands[0]->type &&
                            i->operands[0]->type->kind == IRT_INT && i->result->type &&
                            i->result->type->kind == IRT_INT) { ir_emit_cast_policy(i, o); break; }
                        fprintf(o, "  v%d = (", i->result->id); ir_ctype(i->result->type, o);
                        fprintf(o, ")v%d;\n", i->operands[0]->id); break;
        case IR_CALL: {
            fputs("  ", o);
            if (i->result) fprintf(o, "v%d = ", i->result->id);
            // INDIRECT (no name): operand 0 is the callee value and the rest are arguments.
            int a0 = 0;
            if (i->aux.callee) ir_emit_fname(i->aux.callee, o);
            else if (i->n_operands >= 1) { fprintf(o, "v%d", i->operands[0]->id); a0 = 1; }
            fputc('(', o);
            for (int k=a0;k<i->n_operands;k++){
                if(k>a0)fputs(", ",o);
                IrValue *av = i->operands[k];
                // The other half of the convention: a slice argument is (length, pointer), in
                // that order, matching the parameter list. Neither side consults the other —
                // both read the type in front of them — which is what keeps them in step.
                // The one exception is a foreign callee, whose shape we do not get to pick.
                if (av && ir_c_slice_split(av->type)) {
                    if (ir_c_extern_slice(ir_emit_find(i->aux.callee)))
                        fprintf(o, "v%d.data", av->id);
                    else
                        fprintf(o, "v%d.len, v%d.data", av->id, av->id);
                } else {
                    // the parameter's type: the callee's, or the function type's for an indirect call
                    IrType *pt = NULL; int pi = k - a0;
                    if (i->aux.callee) {
                        IrFunc *cf = ir_emit_find(i->aux.callee); int q = 0;
                        for (IrParam *pp = cf ? cf->params : NULL; pp; pp = pp->next, q++)
                            if (q == pi) { pt = pp->value ? pp->value->type : NULL; break; }
                    } else if (a0 && i->operands[0]->type) {
                        IrType *ft = i->operands[0]->type;
                        if (ft->kind == IRT_PTR && ft->elem) ft = ft->elem;
                        if (ft->kind == IRT_FUNC && pi < ft->n_fields) pt = ft->fields[pi];
                    }
                    const IrInstr *fr = i->aux.callee && ir_c_callback(pt) && ir_emit_find(i->aux.callee) &&
                                        ir_emit_find(i->aux.callee)->is_extern ? ir_ref_of(av) : NULL;
                    if (fr) {
                        IrFunc *g = ir_emit_find(fr->aux.callee);
                        if (!g || !g->is_extern) fputs("lain_b_", o);
                        ir_emit_fname(fr->aux.callee, o);
                    } else ir_emit_landed(av, pt, o);
                }
            }
            fputs(");\n", o);
            break;
        }
        default:
            // `/%` and `/|` (DECIDE-M): the divisor -1 is the only one that can overflow, and it
            // is spelled out — a negation, except at TYPE_MIN, which wraps to itself or saturates
            // to MAX. No C division ever sees TYPE_MIN / -1. An operand narrower than the result is
            // widened BEFORE the negation: `(int64_t)-v0` negates an int32_t in `int`, and at the
            // minimum of an i32 that is undefined, though the i64 result holds 2147483648.
            if (i->n_operands == 2 && i->result && i->op == IR_SDIV && i->wrap != IR_WRAP_CHECK &&
                i->result->type && i->result->type->kind == IRT_INT) {
                int64_t tlo, thi; irtype_int_range(i->result->type, &tlo, &thi);
                int a = i->operands[0]->id, b = i->operands[1]->id, r = i->result->id;
                char mn[48], at[48];
                snprintf(mn, sizeof mn, "(%lldLL - 1)", (long long)(tlo + 1));
                if (i->wrap == IR_WRAP_SATURATE) snprintf(at, sizeof at, "%lldLL", (long long)thi);
                else snprintf(at, sizeof at, "%s", mn);
                fprintf(o, "  v%d = (v%d == -1) ? ((v%d == %s) ? (", r, b, a, mn);
                ir_ctype(i->result->type, o); fprintf(o, ")%s : (", at);
                ir_ctype(i->result->type, o); fputs(")-", o);
                IrType *dt = i->operands[0]->type;
                if (dt && dt->kind == IRT_INT && ir_int_storage_bits(dt->bits) < ir_int_storage_bits(i->result->type->bits)) {
                    fputc('(', o); ir_ctype(i->result->type, o); fputc(')', o);
                }
                fprintf(o, "v%d) : (", a);
                ir_ctype(i->result->type, o); fprintf(o, ")(v%d / v%d);\n", a, b);
                break;
            }
            // ★ A SIGNED `<<` IS A MULTIPLICATION BY 2^k IN LAIN, AND UNDEFINED IN C WHEN THE
            // OPERAND IS NEGATIVE. The analysis proves the result fits (vra_check_shift), so
            // `-3 << 2` is -12 and the interpreter says so, but `v0 << v5` on a negative int32_t
            // is C99 6.5.7p4 UB (UBSan: "left shift of negative value"). Computed in unsigned
            // and converted back, the bits are -12 exactly, whatever the wrap mode.
            if (i->n_operands == 2 && i->result &&
                (((i->wrap == IR_WRAP_MODULAR || (i->wrap == IR_WRAP_CHECK && i->unchecked && ir_c_odd_int(i->result->type)))
                  && (i->op == IR_ADD || i->op == IR_SUB || i->op == IR_MUL ||
                      (i->op == IR_SHL && ir_c_odd_int(i->result->type)))) ||   // bi1: `<<%` of a u4 kept 18
                 (i->op == IR_SHL && i->result->type && i->result->type->is_signed)) &&
                i->result->type && i->result->type->kind == IRT_INT) {
                ir_emit_modular(i, o);
                break;
            }
            // ★ ...AND A SIGNED LANE'S DIVISION WRAPS TOO (I.203). Spec 07: integer lanes wrap and
            // vector arithmetic carries no overflow obligation, so TYPE_MIN / -1 in a lane is TYPE_MIN
            // and TYPE_MIN % -1 is 0, as the interpreter computes them. `v0 / (int32_t)v1` gave C a
            // lane division that is undefined there: SIGFPE at -O0, where gcc scalarises the lanes
            // to idiv. The -1 divisor is spelled out as the scalar `/%` spells it: by a scalar, a
            // conditional; by a vector, its -1 lanes divide by 1 and the wrapped negation (or 0) is
            // selected back in by the lane mask. No C division sees TYPE_MIN / -1.
            if (i->n_operands == 2 && i->result && i->result->type && i->result->type->kind == IRT_VECTOR &&
                (i->op == IR_SDIV || i->op == IR_SREM) && i->result->type->elem &&
                i->result->type->elem->kind == IRT_INT && i->result->type->elem->is_signed &&
                i->operands[0]->type && i->operands[0]->type->kind == IRT_VECTOR && i->operands[1]->type &&
                (i->operands[1]->type->kind == IRT_VECTOR || i->operands[1]->type->kind == IRT_INT)) {
                IrType *vt = i->result->type;
                int a = i->operands[0]->id, b = i->operands[1]->id, r = i->result->id;
                bool div = i->op == IR_SDIV;
                if (i->operands[1]->type->kind == IRT_INT) {          // a scalar divisor
                    fprintf(o, "  v%d = (v%d == -1) ? ", r, b);
                    if (div) { fputc('(', o); ir_ctype(vt, o); fputs(")(-(", o); ir_vec_unsigned_ctype(vt, o); fprintf(o, ")v%d)", a); }
                    else { fputc('(', o); ir_ctype(vt, o); fprintf(o, ")(v%d - v%d)", a, a); }
                    fputs(" : (", o); ir_ctype(vt, o); fprintf(o, ")(v%d %s (", a, div ? "/" : "%");
                    ir_ctype(vt->elem, o); fprintf(o, ")v%d);\n", b);
                } else {                                            // a divisor per lane
                    fprintf(o, "  { "); ir_ctype(vt, o); fprintf(o, " m_ = (");
                    ir_ctype(vt, o); fprintf(o, ")(v%d == -1); ", b);
                    ir_ctype(vt, o); fprintf(o, " d_ = (v%d & ~m_) | (m_ & 1); ", b);
                    if (div) {
                        fprintf(o, "v%d = (m_ & (", r); ir_ctype(vt, o); fputs(")(-(", o);
                        ir_vec_unsigned_ctype(vt, o); fprintf(o, ")v%d)) | (~m_ & (v%d / d_)); }\n", a, a);
                    } else fprintf(o, "v%d = ~m_ & (v%d %% d_); }\n", r, a);
                }
                break;
            }
            // ★ A VECTOR'S LANES WRAP (the language's rule: sema exempts vector arithmetic from
            // the overflow check for that reason). On SIGNED lanes the C `+ - * <<` is signed
            // overflow, undefined: UBSan, on `i32x4 + i32x4` at 2147483647, "signed integer
            // overflow ... cannot be represented in type 'int'". Through the unsigned vector
            // type it is the wrap the language promises — the scalar `+%` rule, lane-wise.
            if (i->n_operands == 2 && i->result && i->result->type &&
                i->result->type->kind == IRT_VECTOR && i->result->type->elem &&
                i->result->type->elem->kind == IRT_INT && i->result->type->elem->is_signed &&
                (i->op == IR_ADD || i->op == IR_SUB || i->op == IR_MUL || i->op == IR_SHL) &&
                i->operands[0]->type && i->operands[1]->type &&
                (i->operands[0]->type->kind == IRT_VECTOR || i->operands[0]->type->kind == IRT_INT) &&
                (i->operands[1]->type->kind == IRT_VECTOR || i->operands[1]->type->kind == IRT_INT)) {
                IrType *vt = i->result->type;
                fprintf(o, "  v%d = (", i->result->id); ir_ctype(vt, o); fputs(")(", o);
                for (int k = 0; k < 2; k++) {
                    IrType *ot = i->operands[k]->type;
                    if (k) fprintf(o, " %s ", ir_arith_c(i->op));
                    fputc('(', o);
                    if (ot && ot->kind == IRT_VECTOR) ir_vec_unsigned_ctype(vt, o);
                    else fprintf(o, "uint%d_t", vt->elem->bits);
                    fprintf(o, ")v%d", i->operands[k]->id);
                }
                fputs(");\n", o);
                break;
            }
            if (i->op == IR_SDIV && i->exact_div && i->n_operands == 2 && i->result) {   // pd1: a shift, then the odd part
                int a = i->operands[0]->id, b = i->operands[1]->id;
                fprintf(o, "  v%d = (v%d >> __builtin_ctzll(v%d)) / (v%d >> __builtin_ctzll(v%d));\n", i->result->id, a, b, b, b);
                break;
            }
            if (i->n_operands == 2 && i->result) {
                fprintf(o, "  v%d = ", i->result->id);
                // Same reason as the vector comparison above: a mask's LANE SIGNEDNESS is
                // gcc's choice, not the IR's, so combining two masks with `|` can arrive at a
                // declared type that differs only in signedness. The IR agrees on the shape;
                // the backend reconciles the spelling.
                if (i->result->type && i->result->type->kind==IRT_VECTOR) {
                    fputc('(', o); ir_ctype(i->result->type, o); fputc(')', o);
                }
                fputc('(', o);
                ir_arith_operand_c(i, 0, o);
                fprintf(o, " %s ", ir_arith_c(i->op));
                ir_arith_operand_c(i, 1, o);
                fputs(");\n", o);
            }
            break;
    }
}

// A FIELD_PTR into a [packed] struct names BITS, not an address: it is emitted as nothing, and the
// LOAD or STORE through it becomes shift-and-mask on the container its base points to. The front
// end refuses every other use (a `var` reference, `&`), and ir_emit_func_c checks that none
// reached here — an escaping one would be a pointer to nothing.
static IrInstr **ir_pk_tab = NULL;      // value id -> its [packed] FIELD_PTR, per function
static int       ir_pk_n   = 0;
static IrInstr *ir_pk_of(IrValue *p) {
    return (p && ir_pk_tab && p->id >= 0 && p->id < ir_pk_n) ? ir_pk_tab[p->id] : NULL;
}
static void ir_pk_build(IrFunc *f, Arena *a) {
    ir_pk_n = f->next_value_id > 0 ? f->next_value_id : 0;
    ir_pk_tab = ir_pk_n ? arena_push_many_aligned(a, IrInstr*, ir_pk_n) : NULL;
    for (int k = 0; k < ir_pk_n; k++) ir_pk_tab[k] = NULL;
    for (IrBlock *b = f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next) {
            if (i->op != IR_FIELD_PTR || i->n_operands < 1 || !i->result) continue;
            IrValue *bv = i->operands[0];
            IrType *st = (bv && bv->type) ? bv->type->elem : NULL;
            if (st && ir_struct_layout(st).packed && i->result->id < ir_pk_n) ir_pk_tab[i->result->id] = i;
        }
    // Fail closed: a packed field's "address" may only be what a LOAD reads or a STORE writes.
    for (IrBlock *b = f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next)
            for (int q = 0; q < i->n_operands; q++) {
                if (!ir_pk_of(i->operands[q])) continue;
                if ((i->op == IR_LOAD || i->op == IR_STORE) && q == 0) continue;
                fprintf(stderr, "[E121] Error Ln %lld, Col %lld: a field of a [packed] struct is "
                        "used as an address (%s) — it is bits inside an integer and has none. "
                        "(internal: the front end should have refused this)\n",
                        (long long)i->line, (long long)i->col,
                        i->op == IR_CALL ? "passed to a call" : "an address use");
                exit(1);
            }
}
// The container a [packed] field lives in, read as `*vB` — or, behind a raw pointer (ir_rd_of),
// copied into `lain_m` first and named so.
static const char *ir_packed_container(IrValue *base, char *buf, size_t n, FILE *o) {
    if (!ir_rd_of(base)) { snprintf(buf, n, "*v%d", base->id); return buf; }
    fputs("  { ", o); ir_ctype(base->type->elem, o);
    fprintf(o, " lain_m; __builtin_memcpy(&lain_m, (const char *)v%d, sizeof lain_m);", base->id);
    return "lain_m";
}
static void ir_emit_packed_load(IrInstr *i, FILE *o) {
    IrInstr *fp = ir_pk_of(i->operands[0]);
    IrStructLayout L = ir_struct_layout(fp->operands[0]->type->elem);
    int k = fp->aux.field_idx, w = L.width[k];
    unsigned long long m = w >= 64 ? ~0ULL : ((1ULL << w) - 1);
    char buf[32]; const char *c = ir_packed_container(fp->operands[0], buf, sizeof buf, o);
    fprintf(o, "  v%d = (", i->result->id); ir_ctype(i->result->type, o); fputs(")", o);
    if (L.sgn[k] && w < 64)                 // sign-extend the field's top bit
        fprintf(o, "((int64_t)(((((uint64_t)%s >> %d) & 0x%llxULL) ^ 0x%llxULL) - 0x%llxULL));",
                c, L.off[k], m, 1ULL << (w - 1), 1ULL << (w - 1));
    else
        fprintf(o, "(((uint64_t)%s >> %d) & 0x%llxULL);", c, L.off[k], m);
    fputs(c == buf ? "\n" : " }\n", o);
}
static void ir_emit_packed_store(IrInstr *i, FILE *o) {
    IrInstr *fp = ir_pk_of(i->operands[0]);
    IrStructLayout L = ir_struct_layout(fp->operands[0]->type->elem);
    int k = fp->aux.field_idx, w = L.width[k], b = fp->operands[0]->id;
    unsigned long long m = w >= 64 ? ~0ULL : ((1ULL << w) - 1);
    char buf[32]; const char *c = ir_packed_container(fp->operands[0], buf, sizeof buf, o);
    fprintf(o, "  %s = (uint%d_t)(((uint64_t)%s & ~(0x%llxULL << %d)) | (((uint64_t)v%d & 0x%llxULL) << %d));",
            c, L.container_bits, c, m, L.off[k], i->operands[1]->id, m, L.off[k]);
    if (c == buf) fputc('\n', o);
    else fprintf(o, " __builtin_memcpy((char *)v%d, &lain_m, sizeof lain_m); }\n", b);
}

// ── AN ACCESS THROUGH A RAW POINTER IS A COPY OF BYTES (al1) ───────────────────────────────
// `unsafe` may cast a pointer to any pointee type, and C calls an access whose type is not the
// object's undefined (C11 6.5p7, effective types): gcc and clang assume a `float` store leaves
// an `int32_t` alone. p24 stored 1 through a `*var i32`, 0.0 through a `*var f32` cast from the
// same address, read the `i32` back, and the build returned the 1 it had stored at -O2 and -O3
// (0 at -O0 and in the interpreter). `-fno-strict-aliasing` hid it, but a flag the reader must
// remember is not a semantics. So an access whose address a raw pointer reached is emitted as
// `__builtin_memcpy` through a local of the type `*p` names: C defines a copy of the bytes
// whatever the object's type, type-based alias analysis leaves it alone (as a character access),
// and gcc and clang emit the same one load or store. It is also defined at any alignment.
//
// "A raw pointer reached it" is a fact about the ADDRESS, not its type: `p.v` through a `*var S`
// is a FIELD_PTR whose own type is not raw, and `set(var *q)` hands `set` a borrow that IS q, so
// the floats `set` stores went past TBAA again inside the caller it was inlined into. The set is
// closed under the address steps (field, element, cast, arithmetic, slice data, a local slot
// that stored one, a phi), into a callee's parameter (`fed`, direct calls and, for an indirect
// one, every function whose address is taken) and back out of a return (`ret`), to a fixed point
// over the module. What no raw pointer reached (locals, borrows and slices of safe code) keeps
// its typed access.
static bool ir_c_byte_copy(const IrType *t) {
    return t && t->kind != IRT_ARRAY && t->kind != IRT_UNIT && t->kind != IRT_NEVER
             && t->kind != IRT_ZINT;
}
typedef struct { IrFunc *f; bool *fed, *rd, *slot; bool ret, taken; } IrRdFn;
static IrRdFn *ir_rd_fns = NULL; static int ir_rd_nf = 0;
static bool   *ir_rd_cur = NULL; static int ir_rd_ncur = 0;
static bool ir_rd_of(IrValue *p) {
    return p && ir_rd_cur && p->id >= 0 && p->id < ir_rd_ncur && ir_rd_cur[p->id];
}
static IrRdFn *ir_rd_named(const IrName *n) {
    for (int k = 0; n && k < ir_rd_nf; k++) {
        const IrName *g = ir_rd_fns[k].f->name;
        if (g && g->length == n->length && memcmp(g->name, n->name, (size_t)n->length) == 0) return &ir_rd_fns[k];
    }
    return NULL;
}
static int ir_n_params(const IrFunc *f) { int n = 0; for (IrParam *p = f->params; p; p = p->next) n++; return n; }
// One function's set, given what its callers feed it; monotone, so it only grows across rounds.
static bool ir_rd_func(IrRdFn *F, bool indirect_ret) {
    IrFunc *f = F->f; int n = f->next_value_id; bool grew = false, ch = true;
#define IR_RD(v) ((v) && (v)->id >= 0 && (v)->id < n && F->rd[(v)->id])
    int k = 0;
    for (IrParam *p = f->params; p; p = p->next, k++)
        if (p->value && p->value->id < n && !F->rd[p->value->id]
            && ((p->value->type && p->value->type->is_raw) || (F->fed && F->fed[k])))
            F->rd[p->value->id] = grew = true;
    while (ch) {
        ch = false;
        for (IrBlock *b = f->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next) {
                IrValue *v = i->result, *a0 = i->n_operands > 0 ? i->operands[0] : NULL;
                if (i->op == IR_STORE && i->n_operands >= 2 && a0 && a0->id >= 0 && a0->id < n
                    && IR_RD(i->operands[1]) && !F->slot[a0->id]) { F->slot[a0->id] = ch = true; continue; }
                if (!v || v->id < 0 || v->id >= n || F->rd[v->id]) continue;
                bool r = v->type && v->type->kind == IRT_PTR && v->type->is_raw;
                switch (i->op) {
                    case IR_FIELD_PTR: case IR_ELEM_PTR: case IR_CAST: case IR_SLICE_DATA:
                    case IR_MAKE_SLICE: case IR_SUBSLICE: r = r || IR_RD(a0); break;
                    case IR_ADD: case IR_SUB: r = r || IR_RD(a0) || (i->n_operands > 1 && IR_RD(i->operands[1])); break;
                    case IR_PHI: for (IrPhiArg *pa = i->phi_args; pa; pa = pa->next) r = r || IR_RD(pa->value); break;
                    case IR_LOAD: r = r || (a0 && a0->id >= 0 && a0->id < n && F->slot[a0->id]); break;
                    case IR_CALL: {
                        IrRdFn *G = i->aux.callee ? ir_rd_named(i->aux.callee) : NULL;
                        r = r || (G ? G->ret : (!i->aux.callee && indirect_ret));
                        break;
                    }
                    default: break;
                }
                if (r) F->rd[v->id] = ch = true;
            }
        grew = grew || ch;
    }
#undef IR_RD
    return grew;
}
static bool ir_rd_feed(IrRdFn *G, IrInstr *call, int first, const bool *rd, int n) {
    bool ch = false; int k = 0;
    if (!G->fed || ir_n_params(G->f) != call->n_operands - first) return false;
    for (IrParam *p = G->f->params; p; p = p->next, k++) {
        IrValue *a = call->operands[first + k];
        if (a && a->id >= 0 && a->id < n && rd[a->id] && !G->fed[k]) G->fed[k] = ch = true;
    }
    return ch;
}
static void ir_rd_build(IrFunc *funcs, Arena *a) {
    ir_rd_nf = 0; ir_rd_cur = NULL; ir_rd_ncur = 0;
    for (IrFunc *f = funcs; f; f = f->next) if (!f->is_extern && f->next_value_id > 0) ir_rd_nf++;
    ir_rd_fns = ir_rd_nf ? arena_push_many_aligned(a, IrRdFn, ir_rd_nf) : NULL;
    int k = 0;
    for (IrFunc *f = funcs; f; f = f->next) {
        if (f->is_extern || f->next_value_id <= 0) continue;
        IrRdFn *F = &ir_rd_fns[k++]; int n = f->next_value_id, np = ir_n_params(f);
        F->f = f; F->ret = F->taken = false;
        F->rd = arena_push_many_aligned(a, bool, n); F->slot = arena_push_many_aligned(a, bool, n);
        F->fed = np ? arena_push_many_aligned(a, bool, np) : NULL;
        for (int j = 0; j < n; j++) F->rd[j] = F->slot[j] = false;
        for (int j = 0; j < np; j++) F->fed[j] = false;
    }
    for (int q = 0; q < ir_rd_nf; q++)
        for (IrBlock *b = ir_rd_fns[q].f->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next)
                if (i->op == IR_FUNC_REF) { IrRdFn *G = ir_rd_named(i->aux.callee); if (G) G->taken = true; }
    for (bool ch = true; ch; ) {
        ch = false;
        bool indirect_ret = false;
        for (int q = 0; q < ir_rd_nf; q++) indirect_ret = indirect_ret || (ir_rd_fns[q].taken && ir_rd_fns[q].ret);
        for (int q = 0; q < ir_rd_nf; q++) {
            IrRdFn *F = &ir_rd_fns[q]; int n = F->f->next_value_id;
            if (ir_rd_func(F, indirect_ret)) ch = true;
            for (IrBlock *b = F->f->blocks; b; b = b->next) {
                IrValue *rv = b->term.kind == IR_TERM_RET ? b->term.cond : NULL;
                if (rv && rv->id >= 0 && rv->id < n && F->rd[rv->id] && !F->ret) F->ret = ch = true;
                for (IrInstr *i = b->instrs; i; i = i->next) {
                    if (i->op != IR_CALL) continue;
                    if (i->aux.callee) { IrRdFn *G = ir_rd_named(i->aux.callee); if (G && ir_rd_feed(G, i, 0, F->rd, n)) ch = true; }
                    else for (int g = 0; g < ir_rd_nf; g++)
                        if (ir_rd_fns[g].taken && ir_rd_feed(&ir_rd_fns[g], i, 1, F->rd, n)) ch = true;
                }
            }
        }
    }
}
// The table for the function being emitted; one emitted on its own gets a set of its own.
static void ir_rd_enter(IrFunc *f, Arena *a) {
    for (int k = 0; k < ir_rd_nf; k++)
        if (ir_rd_fns[k].f == f) { ir_rd_cur = ir_rd_fns[k].rd; ir_rd_ncur = f->next_value_id; return; }
    int n = f->next_value_id > 0 ? f->next_value_id : 0;
    IrRdFn F = { f, NULL, NULL, NULL, false, false };
    if (n) {
        F.rd = arena_push_many_aligned(a, bool, n); F.slot = arena_push_many_aligned(a, bool, n);
        for (int j = 0; j < n; j++) F.rd[j] = F.slot[j] = false;
        ir_rd_func(&F, false);
    }
    ir_rd_cur = F.rd; ir_rd_ncur = n;
}

// ★ #line DIRECTIVES (I.100). The emitted C had none since the IR emitter replaced src/emit/
// (2026-09-23), so a debugger or a gcc warning pointed into out.c, and `--no-line-directives` was
// parsed, documented and read nowhere. A function's C now maps to its source, the file being the
// function's own (IrFunc.src_file, I.98) as the command line gave it; the prelude and the
// helpers, which are not Lain, come before every function and carry none. `#line N` names the
// NEXT line and C counts on from it, so a directive is written exactly where C's count would
// differ from the source line: the body is written with markers (a line before each instruction
// and each return, the prologue's bounds), then rewritten counting C lines. A prologue line (a
// local, a split slice parameter rebuilt) is the function's first line: counted on from a
// directive before the header, a 17-line file's locals sat at lines 7 to 55 in the line table.
// A global, so a tool that embeds the compiler (the Lain Debugger's probe) can set it as the
// flag does; off, the C is what it was, byte for byte.
bool ir_emit_line_directives = true;
const char *ir_emit_main_file  = NULL;   // the program's file, as given on the command line
const char *ir_emit_import_dir = NULL;   // an import's src_file is relative to it, when not to the cwd
static bool ir_line_marks = false;       // writing a body with markers (ir_emit_func_c)
static void ir_emit_cstr_path(FILE *o, const char *s) {
    for (; *s; s++) { if (*s == '"' || *s == '\\') fputc('\\', o); fputc(*s, o); }
}
static void ir_emit_line(FILE *o, const IrFunc *f, isize line) {
    (void)f;
    if (ir_line_marks && line > 0) fprintf(o, "\001%lld\n", (long long)line);
}
static void ir_line_rewrite(FILE *in, const IrFunc *f, const char *file, FILE *o) {
    long long expected = -1, first = 0, n;
    bool named = false, prologue = false;
    char line[8192];
    while (fgets(line, sizeof line, in)) {
        if (line[0] == '\001') {
            n = atoll(line + 1);
            if (!first) first = n;
            if (n != expected) {
                if (!named) {
                    fprintf(o, "#line %lld \"", n);
                    if (f->src_file && ir_emit_import_dir && f->src_file[0] != '/') {
                        ir_emit_cstr_path(o, ir_emit_import_dir); fputc('/', o);
                    }
                    ir_emit_cstr_path(o, file); fputs("\"\n", o);
                    named = true;
                } else fprintf(o, "#line %lld\n", n);
                expected = n;
            }
            continue;
        }
        if (line[0] == '\002') { prologue = line[1] == 'B'; continue; }
        if (prologue && first && expected != first) { fprintf(o, "#line %lld\n", first); expected = first; }
        fputs(line, o);
        if (strchr(line, '\n') && expected > 0) expected++;   // a line longer than the buffer counts once
    }
}

static void ir_emit_func_body_c(IrFunc *f, IrFunc *mod, FILE *o, Arena *a);
static void ir_emit_func_c(IrFunc *f, IrFunc *mod, FILE *o, Arena *a) {
    const char *file = f->src_file ? f->src_file : ir_emit_main_file;
    FILE *t = ir_emit_line_directives && file ? tmpfile() : NULL;
    if (!t) { ir_emit_func_body_c(f, mod, o, a); return; }
    ir_line_marks = true;
    ir_emit_func_body_c(f, mod, t, a);
    ir_line_marks = false;
    rewind(t);
    ir_line_rewrite(t, f, file, o);
    fclose(t);
}
static void ir_emit_func_body_c(IrFunc *f, IrFunc *mod, FILE *o, Arena *a) {
    ir_pk_build(f, a);
    ir_rd_enter(f, a);
    // The signature and the locals take the function's first positioned line.
    { isize first = 0;
      for (IrBlock *b=f->blocks; b && !first; b=b->next) {
          for (IrInstr *i=b->instrs; i && !first; i=i->next) if (i->line > 0) first = i->line;
          if (!first && b->term.line > 0) first = b->term.line;
      }
      ir_emit_line(o, f, first); }
    bool is_main = f->name->length==4 && strncmp(f->name->name,"main",4)==0;
    // signature
    // `main(argc i32, argv **u8)` is C's `int main(int, char **)` (I.153): the platform's types,
    // converted into the IR's two parameter values at the top of the body.
    if (is_main && f->params && f->params->next) fputs("int main(int __lain_argc, char **__lain_argv)", o);
    else if (is_main) fputs("int main(void)", o);
    else {
        ir_emit_linkage(f, o);
        IrCAnnot an = ir_c_annot(f, mod);
        if (an.const_attr)     fputs("__attribute__((const)) ", o);
        else if (an.pure_attr) fputs("__attribute__((pure)) ", o);
        ir_emit_decl_attrs(f, o);   // [cold] / [hot] / [allocator] / [noreturn]
        // A borrow can never be null, and gcc uses that to delete null tests and propagate
        // non-nullness into callers. Theorems, not promises — see annot.h.
        ir_c_nonnull(f, o);
        if (ir_func_c_returns_nonnull(f)) fputs("__attribute__((returns_nonnull)) ", o);
        { IrCAccess ac[16]; int na = ir_c_access_list(f, mod, ac, 16);
          for (int q=0;q<na;q++)
              fprintf(o, "__attribute__((access(%s, %d, %d))) ",
                      ac[q].read_only ? "read_only" : "read_write", ac[q].ptr_pos, ac[q].len_pos); }
        ir_ctype(f->ret_type, o); fputc(' ', o); ir_emit_fname(f->name, o); fputc('(', o);
        int k=0; for (IrParam *p=f->params; p; p=p->next,k++) {
            if (k) fputs(", ", o);
            IrType *pt = p->value->type;
            if (ir_c_slice_split(pt)) {          // (length, pointer) — see the note above
                fprintf(o, "size_t __len_v%d, ", p->value->id);
                ir_ctype(pt->elem, o); fputs("*", o);
                if (ir_param_c_restrict(f, p->value)) fputs(" restrict", o);
                fprintf(o, " __ptr_v%d", p->value->id);
                continue;
            }
            ir_ctype(pt, o);
            if (pt && (pt->kind==IRT_PTR || pt->kind==IRT_ARRAY) && ir_param_c_restrict(f, p->value))
                fputs(" restrict", o);
            fprintf(o, " v%d", p->value->id);
        }
        if (!f->params) fputs("void", o);
        fputc(')', o);
    }
    fputs(" {\n", o);
    if (ir_line_marks) fputs("\002B\n", o);   // the prologue: the function's first line
    if (is_main && f->params && f->params->next) {
        IrValue *pc = f->params->value, *pv = f->params->next->value;
        fputs("  ", o); ir_ctype(pc->type, o); fprintf(o, " v%d = (", pc->id); ir_ctype(pc->type, o); fputs(")__lain_argc;\n", o);
        fputs("  ", o); ir_ctype(pv->type, o); fprintf(o, " v%d = (", pv->id); ir_ctype(pv->type, o); fputs(")__lain_argv;\n", o);
    }
    // declare all non-param values at the top, plus a backing slot for each alloca
    int nval = f->next_value_id > 0 ? f->next_value_id : 1;   // see ir_emit_type_decls
    IrValTab vt = { arena_push_many_aligned(a, IrValue*, nval), f->next_value_id };
    IrType **alloca_ty = arena_push_many_aligned(a, IrType*, nval);
    IrInstr **defof    = arena_push_many_aligned(a, IrInstr*, nval);
    for (int k=0;k<vt.n;k++){ vt.v[k]=NULL; alloca_ty[k]=NULL; defof[k]=NULL; }
    ir_collect_vals(f, &vt);
    ir_emit_mod = mod;                 // so a CALL can ask whether its callee is an extern
    ir_emit_cur = f;                   // ...and a STORE whether it fills a home slot (ir_home_named)
    for (IrBlock *b=f->blocks; b; b=b->next)
        for (IrInstr *i=b->instrs; i; i=i->next) {
            if (i->result && i->result->id < f->next_value_id) defof[i->result->id] = i;
            if (i->op==IR_ALLOCA && i->result && !i->data) alloca_ty[i->result->id] = i->aux.alloca_ty;
        }
    // Which parameter (if any) is a given value? Needed to decide the slice-data qualifier.
    int *pidx = arena_push_many_aligned(a, int, nval);
    for (int k=0;k<vt.n;k++) pidx[k] = -1;
    { int k=0; for (IrParam *p=f->params; p; p=p->next,k++)
        if (p->value && p->value->id < f->next_value_id) pidx[p->value->id] = k; }
    bool param[4096] = {0};
    for (IrParam *p=f->params; p; p=p->next) if (p->value->id < 4096) param[p->value->id]=true;
    for (int id=0; id<vt.n; id++) {
        IrValue *v = vt.v[id];
        if (!v || (id<4096 && param[id])) continue;
        IrType *at = alloca_ty[id];
        if (at) {   // alloca result: declare the slot + its element/scalar pointer
            if (at->kind==IRT_ARRAY) {
                fputs("  ", o); ir_ctype(at->elem, o); fprintf(o, " slot%d[%lld];\n", id, (long long)at->array_len);
                fputs("  ", o); ir_ctype(at->elem, o); fprintf(o, "* v%d;\n", id);
            } else {
                fputs("  ", o); ir_ctype(at, o); fprintf(o, " slot%d;\n", id);
                fputs("  ", o); ir_ctype(at, o); fprintf(o, "* v%d;\n", id);
            }
        } else {
            // ★ A SLICE's DATA POINTER is where `restrict` actually lands. A slice is passed
            // as a by-value struct, so the parameter itself cannot carry the qualifier — but
            // the pointer every access goes through is this SSA value, and qualifying its
            // declaration says exactly the right thing over exactly the right block. This is
            // the annotation that pays: on `out[i] = a[i] + b[i]` it is the difference
            // between one vectorized loop and TWO plus a runtime overlap test.
            IrInstr *d = defof[id];
            int sp = (d && d->op==IR_SLICE_DATA && d->n_operands>=1 && d->operands[0])
                     ? pidx[d->operands[0]->id] : -1;
            if (sp >= 0 && ir_param_c_restrict(f, d->operands[0])) {
                fputs("  ", o);
                ir_ctype(v->type && v->type->elem ? v->type->elem : v->type, o);
                fprintf(o, "* restrict v%d;\n", id);
            } else {
                fputs("  ", o); ir_ctype(v->type, o); fprintf(o, " v%d;\n", id);
            }
        }
    }
    // ── REASSEMBLE EACH SPLIT SLICE PARAMETER ───────────────────────────────────────────
    // The split is a CALLING CONVENTION, not a change to what a slice IS. Inside the body a
    // slice parameter is still a first-class value: it gets returned, passed on, compared,
    // stored. Rebuilding it here under its own name means not one instruction in the body has
    // to know the convention exists — `vN.len`, `vN.data` and `return vN` all keep working.
    //
    // The first attempt did the opposite: it left the pointer under the value's name and
    // taught IR_SLICE_LEN / IR_SLICE_DATA to read the two halves. That handles reads and
    // nothing else, so twenty programs stopped building the moment a slice parameter was used
    // AS A VALUE — returned, or handed to `panic`. Reassembling costs two register moves gcc
    // deletes, and it costs no special cases at all.
    for (IrParam *p=f->params; p; p=p->next) {
        if (!p->value || !ir_c_slice_split(p->value->type)) continue;
        fputs("  ", o); ir_ctype(p->value->type, o);
        fprintf(o, " v%d = { __ptr_v%d, __len_v%d };\n",
                p->value->id, p->value->id, p->value->id);
    }
    if (ir_line_marks) fputs("\002E\n", o);
    // blocks
    for (IrBlock *b=f->blocks; b; b=b->next) {
        fprintf(o, " L%d: ;\n", b->id);
        ir_emit_blk = b;
        int hint[32], nh = 0;
        for (IrInstr *i=b->instrs; i; i=i->next) {
            if (i->op == IR_BORROW && i->until) continue;      // no code, so no `#line` for it either
            if (i->op == IR_ASSUME) {
                if (i->aux.imm == 0 && i->n_operands >= 1 && i->operands[0]) {
                    if (nh == 32) ir_emit_hints(hint, &nh, o);
                    hint[nh++] = i->operands[0]->id;
                }
                continue;
            }
            // Only the comparisons that feed the next assume may come between; anything else
            // (a division by the parameter, a load through it) must already see the fact.
            if (nh && i->op != IR_ICMP && i->op != IR_CONST && i->op != IR_SLICE_LEN)
                ir_emit_hints(hint, &nh, o);
            ir_emit_line(o, f, i->line);
            ir_emit_instr_c(i, o);
        }
        ir_emit_hints(hint, &nh, o);
        if (b->term.kind == IR_TERM_RET) ir_emit_line(o, f, b->term.line);
        switch (b->term.kind) {
            // IR_TERM_BR is the ZERO value of the enum, so an UNTERMINATED block reads as a
            // branch to nowhere. Emitting `goto L(null)` crashed the emitter; the honest
            // response is a well-defined dead end that is visibly wrong if it is ever reached,
            // not a segfault in the compiler.
            case IR_TERM_BR:
                if (b->term.a) fprintf(o, "  goto L%d;\n", b->term.a->id);
                else fputs("  /* unterminated block */\n", o);
                break;
            case IR_TERM_BR_COND:
                if (b->term.cond && b->term.a && b->term.b && b->term.hint)   // @likely / @unlikely
                    fprintf(o, "  if (__builtin_expect(!!(v%d), %d)) goto L%d; else goto L%d;\n",
                            b->term.cond->id, b->term.hint > 0, b->term.a->id, b->term.b->id);
                else if (b->term.cond && b->term.a && b->term.b)
                    fprintf(o, "  if (v%d) goto L%d; else goto L%d;\n",
                            b->term.cond->id, b->term.a->id, b->term.b->id);
                else fputs("  /* malformed conditional */\n", o);
                break;
            case IR_TERM_RET: {
                // A narrowing return inside `unsafe` is a modular CAST before it (I.69): the value
                // is already of the return type.
                if (b->term.cond) fprintf(o, "  return v%d;\n", b->term.cond->id);
                else if (is_main) fputs("  return 0;\n", o);
                else if (f->ret_type && f->ret_type->kind != IRT_UNIT && f->ret_type->kind != IRT_NEVER) {
                    // br1: `return;` in a C function with a result is a C99 constraint violation that gcc
                    // only warns about, and the caller reads an indeterminate value. The front end
                    // refuses the bare `return` (E012); if one gets past it, stop here, not in gcc.
                    fprintf(stderr, "internal error: a return with no value in '%.*s', which returns a value\n",
                            (int)f->name->length, f->name->name);
                    exit(70);
                }
                else fputs("  return;\n", o);
                break;
            }
            case IR_TERM_UNREACHABLE:
                // A point the compiler proved unreachable (a `panic`, a [noreturn] call, a `case`
                // that covers its scrutinee, a function's end past its returns) is STATED as such
                // (I.117), the form a field invariant already takes. It was a typed zero, so a
                // wrong proof returned 0 in silence; now UBSan reports the line, and gcc needs no
                // exit value (well formed under -Werror=return-type).
                fputs("  __builtin_unreachable();\n", o);
                break;
            default: break;
        }
    }
    fputs("}\n\n", o);
}

// forward declaration line for a function (so callers link regardless of order)


// ── THE METADATA THE FRONT END DECLARED (restored 2026-09-25) ─────────────────────────────
// `[cold]`, `[hot]`, `[allocator]`, `[noreturn]`. The AST emitter wrote these and the IR
// backend did not, so deleting src/emit/ dropped them silently — behaviour is identical, and
// the one gate that compared annotations went out in the same commit. `malloc` is the one that
// is more than a hint: it tells the optimizer the returned pointer aliases nothing.
static void ir_emit_decl_attrs(const IrFunc *f, FILE *o) {
    if (!f) return;
    if (f->is_cold)      fputs("__attribute__((cold)) ", o);
    if (f->is_hot)       fputs("__attribute__((hot)) ", o);
    // Not `returns_nonnull` (nz1): an allocator may fail. On `mov *void | none` gcc deleted the program's test for
    // `none`, and on a plain `*T` the test against 0, and went on with a null pointer.
    if (f->is_allocator) fputs("__attribute__((malloc)) ", o);
    if (f->is_noreturn)  fputs("__attribute__((noreturn)) ", o);
}

static void ir_emit_c_callback(const IrType *ft, FILE *o) {   // `R (*)(A, P)`: C's own type of it
    if (!ft->elem || ft->elem->kind == IRT_UNIT) fputs("void", o); else ir_ctype(ft->elem, o);
    fputs(" (*)(", o);
    for (int k = 0; k < ft->n_fields; k++) { if (k) fputs(", ", o); ir_ctype(ir_lent_struct(ft->fields[k]) ? ft->fields[k]->elem : ft->fields[k], o); }
    fputc(')', o);
}
static void ir_emit_proto_c(IrFunc *f, IrFunc *mod, FILE *o) {
    // A volatile intrinsic (lower.h, ir_volatile_access) is DEFINED where the prototypes go: one
    // volatile access, through a typedef so that `volatile` qualifies the pointee even when the
    // pointee is itself a pointer.
    if (f->volatile_access) {
        IrType *pt = (f->params && f->params->value) ? f->params->value->type : NULL;
        IrType *t  = pt ? pt->elem : NULL;
        fputs("static inline ", o);
        ir_ctype(f->ret_type, o); fputc(' ', o); ir_emit_fname(f->name, o); fputc('(', o);
        ir_ctype(pt, o); fputs(" p", o);
        if (f->volatile_access == 2) { fputs(", ", o); ir_ctype(t, o); fputs(" v", o); }
        fputs(") { typedef ", o); ir_ctype(t, o); fputs(" lain_vt; ", o);
        fputs(f->volatile_access == 1 ? "return *(const volatile lain_vt *)p; }\n"
                                      : "*(volatile lain_vt *)p = v; }\n", o);
        return;
    }
    if (f->name->length==4 && strncmp(f->name->name,"main",4)==0) return;
    ir_emit_linkage(f, o);
    ir_emit_decl_attrs(f, o);
    IrCAnnot an = ir_c_annot(f, mod);
    if (an.const_attr)     fputs("__attribute__((const)) ", o);
    else if (an.pure_attr) fputs("__attribute__((pure)) ", o);
    // The PROTOTYPE must carry the same attributes as the definition — it is the only thing a
    // caller in another translation unit ever sees, and it is where these facts do their work.
    ir_c_nonnull(f, o);
    if (ir_func_c_returns_nonnull(f)) fputs("__attribute__((returns_nonnull)) ", o);
    { IrCAccess ac[16]; int na = ir_c_access_list(f, mod, ac, 16);
      for (int q=0;q<na;q++)
          fprintf(o, "__attribute__((access(%s, %d, %d))) ",
                  ac[q].read_only ? "read_only" : "read_write", ac[q].ptr_pos, ac[q].len_pos); }
    ir_ctype(f->ret_type, o); fputc(' ', o); ir_emit_fname(f->name, o); fputc('(', o);
    int k=0; for (IrParam *p=f->params; p; p=p->next,k++){
        if(k)fputs(", ",o);
        IrType *pt = p->value->type;
        if (ir_c_slice_split(pt)) {              // (length, pointer) — see the note above
            if (f->is_extern) {                  // ...but a foreign declaration keeps its shape
                ir_ctype(pt->elem, o); fputs("*", o);
                continue;
            }
            fputs("size_t, ", o); ir_ctype(pt->elem, o); fputs("*", o);
            if (ir_param_c_restrict(f, p->value)) fputs(" restrict", o);
            continue;
        }
        if (f->is_extern && ir_c_callback(pt)) { ir_emit_c_callback(ir_c_callback(pt), o); continue; }
        ir_ctype(pt,o);
        if (pt && (pt->kind==IRT_PTR || pt->kind==IRT_ARRAY) && ir_param_c_restrict(f, p->value))
            fputs(" restrict", o);
    }
    // `...` — without it every call to printf and friends is an implicit declaration, and the
    // generated C does not compile at all.
    if (f->is_variadic) fputs(k ? ", ..." : "...", o);
    else if (!f->params) fputs("void", o);
    fputs(");\n", o);
}

// A set of the composite types the module needs C declarations for, gathered
// transitively so a struct that appears only as a slice element / pointer pointee
// / another struct's field is still declared.
typedef struct { IrType *structs[256]; int n_struct; IrType *slices[256]; int n_slice;
                 IrType *vecs[64];     int n_vec;
                 IrType *fns[64];      int n_fn; } IrTypeSet;
static bool ir_name_eq(const IrName *a, const IrName *b) {
    return a && b && a->length==b->length && memcmp(a->name,b->name,(size_t)a->length)==0;
}
static bool ir_ts_struct_seen(IrTypeSet *ts, IrType *st) {
    for (int i=0;i<ts->n_struct;i++) if (ir_name_eq(ts->structs[i]->sname, st->sname)) return true;
    return false;
}
static bool ir_ts_slice_seen(IrTypeSet *ts, IrType *sl) {
    char a[128]; ir_slice_tag(sl->elem, a, sizeof a);
    for (int i=0;i<ts->n_slice;i++){ char b[128]; ir_slice_tag(ts->slices[i]->elem,b,sizeof b);
        if (strcmp(a,b)==0) return true; } return false;
}
static void ir_ts_visit(IrTypeSet *ts, IrType *t) {
    if (!t) return;
    switch (t->kind) {
        case IRT_PTR: case IRT_ARRAY: ir_ts_visit(ts, t->elem); break;
        case IRT_FUNC: {     // one typedef per distinct signature
            char mine[192], other[192]; ir_slice_tag(t, mine, sizeof mine);
            for (int i2=0;i2<ts->n_fn;i2++) {
                ir_slice_tag(ts->fns[i2], other, sizeof other);
                if (strcmp(mine, other)==0) return;
            }
            ir_ts_visit(ts, t->elem);
            for (int i2=0;i2<t->n_fields;i2++) ir_ts_visit(ts, t->fields[i2]);
            if (ts->n_fn < 64) ts->fns[ts->n_fn++] = t;
            break;
        }
        case IRT_VECTOR: {   // one vector_size typedef per (lanes, lane type)
            for (int i=0;i<ts->n_vec;i++)
                if (ts->vecs[i]->array_len==t->array_len && ts->vecs[i]->elem
                    && t->elem && ts->vecs[i]->elem->kind==t->elem->kind
                    && ts->vecs[i]->elem->bits==t->elem->bits
                    && ts->vecs[i]->elem->is_signed==t->elem->is_signed) return;
            if (ts->n_vec < 64) ts->vecs[ts->n_vec++] = t;
            break;
        }
        case IRT_SLICE:
            ir_ts_visit(ts, t->elem);                         // element first (dependency)
            if (!ir_ts_slice_seen(ts, t) && ts->n_slice<256) ts->slices[ts->n_slice++]=t;
            break;
        case IRT_STRUCT:
            if (t->sname && !ir_ts_struct_seen(ts, t) && ts->n_struct<256) {
                ts->structs[ts->n_struct++]=t;               // add before fields so cycles stop
                for (int i=0;i<t->n_fields;i++) ir_ts_visit(ts, t->fields[i]);
            }
            break;
        case IRT_SUM:
            // A sum's variant payloads are INLINED into its union, so they are not
            // standalone types — visit through them for their own dependencies (a slice
            // payload still needs its Slice_ typedef) without registering them.
            if (t->sname && !ir_ts_struct_seen(ts, t) && ts->n_struct<256) {
                ts->structs[ts->n_struct++]=t;
                for (int i=0;i<t->n_fields;i++) {
                    IrType *pl = t->fields[i]; if (!pl) continue;
                    for (int j=0;j<pl->n_fields;j++) ir_ts_visit(ts, pl->fields[j]);
                }
            }
            break;
        default: break;
    }
}
static void ir_emit_one_slice(IrType *sl, FILE *o);
// The typedefs of slices and function types, each after the ones it names. A function type passes a
// slice as every definition and every call do, (length, pointer), and may return one. Written by value
// and before `Slice_T` was declared, `(uint8_t *, Slice_u8)` was C that gcc refuses, and `(Slice_u8)`
// alone an old-style declaration that says nothing of its parameter.
typedef struct { bool fn[64], sl[256]; } IrSigDone;
static void ir_emit_sig_typedefs(IrTypeSet *ts, const IrType *t, IrSigDone *done, FILE *o) {
    while (t && (t->kind == IRT_PTR || t->kind == IRT_ARRAY)) t = t->elem;
    if (!t || (t->kind != IRT_SLICE && t->kind != IRT_FUNC)) return;
    bool f = t->kind == IRT_FUNC;
    char mine[192], other[192];
    ir_slice_tag(t, mine, sizeof mine);
    int i = 0, n = f ? ts->n_fn : ts->n_slice;
    for (; i < n; i++) { ir_slice_tag(f ? ts->fns[i] : ts->slices[i], other, sizeof other); if (!strcmp(mine, other)) break; }
    if (i == n || (f ? done->fn[i] : done->sl[i])) return;
    if (f) done->fn[i] = true; else done->sl[i] = true;
    ir_emit_sig_typedefs(ts, t->elem, done, o);
    if (!f) { ir_emit_one_slice(ts->slices[i], o); return; }
    for (int k = 0; k < t->n_fields; k++) {
        const IrType *p = t->fields[k];
        ir_emit_sig_typedefs(ts, ir_c_slice_split(p) ? p->elem : p, done, o);
    }
    fputs("typedef ", o);
    if (t->elem) ir_ctype(t->elem, o); else fputs("void", o);
    fputs(" (*", o); ir_ctype(t, o); fputs(")(", o);
    for (int k = 0; k < t->n_fields; k++) {
        const IrType *p = t->fields[k];
        if (k) fputs(", ", o);
        if (ir_c_slice_split(p)) { fputs("size_t, ", o); ir_ctype(p->elem, o); fputc('*', o); }
        else ir_ctype(p, o);
    }
    if (!t->n_fields) fputs("void", o);
    fputs(");\n", o);
}
static void ir_emit_one_slice(IrType *sl, FILE *o) {
    char tag[128]; ir_slice_tag(sl->elem, tag, sizeof tag);
    fputs("typedef struct { ", o); ir_ctype(sl->elem, o);
    fprintf(o, "* data; size_t len; } Slice_%s;\n", tag);
}
// A sum's C layout: `struct S { uint8_t tag; union { …per-variant payload… } data; }`, the tag
// the smallest integer that holds the variants (an extern's sum keeps `int32_t`; layout.h).
// This is a BACKEND decision — the IR records only which variants exist and what they
// carry (local/internal/design/ir_sum_types.md §3) — so swapping in a niche packing later
// touches only this file. A payload-less variant contributes nothing to the union; if no
// variant carries a payload
// the union is omitted entirely (an empty union is not legal C).
static void ir_emit_one_sum_body(IrType *st, FILE *o) {
    IrName *nm = st->sname;
    // ★ THE NICHE, and the reason this is a query rather than a choice made here. Layout is
    // ONE decision (ir/layout.h) so that two backends cannot answer it differently — which is
    // exactly what happened when this function unconditionally emitted a tagged struct and
    // the old emitter packed the same sum into a single pointer (D-62).
    IrLayout L = ir_layout_of(st);
    if (L.packed) {
        if (L.all_empty) {   // a plain enumeration: its declared width, else the smallest that holds it
            // ...which is what this comment always said and the code never did: every
            // enumeration was an int32_t, so an 11-kind TokenKind made a {kind, pos u32, len u16}
            // token 12 bytes where `uint8_t` and field order make it 8 (the lexer report). The
            // tag values are 0..n-1, so an unsigned type of the smallest width holds them; no
            // sum niche-packs INTO a plain enumeration (layout.h gives it no backing), so no
            // sentinel depends on the width.
            fprintf(o, "typedef uint%d_t %.*s;\n", ir_plain_enum_bits(st),
                    (int)nm->length, nm->name);
        } else {
            fputs("typedef ", o); ir_layout_backing_ctype(L.backing, o);
            fprintf(o, " %.*s;\n", (int)nm->length, nm->name);
        }
        return;
    }
    fprintf(o, "struct %.*s { %s tag; ", (int)nm->length, nm->name, ir_sum_tag_ctype(st));
    int carrying = 0;
    for (int k=0;k<st->n_fields;k++) if (st->fields[k]) carrying++;
    if (carrying) {
        fputs("union { ", o);
        bool iface = ir_layout_iface(st);
        for (int k=0;k<st->n_fields;k++) {
            IrType *pl = st->fields[k]; if (!pl) continue;
            IrName *vn = st->field_names[k];
            fputs("struct { ", o);
            int ord[IR_REORDER_MAX_FIELDS + 1];
            if (pl->n_fields <= IR_REORDER_MAX_FIELDS) ir_sum_payload_order(st, k, iface, ord);
            for (int q=0;q<pl->n_fields;q++) {
                int j = pl->n_fields <= IR_REORDER_MAX_FIELDS ? ord[q] : q;   // storage order (DECIDE-U)
                IrType *ft = pl->fields[j]; IrName *fn = pl->field_names[j];
                // ★ An array field is stored INLINE, as a struct's is. ir_ctype spells an array
                // as its decayed base, so the payload held a POINTER to the constructor's
                // argument: a sum returned from the function that built it read a dead frame
                // (ASan stack-use-after-return; gcc -O2 read the wrong value).
                bool arr = ft && ft->kind == IRT_ARRAY;
                ir_ctype(arr ? ft->elem : ft, o);
                if (fn) fprintf(o, " %.*s", (int)fn->length, fn->name);
                else    fprintf(o, " f%d", j);
                if (arr) fprintf(o, "[%lld]", (long long)ft->array_len);
                fputs("; ", o);
            }
            fprintf(o, "} %.*s; ", vn?(int)vn->length:0, vn?vn->name:"");
        }
        fputs("} data; ", o);
    }
    fputs("};\n", o);
}
static void ir_emit_one_struct_body(IrType *st, FILE *o) {
    if (st->kind == IRT_SUM) { ir_emit_one_sum_body(st, o); return; }
    IrName *nm = st->sname;
    { IrStructLayout PL = ir_struct_layout(st);
      if (PL.packed) {                      // [packed]: the whole struct IS one integer
          fprintf(o, "typedef uint%d_t %.*s;\n", PL.container_bits, (int)nm->length, nm->name);
          return;
      } }
    fprintf(o, "struct %.*s { ", (int)nm->length, nm->name);
    int ord[IR_REORDER_MAX_FIELDS + 1];
    bool iface = ir_layout_iface(st);
    if (st->n_fields <= IR_REORDER_MAX_FIELDS) ir_struct_storage_order(st, iface, ord);
    for (int q=0; q<st->n_fields; q++) {
        int fi = st->n_fields <= IR_REORDER_MAX_FIELDS ? ord[q] : q;   // storage order (DECIDE-U)
        IrType *ft = st->fields[fi]; IrName *fn = st->field_names[fi];
        if (ft && ft->kind==IRT_ARRAY) {   // an inline fixed-array field
            ir_ctype(ft->elem, o);
            fprintf(o, " %.*s[%lld]; ", fn?(int)fn->length:0, fn?fn->name:"", (long long)ft->array_len);
        } else {
            ir_ctype(ft, o);
            if (fn) fprintf(o, " %.*s; ", (int)fn->length, fn->name);
            else    fprintf(o, " f%d; ", fi);
        }
    }
    fputs("};\n", o);
}
// Emit `ts.structs[i]`'s body after everything it contains BY VALUE. Recurses through
// struct fields and sum-variant payload fields; a pointer/slice field needs only the
// forward declaration, so it is not a dependency.
// The typedef of a type that is a scalar, after that of the one it is stored as: a sum niched in
// another sum is `typedef Inner Outer`. One stored as an arrow, a slice or a vector waits for theirs.
static void ir_emit_scalar_typedef(IrTypeSet *ts, int i, bool *done, FILE *o) {
    IrType *t = ts->structs[i];
    if (done[i]) return;
    if (t->kind == IRT_SUM) {
        IrLayout L = ir_layout_of(t);
        if (!L.packed) return;
        IrType *bk = L.backing;
        while (bk && bk->kind == IRT_PTR) bk = bk->elem;
        if (bk && (bk->kind == IRT_FUNC || bk->kind == IRT_SLICE || bk->kind == IRT_VECTOR)) return;
        done[i] = true;                      // set first: a pointer cycle must not recurse
        for (int k=0; bk && k<ts->n_struct; k++) if (ts->structs[k] == bk) {
            ir_emit_scalar_typedef(ts, k, done, o);
            if (bk->kind == IRT_SUM && ir_layout_of(bk).packed && !done[k]) { done[i] = false; return; }   // it waits too
        }
    } else if (!ir_struct_layout(t).packed) return;
    done[i] = true;
    ir_emit_one_struct_body(t, o);
}
static void ir_emit_struct_body_deps(IrTypeSet *ts, int i, bool *done, FILE *o) {
    if (i < 0 || i >= ts->n_struct || done[i]) return;
    done[i] = true;                          // set first: a pointer cycle must not recurse
    IrType *t = ts->structs[i];
    for (int f=0; f<t->n_fields; f++) {
        IrType *ft = t->fields[f];
        if (!ft) continue;
        if (t->kind == IRT_SUM) {            // a variant payload is inlined, so ITS fields
            for (int g=0; g<ft->n_fields; g++) {
                IrType *gt = ft->fields[g];
                while (gt && gt->kind==IRT_ARRAY) gt = gt->elem;   // as a struct's field below
                if (!gt || (gt->kind!=IRT_STRUCT && gt->kind!=IRT_SUM)) continue;
                for (int k=0;k<ts->n_struct;k++) if (ts->structs[k]==gt) ir_emit_struct_body_deps(ts,k,done,o);
            }
            continue;
        }
        while (ft && ft->kind==IRT_ARRAY) ft = ft->elem;   // an inline array of structs too
        if (!ft || (ft->kind!=IRT_STRUCT && ft->kind!=IRT_SUM)) continue;
        for (int k=0;k<ts->n_struct;k++) if (ts->structs[k]==ft) ir_emit_struct_body_deps(ts,k,done,o);
    }
    ir_emit_one_struct_body(t, o);
}

// Forward-declare every struct, then slices (which only need the struct *pointer*),
// then the full struct bodies in reverse discovery order (a by-value nested struct
// is discovered after its container, so reverse puts the inner one first).
static void ir_sa_visit_types(IrTypeSet *ts, IrSAExpr *x) {
    if (!x) return;
    if ((x->kind == IR_SA_SIZEOF || x->kind == IR_SA_ALIGNOF) && x->type) ir_ts_visit(ts, x->type);
    ir_sa_visit_types(ts, x->l); ir_sa_visit_types(ts, x->r);
}
// Every type the module needs a C declaration for: the types its values carry, and those a
// @sizeof or a module-scope assert measures. The emitter declares exactly these, so a question
// about how a type is REPRESENTED (ir_emit_layout_report) asks it of this same set.
static void ir_collect_types(IrFunc *funcs, IrTypeSet *ts, Arena *a);
static void ir_emit_type_decls(IrFunc *funcs, FILE *o, Arena *a) {
    IrTypeSet ts = {0};
    ir_iface_collect(funcs);
    ir_collect_types(funcs, &ts, a);
    for (int i=0;i<ts.n_struct;i++){ IrName *nm=ts.structs[i]->sname;
        // A PACKED sum is not a struct — it is a typedef for its backing type, emitted whole
        // by ir_emit_one_sum_body. A forward `typedef struct X X;` for it would collide with
        // that (and name a struct that is never defined), exactly as it would for a packed
        // struct in the old backend.
        if (ts.structs[i]->kind == IRT_SUM && ir_layout_of(ts.structs[i]).packed) continue;
        if (ir_struct_layout(ts.structs[i]).packed) continue;   // a [packed] struct is a typedef too
        fprintf(o, "typedef struct %.*s %.*s;\n", (int)nm->length, nm->name, (int)nm->length, nm->name); }
    // A type that IS a scalar (a plain enum, a [packed] struct, a niche-packed sum) has no forward
    // declaration, so its typedef precedes the arrows that name it (fa2: `*func(var P)` is `P *`).
    bool done[256]; for (int i=0;i<ts.n_struct;i++) done[i]=false;
    for (int i=0;i<ts.n_struct;i++) ir_emit_scalar_typedef(&ts, i, done, o);
    // SIMD vectors first: they are primitives, and an arrow, a slice or a struct may name one.
    for (int i=0;i<ts.n_vec;i++) {
        IrType *v = ts.vecs[i];
        int lanes = (int)v->array_len;
        int bytes = lanes * ir_lane_bytes(v->elem);
        char tag[64]; ir_slice_tag(v->elem, tag, sizeof tag);
        fputs("typedef ", o); ir_ctype(v->elem, o);
        fprintf(o, " Vec_%d_%s __attribute__((vector_size(%d)));\n", lanes, tag, bytes);
    }
    if (ts.n_vec) fputc('\n', o);
    IrSigDone sig; memset(&sig, 0, sizeof sig);
    for (int i=0;i<ts.n_fn;i++) ir_emit_sig_typedefs(&ts, ts.fns[i], &sig, o);
    for (int i=0;i<ts.n_slice;i++) ir_emit_sig_typedefs(&ts, ts.slices[i], &sig, o);
    // Bodies in DEPENDENCY order: a struct that contains another BY VALUE needs the inner
    // one complete first. Reverse discovery order is not that — it works only when the
    // container happens to be discovered first, and `func mk() P` before `func mq() Q`
    // (Q containing a P) discovers P first, so Q's body was emitted with an incomplete
    // field type. By-value containment cannot be cyclic, so a simple depth-first emit with
    // a visited set is a correct topological order; pointer cycles are already handled by
    // the forward typedefs above.
    for (int i=0;i<ts.n_struct;i++) ir_emit_struct_body_deps(&ts, i, done, o);
    if (ts.n_struct || ts.n_slice) fputc('\n', o);
}

static void ir_collect_types(IrFunc *funcs, IrTypeSet *ts, Arena *a) {
    // A type measured only by a module-scope assert is carried by no value either.
    for (IrStaticAssert *s = ir_static_asserts; s; s = s->next) ir_sa_visit_types(ts, s->cond);
    for (IrFunc *f=funcs; f; f=f->next) {
        // ★ AN EXTERN HAS NO VALUES. `next_value_id` is 0 for a declaration with no body, and
        // the arena refuses a zero-count push — so a program whose only aggregates came from
        // an extern's signature aborted the compiler here rather than emitting anything.
        // `mov p *u8 = acquire()` with `extern proc acquire() mov *u8` is the whole program.
        //
        // The guard is the count, not the extern-ness: a body-less function is one way to have
        // no values and there is no reason to enumerate the others.
        if (f->is_extern && f->ret_type) ir_ts_visit(ts, f->ret_type);     // its prototype names it, called or not
        if (f->next_value_id <= 0) continue;
        IrValTab vt = { arena_push_many_aligned(a, IrValue*, f->next_value_id), f->next_value_id };
        for (int k=0;k<vt.n;k++) vt.v[k]=NULL;
        ir_collect_vals(f, &vt);
        for (int id=0; id<vt.n; id++) if (vt.v[id]) ir_ts_visit(ts, vt.v[id]->type);
        // A type named only inside @sizeof/@alignof is carried by no value, and must still be
        // declared before the expression that measures it.
        for (IrBlock *b=f->blocks; b; b=b->next)
            for (IrInstr *i=b->instrs; i; i=i->next)
                if ((i->op==IR_SIZEOF || i->op==IR_ALIGNOF) && i->aux.alloca_ty) ir_ts_visit(ts, i->aux.alloca_ty);
    }
}

// A type as the program spells it, for a diagnostic about its representation.
static void ir_lain_type(const IrType *t, char *b, size_t n) {
    if (!t || n < 2) { if (n) b[0] = 0; return; }
    char e[96];
    switch (t->kind) {
        case IRT_INT:   snprintf(b, n, "%c%d", t->is_signed ? 'i' : 'u', t->bits); return;
        case IRT_BOOL:  snprintf(b, n, "bool"); return;
        case IRT_FLOAT: snprintf(b, n, "f%d", t->float_bits); return;
        case IRT_PTR:   ir_lain_type(t->elem, e, sizeof e); snprintf(b, n, "*%s%s", t->ptr_mut ? "var " : "", e); return;
        case IRT_SLICE: ir_lain_type(t->elem, e, sizeof e); snprintf(b, n, "%s[]", e); return;
        case IRT_ARRAY: ir_lain_type(t->elem, e, sizeof e); snprintf(b, n, "%s[%lld]", e, (long long)t->array_len); return;
        default:
            if (t->sname) snprintf(b, n, "%.*s", (int)t->sname->length, t->sname->name);
            else snprintf(b, n, "?");
            return;
    }
}

// ── A STRUCT'S BYTES NEED A DECLARED LAYOUT ─────────────────────────────────────────────────
// A struct the compiler may reorder (DECIDE-U: not [ordered], not [packed], not reached by an
// extern's signature) has fields in an order nobody wrote, and a cast between a pointer to it and
// any other type is the one operation that exposes that order: `&h as *u8` handed to `write`
// put a header's `len` before its `tag`, and `buf as *Hdr` read one the same way. The cast is
// refused, inside `unsafe` too (`unsafe` permits the cast, not an unspecified layout); the
// author marks the struct [ordered]. A struct of one field has no order to expose.
static IrType *ir_reorderable_in(IrType *t, int depth) {
    if (!t) return NULL;
    if (depth > 64) return t;               // past the cap, may be reorderable: refuse the cast
    if (t->kind == IRT_ARRAY) return ir_reorderable_in(t->elem, depth + 1);
    if (t->kind == IRT_SUM) {
        // A tagged sum's payloads are stored like structs (ir_sum_payload_order): one of more
        // than one field has an order nobody wrote, unless the sum is [ordered] or C reads it.
        // A niche-packed sum is its one payload field, so only what that field holds counts.
        bool tagged = !ir_layout_of(t).packed, pinned = t->ordered_decl || ir_layout_iface(t);
        for (int k = 0; k < t->n_fields; k++) {
            IrType *pl = t->fields[k]; if (!pl) continue;
            if (tagged && !pinned && pl->n_fields > 1) return t;
            for (int j = 0; j < pl->n_fields; j++) {
                IrType *r = ir_reorderable_in(pl->fields[j], depth + 1);
                if (r) return r;
            }
        }
        return NULL;
    }
    if (t->kind != IRT_STRUCT || !t->sname) return NULL;
    if (!t->ordered_decl && !t->packed_decl && t->n_fields > 1 && !ir_layout_iface(t))
        return t;
    if (t->packed_decl) return NULL;                 // an integer: no struct fields inside
    for (int k = 0; k < t->n_fields; k++) {          // held BY VALUE, its layout is inside this one
        IrType *r = ir_reorderable_in(t->fields[k], depth + 1);
        if (r) return r;
    }
    return NULL;
}
static bool ir_same_pointee(const IrType *a, const IrType *b) {
    if (a == b) return true;
    if (!a || !b || a->kind != b->kind) return false;
    if (a->kind == IRT_STRUCT || a->kind == IRT_SUM)
        return a->sname && b->sname && a->sname->length == b->sname->length &&
               memcmp(a->sname->name, b->sname->name, (size_t)a->sname->length) == 0;
    if (a->kind == IRT_ARRAY) return a->array_len == b->array_len && ir_same_pointee(a->elem, b->elem);
    return false;
}
static int ir_refuse_byte_views(IrFunc *funcs, const char *file) {
    int n = 0;
    for (IrFunc *f = funcs; f; f = f->next) {
        if (f->is_extern) continue;
        for (IrBlock *b = f->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next) {
                if (i->op != IR_CAST || i->n_operands != 1 || !i->result) continue;
                IrType *src = i->operands[0]->type, *dst = i->result->type;
                if (!src || !dst) continue;
                // An array or slice value travels as a pointer to its elements: `a as *u8` over
                // `a In[4]` is the same view as `&a[0] as *u8`.
                IrType *sp = (src->kind == IRT_PTR || src->kind == IRT_ARRAY || src->kind == IRT_SLICE) ? src->elem : NULL;
                IrType *dp = (dst->kind == IRT_PTR || dst->kind == IRT_ARRAY || dst->kind == IRT_SLICE) ? dst->elem : NULL;
                if (!sp && !dp) continue;
                if (!i->source_as && dst->kind == IRT_INT) continue;  // `q - p` reads two addresses, no byte (pd1)
                if (sp && dp && ir_same_pointee(sp, dp)) continue;   // `*S` to `*var S`
                { const IrType *se = sp, *de = dp;                   // `*S[2]` to `*S`: an array's first element (ad1)
                  while (se && se->kind == IRT_ARRAY) se = se->elem;
                  while (de && de->kind == IRT_ARRAY) de = de->elem;
                  if (se && de && ir_same_pointee(se, de)) continue; }
                IrType *s = sp ? ir_reorderable_in(sp, 0) : NULL;
                if (!s && dp) s = ir_reorderable_in(dp, 0);
                if (!s) continue;
                fprintf(stderr, "[E012] Error");
                ir_diag_locus(i->line, i->col, f);
                bool sum = s->kind == IRT_SUM;
                fprintf(stderr, ": viewing a %s's bytes needs a declared layout: mark `%.*s` "
                        "[ordered]. %s are stored in an order the compiler chooses (DECIDE-U), "
                        "so a cast between a pointer to it and another type would read them in an "
                        "order nobody wrote.\n", sum ? "sum" : "struct", (int)s->sname->length,
                        s->sname->name, sum ? "Its payloads' fields" : "Its fields");
                if (file && i->line)
                    fprintf(stderr, "  --> %s:%lld:%lld\n", file, (long long)i->line, (long long)i->col);
                n++;
            }
    }
    return n;
}

// ── HOW EACH SUM IS REPRESENTED, said before any C is written ──────────────────────────
// One pass over the sums the emitter is about to declare, asking layout.h, the one decision:
//   · --dump-niche prints that decision for each;
//   · W120 says so whenever a sum gets a tag (the payload union's `int32_t tag`, 4 bytes),
//     with the reason, so the warning fires exactly when the emitted C has a tag;
//   · E064 refuses a `T | markers` union that would get one, because its zero cost was a
//     promise (spec 07): the layout is wrong, not merely slower;
//   · E012 refuses a cast that views a reorderable struct's bytes (ir_refuse_byte_views).
// Returns the number of refusals.
int ir_emit_layout_report(IrFunc *funcs, Arena *a, bool dump, const char *file) {
    IrTypeSet ts = {0};
    ir_collect_types(funcs, &ts, a);
    ir_iface_collect(funcs);
    int refused = ir_refuse_byte_views(funcs, file);
    for (int i = 0; i < ts.n_struct; i++) {
        IrType *t = ts.structs[i];
        if (t->kind != IRT_SUM || !t->sname) continue;
        IrName *nm = t->sname;
        IrLayout L = ir_layout_of(t);
        char why[320]; bool short_pool = false;
        bool tagged = ir_layout_why_tagged(t, why, sizeof why, &short_pool);
        if (dump) {
            fprintf(stderr, "[niche] enum '%.*s': variants=%d payload=%d empty=%d ",
                    (int)nm->length, nm->name, t->n_fields, L.payload_count, L.empty_count);
            if (L.all_empty) fprintf(stderr, "-> plain u%d\n", ir_plain_enum_bits(t));
            else if (L.packed) {
                char bt[128]; ir_lain_type(L.backing, bt, sizeof bt);
                fprintf(stderr, "-> packed into %s\n", bt);
                for (int k = 0; k < t->n_fields && k < IR_LAYOUT_MAX_VARIANTS; k++)
                    if (L.has_sentinel[k] && t->field_names[k])
                        fprintf(stderr, "[niche]   %.*s = %lld\n", (int)t->field_names[k]->length,
                                t->field_names[k]->name, L.sentinel[k]);
            } else fprintf(stderr, "-> %s tag + payload union (%s)\n", ir_sum_tag_ctype(t), why);
        }
        if (!tagged) continue;
        // A plain enumeration payload has spare values once its width is DECLARED (layout.h's
        // pool): say that, rather than suggest a pointer or a refinement it cannot have.
        IrType *pay = NULL;
        for (int k = 0; k < t->n_fields && !pay; k++) if (t->fields[k]) pay = ir_layout_single_field(t, k);
        bool undeclared_enum = pay && pay->kind == IRT_SUM && pay->sum_backing_bits == 0 &&
                               ir_layout_of(pay).all_empty;
        char enum_hint[200] = "";
        if (undeclared_enum && pay->sname)
            snprintf(enum_hint, sizeof enum_hint, "declare the width of '%.*s' (`type %.*s u8 { ... }`): "
                     "its values above the last variant are then spare",
                     (int)pay->sname->length, pay->sname->name, (int)pay->sname->length, pay->sname->name);
        if (t->sum_niche_mandatory) {
            IrType *v = ir_layout_single_field(t, 0);
            char vt[128]; ir_lain_type(v, vt, sizeof vt);
            if (enum_hint[0])
                fprintf(stderr, "[E064] Error: the union `%s | ...` cannot be zero-cost: %s. To make it "
                        "zero-cost, %s.\n", vt, why, enum_hint);
            else
            fprintf(stderr, "[E064] Error: the union `%s | ...` cannot be zero-cost: %s. Give the "
                    "value type spare values (a pointer, a bool, or a refined alias like `type Small = u8 < 200`), "
                    "or use fewer markers.\n", vt, why);
            refused++;
            continue;
        }
        char what[160];          // a `T | markers` union's enum is internal: name the union
        if (nm->length > 4 && memcmp(nm->name, "__U_", 4) == 0) {
            char vt[128]; ir_lain_type(ir_layout_single_field(t, 0), vt, sizeof vt);
            snprintf(what, sizeof what, "the union `%s | ...`", vt);
        } else snprintf(what, sizeof what, "enum '%.*s'", (int)nm->length, nm->name);
        int tb = ir_sum_tag_bits(t) / 8;
        const char *tc = ir_sum_tag_ctype(t);
        fprintf(stderr, "[W120] Warning: %s is not zero-cost: it carries %s %s tag (%d byte%s) "
                "beside its payloads.\n       It does because %s.\n", what, tc[0] == 'i' ? "an" : "a",
                tc, tb, tb == 1 ? "" : "s", why);
        if (short_pool && enum_hint[0])
            fprintf(stderr, "       To drop the tag, %s.\n", enum_hint);
        else if (short_pool)
            fprintf(stderr, "       To drop the tag, give the payload spare values (a pointer, a "
                    "bool, or a refined alias like `type Small = u8 < 200`), or use fewer payload-less variants.\n");
    }
    return refused;
}

// ── WHAT THIS BACKEND CANNOT EMIT, SAID OUT LOUD ─────────────────────────────────────────
// IR_OPAQUE is the IR's TOTALITY primitive and it is exactly right for the ANALYSES: "an
// unknown value with this memory footprint" lets them havoc precisely and keep proving the
// rest of the function, instead of one unlowered expression poisoning all of it.
//
// ★ IT IS NOT RIGHT FOR CODEGEN, and emitting `v0 = 0 /* unmodelled */` is worse than broken
// C. Broken C is caught by the C compiler; a zero of the right type COMPILES. The program
// that found this is `array_comprehension_expr_position_fail`, where the old backend refused
// with E100 and this one passed a NULL to a function that dereferences it — a clean compile
// and a segfault, from a construct the compiler knew it had not modelled.
//
// So the backend is prove-or-reject too: it emits what it can represent faithfully and
// REFUSES the rest. Measured before it was written — in the whole corpus exactly ONE program
// reaches an emitted OPAQUE, and it is a test asserting that this construct must be refused.
//
// ★ AN INCOMPLETE FUNCTION IS REFUSED THE SAME WAY. What an opaque cannot state, unmodelled
// CONTROL FLOW, marks the function `incomplete`, and the driver used to print "its checks are
// skipped" and EMIT it: a `case` on an f64 lost the whole statement (a u8 function compiled
// to a bare `return;`), a 65th `defer` never ran, and an index after a `use` statement was
// emitted unchecked. The IR is missing code the program executes, so there is no proof to
// skip and nothing faithful to emit. No corpus program was incomplete when this changed.
static void ir_emit_refuse_at(const char *file, isize line, isize col, const IrFunc *f,
                              const char *why, const char *instead) {
    fprintf(stderr, "[E100] Error");
    ir_diag_locus(line, col, f);
    fprintf(stderr, ": this construct is not supported by the code generator yet (%s).\n", why);
    if (f && f->src_file) file = f->src_file;            // written in an imported module (I.98)
    if (file && line) fprintf(stderr, "  --> %s:%lld:%lld\n", file, (long long)line, (long long)col);
    fprintf(stderr, "       the compiler did not model it, so there is nothing faithful to emit — "
                    "refusing rather than %s\n", instead);
}

static int ir_emit_refuse_opaque(IrFunc *funcs, const char *file) {
    int n = 0;
    for (IrFunc *f = funcs; f; f = f->next) {
        if (f->is_extern) continue;
        if (f->incomplete) {
            ir_emit_refuse_at(file, f->incomplete_line, f->incomplete_col, f,
                              f->incomplete_why ? f->incomplete_why : "?",
                              "emitting the function without it");
            n++;
            continue;
        }
        for (IrBlock *b = f->blocks; b; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next) {
                if (i->op != IR_OPAQUE) continue;
                ir_emit_refuse_at(file, i->line, i->col, f,
                                  i->aux.opaque.why ? i->aux.opaque.why : "?",
                                  "emitting a placeholder");
                n++;
            }
    }
    return n;
}

// Every operand is widened to `long long`, so C computes what Lain means: `@sizeof(T) - 16 < 0`
// is a signed question in Lain (Path F), and in C's size_t it would wrap and answer false.
static void ir_emit_sa_expr(IrSAExpr *x, FILE *o) {
    if (!x) { fputs("0", o); return; }
    switch (x->kind) {
        case IR_SA_CONST:
            if (x->value == INT64_MIN) fputs("(-9223372036854775807LL - 1)", o);
            else fprintf(o, "%lldLL", (long long)x->value);
            break;
        case IR_SA_SIZEOF: case IR_SA_ALIGNOF: {
            // An array type has no C name: ir_ctype prints its element's POINTER, and `@sizeof(u32[3]) == 8`
            // held (hole 65). N elements and no padding, as IR_SIZEOF counts them.
            const IrType *qt = x->type; long long n = 1;
            while (qt && qt->kind == IRT_ARRAY) { n *= qt->array_len > 0 ? qt->array_len : 0; qt = qt->elem; }
            if (x->kind == IR_SA_SIZEOF) fprintf(o, "(%lldLL * (long long)sizeof(", n); else fputs("((long long)_Alignof(", o);
            ir_ctype((IrType *)qt, o); fputs("))", o);
            break;
        }
        case IR_SA_UNARY:  fprintf(o, "(%s", x->op); ir_emit_sa_expr(x->l, o); fputc(')', o); break;
        case IR_SA_BINARY: fputc('(', o); ir_emit_sa_expr(x->l, o); fprintf(o, " %s ", x->op);
                           ir_emit_sa_expr(x->r, o); fputc(')', o); break;
    }
}

static void ir_emit_callback_adapters(IrFunc *funcs, FILE *o) {
    for (IrFunc *g = funcs; g; g = g->next) {
        if (g->is_extern) continue;
        const IrType *ft = NULL;
        for (IrFunc *f = funcs; f && !ft; f = f->next)
            for (IrBlock *b = f->blocks; b && !ft; b = b->next)
                for (IrInstr *i = b->instrs; i && !ft; i = i->next) {
                    IrFunc *e = i->op == IR_CALL && i->aux.callee ? ir_emit_find(i->aux.callee) : NULL;
                    if (!e || !e->is_extern) continue;
                    int k = 0;
                    for (IrParam *p = e->params; p && k < i->n_operands && !ft; p = p->next, k++) {
                        const IrType *cb = ir_c_callback(p->value ? p->value->type : NULL);
                        const IrInstr *r = cb ? ir_ref_of(i->operands[k]) : NULL;
                        if (r && ir_emit_find(r->aux.callee) == g) ft = cb;
                    }
                }
        if (!ft) continue;
        bool none = !ft->elem || ft->elem->kind == IRT_UNIT;
        fputs("static ", o);
        if (none) fputs("void", o); else ir_ctype(ft->elem, o);
        fputs(" lain_b_", o); ir_emit_fname(g->name, o); fputc('(', o);
        for (int k = 0; k < ft->n_fields; k++) { if (k) fputs(", ", o); ir_ctype(ir_lent_struct(ft->fields[k]) ? ft->fields[k]->elem : ft->fields[k], o); fprintf(o, " a%d", k); }
        fprintf(o, ") { %s", none ? "" : "return "); ir_emit_fname(g->name, o); fputc('(', o);
        for (int k = 0; k < ft->n_fields; k++) fprintf(o, "%s%sa%d", k ? ", " : "", ir_lent_struct(ft->fields[k]) ? "&" : "", k);
        fputs("); }\n", o);
    }
}
static void ir_emit_ref_adapters(IrFunc *funcs, FILE *o) {
    for (IrFunc *g = funcs; g; g = g->next) {
        const IrType *ft = NULL;                  // one adapter an extern: its value's type is its declaration's
        for (IrFunc *f = funcs; g->is_extern && f && !ft; f = f->next)
            for (IrBlock *b = f->blocks; b && !ft; b = b->next)
                for (IrInstr *i = b->instrs; i && !ft; i = i->next)
                    if (ir_ref_adapted(funcs, i) == g) ft = ir_ref_type(i);
        if (!ft) continue;
        bool none = !g->ret_type || g->ret_type->kind == IRT_UNIT || g->ret_type->kind == IRT_NEVER;
        fputs("static ", o);
        if (none) fputs("void", o); else ir_ctype(g->ret_type, o);
        fputs(" lain_c_", o); ir_emit_fname(g->name, o); fputc('(', o);
        for (int k = 0; k < ft->n_fields; k++) { if (k) fputs(", ", o); ir_ctype(ft->fields[k], o); fprintf(o, " a%d", k); }
        fprintf(o, ") { %s", none ? "" : "return "); ir_emit_fname(g->name, o); fputc('(', o);
        int k = 0;
        for (IrParam *p = g->params; p && k < ft->n_fields; p = p->next, k++)
            fprintf(o, "%s%sa%d", k ? ", " : "", ir_ref_by_value(ft, p, k) ? "*" : "", k);
        fputs("); }\n", o);
    }
}
void ir_emit_module_c(IrFunc *funcs, FILE *o, Arena *a) {
    ir_emit_linked = false;
    for (IrFunc *f = funcs; f; f = f->next) if (f->link_name) ir_emit_linked = true;
    ir_mark_loaded_writes(funcs);                       // before any `restrict` is written
    ir_rd_build(funcs, a);
    fputs("#include <stdint.h>\n#include <stddef.h>\n\n", o);
    // ★ FLOATING POINT IS NOT CONTRACTED (spec 12, I.133). `a * b + c` gave a different double
    // under `gcc -O2 -mfma` (GNU C's default is -ffp-contract=fast, so the multiply and the add
    // fuse, across statements too) than under `gcc -O2`, `-std=c99` or `-O0`: one program, two
    // answers by build flags, where the spec promised the same bits. Nothing emitted pinned it.
    // GCC ignores `#pragma STDC FP_CONTRACT` and honours its own optimize pragma; clang honours
    // the standard one. Only a module that computes in floating point gets the lines, so every
    // other module's C is unchanged.
    { bool uses_float = false;
      for (IrFunc *f=funcs; f && !uses_float; f=f->next)
        for (IrBlock *b=f->blocks; b && !uses_float; b=b->next)
          for (IrInstr *i=b->instrs; i; i=i->next)
            if (i->result && i->result->type &&
                (i->result->type->kind == IRT_FLOAT ||
                 (i->result->type->kind == IRT_VECTOR && i->result->type->elem &&
                  i->result->type->elem->kind == IRT_FLOAT))) { uses_float = true; break; }
      if (uses_float)
          fputs("#if defined(__clang__)\n#pragma STDC FP_CONTRACT OFF\n"
                "#elif defined(__GNUC__)\n#pragma GCC optimize (\"fp-contract=off\")\n#endif\n\n", o); }
    ir_emit_type_decls(funcs, o, a);
    // DECIDE-O: after every type is complete, so `sizeof` measures the real layout. The message
    // carries the diagnostic code Lain would have printed had it known the number.
    for (IrStaticAssert *s = ir_static_asserts; s; s = s->next) {
        fputs("_Static_assert(", o); ir_emit_sa_expr(s->cond, o);
        fprintf(o, ", \"[E134] Ln %lld, Col %lld: module-scope assertion is false\");\n",
                (long long)s->line, (long long)s->col);
    }
    if (ir_static_asserts) fputc('\n', o);
    // Module constant tables: ONE read-only object each (ir_data_for_global), in .rodata.
    bool any_data = false;
    for (IrData *d = ir_data_objects; d; d = d->next) {
        if (!d->read) continue;                            // only a contract reads it
        any_data = true;
        fputs("static const ", o); ir_ctype(d->type->elem, o);
        fprintf(o, " %.*s[%d] = {", (int)d->name->length, d->name->name, d->n);
        bool sgn = d->type->elem->kind == IRT_INT && d->type->elem->is_signed;
        for (int k = 0; k < d->n; k++) {
            if (k) fputs(",", o);
            if (k % 16 == 0) fputs("\n  ", o); else fputc(' ', o);
            if (!sgn)                         fprintf(o, "%lluu", (unsigned long long)d->vals[k]);
            else if (d->vals[k] == INT64_MIN) fputs("(-9223372036854775807LL - 1)", o);
            else                              fprintf(o, "%lld", (long long)d->vals[k]);
        }
        fputs("\n};\n", o);
    }
    if (any_data) fputc('\n', o);
    // `panic` is a declless builtin — it has no Lain declaration, so nothing declares it in
    // the generated C either and every `else panic(...)` failed to LINK. The old backend
    // inlines fprintf+abort at the site; emit one helper instead, and only when it is used,
    // so a module that never panics is unchanged.
    { bool needs_x86 = false;                 // only when a movemask is actually emitted
      // ★ PORTABLY. This emitted `_mm_movemask_epi8` and <immintrin.h> unconditionally, so any
      // program using @movemask failed to COMPILE on ARM (aarch64, Apple silicon) — and a
      // 32-lane one failed on x86 too without -mavx2. The intrinsic is used where the target has
      // it; elsewhere each lane's top bit is collected by a loop gcc vectorises (NEON included).
      // LAIN_PORTABLE_SIMD forces the portable path, which is how it is tested on x86.
      for (IrFunc *f=funcs; f && !needs_x86; f=f->next)
        for (IrBlock *b=f->blocks; b && !needs_x86; b=b->next)
          for (IrInstr *i=b->instrs; i; i=i->next)
            if (i->op==IR_VEC_MOVEMASK) { needs_x86 = true; break; }
      if (needs_x86) fputs(
        "static inline uint32_t lain_movemask_bytes(const unsigned char *p, int n) {\n"
        "    uint32_t m = 0;\n"
        "    for (int k = 0; k < n; k++) m |= (uint32_t)(p[k] >> 7) << k;\n"
        "    return m;\n"
        "}\n"
        "#if defined(__SSE2__) && !defined(LAIN_PORTABLE_SIMD)\n"
        "#include <immintrin.h>\n"
        "#define LAIN_MOVEMASK_16(v) ((uint32_t)_mm_movemask_epi8((__m128i)(v)))\n"
        "#else\n"
        "#define LAIN_MOVEMASK_16(v) lain_movemask_bytes((const unsigned char *)&(v), 16)\n"
        "#endif\n"
        "#if defined(__AVX2__) && !defined(LAIN_PORTABLE_SIMD)\n"
        "#include <immintrin.h>\n"
        "#define LAIN_MOVEMASK_32(v) ((uint32_t)_mm256_movemask_epi8((__m256i)(v)))\n"
        // ★ WITHOUT AVX2, TWO SSE2 MASKS (H7, Documentation's substring study). Every x86-64 has
        // SSE2 and only some have AVX2, and the 32-lane mask fell straight to the byte loop: 0.3
        // GB/s against 14 GB/s for the 16-lane intrinsic in the same -O2 build, so u8x32 code was
        // silently 50x slower on baseline x86-64. The halves give the same bits: lane k's top bit
        // at bit k, the high half shifted by 16.
        "#elif defined(__SSE2__) && !defined(LAIN_PORTABLE_SIMD)\n"
        "static inline uint32_t lain_movemask_32_sse2(const void *p) {\n"
        "    __m128i lo, hi;\n"
        "    __builtin_memcpy(&lo, p, 16); __builtin_memcpy(&hi, (const char *)p + 16, 16);\n"
        "    return (uint32_t)_mm_movemask_epi8(lo) | ((uint32_t)_mm_movemask_epi8(hi) << 16);\n"
        "}\n"
        "#define LAIN_MOVEMASK_32(v) lain_movemask_32_sse2(&(v))\n"
        "#else\n"
        "#define LAIN_MOVEMASK_32(v) lain_movemask_bytes((const unsigned char *)&(v), 32)\n"
        "#endif\n\n", o); }
    { IrInstr *pc = NULL;
      for (IrFunc *f=funcs; f && !pc; f=f->next)
        for (IrBlock *b=f->blocks; b && !pc; b=b->next)
          for (IrInstr *i=b->instrs; i; i=i->next)
            if (i->op==IR_CALL && i->aux.callee && i->aux.callee->length==5
                && memcmp(i->aux.callee->name,"panic",5)==0) { pc = i; break; }
      if (pc) {
        // Declared, not #included: pulling in <stdio.h> makes the emitted extern for
        // `libc_printf` collide with the real printf once the harness maps one to the other.
        // ★ THE MESSAGE IS WRITTEN (I.132). Spec 12: `panic: <message>` on the standard error
        // stream, then abort; the helper discarded it. It writes by the message's LENGTH (a NUL
        // in it is written, an empty one is `panic: `), through `write` declared under a C name
        // no program's own `extern` can collide with (std/c.ln declares `fputs` its own way),
        // bound to the real symbol by an asm label.
        fputs("extern void abort(void);\n", o);
        fputs("#ifndef __USER_LABEL_PREFIX__\n#define __USER_LABEL_PREFIX__\n#endif\n"
              "#define LAIN_RT_STR2(x) #x\n#define LAIN_RT_STR(x) LAIN_RT_STR2(x)\n"
              "extern long lain_rt_write(int, const void *, unsigned long) "
              "__asm__(LAIN_RT_STR(__USER_LABEL_PREFIX__) \"write\");\n", o);
        ir_ctype(pc->result ? pc->result->type : NULL, o);
        fputs(" panic(", o);
        // ★ The runtime helper obeys the SAME convention as every other function. It is
        // hand-written here rather than lowered, so it does not get the split for free — and
        // that is exactly how a convention rots: one function that "obviously" does not need
        // it, and every call site that passes it a slice stops compiling. Four programs did.
        IrType *mt = (pc->n_operands >= 1 && pc->operands[0]) ? pc->operands[0]->type : NULL;
        if (mt && ir_c_slice_split(mt)) {
            fputs("size_t __len_m, ", o); ir_ctype(mt->elem, o); fputs("* __ptr_m", o);
            fputs(") {\n    lain_rt_write(2, \"panic: \", 7);\n"
                  "    lain_rt_write(2, (const void *)__ptr_m, (unsigned long)__len_m);\n"
                  "    lain_rt_write(2, \"\\n\", 1);\n    abort();\n}\n\n", o);
        } else {
            if (mt) ir_ctype(mt, o); else fputs("void", o);
            fputs(" m) { (void)m; lain_rt_write(2, \"panic\\n\", 6); abort(); }\n\n", o);
        }
      } }
    ir_ref_mod = ir_emit_mod = funcs;
    for (IrFunc *f=funcs; f; f=f->next) ir_emit_proto_c(f, funcs, o);
    ir_emit_ref_adapters(funcs, o);
    ir_emit_callback_adapters(funcs, o);
    fputc('\n', o);
    // An EXTERN has no body: emitting one would define printf locally and collide with libc.
    for (IrFunc *f=funcs; f; f=f->next) if (!f->is_extern) ir_emit_func_c(f, funcs, o, a);
}

#endif // LAIN_IR_EMIT_C_H
