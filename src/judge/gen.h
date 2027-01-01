#ifndef LAIN_JUDGE_GEN_H
#define LAIN_JUDGE_GEN_H
// gen.h — the judge's VC generator, phase 1a (local/internal/design/judge_translation_table.md §8).
// TRUSTED: every hypothesis it writes must hold whenever the program reaches the obligation's
// instruction, on the interpreter's semantics (src/ir/interp.h). A missing hypothesis costs only
// precision; a wrong one is a false proof. So it states few facts, each one exact:
//   - an SSA value's definition, for the exact rows: CONST (read by its type), ADD, SUB, NEG and
//     MUL by a constant under CHECK, an integer CAST under CHECK (never into bool), SLICE_LEN and
//     MAKE_SLICE's length; DIV and REM by a constant (x = c*q + m, truncating), LSHR and ASHR by a
//     constant (floored), SHL by a constant, AND with a constant, the bit counts' ranges; SIZEOF
//     and ALIGNOF of a type whose C spelling has an exact size (layout.h's fixed-size path only,
//     never an ABI layout); ICMP, 1 where the comparison holds and 0 where it does not, one
//     disjunct per case of each side (jb_cmp_def; not inside a join's disjunct);
//   - every integer value's TYPE range, refinement included, as the interpreter's landing and
//     settling guarantee it; never for a value whose own obligation is being stated, since that
//     range is the obligation's conclusion;
//   - the version of an integer or slice CELL a load reads (P2.1: a local slot, or the pointee of
//     a checked reference parameter, and a constant field path inside it): a store's version
//     equals the value stored when its landing is exact (a constructor's field, for a whole
//     struct); a join's, a changed loop header's, and a havoc point's version (P2.2's frame rule,
//     at jg_cells) is a fresh variable; a cell the loop never changes keeps its version;
//   - the branch conditions, ASSUMEs and ASSERTs that dominate the point, as facts about the SSA
//     values they tested (an edge counts when its target has that one predecessor; an ASSERT's
//     condition is owed where it stands, so a program past it has it true); a condition that is
//     a bool value rather than a comparison is 1 where it held and 0 where it did not;
//   - at a join that dominates the point, one disjunct per predecessor (R7): the edge conditions
//     on its path, and the version each cell ends that path with;
//   - a CLAIM at a forward join (P3.5's hull row: `lo <= x@join`) or a loop header (its `inv`:
//     `j - i <= 0` at the header), about the versions the block makes, wherever such a version is
//     named. Claims are UNTRUSTED input, so each is also OWED on every edge into its block: `hull`
//     into a join, `inv.entry` and `inv.keep` into a header, at the end of the predecessor, with the
//     edge's condition a fact, about the versions the predecessor ends with (the cells' contents as
//     the block is entered).
//   - a callee's RETURN claim (its contract: `min(a, b) - b <= 0`), at a call to a function of the
//     same module (I.181), about the call's result and the arguments; owed as `post` at every
//     return of the callee, about the value returned and the parameters' entry values.
//   - a COUNTER's floor at its loop's header (s22, spec 13's fact 4, the range of `for i in a..b`):
//     `lo <= i`, lo the value stored on the loop's one entry edge, where every write the loop makes
//     to the cell is a checked step up (jg_counter). Where no ranking is proposed for a loop whose
//     header tests `i < hi` of such a counter, each trip stepping it, `hi - i` is OWED, a ranking.
//   - in a loop RANKING's VCs, a MOD term's residue (s27): x floor-mod k as fresh q and r, x - k*q - r
//     = 0 and 0 <= r <= k - 1 (`def mod k`), one pair per x and k a VC. One (q, r) satisfies them,
//     so r only names the residue; the ranking itself is owed, never a fact.
// Why these hold. An SSA value's definition holds wherever the definition dominates: if an
// operand's definition ran again after the value's and before the point, there would be a path
// from the entry to the point that avoids the value's definition. The same argument covers a
// dominating edge and its condition's operands. A value made on ONE path into a join does not
// dominate the point, and on another path the frame holds it stale, so its facts are stated only
// inside that path's disjunct (jb_global_at). Type ranges are assume-guarantee over time: each is
// the conclusion of an obligation at an EARLIER event (the settling of the value, or the landing
// of the stored value), so at the first event whose obligation fails, every hypothesis of that
// obligation was already established; hence a value's own range is never its own hypothesis.
// Claims are the same argument: a version names the cell's content at its block's LATEST entry,
// and the claim is the conclusion of the obligation on the edge taken then, an earlier event. A
// claim's obligation sits at its predecessor's end, before the block makes the versions it is
// about, so it never assumes itself; on a back edge it assumes the claim at the header's PREVIOUS
// entry, which is induction over the trips. A claim's other terms are a cell's version current at
// the block, or an SSA value defined in a block that strictly dominates it: neither changes after
// the block's entry anywhere its version is named. A claim is sound only with its obligations:
// whoever proposes claims must have every claim's VCs implied, or drop the claim and generate again.
// A counter's floor holds by induction over the versions its loop makes: the first trip's is the
// entry store's, lo; each after it a join of versions at least lo, or one of them plus k >= 0 under
// CHECK (an add that would leave the type traps); lo is made outside the loop: one value in it.
//
// Not stated yet, each costing precision only: each element of an array of more than JELEM_MAXN
// integers (only its largest is a cell, C.7), or of a slice (a local fixed array of at most
// JELEM_MAXN has a cell per element); a raw
// pointer's pointee (its loads are fresh variables); a loop invariant no claim proposes, or of five
// terms or more; another module's callee's contract; an ABI layout's size; a product of two
// variables whose corners leave its type and no box of its factors bounds (`outside`; within them,
// its hull is stated; over a box, its McCormick planes). The
// obligations mirror VRA's final pass for bounds, division, overflow, integer casts, shifts, bit
// counts, landings (P2.3) and ASSERTs (P2.6), so the two can be compared obligation by obligation.
//
// Checked: scripts/gates/judge_gate.sh evaluates every hypothesis at run time over every accepted
// program; src/tools/test_judge_gen.c pins the rules no program exercises.
//
// Constants are computed in __int128 and stored as JInt: every one is at most 2^65 in magnitude.
#include <string.h>
#include <stdio.h>
#include "ir/ir.h"
#include "ir/layout.h"     // SIZEOF's fixed sizes: a TRUSTED input (P2.4), the emitter's own decision
#include "ir/callgraph.h"  // the module's call graph and its recursion components: the set VRA reads
#include "judge/format.h"
#include "judge/mem.h"
#include "judge/fieldwrites.h"   // jg_field_writes: what a call writes below an argument (1.4)
#include "judge/typed.h"         // jty_module: which integer types some view may overlap

// A FRESH variable's value, for a harness that evaluates a VC at run time: (sum of coef * var) / den,
// an exact division; or, with fval >= 0, the integral part of that FLOAT value (a conversion's,
// P3.3); or, with mm +1 (-1), the MAX (MIN) of the forms mmf holds (a ranking component's rows on
// one side of a trip, c41), mmf NULL where mm is 0. The generator states its facts; the recipe
// only says which value they are about (the remainder of x / c is x - c*q). With fdiv, the
// division is the FLOOR of that quotient (den > 0), a residue's quotient (JTERM_MOD, s27): not
// exact, so read apart. With prod, the PRODUCT of var[0] and var[1] (n 2, coef and den unread): a
// ghost monomial's (s31), the one before it times its last factor.
// A form k: sum over i < fn[k] of fcoef[k][i] * fvar[k][i], plus fc0[k]; nf forms, 1 .. JRANK_MAXC.
typedef struct {
    int32_t nf; uint8_t fn[JRANK_MAXC]; int32_t fvar[JRANK_MAXC][JRANK_MAXT];
    __int128 fcoef[JRANK_MAXC][JRANK_MAXT], fc0[JRANK_MAXC];
} JMinMax;
typedef struct { int32_t n; int32_t var[4]; __int128 coef[4]; __int128 den; int32_t fval; int8_t mm; const JMinMax *mmf;
                 bool fdiv; bool prod; bool pop;                              // pop: the POPCOUNT of var[0] (n 1, C.6)
                 // pmax (C.7): max(0, the first k elements) of the array at ALLOCA value pmarr: at header
                 // pmH >= 0 (n 0), k the value of the counter cell at ALLOCA pmk as pmH was entered; else
                 // (n 1) k = var[0], the elements as they are at the point
                 bool pmax; int32_t pmH, pmarr, pmk; } JRecipe;

// A claim at a cut point, `sum(coef * term) <= rhs`, over one to four terms by value id: a cell's
// ALLOCA id is the version the cell has as block `blk` is entered, any other id that integer value.
// One term at least is a version the block makes afresh, so it is a join or a loop header, and it
// is not the function's entry, the one block entered with no edge to owe the claim on
// (jg_claims_ok).
// A RETURN claim (blk JCLAIM_RET) is about what a function returns: its terms are the returned
// value (JKEY_RET) and the function's integer parameters (their entry values, which no
// reassignment changes: a parameter is an SSA value). It is owed at every return of its function
// (`post`), and is a fact about a call's result at a call in the SAME module (I.181's boundary:
// across modules only the declared contract, which reaches the caller as its ASSUMEs).
// `fn` is the claim's function; NULL means the one being generated. JClaim and its constants are
// format.h's, since an untrusted proposer writes claims.

// An obligation: its instruction, its position, and its VC; or `outside` with the reason. A
// claim's obligation has no instruction: it is owed at the end of block `blk`, on its edge to `to`,
// or, a return claim's (`to` NULL), as `blk` returns.
typedef struct {
    IrInstr *at; IrBlock *blk; int32_t idx;
    IrBlock *to; int32_t claim;               // a claim's obligation: the edge's target, the claim
    const int32_t *voff;                     // per var: a version of an element no address names, that
                                             // element's index past its array's root (vkey); else -1
    bool guarded; int32_t gvar; __int128 gmin; // a guarded EACH instance: owed only where var gvar >= gmin
    JVc vc;
    const char *outside;
    // per VC variable, what it is (for a harness that evaluates the VC at run time): kind 0 an SSA
    // value, 1 a cell's version, 2 a slice's length; key the value id, or for a version the cell's
    // ALLOCA value id; type the type to read it with (NULL for a length)
    const int32_t *vkind, *vkey; const IrType **vtype;
    // for a version: the SSA value its store wrote when the version equals it (-1 otherwise), and
    // whether it is the cell's version current at the point (a VC may name an older one)
    const int32_t *vaux; const uint8_t *vcur;
    // for an older version that is a loop's ENTRY version (its value on the edge E -> H into a loop
    // the point is in), H and E: a harness reads it from the cell as that edge was taken (-1 else);
    // for a header H's own version (JV_HEAD), H and E -1: the cell as H was last entered, by any edge
    const int32_t *vent, *vente;
    // for a cell one field below its root (a parameter's pointee, or a struct slot), the field: a
    // harness reads it from the root's address with that field appended (s15), else -1; for a
    // struct value's field (kind 5), vkey is the value and voff the field
    const int32_t *vfld;
    const JRecipe **vrec;                    // kind 3 (a fresh variable): its recipe
    // per hypothesis, for a harness that knows the path taken: an R7 join's block (-1 for any other
    // hypothesis), and the predecessor each of its disjuncts is the path through
    const int32_t *hjoin; const int32_t *const *hpred;
} JObl;

// ── JInt from a machine integer (the generator's side; the kernel has its own arithmetic) ──
// A JInt the generator made (below 2^100) back as an integer.
static __int128 jg_int_get(const JInt *x) {
    unsigned __int128 m = 0;
    for (int i = x->n - 1; i >= 0; i--) m = (m << 32) | x->limb[i];
    return x->neg ? -(__int128)m : (__int128)m;
}
static void jg_int(JInt *x, __int128 v) {
    memset(x, 0, sizeof *x);
    unsigned __int128 m = v < 0 ? (unsigned __int128)0 - (unsigned __int128)v : (unsigned __int128)v;
    x->neg = v < 0;
    while (m) { x->limb[x->n++] = (uint32_t)m; m >>= 32; }
}

// A type's integer range as the interpreter reads it (iv_get): an unsigned 64-bit value is in
// [0, 2^64 - 1], not clamped as irtype_int_range clamps it for the octagon. Refinement included.
typedef struct { __int128 lo, hi; bool has_ne; int64_t ne; } JRange;
// An integer type's range by its width alone (its refinement aside).
static __int128 jg_width_lo(const IrType *t) { return t->is_signed ? -((__int128)1 << (t->bits - 1)) : 0; }
static __int128 jg_width_hi(const IrType *t) {
    return t->is_signed ? ((__int128)1 << (t->bits - 1)) - 1 : ((__int128)1 << t->bits) - 1;
}
static bool jg_range(const IrType *t, JRange *r) {
    if (!t) return false;
    r->has_ne = false; r->ne = 0;
    if (t->kind == IRT_BOOL) { r->lo = 0; r->hi = 1; return true; }
    if (!ir_int_ends(t, &r->lo, &r->hi)) return false;
    if (t->has_ne) { r->has_ne = true; r->ne = t->refine_ne; }
    return true;
}
static bool jg_is_int(const IrType *t) { return t && (t->kind == IRT_INT || t->kind == IRT_BOOL); }
// IRT_ZINT (contracts, ghost only): an EXACT integer, with no width and so no range. Deliberately
// NOT jg_is_int, whose readers take a width (`1 << (bits - 1)`): a ZINT is read only where named
// (jb_zint_def, jg_const_at, a comparison, the divisor obligation), and ignored, which states less,
// everywhere else.
static bool jg_is_zint(const IrType *t) { return t && t->kind == IRT_ZINT; }
// An operand of a comparison: a real integer, or a ZINT. A ZINT is compared only by a signed or an
// equality predicate (an unsigned one reads bits).
static bool jg_cmp_operands(const IrInstr *ic) {
    IrValue *a = ic->operands[0], *b = ic->operands[1];
    if (!a || !b) return false;
    bool za = jg_is_zint(a->type), zb = jg_is_zint(b->type);
    if (!(jg_is_int(a->type) || za) || !(jg_is_int(b->type) || zb)) return false;
    IrCmp c = ic->aux.cmp;
    if ((za || zb) && (c == IR_CMP_ULT || c == IR_CMP_ULE || c == IR_CMP_UGT || c == IR_CMP_UGE)) return false;
    return true;
}
static void jg_type_name(const IrType *t, char *buf, size_t cap) {
    if (!t) { snprintf(buf, cap, "?"); return; }
    if (t->kind == IRT_BOOL) { snprintf(buf, cap, "bool"); return; }
    int o = snprintf(buf, cap, "%c%d", t->is_signed ? 'i' : 'u', t->bits);
    __int128 lo, hi;
    if (t->has_refine && ir_int_ends(t, &lo, &hi) && o > 0 && (size_t)o < cap)
        o += hi > INT64_MAX ? snprintf(buf + o, cap - (size_t)o, "[%lld..%llu]", (long long)lo, (unsigned long long)hi)
                            : snprintf(buf + o, cap - (size_t)o, "[%lld..%lld]", (long long)lo, (long long)hi);
    if (t->has_ne && o > 0 && (size_t)o < cap) snprintf(buf + o, cap - (size_t)o, "!=%lld", (long long)t->refine_ne);
}
// A CONST's value read by its type, as iv_get reads the 64 stored bits.
static __int128 jg_const(const IrInstr *ins) {
    const IrType *t = ins->result ? ins->result->type : NULL;
    if (t && t->kind == IRT_INT && !t->is_signed && t->bits == 64) return (__int128)(uint64_t)ins->aux.imm;
    return (__int128)ins->aux.imm;
}

// ── the function's structure ────────────────────────────────────────────────────────────────
enum { JV_ENTRY, JV_STORE, JV_JOIN, JV_HEAD, JV_HAVOC };
// C.7: a max cell's coff (its array's signedness), and the ek of its version a store makes
enum { JCOFF_MAXU = -2, JCOFF_MAXS = -3, JEK_MAX = -2 };
// A HAVOC version made by a store through a variable index into an array of element cells (es: that
// store, ek: this element's index, eprev: its version before) is that element with or without the
// value stored (jg_elem_store); any other havoc version is es NULL. A havoc version a CALL makes
// (its frame rule, s15) keeps the version it replaced, hprev, where a callee's frame summary
// names it; one a STORE of a call's struct result makes is that result's field spart, spv the
// result (a part no constructor names: stored stays NULL, so no reader takes it for the value).
// One a store of a constructor makes in an array field's element, or a store of a whole array in one of
// its elements, is a COPY of the array's element it was handed, `copy` that element's version then (jg_copy_cell);
// one a store of a struct makes in a field is a copy of the field of the place it was loaded from (jg_copy_field).
typedef struct { int kind; int32_t cell, blk, idx; IrValue *stored; IrType *slot;
                 IrInstr *es; int32_t ek, eprev; int32_t hprev; IrValue *spv; int16_t spart; int32_t copy; } JVer;
typedef struct {
    JMem *m; IrFunc *f; char *err; size_t errcap;
    JTyped *typed;                 // jty_module's answer, at the first question (jg_store_misses)
    IrFunc *mod;                   // the module: where callees are looked up (NULL: every call is unknown)
    int32_t nb, nv;
    IrBlock **blk;                 // by block id
    int32_t *rpo, nrpo, *rpoix;    // reverse post-order; rpoix[id] = position, -1 unreached
    int32_t *idom;                 // by block id; the entry's is itself
    int32_t *npred;
    IrInstr **def; int32_t *defblk, *defidx;   // by value id
    JRange *srm; int8_t *srd;      // jg_static_range's last answer per value, and its depth (-1 none)
    // P2.1's cells: a ROOT (a local slot, or the pointee of a checked reference parameter) and a
    // constant field path inside it, whose leaf is an integer or a slice
    int32_t *cell, ncells;         // by value id: the leaf cell an address is, or -1
    IrValue **cellv;               // by cell: its first address in the RPO (the root itself for a root leaf)
    uint8_t *csyn; int32_t *coff;  // by cell: an element no address names (cellv its array's root), its index
    int32_t *croot; const char **cpath; const IrType **cty; const char **cname;   // by cell
    int32_t *aroot;                // by value id: the root an attributable address is inside, or -1
    const char **apath;            // by value id: that address's field path (".1.0"; "" for the root)
    int32_t *iroot;                // by value id: the root an ELEMENT address is inside, or -1
    const char **ipath;            // by value id: for an element address, the path of the array it indexes
    int32_t *alen;                 // by value id: for an attributable address ending in `[k]`, that array's length
    int32_t *asame;                // by value id: the address a SLICE_DATA is (its slice's data), or -1
    uint8_t *iunsafe;              // by value id: that element address came through an unchecked index
    uint8_t *rclass;               // by value id, for a root: JR_LOCAL, JR_BORROWED or JR_LEAKED
    IrInstr **one; int32_t *oneblk, *oneidx;   // by ALLOCA value id: its one store (every other use a load)
    int32_t *eff_cell; IrValue **eff_val; int32_t neff, eff_gen; int32_t *eff_stamp;  // jg_changes
    IrValue **eff_spv; int16_t *eff_spart; int32_t *eff_copy;   // a store's part of a call's struct result; the cell an element copies
    IrValue **partv; int16_t *partk; int32_t nparts, cparts;     // the struct parts VCs name (jb_part, s15)
    JVer *ver; int32_t nver, cver;
    int32_t *instate;              // by block id * ncells: the version at the block's entry
    int32_t *outstate;             // by block id * ncells: the version at the block's exit
    int32_t *loadver;              // by value id: the version a LOAD reads, or -1
    struct JELoad **eload;         // by value id: a LOAD through a variable index into cells, or NULL
    int32_t *mload;                // C.7: by value id: a LOAD of a large array's element, the max cell's version then (-1)
    uint8_t *inloop;               // by header id * nb: block in the header's natural loop
    uint8_t *writes;               // by header id * ncells: the loop stores the cell
    uint32_t hash;
    const JClaim *cl; int32_t ncl; // claims (untrusted input: each is owed on every edge into its block)
    int32_t *ltwin;                // by LOAD value id: its twin load's id (jg_load_twin), -1 none, -2 not asked
    int32_t *ctr;                  // by version id: a HEAD version's counter floor's value id (jg_counter), -1 none, -2 not asked
    uint8_t *wneed;                // by value id: a path's stored values and what they are made of (jb_join_wraps)
    const JGuardClaim *gc; int32_t ngc;   // guarded return claims (untrusted input, owed as return claims are)
    struct JGSite *gs; int32_t ngs; bool gsdone;   // s21: their calls' PRE and POST versions (jg_gsites)
    struct JGhosts **ghost;        // s31: by header block id, its ghost monomials (jg_ghosts), NULL not asked
    void **fills;                  // C.7: by header block id, its ghosts' FILL flags (a JFills, beside ghost)
    uint8_t *gnamed;               // by header block id: something here names a ghost (jg_ghost_named), NULL not asked
    struct JPoly **pform; int32_t pfH; uint8_t *pfst;   // s31: forms of values over header pfH's versions, and their state
    int32_t *sqkey; __int128 *sqpt; int32_t nsq; bool sqdone;   // s29: squares' candidate points (jg_sq_points)
    int32_t *mckey; __int128 *mcv; uint8_t *mcd; int32_t nmc; bool mcdone;   // products' cuts (jg_mc_cuts)
    int8_t wraps;                  // s5: f has a wrapping ADD or SUB of two or three cases, or an AND whose hull is two
                                   // cases (s16), (2), none (1), not asked yet (0)
    // The maps of the ONE builder being filled (jb_begin): its variable of each value, version and length. One set
    // a function: a set a goal, 8 bytes a value and 8 a version, ended the memory of a function of 1,000 goals.
    int32_t *bval, *blen, *bver, *blenv, bserial, bnver;   // bnver: the versions they have room for
    // What a goal looks up, listed once a function (jg_lists): each list in ascending order, its links in *next.
    int32_t *cfirst, *cnext;                 // this function's claims at block b; claim i's next in its list (-1: none)
    const IrFunc **rfn; int32_t *rfirst, nrfn;   // the functions with return claims, and the first of each
    int32_t *vfirst, *vnext;                 // a cell's versions
    const char **vername, **valname;         // a version's name and a value's, made when a goal first says it
} JG;

// A call to a function with a guarded claim that has PRE or POST terms (s21), and the caller's
// versions those terms name there: jb_ver_guarded states the claim where one of them is described.
typedef struct JGSite { IrInstr *d; IrFunc *h; int32_t blk, idx, gi, nv; int32_t ver[2 * JCLAIM_MAXT]; } JGSite;
// The value with id `id`: an instruction's result or a parameter.
static IrValue *jg_value(JG *g, int32_t id) {
    if (id < 0 || id >= g->nv) return NULL;
    if (g->def[id]) return g->def[id]->result;
    for (IrParam *p = g->f->params; p; p = p->next) if (p->value && p->value->id == id) return p->value;
    return NULL;
}
static bool jg_fail(JG *g, const char *why) { if (!g->err[0]) snprintf(g->err, g->errcap, "%s", why); return false; }
#define JG_NEW(g, T, n) ((T *)jmem_alloc((g)->m, sizeof(T), (int64_t)(n)))

static int jg_succ(IrBlock *b, IrBlock **out) {
    int n = 0;
    switch (b->term.kind) {
        case IR_TERM_BR: if (b->term.a) out[n++] = b->term.a; break;
        case IR_TERM_BR_COND:
            if (b->term.a) out[n++] = b->term.a;
            if (b->term.b) out[n++] = b->term.b;
            break;
        case IR_TERM_SWITCH:
            if (b->term.a) out[n++] = b->term.a;
            for (IrSwitchCase *c = b->term.cases; c && n < 64; c = c->next) out[n++] = c->target;
            break;
        default: break;
    }
    return n;
}
static bool jg_dominates(JG *g, int32_t a, int32_t b) {   // block a dominates block b
    if (g->rpoix[a] < 0 || g->rpoix[b] < 0) return false;
    while (b != a) { int32_t p = g->idom[b]; if (p == b) return false; b = p; }
    return true;
}
// Block S's ONE REACHABLE PREDECESSOR, or NULL: none, or more than one. A predecessor list also holds blocks that no run
// reaches (what follows a `case` whose arms all panic), and the condition of a branch that never runs is no fact. So what
// comes before S is asked here, and never by the first of its list.
static IrBlock *jg_one_pred(const JG *g, const IrBlock *S) {
    IrBlock *P = NULL;
    if (g->npred[S->id] != 1) return NULL;                     // both ways of one branch are two edges
    for (const IrEdge *e = S->preds; e; e = e->next)
        if (g->rpoix[e->block->id] >= 0) { if (P && P != e->block) return NULL; P = e->block; }
    return P;
}
static uint32_t jg_fnv(uint32_t h, int64_t v) {
    for (int i = 0; i < 8; i++) { h ^= (uint8_t)(v >> (8 * i)); h *= 16777619u; }
    return h;
}

static bool jg_structure(JG *g) {
    IrFunc *f = g->f;
    g->nb = f->next_block_id; g->nv = f->next_value_id;
    if (!(g->blk = JG_NEW(g, IrBlock *, g->nb)) || !(g->rpoix = JG_NEW(g, int32_t, g->nb)) ||
        !(g->idom = JG_NEW(g, int32_t, g->nb)) || !(g->npred = JG_NEW(g, int32_t, g->nb)) ||
        !(g->rpo = JG_NEW(g, int32_t, g->nb)) || !(g->def = JG_NEW(g, IrInstr *, g->nv)) ||
        !(g->defblk = JG_NEW(g, int32_t, g->nv)) || !(g->defidx = JG_NEW(g, int32_t, g->nv)) ||
        !(g->cell = JG_NEW(g, int32_t, g->nv)) || !(g->loadver = JG_NEW(g, int32_t, g->nv)))
        return jg_fail(g, "out of memory");
    for (int32_t i = 0; i < g->nb; i++) { g->blk[i] = NULL; g->rpoix[i] = -1; g->npred[i] = 0; }
    for (int32_t i = 0; i < g->nv; i++) { g->def[i] = NULL; g->defblk[i] = -1; g->defidx[i] = -1; g->cell[i] = -1; g->loadver[i] = -1; }
    for (IrBlock *b = f->blocks; b; b = b->next) {
        if (b->id < 0 || b->id >= g->nb) return jg_fail(g, "a block id out of range");
        g->blk[b->id] = b;
        if (b->phis) return jg_fail(g, "a phi (the IR keeps locals in allocas, so the generator reads none)");
        int32_t k = 0;
        for (IrInstr *i = b->instrs; i; i = i->next, k++)
            if (i->result) {
                if (i->result->id < 0 || i->result->id >= g->nv) return jg_fail(g, "a value id out of range");
                g->def[i->result->id] = i; g->defblk[i->result->id] = b->id; g->defidx[i->result->id] = k;
            }
    }
    // reverse post-order by an explicit stack (a deep CFG must not overflow C's)
    {
        int32_t *st = JG_NEW(g, int32_t, g->nb), *nx = JG_NEW(g, int32_t, g->nb), *post = JG_NEW(g, int32_t, g->nb);
        uint8_t *seen = JG_NEW(g, uint8_t, g->nb);
        if (!st || !nx || !post || !seen) return jg_fail(g, "out of memory");
        memset(seen, 0, (size_t)g->nb);
        int32_t sp = 0, np = 0;
        st[sp] = f->entry->id; nx[sp++] = 0; seen[f->entry->id] = 1;
        while (sp) {
            IrBlock *b = g->blk[st[sp - 1]], *s[66]; int ns = jg_succ(b, s);
            if (nx[sp - 1] < ns) {
                IrBlock *c = s[nx[sp - 1]++];
                if (c && !seen[c->id]) { seen[c->id] = 1; st[sp] = c->id; nx[sp++] = 0; }
            } else post[np++] = st[--sp];
        }
        g->nrpo = np;
        for (int32_t i = 0; i < np; i++) { g->rpo[i] = post[np - 1 - i]; g->rpoix[g->rpo[i]] = i; }
    }
    for (IrBlock *b = f->blocks; b; b = b->next) {
        if (g->rpoix[b->id] < 0) continue;
        IrBlock *s[66]; int ns = jg_succ(b, s);
        for (int k = 0; k < ns; k++) if (s[k]) g->npred[s[k]->id]++;
    }
    // dominators (Cooper, Harvey and Kennedy), over the RPO
    for (int32_t i = 0; i < g->nb; i++) g->idom[i] = -1;
    g->idom[f->entry->id] = f->entry->id;
    for (bool changed = true; changed; ) {
        changed = false;
        for (int32_t r = 1; r < g->nrpo; r++) {
            IrBlock *b = g->blk[g->rpo[r]]; int32_t nd = -1;
            for (IrEdge *e = b->preds; e; e = e->next) {
                int32_t p = e->block->id;
                if (g->rpoix[p] < 0 || g->idom[p] < 0) continue;
                if (nd < 0) { nd = p; continue; }
                int32_t x = p, y = nd;
                while (x != y) {
                    while (g->rpoix[x] > g->rpoix[y]) x = g->idom[x];
                    while (g->rpoix[y] > g->rpoix[x]) y = g->idom[y];
                }
                nd = x;
            }
            if (nd >= 0 && g->idom[b->id] != nd) { g->idom[b->id] = nd; changed = true; }
        }
    }
    // the hash: the function's IR without positions (judge_interfaces §1)
    uint32_t h = 2166136261u;
    for (int32_t r = 0; r < g->nrpo; r++) {
        IrBlock *b = g->blk[g->rpo[r]];
        h = jg_fnv(h, b->id);
        for (IrInstr *i = b->instrs; i; i = i->next) {
            h = jg_fnv(h, i->op); h = jg_fnv(h, i->result ? i->result->id : -1); h = jg_fnv(h, i->wrap);
            h = jg_fnv(h, i->unchecked);
            for (int k = 0; k < i->n_operands; k++) h = jg_fnv(h, i->operands[k] ? i->operands[k]->id : -1);
            if (i->op == IR_CONST || i->op == IR_ICMP || i->op == IR_CAST || i->op == IR_ELEM_PTR || i->op == IR_FIELD_PTR)
                h = jg_fnv(h, i->aux.imm);
        }
        h = jg_fnv(h, b->term.kind); h = jg_fnv(h, b->term.cond ? b->term.cond->id : -1);
        h = jg_fnv(h, b->term.a ? b->term.a->id : -1); h = jg_fnv(h, b->term.b ? b->term.b->id : -1);
    }
    g->hash = h;
    return true;
}

// A LOAD through a CHECKED variable index into a fixed array of at most JELEM_MAXN elements, each
// a cell: the version each element has at the load, and the index. The value read is one of them,
// the one the index names (jb_state's IR_LOAD row): the load runs only where its bounds hold.
// A GHOST load through an UNCHECKED index (a contract's `a[i]`: evaluation is total, phase 3)
// reads that element where the index is in range and a value nothing is known of where it is not
// (`oob`: two more cases, i <= -1 and i >= n, the value free).
enum { JELEM_MAXN = 16 };
typedef struct JELoad { int32_t n; int32_t ver[JELEM_MAXN]; IrValue *ix; bool oob; } JELoad;
static const IrType *jg_pointee(JG *g, int32_t id);
static JELoad *jg_elem_load(JG *g, IrValue *a, const int32_t *o, bool ghost) {
    IrInstr *d = g->def[a->id];
    bool oob = d && d->unchecked && d->ghost && ghost;           // a contract's read: total, the element or free
    if (!d || d->op != IR_ELEM_PTR || d->n_operands < 2 || !d->operands[0] || ((d->unchecked || g->iunsafe[a->id]) && !oob)) return NULL;
    IrValue *base = d->operands[0];
    if (base->id < 0 || base->id >= g->nv || g->aroot[base->id] < 0 || g->iunsafe[base->id]) return NULL;
    const IrType *t = jg_pointee(g, base->id);
    if (!t || t->kind != IRT_ARRAY || t->array_len < 1 || t->array_len > JELEM_MAXN) return NULL;
    JELoad *el = JG_NEW(g, JELoad, 1);
    if (!el) return NULL;
    el->n = (int32_t)t->array_len; el->ix = d->operands[1]; el->oob = oob;
    for (int32_t k = 0; k < el->n; k++) {
        char pth[256]; snprintf(pth, sizeof pth, "%s[%lld]", g->apath[base->id], (long long)k);
        int32_t c = -1;
        for (int32_t c2 = 0; c2 < g->ncells && c < 0; c2++)
            if (g->croot[c2] == g->aroot[base->id] && !strcmp(g->cpath[c2], pth)) c = c2;
        if (c < 0 || !jg_is_int(g->cty[c])) return NULL;      // an element that is no cell: nothing stated
        el->ver[k] = o[c];
    }
    return el;
}
// A STORE through a CHECKED variable index into a fixed array of at most JELEM_MAXN elements, the
// value landing exactly in each integer cell among them (c10's rule for a load, mirrored): cells[k]
// is element k's cell, or -1. Its havoc version of each is that element, or the value stored where
// the index names it (jb_state); each on its own, so an element that is no cell takes nothing from
// the others. 0 where any of that fails: the store's versions are plain havoc.
static bool jg_lands_exact(const IrType *from, const IrType *to);   // below
static int32_t jg_elem_store(JG *g, IrInstr *st, int32_t *cells) {
    IrValue *a = st->n_operands >= 2 ? st->operands[0] : NULL;
    IrInstr *d = a && a->id >= 0 && a->id < g->nv ? g->def[a->id] : NULL;
    if (!d || d->op != IR_ELEM_PTR || d->n_operands < 2 || !d->operands[0] || d->unchecked || g->iunsafe[a->id]) return 0;
    IrValue *base = d->operands[0];
    if (base->id < 0 || base->id >= g->nv || g->aroot[base->id] < 0) return 0;
    const IrType *t = jg_pointee(g, base->id);
    if (!t || t->kind != IRT_ARRAY || t->array_len < 1 || t->array_len > JELEM_MAXN) return 0;
    for (int32_t k = 0; k < (int32_t)t->array_len; k++) {
        char pth[256]; snprintf(pth, sizeof pth, "%s[%lld]", g->apath[base->id], (long long)k);
        int32_t c = -1;
        for (int32_t c2 = 0; c2 < g->ncells && c < 0; c2++)
            if (g->croot[c2] == g->aroot[base->id] && !strcmp(g->cpath[c2], pth)) c = c2;
        if (c >= 0 && (!jg_is_int(g->cty[c]) || !jg_lands_exact(st->operands[1]->type, g->cty[c]))) return 0;
        cells[k] = c;
    }
    return (int32_t)t->array_len;
}
// C.7: an access through a CHECKED index straight into the root of max cell c (an ELEM_PTR on the
// array's ALLOCA itself): the element it reaches is one of the array's
static bool jg_max_addr(JG *g, IrValue *a, int32_t c) {
    IrInstr *d = a && a->id >= 0 && a->id < g->nv ? g->def[a->id] : NULL;
    if (!d || d->op != IR_ELEM_PTR || d->n_operands < 2 || !d->operands[0] || d->unchecked || g->iunsafe[a->id]) return false;
    return d->operands[0]->id == g->croot[c];
}
// C.7: a STORE of an integer landing exactly in an element of max cell c's array (jg_max_addr)
static bool jg_max_store(JG *g, IrInstr *st, int32_t c) {
    if (!st || st->op != IR_STORE || st->n_operands < 2 || !st->operands[1]) return false;
    return jg_max_addr(g, st->operands[0], c) && jg_lands_exact(st->operands[1]->type, g->cty[c]);
}
// C.7: can a fact bound max version `ver` from above? The cell starts at its type's bound (no fact
// at the entry, none after a havoc of the root), and a store's version is at most the stored value or
// the version before it, so only a header's or a join's version (its claims, the fill link) can carry
// a bound. A version whose stores go back to neither has none, and the facts naming it would only add
// disjunctions to a VC: a 64-element initializer put 64 of them in every VC that read the array
static bool jg_max_bounded(const JG *g, int32_t ver) {
    for (int32_t n = 0; ver >= 0 && ver < g->nver && n <= g->nver; n++) {
        const JVer *v = &g->ver[ver];
        if (v->kind == JV_HEAD || v->kind == JV_JOIN) return true;
        if (v->kind != JV_HAVOC || !v->es || v->ek != JEK_MAX) return false;
        ver = v->eprev;
    }
    return false;
}
static bool jg_pushver(JG *g, int kind, int32_t cell, int32_t blk, int32_t idx, IrValue *stored) {
    if (g->nver == g->cver) {
        JVer *nv = JG_NEW(g, JVer, g->cver * 2);
        if (!nv) return jg_fail(g, "out of memory");
        memcpy(nv, g->ver, sizeof *nv * (size_t)g->nver); g->ver = nv; g->cver *= 2;
    }
    JVer *v = &g->ver[g->nver++];
    v->kind = kind; v->cell = cell; v->blk = blk; v->idx = idx; v->stored = stored;
    v->slot = (IrType *)g->cty[cell];
    v->es = NULL; v->ek = v->eprev = -1;
    v->hprev = -1; v->spv = NULL; v->spart = -1; v->copy = -1;
    return true;
}

// ── cells and their versions (P2.1) ─────────────────────────────────────────────────────────
// A ROOT is a local slot (an ALLOCA of a fixed type, not a module table) or the pointee of a
// parameter that is a CHECKED reference (a pointer type that is not raw). A CELL is a root and a
// constant field and element path inside it whose leaf is an integer or a slice: `l.pos` through
// `l var Lexer` is the parameter's root and path ".1", `a[2]` of a local `i32[4]` path "[2]". Every
// address an access names is ATTRIBUTABLE (the root, or FIELD_PTRs and ELEM_PTRs by a constant
// index within a fixed array's length from it), an ELEMENT address inside one (an ELEM_PTR by any
// other index, or a FIELD_PTR from one: it may name any element of the array it indexes), or
// neither.
//
// A root's ESCAPE CLASS (P2.1) is read from every use of an address inside it: LOCAL when each is
// an access (a LOAD's or a STORE's address) or forms another address inside it; BORROWED when some
// are also call arguments; LEAKED otherwise (a store of the address as a value, a reference
// binding's included, a return, a cast, a constructor, a slice made of it), or a call whose callee
// may keep or return it (jg_keeps: `s = view(i)` is a slice into i, hole 61), or whose RESULT may
// carry a raw pointer: `func get(var c C) *var u32 { return &c.val }` hands out an address that outlives the
// borrow, and a store through it changes c.val with no reference in sight. A call that returns a
// REFERENCE into its argument needs no rule of its own: it was handed a mutable reference, so the
// fields are fresh after it, and while that reference lives the struct is neither read nor
// written by name (E004), so no fact about it can outlive a write through it. What changes a cell
// (P2.2's frame rule), each a fresh version unless a store's value is known:
//   - a store to the cell, or to a whole struct around it (a constructor's field is its value);
//   - a call handed a MUTABLE reference to it or to a struct around it (a read-only reference
//     cannot write it, E004);
//   - for a BORROWED or LEAKED root, a call whose callee may run unmodelled writes (its effect
//     row's write bit), is not known, or is indirect, and an opaque that writes;
//   - for a LEAKED root, every call;
//   - for a LEAKED root and a PARAMETER's pointee, a store through an address that is not
//     attributable, and a call handed a value that may carry a RAW pointer (a raw pointer, or a
//     struct or reference holding one), or that may write through a VIEW its argument carries (a
//     slice, or a reference with no name here: jg_through). A raw pointer is checked by nothing,
//     and a slice is no loan: the caller may have taken either to the very storage a `var`
//     parameter borrows (`var py = &y; kept(var y, py)`; `s = view(i); f(var i, s)`).
//     A local root's address, never taken as a value, no raw pointer and no slice can name.
// A call handed no reference to a root and no view cannot write it: Lain has no stored references
// (E126) and no mutable globals, and a `var` parameter's pointee is reachable by references only
// through its exclusive borrow (E004, which binds references, not raw addresses or slices). Those are TRUSTED premises,
// as the translation table lists them; an extern's signature and effect row are believed. A store
// through an element address, checked, may change any cell of the array it indexes (its `ipath`);
// one through an unchecked index may write anywhere in its root.
enum { JR_NONE, JR_LOCAL, JR_BORROWED, JR_LEAKED };

static IrFunc *jg_callee(const JG *g, IrInstr *i) {           // a direct call's function, in the module
    if (i->op != IR_CALL || !i->aux.callee) return NULL;
    for (IrFunc *c = g->mod; c; c = c->next)
        if (c->name && c->name->length == i->aux.callee->length &&
            !memcmp(c->name->name, i->aux.callee->name, (size_t)c->name->length)) return c;
    return NULL;
}
// h38: may f KEEP the address it is lent as parameter k past the call, for a later raw write to
// name (`func b(var x u32, var h H) { h.p = &x }`)? Read from f's body by a CONSERVATIVE rule, the
// judge's own (footprint.h's retention summary is an analysis the judge does not trust). The
// parameter, and every value made from it (a field's or an element's address, a cast, a slice of
// it), may be used only as a load's or a store's address, as the base of another such value, by a
// place FACT (no run-time effect, as below), or as an argument to a call of a function with a body
// that does not keep that parameter itself. Stored in a LOCAL SLOT of f's (`s = i.b[0..i.n]`, a
// `for c in` over it) it is followed: the slot ends with the call, and a load that may give it back
// gives such a value. Any other use keeps it: made an integer, in a slot or not (jfw_loses_view: a
// `usize` in a local is stored in `h.p` as an address again), stored elsewhere, returned,
// branched on, compared, handed to an indirect call, or past 8 calls deep. A RECURSION is read
// as what it is, a least fixpoint: parameter k of f keeps its address iff some chain of such
// passes from it ends at a use that keeps, and the shortest such chain passes through no
// (function, parameter) twice. So a pass to a pair already on the stack adds no chain its own
// frame, further up, does not already read (that frame reads every use of its parameter), and
// is not read again: a(var x) -> b(var x) -> a(var x) keeps x iff a or b keeps it otherwise.
// The pair, not the function: `f(var p, var q)` passing `f(var q, var p)` reads q's uses too.
// (Every recursion read as keeping cost a recursive-descent parser its position's facts:
// `primary(var p) -> expr(var p) -> term(var p) -> primary(var p)` left p LEAKED after each
// call, and `p.pos + 1` was E086 three times, its `while peek(p) == 42` E011.) An EXTERN may keep an address it receives as a RAW pointer (a variadic argument's,
// its type unknown, too), and no other: a `var`, struct or array argument is borrowed for the call
// only, and a C function that keeps one is a broken extern (the trust boundary, spec 17).
static IrInstr *jg_slot_of(IrFunc *f, IrValue *v) {            // the ALLOCA of f address v is in, by fields and elements; or NULL
    for (int guard = 0; v && guard < 64; guard++) {
        IrInstr *d = NULL;
        for (IrBlock *b = f->blocks; b && !d; b = b->next)
            for (IrInstr *i = b->instrs; i; i = i->next) if (i->result == v) { d = i; break; }
        if (!d) return NULL;
        if (d->op == IR_ALLOCA) return v->id >= 0 && v->id < f->next_value_id ? d : NULL;
        if ((d->op != IR_FIELD_PTR && d->op != IR_ELEM_PTR) || d->n_operands < 1) return NULL;
        v = d->operands[0];
    }
    return NULL;
}
static bool jg_keeps(JG *g, IrFunc *f, int k, IrFunc **stk, const int *sk, int nstk) {
    if (!f || nstk >= 8 || k < 0) return true;
    for (int q = 0; q < nstk; q++) if (stk[q] == f && sk[q] == k) return false;   // its own frame reads it
    IrParam *pp = f->params;
    for (int q = 0; pp && q < k; q++) pp = pp->next;
    if (f->is_extern) {
        const IrType *pt = pp && pp->value ? pp->value->type : NULL;
        return !pt || (pt->kind == IRT_PTR && pt->is_raw);
    }
    if (!f->entry) return true;
    if (!pp || !pp->value || pp->value->id < 0) return true;
    int32_t nv = f->next_value_id > 0 ? f->next_value_id : 1;
    if (pp->value->id >= nv) return true;
    uint8_t *der = calloc((size_t)nv, 1);
    if (!der) return true;
    IrFunc *st2[8]; int sk2[8];
    for (int q = 0; q < nstk; q++) { st2[q] = stk[q]; sk2[q] = sk[q]; }
    st2[nstk] = f; sk2[nstk] = k;
    der[pp->value->id] = 1;
    bool keep = false;
    for (bool grew = true; grew && !keep; ) {                // to a fixpoint: a loop's uses come before its defs
        grew = false;
        for (IrBlock *b = f->blocks; b && !keep; b = b->next) {
            for (IrInstr *i = b->instrs; i && !keep; i = i->next)
                for (int a = 0; a < i->n_operands && !keep; a++) {
                    IrValue *o = i->operands[a];
                    if (!o || o->id < 0 || o->id >= nv || !der[o->id]) continue;
                    if (i->op == IR_INIT || i->op == IR_SHAPE || i->op == IR_BORROW || i->op == IR_BORROW_END || i->op == IR_CONSUME) continue;
                    if (i->op == IR_STORE && a == 0) continue;
                    if (a == 0 && jfw_loses_view(i)) { keep = true; continue; }   // made an integer: no type follows it
                    if (der[o->id] == 2) {                       // an address in a slot that holds one
                        bool in = i->op == IR_FIELD_PTR || i->op == IR_ELEM_PTR;
                        if (a != 0 || (!in && i->op != IR_LOAD)) { keep = true; continue; }
                        if (i->result && i->result->id >= 0 && i->result->id < nv && !der[i->result->id] &&
                            (in || jfw_carries_view(i->result->type, 0))) { der[i->result->id] = in ? 2 : 1; grew = true; }
                        continue;
                    }
                    if (i->op == IR_LOAD && a == 0) continue;
                    if (i->op == IR_SLICE_LEN || i->op == IR_SEQ_EQ) continue;   // a length, a comparison: no address in it
                    if (i->op == IR_STORE && i->operands[0]) {
                        IrInstr *sl = jg_slot_of(f, i->operands[0]);
                        if (sl) { if (der[sl->result->id] != 2) { der[sl->result->id] = 2; grew = true; } continue; }
                    }
                    if ((i->op == IR_FIELD_PTR || i->op == IR_ELEM_PTR || i->op == IR_CAST || i->op == IR_SLICE_DATA ||
                         i->op == IR_MAKE_SLICE || i->op == IR_SUBSLICE) && a == 0) {
                        if (i->result && i->result->id >= 0 && i->result->id < nv && !der[i->result->id]) { der[i->result->id] = 1; grew = true; }
                        continue;
                    }
                    IrFunc *h = jg_callee(g, i);                 // passed on: kept where that callee keeps it
                    if (h && !(h->is_extern && i->result && jfw_carries_view(i->result->type, 0)) &&   // an extern's result may be it
                        !jg_keeps(g, h, a, st2, sk2, nstk + 1)) continue;
                    keep = true;
                }
            IrValue *tc = b->term.cond;
            if (tc && tc->id >= 0 && tc->id < nv && der[tc->id]) keep = true;
        }
    }
    free(der);
    return keep;
}
// The type an attributable address points at, or NULL.
static const IrType *jg_pointee(JG *g, int32_t id) {
    IrInstr *d = g->def[id];
    if (!d) { IrValue *v = jg_value(g, id); return v && v->type && v->type->kind == IRT_PTR ? v->type->elem : NULL; }
    if (d->op == IR_ALLOCA) return d->aux.alloca_ty;
    if (d->op == IR_FIELD_PTR && d->result && d->result->type)
        return d->result->type->kind == IRT_PTR ? d->result->type->elem : d->result->type;   // an array field decays
    if (d->op == IR_ELEM_PTR && d->result && d->result->type && d->result->type->kind == IRT_PTR)
        return d->result->type->elem;
    if (d->op == IR_LOAD && g->aroot[id] >= 0 && d->result && d->result->type && d->result->type->kind == IRT_PTR)
        return d->result->type->elem;                          // a reference binding's address (jg_cells)
    if (d->op == IR_SLICE_DATA && g->asame[id] >= 0) return jg_pointee(g, g->asame[id]);   // the slice's data
    return NULL;
}
static bool jg_const_of(JG *g, IrValue *v, __int128 *c);
// An ELEM_PTR's index as a constant within the fixed array its base points at: its element is a
// cell of that path (P2.1). Any other index names an element the judge cannot attribute.
static bool jg_elem_const(JG *g, int32_t base, IrInstr *i, __int128 *k) {
    const IrType *t = jg_pointee(g, base);
    return i->n_operands >= 2 && t && t->kind == IRT_ARRAY && t->array_len > 0 && jg_const_of(g, i->operands[1], k) &&
           *k >= 0 && *k < (__int128)t->array_len;
}
static bool jg_leaf(const IrType *t) { return t && (jg_is_int(t) || t->kind == IRT_SLICE); }
// Does path `p` lie inside path `q` (q a prefix at a field boundary)?
// C.7: a local FIXED array of more than JELEM_MAXN integers of at most 64 bits, a root (as
// jg_syn_array's, past the cap): it has one cell, its largest element (the MAX cell)
static bool jg_big_array(JG *g, IrInstr *i) {
    const IrType *t = i->op == IR_ALLOCA ? i->aux.alloca_ty : NULL;
    return t && !i->data && i->n_operands == 0 && i->result && i->result->id >= 0 && i->result->id < g->nv &&
           g->aroot[i->result->id] == i->result->id && t->kind == IRT_ARRAY && t->array_len > JELEM_MAXN &&
           t->elem && t->elem->kind == IRT_INT && t->elem->bits >= 1 && t->elem->bits <= 64;
}
// C.7: root r's max cell, or -1
static int32_t jg_max_cell(JG *g, int32_t r) {
    for (int32_t c = 0; c < g->ncells; c++) if (g->csyn[c] && g->coff[c] <= JCOFF_MAXU && g->croot[c] == r) return c;
    return -1;
}
static void jg_eff(JG *g, int32_t c, IrValue *val);
// C.7: a change at path `under` of root r reaches its max cell where it is (or holds) an element
static void jg_max_touch(JG *g, int32_t r, const char *under) {
    if (under[0] && under[0] != '[') return;
    int32_t m = jg_max_cell(g, r);
    if (m >= 0) jg_eff(g, m, NULL);
}
static bool jg_inside(const char *p, const char *q) {
    size_t n = strlen(q);
    return !strncmp(p, q, n) && (p[n] == 0 || p[n] == '.' || p[n] == '[');
}
static void jg_eff(JG *g, int32_t c, IrValue *val) {
    if (g->eff_stamp[c] == g->eff_gen) return;                // one change per cell per instruction
    g->eff_stamp[c] = g->eff_gen;
    g->eff_cell[g->neff] = c; g->eff_val[g->neff] = val;
    g->eff_spv[g->neff] = NULL; g->eff_spart[g->neff] = -1; g->eff_copy[g->neff] = -1; g->neff++;
}
static void jg_havoc_root(JG *g, int32_t r, const char *under) {
    for (int32_t c = 0; c < g->ncells; c++) if (g->croot[c] == r && jg_inside(g->cpath[c], under)) jg_eff(g, c, NULL);
    jg_max_touch(g, r, under);                                 // C.7
}
static void jg_havoc_class(JG *g, int cls) {
    for (int32_t c = 0; c < g->ncells; c++) if (g->rclass[g->croot[c]] >= cls) jg_eff(g, c, NULL);
}
// What a raw pointer or a VIEW (a slice, or a reference with no name here) may name: a LEAKED root,
// and a parameter's pointee (hole 61: `s = view(i); f(var i, s)` hands f both).
static void jg_havoc_rawable(JG *g) {
    for (int32_t c = 0; c < g->ncells; c++) {
        int32_t r = g->croot[c];
        if (g->rclass[r] >= JR_LEAKED || !g->def[r]) jg_eff(g, c, NULL);
    }
}
// May a value of this type carry a RAW pointer, itself or in what it holds or refers to? Too
// deep a type is assumed to.
static bool jg_carries_raw(const IrType *t, int depth) {
    if (!t) return false;
    if (depth > 8) return true;
    switch (t->kind) {
        case IRT_PTR: return t->is_raw || jg_carries_raw(t->elem, depth + 1);
        case IRT_SLICE: case IRT_ARRAY: case IRT_VECTOR: return jg_carries_raw(t->elem, depth + 1);
        case IRT_STRUCT: case IRT_SUM:
            for (int k = 0; k < t->n_fields; k++) if (jg_carries_raw(t->fields[k], depth + 1)) return true;
            return false;
        default: return false;
    }
}
// The part of a stored value at a path below the store's own: a constructor's field, recursively,
// which lands in its field at its constructor (P2.3; exactly, inside `unsafe` too, I.69).
// An ELEMENT of a stored value (a `[k]` step) is not stated: the part is unknown, a fresh version.
static IrValue *jg_part(JG *g, IrValue *v, const char *rest) {
    while (*rest == '.') {
        IrInstr *d = v && v->id >= 0 && v->id < g->nv ? g->def[v->id] : NULL;
        if (!d || d->op != IR_STRUCT_NEW) return NULL;
        int k = atoi(rest + 1);
        if (k < 0 || k >= d->n_operands) return NULL;
        v = d->operands[k];
        rest++;
        while (*rest >= '0' && *rest <= '9') rest++;           // past this step's field index
    }
    return *rest ? NULL : v;
}
// The field a path's next step `.k` names, and *p past that step; -1 where the path goes on in another way.
static int64_t jg_step(const char **p) {
    const char *q = *p; int64_t k = 0;
    if (q[0] != '.' || q[1] < '0' || q[1] > '9') return -1;
    for (q++; *q >= '0' && *q <= '9' && k < 30000; q++) k = k * 10 + (*q - '0');
    *p = q;
    return k;
}
// A store of a CALL's struct result into a slot: field `rest` (exactly `.k`) of the result, k, where
// the field is the cell's integer type; else -1. Its version is then that part (s15: a callee's
// return claim names ret.k), not a value a constructor gives.
static int16_t jg_call_part(JG *g, IrValue *v, const char *rest, const IrType *ct) {
    IrInstr *d = v && v->id >= 0 && v->id < g->nv ? g->def[v->id] : NULL;
    if (!d || d->op != IR_CALL || !v->type || v->type->kind != IRT_STRUCT || rest[0] != '.') return -1;
    const char *p = rest; int64_t k = jg_step(&p);
    if (k < 0 || *p || k >= v->type->n_fields || !jg_is_int(v->type->fields[k]) || !ct || !jg_is_int(ct)) return -1;
    return (int16_t)k;
}
// A store of a CONSTRUCTOR right after it into a slot, at path `rest` (exactly `.k[...]`) below the
// store's: field k is a fixed array the constructor was handed by its address (`B([1, 2, 3, 4],
// 2)`: struct_new %arr, ...), so the element there is that array's element at the same path as it
// is at the constructor, which is the instruction before the store. That element's cell, where it
// is one of the same integer type in another root; else -1 (the element a fresh version).
// Or a store of a whole ARRAY of integers, the load right before it (`x = q`): element `rest`, exactly
// `[k]`, is the element k of the array loaded.
static bool jg_same_int_type(const IrType *a, const IrType *b);   // below
static int32_t jg_copy_cell(JG *g, IrInstr *st, const char *rest, int32_t c) {
    IrValue *v = st->operands[1];
    IrInstr *d = v && v->id >= 0 && v->id < g->nv ? g->def[v->id] : NULL;
    if (d && d->op == IR_LOAD && d->next == st && rest[0] == '[' && v->type && v->type->kind == IRT_ARRAY) {
        IrValue *a = d->n_operands >= 1 ? d->operands[0] : NULL;
        if (!a || a->id < 0 || a->id >= g->nv || g->aroot[a->id] < 0 || g->aroot[a->id] == g->croot[c]) return -1;
        const IrType *at = jg_pointee(g, a->id), *e = v->type->elem;
        if (!at || at->kind != IRT_ARRAY || at->array_len != v->type->array_len) return -1;
        size_t n = strlen(g->apath[a->id]);
        for (int32_t c2 = 0; c2 < g->ncells; c2++)
            if (g->croot[c2] == g->aroot[a->id] && !strncmp(g->cpath[c2], g->apath[a->id], n) && !strcmp(g->cpath[c2] + n, rest))
                return !g->csyn[c2] && !g->csyn[c] && jg_same_int_type(g->cty[c2], e) && jg_same_int_type(g->cty[c], e) ? c2 : -1;
        return -1;
    }
    if (!d || d->op != IR_STRUCT_NEW || d->next != st || rest[0] != '.' || !v->type || v->type->kind != IRT_STRUCT) return -1;
    const char *p = rest; int64_t k = jg_step(&p);
    if (k < 0 || *p != '[' || k >= d->n_operands || k >= v->type->n_fields || !v->type->fields[k] || v->type->fields[k]->kind != IRT_ARRAY) return -1;
    IrValue *a = d->operands[k];
    if (!a || a->id < 0 || a->id >= g->nv || g->aroot[a->id] < 0 || g->aroot[a->id] == g->croot[c]) return -1;
    const IrType *at = jg_pointee(g, a->id);
    if (!at || at->kind != IRT_ARRAY || at->array_len != v->type->fields[k]->array_len) return -1;
    size_t n = strlen(g->apath[a->id]);
    for (int32_t c2 = 0; c2 < g->ncells; c2++)
        if (g->croot[c2] == g->aroot[a->id] && !strncmp(g->cpath[c2], g->apath[a->id], n) && !strcmp(g->cpath[c2] + n, p))
            return jg_is_int(g->cty[c2]) && jg_is_int(g->cty[c]) && jg_lands_exact(g->cty[c2], g->cty[c]) ? c2 : -1;
    return -1;
}
// A store of a STRUCT into a place (`e = c`), at path `rest` below it, fields alone, down to an integer, a bool or a
// slice (its LENGTH is meant): a value that was loaded has there what the place loaded had, and one a constructor
// made what its operand has (`R(q, 1)`; an operand that is the leaf itself is jg_part's). So the cell is a copy of the
// cell at the same path of the place loaded, as it is now: nothing from the load to the store may write. In another
// root, one struct type at the source, in the value and at each place it lands in, and the two cells of one type.
static bool jg_may_write(const IrInstr *i);                       // below
static int32_t jg_copy_field(JG *g, IrInstr *st, const char *rest, int32_t c) {
    IrValue *v = st->operands[1];
    const IrType *to = jg_pointee(g, st->operands[0]->id), *t;
    IrInstr *d;
    for (;; to = t) {
        d = v && v->id >= 0 && v->id < g->nv ? g->def[v->id] : NULL;
        if (!d || !to || to->kind != IRT_STRUCT || !jfw_same_type(v->type, to, 0)) return -1;
        if (d->op == IR_LOAD) break;
        int64_t k = d->op == IR_STRUCT_NEW ? jg_step(&rest) : -1;
        if (k < 0 || k >= d->n_operands || k >= v->type->n_fields) return -1;
        t = v->type->fields[k]; v = d->operands[k];
    }
    IrValue *a = d->n_operands >= 1 ? d->operands[0] : NULL;
    if (!a || a->id < 0 || a->id >= g->nv || g->aroot[a->id] < 0 || g->aroot[a->id] == g->croot[c] ||
        !jfw_same_type(jg_pointee(g, a->id), v->type, 0)) return -1;
    t = v->type;
    for (const char *p = rest; *p; ) {
        int64_t k = t && t->kind == IRT_STRUCT ? jg_step(&p) : -1;
        if (k < 0 || k >= t->n_fields) return -1;
        t = t->fields[k];
    }
    for (IrInstr *i = d->next; i != st; i = i->next) if (!i || jg_may_write(i)) return -1;   // no `st`: another block's load
    size_t n = strlen(g->apath[a->id]);
    for (int32_t c2 = 0; c2 < g->ncells; c2++)
        if (g->croot[c2] == g->aroot[a->id] && !strncmp(g->cpath[c2], g->apath[a->id], n) && !strcmp(g->cpath[c2] + n, rest))
            return jfw_same_type(g->cty[c2], t, 0) && jfw_same_type(g->cty[c], t, 0) ? c2 : -1;
    return -1;
}
// WHAT A CALLEE DOES, asked once per judge run. Five answers: where it writes below parameter k
// (jg_field_writes), whether it may keep it (jg_keeps with an empty stack) or write through a view it
// carries (jfw_through), whether it makes an address of what is none (jfw_makes_view), and the module's
// marks (jty_module). Each is a function of the module's IR, the callee and k ALONE, and nothing changes
// the IR while the judge runs; every generation of every caller asked them again, each time walking the
// callee's whole call tree. judge_module opens the table for its module and closes it when it returns; a
// generation outside a run, or of another module, finds it closed and computes. Built with
// JGEN_CHECK_MEMO, each reused answer is computed again, and at a difference judge_module fails.
typedef struct { const IrFunc *f; int32_t k; uint8_t has, yes; JFieldWrites w; } JgFoot;   // has, yes: a bit per question
enum { JGF_WRITES = 1, JGF_KEEPS = 2, JGF_THROUGH = 4, JGF_MAKES = 8 };
static struct { const IrFunc *mod; JgFoot *e; int32_t n, cap; bool has_typed; JTyped typed; const char *differs; } jg_foot;
static void jgen_foot_close(void) { free(jg_foot.e); memset(&jg_foot, 0, sizeof jg_foot); }
static void jgen_foot_open(const IrFunc *mod) { jgen_foot_close(); jg_foot.mod = mod; }
static JgFoot *jg_foot_at(const JG *g, const IrFunc *f, int k) {   // NULL: not in a run over g's module, or no memory
    if (!g->mod || jg_foot.mod != g->mod || !f) return NULL;
    if (2 * (jg_foot.n + 1) > jg_foot.cap) {                 // open addressing, at most half full
        int32_t nc = jg_foot.cap ? 2 * jg_foot.cap : 64;
        JgFoot *ne = calloc((size_t)nc, sizeof *ne);
        if (!ne) return NULL;
        for (int32_t i = 0; i < jg_foot.cap; i++) {
            if (!jg_foot.e[i].f) continue;
            size_t j = ((uintptr_t)jg_foot.e[i].f / 16 * 31 + (size_t)jg_foot.e[i].k) & (size_t)(nc - 1);
            while (ne[j].f) j = (j + 1) & (size_t)(nc - 1);
            ne[j] = jg_foot.e[i];
        }
        free(jg_foot.e); jg_foot.e = ne; jg_foot.cap = nc;
    }
    size_t j = ((uintptr_t)f / 16 * 31 + (size_t)k) & (size_t)(jg_foot.cap - 1);
    while (jg_foot.e[j].f && (jg_foot.e[j].f != f || jg_foot.e[j].k != k)) j = (j + 1) & (size_t)(jg_foot.cap - 1);
    if (!jg_foot.e[j].f) { jg_foot.e[j].f = f; jg_foot.e[j].k = k; jg_foot.n++; }
    return &jg_foot.e[j];
}
static bool jg_foot_ask(JG *g, IrFunc *f, int k, uint8_t q) {
    return q == JGF_KEEPS ? jg_keeps(g, f, k, NULL, NULL, 0) : q == JGF_THROUGH ? jfw_through(f, g->mod, k, NULL, NULL, 0) : jfw_makes_view(f, g->mod);
}
static bool jg_foot_is(JG *g, IrFunc *f, int k, uint8_t q) {
    JgFoot *e = jg_foot_at(g, f, k);
    if (e && (e->has & q)) {
        bool kept = (e->yes & q) != 0;
#ifdef JGEN_CHECK_MEMO
        if (kept != jg_foot_ask(g, f, k, q)) jg_foot.differs = "what a callee keeps, writes through or makes: a reused answer differs";
#endif
        return kept;
    }
    bool r = jg_foot_ask(g, f, k, q);
    if ((e = jg_foot_at(g, f, k))) { e->has |= q; if (r) e->yes |= q; }   // looked up again: a question may have grown the table
    return r;
}
static bool jg_keeps_at(JG *g, IrFunc *f, int k) { return jg_foot_is(g, f, k, JGF_KEEPS); }
static bool jg_makes_view(JG *g, IrFunc *f) { return jg_foot_is(g, f, 0, JGF_MAKES); }
static bool jg_field_writes_at(JG *g, IrFunc *f, int k, JFieldWrites *w) {
    JgFoot *e = jg_foot_at(g, f, k);
    if (e && (e->has & JGF_WRITES)) {
        *w = e->w;
#ifdef JGEN_CHECK_MEMO
        JFieldWrites c;
        bool same = jg_field_writes(f, g->mod, k, &c) && c.n == w->n;
        for (int q = 0; same && q < c.n; q++) same = !strcmp(c.p[q], w->p[q]);
        if (!same) jg_foot.differs = "where a callee writes: a reused answer differs";
#endif
        return true;
    }
    if (!jg_field_writes(f, g->mod, k, w)) return false;
    if ((e = jg_foot_at(g, f, k))) { e->w = *w; e->has |= JGF_WRITES; }
    return true;
}
static void jg_typed_at(JG *g, JTyped *t) {
    bool in = g->mod && jg_foot.mod == g->mod;
    if (!in || !jg_foot.has_typed) jty_module(g->mod, t);
    if (!in) return;
#ifdef JGEN_CHECK_MEMO
    if (jg_foot.has_typed) { jty_module(g->mod, t); if (t->all != jg_foot.typed.all || memcmp(t->w, jg_foot.typed.w, sizeof t->w)) jg_foot.differs = "the module's marks: a reused answer differs"; }
#endif
    if (!jg_foot.has_typed) { jg_foot.typed = *t; jg_foot.has_typed = true; }
    *t = jg_foot.typed;
}
// What a call to cf writes below an argument at (r, under), its parameter j: the cells on cf's
// per-field footprint (jg_field_writes; the whole place where cf is unknown or the place
// holds a max cell, which every element's write reaches)
static void jg_havoc_arg(JG *g, IrFunc *cf, int j, int32_t r, const char *under) {
    JFieldWrites w;
    bool fw = cf && g->mod && jg_field_writes_at(g, cf, j, &w);
    for (int32_t c = 0; fw && c < g->ncells; c++)
        if (g->croot[c] == r && jg_inside(g->cpath[c], under) && g->csyn[c] && g->coff[c] <= JCOFF_MAXU) fw = false;
    if (!fw) { jg_havoc_root(g, r, under); return; }
    size_t n = strlen(under);
    for (int32_t c = 0; c < g->ncells; c++) {
        if (g->croot[c] != r || !jg_inside(g->cpath[c], under)) continue;
        bool hit = false;
        for (int q = 0; q < w.n && !hit; q++) hit = jg_inside(g->cpath[c] + n, w.p[q]) || jg_inside(w.p[q], g->cpath[c] + n);
        if (hit) jg_eff(g, c, NULL);
    }
}
static bool jg_through(JG *g, IrFunc *cf, int j) { return jg_foot_is(g, cf, j, JGF_THROUGH); }
// The cells instruction `i` may change, into g->eff_*: each with the value a store makes it, or
// NULL for a fresh version (P2.2's frame rule, as above).
static void jg_changes(JG *g, IrInstr *i) {
    g->neff = 0; g->eff_gen++;
    if (i->op == IR_STORE && i->n_operands >= 2 && i->operands[0] && i->operands[0]->id >= 0 && i->operands[0]->id < g->nv) {
        int32_t a = i->operands[0]->id;
        if (g->aroot[a] >= 0) {
            for (int32_t c = 0; c < g->ncells; c++) {
                if (g->croot[c] != g->aroot[a] || !jg_inside(g->cpath[c], g->apath[a])) continue;
                const char *rest = g->cpath[c] + strlen(g->apath[a]);
                IrValue *part = jg_part(g, i->operands[1], rest);
                jg_eff(g, c, part);
                int16_t k = part ? -1 : jg_call_part(g, i->operands[1], rest, g->cty[c]);
                if (k >= 0 && g->eff_stamp[c] == g->eff_gen && g->neff > 0 && g->eff_cell[g->neff - 1] == c) {
                    g->eff_spv[g->neff - 1] = i->operands[1]; g->eff_spart[g->neff - 1] = k;
                }
                int32_t cc = part || k >= 0 ? -1 : jg_copy_cell(g, i, rest, c);
                if (!part && k < 0 && cc < 0) cc = jg_copy_field(g, i, rest, c);
                if (cc >= 0 && g->eff_stamp[c] == g->eff_gen && g->neff > 0 && g->eff_cell[g->neff - 1] == c) g->eff_copy[g->neff - 1] = cc;
            }
            jg_max_touch(g, g->aroot[a], g->apath[a]);            // C.7: an element's store, the max's too
        } else if (g->iroot[a] >= 0) {                        // any element of the array it indexes
            jg_havoc_root(g, g->iroot[a], g->iunsafe[a] ? "" : g->ipath[a]);
        } else jg_havoc_rawable(g);
        return;
    }
    if (i->op == IR_OPAQUE) { if (i->aux.opaque.writes) { jg_havoc_class(g, JR_BORROWED); jg_havoc_rawable(g); } return; }
    if (i->op != IR_CALL) {                                    // known to write nothing, or it may write any cell
        if (!ir_op_writes_nothing(i->op)) jg_havoc_class(g, JR_LOCAL);
        return;
    }
    IrFunc *cf = jg_callee(g, i);
    int first = i->aux.callee ? 0 : 1;                         // an indirect call's op[0] is its callee
    IrParam *pp = cf ? cf->params : NULL;
    bool raw = false, views = false;
    for (int k = first; k < i->n_operands; k++, pp = pp ? pp->next : NULL) {
        IrValue *o = i->operands[k];
        if (!o || o->id < 0 || o->id >= g->nv) continue;
        if (jg_carries_raw(o->type, 0)) raw = true;
        const IrType *pt = pp && pp->value ? pp->value->type : NULL;
        bool readonly = pt && pt->kind == IRT_PTR && !pt->is_raw && !pt->ptr_mut;
        // hole 61: what it writes through a view the argument carries, or by a reference to a place
        // that has no name here (`put(var s[0])`), may be any place a view names
        const IrType *at = o->type;
        bool ref = at && at->kind == IRT_PTR && !at->is_raw;
        if (!views && jfw_carries_view(ref ? at->elem : at, 0)) views = !cf || !g->mod || jg_through(g, cf, k - first);
        if (readonly) continue;
        if (!views && ref && g->aroot[o->id] < 0 && g->iroot[o->id] < 0) {
            JFieldWrites w;
            views = !cf || !g->mod || !jg_field_writes_at(g, cf, k - first, &w) || w.n > 0;
        }
        if (g->aroot[o->id] >= 0) jg_havoc_arg(g, cf, k - first, g->aroot[o->id], g->apath[o->id]);
        else if (g->iroot[o->id] >= 0) jg_havoc_root(g, g->iroot[o->id], g->iunsafe[o->id] ? "" : g->ipath[o->id]);
    }
    if (!cf || (cf->effects & IR_EFFECT_UNMODELLED_WRITE)) jg_havoc_class(g, JR_BORROWED);
    if (!raw) raw = !cf || jg_makes_view(g, cf);         // handed an address as an integer: it writes where a raw one may;
                                                             // a function called by value may be such a one
    jg_havoc_class(g, JR_LEAKED);
    if (raw || views) jg_havoc_rawable(g);
}
// A local FIXED array of 1 to JELEM_MAXN integers, a root (a module table is none, nor a dynamic
// array): each of its elements is a cell, named by an address or not (jg_cells). The cap bounds the
// cells a large array would cost; every reader of element cells caps at JELEM_MAXN itself.
static bool jg_syn_array(JG *g, IrInstr *i) {
    const IrType *t = i->op == IR_ALLOCA ? i->aux.alloca_ty : NULL;
    return t && i->n_operands == 0 && i->result && i->result->id >= 0 && i->result->id < g->nv &&
           g->aroot[i->result->id] == i->result->id && t->kind == IRT_ARRAY && t->array_len >= 1 &&
           t->array_len <= JELEM_MAXN && jg_is_int(t->elem);
}
enum { JELEM_BIG = 1 << 30 };
// ...and a FIELD of a local root that is such an array (`b.arr` of `b = B([1, 2, 3, 4], 2)`): an
// address of it, its root a local slot, its elements cells the same way (jg_cells)
static bool jg_syn_field(JG *g, IrInstr *i) {
    if (i->op != IR_FIELD_PTR || !i->result || i->result->id < 0 || i->result->id >= g->nv) return false;
    int32_t id = i->result->id, r = g->aroot[id];
    if (r < 0 || !g->def[r] || g->def[r]->op != IR_ALLOCA || !g->apath[id] || g->apath[id][0] != '.') return false;
    const IrType *t = jg_pointee(g, id);
    return t && t->kind == IRT_ARRAY && t->array_len >= 1 && t->array_len <= JELEM_MAXN && jg_is_int(t->elem);
}
// For a run-time reading only (vkey, voff): an element cell named by an address, `a[k]` of a fixed
// integer array that is an ALLOCA, k constant. The harness reads it from the array's own address and
// k, as an element no address names (csyn): the address value itself may be made only later in the
// function (`buf[10] = 97` after the loop that fills buf), where a loop's VCs cannot read it.
static bool jg_elem_at(JG *g, int32_t c, int32_t *root, int32_t *k) {
    int32_t r = g->croot[c];
    IrValue *rv = r >= 0 && r < g->nv ? jg_value(g, r) : NULL;
    IrInstr *d = rv && rv->id >= 0 && rv->id < g->nv ? g->def[rv->id] : NULL;
    const IrType *t = d && d->op == IR_ALLOCA && d->n_operands == 0 ? d->aux.alloca_ty : NULL;
    if (!t || t->kind != IRT_ARRAY || !jg_is_int(t->elem) || g->aroot[r] != r || !g->cpath[c]) return false;
    const char *p = g->cpath[c];                               // exactly `[k]`, as jg_cells spells it
    int64_t kk = 0;
    if (*p++ != '[' || *p < '0' || *p > '9') return false;
    while (*p >= '0' && *p <= '9' && kk < JELEM_BIG) kk = kk * 10 + (*p++ - '0');
    if (*p++ != ']' || *p != 0 || kk >= (int64_t)t->array_len) return false;
    *root = r; *k = (int32_t)kk;
    return true;
}
// For a run-time reading only (vkey, vfld, s15): a cell exactly one field below its root, `.k` of a
// parameter's pointee or of a struct slot (an ALLOCA). The harness reads it from the root's address
// with field k appended, as a FIELD_PTR does (interp.h): the field's own address may be made only
// later, or never (a parameter's field at entry).
static bool jg_field_at(JG *g, int32_t c, int32_t *root, int32_t *k) {
    int32_t r = g->croot[c];
    if (r < 0 || r >= g->nv || g->aroot[r] != r || !g->cpath[c]) return false;
    IrInstr *d = g->def[r];
    IrValue *rv = jg_value(g, r);
    const IrType *t = d ? (d->op == IR_ALLOCA && d->n_operands == 0 ? d->aux.alloca_ty : NULL)
                        : (rv && rv->type && rv->type->kind == IRT_PTR && !rv->type->is_raw ? rv->type->elem : NULL);
    if (!t || t->kind != IRT_STRUCT) return false;
    const char *p = g->cpath[c];
    int64_t kk = 0;
    if (*p++ != '.' || *p < '0' || *p > '9') return false;
    while (*p >= '0' && *p <= '9' && kk < JELEM_BIG) kk = kk * 10 + (*p++ - '0');
    if (*p != 0 || kk >= t->n_fields || !jg_is_int(t->fields[kk])) return false;
    *root = r; *k = (int32_t)kk;
    return true;
}
// A `var` struct parameter (a checked mutable pointer to a struct, a root) that some call of the
// function is handed (C.1): its fields are cells even where no address names them.
static bool jg_handed_struct(JG *g, IrValue *v) {
    if (!v || v->id < 0 || v->id >= g->nv || g->aroot[v->id] != v->id || !v->type || v->type->kind != IRT_PTR ||
        v->type->is_raw || !v->type->ptr_mut || !v->type->elem || v->type->elem->kind != IRT_STRUCT) return false;
    for (IrBlock *b = g->f->blocks; b; b = b->next)
        for (IrInstr *i = b->instrs; i; i = i->next)
            if (i->op == IR_CALL)
                for (int k = 0; k < i->n_operands; k++) if (i->operands[k] == v) return true;
    return false;
}
static bool jg_cells(JG *g) {
    IrFunc *f = g->f;
    int32_t nv = g->nv;
    if (!(g->aroot = JG_NEW(g, int32_t, nv)) || !(g->apath = JG_NEW(g, const char *, nv)) ||
        !(g->iroot = JG_NEW(g, int32_t, nv)) || !(g->iunsafe = JG_NEW(g, uint8_t, nv)) || !(g->rclass = JG_NEW(g, uint8_t, nv)) ||
        !(g->ipath = JG_NEW(g, const char *, nv)) || !(g->alen = JG_NEW(g, int32_t, nv)) || !(g->asame = JG_NEW(g, int32_t, nv)))
        return jg_fail(g, "out of memory");
    for (int32_t i = 0; i < nv; i++) {
        g->aroot[i] = g->iroot[i] = g->asame[i] = -1; g->apath[i] = g->ipath[i] = NULL; g->iunsafe[i] = 0; g->rclass[i] = JR_NONE;
        g->alen[i] = 0;
    }
    // roots: checked reference parameters, then fixed local slots
    for (IrParam *p = f->params; p; p = p->next) {
        IrValue *v = p->value;
        if (!v || v->id < 0 || v->id >= nv || !v->type || v->type->kind != IRT_PTR || v->type->is_raw || !v->type->elem) continue;
        g->aroot[v->id] = v->id; g->apath[v->id] = ""; g->rclass[v->id] = JR_LOCAL;
    }
    // a REFERENCE BINDING (`var r = var n`): a local slot whose every use is a load or its one
    // store, of an address. Every load the store dominates is that address: `r = 2` writes n
    IrInstr **one = g->one = JG_NEW(g, IrInstr *, nv);
    int32_t *oneblk = g->oneblk = JG_NEW(g, int32_t, nv), *oneidx = g->oneidx = JG_NEW(g, int32_t, nv);
    if (!one || !oneblk || !oneidx) return jg_fail(g, "out of memory");
    for (int32_t i = 0; i < nv; i++) { one[i] = NULL; oneblk[i] = -1; oneidx[i] = 0; }
    for (int32_t r = 0; r < g->nrpo; r++) {
        int32_t k = 0;
        for (IrInstr *i = g->blk[g->rpo[r]]->instrs; i; i = i->next, k++)
            for (int q = 0; q < i->n_operands; q++) {
                IrValue *o = i->operands[q];
                if (!o || o->id < 0 || o->id >= nv || !g->def[o->id] || g->def[o->id]->op != IR_ALLOCA) continue;
                if (i->op == IR_LOAD && q == 0) continue;
                if (i->op == IR_STORE && q == 0 && oneblk[o->id] == -1) { one[o->id] = i; oneblk[o->id] = g->rpo[r]; oneidx[o->id] = k; continue; }
                oneblk[o->id] = -2; one[o->id] = NULL;         // another use, or a second store
            }
    }
    // addresses, over the RPO (an operand's definition comes first)
    for (int32_t r = 0; r < g->nrpo; r++)
        for (IrInstr *i = g->blk[g->rpo[r]]->instrs; i; i = i->next) {
            if (!i->result || i->result->id < 0 || i->result->id >= nv) continue;
            int32_t id = i->result->id;
            if (i->op == IR_ALLOCA && i->aux.alloca_ty && !i->data && i->n_operands == 0) {
                g->aroot[id] = id; g->apath[id] = ""; g->rclass[id] = JR_LOCAL; continue;
            }
            IrValue *b0 = i->n_operands >= 1 ? i->operands[0] : NULL;
            if (!b0 || b0->id < 0 || b0->id >= nv) continue;
            if (i->op == IR_LOAD && one[b0->id] && one[b0->id]->n_operands >= 2) {
                IrValue *av = one[b0->id]->operands[1];
                int32_t sb = oneblk[b0->id], lb = g->rpo[r], li = 0;
                for (IrInstr *j = g->blk[lb]->instrs; j && j != i; j = j->next) li++;
                bool dom = sb == lb ? oneidx[b0->id] < li : jg_dominates(g, sb, lb);
                if (dom && av && av->id >= 0 && av->id < nv && g->aroot[av->id] >= 0) {
                    g->aroot[id] = g->aroot[av->id]; g->apath[id] = g->apath[av->id]; g->alen[id] = g->alen[av->id];
                    continue;
                }
            }
            // a slice's DATA (interp.h: SLICE_DATA is the pointer its MAKE_SLICE took), the slice made
            // here or loaded from a slot stored once, where that store dominates: the address it took
            if (i->op == IR_SLICE_DATA) {
                IrInstr *ms = g->def[b0->id];
                if (ms && ms->op == IR_LOAD && ms->n_operands >= 1 && ms->operands[0] && ms->operands[0]->id >= 0 &&
                    ms->operands[0]->id < nv && one[ms->operands[0]->id] && one[ms->operands[0]->id]->n_operands >= 2) {
                    int32_t sl = ms->operands[0]->id, sb = oneblk[sl], lb = -1, li = 0;
                    for (int32_t q = 0; q < g->nrpo && lb < 0; q++) {
                        li = 0;
                        for (IrInstr *j = g->blk[g->rpo[q]]->instrs; j; j = j->next, li++) if (j == ms) { lb = g->rpo[q]; break; }
                    }
                    IrValue *sv = one[sl]->operands[1];
                    bool dom = lb >= 0 && (sb == lb ? oneidx[sl] < li : jg_dominates(g, sb, lb));
                    ms = dom && sv && sv->id >= 0 && sv->id < nv ? g->def[sv->id] : NULL;
                }
                IrValue *dp = ms && ms->op == IR_MAKE_SLICE && ms->n_operands >= 1 ? ms->operands[0] : NULL;
                if (dp && dp->id >= 0 && dp->id < nv && g->aroot[dp->id] >= 0) {
                    g->aroot[id] = g->aroot[dp->id]; g->apath[id] = g->apath[dp->id]; g->alen[id] = g->alen[dp->id];
                    g->asame[id] = dp->id;
                }
                continue;
            }
            // an ELEM_PTR from the address of an ELEMENT `[k]` moves along that array (interp.h adds the
            // index to the pointer's last step): by a constant j to `[k + j]` while inside its length;
            // by any other index it is an element address of that array (the path before `[k]`)
            const char *ap = g->aroot[b0->id] >= 0 ? g->apath[b0->id] : NULL, *lk = ap ? strrchr(ap, '[') : NULL;
            char *ke = NULL;
            long long k0 = lk ? strtoll(lk + 1, &ke, 10) : 0;
            if (i->op == IR_ELEM_PTR && lk && ke && ke[0] == ']' && ke[1] == 0 && g->alen[b0->id] > 0) {
                __int128 kj;
                size_t m = (size_t)(lk - ap);
                // a WIDE access (a vector's elem_width elements, h28) is no one cell: it is an element
                // address of the array, whose store havocs every cell
                if (i->n_operands >= 2 && i->aux.elem_width <= 1 && jg_const_of(g, i->operands[1], &kj) && k0 + kj >= 0 && k0 + kj < g->alen[b0->id]) {
                    char buf[48]; int n = snprintf(buf, sizeof buf, "[%lld]", (long long)(k0 + kj));
                    char *pth = JG_NEW(g, char, m + (size_t)n + 1);
                    if (!pth) return jg_fail(g, "out of memory");
                    memcpy(pth, ap, m); memcpy(pth + m, buf, (size_t)n + 1);
                    g->aroot[id] = g->aroot[b0->id]; g->apath[id] = pth; g->alen[id] = g->alen[b0->id];
                } else {
                    char *pth = JG_NEW(g, char, m + 1);
                    if (!pth) return jg_fail(g, "out of memory");
                    memcpy(pth, ap, m); pth[m] = 0;
                    g->iroot[id] = g->aroot[b0->id]; g->ipath[id] = pth; g->iunsafe[id] = i->unchecked;
                }
                continue;
            }
            __int128 kx;
            if ((i->op == IR_FIELD_PTR && g->aroot[b0->id] >= 0) ||
                (i->op == IR_ELEM_PTR && i->aux.elem_width <= 1 && g->aroot[b0->id] >= 0 && jg_elem_const(g, b0->id, i, &kx))) {
                char buf[48]; int n = i->op == IR_FIELD_PTR ? snprintf(buf, sizeof buf, ".%lld", (long long)i->aux.field_idx)
                                                           : snprintf(buf, sizeof buf, "[%lld]", (long long)kx);
                size_t m = strlen(g->apath[b0->id]);
                char *pth = JG_NEW(g, char, m + (size_t)n + 1);
                if (!pth) return jg_fail(g, "out of memory");
                memcpy(pth, g->apath[b0->id], m); memcpy(pth + m, buf, (size_t)n + 1);
                g->aroot[id] = g->aroot[b0->id]; g->apath[id] = pth;
                if (i->op == IR_ELEM_PTR) g->alen[id] = (int32_t)jg_pointee(g, b0->id)->array_len;
            } else if ((i->op == IR_FIELD_PTR || i->op == IR_ELEM_PTR) && (g->aroot[b0->id] >= 0 || g->iroot[b0->id] >= 0)) {
                g->iroot[id] = g->aroot[b0->id] >= 0 ? g->aroot[b0->id] : g->iroot[b0->id];
                g->ipath[id] = g->aroot[b0->id] >= 0 ? g->apath[b0->id] : g->ipath[b0->id];
                g->iunsafe[id] = g->iunsafe[b0->id] || (i->op == IR_ELEM_PTR && i->unchecked);
            }
        }
    // escape classes, from every use of an address inside a root
    for (IrBlock *b = f->blocks; b; b = b->next) {
        if (g->rpoix[b->id] < 0) continue;
        for (IrInstr *i = b->instrs; i; i = i->next)
            for (int k = 0; k < i->n_operands; k++) {
                IrValue *o = i->operands[k];
                if (!o || o->id < 0 || o->id >= nv) continue;
                int32_t r = g->aroot[o->id] >= 0 ? g->aroot[o->id] : g->iroot[o->id];
                if (r < 0) continue;
                if ((i->op == IR_LOAD || i->op == IR_STORE || i->op == IR_FIELD_PTR || i->op == IR_ELEM_PTR) && k == 0) continue;
                // a FACT about a place (definite init, a shape, a borrow's scope, a move): no result,
                // no run-time effect (interp.h, emit_c.h), so its operand hands the address to no one
                if (i->op == IR_INIT || i->op == IR_SHAPE || i->op == IR_BORROW || i->op == IR_BORROW_END || i->op == IR_CONSUME) continue;
                if (i->op == IR_CALL && !(i->aux.callee == NULL && k == 0) &&
                    !(i->result && jg_carries_raw(i->result->type, 0))) {
                    // h38: lent to a parameter the callee may keep or RETURN (jg_keeps) it is LEAKED, so a
                    // store after the call, the caller's or a later callee's, may write it. A SHARED
                    // lend too (hole 61): `s = view(i)` is a slice into i, read through s after a
                    // write to i by name, and written through s where nothing refuses it
                    IrFunc *cf = jg_callee(g, i);
                    int first = i->aux.callee ? 0 : 1;
                    if (cf && !(cf->is_extern && i->result && jfw_carries_view(i->result->type, 0)) &&
                        !jg_keeps_at(g, cf, k - first)) {
                        if (g->rclass[r] < JR_BORROWED) g->rclass[r] = JR_BORROWED;
                        continue;
                    }
                }
                g->rclass[r] = JR_LEAKED;
            }
        IrValue *tc = b->term.cond;
        if (tc && tc->id >= 0 && tc->id < nv) {
            int32_t r = g->aroot[tc->id] >= 0 ? g->aroot[tc->id] : g->iroot[tc->id];
            if (r >= 0) g->rclass[r] = JR_LEAKED;
        }
    }
    // leaf cells: one per (root, path) an attributable address names; and one per element of a
    // local fixed array of at most JELEM_MAXN integers that no address names (read and written only
    // through a variable index): a cell is a location the versions follow, an address or not
    g->ncells = 0;
    int32_t nsyn = 0;
    for (int32_t r = 0; r < g->nrpo; r++)
        for (IrInstr *i = g->blk[g->rpo[r]]->instrs; i; i = i->next)
            if (jg_syn_array(g, i)) nsyn += (int32_t)i->aux.alloca_ty->array_len;
            else if (jg_syn_field(g, i)) nsyn += (int32_t)jg_pointee(g, i->result->id)->array_len;
            else if (jg_big_array(g, i)) nsyn++;                       // C.7: its max cell
    for (IrParam *p = f->params; p; p = p->next)               // ...and the handed fields below, at most
        if (jg_handed_struct(g, p->value)) nsyn += p->value->type->elem->n_fields;
    int32_t ncap = nv + nsyn ? nv + nsyn : 1;
    if (!(g->cellv = JG_NEW(g, IrValue *, ncap)) || !(g->croot = JG_NEW(g, int32_t, ncap)) ||
        !(g->cpath = JG_NEW(g, const char *, ncap)) || !(g->cty = JG_NEW(g, const IrType *, ncap)) ||
        !(g->cname = JG_NEW(g, const char *, ncap)) || !(g->csyn = JG_NEW(g, uint8_t, ncap)) || !(g->coff = JG_NEW(g, int32_t, ncap)))
        return jg_fail(g, "out of memory");
    memset(g->csyn, 0, (size_t)ncap);
    for (int32_t pass = 0; pass < 2; pass++)                    // the parameters, then the RPO
        for (int32_t q = 0; q < (pass ? g->nrpo : 1); q++) {
            int32_t ids[64]; int32_t n = 0;
            if (!pass) { for (IrParam *p = f->params; p && n < 64; p = p->next) if (p->value) ids[n++] = p->value->id; }
            for (IrInstr *i = pass ? g->blk[g->rpo[q]]->instrs : NULL; i; i = i->next) {
                if (!i->result || i->result->id < 0 || i->result->id >= nv || g->aroot[i->result->id] < 0) continue;
                int32_t id = i->result->id;
                const IrType *t = jg_pointee(g, id);
                if (!jg_leaf(t)) continue;
                int32_t c = -1;
                for (int32_t c2 = 0; c2 < g->ncells && c < 0; c2++)
                    if (g->croot[c2] == g->aroot[id] && !strcmp(g->cpath[c2], g->apath[id])) c = c2;
                if (c < 0) {
                    c = g->ncells++;
                    g->cellv[c] = i->result; g->croot[c] = g->aroot[id]; g->cpath[c] = g->apath[id]; g->cty[c] = t;
                    char nm[64]; snprintf(nm, sizeof nm, "%%s%lld%s", (long long)g->aroot[id], g->apath[id]);
                    char *s2 = JG_NEW(g, char, strlen(nm) + 1);
                    if (!s2) return jg_fail(g, "out of memory");
                    strcpy(s2, nm); g->cname[c] = s2;
                }
                g->cell[id] = c;
            }
            for (int32_t k = 0; k < n; k++) {
                int32_t id = ids[k];
                if (id < 0 || id >= nv || g->aroot[id] < 0) continue;
                const IrType *t = jg_pointee(g, id);
                if (!jg_leaf(t)) continue;
                int32_t c = g->ncells++;
                g->cellv[c] = jg_value(g, id); g->croot[c] = id; g->cpath[c] = ""; g->cty[c] = t;
                char nm[32]; snprintf(nm, sizeof nm, "%%s%lld", (long long)id);
                char *s2 = JG_NEW(g, char, strlen(nm) + 1);
                if (!s2) return jg_fail(g, "out of memory");
                strcpy(s2, nm); g->cname[c] = s2;
                g->cell[id] = c;
            }
        }
    // C.1: each integer or slice field of a `var` struct parameter handed to a call, where no address
    // names it: a location the call writes (jg_havoc_root over the root it is handed) and a frame
    // summary's PRE and POST terms name (jb_ret_term looks a part up by root and path). No address:
    // no key, as an element no address names (csyn, coff -1: no element either).
    for (IrParam *p = f->params; p; p = p->next) {
        if (!jg_handed_struct(g, p->value)) continue;
        int32_t id = p->value->id;
        const IrType *st = p->value->type->elem;
        for (int32_t k = 0; k < st->n_fields; k++) {
            const IrType *ft = st->fields[k];
            if (!ft || (!jg_is_int(ft) && ft->kind != IRT_SLICE)) continue;
            char pth[32]; snprintf(pth, sizeof pth, ".%lld", (long long)k);
            bool have = false;
            for (int32_t c2 = 0; c2 < g->ncells && !have; c2++) have = g->croot[c2] == id && !strcmp(g->cpath[c2], pth);
            if (have) continue;
            int32_t c = g->ncells++;
            char *ps = JG_NEW(g, char, strlen(pth) + 1), nm[64];
            snprintf(nm, sizeof nm, "%%s%lld%s", (long long)id, pth);
            char *s2 = JG_NEW(g, char, strlen(nm) + 1);
            if (!ps || !s2) return jg_fail(g, "out of memory");
            strcpy(ps, pth); strcpy(s2, nm);
            g->cellv[c] = p->value; g->croot[c] = id; g->cpath[c] = ps; g->cty[c] = ft; g->cname[c] = s2;
            g->csyn[c] = 1; g->coff[c] = -1;
        }
    }
    for (int32_t r = 0; r < g->nrpo; r++)                       // the elements no address names
        for (IrInstr *i = g->blk[g->rpo[r]]->instrs; i; i = i->next) {
            if (!jg_syn_array(g, i)) continue;
            int32_t id = i->result->id;
            for (int32_t k = 0; k < (int32_t)i->aux.alloca_ty->array_len; k++) {
                char pth[32]; snprintf(pth, sizeof pth, "[%lld]", (long long)k);
                bool have = false;                     // one cell per location: lookups take the first
                for (int32_t c2 = 0; c2 < g->ncells && !have; c2++) have = g->croot[c2] == id && !strcmp(g->cpath[c2], pth);
                if (have) continue;
                int32_t c = g->ncells++;
                char *ps = JG_NEW(g, char, strlen(pth) + 1), nm[64];
                snprintf(nm, sizeof nm, "%%s%lld%s", (long long)id, pth);
                char *s2 = JG_NEW(g, char, strlen(nm) + 1);
                if (!ps || !s2) return jg_fail(g, "out of memory");
                strcpy(ps, pth); strcpy(s2, nm);
                g->cellv[c] = i->result; g->croot[c] = id; g->cpath[c] = ps; g->cty[c] = i->aux.alloca_ty->elem; g->cname[c] = s2;
                g->csyn[c] = 1; g->coff[c] = k;
            }
        }
    for (int32_t r = 0; r < g->nrpo; r++)                       // ...and those of a local's array field
        for (IrInstr *i = g->blk[g->rpo[r]]->instrs; i; i = i->next) {
            if (!jg_syn_field(g, i)) continue;
            int32_t id = i->result->id, root = g->aroot[id];
            const IrType *t = jg_pointee(g, id);
            for (int32_t k = 0; k < (int32_t)t->array_len; k++) {
                char pth[256]; snprintf(pth, sizeof pth, "%s[%lld]", g->apath[id], (long long)k);
                bool have = false;
                for (int32_t c2 = 0; c2 < g->ncells && !have; c2++) have = g->croot[c2] == root && !strcmp(g->cpath[c2], pth);
                if (have) continue;
                int32_t c = g->ncells++;
                char *ps = JG_NEW(g, char, strlen(pth) + 1), nm[300];
                snprintf(nm, sizeof nm, "%%s%lld%s", (long long)root, pth);
                char *s2 = JG_NEW(g, char, strlen(nm) + 1);
                if (!ps || !s2) return jg_fail(g, "out of memory");
                strcpy(ps, pth); strcpy(s2, nm);
                g->cellv[c] = i->result; g->croot[c] = root; g->cpath[c] = ps; g->cty[c] = t->elem; g->cname[c] = s2;
                g->csyn[c] = 1; g->coff[c] = k;                 // the field decays to element 0 (interp.h)
            }
        }
    for (int32_t r = 0; r < g->nrpo; r++)                       // C.7: a large array's max cell
        for (IrInstr *i = g->blk[g->rpo[r]]->instrs; i; i = i->next) {
            if (!jg_big_array(g, i) || jg_max_cell(g, i->result->id) >= 0) continue;
            int32_t id = i->result->id, c = g->ncells++;
            const IrType *et = i->aux.alloca_ty->elem;
            char nm[64]; snprintf(nm, sizeof nm, "%%s%lld[max]", (long long)id);
            char *s2 = JG_NEW(g, char, strlen(nm) + 1);
            if (!s2) return jg_fail(g, "out of memory");
            strcpy(s2, nm);
            g->cellv[c] = i->result; g->croot[c] = id; g->cpath[c] = "[max]"; g->cty[c] = et; g->cname[c] = s2;
            g->csyn[c] = 1; g->coff[c] = et->is_signed ? JCOFF_MAXS : JCOFF_MAXU;
        }
    if (!(g->eff_cell = JG_NEW(g, int32_t, g->ncells ? g->ncells : 1)) || !(g->eff_val = JG_NEW(g, IrValue *, g->ncells ? g->ncells : 1)) ||
        !(g->eff_stamp = JG_NEW(g, int32_t, g->ncells ? g->ncells : 1)) ||
        !(g->eff_spv = JG_NEW(g, IrValue *, g->ncells ? g->ncells : 1)) || !(g->eff_spart = JG_NEW(g, int16_t, g->ncells ? g->ncells : 1)) ||
        !(g->eff_copy = JG_NEW(g, int32_t, g->ncells ? g->ncells : 1)))
        return jg_fail(g, "out of memory");
    for (int32_t c = 0; c < g->ncells; c++) g->eff_stamp[c] = 0;
    g->eff_gen = 0;
    // natural loops: a back edge t -> h, h dominating t; the loop is h and every block reaching t
    // without passing h
    size_t lsz = (size_t)g->nb * (size_t)g->nb, wsz = (size_t)g->nb * (size_t)(g->ncells ? g->ncells : 1);
    if (!(g->inloop = JG_NEW(g, uint8_t, lsz)) || !(g->writes = JG_NEW(g, uint8_t, wsz))) return jg_fail(g, "out of memory");
    memset(g->inloop, 0, lsz); memset(g->writes, 0, wsz);
    int32_t *wl = JG_NEW(g, int32_t, g->nb);
    if (!wl) return jg_fail(g, "out of memory");
    for (int32_t r = 0; r < g->nrpo; r++) {
        IrBlock *t = g->blk[g->rpo[r]], *s[66]; int ns = jg_succ(t, s);
        for (int k = 0; k < ns; k++) {
            if (!s[k] || !jg_dominates(g, s[k]->id, t->id)) continue;
            int32_t h = s[k]->id; uint8_t *L = g->inloop + (size_t)h * (size_t)g->nb;
            L[h] = 1;
            int32_t n = 0;
            if (!L[t->id]) { L[t->id] = 1; wl[n++] = t->id; }
            while (n) {
                IrBlock *x = g->blk[wl[--n]];
                for (IrEdge *e = x->preds; e; e = e->next)
                    if (g->rpoix[e->block->id] >= 0 && !L[e->block->id]) { L[e->block->id] = 1; wl[n++] = e->block->id; }
            }
        }
    }
    // the loop cut (D1 A2): a header versions afresh a cell its loop may change, by a store or a
    // havoc point: the same jg_changes the versions below are made from
    for (int32_t h = 0; h < g->nb; h++) {
        uint8_t *L = g->inloop + (size_t)h * (size_t)g->nb;
        if (!L[h]) continue;
        for (int32_t x = 0; x < g->nb; x++) {
            if (!L[x] || !g->blk[x]) continue;
            for (IrInstr *i = g->blk[x]->instrs; i; i = i->next) {
                jg_changes(g, i);
                for (int32_t e = 0; e < g->neff; e++) g->writes[(size_t)h * (size_t)g->ncells + (size_t)g->eff_cell[e]] = 1;
            }
        }
    }
    // versions, forward over the RPO: a join's predecessors that are not back edges come first
    g->cver = 16; g->nver = 0;
    if (!(g->ver = JG_NEW(g, JVer, g->cver))) return jg_fail(g, "out of memory");
    size_t ssz = (size_t)g->nb * (size_t)(g->ncells ? g->ncells : 1);
    int32_t *out = JG_NEW(g, int32_t, ssz);
    if (!(g->instate = JG_NEW(g, int32_t, ssz)) || !out) return jg_fail(g, "out of memory");
    g->outstate = out;
    for (size_t i = 0; i < ssz; i++) { g->instate[i] = -1; out[i] = -1; }
    for (int32_t r = 0; r < g->nrpo; r++) {
        IrBlock *b = g->blk[g->rpo[r]];
        int32_t *in = g->instate + (size_t)b->id * (size_t)g->ncells;
        uint8_t *L = g->inloop + (size_t)b->id * (size_t)g->nb;
        bool header = L[b->id];
        for (int32_t c = 0; c < g->ncells; c++) {
            if (b == g->f->entry) {
                if (!jg_pushver(g, JV_ENTRY, c, b->id, -1, NULL)) return false;
                in[c] = g->nver - 1; continue;
            }
            if (header && g->writes[(size_t)b->id * (size_t)g->ncells + (size_t)c]) {
                if (!jg_pushver(g, JV_HEAD, c, b->id, -1, NULL)) return false;
                in[c] = g->nver - 1; continue;
            }
            int32_t v = -2;                                  // -2: no predecessor seen yet
            for (IrEdge *e = b->preds; e; e = e->next) {
                int32_t p = e->block->id;
                if (g->rpoix[p] < 0) continue;
                if (g->rpoix[p] >= r) continue;              // a back edge: the cut decided above
                int32_t pv = out[(size_t)p * (size_t)g->ncells + (size_t)c];
                v = v == -2 ? pv : (v == pv ? v : -1);
            }
            if (v < 0) {
                if (!jg_pushver(g, JV_JOIN, c, b->id, -1, NULL)) return false;
                v = g->nver - 1;
            }
            in[c] = v;
        }
        int32_t *o = out + (size_t)b->id * (size_t)g->ncells;
        for (int32_t c = 0; c < g->ncells; c++) o[c] = in[c];
        int32_t k = 0;
        for (IrInstr *i = b->instrs; i; i = i->next, k++) {
            IrValue *a = i->n_operands >= 1 ? i->operands[0] : NULL;
            if (i->op == IR_LOAD && i->result && a && a->id >= 0 && a->id < g->nv && g->cell[a->id] >= 0) {
                g->loadver[i->result->id] = o[g->cell[a->id]];
                continue;
            }
            if (i->op == IR_LOAD && i->result && a && a->id >= 0 && a->id < g->nv && g->iroot[a->id] >= 0 && jg_is_int(i->result->type)) {
                JELoad *el = jg_elem_load(g, a, o, i->ghost);
                if (el && !g->eload) {
                    if (!(g->eload = JG_NEW(g, JELoad *, g->nv))) return jg_fail(g, "out of memory");
                    for (int32_t v = 0; v < g->nv; v++) g->eload[v] = NULL;
                }
                if (el) g->eload[i->result->id] = el;
                int32_t mc = el ? -1 : jg_max_cell(g, g->iroot[a->id]);   // C.7: the max cell's version then
                if (mc >= 0 && jg_max_addr(g, a, mc)) {
                    if (!g->mload) {
                        if (!(g->mload = JG_NEW(g, int32_t, g->nv))) return jg_fail(g, "out of memory");
                        for (int32_t v = 0; v < g->nv; v++) g->mload[v] = -1;
                    }
                    g->mload[i->result->id] = o[mc];
                }
                continue;                                      // a load changes nothing
            }
            jg_changes(g, i);
            int32_t ecell[JELEM_MAXN], en = i->op == IR_STORE ? jg_elem_store(g, i, ecell) : 0;
            for (int32_t e = 0; e < g->neff; e++) {
                int32_t c = g->eff_cell[e], prev = o[c];
                if (!jg_pushver(g, g->eff_val[e] ? JV_STORE : JV_HAVOC, c, b->id, k, g->eff_val[e])) return false;
                o[c] = g->nver - 1;
                if (!g->eff_val[e] && i->op == IR_CALL) g->ver[o[c]].hprev = prev;   // a frame summary's pre (s15)
                if (!g->eff_val[e] && g->eff_spv[e]) { g->ver[o[c]].spv = g->eff_spv[e]; g->ver[o[c]].spart = g->eff_spart[e]; }
                if (!g->eff_val[e] && g->eff_copy[e] >= 0) g->ver[o[c]].copy = o[g->eff_copy[e]];   // another root: as before i
                for (int32_t q = 0; q < en && !g->eff_val[e]; q++)
                    if (ecell[q] == c) { g->ver[o[c]].es = i; g->ver[o[c]].ek = q; g->ver[o[c]].eprev = prev; }
                if (!g->eff_val[e] && g->csyn[c] && g->coff[c] <= JCOFF_MAXU && jg_max_store(g, i, c)) {   // C.7
                    g->ver[o[c]].es = i; g->ver[o[c]].ek = JEK_MAX; g->ver[o[c]].eprev = prev;
                }
            }
        }
    }
    return true;
}

// ── one VC ─────────────────────────────────────────────────────────────────────────────────
typedef struct { int32_t var; __int128 c; } JLT;
// A guarded claim's `not when | sums` at a call inside a join's disjunct (jb_split): the disjunct is
// stated once with `not when` and once with the sums. One per call and `when`.
enum { JSPLIT_MAX = 3, JSPLIT_MAXC = 4 };
static bool jg_force_split;                // JudgeGen.split: splits in every VC and path (else allrel's only)
typedef struct { int32_t code; int32_t gi[JSPLIT_MAXC]; JCons nw, cc[JSPLIT_MAXC]; int32_t ncc; } JSplit;
typedef struct {
    JG *g; int32_t blk, idx;                 // the obligation's point
    int32_t *vval, *vver, *vlen, *vlenv;     // var of a value, a version, a slice's length, a version's; -1 none
    const char **names; int32_t nvars, cvars;
    int32_t *kind, *key;                     // per var: 0 value, 1 version, 2 length, 3 fresh, 5 a struct
                                             // value's field (key: its g->parts index), 4 a slice
                                             // cell version's length; its key
    const IrType **vtype;                    // per var: the type it is read with
    const JRecipe **vrec;                    // per var: a fresh variable's recipe, else NULL
    int32_t *queue, qh, qt;                  // vars whose facts are still to be stated
    JHyp *hyps; int32_t nhyps, chyps;
    int32_t self;                            // the value whose own range is the goal's, or -1
    int32_t narrowv;                         // the value a narrowing goal bounds (jgk_narrow), or -1
    // R7, a join's disjunct being built: its join block (-1: facts are VC-wide), its conjuncts, and
    // per var the disjunct it was last described in. A value or version whose definition does not
    // dominate the join is LOCAL to a path: on another path it is stale, so its facts may only be
    // stated inside this disjunct, never as hypotheses of their own.
    int32_t jS; JCons *sink; int32_t nsink, csink; int32_t *dsc; int32_t dgen;
    JSplit *spl; int32_t nspl;               // the current disjunct's splits (jb_split)
    int32_t *gsd, ngsd, cgsd;                // VC-wide: the (guarded claim, call) pairs stated, two a pair
    int32_t *gwh, ngw, cgw;                  // VC-wide: each group's call, first claim and hypothesis, three
    int32_t to;                              // a claim's obligation: the edge's target block; else -1
    int32_t *jhyp, *jblk, **jpred; int32_t njr, cjr;
    bool allrel;                   // a goal of no variable that is false: every dominating fact is about it   // R7 hypotheses: index, join, disjuncts' predecessors
    bool ltr;                      // jb_rel looks through an integer's exact store (a dominating guard's test only)
    int32_t *cst;                            // per claim: -2 unstated, -1 VC-wide, else its disjunct
    int32_t *gst;                            // per guarded claim: the call it is stated at VC-wide, or -2
    const int32_t *wid, *wk; int32_t nw;     // the current disjunct's path: each wrapping op's case k (s5)
    bool fail;
    int32_t serial;                          // the maps are this builder's while g->bserial is its own (jb_finish)
} JB;

static char *jb_str(JB *B, const char *fmt, long long a, long long b2, long long c3) {
    char tmp[96]; int n = snprintf(tmp, sizeof tmp, fmt, a, b2, c3);
    char *s = JG_NEW(B->g, char, (n > 0 ? n : 0) + 1);
    if (!s) { B->fail = true; return NULL; }
    memcpy(s, tmp, (size_t)(n > 0 ? n : 0) + 1); return s;
}
static int32_t jb_newvar(JB *B, const char *name, int32_t kind, int32_t key, const IrType *ty) {
    if (!name) { B->fail = true; return 0; }
    if (B->nvars == B->cvars) {
        int32_t nc = B->cvars ? B->cvars * 2 : 16;
        const char **nn = JG_NEW(B->g, const char *, nc); int32_t *nk = JG_NEW(B->g, int32_t, nc), *ny = JG_NEW(B->g, int32_t, nc);
        int32_t *nq = JG_NEW(B->g, int32_t, nc); const IrType **nt = JG_NEW(B->g, const IrType *, nc);
        const JRecipe **nr = JG_NEW(B->g, const JRecipe *, nc);
        int32_t *nd = JG_NEW(B->g, int32_t, nc);
        if (!nn || !nk || !ny || !nq || !nt || !nr || !nd) { B->fail = true; return 0; }
        if (B->nvars) memcpy(nd, B->dsc, sizeof *nd * (size_t)B->nvars);
        B->dsc = nd;
        if (B->nvars) {
            memcpy(nn, B->names, sizeof *nn * (size_t)B->nvars); memcpy(nk, B->kind, sizeof *nk * (size_t)B->nvars);
            memcpy(ny, B->key, sizeof *ny * (size_t)B->nvars); memcpy(nq, B->queue, sizeof *nq * (size_t)B->qt);
            memcpy(nt, B->vtype, sizeof *nt * (size_t)B->nvars); memcpy(nr, B->vrec, sizeof *nr * (size_t)B->nvars);
        }
        B->names = nn; B->kind = nk; B->key = ny; B->queue = nq; B->vtype = nt; B->vrec = nr; B->cvars = nc;
    }
    B->names[B->nvars] = name; B->kind[B->nvars] = kind; B->key[B->nvars] = key; B->vtype[B->nvars] = ty;
    B->vrec[B->nvars] = NULL; B->dsc[B->nvars] = 0;
    B->queue[B->qt++] = B->nvars;
    return B->nvars++;
}
static void jb_state(JB *B, int32_t x);
// Does block `blk` (where a value or version is made) dominate the join being described?
static bool jb_global_at(JB *B, int32_t blk) { return B->jS < 0 || jg_dominates(B->g, blk < 0 ? B->g->f->entry->id : blk, B->jS); }
// A local variable: made without queueing, and described into the current disjunct once.
static int32_t jb_local(JB *B, int32_t x, bool fresh) {
    if (fresh) B->qt--;                                        // jb_newvar queued it: locals are not VC-wide
    if (!B->dsc || B->dsc[x] == B->dgen) return x;
    B->dsc[x] = B->dgen;
    jb_state(B, x);
    return x;
}
static const char *jb_ver_name(JB *B, const JVer *v, const char *cn) {
    char nm[96];
    if (v->kind == JV_ENTRY)      snprintf(nm, sizeof nm, "%s@entry", cn);
    else if (v->kind == JV_STORE) snprintf(nm, sizeof nm, "%s@bb%lld.%lld", cn, (long long)v->blk, (long long)v->idx);
    else if (v->kind == JV_JOIN)  snprintf(nm, sizeof nm, "%s@join.bb%lld", cn, (long long)v->blk);
    else if (v->kind == JV_HEAD)  snprintf(nm, sizeof nm, "%s@head.bb%lld", cn, (long long)v->blk);
    else                          snprintf(nm, sizeof nm, "%s@havoc.bb%lld.%lld", cn, (long long)v->blk, (long long)v->idx);
    char *n = JG_NEW(B->g, char, strlen(nm) + 1);
    if (n) strcpy(n, nm); else B->fail = true;
    return n;
}
static int32_t jb_ver(JB *B, int32_t ver) {
    JVer *v = &B->g->ver[ver]; const char *cn = B->g->cname[v->cell];
    bool local = !jb_global_at(B, v->kind == JV_ENTRY ? -1 : v->blk);
    if (B->vver[ver] >= 0) return local ? jb_local(B, B->vver[ver], false) : B->vver[ver];
    const char *n = B->g->vername[ver];
    if (!n) n = B->g->vername[ver] = jb_ver_name(B, v, cn);
    B->vver[ver] = jb_newvar(B, n, 1, ver, v->slot);
    return local ? jb_local(B, B->vver[ver], true) : B->vver[ver];
}
// The variable a value is, at the point: a load of a cell is the version it read.
static int32_t jb_val(JB *B, IrValue *v) {
    if (!v || v->id < 0 || v->id >= B->g->nv) { B->fail = true; return 0; }
    if (B->g->loadver[v->id] >= 0) return jb_ver(B, B->g->loadver[v->id]);
    bool local = !jb_global_at(B, B->g->defblk[v->id]);
    if (B->vval[v->id] >= 0) return local ? jb_local(B, B->vval[v->id], false) : B->vval[v->id];
    const char *n = B->g->valname[v->id];
    if (!n) n = B->g->valname[v->id] = jb_str(B, "%%v%lld", v->id, 0, 0);
    B->vval[v->id] = jb_newvar(B, n, 0, v->id, v->type);
    return local ? jb_local(B, B->vval[v->id], true) : B->vval[v->id];
}
// The length of a slice cell's version `ver`. It names the version too, so a join's or a header's
// claims, those about its length among them, are stated wherever the length is (jb_state).
static int32_t jb_verlen(JB *B, int32_t ver) {
    JVer *v = &B->g->ver[ver];
    bool vl = !jb_global_at(B, v->kind == JV_ENTRY ? -1 : v->blk);
    if (B->vlenv[ver] >= 0) return vl ? jb_local(B, B->vlenv[ver], false) : B->vlenv[ver];
    int32_t vv = jb_ver(B, ver);                             // its name, and its own facts
    if (B->fail) return 0;
    char nm[128]; snprintf(nm, sizeof nm, "len(%s)", B->names[vv]);
    char *n = JG_NEW(B->g, char, strlen(nm) + 1);
    if (n) strcpy(n, nm); else { B->fail = true; return 0; }
    B->vlenv[ver] = jb_newvar(B, n, 4, ver, NULL);
    return vl ? jb_local(B, B->vlenv[ver], true) : B->vlenv[ver];
}
static int32_t jb_len(JB *B, IrValue *s);
// The length of a slice cell at version `ver`, named as a load of it names it (jb_len): a STORE
// version is the slice stored, length and all, so the guard's `s.len` and a claim's term about the
// same cell are one variable.
static int32_t jb_cell_len(JB *B, int32_t ver) {
    JVer *v = &B->g->ver[ver];
    if (v->kind == JV_STORE && v->stored && v->stored->type && v->stored->type->kind == IRT_SLICE) return jb_len(B, v->stored);
    return jb_verlen(B, ver);
}
static int32_t jb_len(JB *B, IrValue *s) {
    if (!s || s->id < 0 || s->id >= B->g->nv) { B->fail = true; return 0; }
    // a load of a slice cell's STORE version is the slice stored, length and all; the store and
    // that slice's definition dominate the load, hence the point
    for (int hop = 0; hop < 64 && B->g->loadver[s->id] >= 0; hop++) {
        JVer *v = &B->g->ver[B->g->loadver[s->id]];
        if (v->kind != JV_STORE || !v->stored || !v->stored->type || v->stored->type->kind != IRT_SLICE) break;
        s = v->stored;
        if (s->id < 0 || s->id >= B->g->nv) { B->fail = true; return 0; }
    }
    // a load of a slice cell's other version: every load of that version has its length
    if (B->g->loadver[s->id] >= 0) return jb_verlen(B, B->g->loadver[s->id]);
    bool local = !jb_global_at(B, B->g->defblk[s->id]);
    if (B->vlen[s->id] >= 0) return local ? jb_local(B, B->vlen[s->id], false) : B->vlen[s->id];
    B->vlen[s->id] = jb_newvar(B, jb_str(B, "len(%%v%lld)", s->id, 0, 0), 2, s->id, NULL);
    return local ? jb_local(B, B->vlen[s->id], true) : B->vlen[s->id];
}
// Field k (an integer) of the struct value s, `%vN.k` (s15): a constructor's operand, or a call's
// returned field, which only the callee's return claims (ret.k) describe. Its index in g->parts
// keys it; one variable per part per VC.
static int32_t jb_part(JB *B, IrValue *s, int32_t k) {
    JG *g = B->g;
    if (!s || s->id < 0 || s->id >= g->nv || !s->type || s->type->kind != IRT_STRUCT || k < 0 || k >= s->type->n_fields ||
        !jg_is_int(s->type->fields[k])) { B->fail = true; return 0; }
    int32_t p = -1;
    for (int32_t q = 0; q < g->nparts && p < 0; q++) if (g->partv[q] == s && g->partk[q] == k) p = q;
    if (p < 0) {
        if (g->nparts == g->cparts) {
            int32_t nc = g->cparts ? g->cparts * 2 : 8;
            IrValue **nv2 = JG_NEW(g, IrValue *, nc); int16_t *nk = JG_NEW(g, int16_t, nc);
            if (!nv2 || !nk) { B->fail = true; return 0; }
            if (g->nparts) { memcpy(nv2, g->partv, sizeof *nv2 * (size_t)g->nparts); memcpy(nk, g->partk, sizeof *nk * (size_t)g->nparts); }
            g->partv = nv2; g->partk = nk; g->cparts = nc;
        }
        p = g->nparts++; g->partv[p] = s; g->partk[p] = (int16_t)k;
    }
    bool local = !jb_global_at(B, g->defblk[s->id]);
    for (int32_t x = 0; x < B->nvars; x++)
        if (B->kind[x] == 5 && B->key[x] == p) return local ? jb_local(B, x, false) : x;
    int32_t x = jb_newvar(B, jb_str(B, "%%v%lld.%lld", s->id, k, 0), 5, p, s->type->fields[k]);
    return local ? jb_local(B, x, true) : x;
}
// A constraint from terms: sorted by var (declaration order), merged, zero terms dropped. The
// sort is IN PLACE: the caller's t is reordered, so a reused t needs each .var set with its .c.
static bool jb_cons(JB *B, JLT *t, int n, JOp op, __int128 rhs, JCons *c) {
    for (int i = 1; i < n; i++) for (int j = i; j > 0 && t[j - 1].var > t[j].var; j--) { JLT x = t[j]; t[j] = t[j - 1]; t[j - 1] = x; }
    int m = 0;
    for (int i = 0; i < n; i++) {
        if (m && t[m - 1].var == t[i].var) t[m - 1].c += t[i].c; else t[m++] = t[i];
        if (m && t[m - 1].c == 0) m--;
    }
    memset(c, 0, sizeof *c);
    c->op = op; jg_int(&c->rhs, rhs); c->nt = m;
    if (m && !(c->t = JG_NEW(B->g, JTerm, m))) { B->fail = true; return false; }
    for (int i = 0; i < m; i++) { c->t[i].var = t[i].var; jg_int(&c->t[i].coef, t[i].c); }
    return true;
}
static JHyp *jb_hyp(JB *B, const char *origin) {
    if (!origin) { B->fail = true; return NULL; }
    if (B->nhyps == B->chyps) {
        int32_t nc = B->chyps ? B->chyps * 2 : 16;
        JHyp *nh = JG_NEW(B->g, JHyp, nc);
        if (!nh) { B->fail = true; return NULL; }
        if (B->nhyps) memcpy(nh, B->hyps, sizeof *nh * (size_t)B->nhyps);
        B->hyps = nh; B->chyps = nc;
    }
    JHyp *h = &B->hyps[B->nhyps++]; memset(h, 0, sizeof *h); h->origin = origin;
    return h;
}
static void jb_atom(JB *B, const char *origin, JLT *t, int n, JOp op, __int128 rhs) {
    if (B->jS >= 0) {                                          // a conjunct of the current disjunct
        if (B->nsink == B->csink) {
            int32_t nc = B->csink ? B->csink * 2 : 8;
            JCons *ns = JG_NEW(B->g, JCons, nc);
            if (!ns) { B->fail = true; return; }
            if (B->nsink) memcpy(ns, B->sink, sizeof *ns * (size_t)B->nsink);
            B->sink = ns; B->csink = nc;
        }
        jb_cons(B, t, n, op, rhs, &B->sink[B->nsink++]);
        return;
    }
    JHyp *h = jb_hyp(B, origin);
    if (h) jb_cons(B, t, n, op, rhs, &h->cons);
}
// lo <= x <= hi (two hypotheses), and x != ne as a disjunction
static void jb_range(JB *B, int32_t x, const JRange *r, const char *origin) {
    JLT t[1];
    t[0].var = x; t[0].c = -1; jb_atom(B, origin, t, 1, J_LE, -r->lo);
    t[0].var = x; t[0].c = 1;  jb_atom(B, origin, t, 1, J_LE, r->hi);
    if (r->has_ne && B->jS < 0) {                              // a disjunct cannot hold a disjunction
        JHyp *h = jb_hyp(B, origin);
        if (!h) return;
        h->disj = true; h->ndis = 2;
        if (!(h->dis = JG_NEW(B->g, JConj, 2))) { B->fail = true; return; }
        for (int d = 0; d < 2; d++) {
            if (!(h->dis[d].c = JG_NEW(B->g, JCons, 1))) { B->fail = true; return; }
            h->dis[d].nc = 1;
            t[0].var = x; t[0].c = d == 0 ? 1 : -1;
            jb_cons(B, t, 1, J_LE, d == 0 ? (__int128)r->ne - 1 : -(__int128)r->ne - 1, &h->dis[d].c[0]);
        }
    }
}
// or { c[0, n0) | c[n0, n0 + n1) }, each a conjunction; nothing inside a disjunct (it cannot
// hold a disjunction)
static void jb_or2(JB *B, const char *origin, const JCons *c, int n0, int n1) {
    if (B->jS >= 0) return;
    JHyp *h = jb_hyp(B, origin);
    if (!h) return;
    h->disj = true; h->ndis = 2;
    if (!(h->dis = JG_NEW(B->g, JConj, 2))) { B->fail = true; return; }
    for (int d = 0; d < 2; d++) {
        int n = d == 0 ? n0 : n1;
        if (!(h->dis[d].c = JG_NEW(B->g, JCons, n))) { B->fail = true; return; }
        h->dis[d].nc = n;
        memcpy(h->dis[d].c, c + (d == 0 ? 0 : n0), sizeof *c * (size_t)n);
    }
}
// or { c[0] | c[1] | … | c[n - 1] }, n >= 2, each disjunct one constraint; nothing inside a disjunct
static void jb_orn(JB *B, const char *origin, const JCons *c, int n) {
    if (B->jS >= 0) return;
    JHyp *h = jb_hyp(B, origin);
    if (!h) return;
    h->disj = true; h->ndis = n;
    if (!(h->dis = JG_NEW(B->g, JConj, n))) { B->fail = true; return; }
    for (int d = 0; d < n; d++) {
        if (!(h->dis[d].c = JG_NEW(B->g, JCons, 1))) { B->fail = true; return; }
        h->dis[d].nc = 1; h->dis[d].c[0] = c[d];
    }
}
static void jb_type(JB *B, int32_t x, const IrType *ty, const char *what, long long id) {
    JRange r; char tn[64];
    if (!jg_range(ty, &r)) return;
    jg_type_name(ty, tn, sizeof tn);
    char o[160];
    if (id < 0) snprintf(o, sizeof o, "type %s %s", what, tn);            // a cell, by its name
    else snprintf(o, sizeof o, "type %s%lld %s", what, id, tn);
    char *os = JG_NEW(B->g, char, strlen(o) + 1);
    if (!os) { B->fail = true; return; }
    strcpy(os, o);
    jb_range(B, x, &r, os);
}
// x = sum of terms + k (an exact definition), as one equality: x - terms = k
static void jb_defk(JB *B, int32_t x, JLT *t, int n, __int128 k, const char *origin) {
    JLT u[4]; int m = 0;
    u[m].var = x; u[m].c = 1; m++;
    for (int i = 0; i < n && m < 4; i++) { u[m] = t[i]; u[m].c = -t[i].c; m++; }
    jb_atom(B, origin, u, m, J_EQ, k);
}
static void jb_def(JB *B, int32_t x, JLT *t, int n, const char *origin) { jb_defk(B, x, t, n, 0, origin); }

// Does a STORE keep the value it stores? When its landing is exact (jg_lands_exact): the landing
// obligation at the store (jg_land) licenses it, owed inside `unsafe` too (I.69).
static bool jg_store_exact(const JVer *v) {
    return v->stored && v->slot && jg_lands_exact(v->stored->type, v->slot);
}

// A fresh variable `<what>.%v<id>` whose value is (t[0..n) + 0) / den. It is stated nothing about
// by itself; the row that makes it states its facts. Not queued: it has no definition to state.
static int32_t jb_fresh(JB *B, const char *what, int32_t id, const JLT *t, int n, __int128 den) {
    char nm[48]; snprintf(nm, sizeof nm, "%s.%%v%d", what, id);
    char *s = JG_NEW(B->g, char, strlen(nm) + 1);
    JRecipe *r = JG_NEW(B->g, JRecipe, 1);
    if (!s || !r) { B->fail = true; return 0; }
    strcpy(s, nm);
    r->n = n; r->den = den; r->fval = -1; r->mm = 0; r->mmf = NULL; r->fdiv = false; r->prod = false; r->pop = false;
    r->pmax = false; r->pmH = r->pmarr = r->pmk = -1;
    for (int i = 0; i < n; i++) { r->var[i] = t[i].var; r->coef[i] = t[i].c; }
    int32_t x = jb_newvar(B, s, 3, id, NULL);
    B->qt--;                                                   // nothing to state for it
    B->vrec[x] = r;
    return x;
}
// x = c*q + m, with m's range following x's sign (C's division truncates toward zero) or, when
// `floor`, always in [0, |c| - 1]: the one shape behind DIV, REM and the shifts by a constant.
// `xv` and `qv` are variables; m is `mv`. `xuns`: x is unsigned, so its sign is known.
static void jb_divmod(JB *B, int32_t xv, int32_t qv, int32_t mv, __int128 c, bool xuns, bool floor_, const char *origin) {
    JLT t[3];
    t[0].var = xv; t[0].c = 1; t[1].var = qv; t[1].c = -c; t[2].var = mv; t[2].c = -1;
    jb_atom(B, origin, t, 3, J_EQ, 0);                         // x - c*q - m = 0
    __int128 ac = c < 0 ? -c : c;
    if (xuns || floor_) {
        t[0].var = mv; t[0].c = -1; jb_atom(B, origin, t, 1, J_LE, 0);
        t[0].var = mv; t[0].c = 1;  jb_atom(B, origin, t, 1, J_LE, ac - 1);
        return;
    }
    if (B->jS >= 0) return;                                    // the sign cases are a disjunction
    JHyp *h = jb_hyp(B, origin);                               // x >= 0, 0 <= m <= |c|-1  |  x <= -1, -(|c|-1) <= m <= 0
    if (!h) return;
    h->disj = true; h->ndis = 2;
    if (!(h->dis = JG_NEW(B->g, JConj, 2))) { B->fail = true; return; }
    for (int d = 0; d < 2; d++) {
        if (!(h->dis[d].c = JG_NEW(B->g, JCons, 3))) { B->fail = true; return; }
        h->dis[d].nc = 3;
        JLT u[1];
        u[0].var = xv; u[0].c = d == 0 ? -1 : 1; jb_cons(B, u, 1, J_LE, d == 0 ? 0 : -1, &h->dis[d].c[0]);
        u[0].var = mv; u[0].c = -1; jb_cons(B, u, 1, J_LE, d == 0 ? 0 : ac - 1, &h->dis[d].c[1]);
        u[0].var = mv; u[0].c = 1;  jb_cons(B, u, 1, J_LE, d == 0 ? ac - 1 : 0, &h->dis[d].c[2]);
    }
}
// A constant operand: a CONST read by its type, or a signed NEG of one under CHECK (`x / -4`
// lowers its divisor as `neg 4`), which is -c wherever its own obligation held, as NEG's row says;
// or a CAST of a constant operand into an integer type whose bits hold its value (`2 *? y` widens
// both operands to i64 and multiplies there: cast(2) * cast(y)), which is that value under every
// mode a cast has. The type's refinement is not read: it is not what a cast computes. Four casts
// deep at most (an IR whose cast reads itself must not recurse for ever).
static bool jg_const_at(JG *g, IrValue *v, __int128 *c, int depth) {
    IrInstr *d = v && v->id >= 0 && v->id < g->nv ? g->def[v->id] : NULL;
    if (d && d->result && jg_is_zint(d->result->type)) {        // a ZINT constant: aux.imm, no width;
        if (d->op == IR_CONST) { *c = (__int128)d->aux.imm; return true; }   // past int64, a real
        if (d->op == IR_CAST && d->aux.cast_kind == IR_CAST_EXACT && d->n_operands >= 1 && depth < 4)   // u64
            return jg_const_at(g, d->operands[0], c, depth + 1);   // constant cast EXACT: its value
        return false;
    }
    if (d && d->op == IR_CAST && d->n_operands >= 1 && d->result && d->result->type &&
        d->result->type->kind == IRT_INT && d->result->type->bits >= 1 && d->result->type->bits <= 64) {
        const IrType *t = d->result->type; __int128 x;           // the source's kind: its own case decides
        if (depth >= 4 || !jg_const_at(g, d->operands[0], &x, depth + 1)) return false;
        __int128 lo = t->is_signed ? -((__int128)1 << (t->bits - 1)) : 0;
        __int128 hi = t->is_signed ? ((__int128)1 << (t->bits - 1)) - 1 : ((__int128)1 << t->bits) - 1;
        if (x < lo || x > hi) return false;
        *c = x; return true;
    }
    if (d && d->op == IR_NEG && d->wrap == IR_WRAP_CHECK && !d->unchecked && d->n_operands >= 1 && d->result &&
        d->result->type && d->result->type->kind == IRT_INT && d->result->type->is_signed) {
        IrValue *o = d->operands[0];
        IrInstr *e = o && o->id >= 0 && o->id < g->nv ? g->def[o->id] : NULL;
        if (!e || e->op != IR_CONST || !jg_is_int(e->result->type)) return false;
        *c = -jg_const(e); return true;
    }
    if (!d || d->op != IR_CONST || !jg_is_int(d->result->type)) return false;
    *c = jg_const(d); return true;
}
static bool jg_const_of(JG *g, IrValue *v, __int128 *c) { return jg_const_at(g, v, c, 0); }
// A factor that READS a constant: a LOAD (through casts that hold its value, as jg_const_at's)
// whose version is one exact store of a constant operand. termination-nla's hard2 keeps B = 1 in a
// cell its loops never write, and `B *? p`, `q *? B` were products of two variables to the VCs: no
// linear fact, and its second loop, ranked by p under q*B + r = A, was not. The load reads that
// store's value and no other (its version, loadver), so the product is c times the other factor.
// Products only (jg_const_of's other readers state facts about the value itself).
static bool jg_load_const(JG *g, IrValue *v, __int128 *c, int depth) {
    IrInstr *d = v && v->id >= 0 && v->id < g->nv ? g->def[v->id] : NULL;
    if (!d || depth > 4) return false;
    if (d->op == IR_CAST && d->n_operands >= 1 && d->result && d->result->type && d->result->type->kind == IRT_INT &&
        d->result->type->bits >= 1 && d->result->type->bits <= 64) {
        const IrType *t = d->result->type; __int128 x;
        if (!jg_load_const(g, d->operands[0], &x, depth + 1)) return false;
        __int128 lo = t->is_signed ? -((__int128)1 << (t->bits - 1)) : 0;
        __int128 hi = t->is_signed ? ((__int128)1 << (t->bits - 1)) - 1 : ((__int128)1 << t->bits) - 1;
        if (x < lo || x > hi) return false;
        *c = x; return true;
    }
    if (d->op != IR_LOAD || !g->loadver || g->loadver[v->id] < 0 || !jg_is_int(v->type)) return false;
    const JVer *vr = &g->ver[g->loadver[v->id]];
    if (vr->kind != JV_STORE || !jg_store_exact(vr) || !vr->stored || !jg_const_of(g, vr->stored, c)) return false;
    // ...and in the loaded type: the store's landing is owed (jg_land), and no execution reads past
    // one that fails, but the fact stated here holds by itself
    const IrType *t = v->type;
    if (t->bits < 1 || t->bits > 64) return false;
    __int128 lo = t->is_signed ? -((__int128)1 << (t->bits - 1)) : 0;
    __int128 hi = t->is_signed ? ((__int128)1 << (t->bits - 1)) - 1 : ((__int128)1 << t->bits) - 1;
    return *c >= lo && *c <= hi;
}
static bool jg_mul_ok(__int128 a, __int128 b, __int128 *out);
static IrInstr *jg_cond_cmp(JG *g, IrValue *cv);
static void jb_cmp_def(JB *B, int32_t x, IrInstr *ic, int32_t id);
static IrValue *jg_param_value(const IrFunc *h, int32_t key);
// A REFINEMENT as its lowering states it: an ASSUME comparing v with a constant in the run of
// constants, comparisons and assumes from i on. A parameter's is the entry block's PROLOGUE, which
// holds at every point of the function (a parameter is one value, and the prologue runs first). A
// call result's is the run right after the call (B2: the callee's return refinement, which it
// proves at each return, or an extern's, believed); nothing in the run can stop, so it holds
// wherever the result is. Narrows r; a predicate it cannot read narrows nothing.
static void jg_refine_from(JG *g, IrInstr *i, IrValue *v, JRange *r) {
    for (; i; i = i->next) {
        if (i->op == IR_CONST || i->op == IR_ICMP) continue;
        if (i->op != IR_ASSUME) return;                        // the run ends here
        IrInstr *ic = i->n_operands ? jg_cond_cmp(g, i->operands[0]) : NULL;
        __int128 c;
        if (!ic || ic->n_operands < 2) continue;
        int side = ic->operands[0] == v ? 0 : ic->operands[1] == v ? 1 : -1;
        if (side < 0 || !jg_const_of(g, ic->operands[1 - side], &c)) continue;
        IrCmp p = ic->aux.cmp;
        bool uns = p == IR_CMP_ULT || p == IR_CMP_ULE || p == IR_CMP_UGT || p == IR_CMP_UGE;
        if (uns && (c < 0 || !v->type || v->type->kind != IRT_INT || v->type->is_signed)) continue;   // as values: both >= 0
        if (side == 1)                                         // c op v is v op' c
            p = p == IR_CMP_SLT ? IR_CMP_SGT : p == IR_CMP_SLE ? IR_CMP_SGE : p == IR_CMP_SGT ? IR_CMP_SLT : p == IR_CMP_SGE ? IR_CMP_SLE
              : p == IR_CMP_ULT ? IR_CMP_UGT : p == IR_CMP_ULE ? IR_CMP_UGE : p == IR_CMP_UGT ? IR_CMP_ULT : p == IR_CMP_UGE ? IR_CMP_ULE : p;
        switch (p) {
            case IR_CMP_EQ: if (c > r->lo) r->lo = c; if (c < r->hi) r->hi = c; break;
            case IR_CMP_SGE: case IR_CMP_UGE: if (c > r->lo) r->lo = c; break;
            case IR_CMP_SGT: case IR_CMP_UGT: if (c + 1 > r->lo) r->lo = c + 1; break;
            case IR_CMP_SLE: case IR_CMP_ULE: if (c < r->hi) r->hi = c; break;
            case IR_CMP_SLT: case IR_CMP_ULT: if (c - 1 < r->hi) r->hi = c - 1; break;
            default: break;
        }
    }
}
// ── a float converted to an integer (P3.3): F1 and F2 ──────────────────────────────────────────
// A double's integral part, exactly: c = +-M * 2^e from its bits, never through a C conversion.
// False for a NaN, an infinity, or |c| >= 2^99; `integral` whether c is that integer.
static bool jg_ftrunc(double c, __int128 *t, bool *integral) {
    uint64_t u; memcpy(&u, &c, sizeof u);
    int ex = (int)((u >> 52) & 0x7ff);
    uint64_t m = u & ((1ULL << 52) - 1);
    __int128 v; bool in;
    if (ex == 0x7ff) return false;
    if (ex == 0) { v = 0; in = m == 0; }                       // zero or subnormal: |c| < 1
    else {
        int e2 = ex - 1075;
        m |= 1ULL << 52;
        if (e2 >= 0) { if (e2 > 46) return false; v = (__int128)m << e2; in = true; }
        else if (e2 <= -64) { v = 0; in = false; }
        else { v = (__int128)(m >> -e2); in = (m & ((1ULL << -e2) - 1)) == 0; }
    }
    *t = (u >> 63) ? -v : v; *integral = in;
    return true;
}
// F1: a float CONSTANT's value, at its IR type (interp.h's ii_fround: an f32 one rounds through
// float): a literal, a negated one, or a float slot's one store of one where that store dominates
// the load (c11's rule; the constant is one value whichever execution stored it), of the LOAD's
// width: hole 43's f64 literal stored into an f32 cell read 3.99999999 where C's cell holds 4.0f,
// and proved t[3 - k*4] in bounds with k = (x as i32) - 3. A store of another width states nothing.
static bool jg_fconst(JG *g, IrValue *v, double *c, int depth) {
    IrInstr *d = v && v->id >= 0 && v->id < g->nv ? g->def[v->id] : NULL;
    if (!d || depth > 4 || !v->type || v->type->kind != IRT_FLOAT) return false;
    if (d->op == IR_CONST) { *c = v->type->float_bits == 32 ? (double)(float)d->aux.fimm : d->aux.fimm; return true; }
    if (d->op == IR_NEG && d->n_operands >= 1 && jg_fconst(g, d->operands[0], c, depth + 1)) { *c = -*c; return true; }
    if (d->op == IR_LOAD && d->n_operands >= 1 && d->operands[0] && g->one) {
        int32_t sl = d->operands[0]->id;
        if (sl < 0 || sl >= g->nv || !g->one[sl] || g->one[sl]->n_operands < 2) return false;
        const IrValue *sv = g->one[sl]->operands[1];
        if (!sv || !sv->type || sv->type->kind != IRT_FLOAT || sv->type->float_bits != v->type->float_bits) return false;
        int32_t sb = g->oneblk[sl], lb = g->defblk[v->id];
        bool dom = lb >= 0 && (sb == lb ? g->oneidx[sl] < g->defidx[v->id] : jg_dominates(g, sb, lb));
        return dom && jg_fconst(g, g->one[sl]->operands[1], c, depth + 1);
    }
    return false;
}
// F2: a condition TRUE at the point about float value x: a comparison of x itself with a float
// constant (either way round), ordered, so its truth excludes NaN (interp.h's ii_cmp_scalar: C's
// <, <=, >, >=, ==; a `!=` holds for a NaN and bounds nothing), or an `and` of such. trunc is
// monotone: x >= c gives trunc(x) >= trunc(c), and x > c the same but trunc(c) + 1 for an integral
// c < 0; x <= c gives trunc(x) <= trunc(c), and x < c the same but c - 1 for an integral c > 0.
static void jg_f2_bound(IrCmp p, double c, JRange *r, bool *hl, bool *hh) {
    __int128 t; bool in;
    if (!jg_ftrunc(c, &t, &in)) return;
    __int128 lo = t, hi = t;
    bool L = false, H = false;
    switch (p) {
        case IR_CMP_EQ: L = H = true; break;
        case IR_CMP_SGE: case IR_CMP_UGE: L = true; break;
        case IR_CMP_SGT: case IR_CMP_UGT: L = true; if (in && t < 0) lo = t + 1; break;
        case IR_CMP_SLE: case IR_CMP_ULE: H = true; break;
        case IR_CMP_SLT: case IR_CMP_ULT: H = true; if (in && t > 0) hi = t - 1; break;
        default: return;                                       // `!=`
    }
    if (L && (!*hl || lo > r->lo)) { r->lo = lo; *hl = true; }
    if (H && (!*hh || hi < r->hi)) { r->hi = hi; *hh = true; }
}
static void jg_f2_cond(JG *g, IrValue *cv, IrValue *x, JRange *r, bool *hl, bool *hh, int depth) {
    IrInstr *d = cv && cv->id >= 0 && cv->id < g->nv ? g->def[cv->id] : NULL;
    if (!d || depth > 4) return;
    if (d->op == IR_AND && d->n_operands >= 2 && cv->type && cv->type->kind == IRT_BOOL) {
        jg_f2_cond(g, d->operands[0], x, r, hl, hh, depth + 1);
        jg_f2_cond(g, d->operands[1], x, r, hl, hh, depth + 1);
        return;
    }
    if (d->op != IR_ICMP || d->n_operands < 2) return;
    IrCmp p = d->aux.cmp;
    double c;
    if (d->operands[0] == x && jg_fconst(g, d->operands[1], &c, 0)) { }
    else if (d->operands[1] == x && jg_fconst(g, d->operands[0], &c, 0)) {
        switch (p) {                                           // c op x is x op' c
            case IR_CMP_SLT: case IR_CMP_ULT: p = IR_CMP_SGT; break;   case IR_CMP_SLE: case IR_CMP_ULE: p = IR_CMP_SGE; break;
            case IR_CMP_SGT: case IR_CMP_UGT: p = IR_CMP_SLT; break;   case IR_CMP_SGE: case IR_CMP_UGE: p = IR_CMP_SLE; break;
            default: break;
        }
    } else return;
    jg_f2_bound(p, c, r, hl, hh);
}
// trunc(x) at the point (block, index) of a conversion of float x: F1 where x is a constant, else F2
// from the guards on the dominator chain into the point (the edges TAKEN when a condition held,
// into single-predecessor blocks) and the ASSUMEs and ASSERTs before it. A negated or `else` edge
// gives nothing: it holds for a NaN. False where neither bound is known.
static bool jg_f2i(JG *g, int32_t blk, int32_t idx, IrValue *x, JRange *r, bool *hl, bool *hh) {
    double c; __int128 t; bool in;
    *hl = *hh = false; r->has_ne = false;
    if (jg_fconst(g, x, &c, 0)) {
        if (!jg_ftrunc(c, &t, &in)) return false;
        r->lo = r->hi = t; *hl = *hh = true;
        return true;
    }
    for (int32_t s = blk; ; s = g->idom[s]) {
        IrBlock *S = g->blk[s];
        int32_t k = 0;
        for (IrInstr *i = S->instrs; i; i = i->next, k++) {
            if (s == blk && k >= idx) break;
            if ((i->op == IR_ASSUME || i->op == IR_ASSERT) && i->n_operands >= 1) jg_f2_cond(g, i->operands[0], x, r, hl, hh, 0);
        }
        if (s == g->f->entry->id) break;
        IrBlock *P = jg_one_pred(g, S);
        if (P) {
            if (P->term.kind == IR_TERM_BR_COND && P->term.a != P->term.b && P->term.a == S) jg_f2_cond(g, P->term.cond, x, r, hl, hh, 0);
        }
    }
    return *hl || *hh;
}

// A value's STATIC range: a constant's value; through a cast whose source's static range lies in
// its result type (the value kept under any mode a cast has), the source's; a parameter's or a call
// result's type narrowed by its refinement (jg_refine_from); a load of a store version, the stored
// value's; else its type's (a refinement included, as every type fact). False where none is known.
static bool jg_op_range(JG *g, const IrInstr *d, JRange *h, int depth);
// sd1: eight deep (`s = a + a / (1 << b)` stored and loaded is seven), each answer kept per value
// for the depth it was asked at, so a diamond of operands is walked once; the answer is a function
// of the value and the depth alone, never of what was asked before.
#define JG_SR_DEPTH 8
static bool jg_static_range1(JG *g, IrValue *v, JRange *r, int depth);
static bool jg_static_range(JG *g, IrValue *v, JRange *r, int depth) {
    int32_t id = v && v->id >= 0 && v->id < g->nv ? v->id : -1;
    if (id >= 0 && !g->srm && (g->srm = JG_NEW(g, JRange, g->nv)) && (g->srd = JG_NEW(g, int8_t, g->nv)))
        memset(g->srd, -1, (size_t)g->nv);
    if (id >= 0 && g->srd && g->srd[id] == depth) { *r = g->srm[id]; return true; }
    if (!jg_static_range1(g, v, r, depth)) return false;
    if (id >= 0 && g->srd) { g->srm[id] = *r; g->srd[id] = (int8_t)depth; }
    return true;
}
static bool jg_count_fits(const IrInstr *d);
static bool jg_static_range1(JG *g, IrValue *v, JRange *r, int depth) {
    __int128 c;
    if (jg_const_of(g, v, &c)) { r->lo = r->hi = c; r->has_ne = false; return true; }
    if (!v || !v->type || !jg_range(v->type, r)) return false;
    IrInstr *d = v->id >= 0 && v->id < g->nv ? g->def[v->id] : NULL;
    if (d && !jg_count_fits(d)) return false;
    if (!d && jg_param_value(g->f, v->id) == v) jg_refine_from(g, g->f->entry ? g->f->entry->instrs : NULL, v, r);
    if (d && d->op == IR_CALL) jg_refine_from(g, d->next, v, r);
    // a CHECKED +, - or unary - of static ranges: the exact interval, within its type (it traps outside)
    if (depth < JG_SR_DEPTH && d && (d->op == IR_ADD || d->op == IR_SUB || d->op == IR_NEG) && d->wrap == IR_WRAP_CHECK && !d->unchecked) {
        JRange a, b;
        if (d->op == IR_NEG ? d->n_operands >= 1 && jg_static_range(g, d->operands[0], &a, depth + 1)
                            : d->n_operands >= 2 && jg_static_range(g, d->operands[0], &a, depth + 1) && jg_static_range(g, d->operands[1], &b, depth + 1)) {
            __int128 lo = d->op == IR_ADD ? a.lo + b.lo : d->op == IR_SUB ? a.lo - b.hi : -a.hi;
            __int128 hi = d->op == IR_ADD ? a.hi + b.hi : d->op == IR_SUB ? a.hi - b.lo : -a.lo;
            if (lo > r->lo) r->lo = lo;
            if (hi < r->hi) r->hi = hi;
        }
    }
    JRange h;                                                  // a product, quotient, shift, bit op: its hull
    if (depth < JG_SR_DEPTH && d && jg_op_range(g, d, &h, depth)) {
        if (h.lo > r->lo) r->lo = h.lo;
        if (h.hi < r->hi) r->hi = h.hi;
    }
    JRange s;
    if (depth < JG_SR_DEPTH && d && d->op == IR_CAST && d->n_operands >= 1 && jg_is_int(d->operands[0]->type) &&
        jg_static_range(g, d->operands[0], &s, depth + 1) && s.lo >= r->lo && s.hi <= r->hi) *r = s;
    // a LOAD of a cell's STORE version (the one kind with a stored value, jg_part's piece of it): the
    // stored value's, where it lies in the loaded type (any landing keeps it), whichever execution
    // of that store the load reads (P2.1)
    if (depth < JG_SR_DEPTH && d && d->op == IR_LOAD && g->loadver && g->loadver[v->id] >= 0 && g->ver[g->loadver[v->id]].stored &&
        jg_static_range(g, g->ver[g->loadver[v->id]].stored, &s, depth + 1) && s.lo >= r->lo && s.hi <= r->hi) *r = s;
    r->has_ne = false;
    return true;
}
// HULLS of one operation from its operands' ranges, each where the operation completes (a checked
// one traps outside its type; a division's divisor is nonzero and its quotient in range, owed):
// a PRODUCT between the corners a*c, a*d, b*c, b*d (false past jg_mul_ok);
static bool jr_mul(const JRange *a, const JRange *b, JRange *h) {
    __int128 p[4];
    if (!jg_mul_ok(a->lo, b->lo, &p[0]) || !jg_mul_ok(a->lo, b->hi, &p[1]) || !jg_mul_ok(a->hi, b->lo, &p[2]) ||
        !jg_mul_ok(a->hi, b->hi, &p[3])) return false;
    h->lo = h->hi = p[0]; h->has_ne = false;
    for (int k = 1; k < 4; k++) { if (p[k] < h->lo) h->lo = p[k]; if (p[k] > h->hi) h->hi = p[k]; }
    return true;
}
// a QUOTIENT with |q| <= max|x| (|y| >= 1), and where y keeps one sign between the corners a/c,
// a/d, b/c, b/d (truncating division is monotone in each operand there; y in [0, d] is in [1, d]
// where it is nonzero, and [c, 0] in [c, -1]); a REMAINDER with |r| < max|y| and between x and 0
// (C's remainder truncates toward zero: r > 0 only where x > 0, then r <= x <= x.hi; r < 0 only
// where x < 0, then r >= x >= x.lo);
static bool jr_divrem(bool div, const JRange *a, const JRange *b0, JRange *h) {
    __int128 alo = a->lo < 0 ? -a->lo : a->lo, ahi = a->hi < 0 ? -a->hi : a->hi, mx = alo > ahi ? alo : ahi;
    JRange bn = *b0, *b = &bn;
    if (bn.lo == 0 && bn.hi >= 1) bn.lo = 1; else if (bn.hi == 0 && bn.lo <= -1) bn.hi = -1;
    h->has_ne = false;
    if (div) {
        h->lo = -mx; h->hi = mx;
        if (b->lo > 0 || b->hi < 0) {
            __int128 q[4] = { a->lo / b->lo, a->lo / b->hi, a->hi / b->lo, a->hi / b->hi }, lo = q[0], hi = q[0];
            for (int k = 1; k < 4; k++) { if (q[k] < lo) lo = q[k]; if (q[k] > hi) hi = q[k]; }
            if (lo > h->lo) h->lo = lo;
            if (hi < h->hi) h->hi = hi;
        }
        return true;
    }
    __int128 my = b->hi > -b->lo ? b->hi : -b->lo;
    if (my < 1) return false;
    h->lo = a->lo >= 0 ? 0 : a->lo > -(my - 1) ? a->lo : -(my - 1);
    h->hi = a->hi <= 0 ? 0 : a->hi < my - 1 ? a->hi : my - 1;
    return true;
}
// bt1: the integers a type of at most 64 bits holds, by its width alone (a bool 0 and 1)
static bool jg_width_range(const IrType *t, JRange *r) {
    if (!t || (t->kind != IRT_BOOL && (t->kind != IRT_INT || t->bits < 1 || t->bits > 64))) return false;
    r->lo = t->kind == IRT_BOOL ? 0 : jg_width_lo(t); r->hi = t->kind == IRT_BOOL ? 1 : jg_width_hi(t);
    r->has_ne = false; r->ne = 0;
    return true;
}
static bool jr_in(const JRange *a, const JRange *t) { return a->lo >= t->lo && a->hi <= t->hi; }
// gg1: is a quotient or remainder the exact one? Under CHECK, not in `unsafe`, it is owed to land in
// its type (jg_div_result). In any other mode it settles there, and is the exact one where the type
// holds the DIVIDEND's: |q| <= |x| and |r| <= |x|, on x's side, for an unsigned x over a divisor >= 0
// (`y`: its range), and for a signed x over one that is not -1: MIN / -1 settles to MIN. 256 / 1 in a
// u8 is 0, and 1 / -1 is 255. Lowering makes no such division; the facts do not rest on that.
static bool jg_div_exact(const IrInstr *d, const JRange *y) {
    if (d->wrap == IR_WRAP_CHECK && !d->unchecked) return true;
    JRange xr, tr;
    if (!d->result || !jg_width_range(d->operands[0]->type, &xr) || !jg_width_range(d->result->type, &tr) || !jr_in(&xr, &tr)) return false;
    return xr.lo < 0 ? y->lo > -1 || y->hi < -1 : y->lo >= 0;
}
// gg1: does a bit count fit its result's type? One that may not is no value of the type's range
static bool jg_count_fits(const IrInstr *d) {
    if (d->op != IR_POPCOUNT && d->op != IR_CTZ && d->op != IR_CLZ) return true;
    const IrType *m = d->n_operands >= 1 && d->operands[0] ? d->operands[0]->type : NULL;
    int w = m && m->kind == IRT_INT ? m->bits : m && m->kind == IRT_BOOL ? 1 : 64;
    JRange tr;
    return d->result && jg_width_range(d->result->type, &tr) && tr.hi >= (d->op == IR_POPCOUNT ? w : w - 1);
}
// ★ bt1: a BITWISE operation is computed on patterns of its RESULT's width and read back in its
// result's type T, so the rules below, which are the integers' (infinite two's complement), are its
// only for operands T holds. `x & y` typed i64 with y u64 = 2^64 - 1 is x, -1 for x = -1; `y >= 0,
// so x & y >= 0` proved `t[k]` under `k < 8` alone, an out-of-bounds read in safe code. An operand
// MASKS an `and` (0 <= x & y <= y whatever x is) where y >= 0 and T holds it, or T is unsigned:
// then x & y is a submask of y's low bits, and those are at most y. (`x & y <= y` needs only y >= 0:
// a negative result is below it.)
static bool jr_masks(const JRange *y, const JRange *t) { return y->lo >= 0 && (t->lo >= 0 || y->hi <= t->hi); }
// a BITWISE and, or, xor of operands its type t holds, at their two's complement width: where both
// are >= 0, an or in [max(a.lo, b.lo), 2^k - 1] and an xor in [0, 2^k - 1], 2^k the least power
// above both; else each in the least [-2^k, 2^k - 1] holding both (the result is as wide as its
// operands); an and with a masking operand in [0, that operand's hi], and the other's where it is >= 0;
static bool jr_bit(IrOp op, const JRange *a, const JRange *b, const JRange *t, JRange *h) {
    const __int128 top = (__int128)1 << 64;
    h->has_ne = false;
    if (op == IR_AND && (jr_masks(a, t) || jr_masks(b, t))) {
        h->lo = 0; h->hi = a->lo < 0 ? b->hi : b->lo < 0 ? a->hi : a->hi < b->hi ? a->hi : b->hi;
        return true;
    }
    if (!jr_in(a, t) || !jr_in(b, t)) return false;
    if (a->lo >= 0 && b->lo >= 0) {
        __int128 m = a->hi > b->hi ? a->hi : b->hi, p = 1;
        while (p <= m && p < top) p <<= 1;
        if (p <= m) return false;
        if (op == IR_OR) { h->lo = a->lo > b->lo ? a->lo : b->lo; h->hi = p - 1; }
        else { h->lo = 0; h->hi = p - 1; }
        return true;
    }
    __int128 p = 1;
    while ((a->lo < -p || a->hi > p - 1 || b->lo < -p || b->hi > p - 1) && p < top) p <<= 1;
    if (a->lo < -p || a->hi > p - 1 || b->lo < -p || b->hi > p - 1) return false;
    h->lo = -p; h->hi = p - 1;
    return true;
}
// a SHIFT LEFT under CHECK, n in [0, w) (its shift obligation): x * 2^n, within the product's
// corners over x and [2^n.lo, 2^n.hi].
static bool jr_shl(const JRange *a, const JRange *n, int w, JRange *h) {
    __int128 nlo = n->lo < 0 ? 0 : n->lo, nhi = n->hi > w - 1 ? w - 1 : n->hi;
    if (nlo > nhi || nhi > 63) return false;
    JRange p2; p2.lo = (__int128)1 << nlo; p2.hi = (__int128)1 << nhi; p2.has_ne = false; p2.ne = 0;
    return jr_mul(a, &p2, h);
}
// The hull of instruction d from its operands' static ranges (at `depth`): a checked product or
// shift left, a division or remainder (checked, or unsigned), a bitwise and, or, xor. False where
// none is stated.
// Are two values one: the same SSA value, or two loads of one cell version (no write between)?
static bool jg_same_value(JG *g, IrValue *a, IrValue *b) {
    if (a == b) return true;
    if (!a || !b || a->id < 0 || a->id >= g->nv || b->id < 0 || b->id >= g->nv || !g->loadver) return false;
    return g->loadver[a->id] >= 0 && g->loadver[a->id] == g->loadver[b->id];
}
// May instruction i write memory? Every op NOT known to leave memory as it was: a STORE, a CALL,
// an INIT, an OPAQUE, a CONSUME, and any op added later (the safe side). An ALLOCA makes fresh
// storage and changes no existing cell.
static bool jg_may_write(const IrInstr *i) {
    return !ir_op_writes_nothing(i->op) || i->op == IR_INIT || i->op == IR_CONSUME;
}
// An element address of a SENTINEL slice (`T[:0]`, PE.16): an ELEM_PTR, by an integer index, whose
// base is SLICE_DATA of a slice of that type. The ELEM_PTR, or NULL.
static IrInstr *jg_sentinel_elem(JG *g, IrValue *addr) {
    IrInstr *ep = addr && addr->id >= 0 && addr->id < g->nv ? g->def[addr->id] : NULL;
    if (!ep || ep->op != IR_ELEM_PTR || ep->n_operands < 2 || !ep->operands[0] || !jg_is_int(ep->operands[1]->type)) return NULL;
    IrValue *b = ep->operands[0];
    IrInstr *sd = b->id >= 0 && b->id < g->nv ? g->def[b->id] : NULL;
    if (!sd || sd->op != IR_SLICE_DATA || sd->n_operands < 1 || !sd->operands[0] || !sd->operands[0]->type) return NULL;
    return sd->operands[0]->type->kind == IRT_SLICE && sd->operands[0]->type->sentinel ? ep : NULL;
}
// Is every use of v a LOAD from it (its address read, never written, passed or kept)?
static bool jg_read_only(JG *g, IrValue *v) {
    for (IrBlock *b = g->f->blocks; b; b = b->next) {
        for (IrInstr *i = b->instrs; i; i = i->next)
            for (int k = 0; k < i->n_operands; k++)
                if (i->operands[k] == v && !(i->op == IR_LOAD && k == 0)) return false;
        if (b->term.cond == v) return false;
    }
    return true;
}
// Are two addresses one: jg_same_value, or the same ELEM_PTR or FIELD_PTR (one aux), or SLICE_DATA
// (a slice is a value: its data pointer is one), of operands that are pairwise one, to a small depth?
static bool jg_same_addr(JG *g, IrValue *a, IrValue *b, int depth) {
    if (jg_same_value(g, a, b)) return true;
    if (depth > 4 || !a || !b || a->id < 0 || a->id >= g->nv || b->id < 0 || b->id >= g->nv) return false;
    IrInstr *x = g->def[a->id], *y = g->def[b->id];
    if (!x || !y || x->op != y->op || (x->op != IR_ELEM_PTR && x->op != IR_FIELD_PTR && x->op != IR_SLICE_DATA) || x->n_operands != y->n_operands) return false;
    if (x->op == IR_FIELD_PTR && x->aux.field_idx != y->aux.field_idx) return false;
    for (int k = 0; k < x->n_operands; k++) {
        __int128 cx, cy;
        if (jg_const_of(g, x->operands[k], &cx) && jg_const_of(g, y->operands[k], &cy)) { if (cx != cy) return false; continue; }
        if (!jg_same_addr(g, x->operands[k], y->operands[k], depth + 1)) return false;
    }
    return true;
}
// A LOAD's TWIN (s9): an earlier load of the same address that dominates it, with no instruction
// that may write memory (jg_may_write) on any path from the twin to it, so the two read one value.
// L' in block D, L in block E: in one block, nothing between them writes; else no write in D after
// L', in E before L (or in all of E, where E reaches itself without passing D), nor in any block
// reachable from D without re-entering it that reaches E without passing D (a path back through D
// runs L' again, and the latest L' is the one compared). Only the nearest same-address load is
// tried: a farther one's paths pass the nearer one's block. The value id of the twin, or -1.
static bool jg_same_int_type(const IrType *a, const IrType *b) {   // one integer type, by value
    return a && b && a->kind == IRT_INT && b->kind == IRT_INT && a->bits == b->bits && a->is_signed == b->is_signed;
}
// A store load `ld` cannot read: into a LOCAL whose address never escapes (no slice or pointer to
// it exists: rclass below JR_LEAKED), the load's own address rooted elsewhere (I.164: `var c = s[i]`
// writes c, not s). Into a PARAMETER's pointee only where the load's address has a root of its own
// (hole 61): the caller may have made a slice of the place before it lent it, and an address with no
// root here (a slice's element, a raw pointer) may be in it.
// Or wherever they are, two integers of different types, each access at its address's own type, and
// no view in the program that could lay one type over the other (typed.h)
static bool jg_store_misses(JG *g, const IrInstr *st, const IrInstr *ld) {
    if (st->op != IR_STORE || st->n_operands < 2 || !st->operands[0] || !ld || ld->n_operands < 1 || !ld->operands[0]) return false;
    int32_t a = st->operands[0]->id, l = ld->operands[0]->id;
    if (a < 0 || a >= g->nv || l < 0 || l >= g->nv) return false;
    const IrType *ps = st->operands[0]->type, *pl = ld->operands[0]->type, *tl = ld->result ? ld->result->type : NULL;
    const IrType *ts = ps && ps->kind == IRT_PTR ? ps->elem : NULL;   // the bytes written: the address's type, whatever the value's
    if (ts && tl && ts->kind == IRT_INT && tl->kind == IRT_INT && !jg_same_int_type(ts, tl) &&
        pl && pl->kind == IRT_PTR && jg_same_int_type(pl->elem, tl)) {
        if (!g->typed && (g->typed = JG_NEW(g, JTyped, 1))) jg_typed_at(g, g->typed);
        if (g->typed && jty_unmarked(g->typed, ts) && jty_unmarked(g->typed, tl)) return true;
    }
    int32_t rs = g->aroot[a] >= 0 ? g->aroot[a] : g->iroot[a];
    if (rs < 0 || g->rclass[rs] >= JR_LEAKED) return false;
    int32_t rl = g->aroot[l] >= 0 ? g->aroot[l] : g->iroot[l];
    return rl != rs && (rl >= 0 || g->def[rs]);
}
// A FUNCTION call (g41): direct, every argument an integer or a bool, its callee's ROW without IO
// or allocation. The row: the declared one; else an extern's is everything (E.5) and a
// definition's nothing (sema holds a body to its row: `a func is pure and total by default`).
// IrFunc.effects is the effects pass's, unset where it has not run (an extern's never): read only
// to refuse. Its result is a function of its arguments (no mutable globals, a trusted premise
// above), and it writes no more than jg_changes havocs for any call handed no reference: the
// LEAKED class. Not one that makes an address of an integer: it reads and writes memory there.
static bool jg_fn_call(JG *g, IrInstr *i) {
    IrFunc *cf = jg_callee(g, i);
    if (!cf || !i->result || !jg_is_int(i->result->type)) return false;
    IrEffect row = cf->has_declared_row ? cf->declared_row : cf->is_extern ? IR_EFFECT_TOP : 0;
    if (row & (IR_EFFECT_IO | IR_EFFECT_ALLOC)) return false;
    if (cf->effects & (IR_EFFECT_UNMODELLED_WRITE | IR_EFFECT_IO | IR_EFFECT_ALLOC)) return false;
    for (int k = 0; k < i->n_operands; k++) if (!i->operands[k] || !jg_is_int(i->operands[k]->type)) return false;
    return !jg_makes_view(g, cf);
}
// A call load `ld` cannot read the writes of: a function call (above), the load's address rooted
// below LEAKED, or an element of a slice PARAMETER's data (a parameter's pointee is written by a
// store not attributable or a call handed what may carry a raw pointer, the frame rule above; a
// function call is handed integers). g41: `var c = s[i]; is_alpha(c); s[i]` reads one element twice.
static bool jg_call_misses(JG *g, IrInstr *call, const IrInstr *ld) {
    if (call->op != IR_CALL || !ld || ld->n_operands < 1 || !ld->operands[0] || !jg_fn_call(g, call)) return false;
    int32_t l = ld->operands[0]->id;
    if (l < 0 || l >= g->nv) return false;
    int32_t rl = g->aroot[l] >= 0 ? g->aroot[l] : g->iroot[l];
    if (rl >= 0) return g->rclass[rl] < JR_LEAKED;
    IrInstr *ep = g->def[l], *sd = ep && ep->op == IR_ELEM_PTR && ep->n_operands >= 1 && ep->operands[0] && ep->operands[0]->id >= 0 &&
                                   ep->operands[0]->id < g->nv ? g->def[ep->operands[0]->id] : NULL;
    if (!sd || sd->op != IR_SLICE_DATA || sd->n_operands < 1 || !sd->operands[0]) return false;
    for (IrParam *p = g->f->params; p; p = p->next) if (p->value == sd->operands[0]) return true;
    return false;
}
static bool jg_block_writes(JG *g, IrBlock *b, int32_t from, int32_t to, const IrInstr *ld) {   // instructions [from, to)
    int32_t k = 0;
    for (IrInstr *i = b->instrs; i; i = i->next, k++)
        if (k >= from && (to < 0 || k < to) && jg_may_write(i) && !jg_store_misses(g, i, ld) && !jg_call_misses(g, i, ld)) return true;
    return false;
}
// No instruction that may write what `ld` reads (jg_block_writes) on any path from instruction tat of
// block D to instruction at of block E, D dominating E: in one block, nothing between them; else no
// write in D after tat, in E before at (or in all of E, where E reaches itself without passing D),
// nor in any block reachable from D without re-entering it that reaches E without passing D.
// (load.same's check, s9; read congruence's too, g39a.)
static bool jg_no_write_between(JG *g, int32_t D, int32_t tat, int32_t E, int32_t at, const IrInstr *ld) {
    if (D == E) { if (jg_block_writes(g, g->blk[E], tat + 1, at, ld)) return false; }
    else {
        if (jg_block_writes(g, g->blk[D], tat + 1, -1, ld) || jg_block_writes(g, g->blk[E], 0, at, ld)) return false;
        // fwd: reachable from D's successors without entering D; bwd: reach E without passing D
        uint8_t *fwd = JG_NEW(g, uint8_t, g->nb), *bwd = JG_NEW(g, uint8_t, g->nb), *cyc = JG_NEW(g, uint8_t, g->nb);
        int32_t *st = JG_NEW(g, int32_t, g->nb + 1);
        if (!fwd || !bwd || !cyc || !st) return false;
        memset(fwd, 0, (size_t)g->nb); memset(bwd, 0, (size_t)g->nb); memset(cyc, 0, (size_t)g->nb);
        int32_t sp = 0; IrBlock *s[66];
        int ns = jg_succ(g->blk[D], s);
        for (int q = 0; q < ns; q++) if (s[q]->id != D && !fwd[s[q]->id]) { fwd[s[q]->id] = 1; st[sp++] = s[q]->id; }
        while (sp) { int32_t b = st[--sp]; ns = jg_succ(g->blk[b], s);
            for (int q = 0; q < ns; q++) if (s[q]->id != D && !fwd[s[q]->id]) { fwd[s[q]->id] = 1; st[sp++] = s[q]->id; } }
        bwd[E] = 1; st[sp++] = E;
        while (sp) { int32_t b = st[--sp];
            for (IrEdge *e = g->blk[b]->preds; e; e = e->next) { int32_t p = e->block->id;
                if (p != D && !bwd[p]) { bwd[p] = 1; st[sp++] = p; } } }
        ns = jg_succ(g->blk[E], s);                           // E reaches itself without D?
        for (int q = 0; q < ns; q++) if (s[q]->id != D && !cyc[s[q]->id]) { cyc[s[q]->id] = 1; st[sp++] = s[q]->id; }
        while (sp) { int32_t b = st[--sp]; ns = jg_succ(g->blk[b], s);
            for (int q = 0; q < ns; q++) if (s[q]->id != D && !cyc[s[q]->id]) { cyc[s[q]->id] = 1; st[sp++] = s[q]->id; } }
        if (cyc[E] && jg_block_writes(g, g->blk[E], 0, -1, ld)) return false;
        for (int32_t b = 0; b < g->nb; b++)
            if (b != E && b != D && fwd[b] && bwd[b] && g->blk[b] && jg_block_writes(g, g->blk[b], 0, -1, ld)) return false;
    }
    return true;
}
static int32_t jg_load_twin(JG *g, IrInstr *ld) {
    int32_t id = ld->result ? ld->result->id : -1;
    if (id < 0 || id >= g->nv || ld->n_operands < 1) return -1;
    if (!g->ltwin) {
        if (!(g->ltwin = JG_NEW(g, int32_t, g->nv))) return -1;
        for (int32_t i = 0; i < g->nv; i++) g->ltwin[i] = -2;
    }
    if (g->ltwin[id] != -2) return g->ltwin[id];
    g->ltwin[id] = -1;
    int32_t E = g->defblk[id], at = g->defidx[id];
    IrInstr *tw = NULL; int32_t D = -1, tat = -1;
    for (int32_t b = E; b >= 0 && !tw; ) {                   // up the dominator chain, nearest first
        int32_t k = 0, lim = b == E ? at : -1;
        for (IrInstr *i = g->blk[b]->instrs; i && (lim < 0 || k < lim); i = i->next, k++)
            if (i->op == IR_LOAD && i != ld && i->result && jg_same_int_type(i->result->type, ld->result->type) && i->n_operands >= 1 &&
                jg_same_addr(g, i->operands[0], ld->operands[0], 0)) { tw = i; D = b; tat = k; }
        if (tw) break;
        int32_t p = g->idom[b];
        if (p == b) break;
        b = p;
    }
    if (!tw) return -1;
    if (!jg_no_write_between(g, D, tat, E, at, ld)) return -1;
    return g->ltwin[id] = tw->result->id;
}
// An integer condition known at a point (`truth` its value there) narrowing v: a comparison of v
// (jg_same_value) with a value of known static range, either way round, or an `and` that holds.
// An unsigned predicate (the interpreter compares as uint64) only against a y >= 0: v <u y and
// v <=u y put v in [0, y] whatever v's sign (a negative v reads as 2^64 + v, above any such y);
// v >u y and v >=u y bound v below only where v >= 0 by its static range.
static void jg_int_cond(JG *g, IrValue *cv, bool truth, IrValue *v, JRange *r, int depth) {
    IrInstr *d = cv && cv->id >= 0 && cv->id < g->nv ? g->def[cv->id] : NULL;
    if (!d || depth > 4) return;
    if (d->op == IR_AND && truth && d->n_operands >= 2 && cv->type && cv->type->kind == IRT_BOOL) {
        jg_int_cond(g, d->operands[0], true, v, r, depth + 1);
        jg_int_cond(g, d->operands[1], true, v, r, depth + 1);
        return;
    }
    if (d->op != IR_ICMP || d->n_operands < 2 || !jg_is_int(d->operands[0]->type) || !jg_is_int(d->operands[1]->type)) return;
    IrCmp p = d->aux.cmp;
    IrValue *y;
    if (jg_same_value(g, d->operands[0], v)) y = d->operands[1];
    else if (jg_same_value(g, d->operands[1], v)) {
        y = d->operands[0];
        switch (p) {                                           // y op v is v op' y
            case IR_CMP_SLT: p = IR_CMP_SGT; break; case IR_CMP_SLE: p = IR_CMP_SGE; break;
            case IR_CMP_SGT: p = IR_CMP_SLT; break; case IR_CMP_SGE: p = IR_CMP_SLE; break;
            case IR_CMP_ULT: p = IR_CMP_UGT; break; case IR_CMP_ULE: p = IR_CMP_UGE; break;
            case IR_CMP_UGT: p = IR_CMP_ULT; break; case IR_CMP_UGE: p = IR_CMP_ULE; break;
            default: break;
        }
    } else return;
    if (!truth)
        switch (p) {                                           // the false edge: the negation
            case IR_CMP_EQ: p = IR_CMP_NE; break;  case IR_CMP_NE: p = IR_CMP_EQ; break;
            case IR_CMP_SLT: p = IR_CMP_SGE; break; case IR_CMP_SGE: p = IR_CMP_SLT; break;
            case IR_CMP_SLE: p = IR_CMP_SGT; break; case IR_CMP_SGT: p = IR_CMP_SLE; break;
            case IR_CMP_ULT: p = IR_CMP_UGE; break; case IR_CMP_UGE: p = IR_CMP_ULT; break;
            case IR_CMP_ULE: p = IR_CMP_UGT; break; case IR_CMP_UGT: p = IR_CMP_ULE; break;
            default: return;
        }
    JRange yr, vr;
    if (!jg_static_range(g, y, &yr, 0)) return;
    if ((p == IR_CMP_ULT || p == IR_CMP_ULE || p == IR_CMP_UGT || p == IR_CMP_UGE) && yr.lo < 0) return;
    if ((p == IR_CMP_UGT || p == IR_CMP_UGE) && (!jg_static_range(g, v, &vr, 0) || vr.lo < 0)) return;
    if ((p == IR_CMP_ULT || p == IR_CMP_ULE) && r->lo < 0) r->lo = 0;
    switch (p) {
        case IR_CMP_SLT: case IR_CMP_ULT: if (yr.hi - 1 < r->hi) r->hi = yr.hi - 1; break;
        case IR_CMP_SLE: case IR_CMP_ULE: if (yr.hi < r->hi) r->hi = yr.hi; break;
        case IR_CMP_SGT: case IR_CMP_UGT: if (yr.lo + 1 > r->lo) r->lo = yr.lo + 1; break;
        case IR_CMP_SGE: case IR_CMP_UGE: if (yr.lo > r->lo) r->lo = yr.lo; break;
        case IR_CMP_EQ: if (yr.lo > r->lo) r->lo = yr.lo; if (yr.hi < r->hi) r->hi = yr.hi; break;
        default: break;
    }
}
// v's range at a point (block, index): its static range, narrowed by the integer conditions that
// hold there, the edges on the dominator chain into single-predecessor blocks (taken either way:
// an integer comparison is false exactly where its negation holds) and the ASSUMEs and ASSERTs
// before it. False where v has no static range, or the conditions leave nothing (a dead point).
static bool jg_point_range(JG *g, IrValue *v, int32_t blk, int32_t idx, JRange *r) {
    if (!jg_static_range(g, v, r, 0)) return false;
    if (blk < 0 || blk >= g->nb || !g->idom) return true;
    for (int32_t s = blk; ; s = g->idom[s]) {
        IrBlock *S = g->blk[s];
        int32_t k = 0;
        for (IrInstr *i = S->instrs; i; i = i->next, k++) {
            if (s == blk && k >= idx) break;
            if ((i->op == IR_ASSUME || i->op == IR_ASSERT) && i->n_operands >= 1) jg_int_cond(g, i->operands[0], true, v, r, 0);
        }
        if (s == g->f->entry->id) break;
        IrBlock *P = jg_one_pred(g, S);
        if (P) {
            if (P->term.kind == IR_TERM_BR_COND && P->term.a != P->term.b) jg_int_cond(g, P->term.cond, P->term.a == S, v, r, 0);
        }
    }
    return r->lo <= r->hi;
}
static bool jg_op_range(JG *g, const IrInstr *d, JRange *h, int depth) {
    JRange a, b;
    if (d->n_operands < 2 || !d->result || !d->result->type || d->result->type->kind != IRT_INT) return false;
    bool chk = d->wrap == IR_WRAP_CHECK && !d->unchecked;
    switch (d->op) {
        case IR_MUL: case IR_SHL: if (!chk) return false; break;
        case IR_SDIV: case IR_SREM: if (!chk) return false; break;
        case IR_UDIV: case IR_UREM: case IR_AND: case IR_OR: case IR_XOR: break;
        default: return false;
    }
    // an operation's OWN hull (depth -1) is at its point: its operands narrowed by what holds there,
    // which dominates the operation and so every use of its result; a nested one keeps static ranges
    int32_t rid = d->result->id, pb = depth < 0 && rid >= 0 && rid < g->nv ? g->defblk[rid] : -1, pi = pb >= 0 ? g->defidx[rid] : 0;
    if (pb >= 0 ? !jg_point_range(g, d->operands[0], pb, pi, &a) || !jg_point_range(g, d->operands[1], pb, pi, &b)
                : !jg_static_range(g, d->operands[0], &a, depth + 1) || !jg_static_range(g, d->operands[1], &b, depth + 1)) return false;
    if ((d->op == IR_UDIV || d->op == IR_UREM) && !jg_div_exact(d, &b)) return false;
    switch (d->op) {
        case IR_MUL: return jr_mul(&a, &b, h);
        case IR_SHL: return jr_shl(&a, &b, d->operands[0]->type && d->operands[0]->type->kind == IRT_INT ? d->operands[0]->type->bits : 0, h);
        case IR_SDIV: case IR_UDIV: return jr_divrem(true, &a, &b, h);
        case IR_SREM: case IR_UREM: return jr_divrem(false, &a, &b, h);
        default: { JRange t; return jg_width_range(d->result->type, &t) && jr_bit(d->op, &a, &b, &t, h); }
    }
}
static bool jg_divrem_hull(JG *g, const IrInstr *d, JRange *h) { return jg_op_range(g, d, h, -1); }
// A PRODUCT of two variables lies between its corners: x in [a, b] and y in [c, d] put x * y in
// [min, max] of a*c, a*d, b*c, b*d (`2 *? y` widens to i64, where two i32 ranges' corners fit).
// From the operands' static ranges; false where a corner is past what jg_mul_ok computes.
static bool jg_mul_hull(JG *g, const IrInstr *d, JRange *h) { return jg_op_range(g, d, h, -1); }
static bool jg_uns(const IrType *t) { return t && (t->kind == IRT_BOOL || (t->kind == IRT_INT && !t->is_signed)); }

// A claim's term as a VC variable: a cell is its version in `row` (a block's entry state, or the
// exit state of the predecessor an obligation is owed at), any other id that SSA value; of kind
// JTERM_LEN, the length of that slice version or value.
// A claim key's cell: a value id's (g->cell), or a PART key's (format.h: field fld of reference
// parameter pi, the cell of root pi and path ".fld"); -1 where it names none.
static int32_t jg_key_cell(JG *g, int32_t key) {
    if (key >= 0 && key < g->nv) return g->cell[key];
    if (key <= JKEY_MAX_BASE) {                                // C.7: a large array's max cell
        int64_t r = (int64_t)JKEY_MAX_BASE - key;
        return r >= 0 && r < g->nv ? jg_max_cell(g, (int32_t)r) : -1;
    }
    if (key > JKEY_PART_BASE) return -1;
    int32_t d = JKEY_PART_BASE - key, pi = d / 256, fld = d % 256;
    IrParam *p = g->f->params;
    for (int32_t q = 0; q < pi && p; q++) p = p->next;
    if (!p || !p->value || p->value->id < 0 || p->value->id >= g->nv || g->aroot[p->value->id] != p->value->id) return -1;
    char pth[16]; snprintf(pth, sizeof pth, ".%d", (int)fld);
    for (int32_t c = 0; c < g->ncells; c++) if (g->croot[c] == p->value->id && !strcmp(g->cpath[c], pth)) return c;
    return -1;
}
// The key a claim or a ranking names cell c by (jg_key_cell's inverse): an address's value id; for a
// field of a `var` struct handed to a call that no address names (gen.h's, csyn with coff -1), its
// PART key; -1 for an element no address names (its key would be its array's root).
static int32_t jg_cell_key(JG *g, int32_t c) {
    if (c < 0 || c >= g->ncells || !g->cellv[c]) return -1;
    if (!g->csyn[c]) return g->cellv[c]->id;
    if (g->coff[c] <= JCOFF_MAXU) return JKEY_MAX_BASE - g->croot[c];   // C.7: a max cell
    if (g->coff[c] != -1 || !g->cpath[c] || g->cpath[c][0] != '.') return -1;
    int32_t pi = 0;
    IrParam *p = g->f->params;
    while (p && p->value != g->cellv[c]) { p = p->next; pi++; }
    char *e = NULL;
    long fld = strtol(g->cpath[c] + 1, &e, 10);
    if (!p || !e || *e || fld < 0 || fld > 255 || pi > 63) return -1;
    int32_t key = JKEY_PART_BASE - (pi * 256 + (int32_t)fld);
    return jg_key_cell(g, key) == c ? key : -1;
}
static int32_t jb_term(JB *B, int32_t key, uint8_t tk, const int32_t *row) {
    JG *g = B->g;
    int32_t kc = jg_key_cell(g, key);
    if (kc >= 0) return tk == JTERM_LEN ? jb_cell_len(B, row[kc]) : jb_ver(B, row[kc]);
    if (key < 0 || key >= g->nv) { B->fail = true; return 0; }        // a part no cell answers: refused before
    return tk == JTERM_LEN ? jb_len(B, jg_value(g, key)) : jb_val(B, jg_value(g, key));
}
// Loop header H's ENTRY predecessor: its one predecessor that is no back edge (both arms of one
// branch into H count once), or -1 where it has none or several. It dominates H (every first
// arrival at H comes through it), so a version it ends with is one value through a run of H's loop.
static bool jg_back_edge(const JG *g, int32_t P, int32_t H);
static int32_t jg_entry_pred(JG *g, int32_t H) {
    int32_t e = -1;
    for (IrEdge *pe = g->blk[H]->preds; pe; pe = pe->next) {
        int32_t P = pe->block->id;
        if (g->rpoix[P] < 0 || jg_back_edge(g, P, H)) continue;
        if (e >= 0 && e != P) return -1;
        e = P;
    }
    return e;
}
// A claim's term at its block H: as jb_term, but an ENTRY term is the cell's version on H's entry
// edge (jg_claims_ok has checked H has one), the same variable at every row.
static bool jg_loop_header(JG *g, int32_t b);
// Can an ENTRY term over `key` be stated at H: an integer cell, H a loop header with one entry
// predecessor E, the cell with a version where E ends.
// ...of an integer cell, or of a slice cell, whose ENTRY term is its length (C.1, jb_cterm)
static bool jg_entry_ok(JG *g, int32_t H, int32_t key) {
    int32_t kc = jg_key_cell(g, key);
    if (kc < 0 || !g->cty[kc] || (!jg_is_int(g->cty[kc]) && g->cty[kc]->kind != IRT_SLICE) || !jg_loop_header(g, H)) return false;
    int32_t E = jg_entry_pred(g, H);
    return E >= 0 && g->outstate[(size_t)E * (size_t)g->ncells + (size_t)kc] >= 0;
}
// A COUNTER (spec 13's available fact 4, the range of `for i in lo..hi`; s22): cell c at loop
// header H, H's HEAD version of it, whose version on H's one entry edge is an exact store of a value
// lo made outside the loop, and every version of c the loop makes a HEAD or JOIN one or an exact
// store of a checked `load(c) + k` (either order), k a constant >= 0. Every version of c in the
// loop is then at least lo: the first trip's is lo, and each after it a join of ones that are, or
// one of them plus k >= 0 (an add that would leave the type traps). lo, or NULL. With `step`: and
// the loop's only versions of c are H's own and stores of `load(H's) + k`, k >= 1, one ending each
// back edge (a `for` loop's step, its body never writing i, E009), so each trip raises c by 1 or more.
static IrValue *jg_counter(JG *g, int32_t H, int32_t c, bool step) {
    if (H < 0 || H >= g->nb || !g->blk[H] || c < 0 || c >= g->ncells || !jg_is_int(g->cty[c])) return NULL;
    int32_t vH = g->instate[(size_t)H * (size_t)g->ncells + (size_t)c], E = jg_entry_pred(g, H);
    if (vH < 0 || g->ver[vH].kind != JV_HEAD || g->ver[vH].blk != H || E < 0) return NULL;
    if (!step && g->ctr && g->ctr[vH] != -2) return g->ctr[vH] >= 0 ? jg_value(g, g->ctr[vH]) : NULL;
    if (!step && !g->ctr) {
        if (!(g->ctr = JG_NEW(g, int32_t, g->nver))) return NULL;
        for (int32_t v = 0; v < g->nver; v++) g->ctr[v] = -2;
    }
    if (!step) g->ctr[vH] = -1;
    int32_t vE = g->outstate[(size_t)E * (size_t)g->ncells + (size_t)c];
    const uint8_t *L = g->inloop + (size_t)H * (size_t)g->nb;
    IrValue *lo = vE >= 0 && g->ver[vE].kind == JV_STORE && jg_store_exact(&g->ver[vE]) ? g->ver[vE].stored : NULL;
    if (!lo || lo->id < 0 || lo->id >= g->nv || !jg_is_int(lo->type) || (g->defblk[lo->id] >= 0 && L[g->defblk[lo->id]])) return NULL;
    for (int32_t v = 0; v < g->nver; v++) {
        const JVer *w = &g->ver[v];
        if (w->cell != c || w->blk < 0 || !L[w->blk] || v == vH) continue;
        if (w->kind == JV_HEAD || w->kind == JV_JOIN) { if (step) return NULL; continue; }
        if (w->kind != JV_STORE || !jg_store_exact(w) || !w->stored || w->stored->id < 0 || w->stored->id >= g->nv) return NULL;
        IrInstr *d = g->def[w->stored->id];
        if (!d || d->op != IR_ADD || d->wrap != IR_WRAP_CHECK || d->unchecked || d->n_operands < 2) return NULL;
        bool ok = false;
        for (int q = 0; q < 2 && !ok; q++) {
            IrValue *a = d->operands[q];
            IrInstr *ld = a && a->id >= 0 && a->id < g->nv ? g->def[a->id] : NULL;
            __int128 k;
            ok = ld && ld->op == IR_LOAD && ld->n_operands >= 1 && ld->operands[0] && ld->operands[0]->id >= 0 && ld->operands[0]->id < g->nv &&
                 g->cell[ld->operands[0]->id] == c && jg_const_of(g, d->operands[1 - q], &k) && k >= (step ? 1 : 0) &&
                 (!step || g->loadver[a->id] == vH);
        }
        if (!ok) return NULL;
    }
    for (IrEdge *pe = g->blk[H]->preds; step && pe; pe = pe->next) {        // each back edge ends with a step
        int32_t P = pe->block->id, vP = g->rpoix[P] >= 0 && jg_back_edge(g, P, H) ? g->outstate[(size_t)P * (size_t)g->ncells + (size_t)c] : -2;
        if (vP != -2 && (vP < 0 || g->ver[vP].kind != JV_STORE)) return NULL;
    }
    if (!step) g->ctr[vH] = lo->id;
    return lo;
}
// The header a HEAD term at block b names: the innermost natural loop's around b, b's own loop
// excluded; it dominates b. -1 where b is in no other loop, or where the loops around it do not
// nest. Its version of a cell is fixed from the trip's start to b: b's every edge but a back edge
// of its own loop comes from inside the trip, and a claim at b is stated only where b's latest
// version is (b dominating, or on a forward join's path), never past the header's next arrival.
static int32_t jg_head_of(JG *g, int32_t b) {
    if (b < 0 || b >= g->nb) return -1;
    int32_t H = -1;
    for (int32_t h = 0; h < g->nb; h++) {
        if (h == b || !jg_loop_header(g, h) || !g->inloop[(size_t)h * (size_t)g->nb + (size_t)b]) continue;
        if (H < 0 || g->rpoix[h] > g->rpoix[H]) H = h;
    }
    if (H < 0 || !jg_dominates(g, H, b)) return -1;
    for (int32_t h = 0; h < g->nb; h++)                        // every other loop around b holds H's
        if (h != b && h != H && jg_loop_header(g, h) && g->inloop[(size_t)h * (size_t)g->nb + (size_t)b] &&
            !g->inloop[(size_t)h * (size_t)g->nb + (size_t)H]) return -1;
    return H;
}
// Can a HEAD term over `key` be stated at b: an integer cell with a version at b's header.
static bool jg_head_ok(JG *g, int32_t b, int32_t key) {
    if (key < 0 || key >= g->nv || g->cell[key] < 0 || !jg_is_int(g->cty[g->cell[key]])) return false;
    int32_t H = jg_head_of(g, b);
    return H >= 0 && g->instate[(size_t)H * (size_t)g->ncells + (size_t)g->cell[key]] >= 0;
}
// Can a MOD term over `key` be stated in a ranking at loop header H (s27): an integer cell with a
// version at H and at the end of each edge into it (jb_cterm's pre and post: a ranking reads the
// back edges, paths_mod every edge), an address naming it.
static bool jg_mod_ok(JG *g, int32_t H, int32_t key) {
    if (key < 0 || key >= g->nv || g->cell[key] < 0 || !jg_loop_header(g, H)) return false;
    int32_t c = g->cell[key];
    if (g->csyn[c] || !g->cty[c] || g->cty[c]->kind != IRT_INT || g->instate[(size_t)H * (size_t)g->ncells + (size_t)c] < 0) return false;
    for (IrEdge *pe = g->blk[H]->preds; pe; pe = pe->next)
        if (g->rpoix[pe->block->id] >= 0 && g->outstate[(size_t)pe->block->id * (size_t)g->ncells + (size_t)c] < 0) return false;
    return true;
}
// A RESIDUE (JTERM_MOD, s27): version variable x floor-mod k, the r of x = k*q + r, 0 <= r <= k - 1,
// q and r fresh (`mod<k>.q.<x>`, `mod<k>.r.<x>`) and defined exactly by those facts (origin `def mod
// <k>`): one (q, r) per x, so r only names x's residue. One pair per x and k a VC: a path that
// leaves the cell as it was names one r for pre and post. Their recipes: q the floor of x / k, r
// x - k*q. VC-wide only: a ranking's VCs and the paths are built at the top level.
static int32_t jb_mod(JB *B, int32_t x, int32_t k) {
    JG *g = B->g;
    char nq[160], nr[160];
    snprintf(nq, sizeof nq, "mod%d.q.%s", (int)k, B->names[x]); snprintf(nr, sizeof nr, "mod%d.r.%s", (int)k, B->names[x]);
    for (int32_t v = 0; v < B->nvars; v++) if (B->kind[v] == 3 && !strcmp(B->names[v], nr)) return v;
    int32_t key = B->kind[x] == 1 ? g->cellv[g->ver[B->key[x]].cell]->id : B->key[x];   // a value id, as a harness reads it
    char *sq = JG_NEW(g, char, strlen(nq) + 1), *sr = JG_NEW(g, char, strlen(nr) + 1);
    JRecipe *rq = JG_NEW(g, JRecipe, 1), *rr = JG_NEW(g, JRecipe, 1);
    if (!sq || !sr || !rq || !rr || B->jS >= 0) { B->fail = true; return 0; }
    memset(rq, 0, sizeof *rq); memset(rr, 0, sizeof *rr);
    strcpy(sq, nq); strcpy(sr, nr);
    int32_t q = jb_newvar(B, sq, 3, key, NULL); B->qt--;      // nothing to state for either
    int32_t r = jb_newvar(B, sr, 3, key, NULL); B->qt--;
    if (B->fail) return 0;
    rq->n = 1; rq->var[0] = x; rq->coef[0] = 1; rq->den = k; rq->fdiv = true; rq->fval = -1;
    rr->n = 2; rr->var[0] = x; rr->coef[0] = 1; rr->var[1] = q; rr->coef[1] = -k; rr->den = 1; rr->fval = -1;
    B->vrec[q] = rq; B->vrec[r] = rr;
    jb_divmod(B, x, q, r, k, false, true, jb_str(B, "def mod %lld", k, 0, 0));
    return r;
}
// ── PRODUCT GHOSTS (s31, PE.15's termination-nla: ps2-ps6, mannadiv, sqrt1) ─────────────────────
// A FORM of a value inside the loop of header H: a polynomial over H's versions of integer cells,
// sum of k * monomial + constant, built only from what is exact: a constant, a load of H's version
// of a cell (the monomial of that cell) or of an exact store made in the loop (its value's form),
// and checked +, -, unary -, * and exact integer casts of forms (each traps where its result would
// leave its type, so the value IS the polynomial's). Anything else has none. A monomial is a cell
// multiset of degree <= JPOLY_DEG; a form has at most JPOLY_T terms, coefficients within 2^100.
enum { JPOLY_DEG = 6, JPOLY_T = 24, JGHOST_MAX = 12 };
typedef struct { uint8_t d; int32_t c[JPOLY_DEG]; } JMono;                 // cells ascending; d 0: 1
typedef struct JPoly { int n; JMono m[JPOLY_T]; __int128 k[JPOLY_T]; } JPoly;
typedef struct JGhosts { int32_t n; JMono m[JGHOST_MAX]; uint8_t pop[JGHOST_MAX]; } JGhosts;   // pop[i]: m[i] (d 1) is its cell's POPCOUNT (C.6)
// C.7: pmx[i]: m[i] (d 1) is the FILL ghost of a max cell, over counter cell pk[i] (a second table:
// JGhosts stays as c26 left it for every reader that does not ask)
typedef struct { uint8_t pmx[JGHOST_MAX]; int32_t pk[JGHOST_MAX]; } JFills;
static bool jm_eq(const JMono *a, const JMono *b) {
    if (a->d != b->d) return false;
    for (int i = 0; i < a->d; i++) if (a->c[i] != b->c[i]) return false;
    return true;
}
static bool jp_addt(JPoly *p, const JMono *m, __int128 k) {    // p += k*m
    const __int128 lim = (__int128)1 << 100;
    if (k == 0) return true;
    if (k > lim || k < -lim) return false;
    for (int i = 0; i < p->n; i++) {
        if (!jm_eq(&p->m[i], m)) continue;
        __int128 t = p->k[i] + k;
        if (t > lim || t < -lim) return false;
        if (t == 0) { p->n--; p->m[i] = p->m[p->n]; p->k[i] = p->k[p->n]; } else p->k[i] = t;
        return true;
    }
    if (p->n == JPOLY_T) return false;
    p->m[p->n] = *m; p->k[p->n] = k; p->n++;
    return true;
}
static bool jp_add(JPoly *r, const JPoly *a, const JPoly *b, int sb) {   // a + sb*b, sb +-1
    *r = *a;
    for (int i = 0; i < b->n; i++) if (!jp_addt(r, &b->m[i], sb * b->k[i])) return false;
    return true;
}
static bool jp_mul(JPoly *r, const JPoly *a, const JPoly *b) {
    r->n = 0;
    for (int i = 0; i < a->n; i++)
        for (int j = 0; j < b->n; j++) {
            JMono m; __int128 k;
            if (a->m[i].d + b->m[j].d > JPOLY_DEG || !jg_mul_ok(a->k[i], b->k[j], &k)) return false;
            int x = 0, y = 0; m.d = 0;
            while (x < a->m[i].d || y < b->m[j].d)
                m.c[m.d++] = y >= b->m[j].d || (x < a->m[i].d && a->m[i].c[x] <= b->m[j].c[y]) ? a->m[i].c[x++] : b->m[j].c[y++];
            if (!jp_addt(r, &m, k)) return false;
        }
    return true;
}
static bool jg_lands_exact(const IrType *from, const IrType *to);
// v's form over header H's versions, or NULL (memoised per function for one header at a time)
static const JPoly *jg_form(JG *g, int32_t H, IrValue *v, int depth) {
    if (!v || v->id < 0 || v->id >= g->nv || depth > 32) return NULL;
    if (g->pfH != H || !g->pform) {
        if (!g->pform && (!(g->pform = JG_NEW(g, JPoly *, g->nv ? g->nv : 1)) || !(g->pfst = JG_NEW(g, uint8_t, g->nv ? g->nv : 1)))) { g->pform = NULL; return NULL; }
        memset(g->pfst, 0, (size_t)(g->nv ? g->nv : 1)); g->pfH = H;
    }
    if (g->pfst[v->id] == 2) return g->pform[v->id];
    if (g->pfst[v->id] == 1 || g->pfst[v->id] == 3) return NULL;   // a cycle, or none
    g->pfst[v->id] = 1;
    IrInstr *d = g->def[v->id];
    JPoly r, *out = NULL; r.n = 0;
    const uint8_t *L = g->inloop + (size_t)H * (size_t)g->nb;
    bool ok = false;
    if (d && d->op == IR_CONST && jg_is_int(v->type)) {
        JMono one; one.d = 0; ok = jp_addt(&r, &one, jg_const(d)) || jg_const(d) == 0;
    } else if (d && jg_is_int(v->type) && g->defblk[v->id] >= 0 && L[g->defblk[v->id]]) {
        const JPoly *a = NULL, *b = NULL;
        if (d->op == IR_LOAD && g->loadver[v->id] >= 0) {
            int32_t ver = g->loadver[v->id], c = g->ver[ver].cell;
            const JVer *vr = &g->ver[ver];
            if (c >= 0 && g->cty[c] && g->cty[c]->kind == IRT_INT && ver == g->instate[(size_t)H * (size_t)g->ncells + (size_t)c]) {
                JMono m; m.d = 1; m.c[0] = c; ok = jp_addt(&r, &m, 1);
            } else if (vr->kind == JV_STORE && jg_store_exact(vr) && vr->stored && vr->blk >= 0 && L[vr->blk] && (a = jg_form(g, H, vr->stored, depth + 1))) {
                r = *a; ok = true;
            }
        } else if (d->wrap == IR_WRAP_CHECK && !d->unchecked && d->n_operands >= 1) {
            a = jg_form(g, H, d->operands[0], depth + 1);
            if (d->n_operands >= 2 && (d->op == IR_ADD || d->op == IR_SUB || d->op == IR_MUL)) b = jg_form(g, H, d->operands[1], depth + 1);
            if (d->op == IR_ADD && a && b) ok = jp_add(&r, a, b, 1);
            else if (d->op == IR_SUB && a && b) ok = jp_add(&r, a, b, -1);
            else if (d->op == IR_MUL && a && b) ok = jp_mul(&r, a, b);
            else if (d->op == IR_NEG && a) { JPoly z; z.n = 0; ok = jp_add(&r, &z, a, -1); }
            else if (d->op == IR_CAST && a && jg_lands_exact(d->operands[0]->type, v->type)) { r = *a; ok = true; }
        }
    }
    if (ok && (out = JG_NEW(g, JPoly, 1))) *out = r;
    g->pform[v->id] = out; g->pfst[v->id] = out ? 2 : 3;
    return out;
}
// Cell c's ALTERNATIVES at version ver of H's loop (at the end of a back edge): H's own version (the
// monomial), an exact store made in the loop (its value's form), or a join made in the loop past H
// (an if/else in the body: each predecessor's alternatives, the join's version one of them on
// every run); at most JALT_MAX. False where one has none.
enum { JALT_MAX = 4, JCOMBO_MAX = 8 };
typedef struct { int n; JPoly f[JALT_MAX]; } JAlts;
static bool jg_cell_alts(JG *g, int32_t H, int32_t c, int32_t ver, JAlts *out, int depth) {
    const uint8_t *L = g->inloop + (size_t)H * (size_t)g->nb;
    if (ver < 0 || depth > 8) return false;
    if (ver == g->instate[(size_t)H * (size_t)g->ncells + (size_t)c]) {
        if (out->n == JALT_MAX) return false;
        JPoly *f = &out->f[out->n]; f->n = 0; JMono m; m.d = 1; m.c[0] = c;
        if (!jp_addt(f, &m, 1)) return false;
        out->n++; return true;
    }
    const JVer *vr = &g->ver[ver];
    if (vr->blk < 0 || !L[vr->blk] || vr->blk == H) return false;
    if (vr->kind == JV_STORE) {
        const JPoly *f = jg_store_exact(vr) && vr->stored ? jg_form(g, H, vr->stored, 0) : NULL;
        if (!f || out->n == JALT_MAX) return false;
        out->f[out->n++] = *f; return true;
    }
    if (vr->kind != JV_JOIN) return false;
    for (IrEdge *e = g->blk[vr->blk]->preds; e; e = e->next) {
        int32_t Q = e->block->id;
        if (g->rpoix[Q] < 0) continue;
        if (!L[Q] || !jg_cell_alts(g, H, c, g->outstate[(size_t)Q * (size_t)g->ncells + (size_t)c], out, depth + 1)) return false;
    }
    return true;
}
// Monomial m's EXPANSIONS at the end of back edge P: per combination of its factors' alternatives
// (one choice per cell), the product of the chosen forms, a form over H's versions; `pick[k][i]` the
// choice for factor cell i of the combination k. At most JCOMBO_MAX; false where a factor has no
// alternative or a cap is passed.
typedef struct { int n; JPoly e[JCOMBO_MAX]; int8_t pick[JCOMBO_MAX][JPOLY_DEG]; JAlts alt[JPOLY_DEG]; int nf; int32_t fc[JPOLY_DEG]; } JExp;
static bool jg_expand(JG *g, int32_t H, int32_t P, const JMono *m, JExp *x) {
    x->nf = 0; x->n = 0;
    for (int i = 0; i < m->d; i++) {                           // the distinct factor cells and their alternatives
        if (x->nf && x->fc[x->nf - 1] == m->c[i]) continue;
        x->fc[x->nf] = m->c[i]; x->alt[x->nf].n = 0;
        if (!jg_cell_alts(g, H, m->c[i], g->outstate[(size_t)P * (size_t)g->ncells + (size_t)m->c[i]], &x->alt[x->nf], 0)) return false;
        x->nf++;
    }
    int total = 1;
    for (int i = 0; i < x->nf; i++) { total *= x->alt[i].n; if (total > JCOMBO_MAX) return false; }
    for (int k = 0; k < total; k++) {
        int r = k; JPoly *e = &x->e[k]; e->n = 0; JMono one; one.d = 0;
        if (!jp_addt(e, &one, 1)) return false;
        for (int i = 0; i < x->nf; i++) { x->pick[k][i] = (int8_t)(r % x->alt[i].n); r /= x->alt[i].n; }
        for (int q = 0; q < m->d; q++) {
            int i = 0; while (x->fc[i] != m->c[q]) i++;
            JPoly t;
            if (!jp_mul(&t, e, &x->alt[i].f[x->pick[k][i]])) return false;
            *e = t;
        }
    }
    x->n = total;
    return true;
}
// Is every monomial of degree >= 2 of p in cand[0, nc), not bad? Adds the absent ones where there is room.
static bool jg_ghost_need(const JPoly *p, JMono *cand, bool *bad, int *nc, bool *grew) {
    for (int t = 0; t < p->n; t++) {
        if (p->m[t].d < 2) continue;
        int at = -1;
        for (int r = 0; r < *nc && at < 0; r++) if (jm_eq(&cand[r], &p->m[t])) at = r;
        if (at < 0 && *nc < 2 * JGHOST_MAX) { cand[*nc] = p->m[t]; bad[*nc] = false; (*nc)++; *grew = true; continue; }
        if (at < 0 || bad[at]) return false;
    }
    return true;
}
// C.6: whether form p is exactly the cell c's monomial plus k0
static bool jg_form_is(const JPoly *p, int32_t c, __int128 k0) {
    if (!p) return false;
    bool mono = false, konst = k0 == 0;
    for (int i = 0; i < p->n; i++) {
        if (p->m[i].d == 1 && p->m[i].c[0] == c && p->k[i] == 1 && !mono) mono = true;
        else if (p->m[i].d == 0 && p->k[i] == k0 && !konst) konst = true;
        else return false;
    }
    return mono && konst;
}
// C.6: v is Kernighan's `x & (x - 1)` over H's version of cell c: an AND whose operands' forms are c
// and c - 1, c an unsigned integer cell of at most 64 bits
static bool jg_kernighan(JG *g, int32_t H, IrValue *v, int32_t c) {
    IrInstr *d = v && v->id >= 0 && v->id < g->nv ? g->def[v->id] : NULL;
    const IrType *ct = c >= 0 && c < g->ncells ? g->cty[c] : NULL;
    if (!d || d->op != IR_AND || d->n_operands < 2 || !ct || ct->kind != IRT_INT || ct->is_signed || ct->bits < 1 || ct->bits > 64) return false;
    JRange rt, rc;                                             // bt1: c's values all in the `and`'s type
    if (!d->result || !jg_width_range(d->result->type, &rt) || !jg_width_range(ct, &rc) || !jr_in(&rc, &rt)) return false;
    for (int k = 0; k < 2; k++) {
        const JPoly *a = jg_form(g, H, d->operands[k], 0);
        if (!jg_form_is(a, c, 0)) continue;
        const JPoly *b = jg_form(g, H, d->operands[1 - k], 0);
        if (jg_form_is(b, c, -1)) return true;
    }
    return false;
}
// C.7: the counter cell of a FILL at loop header H into the array of unsigned max cell c: the cell k
// whose header version is the index of a store into the array in the loop (jg_max_store; the index's
// form at H exactly k), an integer cell H versions, a plain slot (a snapshot reads it), or -1
static bool jg_made_at(JG *g, int32_t blk, int32_t cell);   // below
static int32_t jg_fill_counter(JG *g, int32_t H, int32_t c) {
    if (c < 0 || !g->csyn[c] || g->coff[c] != JCOFF_MAXU || !jg_loop_header(g, H)) return -1;
    const uint8_t *L = g->inloop + (size_t)H * (size_t)g->nb;
    for (int32_t b = 0; b < g->nb; b++) {
        if (!L[b] || !g->blk[b]) continue;
        for (IrInstr *i = g->blk[b]->instrs; i; i = i->next) {
            if (!jg_max_store(g, i, c)) continue;
            IrInstr *ep = g->def[i->operands[0]->id];
            const JPoly *f = jg_form(g, H, ep->operands[1], 0);
            for (int32_t k = 0; f && k < g->ncells; k++)
                if (!g->csyn[k] && g->cpath[k] && !g->cpath[k][0] && g->cty[k] && g->cty[k]->kind == IRT_INT &&
                    jg_made_at(g, H, k) && jg_form_is(f, k, 0)) return k;
        }
    }
    return -1;
}
// H's GHOSTS: the monomials of degree >= 2 in the forms of the checked products its loop computes,
// closed under expansion: each one's expansion on every back edge has its monomials of degree >= 2
// ghosts too (y*y*y after `y = y + 1` brings y*y), at most JGHOST_MAX, those that are not dropped
// until none is left out (one whose factor has no form on a back edge goes, and every one whose
// expansion names it). Their order is the list's, which a ranking's GHOST term indexes. Once each.
static const JGhosts *jg_ghosts(JG *g, int32_t H) {
    if (H < 0 || H >= g->nb || !jg_loop_header(g, H)) return NULL;
    if (!g->ghost) {                                         // the region is not zeroed
        if (!(g->ghost = JG_NEW(g, JGhosts *, g->nb)) || !(g->fills = JG_NEW(g, void *, g->nb))) return NULL;
        for (int32_t h = 0; h < g->nb; h++) { g->ghost[h] = NULL; g->fills[h] = NULL; }
    }
    if (!g->ghost[H]) {
        JGhosts *G = JG_NEW(g, JGhosts, 1);
        if (!G) return NULL;
        G->n = 0; memset(G->pop, 0, sizeof G->pop);
        JMono cand[2 * JGHOST_MAX]; int nc = 0; bool bad[2 * JGHOST_MAX];
        const uint8_t *L = g->inloop + (size_t)H * (size_t)g->nb;
        for (int32_t b = 0; b < g->nb; b++) {
            if (!L[b] || !g->blk[b]) continue;
            for (IrInstr *i = g->blk[b]->instrs; i; i = i->next) {
                if (i->op != IR_MUL || i->wrap != IR_WRAP_CHECK || i->unchecked || !i->result) continue;
                const JPoly *f = jg_form(g, H, i->result, 0);
                for (int t = 0; f && t < f->n; t++) {
                    if (f->m[t].d < 2) continue;
                    bool have = false;
                    for (int q = 0; q < nc && !have; q++) have = jm_eq(&cand[q], &f->m[t]);
                    if (!have && nc < 2 * JGHOST_MAX) cand[nc++] = f->m[t];
                }
            }
        }
        for (int q = 0; q < nc; q++) bad[q] = false;
        for (bool grew = true; grew; ) {                     // the closure: add, then drop
            grew = false;
            for (int q = 0; q < nc; q++) {
                if (bad[q]) continue;
                for (IrEdge *pe = g->blk[H]->preds; pe && !bad[q]; pe = pe->next) {
                    int32_t P = pe->block->id; JExp x;
                    if (g->rpoix[P] < 0 || !jg_back_edge(g, P, H)) continue;
                    bool ok = jg_expand(g, H, P, &cand[q], &x);
                    for (int k = 0; ok && k < x.n; k++) ok = jg_ghost_need(&x.e[k], cand, bad, &nc, &grew);
                    for (int i = 0; ok && x.n > 1 && i < x.nf; i++)   // a join factor's alternatives are stated too
                        for (int a = 0; ok && x.alt[i].n > 1 && a < x.alt[i].n; a++) ok = jg_ghost_need(&x.alt[i].f[a], cand, bad, &nc, &grew);
                    if (!ok) { bad[q] = true; grew = true; }
                }
            }
        }
        for (int q = 0; q < nc && G->n < JGHOST_MAX; q++) if (!bad[q]) G->m[G->n++] = cand[q];
        // C.6: a POPCOUNT ghost per cell the loop stores Kernighan's `x & (x - 1)` to
        for (int32_t b = 0; b < g->nb && G->n < JGHOST_MAX; b++) {
            if (!L[b] || !g->blk[b]) continue;
            for (IrInstr *i = g->blk[b]->instrs; i && G->n < JGHOST_MAX; i = i->next) {
                if (i->op != IR_STORE || i->n_operands < 2 || !i->operands[0] || i->operands[0]->id < 0 || i->operands[0]->id >= g->nv) continue;
                int32_t c = g->cell[i->operands[0]->id];
                if (c < 0 || !jg_kernighan(g, H, i->operands[1], c)) continue;
                bool have = false;
                for (int q = 0; q < G->n && !have; q++) have = G->pop[q] && G->m[q].c[0] == c;
                if (have) continue;
                G->m[G->n].d = 1; G->m[G->n].c[0] = c; G->pop[G->n] = 1; G->n++;
            }
        }
        JFills *Fl = JG_NEW(g, JFills, 1);                     // C.7: a FILL ghost per large unsigned array filled
        if (!Fl) return NULL;
        memset(Fl, 0, sizeof *Fl);
        for (int32_t c = 0; c < g->ncells && G->n < JGHOST_MAX; c++) {
            int32_t kc = jg_fill_counter(g, H, c);
            if (kc < 0) continue;
            G->m[G->n].d = 1; G->m[G->n].c[0] = c; Fl->pmx[G->n] = 1; Fl->pk[G->n] = kc; G->n++;
        }
        g->fills[H] = Fl;
        g->ghost[H] = G;
    }
    return g->ghost ? g->ghost[H] : NULL;
}
// C.7: ghost i of H a FILL ghost: its counter cell, else -1
static int32_t jg_fill_of(JG *g, int32_t H, int i) {
    const JFills *Fl = g->fills && H >= 0 && H < g->nb ? (const JFills *)g->fills[H] : NULL;
    return Fl && i >= 0 && i < JGHOST_MAX && Fl->pmx[i] ? Fl->pk[i] : -1;
}
static int jg_ghost_at(const JGhosts *G, const JMono *m) {
    for (int i = 0; G && i < G->n; i++) if (jm_eq(&G->m[i], m)) return i;
    return -1;
}
// The innermost loop header around block b (b itself where it is one), -1 where none.
static int32_t jg_inner_head(JG *g, int32_t b) {
    int32_t H = -1;
    for (int32_t h = 0; h < g->nb; h++)
        if (jg_loop_header(g, h) && g->inloop[(size_t)h * (size_t)g->nb + (size_t)b] && (H < 0 || g->rpoix[h] > g->rpoix[H])) H = h;
    return H;
}
// The VARIABLE of monomial m, row `row` (H's instate, or a back edge's or the entry's outstate): a
// cell's version for degree 1; for degree >= 2 a fresh `ghost.<cells>@<where>`, its recipe the
// product of the one before it (its factors but the last) and the last factor's (prod). Once a VC.
static int32_t jb_ghost_var(JB *B, int32_t H, const int32_t *row, const char *where, const JMono *m) {
    JG *g = B->g;
    if (m->d == 1) return row[m->c[0]] >= 0 ? jb_ver(B, row[m->c[0]]) : jb_fresh(B, "ghost.none", g->cellv[m->c[0]]->id, NULL, 0, 0);
    char nm[256]; int o = snprintf(nm, sizeof nm, "ghost.");
    for (int i = 0; i < m->d && o < (int)sizeof nm; i++) o += snprintf(nm + o, sizeof nm - (size_t)o, "%s%s", i ? "*" : "", g->cname[m->c[i]]);
    if (o < (int)sizeof nm) snprintf(nm + o, sizeof nm - (size_t)o, "@%s", where);
    for (int32_t v = 0; v < B->nvars; v++) if (B->kind[v] == 3 && !strcmp(B->names[v], nm)) return v;
    JMono sub = *m; sub.d--;
    int32_t a = jb_ghost_var(B, H, row, where, &sub), b = jb_ver(B, row[m->c[m->d - 1]]);
    char *s = JG_NEW(g, char, strlen(nm) + 1); JRecipe *r = JG_NEW(g, JRecipe, 1);
    if (!s || !r || B->fail) { B->fail = true; return 0; }
    strcpy(s, nm); memset(r, 0, sizeof *r);
    r->n = 2; r->var[0] = a; r->var[1] = b; r->prod = true; r->fval = -1; r->den = 1;
    int32_t x = jb_newvar(B, s, 3, g->cellv[m->c[0]]->id, NULL); B->qt--;   // facts its row states
    if (!B->fail) B->vrec[x] = r;
    return x;
}
// C.6: the POPCOUNT ghost of cell c on row `row`: a fresh `ghost.pop.<c>@<where>` (recipe: the
// popcount of c's version there), in [0, w]. Once a VC.
static int32_t jb_pop_var(JB *B, const int32_t *row, const char *where, int32_t c) {
    JG *g = B->g;
    char nm[160]; snprintf(nm, sizeof nm, "ghost.pop.%s@%s", g->cname[c], where);
    for (int32_t v = 0; v < B->nvars; v++) if (B->kind[v] == 3 && !strcmp(B->names[v], nm)) return v;
    int32_t xv = row[c] >= 0 ? jb_ver(B, row[c]) : -1;
    char *s = JG_NEW(g, char, strlen(nm) + 1); JRecipe *r = JG_NEW(g, JRecipe, 1);
    if (!s || !r || B->fail) { B->fail = true; return 0; }
    strcpy(s, nm); memset(r, 0, sizeof *r);
    r->fval = -1; r->den = 1;
    if (xv >= 0) { r->n = 1; r->var[0] = xv; r->pop = true; }
    int32_t x = jb_newvar(B, s, 3, g->cellv[c]->id, NULL); B->qt--;
    if (B->fail) return x;
    if (xv >= 0) B->vrec[x] = r;
    const char *o = jb_str(B, "def ghost pop range", 0, 0, 0);
    JLT t[1]; t[0].var = x; t[0].c = -1; jb_atom(B, o, t, 1, J_LE, 0);
    t[0].var = x; t[0].c = 1; jb_atom(B, o, t, 1, J_LE, g->cty[c]->bits);
    return x;
}
// C.6: the POPCOUNT ghost of c at the end of edge P into H: on a back edge whose version of c is
// Kernighan's store, `c@head <= 0 | pop@P - pop@head = -1`; where c is H's own version, the head's
// variable; else (and on an entry edge) its range only
static int32_t jb_pop_post(JB *B, int32_t H, int32_t P, int32_t c) {
    JG *g = B->g;
    char wh[32]; snprintf(wh, sizeof wh, "bb%d", (int)P);
    char hw[32]; snprintf(hw, sizeof hw, "head.bb%d", (int)H);
    const int32_t *row = g->outstate + (size_t)P * (size_t)g->ncells, *in = g->instate + (size_t)H * (size_t)g->ncells;
    if (!jg_back_edge(g, P, H)) return jb_pop_var(B, row, wh, c);
    if (row[c] >= 0 && row[c] == in[c]) return jb_pop_var(B, in, hw, c);
    int32_t x = jb_pop_var(B, row, wh, c);
    const JVer *vr = row[c] >= 0 ? &g->ver[row[c]] : NULL;
    if (B->fail || B->jS >= 0 || in[c] < 0 || !vr || vr->kind != JV_STORE || !jg_store_exact(vr) || !jg_kernighan(g, H, vr->stored, c)) return x;
    int32_t h = jb_pop_var(B, in, hw, c);
    JCons a, b; JLT u[2];
    u[0].var = jb_ver(B, in[c]); u[0].c = 1;
    if (B->fail || !jb_cons(B, u, 1, J_LE, 0, &a)) { B->fail = true; return x; }
    u[0].var = x; u[0].c = 1; u[1].var = h; u[1].c = -1;         // fresh array: jb_cons sorts its terms
    if (!jb_cons(B, u, 2, J_EQ, -1, &b)) { B->fail = true; return x; }
    JHyp *hy = jb_hyp(B, jb_str(B, "def ghost pop bb%lld", P, 0, 0));
    if (!hy) return x;
    hy->disj = true; hy->ndis = 2;
    if (!(hy->dis = JG_NEW(g, JConj, 2)) || !(hy->dis[0].c = JG_NEW(g, JCons, 1)) || !(hy->dis[1].c = JG_NEW(g, JCons, 1))) { B->fail = true; return x; }
    hy->dis[0].nc = 1; hy->dis[0].c[0] = a; hy->dis[1].nc = 1; hy->dis[1].c[0] = b;
    return x;
}
// C.7: the FILL ghost of max cell c over counter cell kc on row `row`: a fresh
// `ghost.fill.<c>@<where>`, in [0, hi]; `k >= 1 | P <= 0` (the prefix empty), k kc's version on the
// row. Its recipe: at header Hs (>= 0, the row H's own), the snapshot as Hs was entered; else the
// elements as they are and k's version. Once a VC.
static int32_t jb_fill_var(JB *B, const int32_t *row, const char *where, int32_t c, int32_t kc, int32_t Hs) {
    JG *g = B->g;
    char nm[160]; snprintf(nm, sizeof nm, "ghost.fill.%s@%s", g->cname[c], where);
    for (int32_t v = 0; v < B->nvars; v++) if (B->kind[v] == 3 && !strcmp(B->names[v], nm)) return v;
    int32_t kv = row[kc] >= 0 ? jb_ver(B, row[kc]) : -1;
    char *s = JG_NEW(g, char, strlen(nm) + 1); JRecipe *r = JG_NEW(g, JRecipe, 1);
    if (!s || !r || B->fail) { B->fail = true; return 0; }
    strcpy(s, nm); memset(r, 0, sizeof *r);
    r->fval = -1; r->den = 1; r->pmax = true; r->pmH = Hs; r->pmarr = g->cellv[c]->id; r->pmk = g->cellv[kc]->id;
    if (Hs < 0) { r->n = 1; r->var[0] = kv; }
    int32_t x = jb_newvar(B, s, 3, g->cellv[c]->id, NULL); B->qt--;
    if (B->fail) return x;
    if (Hs >= 0 || kv >= 0) B->vrec[x] = r;
    const char *o = jb_str(B, "def ghost fill range", 0, 0, 0);
    JLT t[1]; t[0].var = x; t[0].c = -1; jb_atom(B, o, t, 1, J_LE, 0);
    JRange rg;
    if (jg_range(g->cty[c], &rg)) { JLT t1[1]; t1[0].var = x; t1[0].c = 1; jb_atom(B, o, t1, 1, J_LE, rg.hi); }
    if (kv >= 0 && B->jS < 0) {
        JCons cs[2]; JLT u0[1], u1[1];
        u0[0].var = kv; u0[0].c = -1; u1[0].var = x; u1[0].c = 1;
        if (!jb_cons(B, u0, 1, J_LE, -1, &cs[0]) || !jb_cons(B, u1, 1, J_LE, 0, &cs[1])) { B->fail = true; return x; }
        jb_orn(B, jb_str(B, "def ghost fill empty", 0, 0, 0), cs, 2);
    }
    return x;
}
// C.7: the FILL ghost of max cell c (counter kc) at the end of edge P into H: on a back edge whose
// version of c is the havoc a store `a[i] = s` makes right from H's (the trip's one change to the
// array), `i - k@H != 0 | k@P - k@H != 1 | P@P <= P@H | P@P <= s` (the prefix one element longer, that
// element s); else (and on an entry edge) the variable with its range and empty-prefix fact only
static int32_t jb_fill_post(JB *B, int32_t H, int32_t P, int32_t c, int32_t kc) {
    JG *g = B->g;
    char wh[32]; snprintf(wh, sizeof wh, "bb%d", (int)P);
    char hw[32]; snprintf(hw, sizeof hw, "head.bb%d", (int)H);
    const int32_t *row = g->outstate + (size_t)P * (size_t)g->ncells, *in = g->instate + (size_t)H * (size_t)g->ncells;
    int32_t x = jb_fill_var(B, row, wh, c, kc, -1);
    if (!jg_back_edge(g, P, H)) return x;
    const JVer *vr = row[c] >= 0 ? &g->ver[row[c]] : NULL;
    if (B->fail || B->jS >= 0 || in[c] < 0 || in[kc] < 0 || row[kc] < 0 || !vr || vr->kind != JV_HAVOC || vr->ek != JEK_MAX ||
        !vr->es || vr->eprev != in[c]) return x;
    int32_t h = jb_fill_var(B, in, hw, c, kc, H);
    IrInstr *ep = g->def[vr->es->operands[0]->id];
    int32_t iv = jb_val(B, ep->operands[1]), sv = jb_val(B, vr->es->operands[1]), k0 = jb_ver(B, in[kc]), k1 = jb_ver(B, row[kc]);
    if (B->fail) return x;
    JCons cs[6]; JLT u[6][2];
    u[0][0].var = iv; u[0][0].c = 1;  u[0][1].var = k0; u[0][1].c = -1;     // i - k <= -1
    u[1][0].var = k0; u[1][0].c = 1;  u[1][1].var = iv; u[1][1].c = -1;     // k - i <= -1
    u[2][0].var = k1; u[2][0].c = 1;  u[2][1].var = k0; u[2][1].c = -1;     // k' - k <= 0
    u[3][0].var = k0; u[3][0].c = 1;  u[3][1].var = k1; u[3][1].c = -1;     // k - k' <= -2
    u[4][0].var = x;  u[4][0].c = 1;  u[4][1].var = h;  u[4][1].c = -1;     // P' - P <= 0
    u[5][0].var = x;  u[5][0].c = 1;  u[5][1].var = sv; u[5][1].c = -1;     // P' - s <= 0
    const __int128 rhs[6] = { -1, -1, 0, -2, 0, 0 };
    for (int d = 0; d < 6; d++)
        if (!jb_cons(B, u[d], 2, J_LE, rhs[d], &cs[d])) { B->fail = true; return x; }
    jb_orn(B, jb_str(B, "def ghost fill bb%lld", P, 0, 0), cs, 6);
    return x;
}
// C.7: at fill header H, wherever the max cell's version H makes is named: `k@H <= n - 1 | M@H <=
// P@H` (k at n or past it: the prefix is the whole array)
static void jb_fill_link(JB *B, int32_t x, const JVer *v) {
    JG *g = B->g;
    int32_t H = v->blk, c = v->cell;
    const JGhosts *G = jg_ghosts(g, H);
    int32_t kc = -1;
    for (int i = 0; G && i < G->n && kc < 0; i++) if (G->m[i].c[0] == c) kc = jg_fill_of(g, H, i);
    if (kc < 0) return;
    const int32_t *in = g->instate + (size_t)H * (size_t)g->ncells;
    const IrInstr *al = g->def[g->croot[c]];
    if (in[kc] < 0 || !al || al->op != IR_ALLOCA || !al->aux.alloca_ty) return;
    char hw[32]; snprintf(hw, sizeof hw, "head.bb%d", (int)H);
    int32_t p = jb_fill_var(B, in, hw, c, kc, H), k = jb_ver(B, in[kc]);
    if (B->fail) return;
    JCons cs[2]; JLT u0[1], u1[2];
    u0[0].var = k; u0[0].c = 1; u1[0].var = x; u1[0].c = 1; u1[1].var = p; u1[1].c = -1;
    if (!jb_cons(B, u0, 1, J_LE, (__int128)al->aux.alloca_ty->array_len - 1, &cs[0]) || !jb_cons(B, u1, 2, J_LE, 0, &cs[1])) { B->fail = true; return; }
    jb_orn(B, jb_str(B, "def ghost fill whole bb%lld", H, 0, 0), cs, 2);
}
// A form as linear terms over H's header variables (degree 1: cell versions; >= 2: the ghosts, each
// in H's list), into t (k the constant); false where a monomial is no ghost or t is full
static bool jb_form_terms(JB *B, int32_t H, const JGhosts *G, const JPoly *f, JLT *t, int *n, int cap, __int128 *k) {
    JG *g = B->g; char wh[32]; snprintf(wh, sizeof wh, "head.bb%d", (int)H);
    const int32_t *row = g->instate + (size_t)H * (size_t)g->ncells;
    *n = 0; *k = 0;
    for (int i = 0; i < f->n; i++) {
        if (f->m[i].d == 0) { *k += f->k[i]; continue; }
        if ((f->m[i].d >= 2 && jg_ghost_at(G, &f->m[i]) < 0) || *n == cap) return false;
        t[*n].var = jb_ghost_var(B, H, row, wh, &f->m[i]); t[*n].c = f->k[i]; (*n)++;
    }
    return !B->fail;
}
// Ghost i of H at the end of edge P, a fresh variable (recipe the product of P's versions): on a
// back edge EQUAL to the monomial's expansion over H's header variables (`def ghost`), or where a
// factor's version there is a join's in the loop, one expansion per choice of its alternatives,
// each with the factor's version equal to its choice (a disjunction, VC-wide only); on an edge from
// before the loop, the product where it is linear in the versions there: 0 where a factor's is an
// exact store of 0, else c*v where every factor's but one, v, is an exact store of a constant
// (mannadiv's y1*x2 entered as 0*x2); else nothing stated.
static int32_t jb_ghost_post(JB *B, int32_t H, int32_t P, int i) {
    JG *g = B->g;
    const JGhosts *G = jg_ghosts(g, H);
    if (!G || i < 0 || i >= G->n) { B->fail = true; return 0; }
    if (G->pop[i]) return jb_pop_post(B, H, P, G->m[i].c[0]);   // a POPCOUNT (C.6)
    if (jg_fill_of(g, H, i) >= 0) return jb_fill_post(B, H, P, G->m[i].c[0], jg_fill_of(g, H, i));   // a FILL (C.7)
    const JMono *m = &G->m[i];
    char wh[32]; snprintf(wh, sizeof wh, "bb%d", (int)P);
    const int32_t *row = g->outstate + (size_t)P * (size_t)g->ncells;
    int32_t x = jb_ghost_var(B, H, row, wh, m);
    if (B->fail) return x;
    JLT t[JPOLY_T + 1]; int n = 0; __int128 k = 0;
    if (jg_back_edge(g, P, H)) {
        JExp ex;
        if (!jg_expand(g, H, P, m, &ex) || (ex.n > 1 && B->jS >= 0)) return x;   // a disjunct holds no disjunction
        JConj *dis = ex.n > 1 ? JG_NEW(g, JConj, ex.n) : NULL;
        if (ex.n > 1 && !dis) { B->fail = true; return x; }
        for (int c = 0; c < ex.n; c++) {
            // the join factors' choices: version at P's end - its alternative = 0 (s31: mannadiv's y1)
            JCons cs[JPOLY_DEG + 1]; int nc = 0;
            for (int f = 0; ex.n > 1 && f < ex.nf; f++) {
                if (ex.alt[f].n < 2) continue;
                if (!jb_form_terms(B, H, G, &ex.alt[f].f[ex.pick[c][f]], t + 1, &n, JPOLY_T, &k)) return x;
                for (int q = 1; q <= n; q++) t[q].c = -t[q].c;
                t[0].var = jb_ver(B, g->outstate[(size_t)P * (size_t)g->ncells + (size_t)ex.fc[f]]); t[0].c = 1;
                if (!jb_cons(B, t, n + 1, J_EQ, k, &cs[nc++])) return x;
            }
            if (!jb_form_terms(B, H, G, &ex.e[c], t + 1, &n, JPOLY_T, &k)) return x;
            for (int q = 1; q <= n; q++) t[q].c = -t[q].c;
            t[0].var = x; t[0].c = 1;                          // x - expansion = const
            if (ex.n == 1) { jb_atom(B, jb_str(B, "def ghost %lld bb%lld", i, P, 0), t, n + 1, J_EQ, k); return x; }
            if (!jb_cons(B, t, n + 1, J_EQ, k, &cs[nc++])) return x;
            if (!(dis[c].c = JG_NEW(g, JCons, nc))) { B->fail = true; return x; }
            dis[c].nc = nc; memcpy(dis[c].c, cs, sizeof *cs * (size_t)nc);
        }
        JHyp *h = jb_hyp(B, jb_str(B, "def ghost %lld bb%lld", i, P, 0));
        if (h) { h->disj = true; h->ndis = ex.n; h->dis = dis; }
        return x;
    }
    __int128 prod = 1; int32_t v1 = -1; bool zero = false, lin = true, fit = true;
    for (int q = 0; q < m->d; q++) {
        int32_t ver = row[m->c[q]]; __int128 c;
        const JVer *vr = ver >= 0 ? &g->ver[ver] : NULL;
        if (vr && vr->kind == JV_STORE && jg_store_exact(vr) && vr->stored && jg_const_of(g, vr->stored, &c)) {
            if (c == 0) zero = true;
            else if (fit) fit = jg_mul_ok(prod, c, &prod);
        } else if (ver >= 0 && v1 < 0) v1 = ver;                // the one factor that is not a constant
        else lin = false;                                       // a second (x*x), or one with no version
    }
    if (!zero && (!lin || !fit)) return x;
    t[0].var = x; t[0].c = 1; n = 1;
    if (!zero && v1 >= 0) { t[1].var = jb_ver(B, v1); t[1].c = -prod; n = 2; }
    jb_atom(B, jb_str(B, "def ghost %lld bb%lld entry", i, P, 0), t, n, J_EQ, zero || v1 >= 0 ? 0 : prod);
    return x;
}
// A checked product's DEFINITION as its form, in the loop of its innermost header H, where the form
// has a monomial of degree >= 2 and each such is one of H's ghosts: m - (its terms) = constant.
// Whether header H's ghosts are named by anything these VCs are about: a claim at H with a GHOST
// term, a ranking at H with one (jgen_func marks it first), or the ghost paths asked of H
// (jgen_paths). A product's ghost form (jb_ghost_def) is stated only there. Elsewhere its ghost is
// a fresh variable nothing else constrains, so the definition only grew the VC: termination-nla's
// ps3, a loop with three products and no ghost named anywhere, spent 595e6 -> 772e6 of finder work
// on it and lost its ranking to the meter.
static bool jg_ghost_named(JG *g, int32_t H) {
    if (H < 0 || H >= g->nb) return false;
    if (!g->gnamed) {                                        // the region is not zeroed
        if (!(g->gnamed = JG_NEW(g, uint8_t, g->nb))) return true;   // no room to ask: state it
        for (int32_t h = 0; h < g->nb; h++) g->gnamed[h] = 0;
        for (int32_t c = 0; c < g->ncl; c++)
            for (int32_t k = 0; k < g->cl[c].nt; k++)
                if (g->cl[c].tk[k] == JTERM_GHOST && g->cl[c].blk >= 0 && g->cl[c].blk < g->nb) g->gnamed[g->cl[c].blk] = 1;
    }
    return g->gnamed[H] != 0;
}
static void jg_ghost_name(JG *g, int32_t H) { if (jg_ghost_named(g, H) || !g->gnamed || H < 0 || H >= g->nb) return; g->gnamed[H] = 1; }
static void jb_ghost_def(JB *B, int32_t x, IrInstr *d, int32_t id) {
    JG *g = B->g;
    if (g->defblk[id] < 0) return;
    int32_t H = jg_inner_head(g, g->defblk[id]);
    if (H < 0 || !jg_ghost_named(g, H)) return;
    const JGhosts *G = jg_ghosts(g, H);
    const JPoly *f = G && G->n ? jg_form(g, H, d->result, 0) : NULL;
    bool deg2 = false;
    for (int i = 0; f && i < f->n; i++) deg2 |= f->m[i].d >= 2;
    if (!deg2) return;
    JLT t[JPOLY_T + 1]; int n = 0; __int128 k = 0;
    if (!jb_form_terms(B, H, G, f, t + 1, &n, JPOLY_T, &k)) return;
    for (int q = 1; q <= n; q++) t[q].c = -t[q].c;
    t[0].var = x; t[0].c = 1;
    jb_atom(B, jb_str(B, "def %%v%lld ghost", id, 0, 0), t, n + 1, J_EQ, k);
}
static int32_t jb_part_term(JB *B, int32_t ver);
static int32_t jb_cterm(JB *B, int32_t key, uint8_t tk, const int32_t *row, int32_t H, int32_t arg) {
    JG *g = B->g;
    if (tk == JTERM_GHOST) {                                   // jg_ghost_ok has checked it
        const int32_t *in = g->instate + (size_t)H * (size_t)g->ncells;
        if (row == in) {
            char wh[32]; snprintf(wh, sizeof wh, "head.bb%d", (int)H); const JGhosts *G = jg_ghosts(g, H);
            if (jg_fill_of(g, H, arg) >= 0) return jb_fill_var(B, in, wh, G->m[arg].c[0], jg_fill_of(g, H, arg), H);   // C.7
            return G->pop[arg] ? jb_pop_var(B, in, wh, G->m[arg].c[0]) : jb_ghost_var(B, H, in, wh, &G->m[arg]);
        }
        return jb_ghost_post(B, H, (int32_t)((row - g->outstate) / g->ncells), arg);
    }
    if (tk == JTERM_MOD) return jb_mod(B, jb_term(B, key, JTERM_VALUE, row), arg);   // jg_mod_ok has checked it
    if (tk == JTERM_HEAD)                                      // jg_claims_ok has checked b has one
        return jb_ver(B, g->instate[(size_t)jg_head_of(g, H) * (size_t)g->ncells + (size_t)g->cell[key]]);
    if (tk != JTERM_ENTRY) return jb_term(B, key, tk, row);
    int32_t E = jg_entry_pred(g, H);                         // a slice cell's: its length (C.1)
    return jb_part_term(B, g->outstate[(size_t)E * (size_t)g->ncells + (size_t)jg_key_cell(g, key)]);
}
// A cut-point claim of the function being generated (block ids are per function: another
// function's claim at the same id is none of this one's).
static bool jg_mine(const JG *g, const JClaim *c) { return c->blk >= 0 && (!c->fn || c->fn == g->f); }
static bool jg_same_module(const IrFunc *a, const IrFunc *b) {
    return (!a->src_file && !b->src_file) || (a->src_file && b->src_file && !strcmp(a->src_file, b->src_file));
}
// Parameter `key` of h: its position, or -1.
static int jg_param_at(const IrFunc *h, int32_t key) {
    int k = 0;
    for (const IrParam *p = h->params; p; p = p->next, k++) if (p->value && p->value->id == key) return k;
    return -1;
}
// A value landing in a slot of type `to` keeps its value: the same integer type (no conversion), or
// a landing whose obligation the generator owes there (jg_land), which a program reaching past it
// has kept, the value in range. A landing is never waived, inside `unsafe` either (uw1).
static bool jg_lands_exact(const IrType *from, const IrType *to) {
    return jg_is_int(from) && jg_is_int(to);
}
// The claims about a version a join or a header makes, stated where the version is: VC-wide, or
// inside the current disjunct when the version is local to its path. Each once per place (a claim
// of several terms is reached from each).
static int32_t jg_each_cells(JG *g, int32_t key, int32_t *cells);   // below
static void jb_claims(JB *B, const JVer *v) {
    JG *g = B->g;
    int32_t at = B->jS >= 0 ? B->dgen : -1;
    for (int32_t ci = g->cfirst[v->blk]; ci >= 0 && !B->fail; ci = g->cnext[ci]) {
        const JClaim *c = &g->cl[ci];
        if (B->cst[ci] == at) continue;
        bool about = false;
        int32_t ec[JELEM_MAXN], en = 0, ek = -1, gk = -1;         // an EACH term: its elements' cells;
        for (int k = 0; k < c->nt; k++) {                         // an UPTO term: the guard
            if (c->tk[k] == JTERM_EACH) {
                ek = k; en = jg_each_cells(g, c->key[k], ec);
                for (int32_t q = 0; q < en; q++) if (ec[q] >= 0 && ec[q] == v->cell) about = true;
            } else if (c->tk[k] == JTERM_GHOST) {                 // a product: any of its factors (s31)
                const JMono *m = &jg_ghosts(g, c->blk)->m[c->targ[k]];
                for (int q = 0; q < m->d; q++) if (m->c[q] == v->cell) about = true;
            } else {
                if (c->tk[k] == JTERM_UPTO) gk = k;
                if (jg_key_cell(g, c->key[k]) == v->cell) about = true;
            }
        }
        if (!about) continue;
        if (gk >= 0 && B->jS >= 0) continue;                      // a disjunct holds no disjunction
        B->cst[ci] = at;
        const int32_t *row = g->instate + (size_t)c->blk * (size_t)g->ncells;
        const char *o = jb_str(B, "claim bb%lld #%lld", c->blk, ci, 0);
        for (int32_t q = 0; q < (ek >= 0 ? en : 1) && !B->fail; q++) {   // an EACH claim: every element cell
            if (ek >= 0 && ec[q] < 0) continue;
            JLT t[JCLAIM_MAXT]; int n = 0;
            for (int k = 0; k < c->nt; k++) {
                if (k == gk) continue;
                t[n].var = k == ek ? jb_ver(B, row[ec[q]]) : jb_cterm(B, c->key[k], c->tk[k], row, c->blk, c->targ[k]);
                t[n].c = c->coef[k]; n++;
            }
            if (gk < 0) { jb_atom(B, o, t, n, J_LE, c->rhs); continue; }
            // guarded: g <= k, or the sum (element q's instance of `for each k < g`)
            JCons cs[2]; JLT u[1];
            u[0].var = jb_term(B, c->key[gk], JTERM_VALUE, row); u[0].c = 1;
            if (!jb_cons(B, u, 1, J_LE, q, &cs[0]) || !jb_cons(B, t, n, J_LE, c->rhs, &cs[1])) { B->fail = true; break; }
            jb_or2(B, jb_str(B, "claim bb%lld #%lld upto", c->blk, ci, 0), cs, 1, 1);   // the finder keys on "upto"
        }
    }
    // a guarded CUT-POINT claim about it (s30): `not a guard | not when | sum <= rhs`, each term as a
    // claim's at its block; VC-wide only (a disjunct holds no disjunction), once a VC (gst -1)
    for (int32_t gi = 0; gi < g->ngc && B->jS < 0 && !B->fail; gi++) {
        const JGuardClaim *c = &g->gc[gi];
        if (!c->cut || c->fn != g->f || c->blk != v->blk || B->gst[gi] == -1) continue;
        bool about = false;
        for (int k = 0; k < c->nt; k++) if (c->key[k] >= 0 && c->key[k] < g->nv && g->cell[c->key[k]] == v->cell) about = true;
        if (!about) continue;
        B->gst[gi] = -1;
        const int32_t *row = g->instate + (size_t)c->blk * (size_t)g->ncells;
        JCons cs[2 * JGUARD_MAXP + 2]; int n = 0; JLT t[JCLAIM_MAXT];
        for (int k = 0; k < c->ng; k++) {
            int32_t pv = jb_val(B, jg_value(g, c->gkey[k]));
            JLT w[1];
            w[0].var = pv; w[0].c = 1;  if (!jb_cons(B, w, 1, J_LE, c->gval[k] - 1, &cs[n++])) return;
            w[0].var = pv; w[0].c = -1; if (!jb_cons(B, w, 1, J_LE, -c->gval[k] - 1, &cs[n++])) return;
        }
        if (c->when.nt) {                                         // not when: -w <= -r - 1
            for (int k = 0; k < c->when.nt; k++) { t[k].c = -c->when.coef[k]; t[k].var = jb_cterm(B, c->when.key[k], c->when.tk[k], row, c->blk, 0); }
            if (B->fail || !jb_cons(B, t, c->when.nt, J_LE, -c->when.rhs - 1, &cs[n++])) return;
        }
        for (int k = 0; k < c->nt; k++) { t[k].c = c->coef[k]; t[k].var = jb_cterm(B, c->key[k], c->tk[k], row, c->blk, 0); }
        if (B->fail || !jb_cons(B, t, c->nt, J_LE, c->rhs, &cs[n++])) return;
        jb_orn(B, jb_str(B, "claim bb%lld guarded #%lld", c->blk, gi, 0), cs, n);
    }
}
// MAX_LEN(T) for a slice of type `st` (P2.4, D1 A3): ISIZE_MAX / sizeof(T), with sizeof(T) its
// byte width for an integer element and 1 otherwise, which only weakens the bound. ONE function
// for the fact every reader of a length is given (jb_state) and for the `objsize` obligation every
// MAKE_SLICE owes: the fact is sound only while the two agree.
static int64_t jg_len_max(const IrType *st) {
    int64_t es = 1;
    if (st && st->elem && st->elem->kind == IRT_INT) es = st->elem->bits >= 8 ? st->elem->bits / 8 : 1;
    return INT64_MAX / es;
}
// A WRAPPING x + y or x - y (`+%`, `-%`, or unsigned arithmetic inside `unsafe`): the interpreter
// computes s = x +- y exactly and lands it once in the result's w bits (ii_settle, it_wrap), so the
// result is s - k*2^w for the one k that puts it in the result's range. Over the operands' type
// ranges (facts, licensed by their own obligations; a constant's range is its value) s lies in
// [slo, shi], which leaves at most three k; with the result's own range that disjunction pins it.
// Inside a join's disjunct, which holds no disjunction, the one case its path took (R7 enumerates
// a path per case, s5) or, with none, nothing; nothing when the result is not an integer of at most
// 64 bits.
// Is d such a wrapping ADD or SUB?
static bool jg_wrap_op(const IrInstr *d) {
    if ((d->op != IR_ADD && d->op != IR_SUB && d->op != IR_MUL) || d->n_operands < 2 || !d->result || !d->result->type) return false;
    if (!jg_is_int(d->operands[0]->type) || !jg_is_int(d->operands[1]->type)) return false;
    if (d->op == IR_MUL) return d->wrap == IR_WRAP_MODULAR;  // `*%` (jg_wrap_ks: by one constant, |c| <= 3)
    return d->wrap == IR_WRAP_MODULAR || (d->unchecked && !d->result->type->is_signed && d->wrap == IR_WRAP_CHECK);
}
// Its cases: k from klo to khi (one to three), M = 2^w, the result's range rr. False where none is
// stated.
static bool jg_wrap_ks(JG *g, const IrInstr *d, __int128 *klo, __int128 *khi, __int128 *M, JRange *rr) {
    JRange ra, rb;
    const IrType *rt = d->result ? d->result->type : NULL;
    if (!rt || rt->kind != IRT_INT || rt->bits < 1 || rt->bits > 64) return false;
    if (!jg_range(d->operands[0]->type, &ra) || !jg_range(d->operands[1]->type, &rb)) return false;
    // a constant operand's range is its value: `i +% 1` on a u8 has an i32 literal, whose type
    // range alone would leave thousands of k (Main Compiler Work)
    __int128 cv;
    if (jg_const_of(g, d->operands[0], &cv)) ra.lo = ra.hi = cv;
    if (jg_const_of(g, d->operands[1], &cv)) rb.lo = rb.hi = cv;
    rr->lo = jg_width_lo(rt); rr->hi = jg_width_hi(rt); rr->has_ne = false;
    *M = (__int128)1 << rt->bits;
    __int128 slo = d->op == IR_ADD ? ra.lo + rb.lo : ra.lo - rb.hi, shi = d->op == IR_ADD ? ra.hi + rb.hi : ra.hi - rb.lo;
    if (d->op == IR_MUL) {                                     // `c *% y`: s = c*y over y's range, one constant
        __int128 c; JRange o;                                  // factor c, |c| <= 3 (three cases at most), as
        bool k0 = jg_const_of(g, d->operands[0], &c);          // interp.h wraps the exact product into the type
        if (k0) o = rb; else if (jg_const_of(g, d->operands[1], &c)) o = ra; else return false;
        if (k0 && jg_const_of(g, d->operands[1], &cv)) return false;   // both constant: a number (jg_wrap_product)
        if (c > 3 || c < -3) return false;
        slo = c >= 0 ? c * o.lo : c * o.hi; shi = c >= 0 ? c * o.hi : c * o.lo;
    }
    // r = s - k*M in [rr.lo, rr.hi]: k from ceil((slo - rr.hi) / M) to floor((shi - rr.lo) / M)
    __int128 lo = slo - rr->hi, hi = shi - rr->lo;
    lo = lo >= 0 ? (lo + *M - 1) / *M : -((-lo) / *M);
    hi = hi >= 0 ? hi / *M : -((-hi + *M - 1) / *M);
    *klo = lo; *khi = hi;
    return hi >= lo && hi - lo <= 2;                           // three cases at most (a w-bit sum)
}
// jb_wrap's terms, r - x -+ y or r - c*y: built afresh for every jb_cons, which sorts and merges
// the array in place
static void jb_wrap_terms(JLT *t, int32_t x, int32_t xa, int32_t xb, IrOp op, int32_t my, __int128 mc) {
    t[0].var = x; t[0].c = 1;
    if (op == IR_MUL) { t[1].var = my; t[1].c = -mc; return; }
    t[1].var = xa; t[1].c = -1; t[2].var = xb; t[2].c = op == IR_ADD ? -1 : 1;
}
// Inside a join's disjunct whose path took no case of a wrapping op (jb_join_wraps splits a path
// only on the ops its stores are made of; MCW: wise's `(y -% x) > 2` in a loop's guard, aaron3-1's
// `tx +% z`): one case all the same, as jb_wrapto states a wrapped cast, r - x -+ y + k*M = 0 with
// r in its type's width and k a fresh integer (`wrapk.%v<id>`, its recipe (x +- y - r) / M; one per
// VC, the same r and operands wherever it is described). Exact: one k satisfies it for any operands.
static void jb_wrap_k(JB *B, int32_t x, const IrInstr *d, int32_t id, int32_t xa, int32_t xb, int32_t my, __int128 mc, int nt,
                      __int128 M, const JRange *rr, const char *origin) {
    char nm[48]; snprintf(nm, sizeof nm, "wrapk.%%v%d", (int)id);
    int32_t k = -1;
    for (int32_t v = 0; v < B->nvars && k < 0; v++) if (B->kind[v] == 3 && !strcmp(B->names[v], nm)) k = v;
    if (k < 0) {                                               // its recipe: the exact op's value less r, over M
        JLT r[3];
        jb_wrap_terms(r, x, xa, xb, d->op, my, mc);
        for (int i = 0; i < nt; i++) r[i].c = -r[i].c;
        k = jb_fresh(B, "wrapk", id, r, nt, M);
        if (B->fail) return;
    }
    JLT t[4];
    jb_wrap_terms(t, x, xa, xb, d->op, my, mc);
    t[nt].var = k; t[nt].c = M;
    jb_atom(B, origin, t, nt + 1, J_EQ, 0);                    // r - x -+ y + k*M = 0
    JLT u[1]; u[0].var = x; u[0].c = 1; jb_atom(B, origin, u, 1, J_LE, rr->hi);
    u[0].var = x; u[0].c = -1; jb_atom(B, origin, u, 1, J_LE, -rr->lo);
}
// A wrapping product of two CONSTANTS is a number: the exact product brought once into the result's w bits, as
// interp.h does. w <= 64, and a product mod 2^w is that of its factors mod 2^64: no factor is too large.
static bool jg_wrap_product(JG *g, const IrInstr *d, __int128 *v) {
    const IrType *rt = d->result ? d->result->type : NULL; __int128 a, b;
    if (d->op != IR_MUL || !rt || rt->kind != IRT_INT || rt->bits < 1 || rt->bits > 64) return false;
    if (!jg_const_of(g, d->operands[0], &a) || !jg_const_of(g, d->operands[1], &b)) return false;
    *v = (__int128)((uint64_t)a * (uint64_t)b) & (((__int128)1 << rt->bits) - 1);
    if (*v > jg_width_hi(rt)) *v -= (__int128)1 << rt->bits;
    return true;
}
static void jb_wrap(JB *B, int32_t x, const IrInstr *d, int32_t id) {
    JRange rr; __int128 klo, khi, M;
    if (jg_wrap_product(B->g, d, &M)) {
        JLT u[1]; u[0].var = x; u[0].c = 1; jb_atom(B, jb_str(B, "def %%v%lld mul.wrap", id, 0, 0), u, 1, J_EQ, M);
        return;
    }
    if (!jg_wrap_ks(B->g, d, &klo, &khi, &M, &rr)) return;
    bool taken = false, nocase = false;                        // a case the disjunct's path took, or none
    if (B->jS >= 0 && klo != khi) {
        int32_t q = -1;
        for (int32_t i = 0; i < B->nw; i++) if (B->wid[i] == id) q = i;
        if (q < 0) nocase = true;
        else { klo = khi = B->wk[q]; taken = true; }
    }
    int32_t xa = jb_val(B, d->operands[0]), xb = jb_val(B, d->operands[1]);
    const char *origin = jb_str(B, d->op == IR_ADD ? "def %%v%lld add.wrap" : d->op == IR_SUB ? "def %%v%lld sub.wrap" : "def %%v%lld mul.wrap", id, 0, 0);
    // r - x -+ y, or r - c*y for `c *% y` (c the constant operand); REBUILT before each jb_cons, which
    // sorts and merges the array in place (`y +% y` leaves one term: a reused array is stale)
    JLT t[3]; int nt = 3; __int128 mc = 0; int32_t my = -1;
    if (d->op == IR_MUL) {
        bool k0 = jg_const_of(B->g, d->operands[0], &mc);
        if (!k0 && !jg_const_of(B->g, d->operands[1], &mc)) return;
        my = k0 ? xb : xa; nt = 2;
    }
    if (nocase) { jb_wrap_k(B, x, d, id, xa, xb, my, mc, nt, M, &rr, origin); return; }
    jb_wrap_terms(t, x, xa, xb, d->op, my, mc);
    if (klo == khi) {                                          // one case: exact
        jb_atom(B, origin, t, nt, J_EQ, -klo * M);
        if (taken) {                                           // with its guard: r within its range
            JLT u[1]; u[0].var = x; u[0].c = 1; jb_atom(B, origin, u, 1, J_LE, rr.hi);
            u[0].var = x; u[0].c = -1; jb_atom(B, origin, u, 1, J_LE, -rr.lo);
        }
        return;
    }
    JHyp *h = jb_hyp(B, origin);
    if (!h) return;
    int32_t nd = (int32_t)(khi - klo + 1);
    h->disj = true; h->ndis = nd;
    if (!(h->dis = JG_NEW(B->g, JConj, nd))) { B->fail = true; return; }
    for (int32_t k = 0; k < nd; k++) {                         // r - x -+ y = -k*M
        if (!(h->dis[k].c = JG_NEW(B->g, JCons, 1))) { B->fail = true; return; }
        h->dis[k].nc = 1;
        jb_wrap_terms(t, x, xa, xb, d->op, my, mc);
        jb_cons(B, t, nt, J_EQ, -(klo + k) * M, &h->dis[k].c[0]);
    }
}
// A load from a module constant TABLE (an ALLOCA with data: the static read-only object whose
// only writer is its initialiser, ir.h's seal) by a checked index: at a constant index k, the
// element's value; at any other, where the table has at most JELEM_MAXN elements, the one the
// index names (`or { i = k , v = vals[k] | ... }`, R7), else between its least and greatest.
// An element is read by its type (a u64 above 2^63 is stored as a negative int64).
static __int128 jg_table_val(const IrData *t, int32_t k) {
    const IrType *e = t->type ? t->type->elem : NULL;
    return e && e->kind == IRT_INT && !e->is_signed && e->bits == 64 ? (__int128)(uint64_t)t->vals[k] : (__int128)t->vals[k];
}
static void jb_table_load(JB *B, int32_t x, const IrInstr *ld, int32_t id) {
    JG *g = B->g;
    IrValue *a = ld->n_operands ? ld->operands[0] : NULL;
    IrInstr *ep = a && a->id >= 0 && a->id < g->nv ? g->def[a->id] : NULL;
    if (!ep || ep->op != IR_ELEM_PTR || ep->n_operands < 2 || ep->unchecked || !ep->operands[0]) return;
    IrValue *bv = ep->operands[0];
    IrInstr *ad = bv->id >= 0 && bv->id < g->nv ? g->def[bv->id] : NULL;
    const IrData *t = ad && ad->op == IR_ALLOCA ? ad->data : NULL;
    if (!t || t->n < 1 || !t->vals || !t->type || !t->type->elem || t->type->elem->kind != IRT_INT ||
        !ld->result || !ld->result->type || ld->result->type->kind != IRT_INT) return;
    __int128 k;
    if (jg_const_of(g, ep->operands[1], &k)) {
        if (k >= 0 && k < t->n) jb_defk(B, x, NULL, 0, jg_table_val(t, (int32_t)k), jb_str(B, "def %%v%lld table", id, 0, 0));
        return;
    }
    if (t->n <= JELEM_MAXN && B->jS < 0) {
        int32_t xi = jb_val(B, ep->operands[1]);
        JHyp *h = jb_hyp(B, jb_str(B, "def %%v%lld table", id, 0, 0));
        if (!h) return;
        h->disj = true; h->ndis = t->n;
        if (!(h->dis = JG_NEW(g, JConj, t->n))) { B->fail = true; return; }
        for (int32_t q = 0; q < t->n && !B->fail; q++) {
            JConj *cj = &h->dis[q];
            cj->nc = 2;
            if (!(cj->c = JG_NEW(g, JCons, 2))) { B->fail = true; return; }
            JLT u[1];
            u[0].var = xi; u[0].c = 1; jb_cons(B, u, 1, J_EQ, q, &cj->c[0]);
            u[0].var = x; u[0].c = 1; jb_cons(B, u, 1, J_EQ, jg_table_val(t, q), &cj->c[1]);
        }
        return;
    }
    JRange r; r.lo = r.hi = jg_table_val(t, 0); r.has_ne = false; r.ne = 0;
    for (int32_t q = 1; q < t->n; q++) { __int128 v = jg_table_val(t, q); if (v < r.lo) r.lo = v; if (v > r.hi) r.hi = v; }
    jb_range(B, x, &r, jb_str(B, "def %%v%lld table", id, 0, 0));
}
// A value WRAPPED into an integer type of w <= 64 bits, as interp.h's it_wrap makes it (a modular
// cast: a `%` one, and inside `unsafe` every integer cast, I.69, I.185): x = v - k*2^w with x within
// the type's width, k a fresh integer (its recipe (v - x) / 2^w for a run-time check). One case,
// so it may stand inside a join's disjunct too; where v fits, k is 0.
static void jb_wrapto(JB *B, int32_t x, int32_t xv, const IrType *t, const char *what, int32_t id, const char *origin) {
    if (!t || t->kind != IRT_INT || t->bits < 1 || t->bits > 64) return;
    __int128 M = (__int128)1 << t->bits;
    JLT r[2]; r[0].var = xv; r[0].c = 1; r[1].var = x; r[1].c = -1;
    int32_t k = jb_fresh(B, what, id, r, 2, M);                // `what` keeps a version's k apart from a value's
    if (B->fail) return;
    JLT u[3];
    u[0].var = x; u[0].c = 1; u[1].var = xv; u[1].c = -1; u[2].var = k; u[2].c = M;
    jb_atom(B, origin, u, 3, J_EQ, 0);                         // x - v + k*M = 0
    JRange w; w.lo = jg_width_lo(t); w.hi = jg_width_hi(t); w.has_ne = false;
    jb_range(B, x, &w, origin);
}
// MONOTONE products (`i*w + j < h*w`): beside p = a*c, an earlier checked product q = b*c of the
// same variable c >= 0, its definition dominating p's (so at p, q is the product of the b and c
// current there), gives a <= b - 1 -> p <= q - c and a >= b + 1 -> p >= q + c, since (b - a)*c >= c
// there; both products exact, a checked one completing only within its type. At most JMONO_MAX
// such q per p, the first in block order: each is two disjunctions, which the finder pays for
// (it flattens them by "mul.mono", an interface).
enum { JMONO_MAX = 2 };
// Is integer value v >= 0 wherever the program runs: by its type (unsigned, or a bool), as the VC
// states every value's range, or by its static range. A hull's case that only a negative operand
// takes (`y <= -1` in an AND's) is then refuted, and its other case is stated plainly: a join's case
// is a conjunction, which keeps a plain fact and drops a disjunction (MCW's and_in_branch repro).
// The key a join's split on an AND's operand k is told by (s16; jg_and_case).
static int32_t jg_and_key(int32_t id, int k) { return -(2 + 2 * id + k); }
static bool jg_nonneg(JG *g, IrValue *v, JRange *r) {
    if (v && v->type && (v->type->kind == IRT_BOOL || (v->type->kind == IRT_INT && !v->type->is_signed))) return true;
    return jg_static_range(g, v, r, 0) && r->lo >= 0;
}
// bf1: is v 0 or 1, a bool or an integer whose static range is inside [0, 1]?
static bool jg_bit01(JG *g, IrValue *v);
// bt1: does d's result type hold every value of operand k (its static range)? A bitwise rule of the
// integers is d's only then (jr_bit). And does operand k MASK an `and` d (jr_masks)?
static bool jg_bit_in(JG *g, const IrInstr *d, int k) {
    JRange r, t;
    return d->result && jg_width_range(d->result->type, &t) && jg_static_range(g, d->operands[k], &r, 0) && jr_in(&r, &t);
}
static bool jg_bit_masks(JG *g, const IrInstr *d, int k) {
    JRange r, t;
    return d->result && jg_width_range(d->result->type, &t) && jg_static_range(g, d->operands[k], &r, 0) && jr_masks(&r, &t);
}
static bool jg_bit01(JG *g, IrValue *v) {
    JRange r;
    if (v && v->type && v->type->kind == IRT_BOOL) return true;
    return v && jg_static_range(g, v, &r, 0) && r.lo >= 0 && r.hi <= 1;
}
// bf1: an `and` or an `xor` of two values that are each 0 or 1, by the facets of its truth table's
// hull, which are EXACT on 0/1 points: x = a & b is x <= a, x <= b (and.hull states those) and
// x >= a + b - 1; x = a ^ b is x <= a + b (xor.sum), x >= a - b, x >= b - a and x <= 2 - a - b.
// An `or` needs none past or.sum (x <= a + b, a <= x, b <= x). A condition is then read whole:
// `(c and x > 0) or x > 10` and `!c or x > 10` (`!c` is `c ^ 1`) were E012 at a call that met
// them, each `and` or `!` a value between its bounds only; E148's exact path owes `and(0 <= i,
// i < len)` for an index that is no bare usize, never proved before.
static void jb_bit01(JB *B, int32_t x, const IrInstr *d, int32_t id) {
    JG *g = B->g;
    if (d->n_operands < 2 || !jg_bit01(g, d->operands[0]) || !jg_bit01(g, d->operands[1]) || !jg_bit_in(g, d, 0) || !jg_bit_in(g, d, 1)) return;
    int32_t a = jb_val(B, d->operands[0]), b = jb_val(B, d->operands[1]);
    if (B->fail || a == x || b == x) return;
    const char *o = jb_str(B, d->op == IR_AND ? "def %%v%lld and.01" : "def %%v%lld xor.01", id, 0, 0);
    JLT u[3];                                                  // fresh each time: jb_atom sorts and merges
    if (d->op == IR_AND) {
        u[0].var = x; u[0].c = -1; u[1].var = a; u[1].c = 1; u[2].var = b; u[2].c = 1;
        jb_atom(B, o, u, 3, J_LE, 1);                          // a + b - x <= 1
        return;
    }
    u[0].var = x; u[0].c = -1; u[1].var = a; u[1].c = 1; u[2].var = b; u[2].c = -1;
    jb_atom(B, o, u, 3, J_LE, 0);                              // a - b - x <= 0
    u[0].var = x; u[0].c = -1; u[1].var = a; u[1].c = -1; u[2].var = b; u[2].c = 1;
    jb_atom(B, o, u, 3, J_LE, 0);                              // b - a - x <= 0
    u[0].var = x; u[0].c = 1; u[1].var = a; u[1].c = 1; u[2].var = b; u[2].c = 1;
    jb_atom(B, o, u, 3, J_LE, 2);                              // x + a + b <= 2
}
// bw1: EXACT bitwise facts, each the interpreter's arithmetic on the values' two's complement
// (sign extension commutes with &, |, ^; a value of the operand's type is that type's integer):
// 1. both operands one value (a constant, a one-point static range): the value of the result;
// 2. `x & m`, m = 2^k - 1 a non-negative constant its type holds (bt1): x mod 2^k, floored (x = 2^k*q + r, 0 <= r <
//    2^k, q fresh), whatever x's sign: the low k bits ARE x mod 2^k in two's complement;
// 3. `a | b` with a in [0, 2^s) (its static range) and b's low s bits 0 (b = y << s' with s' >= s,
//    or a product by a constant multiple of 2^s, checked or wrapping): a + b, the bits disjoint,
//    where the type holds both (bt1; it then holds a + b).
// `r = 3 & -7` asserted 1, and ML-KEM's byte round trip `b = c0 | (c1 << 4)`, `b & 15 == c0`,
// were E012: an `and` was between bounds, an `or` between its operands and their sum.
static bool jg_one_value(JG *g, IrValue *v, __int128 *out) {
    JRange r;
    if (jg_const_of(g, v, out)) return true;
    if (!v || !jg_static_range(g, v, &r, 0) || r.lo != r.hi) return false;
    *out = r.lo; return true;
}
static int jg_low_zero_bits(JG *g, IrValue *v) {                // how many low bits of v are surely 0
    IrInstr *d = v && v->id >= 0 && v->id < g->nv ? g->def[v->id] : NULL;
    __int128 k;
    if (!d || d->n_operands < 2) return 0;
    if (d->wrap == IR_WRAP_SATURATE) return 0;                  // bt1: the type's maximum, its low bits 1
    if (d->op == IR_SHL && jg_const_of(g, d->operands[1], &k) && k >= 0 && k <= 63) return (int)k;
    if (d->op == IR_MUL) {
        for (int q = 0; q < 2; q++)
            if (jg_const_of(g, d->operands[q], &k) && k != 0) {
                int z = 0;
                while (z < 63 && !(k & 1)) { k >>= 1; z++; }
                return z;
            }
    }
    return 0;
}
static bool jb_bits_exact(JB *B, int32_t x, const IrInstr *d, int32_t id) {   // true: stated, nothing more needed
    JG *g = B->g;
    if (d->n_operands < 2 || !jg_is_int(d->operands[0]->type) || !jg_is_int(d->operands[1]->type)) return false;
    __int128 a, b;
    if (jg_one_value(g, d->operands[0], &a) && jg_one_value(g, d->operands[1], &b)) {   // 1.
        __int128 v = d->op == IR_AND ? (a & b) : d->op == IR_OR ? (a | b) : (a ^ b);
        JRange tr;
        if (!d->result || !jg_range(d->result->type, &tr) || v < tr.lo || v > tr.hi) return false;
        jb_defk(B, x, NULL, 0, v, jb_str(B, "def %%v%lld bits.const", id, 0, 0));
        return true;
    }
    if (d->op == IR_AND) {                                      // 2.
        for (int q = 0; q < 2; q++) {
            __int128 m;
            if (!jg_const_of(g, d->operands[q], &m) || m < 1 || (m & (m + 1)) != 0 || !jg_bit_in(g, d, q)) continue;
            int32_t xv = jb_val(B, d->operands[1 - q]);
            JLT r[2]; r[0].var = xv; r[0].c = 1; r[1].var = x; r[1].c = -1;
            int32_t qv = jb_fresh(B, "quot", id, r, 2, m + 1);
            if (B->fail) return true;
            jb_divmod(B, xv, qv, x, m + 1, false, true, jb_str(B, "def %%v%lld and.low", id, 0, 0));
            return true;
        }
        return false;
    }
    if (d->op == IR_OR && jg_bit_in(g, d, 0) && jg_bit_in(g, d, 1)) {   // 3.
        for (int q = 0; q < 2; q++) {
            JRange ra;
            int z = jg_low_zero_bits(g, d->operands[1 - q]);
            if (z < 1 || !jg_static_range(g, d->operands[q], &ra, 0) || ra.lo < 0 || ra.hi >= ((__int128)1 << z)) continue;
            JLT t[2]; t[0].var = jb_val(B, d->operands[q]); t[0].c = 1; t[1].var = jb_val(B, d->operands[1 - q]); t[1].c = 1;
            if (t[0].var == t[1].var || t[0].var == x || t[1].var == x) return false;
            jb_def(B, x, t, 2, jb_str(B, "def %%v%lld or.disjoint", id, 0, 0));
            return true;
        }
    }
    return false;
}
// dr1: the PARTNER of a division or remainder by the constant c: the other of the pair (SDIV with
// SREM, UDIV with UREM) of the same operand x by c, whose definition dominates d's (earlier in d's
// block, or in a block that dominates it), so its value is current wherever d's is named. Its
// result, or NULL. A truncating division is a function of x, so the pair is ONE (q, m) with x =
// c*q + m: `(x / 7) * 7 + x % 7 == x` was refused after 60 s, the quotient of x % 7 a fresh
// variable unrelated to x / 7's, and the identity owed a split over its values. |c| >= 2: by -1 a
// signed quotient may overflow.
static IrValue *jg_divrem_partner(JG *g, const IrInstr *d, __int128 c) {
    IrOp want = d->op == IR_SDIV ? IR_SREM : d->op == IR_SREM ? IR_SDIV : d->op == IR_UDIV ? IR_UREM : IR_UDIV;
    if ((c < 2 && c > -2) || !d->result || d->result->id < 0 || d->result->id >= g->nv) return NULL;
    int32_t db = g->defblk[d->result->id], di = g->defidx[d->result->id];
    if (db < 0) return NULL;
    for (int32_t v = 0; v < g->nv; v++) {
        IrInstr *p = g->def[v];
        __int128 pc;
        if (!p || p->op != want || p->n_operands < 2 || p->operands[0] != d->operands[0] || !p->result) continue;
        if (!jg_const_of(g, p->operands[1], &pc) || pc != c) continue;
        JRange py; py.lo = py.hi = c; py.has_ne = false; py.ne = 0;
        if (!jg_div_exact(p, &py)) continue;                  // gg1: settled into its type, it is no pair's
        int32_t pb = g->defblk[v], pi = g->defidx[v];
        if (pb < 0 || (pb == db ? pi >= di : !jg_dominates(g, pb, db))) continue;
        return p->result;
    }
    return NULL;
}
static void jb_mul_mono(JB *B, int32_t x, const IrInstr *d, int32_t id) {
    JG *g = B->g;
    if (B->jS >= 0 || id < 0 || id >= g->nv || g->defblk[id] < 0) return;   // a disjunct holds no disjunction
    int32_t pb = g->defblk[id], pi = g->defidx[id], n = 0;
    for (IrBlock *qb = g->f->blocks; qb && n < JMONO_MAX; qb = qb->next) {
        if (!jg_dominates(g, qb->id, pb)) continue;
        int32_t k = 0;
        for (IrInstr *e = qb->instrs; e && n < JMONO_MAX && !(qb->id == pb && k >= pi); e = e->next, k++) {
            if (e->op != IR_MUL || e->wrap != IR_WRAP_CHECK || e->unchecked || e->n_operands < 2 || !e->result) continue;
            int s = -1, u = -1;
            for (int s0 = 0; s0 < 2 && s < 0; s0++)
                for (int u0 = 0; u0 < 2 && s < 0; u0++) if (d->operands[s0] == e->operands[u0]) { s = s0; u = u0; }
            if (s < 0) continue;
            IrValue *c = d->operands[s], *a = d->operands[1 - s], *b = e->operands[1 - u];
            JRange rc;
            if (a == b || !jg_is_int(b->type) || !jg_nonneg(g, c, &rc)) continue;
            int32_t av = jb_val(B, a), bv = jb_val(B, b), cv = jb_val(B, c), qv = jb_val(B, e->result);
            const char *o = jb_str(B, "def %%v%lld mul.mono", id, 0, 0);
            for (int w = 0; w < 2; w++) {                      // or { b - a <= 0 | p - q + c <= 0 }, and mirrored
                int sg = w ? -1 : 1;
                JCons cs[2]; JLT t[3];
                t[0].var = bv; t[0].c = sg; t[1].var = av; t[1].c = -sg;
                if (!jb_cons(B, t, 2, J_LE, 0, &cs[0])) return;
                t[0].var = x; t[0].c = sg; t[1].var = qv; t[1].c = -sg; t[2].var = cv; t[2].c = 1;
                if (!jb_cons(B, t, 3, J_LE, 0, &cs[1])) return;
                jb_or2(B, o, cs, 1, 1);
            }
            n++;
        }
    }
}
// The facts of one variable: its definition and its range.
// Where instruction d is: its block and index (a call that makes a value: by its definition's block).
static bool jg_instr_at(JG *g, IrInstr *d, int32_t *blk, int32_t *idx) {
    int32_t b0 = d && d->result && d->result->id >= 0 && d->result->id < g->nv ? g->defblk[d->result->id] : -1;
    for (int32_t r = 0; r < g->nrpo; r++) {
        int32_t b = b0 >= 0 ? b0 : g->rpo[r], k = 0;
        for (IrInstr *i = g->blk[b]->instrs; i; i = i->next, k++) if (i == d) { *blk = b; *idx = k; return true; }
        if (b0 >= 0) break;
    }
    return false;
}
// The caller's cell a callee's POST or PRE term names at a call: the cell at the argument's root and
// path, then the part (s15), `path.fld`, or -1.
static int32_t jg_part_cell(const JG *g, const IrValue *arg, int16_t fld) {
    if (!arg || arg->id < 0 || arg->id >= g->nv || g->aroot[arg->id] < 0 || !g->apath[arg->id]) return -1;
    const char *p = g->apath[arg->id]; size_t n = strlen(p);
    char part[8]; int k = 8; part[--k] = 0;                    // ".fld", at most 5 digits
    if (fld >= 0) { int x = fld; do part[--k] = (char)('0' + x % 10); while ((x /= 10) > 0); part[--k] = '.'; }
    for (int32_t c = 0; c < g->ncells; c++)
        if (g->croot[c] == g->aroot[arg->id] && !strncmp(g->cpath[c], p, n) && !strcmp(g->cpath[c] + n, part + k)) return c;
    return -1;
}
// ...and the version the call made for it (its frame rule's), or -1.
static int32_t jg_call_part_ver(JG *g, IrValue *arg, int16_t fld, int32_t blk, int32_t idx) {
    int32_t c = jg_part_cell(g, arg, fld);
    for (int32_t v = c >= 0 ? g->vfirst[c] : -1; v >= 0; v = g->vnext[v])
        if (g->ver[v].kind == JV_HAVOC && g->ver[v].blk == blk && g->ver[v].idx == idx) return v;
    return -1;
}
// The caller's cell a PRE term names at a call (s21), and its version just BEFORE the call: the one
// the call's frame rule replaced (hprev), or, where the call made none (a read-only reference), the
// last version an earlier instruction of the block made, else the one the block is entered with
// (versions an instruction makes carry its index; those made on entry, -1). -1 where there is none.
static int32_t jg_call_pre_ver(JG *g, IrValue *arg, int16_t fld, int32_t blk, int32_t idx) {
    int32_t vv = jg_call_part_ver(g, arg, fld, blk, idx);
    if (vv >= 0) return g->ver[vv].hprev;
    int32_t c = jg_part_cell(g, arg, fld), best = -1;
    if (c < 0) return -1;
    for (int32_t v = g->vfirst[c]; v >= 0; v = g->vnext[v])
        if (g->ver[v].blk == blk && g->ver[v].idx >= 0 && g->ver[v].idx < idx) best = v;
    return best >= 0 ? best : g->instate[(size_t)blk * (size_t)g->ncells + (size_t)c];
}
// A version's term in a claim: a slice cell's is its length (a PRE or POST of a slice field, s21).
static int32_t jb_part_term(JB *B, int32_t ver) {
    const IrType *t = B->g->cty[B->g->ver[ver].cell];
    return t && t->kind == IRT_SLICE ? jb_cell_len(B, ver) : jb_ver(B, ver);
}
// One term of h's return claim (or of a guard's `when`) at a call d to h, at blk, idx: the returned
// term the call's result, its length (a slice) or its field ret.k (a struct, a part variable); an
// integer parameter its argument, where the argument lands exactly (its landing obligation, owed at
// this call, licenses it); a slice parameter's length the argument's (s21); a POST term the version
// this call made for the caller's cell at the argument (root, path, part), a PRE term the one just
// before the call (jg_call_pre_ver). -1 where it does not map.
static int32_t jb_call_term(JB *B, IrInstr *d, IrFunc *h, int32_t blk, int32_t idx, int32_t key, uint8_t tk, int16_t fld) {
    JG *g = B->g;
    if (key == JKEY_RET) {
        const IrType *rt = h->ret_type;
        if (!d->result) return -1;
        return rt && rt->kind == IRT_SLICE ? jb_len(B, d->result) : rt && rt->kind == IRT_STRUCT ? jb_part(B, d->result, fld) : jb_val(B, d->result);
    }
    int pk = jg_param_at(h, key);
    IrParam *pp = h->params;
    for (int q = 0; q < pk && pp; q++) pp = pp->next;
    if (pk < 0 || pk >= d->n_operands || !pp || !pp->value) return -1;
    if (tk == JTERM_POST || tk == JTERM_PRE) {
        int32_t pv = tk == JTERM_PRE ? jg_call_pre_ver(g, d->operands[pk], fld, blk, idx) : jg_call_part_ver(g, d->operands[pk], fld, blk, idx);
        return pv < 0 ? -1 : jb_part_term(B, pv);
    }
    if (tk == JTERM_LEN) return d->operands[pk]->type && d->operands[pk]->type->kind == IRT_SLICE ? jb_len(B, d->operands[pk]) : -1;
    if (!jg_lands_exact(d->operands[pk]->type, pp->value->type)) return -1;
    return jb_val(B, d->operands[pk]);
}
// A call d (at blk, idx) to h of this module: h's RETURN claims (I.181's boundary), each where every
// term maps (jb_call_term), once per VC and call. A term that does not map leaves the claim unsaid
// here, and the version as fresh as the frame rule made it. Where a version the call made is what is
// described (`sums`), only its frame summaries: a claim about the result alone waits for the result.
static void jb_call_claims(JB *B, IrInstr *d, IrFunc *h, int32_t blk, int32_t idx, bool sums) {
    JG *g = B->g;
    int32_t code = -3 - (blk * 65536 + idx), at = 0;
    while (at < g->nrfn && g->rfn[at] != h) at++;
    for (int32_t ci = at < g->nrfn ? g->rfirst[at] : -1; ci >= 0 && !B->fail; ci = g->cnext[ci]) {
        const JClaim *c = &g->cl[ci];
        if (B->cst[ci] == code) continue;
        bool sum = false;
        for (int k = 0; k < c->nt; k++) sum |= c->tk[k] == JTERM_POST || c->tk[k] == JTERM_PRE;
        if (sums && !sum) continue;
        JLT u[JCLAIM_MAXT]; bool ok = true;                    // a return claim has up to JCLAIM_MAXT terms
        for (int k = 0; k < c->nt && ok; k++) {
            u[k].c = c->coef[k];
            ok = (u[k].var = jb_call_term(B, d, h, blk, idx, c->key[k], c->tk[k], c->fld[k])) >= 0;
        }
        if (!ok || B->fail) continue;
        B->cst[ci] = code;
        char o[96]; snprintf(o, sizeof o, "contract %.*s #%lld", (int)h->name->length, h->name->name, (long long)ci);
        char *os = JG_NEW(g, char, strlen(o) + 1);
        if (!os) { B->fail = true; return; }
        strcpy(os, o);
        jb_atom(B, os, u, c->nt, J_LE, c->rhs);
    }
}
// The call that made value v, to a function of this module: its claims there.
static void jb_value_call(JB *B, IrValue *v) {
    IrInstr *d = v && v->id >= 0 && v->id < B->g->nv ? B->g->def[v->id] : NULL;
    IrFunc *h = d && d->op == IR_CALL ? jg_callee(B->g, d) : NULL;
    int32_t blk, idx;
    if (h && jg_same_module(h, B->g->f) && jg_instr_at(B->g, d, &blk, &idx)) jb_call_claims(B, d, h, blk, idx, false);
}
// The range of a PRE or POST term of h's claim at call d (s21), whatever the caller's cells: the
// field's type range, a slice field's length in [0, MAX_LEN] (what jb_state states of every version
// of such a cell). False for any other term.
static bool jg_call_term_range(IrInstr *d, IrFunc *h, int32_t key, uint8_t tk, int16_t fld, JRange *r) {
    int pk = tk == JTERM_PRE || tk == JTERM_POST ? jg_param_at(h, key) : -1;
    if (pk < 0 || pk >= d->n_operands || !d->operands[pk]) return false;
    const IrType *pt = d->operands[pk]->type, *st = pt && pt->kind == IRT_PTR && !pt->is_raw ? pt->elem : NULL;
    const IrType *ft = fld < 0 ? st : st && st->kind == IRT_STRUCT && fld < st->n_fields ? st->fields[fld] : NULL;
    if (ft && ft->kind == IRT_SLICE) { r->lo = 0; r->hi = jg_len_max(ft); r->has_ne = false; return true; }
    return ft && ft->kind != IRT_STRUCT && jg_range(ft, r);
}
// One row of a claim at call d, `sum of coef*term <= rhs`, into u[0, *n) and *rhs: each term as
// jb_call_term maps it (a RET term `x`), and a PRE or POST term the caller has no version of (no
// cell: `p.src` of a P whose caller reads only p.pos) dropped for its bound, c*t >= c*lo (c > 0)
// or c*hi (c < 0), so the row stated is implied by the claim's. False where a term neither maps
// nor has a range (the claim unsaid).
static bool jb_call_row(JB *B, IrInstr *d, IrFunc *h, int32_t cb, int32_t cx, int32_t x, const int32_t *key,
                        const uint8_t *tk, const int16_t *fld, const __int128 *coef, int nt, bool neg, JLT *u, int *n, __int128 *rhs) {
    *n = 0;
    for (int k = 0; k < nt; k++) {
        __int128 c = neg ? -coef[k] : coef[k], m;
        int32_t v = key[k] == JKEY_RET ? x : jb_call_term(B, d, h, cb, cx, key[k], tk[k], fld[k]);
        JRange r;
        if (v >= 0) { u[*n].var = v; u[*n].c = c; (*n)++; continue; }
        if (B->fail || key[k] == JKEY_RET || !jg_call_term_range(d, h, key[k], tk[k], fld[k], &r) ||
            !jg_mul_ok(c, c > 0 ? r.lo : r.hi, &m)) return false;
        *rhs -= m;
    }
    return true;
}
// A call d (at cb, cx) to h of this module: h's GUARDED return claims (s7), or claim `only` alone
// (-1: all). Where each guard argument is a literal equal to its constant and there is no `when`,
// the bound; a literal of another value, nothing; otherwise, VC-wide only, `a1 <= c1 - 1 | a1 >=
// c1 + 1 | ... | not when | sum <= rhs` (s21: `when`'s negation one row over the integers, -w <=
// -r - 1), which the solver uses where it shows the arguments are the constants and `when` holds.
// Each term maps as a return claim's (jb_call_term), or the claim is unsaid here; a claim stated
// VC-wide is stated once per VC and call (gst: its call's result and a version a PRE or POST term
// names may both lead here).
static bool jg_when_eq(const JClaim *a, const JClaim *b) {
    if (a->nt != b->nt || a->rhs != b->rhs || a->blk != b->blk || a->fn != b->fn) return false;
    for (int k = 0; k < a->nt; k++)
        if (a->key[k] != b->key[k] || a->tk[k] != b->tk[k] || a->fld[k] != b->fld[k] || a->coef[k] != b->coef[k]) return false;
    return true;
}
// Guarded claim gi at the call `code`, its `not when` (wt, nw <= wr) and its sum (u, nu <= ur), into
// the GROUP of that call and `when` among G[0, *n), at most `cap` groups: the claims of one call and
// one `when` are `not when | s1 and s2 ...` together, each claim's `not when | s` being one of them.
// True where it is in a group (there already, or added); false past the caps (nothing changed).
static bool jb_group_in(JB *B, JSplit *G, int32_t *n, int32_t cap, int32_t code, int32_t gi,
                        JLT *wt, int nw, __int128 wr, JLT *u, int nu, __int128 ur) {
    JG *g = B->g;
    JSplit *s = NULL;
    for (int32_t q = 0; q < *n && !s; q++)
        if (G[q].code == code && jg_when_eq(&g->gc[G[q].gi[0]].when, &g->gc[gi].when)) s = &G[q];
    if (s) {
        for (int32_t q = 0; q < s->ncc; q++) if (s->gi[q] == gi) return true;   // stated there already
        if (s->ncc >= JSPLIT_MAXC) return false;
    } else {
        if (*n >= cap) return false;
        s = &G[*n]; memset(s, 0, sizeof *s); s->code = code;
        if (!jb_cons(B, wt, nw, J_LE, wr, &s->nw)) { B->fail = true; return true; }
        (*n)++;
    }
    if (!jb_cons(B, u, nu, J_LE, ur, &s->cc[s->ncc])) { B->fail = true; return true; }
    s->gi[s->ncc++] = gi;
    return true;
}
// Inside a join's disjunct, the group is a SPLIT of the disjunct (jb_join states one copy per choice);
// past the caps the claim is unsaid there.
static void jb_split(JB *B, int32_t code, int32_t gi, JLT *wt, int nw, __int128 wr, JLT *u, int nu, __int128 ur) {
    if (!B->spl && !(B->spl = JG_NEW(B->g, JSplit, JSPLIT_MAX))) { B->fail = true; return; }
    (void)jb_group_in(B, B->spl, &B->nspl, JSPLIT_MAX, code, gi, wt, nw, wr, u, nu, ur);
}
static bool jb_gstated(const JB *B, int32_t gi, int32_t code) {
    for (int32_t q = 0; q < B->ngsd; q++) if (B->gsd[2 * q] == gi && B->gsd[2 * q + 1] == code) return true;
    return false;
}
// n more int32_t entries of `w` each in *a (count *n, room *c), from the VC's arena
static bool jb_grow(JB *B, int32_t **a, int32_t n, int32_t *c, int32_t w) {
    if (n < *c) return true;
    int32_t nc = *c ? *c * 2 : 8;
    int32_t *x = JG_NEW(B->g, int32_t, (size_t)nc * (size_t)w);
    if (!x) { B->fail = true; return false; }
    if (n) memcpy(x, *a, sizeof *x * (size_t)n * (size_t)w);
    *a = x; *c = nc;
    return true;
}
static void jb_call_guarded(JB *B, IrInstr *d, IrFunc *h, int32_t cb, int32_t cx, int32_t only) {
    JG *g = B->g;
    int32_t code = -3 - (cb * 65536 + cx);
    JSplit grp[JSPLIT_MAX]; const char *gorg[JSPLIT_MAX]; int32_t ngrp = 0;   // VC-wide, by `when` (C.1)
    for (int32_t gi = only < 0 ? 0 : only; gi < (only < 0 ? g->ngc : only + 1) && !B->fail; gi++) {
        const JGuardClaim *c = &g->gc[gi];
        if (c->cut || c->fn != h || (B->jS < 0 && jb_gstated(B, gi, code)) || !d->result) continue;
        int32_t x = jb_val(B, d->result);
        JLT u[JCLAIM_MAXT], wt[JCLAIM_MAXT]; int32_t ga[JGUARD_MAXP]; bool ok, lit = true, eq = true;
        int nu = 0, nw = 0; __int128 ur = c->rhs, wr = -(__int128)c->when.rhs - 1;   // `not when`: -w <= -r - 1
        ok = jb_call_row(B, d, h, cb, cx, x, c->key, c->tk, c->fld, c->coef, c->nt, false, u, &nu, &ur) &&
             (!c->when.nt || jb_call_row(B, d, h, cb, cx, x, c->when.key, c->when.tk, c->when.fld, c->when.coef, c->when.nt, true, wt, &nw, &wr));
        for (int k = 0; k < c->ng && ok; k++) {
            int pk = jg_param_at(h, c->gkey[k]);
            IrParam *pp = h->params;
            for (int q = 0; q < pk && pp; q++) pp = pp->next;
            if (pk < 0 || pk >= d->n_operands || !pp || !pp->value ||
                !jg_lands_exact(d->operands[pk]->type, pp->value->type)) { ok = false; break; }
            __int128 cv;
            if (jg_const_of(g, d->operands[pk], &cv)) { if (cv != c->gval[k]) eq = false; }
            else lit = false;
            ga[k] = jb_val(B, d->operands[pk]);
        }
        if (!ok || B->fail || (lit && !eq)) continue;
        const char *os = jb_str(B, "contract %%v%lld guarded #%lld", d->result->id, gi, 0);   // the call's result
        if (B->jS < 0 && jb_grow(B, &B->gsd, B->ngsd, &B->cgsd, 2)) { B->gsd[2 * B->ngsd] = gi; B->gsd[2 * B->ngsd + 1] = code; B->ngsd++; }
        if (lit && !c->when.nt) { jb_atom(B, os, u, nu, J_LE, ur); continue; }
        if (B->jS >= 0) {                                      // a disjunct holds no disjunction: a split
            if (lit && c->when.nt && (B->allrel || jg_force_split)) jb_split(B, code, gi, wt, nw, wr, u, nu, ur);   // of it (C.1)
            continue;
        }
        if (lit && c->when.nt) {                               // one disjunction a group (C.1)
            int32_t n0 = ngrp;
            if (jb_group_in(B, grp, &ngrp, JSPLIT_MAX, code, gi, wt, nw, wr, u, nu, ur)) { if (ngrp > n0) gorg[n0] = os; continue; }
        }
        JCons cs[2 * JGUARD_MAXP + 2]; int n = 0;
        for (int k = 0; k < c->ng && !lit && !B->fail; k++) {
            JLT w[1];
            w[0].var = ga[k]; w[0].c = 1;  if (!jb_cons(B, w, 1, J_LE, c->gval[k] - 1, &cs[n++])) B->fail = true;
            w[0].var = ga[k]; w[0].c = -1; if (!jb_cons(B, w, 1, J_LE, -c->gval[k] - 1, &cs[n++])) B->fail = true;
        }
        if (c->when.nt && !B->fail && !jb_cons(B, wt, nw, J_LE, wr, &cs[n++])) B->fail = true;
        if (B->fail || !jb_cons(B, u, nu, J_LE, ur, &cs[n++])) { B->fail = true; break; }
        jb_orn(B, os, cs, n);
    }
    for (int32_t q = 0; q < ngrp && !B->fail; q++) {          // each group: not when | its sums, into
        int32_t hx = -1;                                       // the one this call and `when` have
        for (int32_t r = 0; r < B->ngw && hx < 0; r++)
            if (B->gwh[3 * r] == grp[q].code && jg_when_eq(&g->gc[B->gwh[3 * r + 1]].when, &g->gc[grp[q].gi[0]].when)) hx = B->gwh[3 * r + 2];
        if (hx >= 0) {
            JConj *d1 = &B->hyps[hx].dis[1];
            JCons *nc = JG_NEW(g, JCons, d1->nc + grp[q].ncc);
            if (!nc) { B->fail = true; break; }
            memcpy(nc, d1->c, sizeof *nc * (size_t)d1->nc);
            for (int32_t z = 0; z < grp[q].ncc; z++) nc[d1->nc + z] = grp[q].cc[z];
            d1->c = nc; d1->nc += grp[q].ncc;
            continue;
        }
        JCons cs[1 + JSPLIT_MAXC];
        cs[0] = grp[q].nw;
        for (int32_t z = 0; z < grp[q].ncc; z++) cs[1 + z] = grp[q].cc[z];
        int32_t h0 = B->nhyps;
        jb_or2(B, gorg[q], cs, 1, grp[q].ncc);
        if (B->fail || B->nhyps != h0 + 1 || !jb_grow(B, &B->gwh, B->ngw, &B->cgw, 3)) continue;
        B->gwh[3 * B->ngw] = grp[q].code; B->gwh[3 * B->ngw + 1] = grp[q].gi[0]; B->gwh[3 * B->ngw + 2] = h0; B->ngw++;
    }
}
// The calls whose guarded claims name a caller's version by a PRE or POST term (s21), once per
// function: per call and claim, the versions named there. False for want of memory.
static bool jg_gsites(JG *g) {
    if (g->gsdone) return g->gs != NULL || g->ngs == 0;
    g->gsdone = true;
    int32_t cap = 0;
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1 && cap && !(g->gs = JG_NEW(g, JGSite, cap))) return false;
        g->ngs = 0;
        for (int32_t r = 0; r < g->nrpo; r++) {
            IrBlock *b = g->blk[g->rpo[r]];
            int32_t k = 0;
            for (IrInstr *i = b->instrs; i; i = i->next, k++) {
                IrFunc *h = i->op == IR_CALL ? jg_callee(g, i) : NULL;
                if (!h || !jg_same_module(h, g->f)) continue;
                for (int32_t gi = 0; gi < g->ngc; gi++) {
                    const JGuardClaim *c = &g->gc[gi];
                    if (c->cut || c->fn != h) continue;
                    JGSite S; S.d = i; S.h = h; S.blk = b->id; S.idx = k; S.gi = gi; S.nv = 0;
                    for (int t = 0; t < c->nt + c->when.nt; t++) {
                        bool w = t >= c->nt; int q = w ? t - c->nt : t;
                        uint8_t tk = w ? c->when.tk[q] : c->tk[q];
                        int pk = tk == JTERM_PRE || tk == JTERM_POST ? jg_param_at(h, w ? c->when.key[q] : c->key[q]) : -1;
                        if (pk < 0 || pk >= i->n_operands) continue;
                        int16_t fld = w ? c->when.fld[q] : c->fld[q];
                        int32_t v = tk == JTERM_PRE ? jg_call_pre_ver(g, i->operands[pk], fld, b->id, k)
                                                    : jg_call_part_ver(g, i->operands[pk], fld, b->id, k);
                        if (v >= 0) S.ver[S.nv++] = v;
                    }
                    if (!S.nv) continue;
                    if (pass == 1) g->gs[g->ngs] = S;
                    g->ngs++;
                }
            }
        }
        cap = g->ngs;
    }
    return true;
}
// A caller's version that a guarded claim's PRE or POST term names at a call (s21: `peek(p) == 40`,
// then `p.pos + 1`, whose VC names p.pos's version and never the call's result): that claim at that
// call, where the call dominates the point, so its result is a value there (VC-wide only).
static void jb_ver_guarded(JB *B, int32_t ver) {
    JG *g = B->g;
    if (B->jS >= 0 || !g->ngc) return;
    if (!jg_gsites(g)) { B->fail = true; return; }
    for (int32_t s = 0; s < g->ngs && !B->fail; s++) {
        const JGSite *S = &g->gs[s];
        if (S->blk == B->blk ? S->idx >= B->idx : !jg_dominates(g, S->blk, B->blk)) continue;
        for (int32_t k = 0; k < S->nv; k++)
            if (S->ver[k] == ver) { jb_call_guarded(B, S->d, S->h, S->blk, S->idx, S->gi); break; }
    }
}
// RELATIONAL facts of a product of two variables (s29, PE.15's B4 from the real programs), where its
// hull is no help (its factors' ranges are their types'):
// - a SQUARE x*x (both operands one value, jg_same_value): its base's identity, the cell a load of it
//   reads, else the value; and its candidate points, isqrt(K) and isqrt(K) + 1 of each constant
//   K >= 0 a square of that base is compared to (sieve's `p * p <= 1000`: 31 and 32), at most JSQ_MAX
//   in a function, found once;
// - a product q*b beside a QUOTIENT d = a / b by the same b (jg_same_value), the division dominating
//   the product, a >= 0 and b >= 0 by their static ranges (gcd's lcm: `if q > MAX / b { return }`,
//   then `q * b`).
enum { JSQ_MAX = 16 };
static int32_t jg_sq_key(JG *g, IrValue *v) {
    if (v->id >= 0 && v->id < g->nv && g->loadver[v->id] >= 0) return g->ver[g->loadver[v->id]].cell;
    return -(v->id + 2);
}
static IrValue *jg_sq_base(JG *g, const IrInstr *d) {
    if (!d || d->op != IR_MUL || d->n_operands < 2 || !jg_is_int(d->operands[0]->type)) return NULL;
    return jg_same_value(g, d->operands[0], d->operands[1]) ? d->operands[0] : NULL;
}
static __int128 jg_isqrt(__int128 k) {                         // floor(sqrt(k)), k in [0, 2^62]
    __int128 lo = 0, hi = (__int128)1 << 31;
    while (lo < hi) { __int128 m = (lo + hi + 1) / 2; if (m * m <= k) lo = m; else hi = m - 1; }
    return lo;
}
static bool jg_sq_points(JG *g) {
    if (g->sqdone) return g->sqkey != NULL;
    g->sqdone = true; g->nsq = 0;
    if (!(g->sqkey = JG_NEW(g, int32_t, JSQ_MAX)) || !(g->sqpt = JG_NEW(g, __int128, JSQ_MAX))) { g->sqkey = NULL; return false; }
    for (int32_t r = 0; r < g->nrpo; r++)
        for (IrInstr *i = g->blk[g->rpo[r]]->instrs; i; i = i->next) {
            if (i->op != IR_ICMP || i->n_operands < 2) continue;
            for (int k = 0; k < 2; k++) {
                IrValue *sv = i->operands[k]; __int128 K;
                IrInstr *sd = sv && sv->id >= 0 && sv->id < g->nv ? g->def[sv->id] : NULL;
                IrValue *base = jg_sq_base(g, sd);
                if (!base || !jg_const_of(g, i->operands[1 - k], &K) || K < 0 || K > ((__int128)1 << 62)) continue;
                int32_t key = jg_sq_key(g, base);
                for (int w = 0; w < 2; w++) {
                    __int128 c = jg_isqrt(K) + w;
                    bool have = false;
                    for (int32_t q = 0; q < g->nsq && !have; q++) have = g->sqkey[q] == key && g->sqpt[q] == c;
                    if (!have && g->nsq < JSQ_MAX) { g->sqkey[g->nsq] = key; g->sqpt[g->nsq] = c; g->nsq++; }
                }
            }
        }
    return true;
}
// A PRODUCT's boxes (McCormick): the cuts each factor's key is given, once a function. mcd: bit 0
// a lower bound (else upper), bit 1 a claim's (else a comparison's).
enum { JMC_MAX = 64, JMC_IV = 6, JMC_BOX = 8 };
static void jg_mc_add(JG *g, int32_t key, __int128 v, uint8_t d) {
    if (v > ((__int128)1 << 62) || v < -((__int128)1 << 62)) return;
    for (int32_t q = 0; q < g->nmc; q++) if (g->mckey[q] == key && g->mcv[q] == v && g->mcd[q] == d) return;
    if (g->nmc < JMC_MAX) { g->mckey[g->nmc] = key; g->mcv[g->nmc] = v; g->mcd[g->nmc] = d; g->nmc++; }
}
// a claim's single term (coef +-1, a VALUE) as a cut on `key`
static void jg_mc_claim(JG *g, int32_t key, const JClaim *c) {
    if (c->nt != 1 || c->tk[0] != JTERM_VALUE || (c->coef[0] != 1 && c->coef[0] != -1)) return;
    if (c->coef[0] == 1) jg_mc_add(g, key, c->rhs, 2); else jg_mc_add(g, key, -c->rhs, 3);
}
// v is a cast of r into an integer type that holds every value of r's (a widening: the same value)
static bool jg_mc_widen_of(JG *g, IrValue *v, IrValue *r) {
    IrInstr *d = v && v->id >= 0 && v->id < g->nv ? g->def[v->id] : NULL;
    JRange a, b;
    return d && r && d->op == IR_CAST && d->n_operands >= 1 && d->operands[0] == r && jg_is_int(v->type) && jg_is_int(r->type) &&
           jg_range(r->type, &a) && jg_range(v->type, &b) && b.lo <= a.lo && a.hi <= b.hi;
}
// A factor's BASE (C.4): x itself, or y where x = y + c or y - c (checked, c a constant) or x a
// widening cast of y, at most 4 hops; *off the constant x adds to the base. It only chooses boxes.
static IrValue *jg_mc_base(JG *g, IrValue *x, __int128 *off) {
    *off = 0;
    for (int hop = 0; hop < 4 && x; hop++) {
        IrInstr *d = x->id >= 0 && x->id < g->nv ? g->def[x->id] : NULL;
        __int128 c, c2;
        if (!d) break;
        if ((d->op == IR_ADD || d->op == IR_SUB) && d->n_operands >= 2 && d->wrap == IR_WRAP_CHECK && !d->unchecked) {
            if (jg_const_of(g, d->operands[1], &c) && !jg_const_of(g, d->operands[0], &c2)) { *off += d->op == IR_ADD ? c : -c; x = d->operands[0]; continue; }
            if (d->op == IR_ADD && jg_const_of(g, d->operands[0], &c) && !jg_const_of(g, d->operands[1], &c2)) { *off += c; x = d->operands[1]; continue; }
            break;
        }
        if (d->op == IR_CAST && d->n_operands >= 1 && jg_mc_widen_of(g, x, d->operands[0])) { x = d->operands[0]; continue; }
        break;
    }
    if (*off > ((__int128)1 << 62) || *off < -((__int128)1 << 62)) *off = 0;
    return x;
}
static bool jg_mc_cuts(JG *g) {
    if (g->mcdone) return g->mckey != NULL;
    g->mcdone = true; g->nmc = 0;
    if (!(g->mckey = JG_NEW(g, int32_t, JMC_MAX)) || !(g->mcv = JG_NEW(g, __int128, JMC_MAX)) || !(g->mcd = JG_NEW(g, uint8_t, JMC_MAX))) { g->mckey = NULL; return false; }
    for (int32_t r = 0; r < g->nrpo; r++)
        for (IrInstr *i = g->blk[g->rpo[r]]->instrs; i; i = i->next) {
            if (i->op == IR_ICMP && i->n_operands >= 2)
                for (int k = 0; k < 2; k++) {                    // x op K, either side taken
                    __int128 K; IrValue *x = i->operands[k];
                    if (!x || !jg_is_int(x->type) || !jg_const_of(g, i->operands[1 - k], &K)) continue;
                    IrCmp p = i->aux.cmp;
                    if (k == 1)                                  // K op x is x op' K
                        switch (p) {
                            case IR_CMP_SLT: p = IR_CMP_SGT; break; case IR_CMP_SLE: p = IR_CMP_SGE; break;
                            case IR_CMP_SGT: p = IR_CMP_SLT; break; case IR_CMP_SGE: p = IR_CMP_SLE; break;
                            case IR_CMP_ULT: p = IR_CMP_UGT; break; case IR_CMP_ULE: p = IR_CMP_UGE; break;
                            case IR_CMP_UGT: p = IR_CMP_ULT; break; case IR_CMP_UGE: p = IR_CMP_ULE; break;
                            default: break;
                        }
                    int32_t key = jg_sq_key(g, x);
                    switch (p) {
                        case IR_CMP_SGT: case IR_CMP_UGT: jg_mc_add(g, key, K + 1, 1); jg_mc_add(g, key, K, 0); break;
                        case IR_CMP_SGE: case IR_CMP_UGE: jg_mc_add(g, key, K, 1); jg_mc_add(g, key, K - 1, 0); break;
                        case IR_CMP_SLT: case IR_CMP_ULT: jg_mc_add(g, key, K - 1, 0); jg_mc_add(g, key, K, 1); break;
                        case IR_CMP_SLE: case IR_CMP_ULE: jg_mc_add(g, key, K, 0); jg_mc_add(g, key, K + 1, 1); break;
                        default: jg_mc_add(g, key, K, 1); jg_mc_add(g, key, K, 0); break;
                    }
                }
            IrFunc *h = i->op == IR_CALL ? jg_callee(g, i) : NULL;   // a callee's return claims: its result's
            if (h && i->result && jg_is_int(i->result->type)) {
                int32_t keys[2] = { -(i->result->id + 2), -1 }, nk = 1;
                for (int32_t r2 = 0; r2 < g->nrpo && nk < 2; r2++)  // ...and the cell it is stored to
                    for (IrInstr *s = g->blk[g->rpo[r2]]->instrs; s && nk < 2; s = s->next)
                        if (s->op == IR_STORE && s->n_operands >= 2 && (s->operands[1] == i->result || jg_mc_widen_of(g, s->operands[1], i->result)) && s->operands[0] &&
                            s->operands[0]->id >= 0 && s->operands[0]->id < g->nv && g->cell[s->operands[0]->id] >= 0) keys[nk++] = g->cell[s->operands[0]->id];
                for (int32_t ci = 0; ci < g->ncl; ci++) {
                    const JClaim *c = &g->cl[ci];
                    if (c->blk != JCLAIM_RET || c->fn != h || c->nt != 1 || c->key[0] != JKEY_RET) continue;
                    for (int32_t q = 0; q < nk; q++) {
                        JClaim c2 = *c; c2.tk[0] = JTERM_VALUE;
                        jg_mc_claim(g, keys[q], &c2);
                    }
                }
            }
        }
    for (int32_t ci = 0; ci < g->ncl; ci++) {                   // the function's cut-point claims on a cell
        const JClaim *c = &g->cl[ci];
        if (!jg_mine(g, c) || c->nt != 1) continue;
        int32_t kc = jg_key_cell(g, c->key[0]);
        if (kc >= 0) jg_mc_claim(g, kc, c);
    }
    return true;
}
// A factor's intervals: its widest (its type within the tightest claim cuts) first, then each
// comparison interval inside it; at most JMC_IV
static int32_t jg_mc_ivs(JG *g, IrValue *x, __int128 *lo, __int128 *hi) {
    JRange t;
    if (!jg_range(x->type, &t)) return 0;
    int32_t key = jg_sq_key(g, x);
    __int128 off; IrValue *xb = jg_mc_base(g, x, &off);     // and its base's, shifted (C.4)
    int32_t kb = xb && xb != x ? jg_sq_key(g, xb) : key;
    if (kb == key) off = 0;
    __int128 *cv = JG_NEW(g, __int128, g->nmc ? g->nmc : 1);  // each cut on x's own terms, or -1 << 100
    if (!cv) return 0;
    for (int32_t q = 0; q < g->nmc; q++)
        cv[q] = g->mckey[q] == key ? g->mcv[q] : g->mckey[q] == kb ? g->mcv[q] + off : -((__int128)1 << 100);
    __int128 L = t.lo, U = t.hi;
    for (int32_t q = 0; q < g->nmc; q++) {
        if (cv[q] == -((__int128)1 << 100) || !(g->mcd[q] & 2)) continue;
        if ((g->mcd[q] & 1) && cv[q] > L) L = cv[q];
        if (!(g->mcd[q] & 1) && cv[q] < U) U = cv[q];
    }
    if (L > U) return 0;
    int32_t n = 0;
    lo[n] = L; hi[n] = U; n++;
    for (int32_t a = 0; a < g->nmc && n < JMC_IV; a++) {
        if (cv[a] == -((__int128)1 << 100) || (g->mcd[a] & 2)) continue;
        __int128 l = (g->mcd[a] & 1) ? cv[a] : L, u0 = (g->mcd[a] & 1) ? U : cv[a];
        for (int32_t b = -1; b < g->nmc && n < JMC_IV; b++) {    // b -1: the bound alone
            __int128 u = u0, l2 = l;
            if (b >= 0) {
                if (cv[b] == -((__int128)1 << 100) || (g->mcd[b] & 2) || (g->mcd[b] & 1) == (g->mcd[a] & 1)) continue;
                if (g->mcd[b] & 1) l2 = cv[b]; else u = cv[b];
            }
            if (l2 < L) l2 = L;
            if (u > U) u = U;
            if (l2 > u) continue;
            bool have = false;
            for (int32_t q = 0; q < n && !have; q++) have = lo[q] == l2 && hi[q] == u;
            if (!have) { lo[n] = l2; hi[n] = u; n++; }
        }
    }
    return n;
}
// The boxes of product d (two variable factors) whose corners lie in rr; at most JMC_BOX
static int32_t jg_mc_boxes(JG *g, const IrInstr *d, const JRange *rr, __int128 (*bx)[4]) {
    if (!d || d->op != IR_MUL || d->n_operands < 2 || !jg_is_int(d->operands[0]->type) || !jg_is_int(d->operands[1]->type) ||
        !jg_mc_cuts(g)) return 0;
    bool sq = jg_same_value(g, d->operands[0], d->operands[1]);   // a square: its diagonal boxes (C.4)
    __int128 al[JMC_IV], ah[JMC_IV], bl[JMC_IV], bh[JMC_IV];
    int32_t na = jg_mc_ivs(g, d->operands[0], al, ah), nb = jg_mc_ivs(g, d->operands[1], bl, bh), n = 0;
    for (int32_t i = 0; i < na; i++)
        for (int32_t j = 0; j < nb && n < JMC_BOX; j++) {
            if (sq && (al[i] != bl[j] || ah[i] != bh[j])) continue;
            JRange A = { al[i], ah[i], false, 0 }, B = { bl[j], bh[j], false, 0 }, h;
            if (!jr_mul(&A, &B, &h) || h.lo < rr->lo || h.hi > rr->hi) continue;
            bx[n][0] = al[i]; bx[n][1] = ah[i]; bx[n][2] = bl[j]; bx[n][3] = bh[j]; n++;
        }
    return n;
}
// Is value v (by id) value w, or a cast, sum or difference of one that is, `hops` deep at most?
static bool jg_reaches_value(JG *g, int32_t v, int32_t w, int hops) {
    if (v == w) return v >= 0;
    IrInstr *d = v >= 0 && v < g->nv ? g->def[v] : NULL;
    if (!d || hops <= 0) return false;
    if (d->op == IR_CAST && d->n_operands >= 1 && d->operands[0]) return jg_reaches_value(g, d->operands[0]->id, w, hops - 1);
    if ((d->op == IR_ADD || d->op == IR_SUB) && d->n_operands >= 2)
        for (int k = 0; k < 2; k++) if (d->operands[k] && jg_reaches_value(g, d->operands[k]->id, w, hops - 1)) return true;
    return false;
}
// x = a * b's planes over each box, VC-wide (a disjunct holds no disjunction), in its range's VC: `a <= a1 - 1 | a >=
// a2 + 1 | b <= b1 - 1 | b >= b2 + 1 | the four planes` (a side at its type's end left out)
static void jb_mul_box(JB *B, int32_t x, IrInstr *d, int32_t id) {
    JG *g = B->g;
    JRange rr, ta, tb;
    // only in the VC of the product's own range (its narrowing): planes of 1e12 coefficients and
    // 1e24 constants push the solver to its wide arithmetic, and stated in every VC that names the
    // product (36 return-claim VCs of a test's `mul`) they cost 0.1 s -> 66 s
    // ...or of a narrowing goal on it, or on a cast, sum or difference of it (jp1, three hops at
    // most): `return a * a` at i32 is a product in i64 that the return narrows, and that VC owes the
    // i32 range; `sum + (a * a) as u32` owes it on the sum. A join's `a`, its box chosen by claims,
    // was E086 though the planes were stated in the i64 product's own VC, which nothing needed
    if (B->jS >= 0 || (B->self != id && !jg_reaches_value(g, B->narrowv, id, 3)) || !d->result || !jg_range(d->result->type, &rr) || !jg_range(d->operands[0]->type, &ta) || !jg_range(d->operands[1]->type, &tb)) return;
    __int128 bx[JMC_BOX][4];
    int32_t nbx = jg_mc_boxes(g, d, &rr, bx);
    if (!nbx) return;
    int32_t a = jb_val(B, d->operands[0]), b = jb_val(B, d->operands[1]);
    if (B->fail || a == x || b == x) return;
    bool sq = a == b;                                        // x = a * a: the planes with b = a (C.4)
    const char *o = jb_str(B, "def %%v%lld mul.box", id, 0, 0);
    for (int32_t k = 0; k < nbx && !B->fail; k++) {
        __int128 a1 = bx[k][0], a2 = bx[k][1], b1 = bx[k][2], b2 = bx[k][3];
        JCons out[4], pl[4]; int n = 0; JLT u[3];
        if (a1 > ta.lo) { u[0].var = a; u[0].c = 1;  if (!jb_cons(B, u, 1, J_LE, a1 - 1, &out[n++])) { B->fail = true; return; } }
        if (a2 < ta.hi) { u[0].var = a; u[0].c = -1; if (!jb_cons(B, u, 1, J_LE, -(a2 + 1), &out[n++])) { B->fail = true; return; } }
        if (!sq && b1 > tb.lo) { u[0].var = b; u[0].c = 1;  if (!jb_cons(B, u, 1, J_LE, b1 - 1, &out[n++])) { B->fail = true; return; } }
        if (!sq && b2 < tb.hi) { u[0].var = b; u[0].c = -1; if (!jb_cons(B, u, 1, J_LE, -(b2 + 1), &out[n++])) { B->fail = true; return; } }
        // (a - a1)(b - b1) >= 0, (a2 - a)(b2 - b) >= 0: under; (a - a1)(b2 - b) >= 0, (a2 - a)(b - b1) >= 0: over
        __int128 ca[4] = { b1, b2, -b2, -b1 }, cb[4] = { a1, a2, -a1, -a2 }, cx[4] = { -1, -1, 1, 1 }, rh[4] = { a1 * b1, a2 * b2, -a1 * b2, -a2 * b1 };
        for (int q = 0; q < 4; q++) {                          // fresh arrays: jb_cons sorts its terms
            int nt = 3;
            u[0].var = x; u[0].c = cx[q]; u[1].var = a; u[1].c = ca[q]; u[2].var = b; u[2].c = cb[q];
            if (sq) { u[1].c = ca[q] + cb[q]; nt = u[1].c ? 2 : 1; }   // b1 = a1, b2 = a2: a's two terms as one
            if (!jb_cons(B, u, nt, J_LE, rh[q], &pl[q])) { B->fail = true; return; }
        }
        if (n == 0) { for (int q = 0; q < 4; q++) { JHyp *h = jb_hyp(B, o); if (!h) return; h->cons = pl[q]; } continue; }
        JHyp *h = jb_hyp(B, o);
        if (!h) return;
        h->disj = true; h->ndis = n + 1;
        if (!(h->dis = JG_NEW(g, JConj, n + 1))) { B->fail = true; return; }
        for (int q = 0; q < n; q++) {
            if (!(h->dis[q].c = JG_NEW(g, JCons, 1))) { B->fail = true; return; }
            h->dis[q].nc = 1; h->dis[q].c[0] = out[q];
        }
        if (!(h->dis[n].c = JG_NEW(g, JCons, 4))) { B->fail = true; return; }
        h->dis[n].nc = 4; memcpy(h->dis[n].c, pl, sizeof pl);
    }
}
static bool jg_instr_dominates(JG *g, IrInstr *e, IrInstr *d) {
    int32_t eb, ei, db, di;
    if (!jg_instr_at(g, e, &eb, &ei) || !jg_instr_at(g, d, &db, &di)) return false;
    return eb == db ? ei < di : jg_dominates(g, eb, db);
}
static bool jg_mul_quot(JG *g, IrInstr *d, IrValue **q, IrInstr **e) {
    if (!d || d->op != IR_MUL || d->n_operands < 2) return false;
    for (int k = 0; k < 2; k++) {
        IrValue *b = d->operands[k]; JRange rb, ra;
        if (!jg_is_int(b->type) || !jg_is_int(d->operands[1 - k]->type) || !jg_static_range(g, b, &rb, 0) || rb.lo < 0) continue;
        for (int32_t r = 0; r < g->nrpo; r++)
            for (IrInstr *i = g->blk[g->rpo[r]]->instrs; i; i = i->next) {
                if ((i->op != IR_UDIV && i->op != IR_SDIV) || i->n_operands < 2 || !i->result || !jg_is_int(i->result->type) ||
                    !jg_same_value(g, i->operands[1], b) || !jg_static_range(g, i->operands[0], &ra, 0) || ra.lo < 0 ||
                    (i->op == IR_SDIV && i->wrap != IR_WRAP_CHECK) || !jg_instr_dominates(g, i, d)) continue;
                *q = d->operands[1 - k]; *e = i;
                return true;
            }
    }
    return false;
}
// Has a product of two variables a relational fact (jb_mul_rel): a square with candidate points,
// or a quotient by one of its factors? Then its narrowing is owed although its corners leave its type.
static bool jg_mul_rel(JG *g, IrInstr *d) {
    IrValue *base = jg_sq_base(g, d), *q; IrInstr *e;
    if (base) {
        if (!jg_sq_points(g)) return false;
        int32_t key = jg_sq_key(g, base);
        for (int32_t k = 0; k < g->nsq; k++) if (g->sqkey[k] == key) return true;
        return false;
    }
    return jg_mul_quot(g, d, &q, &e);
}
// The facts: a square x*x is >= 0, and at each candidate point c above its tangent, x*x >= 2c*x - c*c
// ((x - c)^2 >= 0, for every x), and, for x in [0, c], below its chord, x*x <= c*x (x(x - c) <= 0):
// `x <= -1 | x >= c + 1 | x*x <= c*x` (the first case left out where x >= 0 by its type); the tangent
// at 32 and p*p <= 1000 give 64p - 1024 <= 1000, p <= 31. A product q*b and its quotient d = a / b:
// `q >= d + 1 | q*b <= a`, since q <= d gives q*b <= d*b <= a (b >= 0; d*b <= a as a >= 0 and the
// division by b >= 1 floors). Disjunctions VC-wide only, as every product's.
static void jb_mul_rel(JB *B, int32_t x, IrInstr *d, int32_t id) {
    JG *g = B->g;
    IrValue *base = jg_sq_base(g, d), *q; IrInstr *e;
    if (base) {
        if (!jg_sq_points(g)) return;
        const char *o = jb_str(B, "def %%v%lld mul.sq", id, 0, 0);
        int32_t a = jb_val(B, base), key = jg_sq_key(g, base);
        JRange ra;
        bool nn = jg_uns(base->type) || (jg_static_range(g, base, &ra, 0) && ra.lo >= 0);
        JLT t[2]; t[0].var = x; t[0].c = -1; jb_atom(B, o, t, 1, J_LE, 0);              // x*x >= 0
        for (int32_t k = 0; k < g->nsq && !B->fail; k++) {
            if (g->sqkey[k] != key) continue;
            __int128 c = g->sqpt[k];
            t[0].var = x; t[0].c = -1; t[1].var = a; t[1].c = 2 * c;
            jb_atom(B, o, t, 2, J_LE, c * c);                                            // -x*x + 2c*x <= c*c
            if (B->jS >= 0) continue;
            JCons cs[3]; int n = 0; JLT u[2];
            if (!nn) { u[0].var = a; u[0].c = 1; if (!jb_cons(B, u, 1, J_LE, -1, &cs[n++])) return; }        // x <= -1
            u[0].var = a; u[0].c = -1; if (!jb_cons(B, u, 1, J_LE, -(c + 1), &cs[n++])) return;              // x >= c + 1
            u[0].var = x; u[0].c = 1; u[1].var = a; u[1].c = -c; if (!jb_cons(B, u, 2, J_LE, 0, &cs[n++])) return;   // x*x <= c*x
            jb_orn(B, jb_str(B, "def %%v%lld mul.chord", id, 0, 0), cs, n);
        }
        return;
    }
    if (B->jS >= 0 || !jg_mul_quot(g, d, &q, &e)) return;
    int32_t qv = jb_val(B, q), dv = jb_val(B, e->result), av = jb_val(B, e->operands[0]);
    JCons cs[2]; JLT u[2];
    u[0].var = qv; u[0].c = -1; u[1].var = dv; u[1].c = 1; if (!jb_cons(B, u, 2, J_LE, -1, &cs[0])) return;   // q >= d + 1
    u[0].var = x; u[0].c = 1; u[1].var = av; u[1].c = -1; if (!jb_cons(B, u, 2, J_LE, 0, &cs[1])) return;      // q*b <= a
    jb_orn(B, jb_str(B, "def %%v%lld mul.quot", id, 0, 0), cs, 2);
}
// A ZINT value's definition (contracts, phase 1; IRT_ZINT is ghost only, emitted by a contract's
// lowering). Exact over the integers, the kernel's own domain, so no type range is stated and no
// operation is owed anything but a nonzero divisor (R6):
//   const        its aux.imm (a literal past int64 is a real u64 CONST cast EXACT);
//   cast EXACT   a real integer's value, exactly (that operand keeps its own type's facts);
//   + - neg      EXACT, the sum or difference;
//   *            EXACT by a constant, the multiple; of two variables nothing yet (phase 4);
//   / %          by a constant c != 0, truncating toward zero as the code's `/` does (LANGUAGE
//                7.4, -7 / 2 = -3): x = c*q + m, m of x's sign (jb_divmod).
// Any other shape states nothing: a contract reading it is weaker as an assume and unproved as an
// assert, never wrong.
static void jb_zint_def(JB *B, int32_t x, IrInstr *d, int32_t id) {
    JG *g = B->g; JLT t[2];
    if (!d) return;
    switch (d->op) {
        case IR_CONST:
            jb_defk(B, x, NULL, 0, (__int128)d->aux.imm, jb_str(B, "def %%v%lld const.z", id, 0, 0));
            break;
        case IR_CAST: {
            if (d->aux.cast_kind != IR_CAST_EXACT || d->n_operands < 1 || !d->operands[0]) break;
            const IrType *ot = d->operands[0]->type;
            if (!jg_is_int(ot) && !jg_is_zint(ot)) break;
            t[0].var = jb_val(B, d->operands[0]); t[0].c = 1;
            jb_def(B, x, t, 1, jb_str(B, "def %%v%lld cast.exact", id, 0, 0));
            break;
        }
        case IR_ADD: case IR_SUB:
            if (d->wrap != IR_WRAP_EXACT || d->n_operands < 2 ||
                !jg_is_zint(d->operands[0]->type) || !jg_is_zint(d->operands[1]->type)) break;
            t[0].var = jb_val(B, d->operands[0]); t[0].c = 1;
            t[1].var = jb_val(B, d->operands[1]); t[1].c = d->op == IR_ADD ? 1 : -1;
            jb_def(B, x, t, 2, jb_str(B, d->op == IR_ADD ? "def %%v%lld add.z" : "def %%v%lld sub.z", id, 0, 0));
            break;
        case IR_NEG:
            if (d->wrap != IR_WRAP_EXACT || d->n_operands < 1 || !jg_is_zint(d->operands[0]->type)) break;
            t[0].var = jb_val(B, d->operands[0]); t[0].c = -1;
            jb_def(B, x, t, 1, jb_str(B, "def %%v%lld neg.z", id, 0, 0));
            break;
        case IR_MUL: {
            if (d->wrap != IR_WRAP_EXACT || d->n_operands < 2) break;
            for (int k = 0; k < 2; k++) {
                __int128 kc;
                IrValue *o = d->operands[1 - k];
                if (!jg_const_of(g, d->operands[k], &kc) || !jg_is_zint(o->type)) continue;
                t[0].var = jb_val(B, o); t[0].c = kc;
                jb_def(B, x, t, 1, jb_str(B, "def %%v%lld mul.z", id, 0, 0));
                break;
            }
            break;
        }
        case IR_SDIV: case IR_SREM: case IR_UDIV: case IR_UREM: {
            __int128 c;
            if (d->n_operands < 2 || !jg_is_zint(d->operands[0]->type) || !jg_const_of(g, d->operands[1], &c) || c == 0) break;
            int32_t xv = jb_val(B, d->operands[0]);
            JLT r[2];
            if (d->op == IR_SDIV || d->op == IR_UDIV) {          // x is q, the remainder fresh
                r[0].var = xv; r[0].c = 1; r[1].var = x; r[1].c = -c;
                int32_t m = jb_fresh(B, "rem", id, r, 2, 1);
                jb_divmod(B, xv, x, m, c, false, false, jb_str(B, "def %%v%lld div.z", id, 0, 0));
            } else {                                             // x is the remainder, the quotient fresh
                r[0].var = xv; r[0].c = 1; r[1].var = x; r[1].c = -1;
                int32_t q = jb_fresh(B, "quot", id, r, 2, c);
                jb_divmod(B, xv, q, x, c, false, false, jb_str(B, "def %%v%lld rem.z", id, 0, 0));
            }
            break;
        }
        default: break;
    }
}
// x, a cell's version or a slice cell's length, is `of`, the same of the version it copies.
static void jb_copy(JB *B, int32_t x, const JVer *v, int32_t of) {
    JLT t[1]; t[0].var = of; t[0].c = 1;
    char o[160]; snprintf(o, sizeof o, "store %s@havoc.bb%lld.%lld copy", B->g->cname[v->cell], (long long)v->blk, (long long)v->idx);
    char *os = JG_NEW(B->g, char, strlen(o) + 1);
    if (os) jb_def(B, x, t, 1, strcpy(os, o)); else B->fail = true;
}
static void jb_state(JB *B, int32_t x) {
    JG *g = B->g;
    if (B->kind[x] == 1) {                                     // a cell's version
        JVer *v = &g->ver[B->key[x]];
        jb_type(B, x, v->slot, g->cname[v->cell], -1);
        if (v->kind == JV_HAVOC && v->copy >= 0 && jg_is_int(v->slot)) jb_copy(B, x, v, jb_ver(B, v->copy));   // a copied element or field
        if (v->kind == JV_HAVOC && v->spv && v->spart >= 0) {     // a store of a call's struct result's field
            JLT t[1]; t[0].var = jb_part(B, v->spv, v->spart); t[0].c = 1;
            jb_def(B, x, t, 1, jb_str(B, "store part %%v%lld.%lld", v->spv->id, v->spart, 0));
        }
        if (v->kind == JV_HAVOC && v->hprev >= 0) {               // a call's frame rule: its callee's summaries
            IrInstr *ci = g->blk[v->blk]->instrs;
            for (int32_t q = 0; q < v->idx && ci; q++) ci = ci->next;
            IrFunc *h = ci && ci->op == IR_CALL ? jg_callee(g, ci) : NULL;
            if (h && jg_same_module(h, g->f)) jb_call_claims(B, ci, h, v->blk, v->idx, true);
        }
        if (v->kind == JV_STORE && jg_store_exact(v)) {
            // the version is the value stored; a value of another type lands in the slot, and that
            // landing's obligation is the guarantee the slot's range above rests on
            JLT t[1]; t[0].var = jb_val(B, v->stored); t[0].c = 1;
            char o[96]; snprintf(o, sizeof o, "store %s@bb%lld.%lld", g->cname[v->cell], (long long)v->blk, (long long)v->idx);
            char *os = JG_NEW(g, char, strlen(o) + 1);
            if (os) strcpy(os, o); else B->fail = true;
            jb_def(B, x, t, 1, os);
        }
        if (v->kind == JV_HAVOC && v->es && v->ek == JEK_MAX && v->eprev >= 0 && B->jS < 0 && jg_max_bounded(g, v->eprev)) {
            // C.7: the largest element after a store `a[i] = s`: at least s, and at most s or the
            // largest before (every other element is as it was); stated where the largest before
            // can be bounded (jg_max_bounded)
            int32_t sv = jb_val(B, v->es->operands[1]), pv = jb_ver(B, v->eprev);
            const char *o = jb_str(B, "store max@havoc.bb%lld.%lld", v->blk, v->idx, 0);
            JLT t[2]; t[0].var = sv; t[0].c = 1; t[1].var = x; t[1].c = -1;
            jb_atom(B, o, t, 2, J_LE, 0);
            JCons cs[2]; JLT u0[2], u1[2];
            u0[0].var = x; u0[0].c = 1; u0[1].var = pv; u0[1].c = -1;
            u1[0].var = x; u1[0].c = 1; u1[1].var = sv; u1[1].c = -1;
            if (!jb_cons(B, u0, 2, J_LE, 0, &cs[0]) || !jb_cons(B, u1, 2, J_LE, 0, &cs[1])) { B->fail = true; return; }
            jb_orn(B, o, cs, 2);
        }
        if (v->kind == JV_HAVOC && v->es && v->ek >= 0 && v->eprev >= 0 && B->jS < 0) {
            // an element a store `a[i] = s` may have written (jg_elem_store): i = k and it is s, or
            // i is another index and it is what it was (one case per side; not inside a disjunct)
            IrInstr *ep = g->def[v->es->operands[0]->id];
            int32_t iv = jb_val(B, ep->operands[1]), sv = jb_val(B, v->es->operands[1]), pv = jb_ver(B, v->eprev);
            char o[96]; snprintf(o, sizeof o, "store %s@havoc.bb%lld.%lld element", g->cname[v->cell], (long long)v->blk, (long long)v->idx);
            char *os = JG_NEW(g, char, strlen(o) + 1);
            JHyp *h = os ? jb_hyp(B, strcpy(os, o)) : NULL;
            if (!h || !(h->dis = JG_NEW(g, JConj, 3))) { B->fail = true; return; }
            h->disj = true; h->ndis = 3;
            for (int dd = 0; dd < 3 && !B->fail; dd++) {
                if (!(h->dis[dd].c = JG_NEW(g, JCons, 2))) { B->fail = true; return; }
                h->dis[dd].nc = 2;
                JLT t[2];
                t[0].var = iv; t[0].c = dd == 2 ? -1 : 1;              // i = k, i <= k - 1, -i <= -(k + 1)
                jb_cons(B, t, 1, dd == 0 ? J_EQ : J_LE, dd == 0 ? v->ek : dd == 1 ? v->ek - 1 : -(v->ek + 1), &h->dis[dd].c[0]);
                t[0].var = x; t[0].c = 1; t[1].var = dd == 0 ? sv : pv; t[1].c = -1;
                jb_cons(B, t, 2, J_EQ, 0, &h->dis[dd].c[1]);
            }
        }
        if (v->kind == JV_JOIN || v->kind == JV_HEAD) jb_claims(B, v);
        if (v->kind == JV_HEAD && g->csyn[v->cell] && g->coff[v->cell] == JCOFF_MAXU && B->jS < 0) jb_fill_link(B, x, v);   // C.7
        if (g->ngc) jb_ver_guarded(B, B->key[x]);             // a call's guarded claims about it (s21)
        if (B->fail) return;
        IrValue *lo = v->kind == JV_HEAD ? jg_counter(g, v->blk, v->cell, false) : NULL;
        if (lo) {                                              // a counter's floor (s22): lo <= c
            char o[96]; snprintf(o, sizeof o, "counter %s@head.bb%lld", g->cname[v->cell], (long long)v->blk);
            char *os = JG_NEW(g, char, strlen(o) + 1);
            if (!os) { B->fail = true; return; }
            JLT t[2]; t[0].var = jb_val(B, lo); t[0].c = 1; t[1].var = x; t[1].c = -1;
            jb_atom(B, strcpy(os, o), t, 2, J_LE, 0);
        }
        return;
    }
    if (B->kind[x] == 4) {                                     // a slice cell version's length
        const JVer *lv = &g->ver[B->key[x]]; const IrType *st = g->cty[lv->cell];
        if (lv->kind == JV_HAVOC && lv->copy >= 0) jb_copy(B, x, lv, jb_cell_len(B, lv->copy));   // a copied struct's
        char ob[160]; snprintf(ob, sizeof ob, "objsize %s", g->cname[g->ver[B->key[x]].cell]);
        char *o = JG_NEW(g, char, strlen(ob) + 1);
        if (!o) { B->fail = true; return; }
        strcpy(o, ob);
        JLT t[1]; t[0].var = x;
        t[0].c = -1; jb_atom(B, o, t, 1, J_LE, 0);
        t[0].c = 1;  jb_atom(B, o, t, 1, J_LE, jg_len_max(st));
        return;
    }
    if (B->kind[x] == 2) {                                     // a slice's length
        IrValue *s = jg_value(g, B->key[x]);
        IrType *st = s ? s->type : NULL;
        JLT t[1]; t[0].var = x;
        t[0].c = -1; jb_atom(B, jb_str(B, "objsize %%v%lld", B->key[x], 0, 0), t, 1, J_LE, 0);
        t[0].c = 1;  jb_atom(B, jb_str(B, "objsize %%v%lld", B->key[x], 0, 0), t, 1, J_LE, jg_len_max(st));
        IrInstr *d = g->def[B->key[x]];
        if (d && d->op == IR_CALL) jb_value_call(B, s);         // a callee's return claims on len(ret)
        if (d && d->op == IR_MAKE_SLICE && d->n_operands >= 2 && jg_is_int(d->operands[1]->type)) {
            JLT u[1]; u[0].var = jb_val(B, d->operands[1]); u[0].c = 1;
            jb_def(B, x, u, 1, jb_str(B, "def %%v%lld make_slice", B->key[x], 0, 0));
        }
        return;
    }
    if (B->kind[x] == 5) {                                     // a struct value's field (s15)
        IrValue *sv = g->partv[B->key[x]]; int32_t k = g->partk[B->key[x]];
        jb_type(B, x, sv->type->fields[k], "%v", sv->id);
        IrInstr *d = sv->id >= 0 && sv->id < g->nv ? g->def[sv->id] : NULL;
        if (d && d->op == IR_STRUCT_NEW && k < d->n_operands && d->operands[k] && jg_is_int(d->operands[k]->type) &&
            jg_lands_exact(d->operands[k]->type, sv->type->fields[k])) {   // its constructor's operand
            JLT t[1]; t[0].var = jb_val(B, d->operands[k]); t[0].c = 1;
            jb_def(B, x, t, 1, jb_str(B, "def %%v%lld.%lld field", sv->id, k, 0));
        }
        if (d && d->op == IR_CALL) jb_value_call(B, sv);        // a callee's return claims on ret.k
        return;
    }
    if (B->kind[x] != 0) return;
    int32_t id = B->key[x];
    IrInstr *d = g->def[id];
    IrValue *v = d ? d->result : NULL;
    if (!v) {                                                  // a parameter
        for (IrParam *p = g->f->params; p; p = p->next)
            if (p->value && p->value->id == id) { jb_type(B, x, p->value->type, "%v", id); break; }
        return;
    }
    if (jg_is_zint(v->type)) { jb_zint_def(B, x, d, id); return; }
    if (!jg_is_int(v->type)) return;
    // a constant's definition pins it; its range would say nothing more
    if (id != B->self && d->op != IR_CONST && jg_count_fits(d)) jb_type(B, x, v->type, "%v", id);
    JLT t[2];
    switch (d->op) {
        case IR_CONST:
            jb_defk(B, x, NULL, 0, jg_const(d), jb_str(B, "def %%v%lld const", id, 0, 0));
            break;
        case IR_LOAD: {                                        // a[i]: the element the index names (R7)
            JELoad *el = g->eload ? g->eload[id] : NULL;
            // an element of a SENTINEL slice (`T[:0]`, PE.16): at index len it is the 0 storage holds
            // there, `i <= len - 1 | value = 0`, VC-wide only (a disjunct holds no disjunction)
            IrInstr *sep = jg_sentinel_elem(g, d->n_operands >= 1 ? d->operands[0] : NULL);
            if (sep && B->jS < 0) {
                JCons cs[2]; JLT u[2];
                u[0].var = jb_val(B, sep->operands[1]); u[0].c = 1;
                u[1].var = jb_len(B, g->def[sep->operands[0]->id]->operands[0]); u[1].c = -1;
                if (jb_cons(B, u, 2, J_LE, -1, &cs[0])) {
                    u[0].var = x; u[0].c = 1;
                    if (jb_cons(B, u, 1, J_EQ, 0, &cs[1])) jb_or2(B, jb_str(B, "def %%v%lld sentinel", id, 0, 0), cs, 1, 1);
                }
            }
            if (!el) {
                jb_table_load(B, x, d, id);
                // the value an earlier load of the same address read, no write between (s9)
                int32_t tw = g->loadver && g->loadver[id] < 0 ? jg_load_twin(g, d) : -1;
                if (tw >= 0 && jg_is_int(v->type)) {
                    t[0].var = jb_val(B, jg_value(g, tw)); t[0].c = 1;
                    jb_def(B, x, t, 1, jb_str(B, "def %%v%lld load.same", id, 0, 0));
                }
                if (g->mload && g->mload[id] >= 0 && jg_max_bounded(g, g->mload[id])) {   // C.7: at most the array's largest element
                    JLT u[2]; u[0].var = x; u[0].c = 1; u[1].var = jb_ver(B, g->mload[id]); u[1].c = -1;
                    jb_atom(B, jb_str(B, "def %%v%lld max.elem", id, 0, 0), u, 2, J_LE, 0);
                }
                break;
            }
            if (B->jS >= 0) break;                             // a disjunct holds no disjunction
            int32_t xi = jb_val(B, el->ix);
            JHyp *h = jb_hyp(B, jb_str(B, "def %%v%lld element", id, 0, 0));
            if (!h) break;
            h->disj = true; h->ndis = el->n + (el->oob ? 2 : 0);
            if (!(h->dis = JG_NEW(g, JConj, h->ndis))) { B->fail = true; break; }
            for (int32_t q = 0; q < 2 && el->oob && !B->fail; q++) {   // outside: i <= -1, or i >= n
                JConj *cj = &h->dis[el->n + q];
                cj->nc = 1;
                if (!(cj->c = JG_NEW(g, JCons, 1))) { B->fail = true; break; }
                JLT u[1]; u[0].var = xi; u[0].c = q ? -1 : 1;
                jb_cons(B, u, 1, J_LE, q ? -(__int128)el->n : -1, &cj->c[0]);
            }
            for (int32_t k = 0; k < el->n && !B->fail; k++) {
                JConj *cj = &h->dis[k];
                cj->nc = 2;
                if (!(cj->c = JG_NEW(g, JCons, 2))) { B->fail = true; break; }
                JLT u[2];
                u[0].var = xi; u[0].c = 1; jb_cons(B, u, 1, J_EQ, k, &cj->c[0]);
                u[0].var = x; u[0].c = 1; u[1].var = jb_ver(B, el->ver[k]); u[1].c = -1; jb_cons(B, u, 2, J_EQ, 0, &cj->c[1]);
            }
            break;
        }
        case IR_ADD: case IR_SUB:
            if (d->n_operands < 2 || !jg_is_int(d->operands[0]->type) || !jg_is_int(d->operands[1]->type)) break;
            if (d->wrap == IR_WRAP_MODULAR || (d->unchecked && !v->type->is_signed && d->wrap == IR_WRAP_CHECK)) {
                jb_wrap(B, x, d, id);                          // `+%`, `-%`, and unsigned arithmetic in `unsafe`
                break;
            }
            if (d->wrap != IR_WRAP_CHECK) break;
            if (d->unchecked) {                                // a SIGNED one in `unsafe`: exact only where
                JRange ra, rb;                                 // its operands' static ranges keep it in its type
                if (!jg_static_range(g, d->operands[0], &ra, 0) || !jg_static_range(g, d->operands[1], &rb, 0)) break;
                __int128 slo = d->op == IR_ADD ? ra.lo + rb.lo : ra.lo - rb.hi, shi = d->op == IR_ADD ? ra.hi + rb.hi : ra.hi - rb.lo;
                if (v->type->bits < 1 || v->type->bits > 64 || slo < jg_width_lo(v->type) || shi > jg_width_hi(v->type)) break;
            }
            t[0].var = jb_val(B, d->operands[0]); t[0].c = 1;
            t[1].var = jb_val(B, d->operands[1]); t[1].c = d->op == IR_ADD ? 1 : -1;
            jb_def(B, x, t, 2, jb_str(B, d->op == IR_ADD ? "def %%v%lld add" : "def %%v%lld sub", id, 0, 0));
            break;
        case IR_NEG:
            if (d->wrap != IR_WRAP_CHECK || d->unchecked || d->n_operands < 1 || !jg_is_int(d->operands[0]->type)) break;
            t[0].var = jb_val(B, d->operands[0]); t[0].c = -1;
            jb_def(B, x, t, 1, jb_str(B, "def %%v%lld neg", id, 0, 0));
            break;
        case IR_BNOT:                                          // exact: interp.h wraps ~x into the type,
            // which is -x - 1 for a signed w-bit x (never out of range) and (2^w - 1) - x for an
            // unsigned one; a result of another type, a bool or a vector states nothing
            if (d->n_operands < 1 || !d->operands[0]->type || d->operands[0]->type->kind != IRT_INT || !v->type || v->type->kind != IRT_INT ||
                !jg_same_int_type(d->operands[0]->type, v->type) || v->type->bits < 1 || v->type->bits > 64) break;
            t[0].var = jb_val(B, d->operands[0]); t[0].c = -1;
            jb_defk(B, x, t, 1, v->type->is_signed ? -1 : (((__int128)1 << v->type->bits) - 1), jb_str(B, "def %%v%lld bnot", id, 0, 0));
            break;
        case IR_MUL: {
            if (d->wrap == IR_WRAP_MODULAR && jg_wrap_op(d)) { jb_wrap(B, x, d, id); break; }   // `c *% y`, its cases
            if (d->wrap != IR_WRAP_CHECK || d->unchecked || d->n_operands < 2) break;
            bool lin = false;
            for (int k = 0; k < 2 && !lin; k++) {
                IrValue *o = d->operands[1 - k]; __int128 kc;
                if (!(jg_const_of(g, d->operands[k], &kc) || jg_load_const(g, d->operands[k], &kc, 0)) || !jg_is_int(o->type)) continue;
                t[0].var = jb_val(B, o); t[0].c = kc;
                jb_def(B, x, t, 1, jb_str(B, "def %%v%lld mul", id, 0, 0));
                lin = true;
            }
            JRange h;                                          // two variables: between the corners
            if (!lin && jg_mul_hull(g, d, &h)) jb_range(B, x, &h, jb_str(B, "def %%v%lld mul.hull", id, 0, 0));
            if (!lin) jb_mul_mono(B, x, d, id);
            if (!lin) jb_mul_rel(B, x, d, id);                // a square's, or a quotient bound's (s29)
            if (!lin) jb_mul_box(B, x, d, id);                // over its factors' boxes (McCormick)
            if (!lin) jb_ghost_def(B, x, d, id);              // a loop's product as its ghosts (s31)
            // two factors >= 0 by their static ranges (u64 * u64): the product is >= 0 (s29: the
            // hull says it where the corners fit, and nothing did where they leave the type)
            JRange r0, r1;
            if (!lin && jg_static_range(g, d->operands[0], &r0, 0) && r0.lo >= 0 && jg_static_range(g, d->operands[1], &r1, 0) && r1.lo >= 0) {
                t[0].var = x; t[0].c = -1; jb_atom(B, jb_str(B, "def %%v%lld mul.nonneg", id, 0, 0), t, 1, J_LE, 0);
            }
            // two variables of an exact product: where both are >= 1, it is at least each (p - b =
            // b(a - 1) >= 0), so `fact(n) = n *? fact(n - 1)` keeps fact >= 1 (s6). Two disjunctions of
            // three, VC-wide only: a disjunct holds no disjunction
            if (!lin && B->jS < 0 && jg_is_int(d->operands[0]->type) && jg_is_int(d->operands[1]->type)) {
                int32_t av = jb_val(B, d->operands[0]), bv = jb_val(B, d->operands[1]);
                const char *o = jb_str(B, "def %%v%lld mul.sign", id, 0, 0);
                for (int w = 0; w < 2; w++) {
                    JCons cs[3]; JLT tt[2];
                    tt[0].var = av; tt[0].c = 1; if (!jb_cons(B, tt, 1, J_LE, 0, &cs[0])) break;
                    tt[0].var = bv; tt[0].c = 1; if (!jb_cons(B, tt, 1, J_LE, 0, &cs[1])) break;
                    tt[0].var = w ? av : bv; tt[0].c = 1; tt[1].var = x; tt[1].c = -1;
                    if (!jb_cons(B, tt, 2, J_LE, 0, &cs[2])) break;
                    jb_orn(B, o, cs, 3);
                }
            }
            break;
        }
        case IR_CAST:
            // from a FLOAT, checked: trunc(x), which F1 or F2 bounds at the conversion (P3.3)
            if (d->n_operands >= 1 && d->operands[0]->type && d->operands[0]->type->kind == IRT_FLOAT && v->type->kind == IRT_INT &&
                d->wrap == IR_WRAP_CHECK && !d->unchecked) {
                JRange fr; bool hl, hh;
                if (!jg_f2i(g, g->defblk[id], g->defidx[id], d->operands[0], &fr, &hl, &hh)) break;
                const char *o = jb_str(B, "def %%v%lld f2i", id, 0, 0);
                if (hl) { t[0].var = x; t[0].c = -1; jb_atom(B, o, t, 1, J_LE, -fr.lo); }
                if (hh) { t[0].var = x; t[0].c = 1;  jb_atom(B, o, t, 1, J_LE, fr.hi); }
                break;
            }
            // into an integer only: a cast to bool is 1 for any nonzero value (§3's Q row)
            if (d->n_operands < 1 || !jg_is_int(d->operands[0]->type) || v->type->kind != IRT_INT) break;
            if (d->wrap == IR_WRAP_MODULAR) {                   // it wraps (ii_cast); a checked one's flag waives nothing (I.69)
                jb_wrapto(B, x, jb_val(B, d->operands[0]), v->type, "wrap", id, jb_str(B, "def %%v%lld cast.wrap", id, 0, 0));
                break;
            }
            if (d->wrap != IR_WRAP_CHECK) break;                // `as|` clamps: nothing stated
            t[0].var = jb_val(B, d->operands[0]); t[0].c = 1;
            jb_def(B, x, t, 1, jb_str(B, "def %%v%lld cast", id, 0, 0));
            break;
        case IR_SLICE_LEN:
            if (d->n_operands < 1) break;
            t[0].var = jb_len(B, d->operands[0]); t[0].c = 1;
            jb_def(B, x, t, 1, jb_str(B, "def %%v%lld slice_len", id, 0, 0));
            break;
        // DIV and REM by a constant: x = c*q + m, truncating (interp.h:463-475). A signed quotient
        // exists only where its CHECK held (divovf is that obligation); a MODULAR or waived one may
        // have wrapped, so it is stated nothing about.
        case IR_SDIV: case IR_UDIV: case IR_SREM: case IR_UREM: {
            __int128 c;
            if (d->n_operands < 2 || !jg_is_int(d->operands[0]->type)) break;
            bool uns = jg_uns(d->operands[0]->type);
            if (!uns && d->unchecked) break;
            // a MODULAR signed quotient or remainder by a constant other than 0 and -1: only MIN / -1
            // wraps (interp.h), so it is the checked one's value (LeikeHeizmann-WST2014-Ex9's wrap port,
            // `x = x /% 2`, had nothing stated for x and no ranking); `/|` and a variable divisor as before
            if (!uns && d->wrap != IR_WRAP_CHECK &&
                (d->wrap != IR_WRAP_MODULAR || !jg_const_of(g, d->operands[1], &c) || c == 0 || c == -1)) break;
            JRange dy;
            if (!jg_static_range(g, d->operands[1], &dy, 0) || !jg_div_exact(d, &dy)) break;
            if (!jg_const_of(g, d->operands[1], &c)) {           // a variable divisor: between bounds
                JRange h;
                bool dv = d->op == IR_SDIV || d->op == IR_UDIV;
                const char *o = jb_str(B, dv ? "def %%v%lld div.hull" : "def %%v%lld rem.hull", id, 0, 0);
                if (jg_divrem_hull(g, d, &h)) jb_range(B, x, &h, o);
                // a signed quotient by a variable y: where y >= 1 it is between 0 and x, on x's side (`/`
                // truncates toward zero, interp.h, and y >= 1 leaves no /0 and no MIN / -1), and where
                // y >= 2 and x >= 0, at most half of x (div.half). Disjunctions of three, VC-wide only (s6)
                if (dv && !uns && B->jS < 0 && jg_is_int(d->operands[1]->type)) {
                    int32_t xv0 = jb_val(B, d->operands[0]), yv0 = jb_val(B, d->operands[1]);
                    const char *os = jb_str(B, "def %%v%lld div.sign", id, 0, 0);
                    for (int w = 0; w < 4; w++) {
                        JCons cs[3]; JLT tt[2];
                        tt[0].var = yv0; tt[0].c = 1; if (!jb_cons(B, tt, 1, J_LE, 0, &cs[0])) break;            // y <= 0
                        int pos = w < 2;                                                                       // the x >= 0 side
                        tt[0].var = xv0; tt[0].c = pos ? 1 : -1; if (!jb_cons(B, tt, 1, J_LE, -1, &cs[1])) break;  // x <= -1 | -x <= -1
                        if (w % 2 == 0) { tt[0].var = x; tt[0].c = pos ? -1 : 1; if (!jb_cons(B, tt, 1, J_LE, 0, &cs[2])) break; }   // q >= 0 | q <= 0
                        else { tt[0].var = x; tt[0].c = pos ? 1 : -1; tt[1].var = xv0; tt[1].c = pos ? -1 : 1; if (!jb_cons(B, tt, 2, J_LE, 0, &cs[2])) break; }   // q <= x | x <= q
                        jb_orn(B, os, cs, 3);
                    }
                    {   // y >= 2 and x >= 0: 2q <= x
                        JCons cs[3]; JLT tt[2];
                        tt[0].var = yv0; tt[0].c = 1;
                        if (jb_cons(B, tt, 1, J_LE, 1, &cs[0])) {                                          // y <= 1
                            tt[0].var = xv0; tt[0].c = 1;
                            if (jb_cons(B, tt, 1, J_LE, -1, &cs[1])) {                                     // x <= -1
                                tt[0].var = x; tt[0].c = 2; tt[1].var = xv0; tt[1].c = -1;
                                if (jb_cons(B, tt, 2, J_LE, 0, &cs[2])) jb_orn(B, jb_str(B, "def %%v%lld div.half", id, 0, 0), cs, 3);   // 2q - x <= 0
                            }
                        }
                    }
                }
                // a remainder below its divisor itself (`i % s.len < s.len`): an unsigned one where y >= 0
                // (nonzero where it completes; um1: UREM by a SIGNED y completes for y < 0 too, 5 % -3 is
                // 2, and lowering's not emitting one is no reason), a signed one where x >= 0 and y >= 1
                JRange ra, rb;
                if (!jg_static_range(g, d->operands[0], &ra, 0) || !jg_static_range(g, d->operands[1], &rb, 0)) break;
                int32_t xv = jb_val(B, d->operands[0]), yv = jb_val(B, d->operands[1]);
                if (!dv && (d->op == IR_UREM ? rb.lo >= 0 : ra.lo >= 0 && rb.lo >= 1)) {
                    t[0].var = x; t[0].c = 1; t[1].var = yv; t[1].c = -1;
                    jb_atom(B, o, t, 2, J_LE, -1);
                }
                // and the dividend: x >= 0 keeps a remainder within [0, x] (of x's sign, |r| <= |x|);
                // over y in [lo, hi], lo >= 1 (a divisor >= 0 is nonzero where it completes), x = q*y + r
                // with 0 <= r <= y - 1 gives lo*q <= x <= hi*q + hi - 1
                if (ra.lo < 0) break;
                if (!dv) {
                    t[0].var = x; t[0].c = 1; t[1].var = xv; t[1].c = -1; jb_atom(B, o, t, 2, J_LE, 0);
                    // ru1: below its divisor, a dividend >= 0 is its own remainder (its quotient is 0):
                    // `y - x <= 0 | x - r <= 0`, VC-wide only, a divisor >= 1 (a signed one by its
                    // range; an unsigned one where it completes). With r <= x above, `x % y == x` for
                    // 0 <= x < y, which a constant divisor's split proved and a variable one did not (an
                    // UREM's y < 0 is no exception: y <= x)
                    if (B->jS < 0 && (d->op == IR_UREM || rb.lo >= 1)) {
                        JCons cs[2]; JLT u[2];
                        u[0].var = yv; u[0].c = 1; u[1].var = xv; u[1].c = -1;
                        if (jb_cons(B, u, 2, J_LE, 0, &cs[0])) {
                            u[0].var = xv; u[0].c = 1; u[1].var = x; u[1].c = -1;
                            if (jb_cons(B, u, 2, J_LE, 0, &cs[1])) jb_orn(B, jb_str(B, "def %%v%lld rem.unit", id, 0, 0), cs, 2);
                        }
                    }
                    break;
                }
                // and whether it is 0 (s29, B4: isqrt's `n / x` >= 1 where 1 <= x <= n), a divisor >= 0
                // being >= 1 where it completes: `x <= y - 1 , q <= 0 | x >= y , q >= 1`, VC-wide only
                if (rb.lo >= 0 && B->jS < 0) {
                    JCons cs[4]; JLT u[2]; bool ok = true;
                    u[0].var = xv; u[0].c = 1; u[1].var = yv; u[1].c = -1; ok = ok && jb_cons(B, u, 2, J_LE, -1, &cs[0]);
                    u[0].var = x; u[0].c = 1; ok = ok && jb_cons(B, u, 1, J_LE, 0, &cs[1]);
                    u[0].var = xv; u[0].c = -1; u[1].var = yv; u[1].c = 1; ok = ok && jb_cons(B, u, 2, J_LE, 0, &cs[2]);
                    u[0].var = x; u[0].c = -1; ok = ok && jb_cons(B, u, 1, J_LE, -1, &cs[3]);
                    if (ok) jb_or2(B, jb_str(B, "def %%v%lld div.unit", id, 0, 0), cs, 2, 2);
                }
                __int128 lo = rb.lo == 0 ? 1 : rb.lo;
                if (lo < 1) break;
                t[0].var = x; t[0].c = lo; t[1].var = xv; t[1].c = -1; jb_atom(B, o, t, 2, J_LE, 0);
                t[0].var = x; t[0].c = -rb.hi; t[1].var = xv; t[1].c = 1; jb_atom(B, o, t, 2, J_LE, rb.hi - 1);
                break;
            }
            if (c == 0) break;
            int32_t xv = jb_val(B, d->operands[0]);
            JLT r[2];
            IrValue *pv = jg_divrem_partner(g, d, c);           // the pair's other, current here (dr1)
            if (d->op == IR_SDIV || d->op == IR_UDIV) {          // x is q = x, remainder fresh
                r[0].var = xv; r[0].c = 1; r[1].var = x; r[1].c = -c;
                int32_t m = pv ? jb_val(B, pv) : jb_fresh(B, "rem", id, r, 2, 1);
                jb_divmod(B, xv, x, m, c, uns, false, jb_str(B, pv ? "def %%v%lld div.pair" : "def %%v%lld div", id, 0, 0));
            } else {                                             // x is the remainder, quotient fresh
                r[0].var = xv; r[0].c = 1; r[1].var = x; r[1].c = -1;
                int32_t q = pv ? jb_val(B, pv) : jb_fresh(B, "quot", id, r, 2, c);
                jb_divmod(B, xv, q, x, c, uns, false, jb_str(B, pv ? "def %%v%lld rem.pair" : "def %%v%lld rem", id, 0, 0));
            }
            break;
        }
        // shifts by a constant k: LSHR of an unsigned value and ASHR are a FLOORED division by 2^k
        // (I.179); SHL under CHECK is 2^k * x, its overflow its own obligation
        case IR_LSHR: case IR_ASHR: case IR_SHL: {
            __int128 k;
            JRange sr, sx;                                       // bt1: a right shift is between x and 0 or -1, so its
            if (d->op != IR_SHL && (d->n_operands < 1 || !d->result || !jg_width_range(d->result->type, &sr) ||   // type
                !jg_width_range(d->operands[0]->type, &sx) || !jr_in(&sx, &sr))) break;                           // holds x's
            if (d->op == IR_SHL && d->n_operands >= 2 && !jg_const_of(g, d->operands[1], &k)) {   // by a variable
                JRange h;
                if (jg_op_range(g, d, &h, -1)) jb_range(B, x, &h, jb_str(B, "def %%v%lld shl.hull", id, 0, 0));
                break;
            }
            // sr1: a RIGHT shift by a variable count, where it completes (its obligation owes the
            // count in [0, w-1]): floor(x / 2^b), so 0 <= r <= x for x >= 0 (unsigned, or by its
            // static range), x <= r <= -1 for x <= -1; VC-wide disjunctions for a signed x of
            // either sign. Nothing was stated: `q >> b` with q <= 1000 was E086 on `x + 1`, and
            // even `assert x <= 1000` was refused
            if ((d->op == IR_LSHR || d->op == IR_ASHR) && d->n_operands >= 2 && !jg_const_of(g, d->operands[1], &k) &&
                !d->unchecked && d->operands[0]->type && d->operands[0]->type->kind == IRT_INT && jg_is_int(d->operands[1]->type)) {
                if (d->op == IR_LSHR && !jg_uns(d->operands[0]->type)) break;
                JRange h, ra;
                const char *o = jb_str(B, "def %%v%lld shr.var", id, 0, 0);
                if (jg_op_range(g, d, &h, -1)) jb_range(B, x, &h, o);
                int32_t xv = jb_val(B, d->operands[0]);
                if (B->fail || xv == x) break;
                JLT u[2];
                if (d->op == IR_LSHR || jg_nonneg(g, d->operands[0], &ra)) {
                    u[0].var = x; u[0].c = -1; jb_atom(B, o, u, 1, J_LE, 0);                      // r >= 0
                    u[0].var = x; u[0].c = 1; u[1].var = xv; u[1].c = -1; jb_atom(B, o, u, 2, J_LE, 0);   // r <= x
                    break;
                }
                if (B->jS >= 0) break;
                for (int w2 = 0; w2 < 4; w2++) {                 // x <= -1 | r >= 0, x <= -1 | r <= x,
                    JCons cs[2];                                 // x >= 0 | r >= x, x >= 0 | r <= -1
                    bool neg = w2 < 2;
                    u[0].var = xv; u[0].c = neg ? 1 : -1;
                    if (!jb_cons(B, u, 1, J_LE, neg ? -1 : 0, &cs[0])) break;
                    if (w2 == 0) { u[0].var = x; u[0].c = -1; if (!jb_cons(B, u, 1, J_LE, 0, &cs[1])) break; }
                    else if (w2 == 3) { u[0].var = x; u[0].c = 1; if (!jb_cons(B, u, 1, J_LE, -1, &cs[1])) break; }
                    else { u[0].var = x; u[0].c = w2 == 1 ? 1 : -1; u[1].var = xv; u[1].c = w2 == 1 ? -1 : 1; if (!jb_cons(B, u, 2, J_LE, 0, &cs[1])) break; }
                    jb_orn(B, o, cs, 2);
                }
                break;
            }
            if (d->n_operands < 2 || !jg_const_of(g, d->operands[1], &k) || !jg_is_int(d->operands[0]->type)) break;
            const IrType *xt = d->operands[0]->type;
            int w = xt->kind == IRT_BOOL ? 1 : xt->bits;
            if (k < 0 || k >= w || k > 63) break;
            int32_t xv = jb_val(B, d->operands[0]);
            __int128 p = (__int128)1 << k;
            if (d->op == IR_SHL) {
                if (d->wrap == IR_WRAP_MODULAR && !d->unchecked && d->result && jg_is_int(d->result->type) && xt->kind == IRT_INT &&
                    d->result->type->kind == IRT_INT && d->result->type->bits == w) {   // bt1: the result's modulus
                    // bw1: `x <<% k` is 2^k * x mod 2^w, the result in its type's range: r = 2^k*x -
                    // 2^w*z, z fresh (`x u8 = 200; x <<% 1` is 144, E012 before)
                    __int128 M = (__int128)1 << w;
                    JLT r[2]; r[0].var = xv; r[0].c = p; r[1].var = x; r[1].c = -1;
                    int32_t z = jb_fresh(B, "shlk", id, r, 2, M);
                    if (B->fail) break;
                    JLT u[3]; u[0].var = x; u[0].c = 1; u[1].var = xv; u[1].c = -p; u[2].var = z; u[2].c = M;
                    jb_atom(B, jb_str(B, "def %%v%lld shl.wrap", id, 0, 0), u, 3, J_EQ, 0);
                    break;
                }
                if (d->wrap != IR_WRAP_CHECK || d->unchecked) break;
                t[0].var = xv; t[0].c = p;
                jb_def(B, x, t, 1, jb_str(B, "def %%v%lld shl", id, 0, 0));
                break;
            }
            if (d->op == IR_LSHR && !jg_uns(xt)) break;          // lowering picks LSHR for unsigned only
            JLT r[2]; r[0].var = xv; r[0].c = 1; r[1].var = x; r[1].c = -p;
            int32_t m = jb_fresh(B, "rem", id, r, 2, 1);
            jb_divmod(B, xv, x, m, p, false, true, jb_str(B, d->op == IR_LSHR ? "def %%v%lld lshr" : "def %%v%lld ashr", id, 0, 0));
            break;
        }
        // AND with a non-negative constant c: in [0, c] whatever x is (two's complement), and at
        // most x when x is unsigned (L-bit's exact half)
        case IR_OR: case IR_XOR: {                             // between bounds from the static ranges
            JRange h, ra, rb;
            if (d->op == IR_XOR) jb_bit01(B, x, d, id);       // of two 0/1 values, exactly (bf1)
            jb_bits_exact(B, x, d, id);                        // exactly where bw1's rules say
            if (jg_op_range(g, d, &h, -1)) jb_range(B, x, &h, jb_str(B, d->op == IR_OR ? "def %%v%lld or.hull" : "def %%v%lld xor.hull", id, 0, 0));
            // C.3: of two operands >= 0, an or is at least each and at most their sum (x | y = x + y -
            // (x & y), and 0 <= x & y <= min(x, y)), an xor at most their sum (x ^ y = x + y - 2(x & y))
            if (d->n_operands >= 2 && jg_nonneg(g, d->operands[0], &ra) && jg_nonneg(g, d->operands[1], &rb) &&
                jg_bit_in(g, d, 0) && jg_bit_in(g, d, 1)) {
                int32_t a = jb_val(B, d->operands[0]), b = jb_val(B, d->operands[1]);
                const char *o = jb_str(B, d->op == IR_OR ? "def %%v%lld or.sum" : "def %%v%lld xor.sum", id, 0, 0);
                if (a != b && a != x && b != x) {                  // fresh arrays: jb_atom sorts its terms
                    JLT u[3]; u[0].var = x; u[0].c = 1; u[1].var = a; u[1].c = -1; u[2].var = b; u[2].c = -1;
                    jb_atom(B, o, u, 3, J_LE, 0);
                }
                for (int k = 0; d->op == IR_OR && k < 2; k++) {
                    int32_t y = k ? b : a;
                    if (y == x) continue;
                    JLT u[2]; u[0].var = y; u[0].c = 1; u[1].var = x; u[1].c = -1;
                    jb_atom(B, o, u, 2, J_LE, 0);
                }
            }
            break;
        }
        case IR_AND: {
            jb_bit01(B, x, d, id);                             // of two 0/1 values, exactly (bf1)
            jb_bits_exact(B, x, d, id);                        // exactly where bw1's rules say
            __int128 c; int ci = -1;
            for (int k = 0; k < 2 && ci < 0; k++) if (d->n_operands >= 2 && jg_const_of(g, d->operands[k], &c) && c >= 0 && jg_bit_masks(g, d, k)) ci = k;
            if (ci < 0) {                                      // two variables: between bounds, and at most
                JRange h, ra;                                  // each operand that is >= 0 (`x & (len - 1)`);
                const char *o = jb_str(B, "def %%v%lld and.hull", id, 0, 0);   // one not >= 0 by its
                if (jg_op_range(g, d, &h, -1)) jb_range(B, x, &h, o);    // static range: y <= -1, or
                for (int k = 0; k < 2 && d->n_operands >= 2; k++) {      // 0 <= x & y <= y, its lower
                    int32_t y = jb_val(B, d->operands[k]);               // half where y masks (bt1)
                    JRange rk, rt;
                    bool mk = d->result && jg_width_range(d->result->type, &rt) && jg_static_range(g, d->operands[k], &rk, 0) &&
                              (rt.lo >= 0 || rk.hi <= rt.hi);
                    t[0].var = x; t[0].c = 1; t[1].var = y; t[1].c = -1;
                    if (jg_nonneg(g, d->operands[k], &ra)) { jb_atom(B, o, t, 2, J_LE, 0); continue; }
                    int32_t ak = -1;                           // inside a disjunct split on it: its case (s16)
                    for (int32_t q = 0; B->jS >= 0 && B->wid && q < B->nw && ak < 0; q++) if (B->wid[q] == jg_and_key(id, k)) ak = B->wk[q];
                    if (ak == 0) { JLT u[1]; u[0].var = y; u[0].c = 1; jb_atom(B, o, u, 1, J_LE, -1); continue; }
                    if (ak == 1) { JLT u[1]; u[0].var = x; u[0].c = -1; if (mk) jb_atom(B, o, u, 1, J_LE, 0); jb_atom(B, o, t, 2, J_LE, 0); continue; }
                    JCons c3[3]; JLT u[1];
                    u[0].var = y; u[0].c = 1;  if (!jb_cons(B, u, 1, J_LE, -1, &c3[0])) break;
                    u[0].var = x; u[0].c = -1; if (mk && !jb_cons(B, u, 1, J_LE, 0, &c3[1])) break;
                    if (!jb_cons(B, t, 2, J_LE, 0, &c3[mk ? 2 : 1])) break;
                    jb_or2(B, o, c3, 1, mk ? 2 : 1);
                }
                break;
            }
            const char *o = jb_str(B, "def %%v%lld and", id, 0, 0);
            t[0].var = x; t[0].c = -1; jb_atom(B, o, t, 1, J_LE, 0);
            t[0].var = x; t[0].c = 1;  jb_atom(B, o, t, 1, J_LE, c);
            IrValue *xo = d->operands[1 - ci];
            if (jg_uns(xo->type)) { t[0].var = x; t[0].c = 1; t[1].var = jb_val(B, xo); t[1].c = -1; jb_atom(B, o, t, 2, J_LE, 0); }
            break;
        }
        // SIZEOF and ALIGNOF (P2.4), as VRA states them (vra.h, IR_SIZEOF): a type whose C spelling
        // has an exact size (an integer at its storage width, an enumeration, a [packed] struct or
        // sum, a vector, an array of those: ir_fixed_size) has that size, and its alignment is at
        // most it; any other type is the C ABI's, and only `>= 1` is claimed, or `>= 0` for the
        // size of a type that may have no bytes (a struct with no fields). layout.h is trusted
        // input; I.192 has the emitted C assert the fixed size against the C compiler.
        case IR_SIZEOF: case IR_ALIGNOF: {
            int64_t sz = d->aux.alloca_ty ? ir_fixed_size(d->aux.alloca_ty) : 0;
            const char *o = jb_str(B, d->op == IR_SIZEOF ? "def %%v%lld sizeof" : "def %%v%lld alignof", id, 0, 0);
            if (sz > 0 && d->op == IR_SIZEOF) { jb_defk(B, x, NULL, 0, sz, o); break; }
            bool none = d->op == IR_SIZEOF && ir_may_have_no_bytes(d->aux.alloca_ty);
            t[0].var = x; t[0].c = -1; jb_atom(B, o, t, 1, J_LE, none ? 0 : -1);
            if (sz > 0) { t[0].var = x; t[0].c = 1; jb_atom(B, o, t, 1, J_LE, sz); }
            break;
        }
        // a call to a function of this module: its RETURN claims (I.181's boundary), the call's
        // result for the returned value and each argument for its parameter, where the argument
        // lands exactly (its landing obligation, owed at this call, licenses it)
        case IR_CALL: {
            IrFunc *h = jg_callee(g, d);
            if (!h || !jg_same_module(h, g->f)) break;
            jb_value_call(B, v);
            if (B->fail) return;
            int32_t cb, cx;                                    // its GUARDED return claims (s7)
            if (g->ngc && jg_instr_at(g, d, &cb, &cx)) jb_call_guarded(B, d, h, cb, cx, -1);
            break;
        }
        case IR_ICMP: jb_cmp_def(B, x, d, id); break;          // a comparison's value
        // bit counts: POPCOUNT in [0, w]; CTZ and CLZ in [0, w - 1], their argument owed nonzero
        case IR_POPCOUNT: case IR_CTZ: case IR_CLZ: {
            if (d->n_operands < 1 || !d->operands[0]->type || d->operands[0]->type->kind != IRT_INT) break;
            int w = d->operands[0]->type->bits;
            JRange cr;                                           // bt1: a type that holds the count
            if (!d->result || !jg_width_range(d->result->type, &cr) || cr.hi < w) break;
            const char *o = jb_str(B, d->op == IR_POPCOUNT ? "def %%v%lld popcount" : "def %%v%lld bitcount", id, 0, 0);
            t[0].var = x; t[0].c = -1; jb_atom(B, o, t, 1, J_LE, 0);
            t[0].var = x; t[0].c = 1;  jb_atom(B, o, t, 1, J_LE, d->op == IR_POPCOUNT ? w : w - 1);
            if (w < 1 || w > 64) break;
            // and the operand m, its bits at width w: m >= 0 (unsigned, or by its static range), or not
            JRange rm;
            int32_t mv = jb_val(B, d->operands[0]);
            bool nn = jg_uns(d->operands[0]->type) || (jg_static_range(g, d->operands[0], &rm, 0) && rm.lo >= 0);
            __int128 W = (__int128)1 << w, H = (__int128)1 << (w - 1);
            if (d->op == IR_POPCOUNT) {                          // no bit set only in 0: m <= (2^w - 1)*p
                t[0].var = mv; t[0].c = 1; t[1].var = x; t[1].c = nn ? -(W - 1) : -(H - 1);
                jb_atom(B, o, t, 2, J_LE, 0);                    // a negative m has its sign bit:
                if (!nn) {                                       // -m <= 2^(w-1)*p (jb_cons sorted t)
                    t[0].var = mv; t[0].c = -1; t[1].var = x; t[1].c = -H;
                    jb_atom(B, o, t, 2, J_LE, 0);
                }
                break;
            }
            // m != 0 where it completes: ctz = k when 2^k divides m, so m >= 2^k; clz = k when m's top
            // bit is w-1-k, 2^(w-1-k) <= m <= 2^(w-k) - 1. One disjunct per k (not inside a join's
            // disjunct, which cannot hold a disjunction)
            if (!nn || B->jS >= 0) break;
            JHyp *h = jb_hyp(B, o);
            if (!h) break;
            h->disj = true; h->ndis = w;
            if (!(h->dis = JG_NEW(g, JConj, w))) { B->fail = true; break; }
            for (int k = 0; k < w && !B->fail; k++) {
                bool cz = d->op == IR_CLZ;
                if (!(h->dis[k].c = JG_NEW(g, JCons, cz ? 3 : 2))) { B->fail = true; break; }
                h->dis[k].nc = cz ? 3 : 2;
                t[0].var = x; t[0].c = 1; jb_cons(B, t, 1, J_EQ, k, &h->dis[k].c[0]);
                t[0].var = mv; t[0].c = -1; jb_cons(B, t, 1, J_LE, -((__int128)1 << (cz ? w - 1 - k : k)), &h->dis[k].c[1]);
                if (cz) { t[0].var = mv; t[0].c = 1; jb_cons(B, t, 1, J_LE, ((__int128)1 << (w - k)) - 1, &h->dis[k].c[2]); }
            }
            break;
        }
        default: break;                                        // its range only
    }
}

// The comparison an ICMP states, true or false, over two variables; false if it is not stated
// exactly (an unsigned predicate with a signed operand that may be negative: §2's Q row).
// The operands of an unsigned comparison that are split on their sign (jb_cmpk): the signed ones
// that are not a constant >= 0. Their count, or -1 where one is wider than 64 bits, or one is split
// beside a wider one (refused).
static int jg_cmp_split(JG *g, const IrInstr *ic, int sk[2]) {
    IrCmp c = ic->aux.cmp;
    int ns = 0;
    if (!(c == IR_CMP_ULT || c == IR_CMP_ULE || c == IR_CMP_UGT || c == IR_CMP_UGE)) return 0;
    for (int k = 0; k < 2; k++) {
        IrValue *o = ic->operands[k];
        if (o->type->kind == IRT_BOOL || !o->type->is_signed) continue;
        IrInstr *od = o->id >= 0 && o->id < g->nv ? g->def[o->id] : NULL;
        if (od && od->op == IR_CONST && jg_const(od) >= 0) continue;
        if (o->type->bits < 1 || o->type->bits > 64) return -1;
        sk[ns++] = k;
    }
    // gg1: beside a wider operand the comparison is of the exact values (interp.h), and the split's
    // 2^64 is not added to a negative one
    for (int k = 0; k < 2 && ns; k++) if (ic->operands[k]->type->kind == IRT_INT && ic->operands[k]->type->bits > 64) return -1;
    return ns;
}
// A comparison as a fact; `cas` >= 0 picks ONE case of a fact that is a disjunction (`!=`, an
// unsigned split), stated as conjuncts: how a join's path states it inside its disjunct.
static bool jb_cmpk(JB *B, IrInstr *ic, bool truth, const char *origin, int cas) {
    if (!ic || ic->op != IR_ICMP || ic->n_operands < 2) return false;
    IrValue *a = ic->operands[0], *b = ic->operands[1];
    if (!jg_cmp_operands(ic)) return false;
    IrCmp c = ic->aux.cmp;
    // An UNSIGNED predicate compares its operands as uint64 (emit_c.h, interp.h's ii_cmp_scalar):
    // a signed operand below 0 is itself + 2^64 there. A signed one that is a constant >= 0 is its
    // value; any other is split on its sign, one disjunct per case (`(i + 15) <u a.len` with i + 15
    // an i34): (x >= 0 and x op y) or (x <= -1 and x + 2^64 op y).
    int sk[2], ns = jg_cmp_split(B->g, ic, sk);
    if (ns < 0) return false;
    if (ns) {
        if (B->jS >= 0 && (cas < 0 || cas >= (1 << ns))) return false;   // a disjunction: one case only there
        if (!truth) c = c == IR_CMP_ULT ? IR_CMP_UGE : c == IR_CMP_ULE ? IR_CMP_UGT : c == IR_CMP_UGT ? IR_CMP_ULE : IR_CMP_ULT;
        int32_t va = jb_val(B, a), vb = jb_val(B, b);
        if (B->jS >= 0) {                                      // case `cas`, as conjuncts of the disjunct
            __int128 sh[2] = { 0, 0 };
            for (int q = 0; q < ns; q++) {
                bool neg = (cas >> q) & 1;
                JLT u[1]; u[0].var = sk[q] ? vb : va; u[0].c = neg ? 1 : -1;
                jb_atom(B, origin, u, 1, J_LE, neg ? -1 : 0);
                if (neg) sh[sk[q]] = (__int128)1 << 64;
            }
            JLT u[2]; __int128 k0 = sh[1] - sh[0];
            bool less = c == IR_CMP_ULT || c == IR_CMP_ULE, strict = c == IR_CMP_ULT || c == IR_CMP_UGT;
            u[0].var = va; u[0].c = less ? 1 : -1; u[1].var = vb; u[1].c = less ? -1 : 1;
            jb_atom(B, origin, u, 2, J_LE, (less ? k0 : -k0) - (strict ? 1 : 0));
            return true;
        }
        JHyp *h = jb_hyp(B, origin);
        if (!h) return false;
        h->disj = true; h->ndis = 1 << ns;
        if (!(h->dis = JG_NEW(B->g, JConj, h->ndis))) { B->fail = true; return false; }
        for (int d = 0; d < h->ndis; d++) {
            JConj *cj = &h->dis[d];
            cj->nc = ns + 1;
            if (!(cj->c = JG_NEW(B->g, JCons, cj->nc))) { B->fail = true; return false; }
            __int128 sh[2] = { 0, 0 };                         // what each operand gains as a uint64
            for (int q = 0; q < ns; q++) {
                bool neg = (d >> q) & 1;
                JLT u[1]; u[0].var = sk[q] ? vb : va; u[0].c = neg ? 1 : -1;
                jb_cons(B, u, 1, J_LE, neg ? -1 : 0, &cj->c[q]);
                if (neg) sh[sk[q]] = (__int128)1 << 64;
            }
            // (a + sh0) op (b + sh1): a - b op sh1 - sh0
            JLT u[2]; __int128 k0 = sh[1] - sh[0];
            bool less = c == IR_CMP_ULT || c == IR_CMP_ULE, strict = c == IR_CMP_ULT || c == IR_CMP_UGT;
            u[0].var = va; u[0].c = less ? 1 : -1; u[1].var = vb; u[1].c = less ? -1 : 1;
            jb_cons(B, u, 2, J_LE, (less ? k0 : -k0) - (strict ? 1 : 0), &cj->c[ns]);
        }
        return true;
    }
    if (!truth) switch (c) {
        case IR_CMP_EQ: c = IR_CMP_NE; break;  case IR_CMP_NE: c = IR_CMP_EQ; break;
        case IR_CMP_SLT: case IR_CMP_ULT: c = IR_CMP_SGE; break;
        case IR_CMP_SLE: case IR_CMP_ULE: c = IR_CMP_SGT; break;
        case IR_CMP_SGT: case IR_CMP_UGT: c = IR_CMP_SLE; break;
        default: c = IR_CMP_SLT; break;
    }
    JLT t[2];
    t[0].var = jb_val(B, a); t[1].var = jb_val(B, b);
    switch (c) {
        case IR_CMP_EQ: t[0].c = 1; t[1].c = -1; jb_atom(B, origin, t, 2, J_EQ, 0); break;
        case IR_CMP_NE: {
            if (B->jS >= 0) {                                  // inside a disjunct: case `cas` only
                if (cas < 0 || cas > 1) return false;
                JLT u[2]; u[0] = t[0]; u[1] = t[1]; u[0].c = cas == 0 ? 1 : -1; u[1].c = cas == 0 ? -1 : 1;
                jb_atom(B, origin, u, 2, J_LE, -1);
                break;
            }
            JHyp *h = jb_hyp(B, origin);
            if (!h) return false;
            h->disj = true; h->ndis = 2;
            if (!(h->dis = JG_NEW(B->g, JConj, 2))) { B->fail = true; return false; }
            for (int d = 0; d < 2; d++) {
                if (!(h->dis[d].c = JG_NEW(B->g, JCons, 1))) { B->fail = true; return false; }
                h->dis[d].nc = 1;
                JLT u[2]; u[0] = t[0]; u[1] = t[1];
                u[0].c = d == 0 ? 1 : -1; u[1].c = d == 0 ? -1 : 1;
                jb_cons(B, u, 2, J_LE, -1, &h->dis[d].c[0]);
            }
            break;
        }
        case IR_CMP_SLT: case IR_CMP_ULT: t[0].c = 1;  t[1].c = -1; jb_atom(B, origin, t, 2, J_LE, -1); break;
        case IR_CMP_SLE: case IR_CMP_ULE: t[0].c = 1;  t[1].c = -1; jb_atom(B, origin, t, 2, J_LE, 0); break;
        case IR_CMP_SGT: case IR_CMP_UGT: t[0].c = -1; t[1].c = 1;  jb_atom(B, origin, t, 2, J_LE, -1); break;
        default:                          t[0].c = -1; t[1].c = 1;  jb_atom(B, origin, t, 2, J_LE, 0); break;
    }
    return true;
}
// A CONDITION as a fact: a comparison (jb_cmp), or a bool value itself, which is 1 where it held
// and 0 where it did not (a bool is 0 or 1, and a branch takes its first target on nonzero).
// `ic` is the comparison that defines it, or NULL. False when nothing is stated.
static IrInstr *jg_cond_cmp(JG *g, IrValue *cv) {
    IrInstr *ic = cv && cv->id >= 0 && cv->id < g->nv ? g->def[cv->id] : NULL;
    return ic && ic->op == IR_ICMP ? ic : NULL;
}
static bool jg_cond_ok(JG *g, IrValue *cv) { return cv && cv->id >= 0 && cv->id < g->nv; }   // jb_cond decides
// A condition the IR FIXES: a bool or integer CONST (nonzero is true, as a branch reads it), or a
// comparison of two constant operands (jg_const_of), read as jb_cmp states one: a signed or an
// equality predicate on the values, an unsigned one only where both are non-negative (there the
// orders agree). 1 or 0; -1 when it is not fixed.
static int jg_cond_value(JG *g, IrValue *cv) {
    IrInstr *d = cv && cv->id >= 0 && cv->id < g->nv ? g->def[cv->id] : NULL;
    if (!d) return -1;
    if (d->op == IR_CONST) return d->result && jg_is_int(d->result->type) ? jg_const(d) != 0 : -1;
    __int128 a, b;
    if (d->op != IR_ICMP || d->n_operands < 2 || !jg_const_of(g, d->operands[0], &a) || !jg_const_of(g, d->operands[1], &b))
        return -1;
    switch (d->aux.cmp) {
        case IR_CMP_EQ: return a == b;   case IR_CMP_NE: return a != b;
        case IR_CMP_SLT: return a < b;   case IR_CMP_SLE: return a <= b;
        case IR_CMP_SGT: return a > b;   case IR_CMP_SGE: return a >= b;
        default: break;
    }
    if (a < 0 || b < 0) return -1;
    switch (d->aux.cmp) {
        case IR_CMP_ULT: return a < b;   case IR_CMP_ULE: return a <= b;
        case IR_CMP_UGT: return a > b;   case IR_CMP_UGE: return a >= b;
        default: return -1;
    }
}
// How many cases a condition is as a fact on an edge: 2 for a `!=` (and a false `==`), 2^n for an
// unsigned comparison split on n signs, else 1 (jb_cmpk's rules, read without stating anything).
static int jg_cond_ncases(JG *g, IrValue *cv, bool truth) {
    if (jg_cond_value(g, cv) >= 0) return 1;
    IrInstr *ic = jg_cond_cmp(g, cv);
    if (!ic || ic->n_operands < 2 || !jg_cmp_operands(ic)) return 1;
    int sk[2], ns = jg_cmp_split(g, ic, sk);
    if (ns < 0) return 1;
    if (ns > 0) return 1 << ns;
    IrCmp c = ic->aux.cmp;
    return (truth && c == IR_CMP_NE) || (!truth && c == IR_CMP_EQ) ? 2 : 1;
}
// Case `cas` of comparison ic, true or false, over the variables va and vb of its operands, as the
// conjuncts c[0, n) of a disjunct, n returned (0 where it is not stated): jb_cmpk's facts, one case
// of them, jg_cond_ncases in all. An unsigned predicate split on its signed operands: each one's
// sign by the bits of cas, then the order as uint64 compares them; a `!=` side cas (0: a < b, 1:
// a > b); any other predicate its one constraint.
static int jb_cmp_conj(JB *B, IrInstr *ic, int32_t va, int32_t vb, bool truth, int cas, JCons *c) {
    IrCmp p = ic->aux.cmp;
    int sk[2], ns = jg_cmp_split(B->g, ic, sk), n = 0;
    JLT u[2];
    if (ns < 0) return 0;
    if (ns) {
        if (!truth) p = p == IR_CMP_ULT ? IR_CMP_UGE : p == IR_CMP_ULE ? IR_CMP_UGT : p == IR_CMP_UGT ? IR_CMP_ULE : IR_CMP_ULT;
        __int128 sh[2] = { 0, 0 };                             // what each operand gains as a uint64
        for (int q = 0; q < ns; q++) {
            bool neg = (cas >> q) & 1;
            u[0].var = sk[q] ? vb : va; u[0].c = neg ? 1 : -1;
            if (!jb_cons(B, u, 1, J_LE, neg ? -1 : 0, &c[n++])) return 0;
            if (neg) sh[sk[q]] = (__int128)1 << 64;
        }
        __int128 k0 = sh[1] - sh[0];
        bool less = p == IR_CMP_ULT || p == IR_CMP_ULE, strict = p == IR_CMP_ULT || p == IR_CMP_UGT;
        u[0].var = va; u[0].c = less ? 1 : -1; u[1].var = vb; u[1].c = less ? -1 : 1;
        return jb_cons(B, u, 2, J_LE, (less ? k0 : -k0) - (strict ? 1 : 0), &c[n++]) ? n : 0;
    }
    if (!truth) switch (p) {
        case IR_CMP_EQ: p = IR_CMP_NE; break;  case IR_CMP_NE: p = IR_CMP_EQ; break;
        case IR_CMP_SLT: case IR_CMP_ULT: p = IR_CMP_SGE; break;
        case IR_CMP_SLE: case IR_CMP_ULE: p = IR_CMP_SGT; break;
        case IR_CMP_SGT: case IR_CMP_UGT: p = IR_CMP_SLE; break;
        default: p = IR_CMP_SLT; break;
    }
    bool lt = p == IR_CMP_SLT || p == IR_CMP_ULT || p == IR_CMP_SLE || p == IR_CMP_ULE || p == IR_CMP_EQ || (p == IR_CMP_NE && cas == 0);
    bool strict = p == IR_CMP_SLT || p == IR_CMP_ULT || p == IR_CMP_SGT || p == IR_CMP_UGT || p == IR_CMP_NE;
    u[0].var = va; u[0].c = lt ? 1 : -1; u[1].var = vb; u[1].c = lt ? -1 : 1;
    return jb_cons(B, u, 2, p == IR_CMP_EQ ? J_EQ : J_LE, strict ? -1 : 0, &c[0]) ? 1 : 0;
}
// A comparison's VALUE, where it is used other than as a branch's condition (MCW: `ok = y <= M`,
// then `if ok`): 1 where it holds and 0 where it does not,
// `or { x = 1 , a <= b | x = 0 , a >= b + 1 }`, one disjunct per case of each side (jb_cmp_conj);
// fixed where the IR fixes it (jg_cond_value). A branch on the comparison itself states its
// operands' case without it (jb_cmpk); nothing inside a disjunct (it cannot hold a disjunction).
static void jb_cmp_def(JB *B, int32_t x, IrInstr *ic, int32_t id) {
    JG *g = B->g;
    const char *o = jb_str(B, "def %%v%lld icmp", id, 0, 0);
    int k = jg_cond_value(g, ic->result);
    if (k >= 0) { jb_defk(B, x, NULL, 0, k, o); return; }
    int sk[2];
    if (B->jS >= 0 || ic->n_operands < 2 || !jg_cmp_operands(ic) || jg_cmp_split(g, ic, sk) < 0) return;
    int32_t va = jb_val(B, ic->operands[0]), vb = jb_val(B, ic->operands[1]);
    JCons c[8][4]; int nc[8], nd = 0;                        // at most 2^2 cases a side, 3 conjuncts each
    for (int s = 1; s >= 0; s--)
        for (int q = 0; q < jg_cond_ncases(g, ic->result, s); q++, nd++) {
            JLT t[1]; t[0].var = x; t[0].c = 1;
            if (!jb_cons(B, t, 1, J_EQ, s, &c[nd][0])) return;
            int n = jb_cmp_conj(B, ic, va, vb, s, q, &c[nd][1]);
            if (!n) return;
            nc[nd] = n + 1;
        }
    JHyp *h = jb_hyp(B, o);
    if (!h || B->fail) return;
    h->disj = true; h->ndis = nd;
    if (!(h->dis = JG_NEW(g, JConj, nd))) { B->fail = true; return; }
    for (int q = 0; q < nd; q++) {
        if (!(h->dis[q].c = JG_NEW(g, JCons, nc[q]))) { B->fail = true; return; }
        h->dis[q].nc = nc[q];
        memcpy(h->dis[q].c, c[q], sizeof *c[q] * (size_t)nc[q]);
    }
}
static bool jb_condk(JB *B, IrValue *cv, bool truth, const char *origin, int cas);
static bool jb_cond(JB *B, IrValue *cv, bool truth, const char *origin) { return jb_condk(B, cv, truth, origin, -1); }
static bool jb_condk(JB *B, IrValue *cv, bool truth, const char *origin, int cas) {
    int k = jg_cond_value(B->g, cv);
    if (k >= 0) {                                              // fixed: no variable is needed
        if ((k == 1) == truth) return false;                   // it holds on this edge: nothing new
        JLT none[1];                                           // it fails: the edge is never taken
        jb_atom(B, origin, none, 0, J_LE, -1);
        return true;
    }
    IrInstr *ic = jg_cond_cmp(B->g, cv);
    if (ic) return jb_cmpk(B, ic, truth, origin, cas);
    if (!cv || !cv->type || cv->type->kind != IRT_BOOL) return false;
    JLT t[1]; t[0].var = jb_val(B, cv); t[0].c = 1;
    jb_atom(B, origin, t, 1, J_EQ, truth ? 1 : 0);
    return true;
}
// Does a value's variable already exist in this VC (without creating one)?
static bool jb_has(JB *B, IrValue *v) {
    if (!v || v->id < 0 || v->id >= B->g->nv) return false;
    if (B->g->loadver[v->id] >= 0) {
        int32_t lv = B->g->loadver[v->id];
        if (B->vver[lv] >= 0) return true;
        // a version a store of a call's struct result made (s15) is that result's field: named where
        // the part is (`if !p.ok` after `var p = pop(var r)`, its summary about ret.ok)
        const JVer *ver = &B->g->ver[lv];
        if (ver->kind == JV_HAVOC && ver->spv && ver->spart >= 0)
            for (int32_t q = 0; q < B->g->nparts; q++)
                if (B->g->partv[q] == ver->spv && B->g->partk[q] == ver->spart)
                    for (int32_t x = 0; x < B->nvars; x++) if (B->kind[x] == 5 && B->key[x] == q) return true;
        return false;
    }
    if (B->vval[v->id] >= 0) return true;
    // a slice's `.len` read is its length: a test on `a.len` is about the variable len(a) a goal
    // names directly (`a[0]` under `if a.len >= 1`)
    IrInstr *d = B->g->def[v->id];
    if (d && d->op == IR_SLICE_LEN && d->n_operands >= 1 && d->operands[0] &&
        d->operands[0]->id >= 0 && d->operands[0]->id < B->g->nv) {
        int32_t sv = d->operands[0]->id;
        // named as jb_len names it: a load of a slice cell's STORE version is the slice stored
        for (int hop = 0; hop < 64 && B->g->loadver[sv] >= 0; hop++) {
            JVer *ver = &B->g->ver[B->g->loadver[sv]];
            if (ver->kind != JV_STORE || !ver->stored || !ver->stored->type || ver->stored->type->kind != IRT_SLICE ||
                ver->stored->id < 0 || ver->stored->id >= B->g->nv) break;
            sv = ver->stored->id;
        }
        return B->vlen[sv] >= 0 || (B->g->loadver[sv] >= 0 && B->vlenv[B->g->loadver[sv]] >= 0);
    }
    return false;
}
static void jb_drain(JB *B) { while (B->qh < B->qt && !B->fail) jb_state(B, B->queue[B->qh++]); }
// Is a condition's operand about the VC: in it, or computed exactly from what is (a guard on one
// `i + j` and an index computing `i + j` again are two SSA values with the same operands), or a
// quotient or remainder, whose statement names its dividend (`i < n / 2` and a goal on n), or a
// bool a comparison made, read back from the cell an exact store put it in (`ok = y <= M; if ok`:
// jb_cmp_def states its value)? Depth 3.
static bool jb_rel(JB *B, IrValue *v, int depth) {
    if (jb_has(B, v)) return true;
    if (!v || v->id < 0 || v->id >= B->g->nv) return false;
    // where a dominating guard is asked about (jb_facts, B->ltr), an integer read back from a slot
    // of ONE store (a temporary, an immutable binding), where that store put it exactly, is the
    // stored value, at no depth: the trap form `(x +? y else panic(..)) > 0` stores the checked sum
    // in a temporary and compares its load (restricted-15 b.10). Not a `var`'s slot, nor for a
    // join's relevance: each made VCs that no proof needed heavier (a corpus file's judge time
    // +10%; AliasDarteFeautrierGonnord-SAS2010-wise's trap leg, an `or` of two such tests, 1.6 -> 40 s)
    IrInstr *ld = B->ltr ? B->g->def[v->id] : NULL;
    bool one = ld && ld->op == IR_LOAD && ld->n_operands >= 1 && ld->operands[0] && ld->operands[0]->id >= 0 &&
               ld->operands[0]->id < B->g->nv && B->g->one && B->g->one[ld->operands[0]->id];
    const JVer *sv = one && B->g->loadver[v->id] >= 0 ? &B->g->ver[B->g->loadver[v->id]] : NULL;
    if (sv && sv->kind == JV_STORE && jg_store_exact(sv) && sv->stored && sv->stored != v && v->type && v->type->kind == IRT_INT)
        return jb_rel(B, sv->stored, depth);
    if (depth <= 0) return false;
    IrInstr *d = B->g->def[v->id];
    if (v->type && v->type->kind == IRT_BOOL) {
        IrValue *w = v;
        const JVer *ver = B->g->loadver[v->id] >= 0 ? &B->g->ver[B->g->loadver[v->id]] : NULL;
        if (ver && ver->kind == JV_STORE && jg_store_exact(ver) && ver->stored) w = ver->stored;
        IrInstr *ic = jg_cond_cmp(B->g, w);
        if (ic && jg_cond_value(B->g, w) >= 0) return true;   // fixed: about every VC, as jb_facts has it
        if (ic && ic->n_operands >= 2) return jb_rel(B, ic->operands[0], depth - 1) || jb_rel(B, ic->operands[1], depth - 1);
    }
    // an element read of a SENTINEL slice states `i <= len - 1 | value = 0` (PE.16): it is about the
    // VC where its index is, so `while s[i] != 0` tells the loop that i stays at most len
    if (d && d->op == IR_LOAD && d->n_operands >= 1) {
        IrInstr *sep = jg_sentinel_elem(B->g, d->operands[0]);
        if (sep) return jb_rel(B, sep->operands[1], depth - 1);
    }
    if (!d || !(d->op == IR_ADD || d->op == IR_SUB || d->op == IR_NEG || d->op == IR_MUL || d->op == IR_CAST ||
                d->op == IR_SDIV || d->op == IR_UDIV || d->op == IR_SREM || d->op == IR_UREM)) return false;
    for (int k = 0; k < d->n_operands; k++) if (jb_rel(B, d->operands[k], depth - 1)) return true;
    return false;
}

// The facts that dominate the point: branch edges into single-predecessor blocks on the dominator
// chain, and ASSUMEs before the point. Each is added once one of its operands is in the VC, until
// nothing more joins: a condition about variables the goal never reaches costs only size. A
// condition the IR fixes (jg_cond_value) is added at once: false on its edge, the point is never
// reached (`while 0 != 0 { x = x + 1 }`), and everything there is implied.
// ★ A JOIN (R7). Control reached the join S through one of its predecessors, so ONE of these holds:
// for predecessor P, the conditions of the edges on its path from S's dominator, and, for each
// cell S versions afresh, `join version = the version P ends with`. Each is a disjunct, and a
// value or version made on that path is described inside it (jb_global_at). A loop header is not
// a join here (its back edge's values are a later iteration's: the loop cut decides it), and a
// path with no fact at all makes the disjunction say nothing, so none is stated.
// A join J's fresh versions, each equal to the version its predecessor P ends with: inside the
// current disjunct, for the versions the VC names (S's own are VC-wide variables; an inner join's
// are local to this path).
static void jb_join_eqs(JB *B, int32_t J, int32_t P, bool outer) {
    JG *g = B->g;
    for (int32_t c = 0; c < g->ncells; c++) {
        int32_t jv = g->instate[(size_t)J * (size_t)g->ncells + (size_t)c];
        if (jv < 0 || g->ver[jv].kind != JV_JOIN || g->ver[jv].blk != J || B->vver[jv] < 0) continue;
        int32_t pv = g->outstate[(size_t)P * (size_t)g->ncells + (size_t)c];
        if (pv < 0) continue;
        JLT t[2]; t[0].var = outer ? B->vver[jv] : jb_ver(B, jv); t[0].c = 1; t[1].var = jb_ver(B, pv); t[1].c = -1;
        jb_atom(B, NULL, t, 2, J_EQ, 0);
    }
}
// The PATHS from S's dominator d0 into S, each its edges X -> Y from S upward with the case its
// condition takes (-1: the whole condition). A path branches at an inner join (one per forward
// predecessor) and at a condition that is a disjunction (one per case), so no disjunct holds a
// disjunction. False past JJOIN_MAXP paths or JJOIN_MAXL edges, at a loop header or a back edge.
enum { JJOIN_MAXP = 32, JJOIN_MAXL = 64, JJOIN_PREDS = 64 };
typedef struct { int32_t x, y, cas; } JJStep;
typedef struct { JJStep *st; int32_t n; } JPathE;
// A path's wrap cases (s5), beside the paths only where a join expands: a join with none allocates
// nothing more (JPathE is allocated JJOIN_MAXP at a time, at every join of every VC)
typedef struct { int32_t *wid, *wk, nw; } JPathW;
static bool jb_join_paths(JB *B, int32_t d0, IrBlock *Y, IrBlock *X, JJStep *cur, int32_t n, JPathE *out, int32_t *nout) {
    JG *g = B->g;
    if (n >= JJOIN_MAXL) return false;
    bool cond = X->term.kind == IR_TERM_BR_COND && X->term.a != X->term.b && jg_cond_ok(g, X->term.cond);
    int nc = cond ? jg_cond_ncases(g, X->term.cond, X->term.a == Y) : 1;
    for (int cs = 0; cs < nc; cs++) {
        cur[n].x = X->id; cur[n].y = Y->id; cur[n].cas = nc > 1 ? cs : -1;
        if (X->id == d0 || !X->preds) {                        // a whole path
            if (*nout == JJOIN_MAXP) return false;
            JJStep *cp = JG_NEW(g, JJStep, n + 1);
            if (!cp) { B->fail = true; return false; }
            memcpy(cp, cur, sizeof *cp * (size_t)(n + 1));
            out[*nout].st = cp; out[*nout].n = n + 1; (*nout)++;
            continue;
        }
        if (g->npred[X->id] == 1) { IrBlock *P = jg_one_pred(g, X); if (!P || !jb_join_paths(B, d0, X, P, cur, n + 1, out, nout)) return false; continue; }
        if (g->inloop[(size_t)X->id * (size_t)g->nb + (size_t)X->id]) return false;   // a loop header: not crossed
        for (IrEdge *e = X->preds; e; e = e->next) {
            if (g->rpoix[e->block->id] < 0) continue;
            if (g->rpoix[e->block->id] >= g->rpoix[X->id]) return false;
            if (!jb_join_paths(B, d0, X, e->block, cur, n + 1, out, nout)) return false;
        }
    }
    return true;
}
// s5: a path's WRAPPING ops (jg_wrap_op, two or three cases) made in its own blocks (every block of
// it but the dominator d0, whose values are VC-wide) whose result a store on the path writes into a
// cell: jb_wrap states none of them inside the path's disjunct unless the path says which case it
// took. So each such path becomes one path per combination of their cases, the case kept with it:
// `path and (case 1 or case 2)` is `(path and case 1) or (path and case 2)`, and the cases are
// every k the operands' ranges allow. False, the paths as they were, past JJOIN_MAXP in all or past
// JWRAP_MAXW such ops on one path; `*pw` the cases by path where it expands, else NULL.
enum { JWRAP_MAXW = 8 };
// An AND of two variables (no constant >= 0 operand) whose operand k is not known >= 0: its hull for
// that operand is two cases, `y <= -1` or `0 <= r <= y` (jb_state). Inside a join's disjunct, which
// holds no disjunction, the path is split on them as on a wrap's cases (s16), keyed -(2 + 2*id + k)
// so that no wrap's result id is one.
static bool jg_and_case(JG *g, const IrInstr *w, int k) {
    if (w->op != IR_AND || w->n_operands < 2 || !w->result || w->result->id < 0 || w->result->id >= g->nv ||
        !jg_is_int(w->result->type) || !jg_is_int(w->operands[0]->type) || !jg_is_int(w->operands[1]->type)) return false;
    __int128 c; JRange ra;
    for (int q = 0; q < 2; q++) if (jg_const_of(g, w->operands[q], &c) && c >= 0 && jg_bit_masks(g, w, q)) return false;
    return !jg_nonneg(g, w->operands[k], &ra);
}
static bool jb_join_wraps(JB *B, int32_t d0, JPathE *paths, int32_t *npath, JPathW **pw) {
    JG *g = B->g;
    if (!g->wraps) {                                         // once per function: most have none
        g->wraps = 1;
        for (IrBlock *b = g->f->blocks; b && g->wraps == 1; b = b->next)
            for (IrInstr *w = b->instrs; w && g->wraps == 1; w = w->next) {
                __int128 lo, hi, M; JRange rr;
                if (jg_wrap_op(w) && w->result->id >= 0 && jg_wrap_ks(g, w, &lo, &hi, &M, &rr) && lo != hi) g->wraps = 2;
                if (jg_and_case(g, w, 0) || jg_and_case(g, w, 1)) g->wraps = 2;
            }
    }
    if (g->wraps == 1) return true;
    int32_t ids[JJOIN_MAXP][JWRAP_MAXW]; __int128 klo[JJOIN_MAXP][JWRAP_MAXW]; int32_t nk[JJOIN_MAXP][JWRAP_MAXW], nw[JJOIN_MAXP];
    int64_t total = 0;
    bool any = false;
    // the values a path's stores into cells are computed from, on the path: a wrapping op whose
    // result only FEEDS a stored one (`q = (q -% y) -% 1`: the inner op) is as unstated inside the
    // disjunct as a stored one, and the stored value is then free (LeikeHeizmann-TACAS2014-Ex1's
    // wrap port had no ranking: `q -% y` said nothing on either path)
    // one scratch per function, not per join and VC (a per-call allocation fills the region, s5)
    if (!g->wneed && !(g->wneed = JG_NEW(g, uint8_t, g->nv > 0 ? g->nv : 1))) { B->fail = true; return false; }
    uint8_t *need = g->wneed;
    for (int32_t p = 0; p < *npath; p++) {
        const JPathE *pe = &paths[p];
        nw[p] = 0;
        memset(need, 0, (size_t)(g->nv > 0 ? g->nv : 1));
        for (int32_t j = 0; j < pe->n; j++) {
            IrBlock *Y = g->blk[pe->st[j].x];
            if (Y->id == d0) continue;
            for (IrInstr *st = Y->instrs; st; st = st->next)
                if (st->op == IR_STORE && st->n_operands >= 2 && st->operands[1] && st->operands[0] &&
                    st->operands[0]->id >= 0 && st->operands[0]->id < g->nv && g->cell[st->operands[0]->id] >= 0 &&
                    st->operands[1]->id >= 0 && st->operands[1]->id < g->nv) need[st->operands[1]->id] = 1;
        }
        for (bool grew = true; grew; ) {
            grew = false;
            for (int32_t j = 0; j < pe->n; j++) {
                IrBlock *Y = g->blk[pe->st[j].x];
                if (Y->id == d0) continue;
                for (IrInstr *u = Y->instrs; u; u = u->next) {
                    if (!u->result || u->result->id < 0 || u->result->id >= g->nv || !need[u->result->id]) continue;
                    for (int32_t o = 0; o < u->n_operands; o++) {
                        IrValue *ov = u->operands[o];
                        if (ov && ov->id >= 0 && ov->id < g->nv && !need[ov->id]) { need[ov->id] = 1; grew = true; }
                    }
                }
            }
        }
        for (int32_t i = 0; i < pe->n; i++) {
            IrBlock *X = g->blk[pe->st[i].x];
            if (X->id == d0) continue;
            for (IrInstr *w = X->instrs; w; w = w->next) {
                __int128 lo, hi, M; JRange rr;
                for (int k = 0; k < 2; k++) {                  // an AND's two-case hull, per operand (s16)
                    if (!jg_and_case(g, w, k) || !need[w->result->id]) continue;
                    if (nw[p] == JWRAP_MAXW) return false;
                    ids[p][nw[p]] = jg_and_key(w->result->id, k); klo[p][nw[p]] = 0; nk[p][nw[p]] = 2; nw[p]++;
                }
                if (!jg_wrap_op(w) || w->result->id < 0 || !jg_wrap_ks(g, w, &lo, &hi, &M, &rr) || lo == hi) continue;
                if (w->result->id >= g->nv || !need[w->result->id]) continue;   // stored, or what a stored value is made of
                if (nw[p] == JWRAP_MAXW) return false;
                ids[p][nw[p]] = w->result->id; klo[p][nw[p]] = lo; nk[p][nw[p]] = (int32_t)(hi - lo + 1); nw[p]++;
            }
        }
        int64_t prod = 1;
        for (int32_t q = 0; q < nw[p]; q++) prod *= nk[p][q];
        total += prod; any |= nw[p] > 0;
        if (total > JJOIN_MAXP) return false;
    }
    if (!any) return true;
    JPathE out[JJOIN_MAXP]; int32_t n = 0;
    JPathW *w = JG_NEW(g, JPathW, total);
    if (!w) { B->fail = true; return false; }
    for (int32_t p = 0; p < *npath; p++) {
        int64_t prod = 1;
        for (int32_t q = 0; q < nw[p]; q++) prod *= nk[p][q];
        for (int64_t c = 0; c < prod; c++) {
            out[n] = paths[p];
            w[n].nw = nw[p]; w[n].wid = w[n].wk = NULL;
            if (nw[p]) {
                w[n].wid = JG_NEW(g, int32_t, nw[p]); w[n].wk = JG_NEW(g, int32_t, nw[p]);
                if (!w[n].wid || !w[n].wk) { B->fail = true; return false; }
                int64_t r = c;
                for (int32_t q = 0; q < nw[p]; q++) { w[n].wid[q] = ids[p][q]; w[n].wk[q] = (int32_t)(klo[p][q] + r % nk[p][q]); r /= nk[p][q]; }
            }
            n++;
        }
    }
    memcpy(paths, out, sizeof *out * (size_t)n); *npath = n; *pw = w;
    return true;
}
// A JOIN as a fact: a run is in S by one of its ways in, so what holds on one of them holds, a disjunct each. That
// asks nothing of how many there are, but that the list names EVERY one: past JJOIN_PREDS nothing is stated.
static bool jb_join(JB *B, int32_t s) {
    JG *g = B->g; IrBlock *S = g->blk[s];
    IrBlock *pr[JJOIN_PREDS]; int np = 0;
    for (IrEdge *e = S->preds; e; e = e->next) {
        if (g->rpoix[e->block->id] < 0) continue;
        if (g->rpoix[e->block->id] >= g->rpoix[s] || np == JJOIN_PREDS) return false;
        pr[np++] = e->block;
    }
    if (np < 2) return false;
    int32_t d0 = g->idom[s];
    // one disjunct per PATH into S where they can all be told (inner joins and split conditions
    // distributed), else one per predecessor, stopping at an inner join, as before
    JPathE *paths = JG_NEW(g, JPathE, JJOIN_MAXP); JJStep *cur = JG_NEW(g, JJStep, JJOIN_MAXL);
    if (!paths || !cur) { B->fail = true; return false; }
    int32_t npath = 0; bool all = true;
    for (int k = 0; k < np && all; k++) all = jb_join_paths(B, d0, S, pr[k], cur, 0, paths, &npath);
    if (B->fail) return false;
    JPathW *pw = NULL;                                       // the paths' wrap cases, where it expands
    if (all) jb_join_wraps(B, d0, paths, &npath, &pw);       // past the caps, the paths as they were
    if (B->fail) return false;
    int32_t nd = all ? npath : np;
    JConj *dis = JG_NEW(g, JConj, (size_t)nd << JSPLIT_MAX);
    int32_t *dpred = JG_NEW(g, int32_t, (size_t)nd << JSPLIT_MAX), *kpred = JG_NEW(g, int32_t, nd), nd2 = 0;
    if (!dis || !dpred || !kpred) { B->fail = true; return false; }
    for (int32_t k = 0; k < nd && !B->fail; k++) {
        B->jS = s; B->sink = NULL; B->nsink = B->csink = 0; B->dgen++; B->nspl = 0;
        if (all) {
            const JPathE *pe = &paths[k];
            kpred[k] = pe->st[0].x;
            if (pw) { B->wid = pw[k].wid; B->wk = pw[k].wk; B->nw = pw[k].nw; }
            for (int32_t i = 0; i < pe->n && !B->fail; i++) {
                IrBlock *X = g->blk[pe->st[i].x], *Y = g->blk[pe->st[i].y];
                if (Y->id == s || g->npred[Y->id] >= 2) jb_join_eqs(B, Y->id, X->id, Y->id == s);
                if (X->term.kind == IR_TERM_BR_COND && X->term.a != X->term.b && jg_cond_ok(g, X->term.cond))
                    jb_condk(B, X->term.cond, X->term.a == Y, "", pe->st[i].cas);
            }
        } else {
            kpred[k] = pr[k]->id;
            jb_join_eqs(B, s, pr[k]->id, true);
            IrBlock *Y = S, *X = pr[k];
            for (int hop = 0; hop < 64; hop++) {
                if (X->term.kind == IR_TERM_BR_COND && X->term.a != X->term.b && jg_cond_ok(g, X->term.cond))
                    jb_cond(B, X->term.cond, X->term.a == Y, "");
                IrBlock *P = X->id == d0 ? NULL : jg_one_pred(g, X);
                if (!P) break;
                Y = X; X = P;
            }
        }
        B->jS = -1; B->nw = 0;
        if (B->nsink == 0) return false;
        // one copy per choice of its splits (jb_split): `not when`, or the claims' sums
        for (int32_t m = 0; m < (1 << B->nspl) && !B->fail; m++) {
            JCons *cc = B->sink; int32_t n2 = B->nsink;
            if (B->nspl) {
                int32_t extra = 0;
                for (int32_t q = 0; q < B->nspl; q++) extra += (m >> q & 1) ? B->spl[q].ncc : 1;
                if (!(cc = JG_NEW(g, JCons, B->nsink + extra))) { B->fail = true; return false; }
                memcpy(cc, B->sink, sizeof *cc * (size_t)B->nsink);
                for (int32_t q = 0; q < B->nspl; q++) {
                    if (m >> q & 1) for (int32_t z = 0; z < B->spl[q].ncc; z++) cc[n2++] = B->spl[q].cc[z];
                    else cc[n2++] = B->spl[q].nw;
                }
            }
            dis[nd2].c = cc; dis[nd2].nc = n2; dpred[nd2] = kpred[k]; nd2++;
        }
        B->nspl = 0;
    }
    B->jS = -1;
    if (B->fail) return false;
    JHyp *h = jb_hyp(B, jb_str(B, "join bb%lld", s, 0, 0));
    if (!h) return false;
    h->disj = true; h->ndis = nd2; h->dis = dis;
    if (B->njr == B->cjr) {                                  // which predecessor each disjunct is
        int32_t nc = B->cjr ? B->cjr * 2 : 8;
        int32_t *a = JG_NEW(g, int32_t, nc), *b = JG_NEW(g, int32_t, nc); int32_t **c = JG_NEW(g, int32_t *, nc);
        if (!a || !b || !c) { B->fail = true; return false; }
        if (B->njr) { memcpy(a, B->jhyp, sizeof *a * (size_t)B->njr); memcpy(b, B->jblk, sizeof *b * (size_t)B->njr); memcpy(c, B->jpred, sizeof *c * (size_t)B->njr); }
        B->jhyp = a; B->jblk = b; B->jpred = c; B->cjr = nc;
    }
    B->jhyp[B->njr] = B->nhyps - 1; B->jblk[B->njr] = s; B->jpred[B->njr] = dpred; B->njr++;   // several may share one
    return true;
}
// Is the join S about the VC: a version it makes is a variable, or a condition into it tests one?
static bool jb_join_relevant(JB *B, int32_t s) {
    JG *g = B->g;
    for (int32_t c = 0; c < g->ncells; c++) {
        int32_t jv = g->instate[(size_t)s * (size_t)g->ncells + (size_t)c];
        if (jv >= 0 && g->ver[jv].kind == JV_JOIN && g->ver[jv].blk == s && B->vver[jv] >= 0) return true;
    }
    for (IrEdge *e = g->blk[s]->preds; e; e = e->next) {
        IrBlock *X = e->block;
        if (X->term.kind != IR_TERM_BR_COND || !jg_cond_ok(g, X->term.cond)) continue;
        IrInstr *ic = jg_cond_cmp(g, X->term.cond);
        if (ic ? jb_rel(B, ic->operands[0], 3) || jb_rel(B, ic->operands[1], 3) : jb_rel(B, X->term.cond, 3)) return true;
    }
    return false;
}

typedef struct { IrValue *cv; bool truth; const char *origin; bool used; } JFact;
static void jb_facts(JB *B) {
    JG *g = B->g;
    int32_t nf = 0, cf = 16;
    JFact *F = JG_NEW(g, JFact, cf);
    int32_t J[64], nj = 0; bool jused[64];
    if (!F) { B->fail = true; return; }
    for (int32_t s = B->blk; ; s = g->idom[s]) {
        IrBlock *S = g->blk[s];
        if (g->npred[s] >= 2 && !g->inloop[(size_t)s * (size_t)g->nb + (size_t)s] && nj < 64) { jused[nj] = false; J[nj++] = s; }
        // ASSUMEs in S, before the point when S is the point's block
        int32_t k = 0;
        for (IrInstr *i = S->instrs; i; i = i->next, k++) {
            if (s == B->blk && k >= B->idx) break;
            // and ASSERTs: a program past one has its condition true, its obligation owed there
            if ((i->op != IR_ASSUME && i->op != IR_ASSERT) || i->n_operands < 1 || !jg_cond_ok(g, i->operands[0])) continue;
            if (nf == cf) { JFact *n2 = JG_NEW(g, JFact, cf * 2); if (!n2) { B->fail = true; return; } memcpy(n2, F, sizeof *F * (size_t)nf); F = n2; cf *= 2; }
            F[nf].cv = i->operands[0]; F[nf].truth = true; F[nf].used = false;
            F[nf].origin = i->op == IR_ASSERT ? jb_str(B, "assert bb%lld.%lld", s, k, 0)
                         : jb_str(B, i->aux.imm == 1 ? "assume.trusted bb%lld.%lld" : "assume bb%lld.%lld", s, k, 0);
            nf++;
        }
        if (s == g->f->entry->id) break;
        IrBlock *P = jg_one_pred(g, S);
        if (P) {
            if (P->term.kind == IR_TERM_BR_COND && P->term.a != P->term.b && jg_cond_ok(g, P->term.cond)) {
                if (nf == cf) { JFact *n2 = JG_NEW(g, JFact, cf * 2); if (!n2) { B->fail = true; return; } memcpy(n2, F, sizeof *F * (size_t)nf); F = n2; cf *= 2; }
                F[nf].cv = P->term.cond; F[nf].truth = P->term.a == S; F[nf].used = false;
                F[nf].origin = jb_str(B, "guard bb%lld->bb%lld", P->id, s, 0);
                nf++;
            }
        }
        if (g->idom[s] == s) break;
    }
    // a claim's obligation is owed on ONE edge out of its block: that edge's condition holds
    if (B->to >= 0) {
        IrBlock *P = g->blk[B->blk];
        if (P->term.kind == IR_TERM_BR_COND && P->term.a != P->term.b && jg_cond_ok(g, P->term.cond)) {
            if (nf == cf) { JFact *n2 = JG_NEW(g, JFact, cf * 2); if (!n2) { B->fail = true; return; } memcpy(n2, F, sizeof *F * (size_t)nf); F = n2; cf *= 2; }
            F[nf].cv = P->term.cond; F[nf].truth = P->term.a->id == B->to; F[nf].used = false;
            F[nf].origin = jb_str(B, "edge bb%lld->bb%lld", P->id, B->to, 0);
            nf++;
        }
    }
    for (bool more = true; more && !B->fail; ) {
        more = false;
        jb_drain(B);
        for (int32_t i = 0; i < nf; i++) {
            if (F[i].used) continue;
            IrInstr *ic = jg_cond_cmp(g, F[i].cv);
            B->ltr = true;
            bool rel = B->allrel || jg_cond_value(g, F[i].cv) >= 0 ||  // a fixed one is about every VC
                       (ic ? jb_rel(B, ic->operands[0], 3) || jb_rel(B, ic->operands[1], 3) : jb_rel(B, F[i].cv, 3));
            B->ltr = false;
            if (!rel) continue;
            F[i].used = true;
            if (jb_cond(B, F[i].cv, F[i].truth, F[i].origin)) more = true;
        }
        for (int32_t i = 0; i < nj && !B->fail; i++) {
            if (jused[i]) continue;
            jb_drain(B);
            if (!B->allrel && !jb_join_relevant(B, J[i])) continue;
            jused[i] = true;
            if (jb_join(B, J[i])) more = true;
        }
    }
    jb_drain(B);
}

// The lists a goal reads (JG), over the function's versions and the module's claims: both are complete before
// the first goal. Each is built from its last member, so it runs in ascending order. The claims are the finder's:
// jg_claims_ok, which every caller runs first, refused one at no block or past the last, and jg_mine reads its sign.
static bool jg_lists(JG *g) {
    int32_t nc = g->ncells ? g->ncells : 1, nk = g->ncl ? g->ncl : 1;
    g->cfirst = JG_NEW(g, int32_t, g->nb ? g->nb : 1); g->cnext = JG_NEW(g, int32_t, nk);
    g->rfn = JG_NEW(g, const IrFunc *, nk); g->rfirst = JG_NEW(g, int32_t, nk);
    g->vfirst = JG_NEW(g, int32_t, nc); g->vnext = JG_NEW(g, int32_t, g->nver ? g->nver : 1);
    g->vername = JG_NEW(g, const char *, g->nver ? g->nver : 1); g->valname = JG_NEW(g, const char *, g->nv ? g->nv : 1);
    if (!g->cfirst || !g->cnext || !g->rfn || !g->rfirst || !g->vfirst || !g->vnext || !g->vername || !g->valname) return false;
    memset(g->vername, 0, sizeof *g->vername * (size_t)(g->nver ? g->nver : 1)); memset(g->valname, 0, sizeof *g->valname * (size_t)(g->nv ? g->nv : 1));
    for (int32_t b = 0; b < g->nb; b++) g->cfirst[b] = -1;
    for (int32_t c = 0; c < g->ncells; c++) g->vfirst[c] = -1;
    for (int32_t v = g->nver - 1; v >= 0; v--) { g->vnext[v] = g->vfirst[g->ver[v].cell]; g->vfirst[g->ver[v].cell] = v; }
    g->nrfn = 0;
    for (int32_t i = g->ncl - 1; i >= 0; i--) {
        const JClaim *c = &g->cl[i];
        g->cnext[i] = -1;
        if (c->blk == JCLAIM_RET) {
            int32_t k = 0;
            while (k < g->nrfn && g->rfn[k] != c->fn) k++;
            if (k == g->nrfn) { g->rfn[k] = c->fn; g->rfirst[k] = -1; g->nrfn++; }
            g->cnext[i] = g->rfirst[k]; g->rfirst[k] = i;
        } else if (jg_mine(g, c) && c->blk < g->nb) { g->cnext[i] = g->cfirst[c->blk]; g->cfirst[c->blk] = i; }
    }
    return true;
}
static JB jb_begin(JG *g, int32_t blk, int32_t idx, int32_t self) {
    JB B; memset(&B, 0, sizeof B);
    B.g = g; B.blk = blk; B.idx = idx; B.self = self; B.narrowv = -1; B.jS = -1; B.to = -1;
    if (!g->blenv) {
        g->bval = JG_NEW(g, int32_t, g->nv); g->blen = JG_NEW(g, int32_t, g->nv); g->bver = JG_NEW(g, int32_t, g->nver ? g->nver : 1);
        g->blenv = JG_NEW(g, int32_t, g->nver ? g->nver : 1); g->bnver = g->nver;
        if (!jg_lists(g)) { g->blenv = NULL; B.fail = true; return B; }   // the next goal asks for them again
    }
    if (g->nver > g->bnver) { B.fail = true; return B; }          // every version is made before the first goal
    B.vval = g->bval; B.vlen = g->blen; B.vver = g->bver; B.vlenv = g->blenv; B.serial = ++g->bserial;
    B.cst = JG_NEW(g, int32_t, g->ncl ? g->ncl : 1); B.gst = JG_NEW(g, int32_t, g->ngc ? g->ngc : 1);
    if (!B.vval || !B.vlen || !B.vver || !B.vlenv || !B.cst || !B.gst) { B.fail = true; return B; }
    for (int32_t i = 0; i < g->nv; i++) B.vval[i] = B.vlen[i] = -1;
    for (int32_t i = 0; i < g->nver; i++) B.vver[i] = B.vlenv[i] = -1;
    for (int32_t i = 0; i < g->ncl; i++) B.cst[i] = -2;
    for (int32_t i = 0; i < g->ngc; i++) B.gst[i] = -2;
    return B;
}
// g38: every obligation's VC with every dominating fact and join (judge.h's second decision of a
// not-implied obligation, the path's refutation among them); set around one jgen_func call
static bool jg_force_allrel;
// g39a: two element loads of one base whose indices may be equal: `j1 != j2 or v1 = v2`, the earlier
// load dominating the later with no write between. Loads the VC already names; VC-wide only (a
// disjunct holds no disjunction); the exact pair (one index value) is load.same's.
static void jb_read_congruence(JB *B) {
    JG *g = B->g;
    if (B->jS >= 0 || B->fail) return;
    int pairs = 0;
    // g41: CALL congruence, before read congruence (it names the loads its arguments are): two
    // function calls of one callee, an argument differs or the results are equal (2n + 1
    // disjuncts, n <= 3 arguments)
    int32_t C[32]; int nc = 0;
    for (int32_t v = 0; v < B->nvars && nc < 32; v++) {
        if (B->kind[v] != 0) continue;
        int32_t id = B->key[v];
        IrInstr *d = id >= 0 && id < g->nv ? g->def[id] : NULL;
        if (!d || d->op != IR_CALL || d->n_operands < 1 || d->n_operands > 3 || !jg_fn_call(g, d)) continue;
        C[nc++] = v;
    }
    for (int i = 0; i < nc && pairs < 16 && !B->fail; i++)
        for (int j = i + 1; j < nc && pairs < 16 && !B->fail; j++) {
            IrInstr *d1 = g->def[B->key[C[i]]], *d2 = g->def[B->key[C[j]]];
            if (jg_callee(g, d1) != jg_callee(g, d2) || d1->n_operands != d2->n_operands) continue;
            int na = d1->n_operands; bool same = true;
            for (int k = 0; k < na; k++) same = same && jg_same_value(g, d1->operands[k], d2->operands[k]);
            int32_t a1[3], a2[3];
            for (int k = 0; k < na && !B->fail; k++) { a1[k] = jb_val(B, d1->operands[k]); a2[k] = jb_val(B, d2->operands[k]); }
            if (B->fail) return;
            JHyp *h = jb_hyp(B, jb_str(B, "congruence call %%v%lld %%v%lld", B->key[C[i]], B->key[C[j]], 0));
            if (!h) return;
            int nd = same ? 1 : 2 * na + 1;
            h->disj = true; h->ndis = nd;
            if (!(h->dis = JG_NEW(g, JConj, nd))) { B->fail = true; return; }
            for (int q = 0; q < nd && !B->fail; q++) {
                JConj *cj = &h->dis[q];
                cj->nc = 1;
                if (!(cj->c = JG_NEW(g, JCons, 1))) { B->fail = true; return; }
                JLT u[2];
                if (q == nd - 1) { u[0].var = C[i]; u[0].c = 1; u[1].var = C[j]; u[1].c = -1; jb_cons(B, u, 2, J_EQ, 0, &cj->c[0]); }   // r1 = r2
                else {                                                                    // argument q/2 below, or above
                    int k = q / 2;
                    u[0].var = q % 2 ? a2[k] : a1[k]; u[0].c = 1; u[1].var = q % 2 ? a1[k] : a2[k]; u[1].c = -1;
                    jb_cons(B, u, 2, J_LE, -1, &cj->c[0]);
                }
            }
            pairs++;
        }
    int32_t L[64]; int nl = 0;
    for (int32_t v = 0; v < B->nvars && nl < 64; v++) {
        if (B->kind[v] != 0) continue;
        int32_t id = B->key[v];
        IrInstr *d = id >= 0 && id < g->nv ? g->def[id] : NULL;
        if (!d || d->op != IR_LOAD || d->n_operands < 1 || !d->operands[0] || !d->result || !jg_is_int(d->result->type)) continue;
        int32_t a = d->operands[0]->id;
        IrInstr *ep = a >= 0 && a < g->nv ? g->def[a] : NULL;
        if (!ep || ep->op != IR_ELEM_PTR || ep->n_operands < 2 || !ep->operands[0] || !ep->operands[1] || ep->unchecked) continue;
        L[nl++] = v;
    }
    for (int i = 0; i < nl && pairs < 16 && !B->fail; i++)
        for (int j = i + 1; j < nl && pairs < 16 && !B->fail; j++) {
            int32_t id1 = B->key[L[i]], id2 = B->key[L[j]];
            IrInstr *d1 = g->def[id1], *d2 = g->def[id2];
            IrInstr *e1 = g->def[d1->operands[0]->id], *e2 = g->def[d2->operands[0]->id];
            if (!jg_same_int_type(d1->result->type, d2->result->type) || !jg_same_addr(g, e1->operands[0], e2->operands[0], 0)) continue;
            if (jg_same_value(g, e1->operands[1], e2->operands[1])) continue;   // one index: load.same's
            int32_t b1 = g->defblk[id1], b2 = g->defblk[id2], k1 = g->defidx[id1], k2 = g->defidx[id2];
            IrInstr *later; int32_t D, tat, E, at;
            if (b1 == b2) { if (k1 < k2) { D = b1; tat = k1; E = b2; at = k2; later = d2; } else { D = b2; tat = k2; E = b1; at = k1; later = d1; } }
            else if (jg_dominates(g, b1, b2)) { D = b1; tat = k1; E = b2; at = k2; later = d2; }
            else if (jg_dominates(g, b2, b1)) { D = b2; tat = k2; E = b1; at = k1; later = d1; }
            else continue;
            if (!jg_no_write_between(g, D, tat, E, at, later)) continue;
            int32_t x1 = jb_val(B, e1->operands[1]), x2 = jb_val(B, e2->operands[1]);
            if (B->fail) return;
            JHyp *h = jb_hyp(B, jb_str(B, "congruence %%v%lld %%v%lld", id1, id2, 0));
            if (!h) return;
            h->disj = true; h->ndis = 3;
            if (!(h->dis = JG_NEW(g, JConj, 3))) { B->fail = true; return; }
            for (int q = 0; q < 3 && !B->fail; q++) {
                JConj *cj = &h->dis[q];
                cj->nc = 1;
                if (!(cj->c = JG_NEW(g, JCons, 1))) { B->fail = true; return; }
                JLT u[2];
                if (q == 0) { u[0].var = x1; u[0].c = 1; u[1].var = x2; u[1].c = -1; jb_cons(B, u, 2, J_LE, -1, &cj->c[0]); }        // j1 < j2
                else if (q == 1) { u[0].var = x2; u[0].c = 1; u[1].var = x1; u[1].c = -1; jb_cons(B, u, 2, J_LE, -1, &cj->c[0]); }   // j2 < j1
                else { u[0].var = L[i]; u[0].c = 1; u[1].var = L[j]; u[1].c = -1; jb_cons(B, u, 2, J_EQ, 0, &cj->c[0]); }          // v1 = v2
            }
            pairs++;
        }
}
static bool jb_finish(JB *B, IrInstr *at, const char *kind, int ordinal, JCons *goal, JObl *o) {
    if (B->serial != B->g->bserial) return false;              // another was begun since: the maps are not its own
    // a goal of no variable holds only where its point is never reached (`return 5 /% 0` past a
    // test the path cannot pass): every dominating fact and join is about it, not only those that
    // name its variables. A true one (a path's 0 <= 0) needs none
    if (goal) {                                                // its value where every variable is a constant
        __int128 sum = 0; bool fixed = true;
        for (int32_t i = 0; i < goal->nt && fixed; i++) {
            int32_t v = goal->t[i].var; __int128 c;
            IrValue *gv = B->kind[v] == 0 ? jg_value(B->g, B->key[v]) : NULL;
            fixed = gv && jg_const_of(B->g, gv, &c) && goal->t[i].coef.n <= 1;   // |coef| < 2^32: no overflow
            if (fixed) sum += c * jg_int_get(&goal->t[i].coef);
        }
        __int128 r = jg_int_get(&goal->rhs);
        if (fixed) B->allrel = goal->op == J_LE ? !(sum <= r) : goal->op == J_EQ ? sum != r : sum == r;
    }
    if (jg_force_allrel) B->allrel = true;
    jb_facts(B);
    if (jg_force_allrel && !B->fail) { jb_read_congruence(B); jb_drain(B); }   // over the loads the facts named
    if (B->fail) return false;
    // a disjunction of ONE case is that case's conjunction, stated as plain hypotheses (the format
    // refuses a disjunction of fewer than two): a variable-index load of a one-element array, a
    // one-entry table, a one-bit count. The first stays where it is, so no index into the
    // hypotheses (an R7 join's) moves; any further conjunct is appended, with the same origin
    for (int32_t i = 0, n0 = B->nhyps; i < n0 && !B->fail; i++) {
        if (!B->hyps[i].disj || B->hyps[i].ndis != 1) continue;
        JConj one = B->hyps[i].dis[0];
        const char *origin = B->hyps[i].origin;
        if (one.nc < 1) { B->fail = true; break; }            // an empty conjunction: none is made
        B->hyps[i].disj = false; B->hyps[i].ndis = 0; B->hyps[i].dis = NULL; B->hyps[i].cons = one.c[0];
        for (int32_t k = 1; k < one.nc; k++) {
            JHyp *h = jb_hyp(B, origin);                      // may move B->hyps: reread by index
            if (h) h->cons = one.c[k];
        }
    }
    if (B->fail) return false;
    JG *g = B->g;
    memset(o, 0, sizeof *o);
    o->at = at; o->blk = g->blk[B->blk]; o->idx = B->idx;
    o->vc.id.fn = jb_str(B, "%s", 0, 0, 0);
    if (!o->vc.id.fn) return false;
    {   char *fn = JG_NEW(g, char, (size_t)g->f->name->length + 1);
        if (!fn) return false;
        memcpy(fn, g->f->name->name, (size_t)g->f->name->length); fn[g->f->name->length] = 0; o->vc.id.fn = fn; }
    o->vc.id.irhash = jb_str(B, "%08llx", (long long)g->hash, 0, 0);
    o->vc.id.point = jb_str(B, "bb%lld.%lld", B->blk, B->idx, 0);
    o->vc.id.kind = kind;
    o->vc.id.ordinal = jb_str(B, "%lld", ordinal, 0, 0);
    o->vc.vars = B->names; o->vc.nvars = B->nvars;
    o->vc.hyps = B->hyps; o->vc.nhyps = B->nhyps;
    o->vc.goal = *goal;
    // what each variable is: a version's key becomes its cell's ALLOCA value id
    {   int32_t *k2 = JG_NEW(g, int32_t, B->nvars ? B->nvars : 1);
        if (!k2) return false;
        for (int32_t i = 0; i < B->nvars; i++)
            k2[i] = B->kind[i] == 1 || B->kind[i] == 4 ? g->cellv[g->ver[B->key[i]].cell]->id : B->kind[i] == 5 ? g->partv[B->key[i]]->id : B->key[i];
        o->vkind = B->kind; o->vkey = k2; o->vtype = B->vtype;
        int32_t *off = JG_NEW(g, int32_t, B->nvars ? B->nvars : 1);
        if (!off) return false;
        for (int32_t i = 0; i < B->nvars; i++) {
            int32_t cc = B->kind[i] == 1 || B->kind[i] == 4 ? g->ver[B->key[i]].cell : -1, er, ek;
            off[i] = cc >= 0 && g->csyn[cc] ? g->coff[cc] : B->kind[i] == 5 ? g->partk[B->key[i]] : -1;
            if (cc >= 0 && !g->csyn[cc] && B->kind[i] == 1 && jg_elem_at(g, cc, &er, &ek)) { k2[i] = er; off[i] = ek; }
        }
        o->voff = off;
        int32_t *fl = JG_NEW(g, int32_t, B->nvars ? B->nvars : 1);
        if (!fl) return false;
        for (int32_t i = 0; i < B->nvars; i++) {
            fl[i] = -1;
            int32_t cc = B->kind[i] == 1 ? g->ver[B->key[i]].cell : -1, er, ek;
            if (cc >= 0 && !g->csyn[cc] && off[i] < 0 && jg_field_at(g, cc, &er, &ek)) { k2[i] = er; fl[i] = ek; }
        }
        o->vfld = fl;
        int32_t *aux = JG_NEW(g, int32_t, B->nvars ? B->nvars : 1);
        uint8_t *cur = JG_NEW(g, uint8_t, B->nvars ? B->nvars : 1);
        if (!aux || !cur) return false;
        for (int32_t i = 0; i < B->nvars; i++) {
            aux[i] = -1; cur[i] = 0;
            if (B->kind[i] != 1 && B->kind[i] != 4) continue;
            JVer *v = &g->ver[B->key[i]];
            if (v->kind == JV_STORE && (B->kind[i] == 4 ? v->stored && v->stored->type && v->stored->type->kind == IRT_SLICE : jg_store_exact(v)))
                aux[i] = v->stored->id;
            // the cell's version at the point: the block's entry version, then the versions its
            // instructions before the point make (a store's, or a havoc's)
            int32_t cv = g->instate[(size_t)B->blk * (size_t)g->ncells + (size_t)v->cell];
            for (int32_t j = 0; j < g->nver; j++)
                if (g->ver[j].idx >= 0 && g->ver[j].cell == v->cell && g->ver[j].blk == B->blk && g->ver[j].idx < B->idx) cv = j;
            cur[i] = cv == B->key[i];
        }
        o->vaux = aux; o->vcur = cur; o->vrec = B->vrec;
        // an older version no store gives: a loop's ENTRY version where the point is in that loop
        // (the cell held it as the edge E -> H was taken: ventry), else -1
        int32_t *ent = JG_NEW(g, int32_t, B->nvars ? B->nvars : 1), *ente = JG_NEW(g, int32_t, B->nvars ? B->nvars : 1);
        if (!ent || !ente) return false;
        for (int32_t i = 0; i < B->nvars; i++) {
            ent[i] = ente[i] = -1;
            if (B->kind[i] != 1 || cur[i] || aux[i] >= 0) continue;
            // a header's own version (a HEAD term's, or a back edge's pre value): what the cell held
            // as the header was last entered, by any edge (ente -1)
            if (g->ver[B->key[i]].kind == JV_HEAD && jg_loop_header(g, g->ver[B->key[i]].blk)) { ent[i] = g->ver[B->key[i]].blk; continue; }
            // a parameter's pointee as the function was entered (a frame summary's PRE, s15): the
            // cell as the call began (ente -3)
            if (g->ver[B->key[i]].kind == JV_ENTRY && g->def[g->croot[g->ver[B->key[i]].cell]] == NULL) {
                ent[i] = g->f->entry->id; ente[i] = -3; continue;
            }
            int32_t cell = g->ver[B->key[i]].cell;
            for (int32_t H = 0; H < g->nb && ent[i] < 0; H++) {
                if (!g->blk[H] || !g->inloop[(size_t)H * (size_t)g->nb + (size_t)H] || !g->inloop[(size_t)H * (size_t)g->nb + (size_t)B->blk]) continue;
                int32_t E = jg_entry_pred(g, H);
                if (E >= 0 && g->outstate[(size_t)E * (size_t)g->ncells + (size_t)cell] == B->key[i]) { ent[i] = H; ente[i] = E; }
            }
        }
        o->vent = ent; o->vente = ente;
        int32_t *hj = JG_NEW(g, int32_t, B->nhyps ? B->nhyps : 1);
        const int32_t **hp = JG_NEW(g, const int32_t *, B->nhyps ? B->nhyps : 1);
        if (!hj || !hp) return false;
        for (int32_t i = 0; i < B->nhyps; i++) { hj[i] = -1; hp[i] = NULL; }
        for (int32_t r = 0; r < B->njr; r++) { hj[B->jhyp[r]] = B->jblk[r]; hp[B->jhyp[r]] = B->jpred[r]; }
        o->hjoin = hj; o->hpred = (const int32_t *const *)hp; }
    return !B->fail && o->vc.id.irhash && o->vc.id.point && o->vc.id.ordinal;
}

// ── the obligations of one function ─────────────────────────────────────────────────────────
typedef struct { JObl *o; int32_t n, c; } JObls;
static JObl *jg_push(JG *g, JObls *L) {
    if (L->n == L->c) {
        int32_t nc = L->c ? L->c * 2 : 16;
        JObl *no = JG_NEW(g, JObl, nc);
        if (!no) return NULL;
        if (L->n) memcpy(no, L->o, sizeof *no * (size_t)L->n);
        L->o = no; L->c = nc;
    }
    JObl *o = &L->o[L->n++]; memset(o, 0, sizeof *o); return o;
}
// An obligation the generator cannot state, `why`; its id names the KIND it stands for, as a VC's
// does (jb_finish), so a record says which rule went unjudged and an authority maps it to a code.
// `ordinal` as the VC it stands for would have (a call's target, jg_rec_obligations), else 0.
static bool jg_outside_n(JG *g, JObls *L, IrInstr *at, int32_t blk, int32_t idx, const char *kind, const char *why, int32_t ordinal) {
    JObl *o = jg_push(g, L);
    if (!o) return jg_fail(g, "out of memory");
    o->at = at; o->blk = g->blk[blk]; o->idx = idx; o->outside = why; o->claim = -1;
    char pt[48], hs[24];
    snprintf(pt, sizeof pt, "bb%lld.%lld", (long long)blk, (long long)idx);
    snprintf(hs, sizeof hs, "%08llx", (long long)g->hash);
    char *fn = JG_NEW(g, char, (size_t)g->f->name->length + 1), *ps = JG_NEW(g, char, strlen(pt) + 1), *hh = JG_NEW(g, char, strlen(hs) + 1);
    if (!fn || !ps || !hh) return jg_fail(g, "out of memory");
    memcpy(fn, g->f->name->name, (size_t)g->f->name->length); fn[g->f->name->length] = 0;
    strcpy(ps, pt); strcpy(hh, hs);
    o->vc.id.fn = fn; o->vc.id.irhash = hh; o->vc.id.point = ps; o->vc.id.kind = kind;
    char os[24]; snprintf(os, sizeof os, "%lld", (long long)ordinal);
    char *od = JG_NEW(g, char, strlen(os) + 1);
    if (!od) return jg_fail(g, "out of memory");
    strcpy(od, os); o->vc.id.ordinal = od;
    return true;
}
static bool jg_outside(JG *g, JObls *L, IrInstr *at, int32_t blk, int32_t idx, const char *kind, const char *why) {
    return jg_outside_n(g, L, at, blk, idx, kind, why, 0);
}
// One goal: a VC whose goal is `sum(t) op rhs`, built by `mk` over a fresh builder.
typedef bool (*JGoalFn)(JB *B, IrInstr *at, void *arg, JCons *goal);
static bool jg_goal(JG *g, JObls *L, IrInstr *at, int32_t blk, int32_t idx, int32_t self,
                    const char *kind, int ordinal, JGoalFn mk, void *arg) {
    JB B = jb_begin(g, blk, idx, self);
    JCons goal;
    if (B.fail || !mk(&B, at, arg, &goal)) return jg_fail(g, "out of memory building a goal");
    JObl *o = jg_push(g, L);
    if (!o || !jb_finish(&B, at, kind, ordinal, &goal, o)) return jg_fail(g, "out of memory building a VC");
    o->claim = -1;                                           // an obligation, no claim's
    return true;
}

// The goals, one function each. `arg` carries the bound or the width.
typedef struct { int64_t w; int64_t clen; IrValue *slice; } JBoundArg;
static bool jgk_bounds_lo(JB *B, IrInstr *at, void *arg, JCons *goal) {
    (void)arg; JLT t[1]; t[0].var = jb_val(B, at->operands[1]); t[0].c = -1;
    return jb_cons(B, t, 1, J_LE, 0, goal);
}
static bool jgk_bounds_hi(JB *B, IrInstr *at, void *arg, JCons *goal) {
    JBoundArg *a = arg; JLT t[2];
    t[0].var = jb_val(B, at->operands[1]); t[0].c = 1;
    if (a->slice) { t[1].var = jb_len(B, a->slice); t[1].c = -1; return jb_cons(B, t, 2, J_LE, -(__int128)a->w, goal); }
    return jb_cons(B, t, 1, J_LE, (__int128)a->clen - a->w, goal);
}
// MAKE_SLICE (data, n) over `data = ELEM_PTR(base, lo)`: the subslice's start and its length.
typedef struct { IrValue *lo, *n; JBoundArg a; } JSliceArg;
static bool jgk_slice_lo(JB *B, IrInstr *at, void *arg, JCons *goal) {
    (void)at; JSliceArg *s = arg; JLT t[1];
    t[0].var = jb_val(B, s->lo); t[0].c = -1;                // 0 <= lo
    return jb_cons(B, t, 1, J_LE, 0, goal);
}
static bool jgk_slice_hi(JB *B, IrInstr *at, void *arg, JCons *goal) {
    (void)at; JSliceArg *s = arg; JLT t[3];
    t[0].var = jb_val(B, s->lo); t[0].c = 1;                 // lo + n <= len(base)
    t[1].var = jb_val(B, s->n); t[1].c = 1;
    if (s->a.slice) { t[2].var = jb_len(B, s->a.slice); t[2].c = -1; return jb_cons(B, t, 3, J_LE, 0, goal); }
    return jb_cons(B, t, 2, J_LE, (__int128)s->a.clen, goal);
}
static bool jgk_slice_n(JB *B, IrInstr *at, void *arg, JCons *goal) {
    (void)arg; JLT t[1]; t[0].var = jb_val(B, at->operands[1]); t[0].c = -1;   // 0 <= n
    return jb_cons(B, t, 1, J_LE, 0, goal);
}
static void jg_bound_arg(JG *g, IrInstr *i, JBoundArg *a);
static bool jgk_objsize(JB *B, IrInstr *at, void *arg, JCons *goal) {
    (void)arg; JLT t[1]; t[0].var = jb_val(B, at->operands[1]); t[0].c = 1;    // n <= MAX_LEN(T)
    // A dynamic local of exactly n integer elements (`var a u8[n]`): the emitter probes its every
    // page (I.121), so an allocation that returns IS an object of n elements, and an object spans
    // at most ISIZE_MAX bytes (spec 07, O-1). TRUSTED, listed with the premises. Its C size is the
    // storage width, at least the byte width jg_len_max divides by, so the premise implies the goal.
    IrValue *dv = at->operands[0];
    IrInstr *d = dv && dv->id >= 0 && dv->id < B->g->nv ? B->g->def[dv->id] : NULL;
    if (d && d->op == IR_ALLOCA && !d->data && d->n_operands == 1 && d->operands[0] == at->operands[1] &&
        d->aux.alloca_ty && d->aux.alloca_ty->kind == IRT_INT) {
        int64_t bytes = ir_int_storage_bits(d->aux.alloca_ty->bits) / 8;
        jb_atom(B, jb_str(B, "premise object %%v%lld", dv->id, 0, 0), t, 1, J_LE, (__int128)INT64_MAX / bytes);
    }
    // A checked SUBSLICE (s23: data an ELEM_PTR of base at lo): its start and length within the
    // base, owed here as bounds.lo and bounds.hi, are PREMISES: where they hold, n <= len(base) - lo,
    // and the base's length is within its own objsize, which every reader of it is given. Where they
    // do not, this instruction is refused for its bounds. An unchecked one waives them: not here.
    if (!at->unchecked && d && d->op == IR_ELEM_PTR && d->n_operands >= 2 && jg_is_int(d->operands[1]->type) && at->result) {
        JSliceArg sa; sa.lo = d->operands[1]; sa.n = at->operands[1]; jg_bound_arg(B->g, d, &sa.a);
        if (sa.a.clen >= 0 || sa.a.slice) {
            const char *o = jb_str(B, "premise subslice %%v%lld", at->result->id, 0, 0);
            JLT u[3];
            u[0].var = jb_val(B, sa.lo); u[0].c = -1;
            jb_atom(B, o, u, 1, J_LE, 0);                      // 0 <= lo
            u[0].var = jb_val(B, sa.lo); u[0].c = 1; u[1].var = jb_val(B, sa.n); u[1].c = 1;
            if (sa.a.slice) { u[2].var = jb_len(B, sa.a.slice); u[2].c = -1; jb_atom(B, o, u, 3, J_LE, 0); }
            else jb_atom(B, o, u, 2, J_LE, (__int128)sa.a.clen); // lo + n <= len(base)
        }
    }
    return jb_cons(B, t, 1, J_LE, jg_len_max(at->result ? at->result->type : NULL), goal);
}
static bool jgk_divzero(JB *B, IrInstr *at, void *arg, JCons *goal) {
    (void)arg; JLT t[1]; t[0].var = jb_val(B, at->operands[1]); t[0].c = 1;
    return jb_cons(B, t, 1, J_NE, 0, goal);
}
static bool jgk_nonzero(JB *B, IrInstr *at, void *arg, JCons *goal) {
    (void)arg; JLT t[1]; t[0].var = jb_val(B, at->operands[0]); t[0].c = 1;
    return jb_cons(B, t, 1, J_NE, 0, goal);
}
static bool jgk_divovf(JB *B, IrInstr *at, void *arg, JCons *goal) {
    __int128 *min = arg; JLT t[1];                           // dividend = min => divisor != -1
    t[0].var = jb_val(B, at->operands[0]); t[0].c = 1;
    jb_atom(B, jb_str(B, "premise divovf %%v%lld", at->result ? at->result->id : -1, 0, 0), t, 1, J_EQ, *min);
    t[0].var = jb_val(B, at->operands[1]); t[0].c = 1;
    return jb_cons(B, t, 1, J_NE, -1, goal);
}
typedef struct { __int128 bound; bool upper; IrValue *v; } JNarrowArg;
static bool jgk_narrow(JB *B, IrInstr *at, void *arg, JCons *goal) {
    (void)at; JNarrowArg *a = arg; JLT t[1];
    if (a->v) B->narrowv = a->v->id;
    t[0].var = jb_val(B, a->v);
    if (a->upper) { t[0].c = 1; return jb_cons(B, t, 1, J_LE, a->bound, goal); }
    t[0].c = -1; return jb_cons(B, t, 1, J_LE, -a->bound, goal);
}
static bool jgk_value_ne0(JB *B, IrInstr *at, void *arg, JCons *goal) {
    (void)at; JLT t[1]; t[0].var = jb_val(B, (IrValue *)arg); t[0].c = 1;
    return jb_cons(B, t, 1, J_NE, 0, goal);
}
// A divisor or a shift amount given PER LANE (operand 1 of a vector division or shift). A vector
// has no facts of its own, but one BUILT where it is used from scalars (`a / [1, 2, 3, 4]`,
// `v << @splat(u32x4, k)`: an IR_STRUCT_NEW) holds exactly those scalars, which the generator
// states. Each lane is owed as a scalar is, against the lanes the operation COMPUTES (the
// result's, w bits): an amount's scalar in [0, w-1], the shifted lanes' width; a divisor's scalar
// within the result lane type (narrow.lo, narrow.hi), so that the lane holds it unchanged, where
// its own type is another, and non-zero. Any other vector is outside: no per-lane facts.
static bool jg_lanes_owe(JG *g, JObls *L, IrInstr *at, int32_t blk, int32_t idx, bool shift) {
    const char *kind = shift ? "shift" : "divzero";
    IrValue *v = at->operands[1];
    IrInstr *d = v && v->id >= 0 && v->id < g->nv ? g->def[v->id] : NULL;
    const IrType *rv = at->result ? at->result->type : NULL;
    const IrType *lt = rv && rv->kind == IRT_VECTOR ? rv->elem : NULL;
    bool built = d && d->op == IR_STRUCT_NEW && lt && lt->kind == IRT_INT && lt->bits >= 1 && lt->bits <= 64 &&
                 v->type && v->type->kind == IRT_VECTOR && v->type->array_len == rv->array_len &&
                 d->n_operands == rv->array_len;
    for (int l = 0; built && l < d->n_operands; l++) {
        const IrType *st = d->operands[l] ? d->operands[l]->type : NULL;
        if (!st || st->kind != IRT_INT || st->bits < 1 || st->bits > 64) built = false;
    }
    if (!built) return jg_outside(g, L, at, blk, idx, kind, shift ? "a shift amount given per lane" : "a divisor given per lane");
    for (int l = 0; l < d->n_operands; l++) {
        IrValue *s = d->operands[l];
        if (shift) {
            JNarrowArg lo = { 0, false, s }, hi = { lt->bits - 1, true, s };
            if (!jg_goal(g, L, at, blk, idx, -1, kind, 2 * l, jgk_narrow, &lo)) return false;
            if (!jg_goal(g, L, at, blk, idx, -1, kind, 2 * l + 1, jgk_narrow, &hi)) return false;
            continue;
        }
        if (s->type->bits != lt->bits || s->type->is_signed != lt->is_signed) {
            JNarrowArg lo = { jg_width_lo(lt), false, s }, hi = { jg_width_hi(lt), true, s };
            if (!jg_goal(g, L, at, blk, idx, -1, "narrow.lo", l, jgk_narrow, &lo)) return false;
            if (!jg_goal(g, L, at, blk, idx, -1, "narrow.hi", l, jgk_narrow, &hi)) return false;
        }
        if (!jg_goal(g, L, at, blk, idx, -1, kind, l, jgk_value_ne0, s)) return false;
    }
    return true;
}

// A float conversion's narrowing: its integral part trunc(x), a fresh variable (its recipe the float
// x, for a harness) with only F1's or F2's bounds at the conversion, within the type
static bool jgk_f2i(JB *B, IrInstr *at, void *arg, JCons *goal) {
    JNarrowArg *a = arg; JLT t[1];
    JRange fr; bool hl, hh;
    int32_t tv = jb_fresh(B, "trunc", at->result->id, NULL, 0, 1);
    if (B->fail) return false;
    ((JRecipe *)B->vrec[tv])->fval = a->v->id;
    if (jg_f2i(B->g, B->blk, B->idx, a->v, &fr, &hl, &hh)) {
        const char *o = jb_str(B, "f2i %%v%lld", a->v->id, 0, 0);
        if (hl) { t[0].var = tv; t[0].c = -1; jb_atom(B, o, t, 1, J_LE, -fr.lo); }
        if (hh) { t[0].var = tv; t[0].c = 1;  jb_atom(B, o, t, 1, J_LE, fr.hi); }
    }
    t[0].var = tv;
    if (a->upper) { t[0].c = 1; return jb_cons(B, t, 1, J_LE, a->bound, goal); }
    t[0].c = -1; return jb_cons(B, t, 1, J_LE, -a->bound, goal);
}
typedef struct { __int128 ne; IrValue *v; } JNeArg;
static bool jgk_ne(JB *B, IrInstr *at, void *arg, JCons *goal) {
    (void)at; JNeArg *a = arg; JLT t[1];
    t[0].var = jb_val(B, a->v); t[0].c = 1;
    return jb_cons(B, t, 1, J_NE, a->ne, goal);
}
// A WIDE integer (IRT_INT of 65 .. 128 bits, Phase 7; src/ir/wide.h keeps one inside its defining
// block, made by CAST, CONST or + - *, read by + - *, ICMP or CAST). jg_range refuses its type, so
// no reader states a range of it; jg_wide_owe owes its checked arithmetic and casts. Its static
// range is a sign and a magnitude below 2^128 (an unsigned 128-bit type's top does not fit an
// __int128), from CONST (its int64 imm), a value of at most 64 bits (jg_static_range), CAST and
// checked + - * (each traps outside its type, so its range is clipped to it); else unknown.
typedef struct { bool neg; unsigned __int128 m; } JWide;      // (-1)^neg * m
typedef struct { JWide lo, hi; } JWRange;
static bool jg_is_wide(const IrType *t) { return t && t->kind == IRT_INT && t->bits > 64; }
static JWide jw_of(__int128 v) { JWide w; w.neg = v < 0; w.m = v < 0 ? (unsigned __int128)0 - (unsigned __int128)v : (unsigned __int128)v; return w; }
static int jw_cmp(JWide a, JWide b) {
    bool an = a.neg && a.m, bn = b.neg && b.m;
    if (an != bn) return an ? -1 : 1;
    int c = a.m < b.m ? -1 : a.m > b.m;
    return an ? -c : c;
}
static bool jw_add(JWide a, JWide b, JWide *r) {               // false past 2^128 - 1
    if (a.neg == b.neg) { r->neg = a.neg; r->m = a.m + b.m; return r->m >= a.m; }
    if (a.m >= b.m) { r->neg = a.neg; r->m = a.m - b.m; } else { r->neg = b.neg; r->m = b.m - a.m; }
    return true;
}
static bool jw_mul(JWide a, JWide b, JWide *r) {
    if (a.m && b.m > ~(unsigned __int128)0 / a.m) return false;
    r->neg = a.neg != b.neg; r->m = a.m * b.m; return true;
}
static bool jw_type(const IrType *t, JWRange *r) {             // an integer type's range, 1 .. 128 bits
    if (!t || t->kind != IRT_INT || t->bits < 1 || t->bits > 128) return false;
    unsigned __int128 h = (unsigned __int128)1 << (t->bits - 1);
    if (t->is_signed) { r->lo.neg = true; r->lo.m = h; r->hi.neg = false; r->hi.m = h - 1; }
    else { r->lo.neg = false; r->lo.m = 0; r->hi.neg = false; r->hi.m = h + (h - 1); }
    return true;
}
// The corners of op over a and b (b unread for NEG), unclipped; false where one passes 2^128.
static bool jw_corners(IrOp op, const JWRange *a, const JWRange *b, JWRange *r) {
    JWide c[4]; int n = 0;
    if (op == IR_NEG) { c[0] = a->hi; c[0].neg = !c[0].neg; c[1] = a->lo; c[1].neg = !c[1].neg; n = 2; }
    else {
        JWide bl = b->lo, bh = b->hi;
        if (op == IR_SUB) { JWide t = bl; bl = bh; bh = t; bl.neg = !bl.neg; bh.neg = !bh.neg; }
        if (op == IR_MUL) {
            const JWide *x[2] = { &a->lo, &a->hi }, *y[2] = { &b->lo, &b->hi };
            for (int i = 0; i < 2; i++) for (int j = 0; j < 2; j++) if (!jw_mul(*x[i], *y[j], &c[n++])) return false;
        } else if (!jw_add(a->lo, bl, &c[n++]) || !jw_add(a->hi, bh, &c[n++])) return false;
    }
    r->lo = r->hi = c[0];
    for (int i = 1; i < n; i++) { if (jw_cmp(c[i], r->lo) < 0) r->lo = c[i]; if (jw_cmp(c[i], r->hi) > 0) r->hi = c[i]; }
    return true;
}
static bool jw_inside(const JWRange *a, const JWRange *t) { return jw_cmp(a->lo, t->lo) >= 0 && jw_cmp(a->hi, t->hi) <= 0; }
static bool jg_wide_range(JG *g, IrValue *v, JWRange *r, int depth) {
    __int128 c; JRange s;
    if (!v || !v->type || v->type->kind != IRT_INT) return false;
    if (jg_const_of(g, v, &c)) { r->lo = r->hi = jw_of(c); return true; }
    if (!jg_is_wide(v->type)) {
        if (!jg_static_range(g, v, &s, 0)) return false;
        r->lo = jw_of(s.lo); r->hi = jw_of(s.hi); return true;
    }
    IrInstr *d = v->id >= 0 && v->id < g->nv ? g->def[v->id] : NULL;
    JWRange t, a, b;
    if (!d || depth > 8 || !jw_type(v->type, &t) || d->wrap != IR_WRAP_CHECK || d->unchecked) return false;
    if (d->op == IR_CAST) { if (d->n_operands < 1 || !jg_wide_range(g, d->operands[0], &a, depth + 1)) return false; *r = a; }
    else if (d->op == IR_ADD || d->op == IR_SUB || d->op == IR_MUL || d->op == IR_NEG) {
        if (d->n_operands < (d->op == IR_NEG ? 1 : 2) || !jg_wide_range(g, d->operands[0], &a, depth + 1) ||
            (d->op != IR_NEG && !jg_wide_range(g, d->operands[1], &b, depth + 1)) || !jw_corners(d->op, &a, &b, r)) return false;
    } else return false;
    if (jw_cmp(r->lo, t.lo) < 0) r->lo = t.lo;                  // it traps outside its type
    if (jw_cmp(r->hi, t.hi) > 0) r->hi = t.hi;
    return jw_cmp(r->lo, r->hi) <= 0;
}
// A checked + - * or unary - with a wide result, or a checked CAST into a wide type: owed exactly
// where static ranges decide it, fail closed elsewhere (R1). The operands' corners inside the type
// owe nothing (u64 * u64 in a u128 never leaves it); corners past it, or an operand whose range is
// unknown, an outside. A cast from at most 64 bits into a wide type can leave it only below (a
// negative value into an unsigned type): `narrow.lo` against 0, a VC like any other.
static bool jg_wide_owe(JG *g, JObls *L, IrInstr *i, int32_t blk, int32_t idx) {
    JWRange t, a, b, r;
    if (!jw_type(i->result->type, &t)) return jg_outside(g, L, i, blk, idx, "narrow.lo", "a wide integer of more than 128 bits");
    if (i->op == IR_CAST) {
        IrValue *o = i->operands[0];
        if (!jg_is_wide(o->type) && o->type->kind == IRT_INT && !i->result->type->is_signed && o->type->is_signed) {
            JRange s;
            if (jg_static_range(g, o, &s, 0) && s.lo >= 0) return true;
            JNarrowArg lo = { 0, false, o };
            return jg_goal(g, L, i, blk, idx, -1, "narrow.lo", 0, jgk_narrow, &lo);
        }
        if (!jg_is_wide(o->type) && jg_is_int(o->type)) return true;   // [-2^63, 2^64 - 1] fits 65 bits
        if (!jg_wide_range(g, o, &r, 0)) return jg_outside(g, L, i, blk, idx, "narrow.lo", "a cast of a wide integer whose range the generator does not know");
    } else {
        if (i->n_operands < (i->op == IR_NEG ? 1 : 2) || !jg_wide_range(g, i->operands[0], &a, 0) ||
            (i->op != IR_NEG && !jg_wide_range(g, i->operands[1], &b, 0)))
            return jg_outside(g, L, i, blk, idx, "narrow.lo", "wide arithmetic over an operand whose range the generator does not know");
        if (!jw_corners(i->op, &a, &b, &r)) return jg_outside(g, L, i, blk, idx, "narrow.lo", "wide arithmetic whose corners pass 2^128");
    }
    if (jw_inside(&r, &t)) return true;
    return jg_outside(g, L, i, blk, idx, jw_cmp(r.lo, t.lo) < 0 ? "narrow.lo" : "narrow.hi", "a wide value whose static range may leave its type");
}
// What a value's type says of it where it lands. A CONSTANT's says its width alone: the 200 of `n < 200` has n's type,
// `u8 < 200`, and is no value of it.
static bool jg_src_range(JG *g, const IrValue *v, JRange *r) {
    const IrInstr *d = v->id >= 0 && v->id < g->nv ? g->def[v->id] : NULL;
    if (!jg_range(v->type, r)) return false;
    if (d && d->op == IR_CONST && v->type->kind == IRT_INT) { r->lo = jg_width_lo(v->type); r->hi = jg_width_hi(v->type); r->has_ne = false; }
    return true;
}
// P2.3's LANDING: value v meets a slot of integer type `dt` (a store, a struct field, a sum
// payload, a call argument, the result), owed as the interpreter checks it (ii_land,
// ii_land_refined) and VRA proves it (vra_check_narrow): the slot's range, refinement included,
// on each side the value's type may pass (`narrow.lo`, `narrow.hi`), and the value it excludes
// (`narrow.ne`). Inside `unsafe` too: a narrowing there that wraps is a modular CAST before the
// landing (I.69), which then owes nothing, and a refined slot's never wraps (I.60). `ord` tells a
// call's arguments and a struct's fields apart.
// The obligation is what licenses an exact landing's fact (jg_lands_exact): a program that reaches
// past it has the value in range.
static bool jg_land(JG *g, JObls *L, IrInstr *at, int32_t blk, int32_t idx, IrValue *v, const IrType *dt, int ord) {
    if (!v || !jg_is_int(v->type) || !jg_is_int(dt)) return true;   // a bool is 0 or 1, in either place
    if (jg_is_wide(v->type) || jg_is_wide(dt))                // src/ir/wide.h lands none: fail closed
        return jg_outside_n(g, L, at, blk, idx, "narrow.lo", "a wide integer meets a slot", ord);
    JRange vr, dr;
    if (!jg_src_range(g, v, &vr) || !jg_range(dt, &dr)) return true;
    if (vr.lo < dr.lo) {
        JNarrowArg a = { dr.lo, false, v };
        if (!jg_goal(g, L, at, blk, idx, -1, "narrow.lo", ord, jgk_narrow, &a)) return false;
    }
    if (vr.hi > dr.hi) {
        JNarrowArg a = { dr.hi, true, v };
        if (!jg_goal(g, L, at, blk, idx, -1, "narrow.hi", ord, jgk_narrow, &a)) return false;
    }
    if (dr.has_ne && !(vr.has_ne && vr.ne == dr.ne) && vr.lo <= dr.ne && dr.ne <= vr.hi) {
        JNeArg a = { dr.ne, v };
        if (!jg_goal(g, L, at, blk, idx, -1, "narrow.ne", ord, jgk_ne, &a)) return false;
    }
    return true;
}

// An ASSERT's condition as a goal (P2.6): a comparison read as jb_cmp reads a fact (an equality is
// two VCs, `half` 0 and 1), or any other condition `!= 0`. `ic` NULL: the latter.
typedef struct { IrInstr *ic; IrValue *v; int half; } JAssertArg;
static bool jgk_assert(JB *B, IrInstr *at, void *arg, JCons *goal) {
    (void)at; JAssertArg *a = arg; JLT t[2];
    if (!a->ic) { t[0].var = jb_val(B, a->v); t[0].c = 1; return jb_cons(B, t, 1, J_NE, 0, goal); }
    t[0].var = jb_val(B, a->ic->operands[0]); t[1].var = jb_val(B, a->ic->operands[1]);
    switch (a->ic->aux.cmp) {
        case IR_CMP_SLT: case IR_CMP_ULT: t[0].c = 1;  t[1].c = -1; return jb_cons(B, t, 2, J_LE, -1, goal);
        case IR_CMP_SLE: case IR_CMP_ULE: t[0].c = 1;  t[1].c = -1; return jb_cons(B, t, 2, J_LE, 0, goal);
        case IR_CMP_SGT: case IR_CMP_UGT: t[0].c = -1; t[1].c = 1;  return jb_cons(B, t, 2, J_LE, -1, goal);
        case IR_CMP_SGE: case IR_CMP_UGE: t[0].c = -1; t[1].c = 1;  return jb_cons(B, t, 2, J_LE, 0, goal);
        case IR_CMP_EQ: t[0].c = a->half ? -1 : 1; t[1].c = -t[0].c; return jb_cons(B, t, 2, J_LE, 0, goal);
        default:        t[0].c = 1; t[1].c = -1; return jb_cons(B, t, 2, J_NE, 0, goal);
    }
}
// Can an ASSERT's comparison be a goal? Integers, and an unsigned comparison only of operands that
// are never negative (the interpreter compares as uint64), as jb_cmp states a fact: unsigned, or
// signed with a static range >= 0 (a constant's value; `pos + 1` over a u32 pos is in [1, 2^32]).
// One value compared with itself leaves the empty sum: `0 <= 0` for `m <= m`, `0 != 0` for `z != z`.
static bool jg_assert_cmp(JG *g, IrInstr *ic) {
    if (!ic || ic->op != IR_ICMP || ic->n_operands < 2) return false;
    if (!jg_cmp_operands(ic)) return false;
    IrCmp c = ic->aux.cmp;
    if (c == IR_CMP_ULT || c == IR_CMP_ULE || c == IR_CMP_UGT || c == IR_CMP_UGE)
        for (int k = 0; k < 2; k++) {
            IrValue *o = ic->operands[k];
            JRange r;
            if (o->type->kind == IRT_BOOL || !o->type->is_signed) continue;
            if (!jg_static_range(g, o, &r, 0) || r.lo < 0) return false;
        }
    return true;
}

// The length an ELEM_PTR's base is indexed against (VRA's rules): a local array's, an array
// value's, a pointer to a vector's, a slice's (through SLICE_DATA); neither when it is not known.
static void jg_bound_arg(JG *g, IrInstr *i, JBoundArg *a) {
    IrValue *base = i->operands[0];
    IrInstr *bd = base && base->id >= 0 && base->id < g->nv ? g->def[base->id] : NULL;
    a->w = i->aux.elem_width > 0 ? i->aux.elem_width : 1; a->clen = -1; a->slice = NULL;
    if (bd && bd->op == IR_ALLOCA && bd->aux.alloca_ty &&
        (bd->aux.alloca_ty->kind == IRT_ARRAY || bd->aux.alloca_ty->kind == IRT_VECTOR))
        a->clen = bd->aux.alloca_ty->array_len;
    else if (base->type && (base->type->kind == IRT_ARRAY || base->type->kind == IRT_VECTOR))
        a->clen = base->type->array_len;
    else if (base->type && base->type->kind == IRT_PTR && base->type->elem && base->type->elem->kind == IRT_VECTOR)
        a->clen = base->type->elem->array_len;
    else if (bd && bd->op == IR_SLICE_DATA && bd->n_operands >= 1) a->slice = bd->operands[0];
}
// A slice the lowering builds over an object it made with that length (lower.h's other four
// MAKE_SLICE sites): a string literal (its bytes and the NUL), a local array or a module constant
// table (n a constant within it), a dynamic local of exactly n elements (`var a u8[n]`). Read from
// the IR, not trusted: any other shape is `outside`.
static bool jg_slice_whole(JG *g, IrInstr *ms) {
    IrValue *dv = ms->operands[0], *nv = ms->operands[1];
    IrInstr *d = dv && dv->id >= 0 && dv->id < g->nv ? g->def[dv->id] : NULL;
    IrInstr *nd = nv && nv->id >= 0 && nv->id < g->nv ? g->def[nv->id] : NULL;
    if (!d) return false;
    bool kn = nd && nd->op == IR_CONST && jg_const(nd) >= 0;
    if (d->op == IR_STR_CONST) return kn && jg_const(nd) <= (__int128)d->aux.str.len + 1;
    if (d->op != IR_ALLOCA) return false;
    if (d->data) return kn && jg_const(nd) <= d->data->n;
    if (d->n_operands == 0 && d->aux.alloca_ty && d->aux.alloca_ty->kind == IRT_ARRAY)
        return kn && jg_const(nd) <= d->aux.alloca_ty->array_len;
    return d->n_operands == 1 && d->operands[0] == nv;
}

// What a checked division's RESULT owes, on the interpreter's semantics: it computes x / y
// (truncating) and x % y (the sign of x) exactly, then lands the result in its type (ii_settle).
// - The dividend in the result's range (`divovf` 1 and 2, owed only where the types do not nest:
//   `100 /% x` with an i64 literal and a u64 result, I.56). With it, a remainder lies between 0
//   and x, and |q| <= |x|, so the result lands, but for the quotient's sign:
// - -MIN does not land: x = MIN of a signed result and y = -1 (`divovf` 0, the dividend at MIN
//   the premise; I.198's i32 / i32 at i32 included, while a `/` widened by a bit cannot fail
//   here and its narrowing does). Owed wherever x may reach that MIN, as VRA states it
//   (vra_check_div), an unsigned divisor's type range implying it;
// - a negative divisor makes a negative quotient, which an unsigned result cannot hold: where the
//   divisor's type has negative values, `divovf` 3 owes it non-negative (`(lo + hi) / 2`, the
//   literal 2 an i64);
// - and C traps on MIN % -1 where the operands' C type is their type (32 or 64 bits,
//   storage-exact), which the interpreter checks by itself (I.185): `divovf` 0 again.
typedef struct { bool lo, hi, min, ypos; __int128 rlo, rhi, mval; } JDivOwe;
static bool jg_div_result(const IrInstr *i, JDivOwe *d) {
    const IrType *xt = i->operands[0]->type, *yt = i->operands[1]->type;
    const IrType *rt = i->result ? i->result->type : NULL;
    if (!rt || rt->kind != IRT_INT || rt->bits < 1 || rt->bits > 64 || jg_is_wide(xt) || jg_is_wide(yt)) return false;
    __int128 xlo = jg_width_lo(xt), xhi = jg_width_hi(xt), ylo = jg_width_lo(yt);
    d->rlo = jg_width_lo(rt); d->rhi = jg_width_hi(rt);
    d->lo = xlo < d->rlo; d->hi = xhi > d->rhi; d->min = false; d->ypos = false; d->mval = 0;
    if (i->op == IR_SDIV || i->op == IR_UDIV) {
        d->ypos = d->rlo == 0 && ylo < 0;
        if (d->rlo < 0 && xlo <= d->rlo) { d->min = true; d->mval = d->rlo; }
    } else if (xt->is_signed && xt->bits >= 32 && xt->bits == ir_int_storage_bits(xt->bits)) {
        d->min = true; d->mval = xlo;
    }
    return true;
}

// A result's type is stated of it (jb_type), its refinement and the value it excludes too, so something must owe
// them: the landing a load, a payload or a call's result comes from (jg_land), a checked cast's own obligations
// (IR_CAST, below); a constant's is not stated (jg_src_range). A checked + - * or << owes its type's range, the refinement with it,
// but no excluded value; a quotient, a remainder, a right shift, a bitwise operation and every other mode owe the
// width at most. Lowering gives none of those such a type (it computes in the base type and converts): outside.
static bool jg_result_owed(const IrInstr *i) {
    const IrType *t = i->result ? i->result->type : NULL;
    if (!t || t->kind != IRT_INT || (!t->has_refine && !t->has_ne)) return true;
    if (i->op == IR_CONST || i->op == IR_LOAD || i->op == IR_SUM_PAYLOAD || i->op == IR_CALL) return true;
    if (i->wrap != IR_WRAP_CHECK) return false;
    if (i->op == IR_CAST) return true;
    return !t->has_ne && !i->unchecked && (i->op == IR_ADD || i->op == IR_SUB || i->op == IR_MUL || i->op == IR_NEG || i->op == IR_SHL);
}
static bool jg_obligations(JG *g, JObls *L) {
    for (int32_t r = 0; r < g->nrpo; r++) {
        IrBlock *b = g->blk[g->rpo[r]];
        // a subslice's start pointer is checked by its MAKE_SLICE, as VRA does (subslice_gep)
        int32_t k = 0;
        for (IrInstr *i = b->instrs; i; i = i->next, k++) {
            if (!jg_result_owed(i) && !jg_outside_n(g, L, i, b->id, k, "narrow.ne", "a result whose type states more than its width, which nothing owes", 9)) return false;
            switch (i->op) {
                case IR_ELEM_PTR: {
                    if (i->unchecked || i->n_operands < 2 || !i->result) break;
                    bool sub = false;
                    for (IrInstr *j = i->next; j && !sub; j = j->next)
                        if (j->op == IR_MAKE_SLICE && j->n_operands >= 1 && j->operands[0] == i->result) sub = true;
                    if (sub) break;
                    JBoundArg a; jg_bound_arg(g, i, &a);
                    // a sentinel slice's address that is only READ may name its one past the end,
                    // the 0 that follows the last element (PE.16): i + w - 1 <= len
                    if (a.slice && a.w >= 1 && jg_sentinel_elem(g, i->result) && jg_read_only(g, i->result)) a.w -= 1;
                    if (!jg_is_int(i->operands[1]->type)) { if (!jg_outside(g, L, i, b->id, k, "bounds.lo", "an index that is not an integer")) return false; break; }
                    if (!jg_goal(g, L, i, b->id, k, -1, "bounds.lo", 0, jgk_bounds_lo, NULL)) return false;
                    if (a.clen < 0 && !a.slice) { if (!jg_outside(g, L, i, b->id, k, "bounds.hi", "no length is known for the base (a shape or a shared-term cancellation)")) return false; break; }
                    if (!jg_goal(g, L, i, b->id, k, -1, "bounds.hi", 0, jgk_bounds_hi, &a)) return false;
                    break;
                }
                case IR_MAKE_SLICE: {
                    // P2.4. `objsize` at every one, `unsafe` included: every reader of a slice's
                    // length is given len <= MAX_LEN(T) (jb_state), so it is never waived (D1 A3).
                    // Then pointer validity, waived in `unsafe` (spec 18): a subslice's start and
                    // length, both here, where VRA checks the pair (vra_check_subslice; the
                    // interpreter checks the start at the ELEM_PTR, whose operand reaches this
                    // point unchanged); any other data must be an object made with the slice's
                    // length (jg_slice_whole).
                    if (i->n_operands < 2 || !i->result) break;
                    IrValue *n = i->operands[1];
                    if (!jg_is_int(n->type)) { if (!jg_outside(g, L, i, b->id, k, "objsize", "a slice length that is not an integer")) return false; break; }
                    if (!jg_goal(g, L, i, b->id, k, -1, "objsize", 0, jgk_objsize, NULL)) return false;
                    if (i->unchecked) break;
                    if (n->type->is_signed && !jg_goal(g, L, i, b->id, k, -1, "bounds.lo", 1, jgk_slice_n, NULL)) return false;
                    IrValue *dv = i->operands[0];
                    IrInstr *ep = dv && dv->id >= 0 && dv->id < g->nv ? g->def[dv->id] : NULL;
                    if (!ep || ep->op != IR_ELEM_PTR || ep->n_operands < 2) {
                        if (!jg_slice_whole(g, i) && !jg_outside(g, L, i, b->id, k, "bounds.hi", "a slice over data whose length the generator does not know")) return false;
                        break;
                    }
                    if (!jg_is_int(ep->operands[1]->type)) { if (!jg_outside(g, L, i, b->id, k, "bounds.lo", "a subslice start that is not an integer")) return false; break; }
                    JSliceArg sa; sa.lo = ep->operands[1]; sa.n = n; jg_bound_arg(g, ep, &sa.a);
                    if (!jg_goal(g, L, i, b->id, k, -1, "bounds.lo", 0, jgk_slice_lo, &sa)) return false;
                    if (sa.a.clen < 0 && !sa.a.slice) { if (!jg_outside(g, L, i, b->id, k, "bounds.hi", "no length is known for the subslice's base")) return false; break; }
                    if (!jg_goal(g, L, i, b->id, k, -1, "bounds.hi", 0, jgk_slice_hi, &sa)) return false;
                    break;
                }
                case IR_SDIV: case IR_UDIV: case IR_SREM: case IR_UREM: {
                    if (i->unchecked || i->n_operands < 2) break;
                    // a VECTOR divided lane by lane (spec 07): a scalar divisor is owed non-zero
                    // as a scalar's is, one given per lane lane by lane where it is built here
                    // from scalars and is otherwise outside (jg_lanes_owe), and lanes wrap, so no
                    // result is owed
                    const IrType *dvt = i->operands[0]->type;
                    if (dvt && dvt->kind == IRT_VECTOR) {
                        if (!dvt->elem || dvt->elem->kind != IRT_INT) break;
                        if (!jg_is_int(i->operands[1]->type)) { if (!jg_lanes_owe(g, L, i, b->id, k, false)) return false; break; }
                        if (!jg_goal(g, L, i, b->id, k, -1, "divzero", 0, jgk_divzero, NULL)) return false;
                        break;
                    }
                    if (jg_is_zint(i->operands[0]->type) && jg_is_zint(i->operands[1]->type)) {
                        // a ZINT quotient (a contract's, R6): the divisor is owed nonzero; it is
                        // exact, so nothing else is
                        if (!jg_goal(g, L, i, b->id, k, -1, "divzero", 0, jgk_divzero, NULL)) return false;
                        break;
                    }
                    if (!jg_is_int(i->operands[0]->type) || !jg_is_int(i->operands[1]->type)) break;
                    if (!jg_goal(g, L, i, b->id, k, -1, "divzero", 0, jgk_divzero, NULL)) return false;
                    JDivOwe dw;
                    if (i->wrap != IR_WRAP_CHECK) {                  // `/%` and `/|` define the result...
                        // ...but not MIN % -1, on which C traps in any mode (I.185; gg1: lowering makes none)
                        if (i->op != IR_SREM && i->op != IR_UREM) break;
                        if (!jg_div_result(i, &dw)) { if (!jg_outside(g, L, i, b->id, k, "divovf", "a wrapping remainder whose result or operands are not integers of at most 64 bits")) return false; break; }
                        if (dw.min && !jg_goal(g, L, i, b->id, k, -1, "divovf", 0, jgk_divovf, &dw.mval)) return false;
                        break;
                    }
                    if (!jg_div_result(i, &dw)) { if (!jg_outside(g, L, i, b->id, k, "divovf", "a division whose result or operands are not integers of at most 64 bits")) return false; break; }
                    if (dw.min && !jg_goal(g, L, i, b->id, k, -1, "divovf", 0, jgk_divovf, &dw.mval)) return false;
                    JNarrowArg dl = { dw.rlo, false, i->operands[0] }, dh = { dw.rhi, true, i->operands[0] };
                    if (dw.lo && !jg_goal(g, L, i, b->id, k, -1, "divovf", 1, jgk_narrow, &dl)) return false;
                    if (dw.hi && !jg_goal(g, L, i, b->id, k, -1, "divovf", 2, jgk_narrow, &dh)) return false;
                    JNarrowArg dy = { 0, false, i->operands[1] };
                    if (dw.ypos && !jg_goal(g, L, i, b->id, k, -1, "divovf", 3, jgk_narrow, &dy)) return false;
                    break;
                }
                case IR_ADD: case IR_SUB: case IR_MUL: case IR_NEG: {
                    if (i->wrap != IR_WRAP_CHECK || i->unchecked || !i->result || !jg_is_int(i->result->type)) break;
                    if (jg_is_wide(i->result->type)) { if (!jg_wide_owe(g, L, i, b->id, k)) return false; break; }
                    JRange rr;
                    if (!jg_range(i->result->type, &rr)) break;
                    if (i->op == IR_MUL) {
                        __int128 kc;                           // as jb states the product: one constant factor
                        bool c0 = jg_const_of(g, i->operands[0], &kc), c1 = jg_const_of(g, i->operands[1], &kc);
                        // two variables: owed where the corners of their static ranges lie in the type
                        // (its narrowing then follows from them), or where a relational fact may bound
                        // it (jg_mul_rel, s29: a square compared to a constant, a quotient bound), else
                        // outside
                        JRange h; __int128 bx[JMC_BOX][4];
                        if (!c0 && !c1 && (!jg_mul_hull(g, i, &h) || h.lo < rr.lo || h.hi > rr.hi) && !jg_mul_rel(g, i) && !jg_mc_boxes(g, i, &rr, bx)) {
                            if (!jg_outside(g, L, i, b->id, k, "narrow.lo", "atom.mul: a product of two variables whose corners leave its type")) return false;
                            break;
                        }
                    }
                    JNarrowArg lo = { rr.lo, false, i->result }, hi = { rr.hi, true, i->result };
                    if (!jg_goal(g, L, i, b->id, k, i->result->id, "narrow.lo", 0, jgk_narrow, &lo)) return false;
                    if (!jg_goal(g, L, i, b->id, k, i->result->id, "narrow.hi", 0, jgk_narrow, &hi)) return false;
                    break;
                }
                case IR_CAST: {
                    if (i->wrap != IR_WRAP_CHECK || i->n_operands < 1 || !i->result) break;
                    // into an integer only: a cast to bool is `x != 0` and owes nothing (§3)
                    if (!i->result->type || i->result->type->kind != IRT_INT) break;
                    JRange rr;
                    if (!jg_is_int(i->operands[0]->type)) {               // a float: its integral part fits
                        // waived where flagged (`as?` from a float, its two tests the proof; `unsafe`);
                        // an integer cast's flag waives nothing (I.69)
                        if (!jg_range(i->result->type, &rr)) break;
                        // Neither the two tests nor `jgk_f2i` speaks of an excluded value, and an address has no
                        // range at all: a target that states more than its width is outside, flagged or not.
                        bool fl = i->operands[0]->type && i->operands[0]->type->kind == IRT_FLOAT;
                        if (rr.has_ne || ((i->unchecked || !fl) && i->result->type->has_refine)) {
                            if (!jg_outside(g, L, i, b->id, k, "narrow.ne", fl ? "a float converted to a refined integer type" : "an address read as a refined integer type")) return false;
                            break;
                        }
                        if (i->unchecked || !fl) break;
                        JNarrowArg flo = { rr.lo, false, i->operands[0] }, fhi = { rr.hi, true, i->operands[0] };
                        if (!jg_goal(g, L, i, b->id, k, -1, "narrow.lo", 0, jgk_f2i, &flo)) return false;
                        if (!jg_goal(g, L, i, b->id, k, -1, "narrow.hi", 0, jgk_f2i, &fhi)) return false;
                        break;
                    }
                    if (jg_is_wide(i->result->type)) { if (!jg_wide_owe(g, L, i, b->id, k)) return false; break; }
                    if (!jg_range(i->result->type, &rr)) break;
                    JNarrowArg lo = { rr.lo, false, i->operands[0] }, hi = { rr.hi, true, i->operands[0] };
                    if (!jg_goal(g, L, i, b->id, k, -1, "narrow.lo", 0, jgk_narrow, &lo)) return false;
                    if (!jg_goal(g, L, i, b->id, k, -1, "narrow.hi", 0, jgk_narrow, &hi)) return false;
                    // ...and the value the target EXCLUDES, as a landing owes it (jg_land). It was owed nowhere, and the
                    // result's type states it: `100 /% (x as NonZero)` was proved for every x.
                    JRange vr;
                    if (rr.has_ne && !(jg_src_range(g, i->operands[0], &vr) && ((vr.has_ne && vr.ne == rr.ne) || rr.ne < vr.lo || rr.ne > vr.hi))) {
                        JNeArg ne = { rr.ne, i->operands[0] };
                        if (!jg_goal(g, L, i, b->id, k, -1, "narrow.ne", 0, jgk_ne, &ne)) return false;
                    }
                    break;
                }
                case IR_SHL: case IR_LSHR: case IR_ASHR: {
                    if (i->unchecked || i->n_operands < 2 || !i->result || !i->result->type) break;
                    // a VECTOR's amount is owed as a scalar's (spec 07: a scalar provably in
                    // [0, w-1] for w-bit lanes, E086; the C shifts lane by lane, I.202); one given
                    // per lane lane by lane where it is built here from scalars, and otherwise is
                    // outside (jg_lanes_owe), as VRA decides it. Lanes wrap: no narrowing is owed
                    const IrType *vt = i->result->type;
                    if (vt->kind == IRT_VECTOR) {
                        if (!vt->elem || vt->elem->kind != IRT_INT) break;
                        if (!jg_is_int(i->operands[1]->type)) { if (!jg_lanes_owe(g, L, i, b->id, k, true)) return false; break; }
                        JNarrowArg vlo = { 0, false, i->operands[1] }, vhi = { vt->elem->bits - 1, true, i->operands[1] };
                        if (!jg_goal(g, L, i, b->id, k, -1, "shift", 0, jgk_narrow, &vlo)) return false;
                        if (!jg_goal(g, L, i, b->id, k, -1, "shift", 1, jgk_narrow, &vhi)) return false;
                        break;
                    }
                    // gg1: a bool shifted, or a shift read as a bool, owes its amount too, and an LSHR its
                    // operand's sign (of a negative one it has no value, interp.h); lowering makes none
                    if ((vt->kind != IRT_INT && vt->kind != IRT_BOOL) || !jg_is_int(i->operands[1]->type)) break;
                    const IrType *st = i->operands[0]->type;
                    int w = st && st->kind == IRT_INT ? st->bits : st && st->kind == IRT_BOOL ? 1 : 64;
                    if (i->op == IR_LSHR && st && st->kind == IRT_INT && st->is_signed) {
                        JNarrowArg sg = { 0, false, i->operands[0] };
                        if (!jg_goal(g, L, i, b->id, k, -1, "shift", 2, jgk_narrow, &sg)) return false;
                    }
                    JNarrowArg lo = { 0, false, i->operands[1] }, hi = { w - 1, true, i->operands[1] };
                    if (!jg_goal(g, L, i, b->id, k, -1, "shift", 0, jgk_narrow, &lo)) return false;
                    if (!jg_goal(g, L, i, b->id, k, -1, "shift", 1, jgk_narrow, &hi)) return false;
                    // gg1: a right shift is between its operand and 0 or -1: in a type that does not hold
                    // the operand's, the operand is owed in it, as a bitwise one's is (bt1, below)
                    JRange zr, xr;
                    if (i->op != IR_SHL && i->wrap == IR_WRAP_CHECK && st && jg_width_range(vt, &zr) && jg_width_range(st, &xr) && !jr_in(&xr, &zr)) {
                        JNarrowArg xlo = { zr.lo, false, i->operands[0] }, xhi = { zr.hi, true, i->operands[0] };
                        if (!jg_goal(g, L, i, b->id, k, -1, "narrow.lo", 1, jgk_narrow, &xlo)) return false;
                        if (!jg_goal(g, L, i, b->id, k, -1, "narrow.hi", 1, jgk_narrow, &xhi)) return false;
                    }
                    // SHL under CHECK may not lose a bit: its result settles into its type (ii_settle)
                    if (i->op == IR_SHL && i->wrap == IR_WRAP_CHECK) {
                        JRange rr;
                        if (!jg_range(i->result->type, &rr)) break;
                        JNarrowArg nlo = { rr.lo, false, i->result }, nhi = { rr.hi, true, i->result };
                        if (!jg_goal(g, L, i, b->id, k, i->result->id, "narrow.lo", 0, jgk_narrow, &nlo)) return false;
                        if (!jg_goal(g, L, i, b->id, k, i->result->id, "narrow.hi", 0, jgk_narrow, &nhi)) return false;
                    }
                    break;
                }
                // bt1: a BITWISE result settles into its type (ii_settle): of 64 bits, or unsigned and
                // stored at its own width, it is the pattern whatever the operands; in any other type it
                // must fit, which it does where the type holds both operands (jr_bit). Owed of each
                // operand whose own type is not inside it: `x | y` typed i33 with y i64 was accepted
                // with nothing owed, and its C kept all of y
                case IR_AND: case IR_OR: case IR_XOR: {
                    const IrType *vt = i->result ? i->result->type : NULL;
                    JRange tr, xr;
                    if (i->unchecked || i->n_operands < 2 || !vt || vt->kind != IRT_INT || !jg_width_range(vt, &tr)) break;
                    if (vt->bits == 64 || (!vt->is_signed && (vt->bits == 8 || vt->bits == 16 || vt->bits == 32))) break;
                    for (int q = 0; q < 2; q++) {
                        if (!jg_is_int(i->operands[q]->type) || (jg_width_range(i->operands[q]->type, &xr) && jr_in(&xr, &tr))) continue;
                        JNarrowArg lo = { tr.lo, false, i->operands[q] }, hi = { tr.hi, true, i->operands[q] };
                        if (!jg_goal(g, L, i, b->id, k, -1, "narrow.lo", q, jgk_narrow, &lo)) return false;
                        if (!jg_goal(g, L, i, b->id, k, -1, "narrow.hi", q, jgk_narrow, &hi)) return false;
                    }
                    break;
                }
                case IR_CTZ: case IR_CLZ: {
                    // of 0 they fail (interp.h:710, "proven nonzero"): an obligation, not a range. In `unsafe`
                    // too: it is not among what a block waives (spec 18), and `@clz(0)` was 7 at -O0, 1 at -O2
                    if (i->n_operands < 1 || !i->operands[0]->type ||
                        (i->operands[0]->type->kind != IRT_INT && i->operands[0]->type->kind != IRT_BOOL)) break;
                    if (!jg_goal(g, L, i, b->id, k, -1, "nonzero", 0, jgk_nonzero, NULL)) return false;
                    break;
                }
                // an ASSERT (P2.6: a precondition or a user `assert`, code 0; a return refinement,
                // 86; a sized slice, 87; a struct invariant, 121; a refused call, 135 and 137): its
                // condition, owed here, `unsafe` or not (interp.h checks every one). Its kind names
                // the code: `assert.86`. A comparison is read as a fact is; anything else is owed
                // `!= 0` (a comparison that cannot be a goal included: its result has no fact, so
                // the VC is never implied)
                case IR_ASSERT: {
                    if (i->n_operands < 1 || !i->operands[0]) break;
                    char kn[32]; snprintf(kn, sizeof kn, "assert.%lld", (long long)i->aux.imm);
                    char *ks = JG_NEW(g, char, strlen(kn) + 1);
                    if (!ks) return jg_fail(g, "out of memory");
                    strcpy(ks, kn);
                    IrValue *cv = i->operands[0];
                    IrInstr *ic = cv->id >= 0 && cv->id < g->nv ? g->def[cv->id] : NULL;
                    JAssertArg a = { jg_assert_cmp(g, ic) ? ic : NULL, cv, 0 };
                    if (!jg_goal(g, L, i, b->id, k, -1, ks, 0, jgk_assert, &a)) return false;
                    if (a.ic && a.ic->aux.cmp == IR_CMP_EQ) {
                        a.half = 1;
                        if (!jg_goal(g, L, i, b->id, k, -1, ks, 1, jgk_assert, &a)) return false;
                    }
                    break;
                }
                // the LANDINGS (P2.3), where the interpreter lands each value (ii_land)
                case IR_STORE: {                                     // into the address's pointee
                    const IrType *pt = i->n_operands >= 2 ? i->operands[0]->type : NULL;
                    if (pt && pt->kind == IRT_PTR && !jg_land(g, L, i, b->id, k, i->operands[1], pt->elem, 0)) return false;
                    break;
                }
                case IR_STRUCT_NEW: {                                // each field into its type
                    const IrType *rt = i->result ? i->result->type : NULL;
                    for (int f = 0; rt && rt->kind == IRT_STRUCT && f < i->n_operands && f < rt->n_fields; f++)
                        if (!jg_land(g, L, i, b->id, k, i->operands[f], rt->fields[f], f)) return false;
                    break;
                }
                case IR_SUM_NEW: {                                   // each payload field into its type
                    const IrType *rt = i->result ? i->result->type : NULL;
                    int vk = i->aux.sum.variant;
                    const IrType *pl = rt && rt->kind == IRT_SUM && vk >= 0 && vk < rt->n_fields ? rt->fields[vk] : NULL;
                    for (int f = 0; pl && f < i->n_operands; f++) {
                        const IrType *ft = pl->kind == IRT_STRUCT ? (f < pl->n_fields ? pl->fields[f] : NULL) : (f == 0 ? pl : NULL);
                        if (!jg_land(g, L, i, b->id, k, i->operands[f], ft, f)) return false;
                    }
                    break;
                }
                case IR_CALL: {
                    // each argument into its parameter: a direct callee's (none for a builtin,
                    // which the interpreter lands nowhere); an indirect call's, the POINTER type's
                    // (VRA's, I.188), which states at least what the function it holds assumes
                    // (I.187), where the interpreter lands into that function's own
                    if (i->aux.callee) {
                        IrFunc *h = jg_callee(g, i);
                        int a = 0;
                        for (IrParam *pp = h ? h->params : NULL; pp && a < i->n_operands; pp = pp->next, a++)
                            if (pp->value && !jg_land(g, L, i, b->id, k, i->operands[a], pp->value->type, a)) return false;
                    } else if (i->n_operands >= 1 && i->operands[0]->type) {
                        const IrType *ft = i->operands[0]->type;
                        if (ft->kind == IRT_PTR && ft->elem) ft = ft->elem;
                        for (int a = 1; ft->kind == IRT_FUNC && a < i->n_operands && a - 1 < ft->n_fields; a++)
                            if (!jg_land(g, L, i, b->id, k, i->operands[a], ft->fields[a - 1], a - 1)) return false;
                    }
                    break;
                }
                default: break;
            }
        }
        // the RETURN's landing, at the block's end: the value returned into the result type, the
        // `return` itself waived or not (interp.h's RET)
        if (b->term.kind == IR_TERM_RET && b->term.cond &&
            !jg_land(g, L, NULL, b->id, k, b->term.cond, g->f->ret_type, 0)) return false;
    }
    return true;
}

// ── claims (P3.5: the hull row, and `inv` at a header) ─────────────────────────────────────────
// A FORWARD join: two or more predecessors, every reachable one earlier in the RPO. No retreating
// edge enters it, so it heads no loop (a header's back edge comes from later in the RPO), and it
// is not the entry, which is entered with no edge. Its every entry is an edge a claim is owed on.
static bool jg_forward_join(JG *g, int32_t b) {
    if (b < 0 || b >= g->nb || !g->blk[b] || g->rpoix[b] < 0 || g->npred[b] < 2) return false;
    for (IrEdge *e = g->blk[b]->preds; e; e = e->next)
        if (g->rpoix[e->block->id] >= g->rpoix[b]) return false;
    return true;
}
// A loop header, for the proposer's listing: a natural loop's head (a slot there is `head`).
static bool jg_loop_header(JG *g, int32_t b) {
    return b >= 0 && b < g->nb && g->blk[b] && g->rpoix[b] >= 0 && g->inloop[(size_t)b * (size_t)g->nb + (size_t)b];
}
// A claim's term at block b: an integer cell (its version at b), an integer parameter, or an
// integer value defined in a block that strictly dominates b; of kind JTERM_LEN, the same of a
// slice, its length.
static bool jg_term_kind(const IrType *t, uint8_t tk) {
    return tk == JTERM_LEN ? t && t->kind == IRT_SLICE : tk == JTERM_VALUE && jg_is_int(t);
}
static bool jg_term_ok(JG *g, int32_t b, int32_t key, uint8_t tk) {
    int32_t kc = jg_key_cell(g, key);
    if (kc >= 0) return jg_term_kind(g->cty[kc], tk);
    if (key < 0 || key >= g->nv) return false;
    IrValue *v = jg_value(g, key);
    if (!v || !jg_term_kind(v->type, tk)) return false;
    if (!g->def[key]) return true;                                // a parameter
    int32_t d = g->defblk[key];
    return d >= 0 && d != b && jg_dominates(g, d, b);
}
// An EACH term's array (JTERM_EACH): the address `key` of a fixed array of 1 to JELEM_MAXN elements,
// cells[k] element k's cell (an integer one) or -1 where it is no cell: an element without a cell
// carries no fact, so it has no instance. 0 where it is no such array, or none is a cell (refused).
static int32_t jg_each_cells(JG *g, int32_t key, int32_t *cells) {
    if (key < 0 || key >= g->nv || g->aroot[key] < 0) return 0;
    const IrType *t = jg_pointee(g, key);
    if (!t || t->kind != IRT_ARRAY || t->array_len < 1 || t->array_len > JELEM_MAXN) return 0;
    bool any = false;
    for (int32_t k = 0; k < (int32_t)t->array_len; k++) {
        char pth[256]; snprintf(pth, sizeof pth, "%s[%lld]", g->apath[key], (long long)k);
        int32_t c = -1;
        for (int32_t c2 = 0; c2 < g->ncells && c < 0; c2++)
            if (g->croot[c2] == g->aroot[key] && !strcmp(g->cpath[c2], pth)) c = c2;
        if (c >= 0 && !jg_is_int(g->cty[c])) return 0;
        cells[k] = c;
        if (c >= 0) any = true;
    }
    return any ? (int32_t)t->array_len : 0;
}
// Is a version the block makes afresh (a join's or a header's)?
static bool jg_made_at(JG *g, int32_t blk, int32_t cell) {
    int32_t jv = g->instate[(size_t)blk * (size_t)g->ncells + (size_t)cell];
    return jv >= 0 && (g->ver[jv].kind == JV_JOIN || g->ver[jv].kind == JV_HEAD) && g->ver[jv].blk == blk;
}
// A term's version: the block's (0), the loop's entry edge's (1), the trip's start's (2).
static int jg_tk_class(uint8_t tk) { return tk == JTERM_ENTRY ? 1 : tk == JTERM_HEAD ? 2 : tk == JTERM_POST ? 3 : tk == JTERM_PRE ? 4 : tk == JTERM_MOD ? 5 : tk == JTERM_GHOST ? 6 : 0; }
// Claims are untrusted input: one the generator cannot state AND owe is refused, never skipped.
// Its terms: one to `max`, no key twice (a sum names each term once), but a cell beside its ENTRY
// value (`x - entry(x)`: two terms, its version at the block and the one its loop was entered with).
// A return claim's terms are told apart by their part too (fld, s15): post(q.0) and post(q.1), or
// ret.0 and ret.1 of a returned struct, are two.
static bool jg_claim_shape(JG *g, const int32_t *key, const uint8_t *tk, const int16_t *fld, int32_t nt, int32_t max) {
    if (nt < 1 || nt > max) return jg_fail(g, "a claim of no terms, or of more than it may have");
    for (int32_t i = 0; i < nt; i++)
        for (int32_t j = i + 1; j < nt; j++) {
            if (tk[i] == JTERM_GHOST && tk[j] == JTERM_GHOST) continue;   // told apart by their index (jg_ghost_ok)
            bool part = fld && (key[i] == JKEY_RET || tk[i] == JTERM_POST || tk[i] == JTERM_PRE);
            if (key[i] == key[j] && jg_tk_class(tk[i]) == jg_tk_class(tk[j]) && (!part || fld[i] == fld[j]))
                return jg_fail(g, "a claim naming one term twice");
        }
    return true;
}
// A reference parameter's part, a frame summary's POST or PRE term (s15): the pointee itself (fld
// -1, an integer) or its field fld of a struct pointee, an integer or a slice (its length, s21),
// behind a checked pointer: a mutable one, or, for a PRE term, a read-only one too (s21).
static bool jg_var_part_ok(const IrParam *pp, int16_t fld, bool pre) {
    const IrType *pt = pp && pp->value ? pp->value->type : NULL;
    if (!pt || pt->kind != IRT_PTR || pt->is_raw || (!pt->ptr_mut && !pre) || !pt->elem) return false;
    if (fld < 0) return fld == -1 && pt->elem->kind == IRT_INT;
    const IrType *ft = pt->elem->kind == IRT_STRUCT && fld < pt->elem->n_fields ? pt->elem->fields[fld] : NULL;
    return ft && (ft->kind == IRT_INT || ft->kind == IRT_SLICE);
}
// A return claim of h: its terms, the returned value among them and any other an integer
// parameter of h, a slice parameter's length (s21), or a reference parameter's part (jg_var_part_ok);
// h returns an integer. Inside `unsafe` a return that wraps does so at a modular cast before it
// (I.69): the claim is about that cast's value, the one the caller receives. `about`: the claim
// must name the returned value or a POST term (a guard's `when` need not, s21).
static bool jg_ret_terms_ok(JG *g, const JClaim *c, const IrFunc *h, bool about) {
    const __int128 big = (__int128)1 << 66;
    // the returned value is an integer's (JTERM_VALUE), a returned slice's length (JTERM_LEN), or a
    // returned struct's integer field fld (JTERM_VALUE, s15); a frame summary may name none of them
    bool sret = h && h->ret_type && h->ret_type->kind == IRT_SLICE, tret = h && h->ret_type && h->ret_type->kind == IRT_STRUCT;
    bool hasret = false;
    for (int k = 0; k < c->nt && k < JCLAIM_MAXT; k++) hasret |= c->key[k] == JKEY_RET;
    if (!h || h->is_extern || (hasret && !jg_is_int(h->ret_type) && !sret && !tret)) return jg_fail(g, "a return claim on a function returning no integer");
    // lowered with a construct dropped, the IR is not the function: it could return anything
    if (h->incomplete) return jg_fail(g, "a return claim on a function lowered incompletely");
    if (!jg_claim_shape(g, c->key, c->tk, c->fld, c->nt, JCLAIM_MAXT)) return false;
    if (c->rhs > big || c->rhs < -big) return jg_fail(g, "a claim's bound out of range");
    for (int k = 0; k < c->nt; k++) {
        if (c->tk[k] == JTERM_MOD) return jg_fail(g, "a claim's MOD term (v1: a loop's ranking only)");
        if (c->key[k] != JKEY_RET) {
            if (c->tk[k] != JTERM_VALUE && c->tk[k] != JTERM_POST && c->tk[k] != JTERM_PRE && c->tk[k] != JTERM_LEN)
                return jg_fail(g, "a return claim's term of a kind it cannot name");
            continue;
        }
        if (c->tk[k] != (sret ? JTERM_LEN : JTERM_VALUE))
            return jg_fail(g, "a return claim's returned term not of its kind: an integer's value, a slice's length");
        if (tret && (c->fld[k] < 0 || c->fld[k] >= h->ret_type->n_fields || !jg_is_int(h->ret_type->fields[c->fld[k]])))
            return jg_fail(g, "a return claim's returned field is no integer field of the struct returned");
    }
    bool ret = false, post = false;
    for (int k = 0; k < c->nt; k++) {
        if (c->coef[k] == 0 || c->coef[k] > big || c->coef[k] < -big) return jg_fail(g, "a claim's coefficient out of range");
        if (c->key[k] == JKEY_RET) { ret = true; continue; }
        int pk = jg_param_at(h, c->key[k]);
        const IrParam *pp = h->params;
        for (int q = 0; q < pk && pp; q++) pp = pp->next;
        if (c->tk[k] == JTERM_POST || c->tk[k] == JTERM_PRE) {     // a frame summary's term (s15)
            if (pk < 0 || !jg_var_part_ok(pp, c->fld[k], c->tk[k] == JTERM_PRE))
                return jg_fail(g, "a return claim's POST or PRE term is no reference parameter's integer or slice part");
            post |= c->tk[k] == JTERM_POST;
            continue;
        }
        if (c->tk[k] == JTERM_LEN) {                                  // a slice parameter's length (s21)
            if (pk < 0 || !pp || !pp->value || !pp->value->type || pp->value->type->kind != IRT_SLICE)
                return jg_fail(g, "a return claim's length term is no slice parameter");
            continue;
        }
        if (pk < 0 || !pp || !pp->value || !jg_is_int(pp->value->type))
            return jg_fail(g, "a return claim's term is neither the returned value nor an integer parameter");
    }
    if (about && !ret && !post) return jg_fail(g, "a return claim not about the returned value");
    return true;
}
static bool jg_ret_claim_ok(JG *g, const JClaim *c, const IrFunc *h) { return jg_ret_terms_ok(g, c, h, true); }
// A guarded return claim as the return claim it guards, for the checks they share
static JClaim jg_guard_as_claim(const JGuardClaim *c) {
    JClaim r; memset(&r, 0, sizeof r);
    r.blk = JCLAIM_RET; r.nt = c->nt; r.rhs = c->rhs; r.fn = c->fn;
    for (int k = 0; k < JCLAIM_MAXT; k++) { r.key[k] = c->key[k]; r.tk[k] = c->tk[k]; r.coef[k] = c->coef[k]; r.fld[k] = c->fld[k]; }
    return r;
}
static bool jg_guard_params_ok(JG *g, const JGuardClaim *c, const IrFunc *h);
// A guarded return claim's own rules: a return claim's terms (the claim or its `when` about the
// returned value or a POST term), on a function returning an integer; up to two guard parameters,
// each an integer parameter of h named once, its constant in the parameter's type; and `when`, where
// it has terms, a return claim's terms of the same function (s21). One guard at least.
static bool jg_guard_claim_ok(JG *g, const JGuardClaim *c, const IrFunc *h) {
    JClaim r = jg_guard_as_claim(c);
    bool about = false;
    for (int k = 0; k < c->when.nt && k < JCLAIM_MAXT; k++) about |= c->when.key[k] == JKEY_RET || c->when.tk[k] == JTERM_POST;
    if (!jg_ret_terms_ok(g, &r, h, !about)) return false;
    if (!jg_is_int(h->ret_type)) return jg_fail(g, "a guarded return claim on a function returning no integer");
    if (c->when.nt && (c->when.blk != JCLAIM_RET || c->when.fn != c->fn)) return jg_fail(g, "a guarded claim's `when` not of its function's return");
    if (c->when.nt && !jg_ret_terms_ok(g, &c->when, h, false)) return false;
    return jg_guard_params_ok(g, c, h);
}
// A guarded claim's guard parameters: up to two, each an integer parameter of h named once, its
// constant in the parameter's type; one guard at least, or a `when`.
static bool jg_guard_params_ok(JG *g, const JGuardClaim *c, const IrFunc *h) {
    if (c->ng < 0 || c->ng > JGUARD_MAXP || (c->ng == 0 && c->when.nt == 0)) return jg_fail(g, "a guarded claim of no guard, or of more than it may have");
    for (int k = 0; k < c->ng; k++) {
        for (int j = 0; j < k; j++) if (c->gkey[j] == c->gkey[k]) return jg_fail(g, "a guarded claim naming one parameter twice in its guard");
        int pk = jg_param_at(h, c->gkey[k]);
        const IrParam *pp = h->params;
        for (int q = 0; q < pk && pp; q++) pp = pp->next;
        JRange tr;
        if (pk < 0 || !pp || !pp->value || !jg_is_int(pp->value->type) || !jg_range(pp->value->type, &tr))
            return jg_fail(g, "a guarded claim's guard is not an integer parameter");
        if (c->gval[k] < tr.lo || c->gval[k] > tr.hi) return jg_fail(g, "a guarded claim's constant outside its parameter's type");
    }
    return true;
}
static bool jg_cut_claim_ok(JG *g, const JClaim *c, bool need_made);
// A guarded CUT-POINT claim (s30): a cut-point claim at its block, no EACH or UPTO term in it or its
// `when` (a cut-point claim's terms there, when.blk the block), its guards as a return claim's.
static bool jg_guard_cut_ok(JG *g, const JGuardClaim *c) {
    JClaim r; memset(&r, 0, sizeof r);
    r.blk = c->blk; r.nt = c->nt; r.rhs = c->rhs; r.fn = c->fn;
    for (int k = 0; k < JCLAIM_MAXT; k++) { r.key[k] = c->key[k]; r.tk[k] = c->tk[k]; r.coef[k] = c->coef[k]; }
    for (int k = 0; k < c->nt && k < JCLAIM_MAXT; k++)
        if (c->tk[k] == JTERM_EACH || c->tk[k] == JTERM_UPTO || c->tk[k] == JTERM_GHOST) return jg_fail(g, "a guarded cut-point claim of an EACH, UPTO or GHOST term");
    for (int k = 0; k < c->when.nt && k < JCLAIM_MAXT; k++)
        if (c->when.tk[k] == JTERM_EACH || c->when.tk[k] == JTERM_UPTO || c->when.tk[k] == JTERM_GHOST) return jg_fail(g, "a guarded claim's `when` of an EACH, UPTO or GHOST term");
    if (!jg_cut_claim_ok(g, &r, true)) return false;
    if (c->when.nt && (c->when.blk != c->blk || c->when.fn != c->fn)) return jg_fail(g, "a guarded cut-point claim's `when` not at its block");
    if (c->when.nt && !jg_cut_claim_ok(g, &c->when, false)) return false;
    return jg_guard_params_ok(g, c, c->fn);
}
static bool jg_claims_ok(JG *g) {
    for (int32_t i = 0; i < g->ngc; i++) {                   // owed here, or a callee's contract
        const JGuardClaim *c = &g->gc[i];
        if (!c->fn) return jg_fail(g, "a guarded claim with no function");
        if (c->cut) { if (c->fn == g->f && !jg_guard_cut_ok(g, c)) return false; continue; }   // another function's cut point: none of this one's
        if ((c->fn == g->f || jg_same_module(c->fn, g->f)) && !jg_guard_claim_ok(g, c, c->fn)) return false;
    }
    for (int32_t ci = 0; ci < g->ncl; ci++) {
        const JClaim *c = &g->cl[ci];
        if (c->blk == JCLAIM_RET) {                          // owed here, or a callee's contract
            if (!c->fn) return jg_fail(g, "a return claim with no function");
            if ((c->fn == g->f || jg_same_module(c->fn, g->f)) && !jg_ret_claim_ok(g, c, c->fn)) return false;
            continue;
        }
        if (c->blk < 0) return jg_fail(g, "a claim at no block");   // not another function's: it was skipped as one
        if (!jg_mine(g, c)) continue;                        // another function's cut point
        if (!jg_cut_claim_ok(g, c, true)) return false;
    }
    return true;
}
// A cut-point claim's terms at its block c->blk (a JClaim's, or a guarded cut-point claim's or its
// `when`'s, s30): `made`, one of them a version the block makes afresh (a claim is stated where
// such a version is described; a `when` need not be).
static bool jg_cut_claim_ok(JG *g, const JClaim *c, bool need_made) {
    const __int128 big = (__int128)1 << 66;
    // a claim is owed on every edge into its block, so any reached block will do but the
    // function's entry, which is entered with no edge; one with a fresh version is a join or
    // a header (the `made` rule below)
    if (c->blk < 0 || c->blk >= g->nb || !g->blk[c->blk] || g->rpoix[c->blk] < 0 || c->blk == g->f->entry->id)
        return jg_fail(g, "a claim not at a block entered by edges only");
    if (!jg_claim_shape(g, c->key, c->tk, NULL, c->nt, JCLAIM_MAXT)) return false;
    if (c->rhs > big || c->rhs < -big) return jg_fail(g, "a claim's bound out of range");
    bool made = false;
    int each = 0, upto = 0;
    for (int k = 0; k < c->nt; k++) {
        int32_t key = c->key[k];
        if (c->coef[k] == 0 || c->coef[k] > big || c->coef[k] < -big) return jg_fail(g, "a claim's coefficient out of range");
        if (c->tk[k] == JTERM_MOD) return jg_fail(g, "a claim's MOD term (v1: a loop's ranking only)");
        if (c->tk[k] == JTERM_GHOST) {                   // a product of the header's versions (s31)
            const JGhosts *G = jg_ghosts(g, c->blk);     // none but at a loop's header
            if (!G || c->targ[k] < 0 || c->targ[k] >= G->n || key != g->cellv[G->m[c->targ[k]].c[0]]->id)
                return jg_fail(g, "a claim's GHOST term of no ghost of a loop header at its block");
            for (int j = 0; j < k; j++) if (c->tk[j] == JTERM_GHOST && c->targ[j] == c->targ[k]) return jg_fail(g, "a claim naming one ghost twice");
            const JMono *m = &G->m[c->targ[k]];
            for (int q = 0; q < m->d; q++) if (jg_made_at(g, c->blk, m->c[q])) made = true;
            continue;
        }
        if (c->tk[k] == JTERM_EACH) {                    // one instance per element cell
            int32_t ec[JELEM_MAXN], en = jg_each_cells(g, key, ec);
            if (++each > 1) return jg_fail(g, "a claim of two EACH terms");
            if (!en) return jg_fail(g, "a claim's EACH term is not a fixed array with an element cell");
            for (int32_t q = 0; q < en; q++) if (ec[q] >= 0 && jg_made_at(g, c->blk, ec[q])) made = true;
            continue;
        }
        if (c->tk[k] == JTERM_ENTRY) {                   // a cell's version on the loop's entry edge
            int32_t ekc = jg_key_cell(g, key);
            if (ekc < 0 || !g->cty[ekc] || (!jg_is_int(g->cty[ekc]) && g->cty[ekc]->kind != IRT_SLICE))
                return jg_fail(g, "a claim's ENTRY term is no integer or slice cell");
            if (!jg_loop_header(g, c->blk)) return jg_fail(g, "a claim's ENTRY term at a block that is no loop header");
            if (jg_entry_pred(g, c->blk) < 0) return jg_fail(g, "a claim's ENTRY term at a loop entered by more than one edge");
            if (!jg_entry_ok(g, c->blk, key)) return jg_fail(g, "a claim's ENTRY term of a cell with no version on the entry edge");
            continue;                                    // fixed: no version the block makes
        }
        if (c->tk[k] == JTERM_HEAD) {                    // a cell's version as the trip began
            if (!jg_head_ok(g, c->blk, key)) return jg_fail(g, "a claim's HEAD term of no integer cell with a version at an enclosing loop's header");
            continue;                                    // fixed in the trip: no version the block makes
        }
        if (c->tk[k] == JTERM_UPTO) {                    // a value guarding each instance
            if (++upto > 1) return jg_fail(g, "a claim of two UPTO terms");
            if (c->coef[k] != 1) return jg_fail(g, "a claim's UPTO term of a coefficient other than 1");
        }
        if (!jg_term_ok(g, c->blk, key, c->tk[k] == JTERM_UPTO ? JTERM_VALUE : c->tk[k]))
            return jg_fail(g, "a claim's term is not a cell or a value fixed at its block");
        if (jg_key_cell(g, key) >= 0 && jg_made_at(g, c->blk, jg_key_cell(g, key))) made = true;
    }
    if (upto && !each) return jg_fail(g, "a claim's UPTO term without an EACH term");
    if (need_made && !made) return jg_fail(g, "a claim about no version its block makes afresh");
    return true;
}
// One term of a return claim (or of a guard's `when`) as block b returns: the returned term rv (a
// returned struct's field, a part variable); a frame summary's part, its cell's version as b returns
// (POST) or as the function was entered (PRE: its ENTRY version, the caller's before the call), a
// slice cell's length (s21); a part with no cell here a fresh variable, so the claim is not implied
// (never refused: the function's other claims stand); a slice parameter's length (s21); else the
// parameter's value.
static int32_t jb_ret_term(JB *B, IrBlock *b, int32_t rv, bool tret, int32_t key, uint8_t tk, int16_t fld) {
    JG *g = B->g;
    if (key == JKEY_RET) return tret ? jb_part(B, b->term.cond, fld) : rv;
    if (tk == JTERM_POST || tk == JTERM_PRE) {
        char path[16]; snprintf(path, sizeof path, fld >= 0 ? ".%d" : "", (int)fld);
        int32_t cc = -1, ver = -1;
        for (int32_t q = 0; q < g->ncells && cc < 0; q++) if (g->croot[q] == key && !strcmp(g->cpath[q], path)) cc = q;
        if (cc >= 0) ver = tk == JTERM_POST ? g->outstate[(size_t)b->id * (size_t)g->ncells + (size_t)cc]
                                            : g->instate[(size_t)g->f->entry->id * (size_t)g->ncells + (size_t)cc];
        if (ver >= 0) return jb_part_term(B, ver);
        return jb_fresh(B, tk == JTERM_POST ? "post" : "pre", key, NULL, 0, 0);   // den 0: no recipe
    }
    if (tk == JTERM_LEN) return jb_len(B, jg_value(g, key));
    return jb_val(B, jg_value(g, key));
}
// Each claim's obligations (P3.5): on every edge P -> H into its block, at the end of P, the edge's
// condition a fact, the claim about the versions P ends with: `hull` into a join, `inv.entry` into
// a header from before its loop, `inv.keep` along a back edge (where H's own claims about its
// previous entry are hypotheses: the induction step). A predecessor that reaches H by both arms
// of its branch owes it once, with no edge condition.
// A return claim's obligation, `post`: at every return, the claim about the value returned (its
// landing in the return type exact: jg_ret_claim_ok) and the parameters' values (their entry ones).
// A GUARDED one's (gd, s7) as its return claim's, its guards hypotheses (each guard parameter at
// entry is its constant; `when` about the value returned and the terms as b returns, s21); nothing
// about any other state at entry (a module variable, what an argument points to) is assumed: the
// generator states the body's facts as for any return claim.
static bool jg_post_obligations(JG *g, JObls *L, const JClaim *c, const JGuardClaim *gd, int ordinal, int32_t claim) {
    bool needret = false;
    for (int k = 0; k < c->nt; k++) needret |= c->key[k] == JKEY_RET;
    for (int k = 0; gd && k < gd->when.nt; k++) needret |= gd->when.key[k] == JKEY_RET;
    for (IrBlock *b = g->f->blocks; b; b = b->next) {
        // every return owes it: one with no value too, where the claim names no returned value (a
        // frame summary of a function returning nothing, s15), never skipped as vacuous
        if (g->rpoix[b->id] < 0 || b->term.kind != IR_TERM_RET || (needret && !b->term.cond)) continue;
        int32_t n = 0;
        for (IrInstr *i = b->instrs; i; i = i->next) n++;
        JB B = jb_begin(g, b->id, n, -1);
        if (B.fail) return jg_fail(g, "out of memory building a VC");   // its arrays are not there
        for (int k = 0; gd && k < gd->ng; k++) {
            JLT w[1]; w[0].var = jb_val(&B, jg_value(g, gd->gkey[k])); w[0].c = 1;
            jb_atom(&B, jb_str(&B, "premise guard %%v%lld", gd->gkey[k], 0, 0), w, 1, J_EQ, gd->gval[k]);
        }
        // the value the caller receives: the returned one, its landing in the return type owed (a
        // wrap inside `unsafe` is a modular cast before the return, I.69)
        // a returned slice: its length (a return claim's JTERM_LEN of JKEY_RET), the slice landing as it
        // is; a returned struct: its fields, part variables (s15); a summary naming no returned value: none
        const IrType *rt = g->f->ret_type;
        bool sret = rt && rt->kind == IRT_SLICE, tret = rt && rt->kind == IRT_STRUCT;
        int32_t rv = !needret || tret ? -1 : sret ? jb_len(&B, b->term.cond) : jb_val(&B, b->term.cond);
        JLT t[JCLAIM_MAXT]; JCons goal;
        if (gd && gd->when.nt) {                             // the guard `when`, as b returns (s21)
            for (int k = 0; k < gd->when.nt; k++) { t[k].c = gd->when.coef[k]; t[k].var = jb_ret_term(&B, b, rv, tret, gd->when.key[k], gd->when.tk[k], gd->when.fld[k]); }
            if (!B.fail) jb_atom(&B, "premise guard when", t, gd->when.nt, J_LE, gd->when.rhs);
        }
        for (int k = 0; k < c->nt; k++) { t[k].c = c->coef[k]; t[k].var = jb_ret_term(&B, b, rv, tret, c->key[k], c->tk[k], c->fld[k]); }
        if (B.fail || !jb_cons(&B, t, c->nt, J_LE, c->rhs, &goal)) return jg_fail(g, "out of memory building a claim");
        JObl *o = jg_push(g, L);
        if (!o || !jb_finish(&B, NULL, "post", ordinal, &goal, o)) return jg_fail(g, "out of memory building a VC");
        o->claim = claim;                                    // no instruction, no edge: as b returns
    }
    return true;
}
static bool jg_claim_obligations(JG *g, JObls *L, int32_t only, const uint8_t *assumed) {
    // a guarded return claim's `post`, ordinal (ncl + i) * 1000 (past every claim's), index ncl + i
    for (int32_t i = 0; i < g->ngc && only < 0; i++) {
        if (g->gc[i].fn != g->f || g->gc[i].cut || (assumed && assumed[g->ncl + i])) continue;
        JClaim r = jg_guard_as_claim(&g->gc[i]);
        if (!jg_post_obligations(g, L, &r, &g->gc[i], (g->ncl + i) * 1000, g->ncl + i)) return false;
    }
    // a guarded CUT-POINT claim's (s30): on every edge into its block as a claim's, its guards and its
    // `when` (about the versions the edge ends with, as the claim is) premises; the same ordinal
    for (int32_t i = 0; i < g->ngc; i++) {
        const JGuardClaim *c = &g->gc[i];
        if (!c->cut || c->fn != g->f || only == JGEN_POST || (only >= 0 && c->blk != only) || (assumed && assumed[g->ncl + i])) continue;
        IrBlock *H = g->blk[c->blk];
        for (IrEdge *e = H->preds; e; e = e->next) {
            IrBlock *P = e->block;
            if (g->rpoix[P->id] < 0) continue;
            bool again = false;
            for (IrEdge *e2 = H->preds; e2 != e; e2 = e2->next) if (e2->block == P) again = true;
            if (again) continue;
            int32_t n = 0;
            for (IrInstr *ii = P->instrs; ii; ii = ii->next) n++;
            const int32_t *row = g->outstate + (size_t)P->id * (size_t)g->ncells;
            JB B = jb_begin(g, P->id, n, -1);
            if (B.fail) return jg_fail(g, "out of memory building a VC");   // its arrays are not there
            B.to = H->id;
            for (int k = 0; k < c->ng; k++) {
                JLT w[1]; w[0].var = jb_val(&B, jg_value(g, c->gkey[k])); w[0].c = 1;
                jb_atom(&B, jb_str(&B, "premise guard %%v%lld", c->gkey[k], 0, 0), w, 1, J_EQ, c->gval[k]);
            }
            JLT t[JCLAIM_MAXT]; JCons goal;
            if (c->when.nt) {
                for (int k = 0; k < c->when.nt; k++) { t[k].c = c->when.coef[k]; t[k].var = jb_cterm(&B, c->when.key[k], c->when.tk[k], row, c->blk, 0); }
                if (!B.fail) jb_atom(&B, "premise guard when", t, c->when.nt, J_LE, c->when.rhs);
            }
            for (int k = 0; k < c->nt; k++) { t[k].c = c->coef[k]; t[k].var = jb_cterm(&B, c->key[k], c->tk[k], row, c->blk, 0); }
            if (B.fail || !jb_cons(&B, t, c->nt, J_LE, c->rhs, &goal)) return jg_fail(g, "out of memory building a claim");
            const char *kind = jg_forward_join(g, H->id) ? "hull" : g->rpoix[P->id] < g->rpoix[H->id] ? "inv.entry" : "inv.keep";
            JObl *o = jg_push(g, L);
            if (!o || !jb_finish(&B, NULL, kind, (g->ncl + i) * 1000, &goal, o)) return jg_fail(g, "out of memory building a VC");
            o->to = H; o->claim = g->ncl + i;
        }
    }
    for (int32_t ci = 0; ci < g->ncl; ci++) {
        const JClaim *c = &g->cl[ci];
        if (assumed && assumed[ci]) continue;
        if (c->blk == JCLAIM_RET) {
            if (c->fn == g->f && only < 0 && !jg_post_obligations(g, L, c, NULL, ci, ci)) return false;
            continue;
        }
        if (!jg_mine(g, c) || only == JGEN_POST || (only >= 0 && c->blk != only)) continue;
        IrBlock *H = g->blk[c->blk];
        for (IrEdge *e = H->preds; e; e = e->next) {
            IrBlock *P = e->block;
            if (g->rpoix[P->id] < 0) continue;
            bool again = false;
            for (IrEdge *e2 = H->preds; e2 != e; e2 = e2->next) if (e2->block == P) again = true;
            if (again) continue;
            int32_t n = 0;
            for (IrInstr *i = P->instrs; i; i = i->next) n++;
            // an EACH claim owes one VC per element cell (ordinal ci*1000 + k), each about that
            // element; a guarded one (UPTO g) only where g >= k + 1 at the edge's end, a hypothesis
            int32_t ec[JELEM_MAXN], en = 0, ek = -1, gk = -1;
            for (int k = 0; k < c->nt; k++) {
                if (c->tk[k] == JTERM_EACH) { ek = k; en = jg_each_cells(g, c->key[k], ec); }
                if (c->tk[k] == JTERM_UPTO) gk = k;
            }
            const int32_t *row = g->outstate + (size_t)P->id * (size_t)g->ncells;
            for (int32_t q = 0; q < (ek >= 0 ? en : 1); q++) {
                if (ek >= 0 && ec[q] < 0) continue;
                JB B = jb_begin(g, P->id, n, -1);
                if (B.fail) return jg_fail(g, "out of memory building a VC");   // its arrays are not there
                B.to = H->id;
                JLT t[JCLAIM_MAXT]; JCons goal; int nt = 0;
                for (int k = 0; k < c->nt; k++) {
                    if (k == gk) continue;
                    t[nt].var = k == ek ? jb_ver(&B, row[ec[q]]) : jb_cterm(&B, c->key[k], c->tk[k], row, c->blk, c->targ[k]);
                    t[nt].c = c->coef[k]; nt++;
                }
                int32_t gv = -1;
                if (gk >= 0) {
                    JLT u[1]; u[0].var = gv = jb_term(&B, c->key[gk], JTERM_VALUE, row); u[0].c = -1;
                    jb_atom(&B, jb_str(&B, "claim bb%lld #%lld guard", c->blk, ci, 0), u, 1, J_LE, -(__int128)(q + 1));
                }
                if (B.fail || !jb_cons(&B, t, nt, J_LE, c->rhs, &goal)) return jg_fail(g, "out of memory building a claim");
                const char *kind = jg_forward_join(g, H->id) ? "hull" : g->rpoix[P->id] < g->rpoix[H->id] ? "inv.entry" : "inv.keep";
                JObl *o = jg_push(g, L);
                if (!o || !jb_finish(&B, NULL, kind, ek >= 0 ? ci * 1000 + q : ci, &goal, o)) return jg_fail(g, "out of memory building a VC");
                o->to = H; o->claim = ci;
                if (gk >= 0) { o->guarded = true; o->gvar = gv; o->gmin = q + 1; }
            }
        }
    }
    return true;
}

// ── RANKING claims: a loop's termination ────────────────────────────────────────────────────
// An edge P -> H into loop header H is a BACK edge when P comes no earlier in reverse post-order.
static bool jg_back_edge(const JG *g, int32_t P, int32_t H) { return g->rpoix[P] >= g->rpoix[H]; }
// Component j of ranking claim r over the terms' variables before (pre) and after (post) a trip:
// what 0, `rank.keep`, f(post) - f(pre) <= 0; 1, `rank.fall`, f(post) - f(pre) <= -1; 2,
// `rank.bound`, f(pre) >= 0, as -c.pre <= c0. A term fixed at the header is one variable in both.
static bool jg_rank_goal(JB *B, const JRank *r, int32_t j, const int32_t *pre, const int32_t *post, int what, JCons *goal) {
    JLT t[2 * JRANK_MAXT]; int n = 0;
    for (int32_t i = 0; i < r->nt; i++) {
        if (r->coef[j][i] == 0) continue;
        if (what != 2) { t[n].var = post[i]; t[n].c = r->coef[j][i]; n++; }
        t[n].var = pre[i]; t[n].c = -r->coef[j][i]; n++;
    }
    return jb_cons(B, t, n, J_LE, what == 0 ? 0 : what == 1 ? -1 : r->c0[j], goal);
}
// Component j NOT kept, fallen and bounded, a premise's cases: f(pre) - f(post) <= k (k -1: it rose;
// k 0: it did not fall) or, with `below`, f(pre) <= -1 (it was negative).
static bool jg_rank_not(JB *B, const JRank *r, int32_t j, const int32_t *pre, const int32_t *post, bool below, __int128 k, JCons *c) {
    JLT t[2 * JRANK_MAXT]; int n = 0;
    for (int32_t i = 0; i < r->nt; i++) {
        if (r->coef[j][i] == 0) continue;
        if (!below) { t[n].var = post[i]; t[n].c = -r->coef[j][i]; n++; }
        t[n].var = pre[i]; t[n].c = r->coef[j][i]; n++;
    }
    return jb_cons(B, t, n, J_LE, below ? -1 - r->c0[j] : k, c);
}
// Row a after a trip against row b before it: f_a(post) - f_b(pre) <= k, or with `neg` its
// negation's side, f_b(pre) - f_a(post) <= k (rows of one MAX component).
static bool jg_rank_cross(JB *B, const JRank *r, int32_t a, int32_t b, const int32_t *pre, const int32_t *post, bool neg, __int128 k, JCons *c) {
    JLT t[2 * JRANK_MAXT]; int n = 0; int s = neg ? -1 : 1;
    for (int32_t i = 0; i < r->nt; i++) {
        if (r->coef[a][i] != 0) { t[n].var = post[i]; t[n].c = s * r->coef[a][i]; n++; }
        if (r->coef[b][i] != 0) { t[n].var = pre[i]; t[n].c = -s * r->coef[b][i]; n++; }
    }
    return jb_cons(B, t, n, J_LE, k - s * (r->c0[a] - r->c0[b]), c);
}
// A guard row of a PIECEWISE ranking over `v` (pre or post): f(v) >= 0, or with `neg` f(v) <= -1.
static bool jg_row_atom(JB *B, const JRank *r, int32_t j, const int32_t *v, bool neg, JCons *c) {
    JLT t[JRANK_MAXT]; int n = 0;
    for (int32_t i = 0; i < r->nt; i++) if (r->coef[j][i] != 0) { t[n].var = v[i]; t[n].c = neg ? r->coef[j][i] : -r->coef[j][i]; n++; }
    return jb_cons(B, t, n, J_LE, neg ? -1 - r->c0[j] : r->c0[j], c);
}
// Region k's guard G_k over `v` as premises, one atom each but the last `skip` (`premise rank.region
// k pre` or `post`).
static void jb_region_premises(JB *B, const JRank *r, int32_t k, const int32_t *v, bool post, int32_t skip) {
    for (int32_t a = 0; a + skip < r->reg[k].ng && !B->fail; a++) {
        JCons c;
        if (!jg_row_atom(B, r, r->reg[k].g0 + a, v, false, &c)) { B->fail = true; return; }
        JHyp *h = jb_hyp(B, jb_str(B, post ? "premise rank.region %lld post" : "premise rank.region %lld pre", k, 0, 0));
        if (h) h->cons = c;
    }
}
// The terms' variables before (pre, at H's entry) and after (post, at P's end) one trip.
static void jb_rank_terms(JB *B, const JRank *r, IrBlock *H, IrBlock *P, int32_t *pre, int32_t *post) {
    JG *g = B->g;
    for (int32_t i = 0; i < r->nt; i++) {
        pre[i] = jb_cterm(B, r->key[i], r->tk[i], g->instate + (size_t)H->id * (size_t)g->ncells, H->id, r->targ[i]);
        post[i] = jb_cterm(B, r->key[i], r->tk[i], g->outstate + (size_t)P->id * (size_t)g->ncells, H->id, r->targ[i]);
    }
}
// The MAX (kind 1) or MIN (2) of rows a0 .. a0 + n - 1 over `v` (pre or post), a free edge's
// component c (c41): a fresh variable m (`rank.max.<c>.pre`, ...), defined exactly by m >= every row
// (m <= every row for a MIN), atoms, and m <= some row (>= some row), one n-way disjunction (origin
// `def rank.max <c> pre`, ...). One value satisfies them, the max (min) itself, so m names it and
// adds nothing else. Its recipe (mm) is that max or min of the rows' forms, for a run-time checker.
static int32_t jb_rank_mm(JB *B, const JRank *r, int32_t c, int32_t a0, int32_t n, uint8_t kind, const int32_t *v, bool post) {
    static const char *nm[2][2] = { { "rank.max.%lld.pre", "rank.max.%lld.post" }, { "rank.min.%lld.pre", "rank.min.%lld.post" } };
    static const char *og[2][2] = { { "def rank.max %lld pre", "def rank.max %lld post" }, { "def rank.min %lld pre", "def rank.min %lld post" } };
    JRecipe *rec = JG_NEW(B->g, JRecipe, 1);
    JMinMax *mf = JG_NEW(B->g, JMinMax, 1);
    if (!rec || !mf) { B->fail = true; return 0; }
    memset(rec, 0, sizeof *rec); memset(mf, 0, sizeof *mf);
    rec->fval = -1; rec->mm = kind == 1 ? 1 : -1; rec->mmf = mf; mf->nf = n;
    int32_t m = jb_newvar(B, jb_str(B, nm[kind - 1][post], c, 0, 0), 3, c, NULL);
    if (B->fail) return 0;
    B->qt--;                                                   // nothing to state for it
    B->vrec[m] = rec;
    const char *o = jb_str(B, og[kind - 1][post], c, 0, 0);
    int32_t s = kind == 1 ? 1 : -1;                            // a MAX: f_a - m <= -c0_a; a MIN: m - f_a <= c0_a
    JCons cs[JRANK_MAXC];
    for (int32_t a = 0; a < n && !B->fail; a++) {
        JLT t[JRANK_MAXT + 1], u[JRANK_MAXT + 1]; int k = 0, q = 0;
        for (int32_t i = 0; i < r->nt; i++) {
            if (r->coef[a0 + a][i] == 0) continue;
            mf->fvar[a][q] = v[i]; mf->fcoef[a][q] = r->coef[a0 + a][i]; q++;
            t[k].var = v[i]; t[k].c = s * r->coef[a0 + a][i]; k++;
        }
        mf->fn[a] = (uint8_t)q; mf->fc0[a] = r->c0[a0 + a];
        t[k].var = m; t[k].c = -s; k++;
        for (int32_t i = 0; i < k; i++) { u[i] = t[i]; u[i].c = -t[i].c; }   // jb_cons sorts and merges t
        jb_atom(B, o, t, k, J_LE, -s * r->c0[a0 + a]);        // m on the row's far side
        if (!jb_cons(B, u, k, J_LE, s * r->c0[a0 + a], &cs[a])) B->fail = true;   // its near side, in some row
    }
    if (!B->fail) {
        if (n == 1) { JHyp *h = jb_hyp(B, o); if (h) h->cons = cs[0]; }
        else jb_orn(B, o, cs, n);
    }
    return m;
}
// A component of a free edge's tuple: one row (row >= 0), or a MAX or MIN group's values (mpre,
// mpost) as jb_rank_mm names them (row -1, a side not named -1). jg_rank_not and jg_rank_goal for
// it; a side the VC did not name refuses (its first reason, before the caller's).
typedef struct { int32_t row, mpre, mpost; } JLexC;
static bool jg_lexc_named(JB *B, const JLexC *C, bool post) {
    if (C->mpre >= 0 && (!post || C->mpost >= 0)) return true;
    B->fail = true;
    return jg_fail(B->g, "a ranking VC over a max or min of rows it did not define");
}
static bool jg_lexc_not(JB *B, const JRank *r, const JLexC *C, const int32_t *pre, const int32_t *post, bool below, __int128 k, JCons *c) {
    if (C->row >= 0) return jg_rank_not(B, r, C->row, pre, post, below, k, c);
    if (!jg_lexc_named(B, C, !below)) return false;
    JLT t[2]; int n = 0;
    if (!below) { t[n].var = C->mpost; t[n].c = -1; n++; }
    t[n].var = C->mpre; t[n].c = 1; n++;
    return jb_cons(B, t, n, J_LE, below ? -1 : k, c);
}
static bool jg_lexc_goal(JB *B, const JRank *r, const JLexC *C, const int32_t *pre, const int32_t *post, int what, JCons *goal) {
    if (C->row >= 0) return jg_rank_goal(B, r, C->row, pre, post, what, goal);
    if (!jg_lexc_named(B, C, what != 2)) return false;
    JLT t[2]; int n = 0;
    if (what != 2) { t[n].var = C->mpost; t[n].c = 1; n++; }
    t[n].var = C->mpre; t[n].c = -1; n++;
    return jb_cons(B, t, n, J_LE, what == 1 ? -1 : 0, goal);
}
// The components of the tuple rows t0 .. t0 + nr - 1: component k is rows s0[k] .. s0[k] + sn[k] - 1,
// a row no MAX or MIN joins starting one (JRank.cont); their count, and in *cb how many come before
// t0 (a component's number in the whole ranking is cb + k).
static int32_t jg_lex_comps(const JRank *r, int32_t t0, int32_t nr, int32_t *s0, int32_t *sn, int32_t *cb) {
    int32_t n = 0;
    *cb = 0;
    for (int32_t j = 0; j < t0; j++) if (!r->cont[j]) (*cb)++;
    for (int32_t j = t0; j < t0 + nr; j++) {
        if (r->cont[j] && n) { sn[n - 1]++; continue; }
        s0[n] = j; sn[n] = 1; n++;
    }
    return n;
}
// VC q of a FREE edge's lexicographic decrease over the tuple rows t0 .. t0 + nr - 1 (c35), into B,
// whose terms before and after are pre and post: some component j with each one before it kept, j
// fallen by 1 at least and j >= 0 before. Under the premises that no j < n - 1 did (`premise
// rank.lex j`, each a disjunction of how it did not), the last did, each of its conjuncts one VC: q
// < n - 1 component q kept, n - 1 fallen at q = n - 1 and >= 0 at q = n. A MAX or MIN component
// (c41) is the fresh variable jb_rank_mm defines on each side, where the VC uses it: the premises,
// each side of k < last; the goal, its after only where it falls (q = last). A group starts inside
// the tuple (the caller checked cont[t0] == 0). A loop's back edge (jg_lex_vcs) and a recursion's
// call (jgk_rec_lex, c42) state it alike.
static bool jb_lex_vc(JB *B, const JRank *r, const int32_t *pre, const int32_t *post, int32_t t0, int32_t nr, int32_t q, JCons *goal) {
    int32_t s0[JRANK_MAXC], sn[JRANK_MAXC], cb, n = jg_lex_comps(r, t0, nr, s0, sn, &cb);
    int32_t last = n - 1, gc = q < last ? q : last;
    JLexC C[JRANK_MAXC];
    for (int32_t k = 0; k < n && !B->fail; k++) {             // a group is named where its VC uses it
        C[k].row = sn[k] == 1 ? s0[k] : -1; C[k].mpre = C[k].mpost = -1;
        if (sn[k] == 1 || (k == last && k != gc)) continue;
        uint8_t kind = r->cont[s0[k] + 1];
        C[k].mpre = jb_rank_mm(B, r, cb + k, s0[k], sn[k], kind, pre, false);
        if (k < last || q == last) C[k].mpost = jb_rank_mm(B, r, cb + k, s0[k], sn[k], kind, post, true);
    }
    for (int32_t j = 0; j + 1 < n && !B->fail; j++) {
        JCons cs[JRANK_MAXC + 1];
        for (int32_t i = 0; i <= j; i++)                       // i < j rose, or j did not fall
            if (!jg_lexc_not(B, r, &C[i], pre, post, false, i < j ? -1 : 0, &cs[i])) B->fail = true;
        if (!B->fail && !jg_lexc_not(B, r, &C[j], pre, post, true, 0, &cs[j + 1])) B->fail = true;   // or j < 0
        if (!B->fail) jb_orn(B, jb_str(B, "premise rank.lex %lld", j, 0, 0), cs, j + 2);
    }
    return !B->fail && jg_lexc_goal(B, r, &C[gc], pre, post, q < last ? 0 : q == last ? 1 : 2, goal);
}
// A loop's FREE back edge P -> H (fall -1): its n + 1 `rank.lex` VCs (ordinal ob + q), jb_lex_vc's,
// at P's end on the edge; in region `reg` (>= 0) each also under G_reg before and after, and under
// the prefix's premises (jb_prefix_premises, none without one).
static void jb_prefix_premises(JB *B, const JRank *r, const int32_t *pre, const int32_t *post);
static bool jg_lex_vcs(JG *g, JObls *L, const JRank *r, IrBlock *P, int32_t np, IrBlock *H, int32_t t0, int32_t nr, int32_t reg, int32_t ob) {
    int32_t s0[JRANK_MAXC], sn[JRANK_MAXC], cb, n = jg_lex_comps(r, t0, nr, s0, sn, &cb);
    for (int32_t q = 0; q <= n; q++) {
        JB B = jb_begin(g, P->id, np, -1);
        if (B.fail) return jg_fail(g, "out of memory building a VC");   // its arrays are not there
        B.to = H->id;
        int32_t pre[JRANK_MAXT], post[JRANK_MAXT];
        jb_rank_terms(&B, r, H, P, pre, post);
        if (reg >= 0) { jb_prefix_premises(&B, r, pre, post); jb_region_premises(&B, r, reg, pre, false, 0); jb_region_premises(&B, r, reg, post, true, 0); }
        JCons goal;
        if (B.fail || !jb_lex_vc(&B, r, pre, post, t0, nr, q, &goal)) return jg_fail(g, "out of memory building a ranking VC");
        JObl *o = jg_push(g, L);
        if (!o || !jb_finish(&B, NULL, "rank.lex", ob + q, &goal, o)) return jg_fail(g, "out of memory building a VC");
        o->to = H; o->claim = -1;
    }
    return true;
}
// A PIECEWISE ranking's back edge P -> H, its regions 0 .. m - 1 (validated by the caller). With
// rho(s) the largest k whose guard holds, the ranking is <rho, tuple_rho>, lexicographic:
// (A) `rank.cover`: the trip starts in some region, under the premises that it is in none of 0 ..
//     m - 2 (`premise rank.cover k`, the disjunction of G_k's atoms negated) G_{m-1}'s atoms, one VC
//     each (ordinal the atom);
// (B) `rank.region`: for each k < l, G_k before and G_l after cannot both hold: under G_k(pre) and
//     G_l(post) but its last atom, that atom fails (ordinal 100*k + l);
// (C) within region k, its tuple falls as a free edge's (`rank.lex`, ordinal 1000*k + q), under
//     G_k before and after.
// For s -> s' with k = rho(s), l = rho(s'): (B) rules out l > k, and l = k is (C)'s case. INCOMPLETE
// where guards overlap: (B) is owed from every guard true before the trip, so a state in G_0 and
// G_1 (rho 1) that stays in G_1 is refused, though legal; overlap is accepted only where no such
// stay exists. A trip that ends in no region (its loop's exit) owes nothing.
typedef char jg_rank_ordinals_fit[(JRANK_MAXC < 1000 && JRANK_MAXR < 100) ? 1 : -1];
// A piecewise ranking's fields (JRank.nreg), every one checked, none skipped (I.197): at most
// JRANK_MAXR regions, each with guard and tuple rows inside the rows, every row in exactly one of
// them, a MAX or MIN only inside a tuple (no guard row joins one, and none starts before its tuple:
// the ranges tile the rows, so none runs past it either); past nreg, every field 0. A PREFIX (npre
// p) only beside regions, and not every row: rows 0 .. p - 1 in no region and no MAX or MIN, every
// later row in exactly one region. NULL where they hold, else what is wrong. A loop's
// (jg_rank_obligations) and a recursion's (jg_entry_rank, c43, which refuses a prefix).
static const char *jg_regions_bad(const JRank *r) {
    if (r->nreg > JRANK_MAXR) return "a ranking claim of more regions than it may have";
    for (int32_t k = r->nreg; k < JRANK_MAXR; k++)
        if (r->reg[k].g0 || r->reg[k].ng || r->reg[k].t0 || r->reg[k].nt) return "a ranking claim's region past its count";
    if (r->npre && !r->nreg) return "a ranking claim's prefix with no regions after it";
    if (!r->nreg) return NULL;
    if (r->npre >= r->ncomp) return "a ranking claim's prefix of every row";
    int32_t uses[JRANK_MAXC] = { 0 };
    for (int32_t k = 0; k < r->nreg; k++) {
        int32_t g0 = r->reg[k].g0, ng = r->reg[k].ng, t0 = r->reg[k].t0, nt = r->reg[k].nt;
        if (ng < 1 || nt < 1 || g0 + ng > r->ncomp || t0 + nt > r->ncomp) return "a ranking claim's region out of shape";
        for (int32_t j = g0; j < g0 + ng; j++) uses[j]++;
        for (int32_t j = t0; j < t0 + nt; j++) uses[j]++;
    }
    for (int32_t j = 0; j < r->npre; j++)
        if (uses[j] || r->cont[j]) return "a ranking claim's prefix row in a region, or in a max or min of rows";
    for (int32_t j = r->npre; j < r->ncomp; j++) if (uses[j] != 1) return "a ranking claim's row in no region or in two";
    for (int32_t k = 0; k < r->nreg; k++) {
        for (int32_t j = r->reg[k].g0; j < r->reg[k].g0 + r->reg[k].ng; j++)
            if (r->cont[j]) return "a ranking claim's region guard in a max or min of rows";
        if (r->cont[r->reg[k].t0]) return "a ranking claim's max or min of rows across a region's start";
    }
    return NULL;
}
// (A)'s VC a into B, its terms before the trip pre: under the premises that the trip starts in none
// of regions 0 .. m - 2, region m - 1's atom a.
static bool jb_cover_vc(JB *B, const JRank *r, const int32_t *pre, int32_t a, JCons *goal) {
    int32_t m = r->nreg;
    for (int32_t k = 0; k + 1 < m && !B->fail; k++) {
        JCons cs[JRANK_MAXC];
        for (int32_t i = 0; i < r->reg[k].ng && !B->fail; i++)
            if (!jg_row_atom(B, r, r->reg[k].g0 + i, pre, true, &cs[i])) B->fail = true;
        const char *o = jb_str(B, "premise rank.cover %lld", k, 0, 0);
        if (B->fail) break;
        if (r->reg[k].ng == 1) { JHyp *h = jb_hyp(B, o); if (h) h->cons = cs[0]; }
        else jb_orn(B, o, cs, r->reg[k].ng);
    }
    return !B->fail && jg_row_atom(B, r, r->reg[m - 1].g0 + a, pre, false, goal);
}
// A PREFIX's premises (JRank.npre p): that none of rows 0 .. p - 1 fell as a free edge's tuple does
// (jb_lex_vc's premises over them), `premise rank.pre j` each: some row before j rose, or j did not
// fall, or j was below 0.
static void jb_prefix_premises(JB *B, const JRank *r, const int32_t *pre, const int32_t *post) {
    for (int32_t j = 0; j < r->npre && !B->fail; j++) {
        JCons cs[JRANK_MAXC + 1];
        for (int32_t i = 0; i <= j && !B->fail; i++)             // i < j rose, or j did not fall
            if (!jg_rank_not(B, r, i, pre, post, false, i < j ? -1 : 0, &cs[i])) B->fail = true;
        if (!B->fail && !jg_rank_not(B, r, j, pre, post, true, 0, &cs[j + 1])) B->fail = true;   // or j < 0
        if (!B->fail) jb_orn(B, jb_str(B, "premise rank.pre %lld", j, 0, 0), cs, j + 2);
    }
}
// (B)'s VC (k, l): under G_k before and G_l after but its last atom, that atom fails.
static bool jb_region_pair_vc(JB *B, const JRank *r, const int32_t *pre, const int32_t *post, int32_t k, int32_t l, JCons *goal) {
    jb_region_premises(B, r, k, pre, false, 0);
    jb_region_premises(B, r, l, post, true, 1);
    return !B->fail && jg_row_atom(B, r, r->reg[l].g0 + r->reg[l].ng - 1, post, true, goal);
}
// With a PREFIX (JRank.npre p), the ranking <f_0, .., f_{p-1}, rho, tuple_rho>:
// (P) `rank.pre` q (ordinal q < p): under the premises that no prefix row fell (jb_prefix_premises),
//     row q did not rise;
// and (A), (B), (C) each under those premises too. A trip on which some prefix row j falls (each
// before it not rising, j >= 0 before) owes nothing more, a free edge's lexicographic decrease; on
// any other every premise holds, so the prefix does not rise and rho and its tuple fall as without
// one. A run lowers the prefix finitely often (ADFG's argument over its rows), and after the last
// time the piecewise order is well founded.
static bool jg_region_vcs(JG *g, JObls *L, const JRank *r, IrBlock *P, int32_t np, IrBlock *H) {
    int32_t m = r->nreg;
    for (int32_t q = 0; q < r->npre; q++) {                     // (P)
        JB B = jb_begin(g, P->id, np, -1);
        if (B.fail) return jg_fail(g, "out of memory building a VC");   // its arrays are not there
        B.to = H->id;
        int32_t pre[JRANK_MAXT], post[JRANK_MAXT];
        jb_rank_terms(&B, r, H, P, pre, post);
        jb_prefix_premises(&B, r, pre, post);
        JCons goal;
        if (B.fail || !jg_rank_goal(&B, r, q, pre, post, 0, &goal)) return jg_fail(g, "out of memory building a ranking VC");
        JObl *o = jg_push(g, L);
        if (!o || !jb_finish(&B, NULL, "rank.pre", q, &goal, o)) return jg_fail(g, "out of memory building a VC");
        o->to = H; o->claim = -1;
    }
    for (int32_t a = 0; a < r->reg[m - 1].ng; a++) {           // (A)
        JB B = jb_begin(g, P->id, np, -1);
        if (B.fail) return jg_fail(g, "out of memory building a VC");   // its arrays are not there
        B.to = H->id;
        int32_t pre[JRANK_MAXT], post[JRANK_MAXT];
        jb_rank_terms(&B, r, H, P, pre, post);
        jb_prefix_premises(&B, r, pre, post);
        JCons goal;
        if (B.fail || !jb_cover_vc(&B, r, pre, a, &goal)) return jg_fail(g, "out of memory building a ranking VC");
        JObl *o = jg_push(g, L);
        if (!o || !jb_finish(&B, NULL, "rank.cover", a, &goal, o)) return jg_fail(g, "out of memory building a VC");
        o->to = H; o->claim = -1;
    }
    for (int32_t k = 0; k < m; k++)                              // (B)
        for (int32_t l = k + 1; l < m; l++) {
            JB B = jb_begin(g, P->id, np, -1);
            if (B.fail) return jg_fail(g, "out of memory building a VC");   // its arrays are not there
            B.to = H->id;
            int32_t pre[JRANK_MAXT], post[JRANK_MAXT];
            jb_rank_terms(&B, r, H, P, pre, post);
            jb_prefix_premises(&B, r, pre, post);
            JCons goal;
            if (B.fail || !jb_region_pair_vc(&B, r, pre, post, k, l, &goal)) return jg_fail(g, "out of memory building a ranking VC");
            JObl *o = jg_push(g, L);
            if (!o || !jb_finish(&B, NULL, "rank.region", 100 * k + l, &goal, o)) return jg_fail(g, "out of memory building a VC");
            o->to = H; o->claim = -1;
        }
    for (int32_t k = 0; k < m; k++)                              // (C)
        if (!jg_lex_vcs(g, L, r, P, np, H, r->reg[k].t0, r->reg[k].nt, k, 1000 * k)) return false;
    return true;
}
// A DISJUNCTIVE TRANSITION INVARIANT (JRank.ti m; Podelski and Rybalchenko, LICS 2004): rows f_1
// .. f_m, T_i the pairs of states (a, b) with f_i(a) >= 0 and f_i(b) <= f_i(a) - 1, each well
// founded. On each back edge P -> H, at P's end:
// (I) `rank.ti` 0 (falls) and 1 (bounded): a trip from pre to post is in some T_i: under the
//     premises that it is in none of T_1 .. T_{m-1} (`premise rank.ti j`, each the disjunction
//     f_j(post) - f_j(pre) >= 0 or f_j(pre) <= -1), T_m's two atoms;
// (C) `rank.ti` 100 (i + 1) + 0 and + 1: a trip after a run in T_i ends the run in some T_j. The
//     run's first state s0 is FRESH variables for the claim's terms (kind 3, nothing a harness
//     reads: an earlier state's), but for a term fixed at the header (one variable before and
//     after a trip, so through the run too); T_i(s0, pre) as hypotheses (`premise rank.ti.run i`);
//     under the premises that (s0, post) is in none of T_1 .. T_{m-1}, T_m's atoms over (s0, post).
// A run of trips is then in T_1 u .. u T_m from its first state to each later one (by induction on
// its length: (I) for one trip, (C) for one more, whatever edges they end on); an infinite run's
// pairs of states, each given an i whose T_i holds, have by Ramsey's theorem an infinite chain
// with one i throughout, along which f_i falls by 1 at least and stays >= 0: none. Only the
// terms' values are related, so s0's other values are free, which only weakens (C)'s hypotheses.
// Any of a claim's cross-atom fields set: only a transition invariant's may be (I.197: the unroll
// and recursion paths validate their claims apart from a loop ranking's)
static bool jg_cross_any(const JRank *r) {
    if (r->nx) return true;
    for (int32_t q = 0; q < JRANK_MAXX; q++) if (r->xrel[q] || r->xa[q] || r->xb[q] || r->xk[q]) return true;
    return false;
}
// Relation i's atoms over (u, v), u the earlier state: f_i(u) >= 0, f_i(v) <= f_i(u) - 1, and each
// cross atom of i, f_a(v) - f_b(u) <= k; with `neg`, each negated (a disjunction's cases). Their
// count, or -1 where a VC could not be built.
static int32_t jg_ti_atoms(JB *B, const JRank *r, int32_t i, const int32_t *u, const int32_t *v, bool neg, JCons *cs) {
    int32_t n = 0;
    bool ok = neg ? jg_rank_not(B, r, i, u, v, true, 0, &cs[n++]) && jg_rank_not(B, r, i, u, v, false, 0, &cs[n++])
                  : jg_rank_goal(B, r, i, u, v, 2, &cs[n++]) && jg_rank_goal(B, r, i, u, v, 1, &cs[n++]);
    for (int32_t q = 0; q < r->nx && ok; q++) {
        if (r->xrel[q] != i) continue;
        ok = neg ? jg_rank_cross(B, r, r->xa[q], r->xb[q], u, v, true, -r->xk[q] - 1, &cs[n++])
                 : jg_rank_cross(B, r, r->xa[q], r->xb[q], u, v, false, r->xk[q], &cs[n++]);
    }
    if (!ok) { B->fail = true; return -1; }
    return n;
}
static bool jg_ti_vc(JG *g, JObls *L, const JRank *r, IrBlock *P, int32_t np, IrBlock *H, int32_t run, int32_t what) {
    JB B = jb_begin(g, P->id, np, -1);
    if (B.fail) return jg_fail(g, "out of memory building a VC");   // its arrays are not there
    B.to = H->id;
    int32_t pre[JRANK_MAXT], post[JRANK_MAXT], s0[JRANK_MAXT];
    jb_rank_terms(&B, r, H, P, pre, post);
    const int32_t *a = pre;
    JCons cs[2 + JRANK_MAXX];
    if (run >= 0) {                                           // (C): s0, and A_run(s0, pre)
        for (int32_t t = 0; t < r->nt && !B.fail; t++) {
            if (pre[t] == post[t]) { s0[t] = pre[t]; continue; }
            s0[t] = jb_newvar(&B, jb_str(&B, "rank.ti.s0.%lld", t, 0, 0), 3, t, NULL);
            if (!B.fail) B.qt--;                              // nothing to state for it
        }
        const char *o = jb_str(&B, "premise rank.ti.run %lld", run, 0, 0);
        int32_t n = B.fail ? -1 : jg_ti_atoms(&B, r, run, s0, pre, false, cs);
        for (int32_t q = 0; q < n && !B.fail; q++) { JHyp *h = jb_hyp(&B, o); if (h) h->cons = cs[q]; }
        a = s0;
    }
    int32_t m = r->ti;
    for (int32_t j = 0; j + 1 < m && !B.fail; j++) {          // in none of A_1 .. A_{m-1}
        int32_t n = jg_ti_atoms(&B, r, j, a, post, true, cs);
        if (n > 0) jb_orn(&B, jb_str(&B, "premise rank.ti %lld", j, 0, 0), cs, n);
    }
    int32_t n = B.fail ? -1 : jg_ti_atoms(&B, r, m - 1, a, post, false, cs);
    if (B.fail || what >= n) return jg_fail(g, "out of memory building a ranking VC");
    JObl *o = jg_push(g, L);
    if (!o || !jb_finish(&B, NULL, "rank.ti", (run >= 0 ? 100 * (run + 1) : 0) + what, &cs[what], o)) return jg_fail(g, "out of memory building a VC");
    o->to = H; o->claim = -1;
    return true;
}
static bool jg_ti_vcs(JG *g, JObls *L, const JRank *r, IrBlock *P, int32_t np, IrBlock *H) {
    int32_t na = 2;                                           // the last relation's atoms: each a VC's goal
    for (int32_t q = 0; q < r->nx; q++) na += r->xrel[q] == r->ti - 1;
    for (int32_t run = -1; run < r->ti; run++)
        for (int32_t what = 0; what < na; what++)
            if (!jg_ti_vc(g, L, r, P, np, H, run, what)) return false;
    return true;
}
// BOUNDED UNROLLING (JRank.unroll k): no run of the loop at H takes k trips in a row, so every run
// of it takes fewer than k, and it ends. Its one VC, `rank.unroll` k at the end of the loop's one
// back edge P -> H, is the path P -> H as jg_paths states it (the header's claims about its
// previous entry facts, as for `rank.fall`) k times over, its goal false:
//   - the LAST copy, the trip that ends on the edge, is the path itself: its variables, its
//     hypotheses and what a harness reads for each, unchanged;
//   - an earlier copy i has a variable of its own for each of the path's, but for a value or a
//     version made outside the loop (a parameter; a value or a cell's version from before it),
//     which holds one value while the loop runs: one variable in every copy. A harness reads an
//     earlier copy's own variables as nothing (kind 3, no recipe): they are an earlier trip's;
//   - each copy ends where the next starts: for every version the header makes (a cell the loop
//     writes, whose value a trip uses: jg_paths' pairs), its variable as copy i ends equals its
//     header variable in copy i + 1.
// A run of k trips in a row is a model: each trip ends on the one back edge, so each copy's facts
// are that trip's (the path's VC holds of any trip that ends there, and two copies' own variables
// are only values they need not agree on); a trip after the first starts from what the one before
// ended with; and what was made before the loop is not made again inside it. So a refutation
// shows that every run takes fewer than k trips. A loop of more than one back edge refuses the
// claim (a trip could end on either).
static bool jg_head_live(JG *g, int32_t H, int32_t c, int32_t v);
// s renamed by map into d, its sum ascending again (map is one to one: no two terms merge)
static bool jg_unroll_cons(JG *g, const JCons *s, const int32_t *map, JCons *d) {
    *d = *s; d->t = NULL;
    if (!s->nt) return true;
    if (!(d->t = JG_NEW(g, JTerm, s->nt))) return false;
    for (int32_t a = 0; a < s->nt; a++) {
        JTerm t = s->t[a]; t.var = map[t.var];
        int32_t b = a;
        while (b > 0 && d->t[b - 1].var > t.var) { d->t[b] = d->t[b - 1]; b--; }
        d->t[b] = t;
    }
    return true;
}
static bool jg_unroll_build(JG *g, IrBlock *H, int32_t k, JObl *o) {
    if (k < 2 || k > JRANK_MAXU) return jg_fail(g, "an unroll claim's trip count out of range");
    IrBlock *P = NULL;
    for (IrEdge *pe = H->preds; pe; pe = pe->next) {
        IrBlock *b = pe->block;
        if (g->rpoix[b->id] < 0 || !jg_back_edge(g, b->id, H->id) || b == P) continue;
        if (P) return jg_fail(g, "an unroll claim on a loop of more than one back edge");
        P = b;
    }
    if (!P) return jg_fail(g, "an unroll claim on a loop with no back edge");
    int32_t ni = 0;
    for (IrInstr *i = P->instrs; i; i = i->next) ni++;
    JB B = jb_begin(g, P->id, ni, -1);
    if (B.fail) return jg_fail(g, "out of memory building a VC");   // its arrays are not there
    B.to = H->id;
    const int32_t *in = g->instate + (size_t)H->id * (size_t)g->ncells, *out = g->outstate + (size_t)P->id * (size_t)g->ncells;
    int32_t *pre = JG_NEW(g, int32_t, g->ncells ? g->ncells : 1), *post = JG_NEW(g, int32_t, g->ncells ? g->ncells : 1), nq = 0;
    if (!pre || !post) return jg_fail(g, "out of memory building a VC");
    for (int32_t c = 0; c < g->ncells; c++) {
        int32_t jv = in[c];
        int32_t ck = jg_cell_key(g, c);                       // a field no address names: its PART key
        if (jv < 0 || ck == -1 || g->ver[jv].blk != H->id || g->ver[jv].kind != JV_HEAD || !jg_head_live(g, H->id, c, jv)) continue;
        const IrType *st = g->ver[jv].slot;
        uint8_t tk;
        if (jg_is_int(st)) tk = JTERM_VALUE;
        else if (st && st->kind == IRT_SLICE) tk = JTERM_LEN;  // its length
        else continue;
        pre[nq] = jb_cterm(&B, ck, tk, in, H->id, 0);
        post[nq] = jb_cterm(&B, ck, tk, out, H->id, 0);
        nq++;
    }
    JLT none[1]; JCons g0; JObl po;
    if (B.fail || !jb_cons(&B, none, 0, J_LE, 0, &g0) || !jb_finish(&B, NULL, "rank.unroll", k, &g0, &po))
        return jg_fail(g, "out of memory building a VC");
    // which of the path's variables every copy shares (loc -1), and each other one's index among those
    int32_t nv = po.vc.nvars, nh = po.vc.nhyps, nl = 0;
    const uint8_t *Lh = g->inloop + (size_t)H->id * (size_t)g->nb;
    int32_t *loc = JG_NEW(g, int32_t, nv ? nv : 1);
    if (!loc) return jg_fail(g, "out of memory building a VC");
    for (int32_t x = 0; x < nv; x++) {
        int32_t kd = B.kind[x], key = B.key[x], at = -2;      // the block that makes it; -1 none (a parameter)
        if (kd == 0 || kd == 2) at = key >= 0 && key < g->nv ? g->defblk[key] : -2;
        else if (kd == 1 || kd == 4) at = key >= 0 && key < g->nver ? g->ver[key].blk : -2;
        loc[x] = at == -1 || (at >= 0 && at < g->nb && !Lh[at]) ? -1 : nl++;
    }
    int32_t tv = nv + (k - 1) * nl, th = k * nh + (k - 1) * nq;
    const char **names = JG_NEW(g, const char *, tv ? tv : 1);
    int32_t *vkind = JG_NEW(g, int32_t, tv ? tv : 1), *vkey = JG_NEW(g, int32_t, tv ? tv : 1), *voff = JG_NEW(g, int32_t, tv ? tv : 1);
    int32_t *vaux = JG_NEW(g, int32_t, tv ? tv : 1), *vent = JG_NEW(g, int32_t, tv ? tv : 1), *vente = JG_NEW(g, int32_t, tv ? tv : 1);
    int32_t *vfld = JG_NEW(g, int32_t, tv ? tv : 1); uint8_t *vcur = JG_NEW(g, uint8_t, tv ? tv : 1);
    const IrType **vtype = JG_NEW(g, const IrType *, tv ? tv : 1); const JRecipe **vrec = JG_NEW(g, const JRecipe *, tv ? tv : 1);
    JHyp *hy = JG_NEW(g, JHyp, th ? th : 1); int32_t *hj = JG_NEW(g, int32_t, th ? th : 1);
    const int32_t **hp = JG_NEW(g, const int32_t *, th ? th : 1);
    int32_t *map = JG_NEW(g, int32_t, (size_t)k * (size_t)(nv ? nv : 1));
    if (!names || !vkind || !vkey || !voff || !vaux || !vent || !vente || !vfld || !vcur || !vtype || !vrec || !hy || !hj || !hp || !map)
        return jg_fail(g, "out of memory building a VC");
    for (int32_t x = 0; x < nv; x++) {                         // the last copy's, and the shared: the path's
        names[x] = po.vc.vars[x]; vkind[x] = po.vkind[x]; vkey[x] = po.vkey[x]; voff[x] = po.voff[x]; vaux[x] = po.vaux[x];
        vent[x] = po.vent[x]; vente[x] = po.vente[x]; vfld[x] = po.vfld[x]; vcur[x] = po.vcur[x]; vtype[x] = po.vtype[x]; vrec[x] = po.vrec[x];
    }
    for (int32_t i = 0; i < k; i++)
        for (int32_t x = 0; x < nv; x++) {
            int32_t y = i == k - 1 || loc[x] < 0 ? x : nv + i * nl + loc[x];
            map[(size_t)i * (size_t)nv + (size_t)x] = y;
            if (y < nv) continue;
            size_t ln = strlen(po.vc.vars[x]) + 24;
            char *s = JG_NEW(g, char, ln);
            if (!s) return jg_fail(g, "out of memory building a VC");
            snprintf(s, ln, "%s#t%d", po.vc.vars[x], (int)(i + 1));
            names[y] = s; vkind[y] = 3; vkey[y] = -1; voff[y] = -1; vaux[y] = -1; vent[y] = -1; vente[y] = -1; vfld[y] = -1; vcur[y] = 0;
            vtype[y] = po.vtype[x]; vrec[y] = NULL;
        }
    int32_t h = 0;
    for (int32_t a = 0; a < nh; a++, h++) { hy[h] = po.vc.hyps[a]; hj[h] = po.hjoin[a]; hp[h] = po.hpred[a]; }   // the last trip's
    for (int32_t i = 0; i + 1 < k; i++) {
        const int32_t *mi = map + (size_t)i * (size_t)nv;
        for (int32_t a = 0; a < nh; a++, h++) {
            const JHyp *s = &po.vc.hyps[a]; JHyp *d = &hy[h];
            memset(d, 0, sizeof *d);
            size_t ln = strlen(s->origin) + 32;
            char *og = JG_NEW(g, char, ln);
            if (!og) return jg_fail(g, "out of memory building a VC");
            snprintf(og, ln, "trip %d of %d %s", (int)(i + 1), (int)k, s->origin);
            d->origin = og; d->disj = s->disj; hj[h] = -1; hp[h] = NULL;
            if (!s->disj) { if (!jg_unroll_cons(g, &s->cons, mi, &d->cons)) return jg_fail(g, "out of memory building a VC"); continue; }
            d->ndis = s->ndis;
            if (!(d->dis = JG_NEW(g, JConj, s->ndis))) return jg_fail(g, "out of memory building a VC");
            for (int32_t e = 0; e < s->ndis; e++) {
                d->dis[e].nc = s->dis[e].nc;
                if (!(d->dis[e].c = JG_NEW(g, JCons, s->dis[e].nc ? s->dis[e].nc : 1))) return jg_fail(g, "out of memory building a VC");
                for (int32_t c = 0; c < s->dis[e].nc; c++)
                    if (!jg_unroll_cons(g, &s->dis[e].c[c], mi, &d->dis[e].c[c])) return jg_fail(g, "out of memory building a VC");
            }
        }
    }
    for (int32_t i = 0; i + 1 < k; i++)                        // trip i + 1 starts where trip i ends
        for (int32_t q = 0; q < nq; q++) {
            int32_t a = map[(size_t)i * (size_t)nv + (size_t)post[q]], b = map[(size_t)(i + 1) * (size_t)nv + (size_t)pre[q]];
            if (a == b) continue;
            JHyp *d = &hy[h]; memset(d, 0, sizeof *d);
            char *og = JG_NEW(g, char, 48);
            if (!og || !(d->cons.t = JG_NEW(g, JTerm, 2))) return jg_fail(g, "out of memory building a VC");
            snprintf(og, 48, "trip %d ends where trip %d starts", (int)(i + 1), (int)(i + 2));
            d->origin = og; d->cons.nt = 2; d->cons.op = J_EQ; jg_int(&d->cons.rhs, 0);
            d->cons.t[0].var = a < b ? a : b; jg_int(&d->cons.t[0].coef, 1);
            d->cons.t[1].var = a < b ? b : a; jg_int(&d->cons.t[1].coef, -1);
            hj[h] = -1; hp[h] = NULL; h++;
        }
    *o = po;
    o->vc.vars = names; o->vc.nvars = tv; o->vc.hyps = hy; o->vc.nhyps = h;
    memset(&o->vc.goal, 0, sizeof o->vc.goal); o->vc.goal.op = J_LE; jg_int(&o->vc.goal.rhs, -1);   // false
    o->vkind = vkind; o->vkey = vkey; o->voff = voff; o->vaux = vaux; o->vent = vent; o->vente = vente; o->vfld = vfld;
    o->vcur = vcur; o->vtype = vtype; o->vrec = vrec; o->hjoin = hj; o->hpred = (const int32_t *const *)hp;
    o->to = H; o->claim = -1;
    return true;
}
// The WRITTEN measure (`while c decreasing m`, D-44), read as a ranking claim's one component:
// lowering computes m at the start of the body, under the guard (lower.h, I.74), so m is a sum over
// what the trip starts from: a load of a cell reading the version the header makes or keeps, a value
// fixed at the header (a parameter, a value defined before the loop), a slice's length of either, a
// constant; through `+`, `-`, unary `-` and `*` by a constant under CHECK, and an integer cast that
// keeps the value (as VRA's vra_lin_of reads it). False on anything else.
static bool jg_rank_add(JRank *r, int32_t key, uint8_t tk, __int128 k) {
    for (int32_t i = 0; i < r->nt; i++) if (r->key[i] == key && r->tk[i] == tk) { r->coef[0][i] += k; return true; }
    if (r->nt == JRANK_MAXT) return false;
    r->key[r->nt] = key; r->tk[r->nt] = tk; r->coef[0][r->nt] = k; r->nt++;
    return true;
}
// a * b into *out, refused (false) when it would pass 2^100 in magnitude: a measure's coefficients
// stay far inside __int128, whose overflow would be undefined in the generator itself
static bool jg_mul_ok(__int128 a, __int128 b, __int128 *out) {
    const __int128 lim = (__int128)1 << 100;
    __int128 ua = a < 0 ? -a : a, ub = b < 0 ? -b : b;
    if (ua > lim || ub > lim || (ub != 0 && ua > lim / ub)) return false;
    *out = a * b; return true;
}
// A QUOTIENT fixed at header b: a division by a nonzero constant (a signed one checked: it exists only
// where it completes) of a value fixed at b. Every trip computes it from the same operands, so it is
// one value before and after a trip, wherever in the loop it is made: a written measure's term.
static bool jg_fixed_quot(JG *g, int32_t b, int32_t key) {
    IrInstr *d = key >= 0 && key < g->nv ? g->def[key] : NULL;
    __int128 c;
    if (!d || (d->op != IR_SDIV && d->op != IR_UDIV) || d->n_operands < 2 || !jg_is_int(d->result->type)) return false;
    if (d->op == IR_SDIV && (d->wrap != IR_WRAP_CHECK || d->unchecked)) return false;
    return jg_const_of(g, d->operands[1], &c) && c != 0 && d->operands[0] && jg_term_ok(g, b, d->operands[0]->id, JTERM_VALUE);
}
static bool jg_measure_lin(JG *g, IrBlock *H, IrValue *v, __int128 k, JRank *r, int depth) {
    const __int128 big = (__int128)1 << 66;
    if (!v || v->id < 0 || v->id >= g->nv || depth > 16 || k > big || k < -big) return false;
    const int32_t *row = g->instate + (size_t)H->id * (size_t)g->ncells;
    if (g->loadver[v->id] >= 0) {                              // a load: the version the trip starts from
        int32_t ver = g->loadver[v->id], c = g->ver[ver].cell;
        return row[c] == ver && jg_is_int(g->cty[c]) && jg_rank_add(r, g->cellv[c]->id, JTERM_VALUE, k);
    }
    IrInstr *d = g->def[v->id];
    if (!d || jg_term_ok(g, H->id, v->id, JTERM_VALUE) || jg_fixed_quot(g, H->id, v->id))
        return jg_is_int(v->type) && jg_rank_add(r, v->id, JTERM_VALUE, k);
    __int128 c;
    switch (d->op) {
        case IR_CONST: {
            __int128 kc;
            if (!jg_is_int(v->type) || !jg_mul_ok(k, jg_const(d), &kc)) return false;
            r->c0[0] += kc;                                    // each term <= 2^100, at most 2^16 of them
            return r->c0[0] <= big && r->c0[0] >= -big;
        }
        case IR_ADD: case IR_SUB:
            if (d->wrap != IR_WRAP_CHECK || d->unchecked || d->n_operands < 2) return false;
            return jg_measure_lin(g, H, d->operands[0], k, r, depth + 1) &&
                   jg_measure_lin(g, H, d->operands[1], d->op == IR_ADD ? k : -k, r, depth + 1);
        case IR_NEG:
            if (d->wrap != IR_WRAP_CHECK || d->unchecked || d->n_operands < 1) return false;
            return jg_measure_lin(g, H, d->operands[0], -k, r, depth + 1);
        case IR_MUL:
            if (d->wrap != IR_WRAP_CHECK || d->unchecked || d->n_operands < 2) return false;
            for (int q = 0; q < 2; q++) {
                __int128 kc;
                if (jg_const_of(g, d->operands[q], &c))
                    return jg_mul_ok(k, c, &kc) && jg_measure_lin(g, H, d->operands[1 - q], kc, r, depth + 1);
            }
            return false;
        case IR_CAST: {
            const IrType *st = d->n_operands ? d->operands[0]->type : NULL, *dt = v->type;
            if (!st || !dt || st->kind != IRT_INT || dt->kind != IRT_INT || st->bits > dt->bits) return false;
            if (st->is_signed && !dt->is_signed) return false;
            if (!st->is_signed && dt->is_signed && st->bits >= dt->bits) return false;
            return jg_measure_lin(g, H, d->operands[0], k, r, depth + 1);
        }
        case IR_SLICE_LEN: {
            IrValue *sv = d->n_operands ? d->operands[0] : NULL;
            if (!sv || sv->id < 0 || sv->id >= g->nv) return false;
            if (g->loadver[sv->id] >= 0) {                     // a slice cell's length, as the trip starts
                int32_t ver = g->loadver[sv->id], sc = g->ver[ver].cell;
                return row[sc] == ver && jg_rank_add(r, g->cellv[sc]->id, JTERM_LEN, k);
            }
            return jg_term_ok(g, H->id, sv->id, JTERM_LEN) && jg_rank_add(r, sv->id, JTERM_LEN, k);
        }
        default: return false;
    }
}
// A COUNTER's ranking at H (s22): the header tests `load(c) < hi` or `<=` into its loop, c a
// counter whose every trip raises it (jg_counter's `step`); `hi - c`, plus 1 for `<=`, on every back edge.
static bool jg_counter_rank(JG *g, IrBlock *H, JRank *r) {
    if (H->term.kind != IR_TERM_BR_COND || !H->term.cond || H->term.cond->id < 0 || H->term.cond->id >= g->nv) return false;
    IrInstr *ic = g->def[H->term.cond->id];
    const uint8_t *L = g->inloop + (size_t)H->id * (size_t)g->nb;
    if (!ic || ic->op != IR_ICMP || ic->n_operands < 2 || !H->term.a || !H->term.b || !L[H->term.a->id] || L[H->term.b->id]) return false;
    IrCmp p = ic->aux.cmp;
    if (p != IR_CMP_SLT && p != IR_CMP_ULT && p != IR_CMP_SLE && p != IR_CMP_ULE) return false;
    IrValue *iv = ic->operands[0];
    IrInstr *ld = iv && iv->id >= 0 && iv->id < g->nv ? g->def[iv->id] : NULL;
    if (!ld || ld->op != IR_LOAD || ld->n_operands < 1 || !ld->operands[0] || ld->operands[0]->id < 0 || ld->operands[0]->id >= g->nv) return false;
    int32_t c = g->cell[ld->operands[0]->id];
    if (c < 0 || !jg_counter(g, H->id, c, true)) return false;
    memset(r, 0, sizeof *r);
    r->blk = H->id; r->fn = g->f; r->ncomp = 1;
    if (!jg_measure_lin(g, H, ic->operands[1], 1, r, 0) || !jg_measure_lin(g, H, iv, -1, r, 0)) return false;
    if (p == IR_CMP_SLE || p == IR_CMP_ULE) r->c0[0] += 1;
    for (IrEdge *pe = H->preds; pe; pe = pe->next) {
        int32_t P = pe->block->id;
        if (g->rpoix[P] < 0 || !jg_back_edge(g, P, H->id)) continue;
        bool again = false;
        for (int32_t e = 0; e < r->nedge; e++) again |= r->from[e] == P;
        if (again) continue;
        if (r->nedge == JRANK_MAXE) return false;
        r->from[r->nedge] = P; r->fall[r->nedge] = 0; r->nedge++;
    }
    return r->nedge > 0;
}
// A loop's termination is owed where VRA owes it (vra.h, D-44): at every loop header, unless the
// function declares `diverge` and the loop has no written measure. With a ranking claim at the
// header, on each back edge P -> H at the end of P, the edge's condition and the header's claims
// about its previous entry facts (as for `inv.keep`), with j* the component the claim says falls
// there: `rank.keep` for each component before j*, `rank.fall` and `rank.bound` for j*. That is
// a lexicographic ranking function (ADFG): each trip lowers the tuple, which is bounded below where
// it falls. With none, `outside`: the judge proves no termination it is not shown. A ranking claim
// the generator cannot state, or one that leaves a back edge out, refuses the function. A claim of
// BOUNDED UNROLLING (JRank.unroll) owes `rank.unroll` instead (jg_unroll_build).
static bool jg_rank_obligations(JG *g, JObls *L, const JRank *rk, int32_t nrk) {
    const __int128 big = (__int128)1 << 66;
    // a ranking claim names its function: a block id alone means a block in every function
    for (int32_t k = 0; k < nrk; k++) if (!rk[k].fn) return jg_fail(g, "a ranking claim with no function");
    for (int32_t r0 = 0; r0 < g->nrpo; r0++) {
        IrBlock *H = g->blk[g->rpo[r0]];
        if (!H->is_loop_header || (g->f->may_diverge && !H->has_measure)) continue;
        const JRank *r = NULL;
        for (int32_t k = 0; k < nrk; k++) {
            if (rk[k].blk != H->id || rk[k].fn != g->f) continue;
            if (r) return jg_fail(g, "two ranking claims at one loop header");
            r = &rk[k];
        }
        // a WRITTEN measure is what is owed, `measure.fall` and `measure.bound` on every back edge
        // (E082 where it fails); a ranking claim proposed for the loop is not needed, and not read
        JRank mr; bool measure = H->has_measure;
        if (measure) {
            memset(&mr, 0, sizeof mr);
            mr.blk = H->id; mr.fn = g->f; mr.ncomp = 1;
            if (!H->measure_val || !jg_measure_lin(g, H, H->measure_val, 1, &mr, 0)) {
                if (!jg_outside(g, L, NULL, H->id, 0, "measure.fall", "a written measure the generator cannot read as a sum")) return false;
                continue;
            }
            for (IrEdge *pe = H->preds; pe; pe = pe->next) {
                IrBlock *P = pe->block;
                if (g->rpoix[P->id] < 0 || !jg_back_edge(g, P->id, H->id)) continue;
                bool again = false;
                for (int32_t e2 = 0; e2 < mr.nedge; e2++) if (mr.from[e2] == P->id) again = true;
                if (again) continue;
                if (mr.nedge == JRANK_MAXE) { if (!jg_outside(g, L, NULL, H->id, 0, "measure.fall", "a written measure on a loop of too many back edges")) return false; measure = false; break; }
                mr.from[mr.nedge] = P->id; mr.fall[mr.nedge] = 0; mr.nedge++;
            }
            if (!measure) continue;
            r = &mr;                                           // a constant measure (no terms) cannot fall
        }
        // none proposed: a COUNTER's own (s22, spec 12's `for` loops end), `hi - c` where the header
        // tests c < hi (`+ 1` for c <= hi) and each trip raises c (jg_counter's `step`), hi read as a
        // written measure is (jg_measure_lin), so fixed at the header; owed as any ranking claim
        JRank cr;
        if (!r && !measure && jg_counter_rank(g, H, &cr)) r = &cr;
        if (!r) { if (!jg_outside(g, L, NULL, H->id, 0, "rank.fall", "no ranking function proposed for this loop")) return false; continue; }
        if (r->unroll) {                                       // no run takes r->unroll trips in a row
            if (r->ncomp || r->nt || r->nedge || r->nreg || r->nle || r->npre || r->ti || jg_cross_any(r)) return jg_fail(g, "an unroll claim with rows, terms or edges");
            JObl uo, *o;
            if (!jg_unroll_build(g, H, r->unroll, &uo)) return false;
            if (!(o = jg_push(g, L))) return jg_fail(g, "out of memory building a VC");
            *o = uo;
            continue;
        }
        if (r->ncomp < 1 || r->ncomp > JRANK_MAXC || r->nedge < 0 || r->nedge > JRANK_MAXE)
            return jg_fail(g, "a ranking claim of no components, or of more than it may have");
        if (r->nle != 0) return jg_fail(g, "a loop's ranking claim lists calls (a recursion's measure does)");
        // a CONSTANT one (no terms), written or proposed, falls on no edge that is ever taken: it is
        // how a loop whose back edges are dead (`while false`, a fixed guard) is shown to end
        if (r->nt != 0 && !jg_claim_shape(g, r->key, r->tk, NULL, r->nt, JRANK_MAXT)) return false;
        for (int32_t i = 0; i < r->nt; i++) {                  // a term's argument: a MOD's k alone (s27), a GHOST's index (s31)
            if (r->tk[i] == JTERM_GHOST) {
                const JGhosts *G = jg_ghosts(g, H->id);
                if (!G || r->targ[i] < 0 || r->targ[i] >= G->n || r->key[i] != g->cellv[G->m[r->targ[i]].c[0]]->id)
                    return jg_fail(g, "a ranking claim's GHOST term of no ghost of its header");
                for (int32_t j = 0; j < i; j++) if (r->tk[j] == JTERM_GHOST && r->targ[j] == r->targ[i]) return jg_fail(g, "a ranking claim naming one ghost twice");
                continue;
            }
            if (r->tk[i] != JTERM_MOD ? r->targ[i] != 0 : r->targ[i] < 2 || r->targ[i] > JTERM_MODMAX)
                return jg_fail(g, "a ranking claim's term argument out of range, or on a kind that takes none");
            if (r->tk[i] == JTERM_MOD && !jg_mod_ok(g, H->id, r->key[i]))
                return jg_fail(g, "a ranking claim's MOD term of no integer cell with a version at its header and back edges");
        }
        for (int32_t i = 0; i < r->nt; i++)                    // a written measure's: a fixed quotient too
            if (r->tk[i] != JTERM_MOD && r->tk[i] != JTERM_GHOST && !jg_term_ok(g, H->id, r->key[i], r->tk[i]) && !(r == &mr && r->tk[i] == JTERM_VALUE && jg_fixed_quot(g, H->id, r->key[i])) &&
                !(r->tk[i] == JTERM_ENTRY && jg_entry_ok(g, H->id, r->key[i])))   // ENTRY: fixed in the loop
                return jg_fail(g, "a ranking claim's term is not a cell or a value fixed at its header");
        for (int32_t j = 0; j < r->ncomp; j++) {
            if (r->c0[j] > big || r->c0[j] < -big) return jg_fail(g, "a ranking claim's constant out of range");
            for (int32_t i = 0; i < r->nt; i++)
                if (r->coef[j][i] > big || r->coef[j][i] < -big) return jg_fail(g, "a ranking claim's coefficient out of range");
        }
        // its components: a row, or a row and the rows after it that continue its MAX (cont 1) or
        // MIN (2), one kind per component; nc of them
        int32_t nc = 0; bool grp = false;
        for (int32_t j = 0; j < r->ncomp; j++) {
            int32_t k = r->cont[j];
            if (k > 2 || (j == 0 && k) || (k && r->cont[j - 1] && r->cont[j - 1] != k)) return jg_fail(g, "a ranking claim's max or min of rows out of shape");
            nc += !k; grp |= k != 0;
        }
        // a PIECEWISE one (JRank.nreg): its fields as jg_regions_bad checks them, every edge free
        const char *rb = jg_regions_bad(r);
        if (rb) return jg_fail(g, rb);
        // a TRANSITION INVARIANT (JRank.ti): a row per relation, nothing else, every edge free
        if (!r->ti && r->nx) return jg_fail(g, "cross atoms with no transition invariant");
        for (int32_t q = r->nx; q < JRANK_MAXX; q++)                 // whatever the claim: none read, none stray
            if (r->xrel[q] || r->xa[q] || r->xb[q] || r->xk[q]) return jg_fail(g, "a transition invariant claim's cross atom past its count");
        if (r->ti) {
            if (r->ti < 2 || r->ti > JRANK_MAXC || r->ti > r->ncomp || r->nreg || r->npre || r->nx > JRANK_MAXX)
                return jg_fail(g, "a transition invariant claim out of shape");
            for (int32_t q = 0; q < r->nx; q++)
                if (r->xrel[q] >= r->ti || r->xa[q] >= r->ncomp || r->xb[q] >= r->ncomp || r->xk[q] > big || r->xk[q] < -big)
                    return jg_fail(g, "a transition invariant claim's cross atom out of range");
            for (int32_t j = 0; j < r->ncomp; j++) if (r->cont[j]) return jg_fail(g, "a transition invariant claim's row in a max or min of rows");
            for (int32_t e = 0; e < r->nedge; e++) if (r->fall[e] != -1) return jg_fail(g, "a transition invariant claim with a fixed falling component");
        }
        for (int32_t e = 0; r->nreg && e < r->nedge; e++) if (r->fall[e] != -1) return jg_fail(g, "a piecewise ranking claim with a fixed falling component");
        for (int32_t e = 0; e < r->nedge; e++) {
            if (r->fall[e] < -1 || r->fall[e] >= nc) return jg_fail(g, "a ranking claim's falling component out of range");
            if (r->fall[e] >= 0 && grp) return jg_fail(g, "a ranking claim with a max or min of rows and a fixed falling component");
            bool is = false;
            for (IrEdge *pe = H->preds; pe; pe = pe->next)
                if (pe->block->id == r->from[e] && g->rpoix[r->from[e]] >= 0 && jg_back_edge(g, r->from[e], H->id)) is = true;
            if (!is) return jg_fail(g, "a ranking claim names an edge that is no back edge of its loop");
            for (int32_t e2 = 0; e2 < e; e2++) if (r->from[e2] == r->from[e]) return jg_fail(g, "a ranking claim names one back edge twice");
        }
        for (IrEdge *pe = H->preds; pe; pe = pe->next) {
            IrBlock *P = pe->block;
            if (g->rpoix[P->id] < 0 || !jg_back_edge(g, P->id, H->id)) continue;
            bool again = false;
            for (IrEdge *e2 = H->preds; e2 != pe; e2 = e2->next) if (e2->block == P) again = true;
            if (again) continue;
            int32_t e = -1;
            for (int32_t k = 0; k < r->nedge; k++) if (r->from[k] == P->id) e = k;
            if (e < 0) return jg_fail(g, "a back edge the ranking claim does not name");
            int32_t np = 0;
            for (IrInstr *i = P->instrs; i; i = i->next) np++;
            int32_t fall = r->fall[e];
            // a FREE edge (fall -1): its trips may lower different components, one per path; owed
            // the lexicographic decrease itself (jg_lex_vcs). Then a run lowers, at its least
            // component falling infinitely often, a value bounded below while every component
            // before it stays: ADFG's argument, for any function of the state, so for a MAX or MIN
            // of rows too. A PIECEWISE ranking's edges are all free (jg_region_vcs)
            if (r->ti ? !jg_ti_vcs(g, L, r, P, np, H) : r->nreg ? !jg_region_vcs(g, L, r, P, np, H) : fall < 0 && !jg_lex_vcs(g, L, r, P, np, H, 0, r->ncomp, -1, 0)) return false;
            // a FIXED edge (fall j >= 0): components 0 .. j - 1 kept (`rank.keep` j), j fallen by 1
            // at least (`rank.fall` j) and >= 0 before (`rank.bound` j), each one row's atom, no
            // premise (a max or min of rows is a transition invariant's, fd_max_as_ti)
            for (int32_t j = 0; j <= fall; j++)
                for (int what = j < fall ? 0 : 1; what <= (j < fall ? 0 : 2); what++) {
                    JB B = jb_begin(g, P->id, np, -1);
                    if (B.fail) return jg_fail(g, "out of memory building a VC");   // its arrays are not there
                    B.to = H->id;
                    int32_t pre[JRANK_MAXT], post[JRANK_MAXT];
                    jb_rank_terms(&B, r, H, P, pre, post);
                    JCons goal;
                    if (B.fail || !jg_rank_goal(&B, r, j, pre, post, what, &goal)) return jg_fail(g, "out of memory building a ranking VC");
                    JObl *o = jg_push(g, L);
                    const char *kind = measure ? (what == 1 ? "measure.fall" : "measure.bound")
                                               : what == 0 ? "rank.keep" : what == 1 ? "rank.fall" : "rank.bound";
                    if (!o || !jb_finish(&B, NULL, kind, j, &goal, o)) return jg_fail(g, "out of memory building a VC");
                    o->to = H; o->claim = -1;                // an obligation: a ranking claim is never a fact
                }
        }
    }
    return true;
}

// ── RECURSION: a function's termination at the calls that may close a cycle through it ──────
// Owed where VRA owes it (vra.h, D-44): a function on a recursion cycle of the module's call graph
// (src/ir/callgraph.h, the set VRA reads too: a direct call to the callee named, an indirect one to
// every address-taken function of its arity), unless it declares `diverge` and writes no
// `decreasing`. Its measure is a ranking claim at its ENTRY (JRANK_ENTRY): one component over its
// integer parameters, or their slices' lengths, as it was entered. At each call that may reach a
// function of its component, under the facts at the call: the callee's measure at the call's
// arguments falls below the caller's at entry (`rec.fall`) and the caller's is non-negative
// (`rec.bound`), or at a call the caller's measure lists it does not rise above it (`rec.le`). The
// listed calls of the whole component close no cycle (jg_rec_cut), so every cycle of calls falls at
// one call at least: spec 12's constraint (`a -> b(n - 1) -> c(n) -> a`, only b -> c listed). Then
// along a chain of activations in the component the measure never rises, and at each falling call
// it is at least 0 and drops by 1 or more: the values at the falling calls, which an endless chain
// meets endlessly, would be an endless decreasing sequence of naturals, read in Z as every fact is.
// A listed call owes no bound (s24, TCW's B3: calc's depth guard `65 - depth` is negative at the
// listed calls where depth passed 64): max(0, m + 1) is then a measure of spec 12's own form, at
// least 0 at every call, falling at each falling call and not rising at the others. A
// self-recursion's measure may have several rows (c42): a tuple, a MAX or MIN of rows among its
// components, every call FREE and owing the lexicographic decrease
// (`rec.lex`, jgk_rec_lex); or regions (c43), owing c38's `rec.cover`, `rec.region` and `rec.lex`
// at each call; refused in a mutual recursion (v1). A
// call through a pointer that may close the cycle, or a member with no measure, is `outside` there.
// A measure the generator cannot state (a term no parameter of its function, a second one for the
// same function) refuses the function. No test of the function's KIND: every lowered body is a
// `func`, and under authority the effect row's `diverge` is read from the row alone (Main Compiler
// Work): an accepted program has every loop and recursion obligation of a function without it
// proved, which holds only if this is owed at every function on a cycle the row does not exempt,
// and an `outside` here refuses.
static const JRank *jg_entry_rank(JG *g, const JRank *rk, int32_t nrk, const IrFunc *h, bool *bad) {
    const JRank *r = NULL; *bad = false;
    for (int32_t k = 0; k < nrk; k++) {
        if (rk[k].blk != JRANK_ENTRY || rk[k].fn != h) continue;
        if (r) { *bad = true; jg_fail(g, "two measures for one function's recursion"); return NULL; }
        r = &rk[k];
    }
    if (!r) return NULL;
    // its listed calls are jg_rec_cut's to check, over the whole component (this function's own
    // too); its edges are not read (the finder fills them as for a loop: they mean nothing here).
    // Its rows: one component, or (c42) several, a MAX or MIN of rows among them (JRank.cont, as a
    // loop's), in regions (c43, as a loop's: jg_regions_bad); every field checked (I.197)
    const __int128 big = (__int128)1 << 66;
    const char *why = NULL;
    if (r->ncomp < 1 || r->ncomp > JRANK_MAXC || r->nt < 0 || r->nt > JRANK_MAXT) why = "a recursion's measure of no rows, or of more than it may have";
    if (!why) why = jg_regions_bad(r);
    if (!why && r->npre) why = "a recursion's measure with a prefix before its regions";
    if (!why && r->ti) why = "a recursion's measure that is a transition invariant";
    if (!why && jg_cross_any(r)) why = "a recursion's measure with cross atoms";
    for (int32_t j = 0; !why && j < r->ncomp; j++) {
        uint8_t k = r->cont[j];
        if (k > 2 || (j == 0 && k) || (k && j >= 2 && r->cont[j - 1] && r->cont[j - 1] != k)) why = "a recursion's measure's max or min of rows out of shape";
        if (!why && (r->c0[j] > big || r->c0[j] < -big)) why = "a recursion's measure's constant out of range";
        for (int32_t i = 0; !why && i < r->nt; i++)
            if (r->coef[j][i] > big || r->coef[j][i] < -big) why = "a recursion's measure's coefficient out of range";
    }
    for (int32_t i = 0; !why && i < r->nt; i++) {
        int pk = jg_param_at(h, r->key[i]);
        const IrParam *pp = h->params;
        for (int q = 0; q < pk && pp; q++) pp = pp->next;
        bool ok = pk >= 0 && pp && pp->value && jg_term_kind(pp->value->type, r->tk[i]);
        for (int32_t j = 0; ok && j < i; j++) ok = r->key[j] != r->key[i] || r->tk[j] != r->tk[i];
        if (!ok) why = "a recursion's measure is not over its function's parameters";
        if (!why && r->targ[i] != 0) why = "a recursion's measure's term argument (v1: a MOD term is a loop ranking's only)";
    }
    if (why) { *bad = true; jg_fail(g, why); return NULL; }
    return r;
}
// The value of h's parameter `key` at the call `c` (an argument), or at h's own entry.
static IrValue *jg_param_value(const IrFunc *h, int32_t key) {
    for (IrParam *p = h->params; p; p = p->next) if (p->value && p->value->id == key) return p->value;
    return NULL;
}
// what: 0 `rec.fall` m_t(args) - m_f <= -1, 1 `rec.bound` -m_f <= 0, 2 `rec.le` m_t(args) - m_f <= 0
// (each with its constants moved right)
typedef struct { const JRank *r, *rt; const IrFunc *f, *t; int what; } JRecArg;
static bool jgk_rec(JB *B, IrInstr *at, void *arg, JCons *goal) {
    JRecArg *a = arg; JLT t[2 * JRANK_MAXT]; int n = 0;
    __int128 rhs = a->what == 1 ? a->r->c0[0] : (a->what == 0 ? -1 : 0) - a->rt->c0[0] + a->r->c0[0];
    if (a->what != 1)                                           // the callee's measure at the arguments
        for (int32_t i = 0; i < a->rt->nt; i++) {
            if (a->rt->coef[0][i] == 0) continue;
            int pk = jg_param_at(a->t, a->rt->key[i]), base = at->aux.callee ? 0 : 1;   // op[0]: the pointer
            // a call's arguments match its callee's parameters (the front end refuses a call of
            // another arity; a pointer's targets have its arity, callgraph.h), so this refusal is
            // unreachable: kept, fail closed
            if (pk < 0 || base + pk >= at->n_operands) return false;
            IrValue *av = at->operands[base + pk];
            t[n].var = a->rt->tk[i] == JTERM_LEN ? jb_len(B, av) : jb_val(B, av); t[n].c = a->rt->coef[0][i]; n++;
        }
    for (int32_t i = 0; i < a->r->nt; i++) {                    // less the caller's at its entry
        if (a->r->coef[0][i] == 0) continue;
        IrValue *pv = jg_param_value(a->f, a->r->key[i]);
        if (!pv) return false;
        t[n].var = a->r->tk[i] == JTERM_LEN ? jb_len(B, pv) : jb_val(B, pv); t[n].c = -a->r->coef[0][i]; n++;
    }
    return jb_cons(B, t, n, J_LE, rhs, goal);
}
// A measure of several components or a MAX or MIN of rows (c42) at a call of its own function:
// every call is FREE, owing the lexicographic decrease (jb_lex_vc, `rec.lex` q) from the caller's
// parameters at entry (pre) to the arguments (post), a MAX or MIN the exact fresh value of c41.
// A chain of activations is then a sequence of entry states, each step a call's relation, along
// which c35's argument holds as along a loop's trips.
// A call's terms: before, f's parameters as it was entered; after, the call's arguments for them.
static bool jb_call_terms(JB *B, IrInstr *at, const JRank *r, const IrFunc *f, int32_t *pre, int32_t *post) {
    int base = at->aux.callee ? 0 : 1;                          // op[0]: the pointer
    for (int32_t i = 0; i < r->nt; i++) {
        IrValue *pv = jg_param_value(f, r->key[i]);
        int pk = jg_param_at(f, r->key[i]);
        if (!pv || pk < 0 || base + pk >= at->n_operands) return false;   // as jgk_rec: fail closed
        IrValue *av = at->operands[base + pk];
        bool len = r->tk[i] == JTERM_LEN;
        pre[i] = len ? jb_len(B, pv) : jb_val(B, pv);
        post[i] = len ? jb_len(B, av) : jb_val(B, av);
    }
    return true;
}
// what: 0 `rec.lex` q over the whole tuple (no regions); in regions (c43, jg_region_vcs's at a call)
// 1 `rec.cover` a, 2 `rec.region` (k, l), 3 `rec.lex` q of region k's tuple under G_k before and after
typedef struct { const JRank *r; const IrFunc *f; int what; int32_t a, k, l, q; } JRecLexArg;
static bool jgk_rec_lex(JB *B, IrInstr *at, void *arg, JCons *goal) {
    JRecLexArg *x = arg; int32_t pre[JRANK_MAXT], post[JRANK_MAXT];
    const JRank *r = x->r;
    if (!jb_call_terms(B, at, r, x->f, pre, post)) return false;
    switch (x->what) {
        case 0: return jb_lex_vc(B, r, pre, post, 0, r->ncomp, x->q, goal);
        case 1: return jb_cover_vc(B, r, pre, x->a, goal);
        case 2: return jb_region_pair_vc(B, r, pre, post, x->k, x->l, goal);
        case 3:
            jb_region_premises(B, r, x->k, pre, false, 0); jb_region_premises(B, r, x->k, post, true, 0);
            return !B->fail && jb_lex_vc(B, r, pre, post, r->reg[x->k].t0, r->reg[x->k].nt, x->q, goal);
        default: return false;
    }
}
// The functions a call listed in u's measure reaches (u is function ku of the call graph): the
// instruction at (blk, idx) of u, a call into u's component, direct or through a pointer (every
// target there, at most cap). The count, or -1 for anything else.
enum { JREC_MAXT = 16 };
static int jg_rec_listed(const IrCallGraph *cg, int ku, const IrFunc *u, int32_t blk, int32_t idx, int *out, int cap) {
    for (IrBlock *b = u->blocks; b; b = b->next) {
        if (b->id != blk) continue;
        int32_t k = 0;
        for (IrInstr *i = b->instrs; i; i = i->next, k++) {
            if (k != idx) continue;
            if (i->op != IR_CALL) return -1;
            int nt = ir_cg_call_targets(cg, ku, i, true, out, cap);
            return nt >= 1 && nt <= cap ? nt : -1;
        }
        return -1;
    }
    return -1;
}
// Spec 12's cut, over function kf's whole component: the calls its measures list (`rec.le`) close
// no cycle, so every cycle falls at one call at least. Each listed call must be a call into the
// component, direct or through a pointer (an edge to each of its targets there); the graph they
// make is then reduced by its sources (Kahn), and a member left is on a cycle of listed calls: the
// claim is refused. Every member checks the whole component, so a bad list refuses them all. A
// self-call listed is a cycle of one.
static bool jg_rec_cut(JG *g, const JRank *rk, int32_t nrk, const IrCallGraph *cg, int kf) {
    int32_t nm = 0, ne = 0;
    int32_t *loc = JG_NEW(g, int32_t, cg->n);                 // call-graph index -> member, or -1
    if (!loc) return jg_fail(g, "out of memory");
    for (int j = 0; j < cg->n; j++) loc[j] = cg->comp[j] == cg->comp[kf] ? nm++ : -1;
    int32_t *off = JG_NEW(g, int32_t, nm + 1), *indeg = JG_NEW(g, int32_t, nm), *q = JG_NEW(g, int32_t, nm);
    if (!off || !indeg || !q) return jg_fail(g, "out of memory");
    for (int32_t c = 0; c <= nm; c++) off[c] = 0;
    for (int32_t k = 0; k < nrk; k++) {                        // how many calls each member lists
        if (rk[k].blk != JRANK_ENTRY || rk[k].nle == 0) continue;
        if (rk[k].nle < 0 || rk[k].nle > JRANK_MAXL) return jg_fail(g, "a recursion's measure with its listed calls out of range");
        int ku = ir_cg_index(cg, rk[k].fn);
        if (ku >= 0 && loc[ku] >= 0) { off[loc[ku] + 1] += rk[k].nle * JREC_MAXT; ne += rk[k].nle * JREC_MAXT; }
    }
    if (ne == 0) return true;
    int32_t *to = JG_NEW(g, int32_t, ne), *at = JG_NEW(g, int32_t, nm);
    if (!to || !at) return jg_fail(g, "out of memory");
    for (int32_t c = 0; c < nm; c++) { off[c + 1] += off[c]; at[c] = off[c]; indeg[c] = 0; }
    for (int32_t k = 0; k < nrk; k++) {
        if (rk[k].blk != JRANK_ENTRY || rk[k].nle == 0) continue;
        int ku = ir_cg_index(cg, rk[k].fn);
        if (ku < 0 || loc[ku] < 0) continue;
        for (int32_t m = 0; m < rk[k].nle; m++) {
            int tg[JREC_MAXT], nt = jg_rec_listed(cg, ku, rk[k].fn, rk[k].le_blk[m], rk[k].le_idx[m], tg, JREC_MAXT);
            if (nt < 0) return jg_fail(g, "a recursion's measure lists what is not a call that may close its cycle");
            for (int q2 = 0; q2 < nt; q2++) { to[at[loc[ku]]++] = loc[tg[q2]]; indeg[loc[tg[q2]]]++; }
        }
    }
    int32_t head = 0, tail = 0;
    for (int32_t c = 0; c < nm; c++) if (indeg[c] == 0) q[tail++] = c;
    while (head < tail) {
        int32_t c = q[head++];
        for (int32_t e = off[c]; e < at[c]; e++) if (--indeg[to[e]] == 0) q[tail++] = to[e];   // the edges written
    }
    if (tail < nm) return jg_fail(g, "the calls a recursion's measures list as not falling close a cycle (spec 12: every cycle falls at one call)");
    return true;
}
// Is the call at (blk, idx) one f's measure lists?
static bool jg_rec_is_listed(const JRank *r, int32_t blk, int32_t idx) {
    for (int32_t m = 0; m < r->nle; m++) if (r->le_blk[m] == blk && r->le_idx[m] == idx) return true;
    return false;
}
// A WRITTEN function measure (I.206), read from the ghost tree the lowering states over h's entry
// parameters (IrFunc.measure_val, a block outside the CFG): a linear form over h's integer
// parameters and its slice parameters' lengths, through constants, checked `+`, `-` (unary minus
// is 0 - x) and `*` by a constant. Each arithmetic node's form is kept with its type: the measure
// is WELL-DEFINED where every node is within its type's bits (a refinement is no part of what the
// arithmetic computes). Anything else, `/` and `%` among them, is no sum.
typedef struct { int32_t nt; int32_t key[JRANK_MAXT]; uint8_t tk[JRANK_MAXT]; __int128 coef[JRANK_MAXT], c0; const IrType *type; } JGForm;
enum { JGHOST_MAXN = 32 };
typedef struct { JGForm root; JGForm node[JGHOST_MAXN]; int nn; } JGhost;
static bool jgf_axpy(JGForm *r, const JGForm *a, __int128 k) {      // r += k * a, each number checked
    const __int128 big = (__int128)1 << 66;
    __int128 kc;
    if (!jg_mul_ok(k, a->c0, &kc)) return false;
    r->c0 += kc;
    if (r->c0 > big || r->c0 < -big) return false;
    for (int32_t i = 0; i < a->nt; i++) {
        int32_t j = 0;
        while (j < r->nt && !(r->key[j] == a->key[i] && r->tk[j] == a->tk[i])) j++;
        if (j == r->nt) {
            if (r->nt == JRANK_MAXT) return false;
            r->key[j] = a->key[i]; r->tk[j] = a->tk[i]; r->coef[j] = 0; r->nt++;
        }
        if (!jg_mul_ok(k, a->coef[i], &kc)) return false;
        r->coef[j] += kc;
        if (r->coef[j] > big || r->coef[j] < -big) return false;
    }
    return true;
}
static bool jg_ghost_form(const IrFunc *h, IrValue *v, JGhost *G, JGForm *out, int depth) {
    memset(out, 0, sizeof *out);
    if (!v || !v->type || depth > 64) return false;
    out->type = v->type;
    for (const IrParam *p = h->params; p; p = p->next)
        if (p->value == v) {
            if (v->type->kind != IRT_INT) return false;
            out->nt = 1; out->key[0] = v->id; out->tk[0] = JTERM_VALUE; out->coef[0] = 1;
            return true;
        }
    IrInstr *d = NULL;
    for (IrInstr *i = h->measure_blk ? h->measure_blk->instrs : NULL; i && !d; i = i->next) if (i->result == v) d = i;
    if (!d) return false;
    switch (d->op) {
        case IR_CONST:
            if (v->type->kind != IRT_INT) return false;
            out->c0 = jg_const(d);
            return true;
        case IR_SLICE_LEN: {                                   // a slice parameter's length
            IrValue *sv = d->n_operands ? d->operands[0] : NULL;
            for (const IrParam *p = h->params; p && sv; p = p->next)
                if (p->value == sv && sv->type && sv->type->kind == IRT_SLICE) {
                    out->nt = 1; out->key[0] = sv->id; out->tk[0] = JTERM_LEN; out->coef[0] = 1;
                    return true;
                }
            return false;
        }
        case IR_ADD: case IR_SUB: case IR_MUL: {
            if (d->wrap != IR_WRAP_CHECK || d->unchecked || d->n_operands < 2 || v->type->kind != IRT_INT ||
                v->type->bits < 1 || v->type->bits > 64) return false;
            JGForm a, b;
            if (!jg_ghost_form(h, d->operands[0], G, &a, depth + 1) || !jg_ghost_form(h, d->operands[1], G, &b, depth + 1))
                return false;
            if (d->op == IR_MUL) {                             // one factor constant, or no sum
                const JGForm *kf = a.nt == 0 ? &a : b.nt == 0 ? &b : NULL, *x = kf == &a ? &b : &a;
                if (!kf || !jgf_axpy(out, x, kf->c0)) return false;
            } else if (!jgf_axpy(out, &a, 1) || !jgf_axpy(out, &b, d->op == IR_ADD ? 1 : -1)) return false;
            if (G->nn == JGHOST_MAXN) return false;
            G->node[G->nn++] = *out;
            return true;
        }
        default: return false;
    }
}
// A written measure's one row (jg_ghost_form's root) as h's entry rank: the measure the calls owe,
// and the one the finder fixes a written member of a cycle to (jgo_measure), read once, here.
static void jg_written_rank(const IrFunc *h, const JGhost *gh, JRank *r) {
    memset(r, 0, sizeof *r);
    r->blk = JRANK_ENTRY; r->fn = (IrFunc *)h; r->ncomp = 1; r->nt = gh->root.nt; r->c0[0] = gh->root.c0;
    for (int32_t i = 0; i < r->nt; i++) { r->key[i] = gh->root.key[i]; r->tk[i] = gh->root.tk[i]; r->coef[0][i] = gh->root.coef[i]; }
}
// h's measure for its recursion: its WRITTEN one where it has one (a proposal's `le` list is read,
// its measure not: the finder fixes a written member's coefficients to it), else the proposed one.
// NULL with `why` where none can be stated (`outside` at the calls); false refuses the function.
static bool jg_rec_measure(JG *g, const JRank *rk, int32_t nrk, const IrFunc *h, const JRank **out, JGhost **G,
                           const char **why) {
    *out = NULL; *G = NULL; *why = NULL;
    if (!h->has_decreasing) {
        bool bad;
        *out = jg_entry_rank(g, rk, nrk, h, &bad);
        if (bad) return false;
        if (!*out) *why = "no measure proposed for this recursion";
        return true;
    }
    const JRank *pr = NULL;
    for (int32_t k = 0; k < nrk; k++) {
        if (rk[k].blk != JRANK_ENTRY || rk[k].fn != h) continue;
        if (pr) return jg_fail(g, "two measures for one function's recursion");
        pr = &rk[k];
    }
    JGhost *gh = JG_NEW(g, JGhost, 1);
    JRank *r = JG_NEW(g, JRank, 1);
    if (!gh || !r) return jg_fail(g, "out of memory");
    gh->nn = 0;
    if (!h->measure_val || !jg_ghost_form(h, h->measure_val, gh, &gh->root, 0)) {
        *why = "a written measure the generator cannot read as a sum";
        return true;
    }
    jg_written_rank(h, gh, r);
    // the list's count is jg_rec_cut's to refuse, over every entry rank of the module; copied bounded
    for (int32_t m = 0; pr && m < pr->nle && m < JRANK_MAXL; m++) { r->le_blk[m] = pr->le_blk[m]; r->le_idx[m] = pr->le_idx[m]; r->nle = m + 1; }
    *out = r; *G = gh;
    return true;
}
// A node of a written measure within its type's bits (`rec.def`): at h's entry values (side 0, h
// the caller) or at the call's arguments (side 1, h the callee); `hi` its upper end, else its lower.
typedef struct { const JGForm *n; const IrFunc *h; int side; bool hi; } JRecDef;
static bool jgk_recdef(JB *B, IrInstr *at, void *arg, JCons *goal) {
    JRecDef *a = arg; JLT t[JRANK_MAXT]; int n = 0;
    const IrType *ty = a->n->type;
    __int128 lo = ty->is_signed ? -((__int128)1 << (ty->bits - 1)) : 0;
    __int128 hi = ty->is_signed ? ((__int128)1 << (ty->bits - 1)) - 1 : ((__int128)1 << ty->bits) - 1;
    for (int32_t i = 0; i < a->n->nt; i++) {
        if (a->n->coef[i] == 0) continue;
        IrValue *v = NULL;
        if (a->side == 0) v = jg_param_value(a->h, a->n->key[i]);
        else {
            int pk = jg_param_at(a->h, a->n->key[i]), base = at->aux.callee ? 0 : 1;
            if (pk < 0 || base + pk >= at->n_operands) return false;
            v = at->operands[base + pk];
        }
        if (!v) return false;
        t[n].var = a->n->tk[i] == JTERM_LEN ? jb_len(B, v) : jb_val(B, v); t[n].c = a->hi ? a->n->coef[i] : -a->n->coef[i]; n++;
    }
    return jb_cons(B, t, n, J_LE, a->hi ? hi - a->n->c0 : a->n->c0 - lo, goal);   // form <= hi, form >= lo
}
static bool jg_rec_obligations(JG *g, JObls *L, const JRank *rk, int32_t nrk, const IrCallGraph *cg) {
    int kf = ir_cg_index(cg, g->f);
    if (kf < 0 || !ir_cg_on_cycle(cg, kf) || (g->f->may_diverge && !g->f->has_decreasing)) return true;
    const JRank *r; JGhost *gf; const char *whyf;
    if (!jg_rec_measure(g, rk, nrk, g->f, &r, &gf, &whyf) || !jg_rec_cut(g, rk, nrk, cg, kf)) return false;
    // v1 (c42): a measure of several components or a MAX or MIN of rows is a SELF-recursion's, its
    // component the function alone. It lists no call: every call it could list is a self-call,
    // which jg_rec_cut has refused (a cycle of one)
    int32_t nmem = 0;
    for (int j = 0; j < cg->n; j++) if (cg->comp[j] == cg->comp[kf]) nmem++;
    bool lexm = r && r->ncomp > 1;                            // regions (c43) have two rows at least
    if (lexm && nmem > 1) return jg_fail(g, "a recursion's measure of several rows in a mutual recursion (v1)");
    for (int32_t ri = 0; ri < g->nrpo; ri++) {
        IrBlock *b = g->blk[g->rpo[ri]];
        int32_t k = 0;
        for (IrInstr *i = b->instrs; i; i = i->next, k++) {
            if (i->op != IR_CALL) continue;
            // every function the call may reach in f's component: one, or through a pointer each
            // address-taken function of its arity there (callgraph.h), at most JREC_MAXT
            int tg[JREC_MAXT];
            int nt = ir_cg_call_targets(cg, kf, i, true, tg, JREC_MAXT);
            if (nt == 0) continue;
            if (nt > JREC_MAXT) {
                if (!jg_outside(g, L, i, b->id, k, "rec.fall", "a call through a pointer to too many functions of a recursion")) return false;
                continue;
            }
            bool le = r && jg_rec_is_listed(r, b->id, k);
            for (int tq = 0; tq < nt; tq++) {                     // per target: its measure at the arguments
                const IrFunc *t = cg->idx[tg[tq]];
                const JRank *rt = r; JGhost *gt = gf; const char *whyt = whyf;
                if (t != g->f && !jg_rec_measure(g, rk, nrk, t, &rt, &gt, &whyt)) return false;
                // unmeasured: the caller (once per call, whatever its targets) or this target (its
                // ordinal, as its rec.fall would have: one ID per obligation)
                if (!r || !rt) { if ((r || tq == 0) && !jg_outside_n(g, L, i, b->id, k, "rec.fall", r ? whyt : whyf, r ? tq : 0)) return false; continue; }
                if (rt->ncomp > 1 && t != g->f) return jg_fail(g, "a recursion's measure of several rows in a mutual recursion (v1)");
                if (lexm && !r->nreg) {                           // t is f: c35's VCs, n + 1 of them
                    int32_t s0[JRANK_MAXC], sn[JRANK_MAXC], cb, n = jg_lex_comps(r, 0, r->ncomp, s0, sn, &cb);
                    for (int32_t q = 0; q <= n; q++) {
                        JRecLexArg a = { r, g->f, 0, 0, 0, 0, q };
                        if (!jg_goal(g, L, i, b->id, k, -1, "rec.lex", tq * 100000 + q, jgk_rec_lex, &a)) return false;
                    }
                    continue;
                }
                if (lexm) {                                       // in regions (c43): c38's, at the call
                    int32_t m = r->nreg, ob = tq * 100000;
                    for (int32_t a = 0; a < r->reg[m - 1].ng; a++) {
                        JRecLexArg x = { r, g->f, 1, a, 0, 0, 0 };
                        if (!jg_goal(g, L, i, b->id, k, -1, "rec.cover", ob + a, jgk_rec_lex, &x)) return false;
                    }
                    for (int32_t k1 = 0; k1 < m; k1++)
                        for (int32_t l1 = k1 + 1; l1 < m; l1++) {
                            JRecLexArg x = { r, g->f, 2, 0, k1, l1, 0 };
                            if (!jg_goal(g, L, i, b->id, k, -1, "rec.region", ob + 100 * k1 + l1, jgk_rec_lex, &x)) return false;
                        }
                    for (int32_t k1 = 0; k1 < m; k1++) {
                        int32_t s0[JRANK_MAXC], sn[JRANK_MAXC], cb, n = jg_lex_comps(r, r->reg[k1].t0, r->reg[k1].nt, s0, sn, &cb);
                        for (int32_t q = 0; q <= n; q++) {
                            JRecLexArg x = { r, g->f, 3, 0, k1, 0, q };
                            if (!jg_goal(g, L, i, b->id, k, -1, "rec.lex", ob + 1000 * k1 + q, jgk_rec_lex, &x)) return false;
                        }
                    }
                    continue;
                }
                for (int w = 0; w < 2; w++) {                     // rec.bound is the caller's alone: once,
                    if (w == 1 && (tq > 0 || le)) continue;        // and only where it falls (s24)
                    JRecArg a = { r, rt, g->f, t, w == 1 ? 1 : le ? 2 : 0 };
                    if (!jg_goal(g, L, i, b->id, k, -1, w == 1 ? "rec.bound" : le ? "rec.le" : "rec.fall", w == 1 ? 0 : tq, jgk_rec, &a)) return false;
                }
                // a written measure's arithmetic, well-defined at the caller's entry (once) and at
                // the arguments (per target)
                for (int side = 0; side < 2; side++) {
                    if (side == 0 && tq > 0) continue;
                    JGhost *G = side ? gt : gf;
                    for (int q = 0; G && q < G->nn; q++)
                        for (int w = 0; w < 2; w++) {
                            JRecDef a = { &G->node[q], side ? t : g->f, side, w == 1 };
                            if (!jg_goal(g, L, i, b->id, k, -1, "rec.def", tq * 100000 + side * 1000 + q * 2 + w, jgk_recdef, &a)) return false;
                        }
                }
            }
        }
    }
    return true;
}

// Obligations by their ID's point, kind and ordinal (the function is one), for jg_ids_unique.
static int jg_id_cmp(const void *x, const void *y) {
    const JId *a = &(*(const JObl *const *)x)->vc.id, *b = &(*(const JObl *const *)y)->vc.id;
    int c = strcmp(a->point, b->point);
    if (!c) c = strcmp(a->kind, b->kind);
    return c ? c : strcmp(a->ordinal, b->ordinal);
}
// Every obligation of a function has its own ID: a record, a certificate and the shadow's matching
// all name an obligation by it, so two of one ID would let one's answer stand for the other's. The
// ordinal schemes make them distinct by construction; this checks it (a block closing two loops'
// back edges at once would give both loops' ranking VCs one point), sorting pointers so the
// obligations keep their order. Refused, never skipped.
static bool jg_ids_unique(JG *g, const JObls *L) {
    if (L->n < 2) return true;
    const JObl **p = JG_NEW(g, const JObl *, L->n);
    if (!p) return jg_fail(g, "out of memory");
    for (int32_t i = 0; i < L->n; i++) p[i] = &L->o[i];
    qsort(p, (size_t)L->n, sizeof *p, jg_id_cmp);
    for (int32_t i = 1; i < L->n; i++)
        if (!jg_id_cmp(&p[i - 1], &p[i])) return jg_fail(g, "two obligations of one ID (point, kind and ordinal)");
    return true;
}
// The obligations of `f`, their VCs in `m`: with `only` JGEN_ALL, every obligation and every
// claim's; JGEN_CLAIMS, the claims' only; JGEN_POST, f's return claims' only; a block id, the
// claims' at that block only. `rk` are the module's ranking claims, owed with the obligations (a
// loop's termination, and at JRANK_ENTRY a recursion's). `cg` is the module's call graph, built once
// by the caller (NULL: the generator builds its own, a cost per function). `cl` are the module's claims (untrusted: see the header): f's cut points and
// returns, and its same-module callees' returns. False with `err` on an IR the generator does not
// read (a phi), a claim it cannot state and owe, or a region that is full.
// `assumed`: the claims that get no VC, for a PROPOSER's question about some claims under the others
// (jgo_claim_vcs, its one caller). The judge calls jgen_func, below, which has no
// such argument: a claim it assumes is one it is owed.
static bool jgen_func_some(JMem *m, IrFunc *f, IrFunc *mod, const JClaim *cl, int32_t ncl, const JGuardClaim *gc, int32_t ngc,
                           const JRank *rk, int32_t nrk, const IrCallGraph *cg, int32_t only, const uint8_t *assumed, JObl **out, int32_t *nout,
                           char *err, size_t errcap) {
    JG g; memset(&g, 0, sizeof g);
    g.m = m; g.f = f; g.mod = mod; g.err = err; g.errcap = errcap; err[0] = 0;
    g.cl = cl; g.ncl = cl ? ncl : 0;
    g.gc = gc; g.ngc = gc ? ngc : 0;
    *out = NULL; *nout = 0;
    if (!f || !f->entry || f->is_extern) return g.ncl + g.ngc == 0 || jg_fail(&g, "a claim on a function without a body");
    if (!jg_structure(&g) || !jg_cells(&g) || !jg_claims_ok(&g)) return false;
    for (int32_t k = 0; rk && only == JGEN_ALL && k < nrk; k++)   // a ranking's GHOST terms, before any VC is built
        if (rk[k].fn == f) for (int32_t t = 0; t < rk[k].nt; t++) if (rk[k].tk[t] == JTERM_GHOST) jg_ghost_name(&g, rk[k].blk);
    JObls L; memset(&L, 0, sizeof L);
    if (only == JGEN_ALL && !jg_obligations(&g, &L)) return false;
    if (!jg_claim_obligations(&g, &L, only, assumed)) return false;
    if (only == JGEN_ALL && !jg_rank_obligations(&g, &L, rk, rk ? nrk : 0)) return false;
    if (only == JGEN_ALL) {                                    // a recursion's, on the module's call graph
        IrCallGraph own; memset(&own, 0, sizeof own);
        if (!cg && !ir_cg_build(&own, mod ? mod : f)) return jg_fail(&g, "out of memory building the call graph");
        bool ok = jg_rec_obligations(&g, &L, rk, rk ? nrk : 0, cg ? cg : &own);
        ir_cg_free(&own);
        if (!ok) return false;
    }
    if (!jg_ids_unique(&g, &L)) return false;
    // a claim's VC names it by its index, a guarded one's by ncl + its own: a reader that indexes the
    // claims by it receives no index past them unless it passed guarded claims
    for (int32_t q = 0; q < L.n; q++)
        if (L.o[q].claim >= g.ncl + g.ngc) return jg_fail(&g, "an obligation naming a claim past the claims given");
    *out = L.o; *nout = L.n;
    return true;
}
static bool jgen_func(JMem *m, IrFunc *f, IrFunc *mod, const JClaim *cl, int32_t ncl, const JGuardClaim *gc, int32_t ngc,
                      const JRank *rk, int32_t nrk, const IrCallGraph *cg, int32_t only, JObl **out, int32_t *nout,
                      char *err, size_t errcap) {
    return jgen_func_some(m, f, mod, cl, ncl, gc, ngc, rk, nrk, cg, only, NULL, out, nout, err, errcap);
}

// For whoever proposes claims (nothing here is trusted: every claim is checked and owed). The
// versions a claim can be about: every forward join's fresh version of an integer cell, and every
// loop header's (`head`), in reverse post-order, so a block's forward predecessors come first.
// (JSlot is format.h's.)
static bool jgen_slots(JMem *m, IrFunc *f, IrFunc *mod, JSlot **out, int32_t *nout, char *err, size_t errcap) {
    JG g; memset(&g, 0, sizeof g);
    g.m = m; g.f = f; g.mod = mod; g.err = err; g.errcap = errcap; err[0] = 0;
    *out = NULL; *nout = 0;
    if (!f || !f->entry || f->is_extern) return true;
    if (!jg_structure(&g) || !jg_cells(&g)) return false;
    JSlot *S = NULL;
    for (int pass = 0; pass < 2; pass++) {                   // count, then fill
        int32_t n = 0;
        for (int32_t r = 0; r < g.nrpo; r++) {
            int32_t b = g.rpo[r];
            bool head = jg_loop_header(&g, b);
            if (!head && !jg_forward_join(&g, b)) continue;
            for (int32_t c = 0; c < g.ncells; c++) {
                int32_t jv = g.instate[(size_t)b * (size_t)g.ncells + (size_t)c];
                bool mx = g.csyn[c] && g.coff[c] <= JCOFF_MAXU;  // C.7: a max cell, by its MAX key
                if (g.csyn[c] && !mx) continue;                // no address: no key (an EACH term names it)
                if (jv < 0 || g.ver[jv].blk != b || !jg_is_int(g.ver[jv].slot)) continue;
                if (g.ver[jv].kind != (head ? JV_HEAD : JV_JOIN)) continue;
                if (S) { S[n].blk = b; S[n].key = mx ? jg_cell_key(&g, c) : g.cellv[c]->id; S[n].type = g.ver[jv].slot; S[n].head = head; }
                n++;
            }
        }
        if (S) { *out = S; *nout = n; break; }
        if (!(S = JG_NEW(&g, JSlot, n ? n : 1))) return jg_fail(&g, "out of memory");
    }
    return true;
}
// The other terms a claim at block `blk` may relate a version to (as slots: key and type): every
// integer cell, and every integer value a comparison inside blk's loop (or in blk, at a join) tests
// that is fixed at blk. A constant is a bound's business, not a term's.
static bool jgen_terms(JMem *m, IrFunc *f, IrFunc *mod, int32_t blk, JSlot **out, int32_t *nout, char *err, size_t errcap) {
    JG g; memset(&g, 0, sizeof g);
    g.m = m; g.f = f; g.mod = mod; g.err = err; g.errcap = errcap; err[0] = 0;
    *out = NULL; *nout = 0;
    if (!f || !f->entry || f->is_extern) return true;
    if (!jg_structure(&g) || !jg_cells(&g)) return false;
    if (blk < 0 || blk >= g.nb || !g.blk[blk]) return jg_fail(&g, "no such block");
    JSlot *K = JG_NEW(&g, JSlot, g.nv ? g.nv : 1); int32_t n = 0;
    uint8_t *seen = JG_NEW(&g, uint8_t, g.nv ? g.nv : 1);
    if (!K || !seen) return jg_fail(&g, "out of memory");
    memset(seen, 0, (size_t)g.nv);
    for (int32_t c = 0; c < g.ncells; c++) {
        int32_t id = g.cellv[c]->id;
        if (g.csyn[c] && g.coff[c] <= JCOFF_MAXU) {            // C.7: a max cell, by its MAX key
            if (n < g.nv && jg_term_ok(&g, blk, jg_cell_key(&g, c), JTERM_VALUE)) {
                K[n].blk = blk; K[n].key = jg_cell_key(&g, c); K[n].type = g.cty[c]; K[n].head = false; n++;
            }
            continue;
        }
        if (!jg_term_ok(&g, blk, id, JTERM_VALUE)) continue;   // an unnamed element's key (its root) is no term
        K[n].blk = blk; K[n].key = id; K[n].type = g.cty[c]; K[n].head = false; n++; seen[id] = 1;
    }
    const uint8_t *L = g.inloop + (size_t)blk * (size_t)g.nb;
    for (int32_t x = 0; x < g.nb; x++) {
        if (!g.blk[x] || !(L[blk] ? L[x] : x == blk)) continue;
        for (IrInstr *i = g.blk[x]->instrs; i; i = i->next) {
            if (i->op != IR_ICMP || i->n_operands < 2) continue;
            for (int k = 0; k < 2; k++) {
                IrValue *o = i->operands[k];
                if (!o || o->id < 0 || o->id >= g.nv || seen[o->id]) continue;
                if (g.def[o->id] && g.def[o->id]->op == IR_CONST) continue;
                if (!jg_term_ok(&g, blk, o->id, JTERM_VALUE)) continue;
                K[n].blk = blk; K[n].key = o->id; K[n].type = o->type; K[n].head = false; n++; seen[o->id] = 1;
            }
        }
    }
    *out = K; *nout = n;
    return true;
}

// For whoever proposes claims: per key, 0 when a claim at `blk` may not name it, 1 when it may (a
// cell's version, or a value fixed at blk), 2 when it is moreover a version blk makes afresh (a
// claim must name one). A candidate from elsewhere (VRA's header states) is filtered by it, since
// a claim the generator cannot state is refused with the whole function.
static bool jgen_term_kinds(JMem *m, IrFunc *f, IrFunc *mod, int32_t blk, const int32_t *keys, const uint8_t *tk, int32_t n, uint8_t *kind,
                            char *err, size_t errcap) {
    JG g; memset(&g, 0, sizeof g);
    g.m = m; g.f = f; g.mod = mod; g.err = err; g.errcap = errcap; err[0] = 0;
    for (int32_t i = 0; i < n; i++) kind[i] = 0;
    if (!f || !f->entry || f->is_extern) return true;
    if (!jg_structure(&g) || !jg_cells(&g)) return false;
    if (blk < 0 || blk >= g.nb || !g.blk[blk]) return true;
    for (int32_t i = 0; i < n; i++) {
        if (tk && tk[i] == JTERM_EACH) {                       // 1, or 2 where an element is made at blk
            int32_t ec[JELEM_MAXN], en = jg_each_cells(&g, keys[i], ec);
            if (en) kind[i] = 1;
            for (int32_t q = 0; q < en; q++) if (ec[q] >= 0 && jg_made_at(&g, blk, ec[q])) kind[i] = 2;
            continue;
        }
        if (tk && tk[i] == JTERM_ENTRY) { if (jg_entry_ok(&g, blk, keys[i])) kind[i] = 1; continue; }   // never made
        if (tk && tk[i] == JTERM_HEAD) { if (jg_head_ok(&g, blk, keys[i])) kind[i] = 1; continue; }     // never made
        if (tk && tk[i] == JTERM_MOD) { if (jg_mod_ok(&g, blk, keys[i])) kind[i] = 1; continue; }       // a ranking's (s27)
        if (!jg_term_ok(&g, blk, keys[i], tk && tk[i] != JTERM_UPTO ? tk[i] : JTERM_VALUE)) continue;
        kind[i] = 1;
        int32_t kc = jg_key_cell(&g, keys[i]);
        if (kc < 0) continue;
        int32_t jv = g.instate[(size_t)blk * (size_t)g.ncells + (size_t)kc];
        if (jv >= 0 && (g.ver[jv].kind == JV_JOIN || g.ver[jv].kind == JV_HEAD) && g.ver[jv].blk == blk) kind[i] = 2;
    }
    return true;
}

// Is cell c's version v, the one header H makes (JV_HEAD), LIVE in H's loop: does any trip use the
// value c had as it began (c45)? Live where (1) a load in the loop reads v; (2) a block of the loop
// but H joins v in from a predecessor in the loop; (3) the loop havocs c (a call may read it through
// its address); (4) a claim of the function names c beside another term (it may tie v to the rest).
// Dead otherwise: every path stores c before it reads it, and v's variable on a back edge is free in
// its type's box (narrowed by interval claims), so no ranking or relation over the other pairs gains
// from it (a linear one c*v + g + c0 ranks the paths only if g does with its constant moved: on each
// path the box end where c*(v' - v) >= 0 exists, v' being in the type too).
static bool jg_head_live(JG *g, int32_t H, int32_t c, int32_t v) {
    const uint8_t *Lh = g->inloop + (size_t)H * (size_t)g->nb;
    for (int32_t b = 0; b < g->nb; b++) {
        if (!Lh[b] || !g->blk[b]) continue;
        for (IrInstr *i = g->blk[b]->instrs; i; i = i->next)                          // (1)
            if (i->result && i->result->id >= 0 && i->result->id < g->nv && g->loadver[i->result->id] == v) return true;
        if (b != H && g->instate[(size_t)b * (size_t)g->ncells + (size_t)c] != v)       // (2)
            for (IrEdge *e = g->blk[b]->preds; e; e = e->next)
                if (Lh[e->block->id] && g->rpoix[e->block->id] >= 0 && g->outstate[(size_t)e->block->id * (size_t)g->ncells + (size_t)c] == v) return true;
    }
    for (int32_t j = 0; j < g->nver; j++)                                               // (3)
        if (g->ver[j].kind == JV_HAVOC && g->ver[j].cell == c && g->ver[j].blk >= 0 && Lh[g->ver[j].blk]) return true;
    int32_t key = jg_cell_key(g, c);
    for (int32_t ci = 0; ci < g->ncl && key != -1; ci++) {                              // (4)
        const JClaim *cl = &g->cl[ci];
        if (!jg_mine(g, cl) || cl->nt < 2) continue;                                // a cut point's, not a return's
        for (int32_t k = 0; k < cl->nt; k++) if (cl->key[k] == key) return true;
    }
    return false;
}
// The MOD pairs a header's paths are offered (paths_mod, s27): per integer cell the loop writes (its
// version at the header made there) and divides, or takes a remainder of, by a constant k in 2 ..
// JTERM_MODMAX as read at the header (a load of that version: Kroening's `x % 2`), the cell's
// residue mod k, each (cell, k) once, at most JPATH_MAXMOD. A loop that tests a residue is the one
// whose ranking may need it; any other offers none, so its paths cost no fresh variable more.
enum { JPATH_MAXMOD = 8 };
static void jg_mod_pairs(JG *g, int32_t header, int32_t *keys, uint8_t *tks, int32_t *args, int32_t *nk, int32_t cap) {
    const uint8_t *Lh = g->inloop + (size_t)header * (size_t)g->nb;
    int32_t added = 0;
    for (int32_t b = 0; b < g->nb && added < JPATH_MAXMOD; b++) {
        if (!Lh[b] || !g->blk[b]) continue;
        for (IrInstr *i = g->blk[b]->instrs; i && added < JPATH_MAXMOD && *nk < cap; i = i->next) {
            if ((i->op != IR_SREM && i->op != IR_UREM && i->op != IR_SDIV && i->op != IR_UDIV) || i->n_operands < 2) continue;
            IrValue *xv = i->operands[0];
            __int128 k;
            if (!xv || xv->id < 0 || xv->id >= g->nv || g->loadver[xv->id] < 0 || !jg_const_of(g, i->operands[1], &k) ||
                k < 2 || k > JTERM_MODMAX) continue;
            int32_t v = g->loadver[xv->id], c = g->ver[v].cell;
            if (g->instate[(size_t)header * (size_t)g->ncells + (size_t)c] != v || g->ver[v].kind != JV_HEAD ||
                g->ver[v].blk != header || !jg_mod_ok(g, header, g->cellv[c]->id)) continue;
            bool dup = false;
            for (int32_t q = 0; q < *nk && !dup; q++) dup = keys[q] == g->cellv[c]->id && tks[q] == JTERM_MOD && args[q] == (int32_t)k;
            if (dup) continue;
            keys[*nk] = g->cellv[c]->id; tks[*nk] = JTERM_MOD; args[*nk] = (int32_t)k; (*nk)++; added++;
        }
    }
}
static bool jg_paths(JMem *m, IrFunc *f, IrFunc *mod, const JClaim *cl, int32_t ncl, const JGuardClaim *gc, int32_t ngc,
                     int32_t header, bool modp, bool ghostp, JPaths *out, char *err, size_t errcap);
static bool jgen_paths(JMem *m, IrFunc *f, IrFunc *mod, const JClaim *cl, int32_t ncl, const JGuardClaim *gc, int32_t ngc, int32_t header,
                       JPaths *out, char *err, size_t errcap) {
    return jg_paths(m, f, mod, cl, ncl, gc, ngc, header, false, false, out, err, errcap);
}
static bool jgen_paths_mod(JMem *m, IrFunc *f, IrFunc *mod, const JClaim *cl, int32_t ncl, const JGuardClaim *gc, int32_t ngc, int32_t header,
                           JPaths *out, char *err, size_t errcap) {
    return jg_paths(m, f, mod, cl, ncl, gc, ngc, header, true, false, out, err, errcap);
}
static bool jgen_paths_ghost(JMem *m, IrFunc *f, IrFunc *mod, const JClaim *cl, int32_t ncl, const JGuardClaim *gc, int32_t ngc, int32_t header,
                             JPaths *out, char *err, size_t errcap) {
    return jg_paths(m, f, mod, cl, ncl, gc, ngc, header, false, true, out, err, errcap);
}
// For whoever proposes ranking functions and loop relations (untrusted; PE.5, PE.7): every edge
// into loop header `header` as the generator states it with the claims `cl` (on a back edge the
// header's claims about its previous entry are facts, as for `inv.keep`), and for each version the
// header makes, its variable at the previous entry (-1 on an edge from before the loop) and the one
// the edge ends with. The goal of each path's VC is 0 <= 0 and means nothing. `refused` says why a
// header has no paths; false with `err` when the generator refuses the function. With `modp`
// (paths_mod, s27), the MOD pairs after those (jg_mod_pairs). The guarded claims `gc` are stated
// at the paths' calls as a VC states them (jb_call_guarded, jb_ver_guarded).
static bool jg_paths(JMem *m, IrFunc *f, IrFunc *mod, const JClaim *cl, int32_t ncl, const JGuardClaim *gc, int32_t ngc,
                     int32_t header, bool modp, bool ghostp, JPaths *out, char *err, size_t errcap) {
    JG g; memset(&g, 0, sizeof g);
    g.m = m; g.f = f; g.mod = mod; g.err = err; g.errcap = errcap; err[0] = 0;
    g.cl = cl; g.ncl = cl ? ncl : 0;
    g.gc = gc; g.ngc = gc ? ngc : 0;
    memset(out, 0, sizeof *out);
    if (!f || !f->entry || f->is_extern) { out->refused = "a function without a body"; return true; }
    if (!jg_structure(&g) || !jg_cells(&g) || !jg_claims_ok(&g)) return false;
    if (!jg_loop_header(&g, header)) { out->refused = "not a loop header"; return true; }
    IrBlock *H = g.blk[header];
    int32_t nk = 0, cap = 2 * g.ncells + (modp ? JPATH_MAXMOD : 0) + (ghostp ? JGHOST_MAX : 0), *keys = JG_NEW(&g, int32_t, cap ? cap : 1), *args = JG_NEW(&g, int32_t, cap ? cap : 1);
    uint8_t *tks = JG_NEW(&g, uint8_t, cap ? cap : 1);
    int32_t np = 0;
    for (IrEdge *e = H->preds; e; e = e->next) np++;
    JPath *P = JG_NEW(&g, JPath, np ? np : 1);
    if (!keys || !tks || !args || !P) return jg_fail(&g, "out of memory");
    // the header's versions: of every cell the loop writes (its JV_HEAD) whose value a trip uses
    // (jg_head_live: not a temporary every path stores before it reads, c45), and of every cell its
    // blocks only read, whose one version holds on every trip (`while b.len < b.cap`, cap never
    // written): its pre and post on a back edge are that version's one variable
    const uint8_t *Lh = g.inloop + (size_t)header * (size_t)g.nb;
    for (int32_t c = 0; c < g.ncells; c++) {
        int32_t jv = g.instate[(size_t)header * (size_t)g.ncells + (size_t)c];
        int32_t ck = jg_cell_key(&g, c);                    // a field no address names: its PART key (C.1)
        if (jv < 0 || ck == -1 || ck <= JKEY_MAX_BASE) continue;   // C.7: a max cell is no path pair
        bool head = g.ver[jv].blk == header && g.ver[jv].kind == JV_HEAD, read = false;
        for (int32_t b = 0; b < g.nb && !head && !read; b++) {
            if (!Lh[b] || !g.blk[b]) continue;                 // a loop's blocks are reachable ones
            for (IrInstr *i = g.blk[b]->instrs; i && !read; i = i->next) {
                read = i->result && g.loadver[i->result->id] >= 0 && g.ver[g.loadver[i->result->id]].cell == c;
                // ...or a call handed its root reads it (a callee's claim names it: peek(p), C.1)
                for (int32_t k = 0; !read && i->op == IR_CALL && k < i->n_operands; k++) {
                    const IrValue *o = i->operands[k];
                    read = o && o->id >= 0 && o->id < g.nv && g.aroot[o->id] >= 0 && g.aroot[o->id] == g.croot[c];
                }
            }
        }
        if (!head && !read) continue;
        if (head && !jg_head_live(&g, header, c, jv)) continue;   // dead: no trip uses it, no pair (c45)
        const IrType *st = g.ver[jv].slot;
        if (jg_is_int(st)) { tks[nk] = JTERM_VALUE; keys[nk++] = ck; }
        else if (st && st->kind == IRT_SLICE) { tks[nk] = JTERM_LEN; keys[nk++] = ck; }   // its length
    }
    // and each integer cell the loop WRITES at its ENTRY value (a header of one entry edge): fixed in
    // the loop, its pre and post one variable on a back edge, what an equality relative to the
    // entry (Karr) is about; a cell only read is its header version already
    for (int32_t q = 0, n0 = nk; q < n0; q++) {
        int32_t c = jg_key_cell(&g, keys[q]), jv = c >= 0 ? g.instate[(size_t)header * (size_t)g.ncells + (size_t)c] : -1;
        if (tks[q] != JTERM_VALUE || jv < 0 || g.ver[jv].blk != header || g.ver[jv].kind != JV_HEAD || !jg_entry_ok(&g, header, keys[q])) continue;
        tks[nk] = JTERM_ENTRY; keys[nk++] = keys[q];
    }
    for (int32_t q = 0; q < nk; q++) args[q] = 0;
    if (modp) jg_mod_pairs(&g, header, keys, tks, args, &nk, cap);
    const JGhosts *G = ghostp ? jg_ghosts(&g, header) : NULL;   // with ghostp (paths_ghost, s31): H's ghosts
    if (G && G->n) jg_ghost_name(&g, header);
    for (int32_t q = 0; G && q < G->n && nk < cap; q++) { keys[nk] = g.cellv[G->m[q].c[0]]->id; tks[nk] = JTERM_GHOST; args[nk] = q; nk++; }
    int32_t n = 0;
    for (IrEdge *e = H->preds; e; e = e->next) {
        IrBlock *Pb = e->block;
        if (g.rpoix[Pb->id] < 0) continue;
        bool again = false;
        for (IrEdge *e2 = H->preds; e2 != e; e2 = e2->next) if (e2->block == Pb) again = true;
        if (again) continue;
        bool back = jg_back_edge(&g, Pb->id, header);
        int32_t ni = 0;
        for (IrInstr *i = Pb->instrs; i; i = i->next) ni++;
        JB B = jb_begin(&g, Pb->id, ni, -1);
        B.to = header;
        JPathPair *pp = JG_NEW(&g, JPathPair, nk ? nk : 1);
        if (B.fail || !pp) return jg_fail(&g, "out of memory");
        for (int32_t k = 0; k < nk; k++) {
            pp[k].key = keys[k];
            pp[k].post = jb_cterm(&B, keys[k], tks[k], g.outstate + (size_t)Pb->id * (size_t)g.ncells, header, args[k]);
            pp[k].pre = back ? jb_cterm(&B, keys[k], tks[k], g.instate + (size_t)header * (size_t)g.ncells, header, args[k]) : -1;
            pp[k].tk = tks[k]; pp[k].arg = args[k];
        }
        JLT none[1]; JCons goal; JObl o;
        JVc *vc = JG_NEW(&g, JVc, 1);
        if (B.fail || !vc || !jb_cons(&B, none, 0, J_LE, 0, &goal) || !jb_finish(&B, NULL, "path", 0, &goal, &o))
            return jg_fail(&g, "out of memory building a path");
        *vc = o.vc;
        P[n].vc = vc; P[n].back = back; P[n].from = Pb->id; P[n].pairs = pp; P[n].npairs = nk;
        P[n].at = -1; P[n].callee = NULL; P[n].entry = NULL; P[n].nentry = 0; n++;
    }
    out->p = P; out->n = n;
    return true;
}

// For whoever proposes a ranking (untrusted; the finder): the VC a claim UNROLL k at loop header
// `header` owes (jg_unroll_build), with the claims `cl`, as the judge states it. False with `err`
// where the generator refuses the claim (a loop of more than one back edge, k out of range) or f.
static bool jgen_unroll(JMem *m, IrFunc *f, IrFunc *mod, const JClaim *cl, int32_t ncl, const JGuardClaim *gc, int32_t ngc,
                        int32_t header, int32_t k, const JVc **out, char *err, size_t errcap) {
    JG g; memset(&g, 0, sizeof g);
    g.m = m; g.f = f; g.mod = mod; g.err = err; g.errcap = errcap; err[0] = 0;
    g.cl = cl; g.ncl = cl ? ncl : 0;
    g.gc = gc; g.ngc = gc ? ngc : 0;
    *out = NULL;
    if (!f || !f->entry || f->is_extern) { snprintf(err, errcap, "a function without a body"); return false; }
    if (!jg_structure(&g) || !jg_cells(&g) || !jg_claims_ok(&g)) return false;
    if (!jg_loop_header(&g, header)) return jg_fail(&g, "not a loop header");
    JObl o; JVc *v = JG_NEW(&g, JVc, 1);
    if (!v) return jg_fail(&g, "out of memory");
    if (!jg_unroll_build(&g, g.blk[header], k, &o)) return false;
    *v = o.vc; *out = v;
    return true;
}
// For whoever proposes a recursion's measure (untrusted; the finder): f's DIRECT calls that may
// close a cycle through it, each as the facts at the call (the goal 0 <= 0, meaning nothing) with,
// per integer or slice parameter of the callee, its variable at f's entry (f being the callee;
// else -1) and the argument's at the call, and per one of f's, its variable at f's entry (`entry`).
// `from` and `at` are the call's block and instruction index, `callee` the function it reaches; a
// call through a pointer gives one path per function it may reach in f's component. The guarded
// claims `gc` are stated as jg_paths states them.
static bool jgen_call_paths(JMem *m, IrFunc *f, IrFunc *mod, const JClaim *cl, int32_t ncl, const JGuardClaim *gc, int32_t ngc,
                            JPaths *out, char *err, size_t errcap) {
    JG g; memset(&g, 0, sizeof g);
    g.m = m; g.f = f; g.mod = mod; g.err = err; g.errcap = errcap; err[0] = 0;
    g.cl = cl; g.ncl = cl ? ncl : 0;
    g.gc = gc; g.ngc = gc ? ngc : 0;
    memset(out, 0, sizeof *out);
    if (!f || !f->entry || f->is_extern) { out->refused = "a function without a body"; return true; }
    if (!jg_structure(&g) || !jg_cells(&g) || !jg_claims_ok(&g)) return false;
    IrCallGraph cg; memset(&cg, 0, sizeof cg);
    if (!ir_cg_build(&cg, mod ? mod : f)) return jg_fail(&g, "out of memory building the call graph");
    int kf = ir_cg_index(&cg, f);
    if (kf < 0 || !ir_cg_on_cycle(&cg, kf)) { ir_cg_free(&cg); out->refused = "not on a recursion cycle"; return true; }
    int32_t cap = 0;
    for (IrBlock *b = f->blocks; b; b = b->next) for (IrInstr *i = b->instrs; i; i = i->next) if (i->op == IR_CALL) cap += JREC_MAXT;
    JPath *P = JG_NEW(&g, JPath, cap ? cap : 1);
    if (!P) { ir_cg_free(&cg); return jg_fail(&g, "out of memory"); }
    int32_t n = 0;
    for (int32_t ri = 0; ri < g.nrpo; ri++) {
        IrBlock *b = g.blk[g.rpo[ri]];
        int32_t k = 0;
        for (IrInstr *i = b->instrs; i; i = i->next, k++) {
            int tg[JREC_MAXT], nt = i->op == IR_CALL ? ir_cg_call_targets(&cg, kf, i, true, tg, JREC_MAXT) : 0;
            int base = i->op == IR_CALL && !i->aux.callee ? 1 : 0;   // a pointer's call: op[0] the pointer
            if (nt > JREC_MAXT) nt = 0;                         // owed `outside`: no path
            for (int tq = 0; tq < nt; tq++) {
                const IrFunc *t = cg.idx[tg[tq]];
                int32_t np = 0, nf = 0;
                for (IrParam *p = t->params; p; p = p->next) np++;
                for (IrParam *p = f->params; p; p = p->next) nf++;
                JPathPair *pp = JG_NEW(&g, JPathPair, np ? np : 1), *pe = JG_NEW(&g, JPathPair, nf ? nf : 1);
                JB B = jb_begin(&g, b->id, k, -1);
                if (!pp || !pe || B.fail) { ir_cg_free(&cg); return jg_fail(&g, "out of memory"); }
                int32_t q = 0, pos = 0;
                for (IrParam *p = t->params; p; p = p->next, pos++) {
                    if (!p->value || base + pos >= i->n_operands) continue;
                    uint8_t tk = jg_is_int(p->value->type) ? JTERM_VALUE : p->value->type && p->value->type->kind == IRT_SLICE ? JTERM_LEN : 2;
                    if (tk > JTERM_LEN) continue;
                    IrValue *av = i->operands[base + pos];
                    pp[q].key = p->value->id; pp[q].tk = tk; pp[q].arg = 0;
                    pp[q].post = tk == JTERM_LEN ? jb_len(&B, av) : jb_val(&B, av);
                    pp[q].pre = t == f ? (tk == JTERM_LEN ? jb_len(&B, p->value) : jb_val(&B, p->value)) : -1;
                    q++;
                }
                int32_t qe = 0;                                     // the caller's own, at its entry
                for (IrParam *p = f->params; p; p = p->next) {
                    if (!p->value) continue;
                    uint8_t tk = jg_is_int(p->value->type) ? JTERM_VALUE : p->value->type && p->value->type->kind == IRT_SLICE ? JTERM_LEN : 2;
                    if (tk > JTERM_LEN) continue;
                    pe[qe].key = p->value->id; pe[qe].tk = tk; pe[qe].arg = 0; pe[qe].post = -1;
                    pe[qe].pre = tk == JTERM_LEN ? jb_len(&B, p->value) : jb_val(&B, p->value);
                    qe++;
                }
                JLT none[1]; JCons goal; JObl o;
                JVc *vc = JG_NEW(&g, JVc, 1);
                if (B.fail || !vc || !jb_cons(&B, none, 0, J_LE, 0, &goal) || !jb_finish(&B, i, "call", 0, &goal, &o)) {
                    ir_cg_free(&cg); return jg_fail(&g, "out of memory building a call's path");
                }
                *vc = o.vc;
                P[n].vc = vc; P[n].back = true; P[n].from = b->id; P[n].pairs = pp; P[n].npairs = q;
                P[n].at = k; P[n].callee = t; P[n].entry = pe; P[n].nentry = qe; n++;
            }
        }
    }
    ir_cg_free(&cg);
    out->p = P; out->n = n;
    return true;
}

// ── the generator offered to an UNTRUSTED proposer (format.h's JudgeGen) ─────────────────────
// Each call works in the caller's region from its start, so an answer lives until the next call.
// gc: the guarded claims its paths state (`guarded`), the proposer's, none until it sets them.
typedef struct { char *buf; size_t cap; IrFunc *mod; const JGuardClaim *gc; int32_t ngc; } JGenOffer;
static bool jgo_claim_vcs(void *ctx, struct IrFunc *f, const JClaim *cl, int32_t ncl, const JGuardClaim *gc, int32_t ngc,
                          int32_t only, const uint8_t *assumed, JClaimVc **out, int32_t *nout, char *err, uint32_t errcap) {
    JGenOffer *x = ctx; JMem m = jmem_over(x->buf, x->cap);
    JObl *o; int32_t n;
    bool all = only == JGEN_CLAIMS_ALLREL;                  // g40: the claims' VCs as a second decision reads them
    if (all) { only = JGEN_CLAIMS; jg_force_allrel = true; }
    bool ok = jgen_func_some(&m, f, x->mod, cl, ncl, gc, ngc, NULL, 0, NULL, only, assumed, &o, &n, err, errcap);
    if (all) jg_force_allrel = false;
    if (!ok) return false;
    JClaimVc *v = JMEM_NEW(&m, JClaimVc, n ? n : 1);
    if (!v) { snprintf(err, errcap, "out of memory"); return false; }
    for (int32_t i = 0; i < n; i++) { v[i].vc = o[i].vc; v[i].claim = o[i].claim; }
    *out = v; *nout = n;
    return true;
}
static bool jgo_slots(void *ctx, struct IrFunc *f, JSlot **out, int32_t *nout, char *err, uint32_t errcap) {
    JGenOffer *x = ctx; JMem m = jmem_over(x->buf, x->cap);
    return jgen_slots(&m, f, x->mod, out, nout, err, errcap);
}
static bool jgo_terms(void *ctx, struct IrFunc *f, int32_t blk, JSlot **out, int32_t *nout, char *err, uint32_t errcap) {
    JGenOffer *x = ctx; JMem m = jmem_over(x->buf, x->cap);
    return jgen_terms(&m, f, x->mod, blk, out, nout, err, errcap);
}
static bool jgo_term_kinds(void *ctx, struct IrFunc *f, int32_t blk, const int32_t *keys, const uint8_t *tk, int32_t n, uint8_t *kind,
                           char *err, uint32_t errcap) {
    JGenOffer *x = ctx; JMem m = jmem_over(x->buf, x->cap);
    return jgen_term_kinds(&m, f, x->mod, blk, keys, tk, n, kind, err, errcap);
}
static bool jgo_paths(void *ctx, struct IrFunc *f, const JClaim *cl, int32_t ncl, int32_t header, JPaths *out,
                      char *err, uint32_t errcap) {
    JGenOffer *x = ctx; JMem m = jmem_over(x->buf, x->cap);
    return jgen_paths(&m, f, x->mod, cl, ncl, x->gc, x->ngc, header, out, err, errcap);
}
static bool jgo_paths_mod(void *ctx, struct IrFunc *f, const JClaim *cl, int32_t ncl, int32_t header, JPaths *out,
                          char *err, uint32_t errcap) {
    JGenOffer *x = ctx; JMem m = jmem_over(x->buf, x->cap);
    return jgen_paths_mod(&m, f, x->mod, cl, ncl, x->gc, x->ngc, header, out, err, errcap);
}
static bool jgo_paths_ghost(void *ctx, struct IrFunc *f, const JClaim *cl, int32_t ncl, int32_t header, JPaths *out,
                            char *err, uint32_t errcap) {
    JGenOffer *x = ctx; JMem m = jmem_over(x->buf, x->cap);
    return jgen_paths_ghost(&m, f, x->mod, cl, ncl, x->gc, x->ngc, header, out, err, errcap);
}
static bool jgo_call_paths(void *ctx, struct IrFunc *f, const JClaim *cl, int32_t ncl, JPaths *out, char *err, uint32_t errcap) {
    JGenOffer *x = ctx; JMem m = jmem_over(x->buf, x->cap);
    return jgen_call_paths(&m, f, x->mod, cl, ncl, x->gc, x->ngc, out, err, errcap);
}
static bool jgo_measure(void *ctx, struct IrFunc *f, JRank *out, char *err, uint32_t errcap) {
    JGenOffer *x = ctx; JMem m = jmem_over(x->buf, x->cap);
    JGhost *gh = JMEM_NEW(&m, JGhost, 1);
    if (!gh) { snprintf(err, errcap, "out of memory"); return false; }
    gh->nn = 0;
    if (!f->has_decreasing || !f->measure_val || !jg_ghost_form(f, f->measure_val, gh, &gh->root, 0)) {
        snprintf(err, errcap, "no written measure the generator reads as a sum");
        return false;
    }
    jg_written_rank(f, gh, out);
    return true;
}
static bool jgo_unroll(void *ctx, struct IrFunc *f, const JClaim *cl, int32_t ncl, int32_t header, int32_t k, const JVc **out,
                       char *err, uint32_t errcap) {
    JGenOffer *x = ctx; JMem m = jmem_over(x->buf, x->cap);
    return jgen_unroll(&m, f, x->mod, cl, ncl, x->gc, x->ngc, header, k, out, err, errcap);
}
static void jgo_guarded(void *ctx, const JGuardClaim *gc, int32_t ngc) {
    JGenOffer *x = ctx;
    x->gc = gc; x->ngc = gc ? ngc : 0;
}
static void jgo_allrel(void *ctx, bool on) { (void)ctx; jg_force_allrel = on; }
static void jgo_split(void *ctx, bool on) { (void)ctx; jg_force_split = on; }
static JudgeGen jgen_offer(JGenOffer *x) {
    JudgeGen g; g.ctx = x; g.claim_vcs = jgo_claim_vcs; g.slots = jgo_slots; g.terms = jgo_terms; g.term_kinds = jgo_term_kinds;
    g.paths = jgo_paths; g.paths_mod = jgo_paths_mod; g.paths_ghost = jgo_paths_ghost; g.call_paths = jgo_call_paths; g.measure = jgo_measure;
    g.unroll = jgo_unroll; g.guarded = jgo_guarded; g.allrel = jgo_allrel; g.split = jgo_split;
    return g;
}

#endif // LAIN_JUDGE_GEN_H
