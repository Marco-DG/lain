#ifndef LAIN_JUDGE_FORMAT_H
#define LAIN_JUDGE_FORMAT_H
// format.h — the judge's interfaces as plain data (local/internal/design/judge_interfaces.md):
//   - the VC: the trusted generator writes it, the untrusted solver reads it;
//   - the solver's answer: a certificate (which the trusted kernel checks), a model (which the
//     judge evaluates before showing it), or an exhausted budget.
//
// ★ THE ONE FILE THE TWO SIDES SHARE. src/solver/ includes this file and nothing else from
// src/judge/, and src/judge/ includes nothing from src/solver/ or src/analysis/
// (run_ir_tests.sh checks both). So it holds type definitions only: no functions and no
// arithmetic. The text form, its printer and its parser are the judge's (text.h); the
// kernel's arithmetic and the solver's are their own.
//
// Numbering is the text form's: hypotheses are h1..h<nhyps> by position; derived facts f<k> and
// branch facts s<k> carry their numbers, which the kernel checks.
//
// One form only. A sum's terms are strictly ascending by variable, with nonzero coefficients, and
// a number is in canonical JInt form. The kernel REFUSES a structure that is not; it never sorts,
// merges or normalises, so the canonical form stays the only form. The solver sorts and merges
// before it emits.
#include <stdint.h>
#include <stdbool.h>

// A signed integer of at most J_LIMBS 32-bit limbs (512 bits): magnitude little-endian in
// limb[0..n), with limb[n-1] != 0. Zero is n == 0, neg == 0.
#define J_LIMBS 16
typedef struct { uint8_t neg, n; uint32_t limb[J_LIMBS]; } JInt;

// The obligation ID (judge_interfaces §1): `kind` is bounds.lo, bounds.hi, narrow.lo, … .
typedef struct { const char *fn, *irhash, *point, *kind, *ordinal; } JId;

typedef struct { int32_t var; JInt coef; } JTerm;                 // coef * vars[var], coef != 0
typedef enum { J_LE, J_EQ, J_NE } JOp;                            // J_NE only in a goal
typedef struct { JTerm *t; int32_t nt; JOp op; JInt rhs; } JCons; // Σ t op rhs; vars ascending
typedef struct { JCons *c; int32_t nc; } JConj;                   // a disjunct: c[0] and c[1] …
typedef struct {
    bool disj;                  // false: `cons`; true: `dis[0] or dis[1] or …` (ndis >= 2)
    JCons cons;
    JConj *dis; int32_t ndis;
    const char *origin;         // `guard bb1->bb2`, `type %v3 u8`, `lemma L4 atom.and(%v2,%v9)`, …
} JHyp;
typedef struct {
    JId id;
    const char **vars; int32_t nvars;   // names only (A3); a bound is a hypothesis
    JHyp *hyps; int32_t nhyps;          // h1 .. h<nhyps>
    JCons goal;                         // op J_LE or J_NE (an equality goal is two VCs)
} JVc;

// A certificate refutes `hyps and g`, where g is the goal's negation (judge_interfaces §2).
typedef enum { J_REF_H, J_REF_G, J_REF_F, J_REF_S, J_REF_SC } JRefKind;  // h<a> g f<a> s<a> s<a>.<b>
typedef struct { JRefKind k; int32_t a, b; } JRef;
typedef struct { JInt m; JRef r; } JMul;                          // m * r
typedef enum { J_LIN, J_RND, J_SPLIT, J_CASE, J_CLOSE } JStepKind;
typedef struct JStep JStep;
typedef struct { JStep *s; int32_t n; } JSteps;   // a branch: ends in its one terminal step
struct JStep {
    JStepKind k;
    int32_t f;                  // LIN, RND: the fact f<f> defined; CLOSE: the fact closed (an f
                                // only: a contradictory hypothesis costs `f1 = lin 1*h3`, then
                                // `close f1`; there is no `close h`)
    JMul *mul; int32_t nmul;    // LIN
    int32_t of;                 // RND: f<of>
    int32_t s;                  // SPLIT, CASE: the branch fact s<s>
    JCons split;                // SPLIT: in branch `le` s<s> is split, in `gt` its negation
    int32_t hyp;                // CASE: the disjunctive hypothesis h<hyp>
    JSteps *br; int32_t nbr;    // SPLIT: br[0] le, br[1] gt; CASE: br[n-1] for disjunct n
};
typedef struct { JId id; JSteps body; } JCert;    // version 1
// How deep the branches of a certificate may nest, and how many branches and steps it may have: counts, the same on every machine. The kernel
// refuses one past them, and the solver answers J_ANS_CAPACITY. Of 10,308 found, the deepest nests 4,
// the longest has 978 steps.
#define J_MAX_DEPTH 256
#define J_MAX_STEPS (1 << 22)

// A model: one value per VC variable, val[i] for vars[i]. It satisfies the hypotheses and g
// (the judge checks that), and claims nothing about reachability (G7).
typedef struct { JId id; JInt *val; int32_t n; } JModel;

// The solver's work, in the three counters the budget limits (judge_interfaces §3).
typedef struct { uint64_t pivot, node, leaf; } JWork;
// J_ANS_CAPACITY: the solver found no certificate it can state in 512-bit numbers (an unwound
// multiplier is wider). It is not a budget answer with every counter under its limit: the record
// says `exhausted=capacity`, so a reader is not left with a refusal no counter explains.
typedef enum { J_ANS_CERT, J_ANS_MODEL, J_ANS_BUDGET, J_ANS_CAPACITY } JAnswerKind;
typedef struct {
    JAnswerKind k;
    JCert cert;                 // J_ANS_CERT
    JModel model;               // J_ANS_MODEL
    JWork used;                 // every answer; for J_ANS_BUDGET, the counter at its limit says which
} JAnswer;

// ── claims: what an untrusted PROPOSER hands the judge, and what the judge offers it ──────────
// (judge_interfaces §8; the proposer is src/solver/finder.h). The IR's types are opaque here.
struct IrFunc; struct IrType;
// A claim at a cut point (blk >= 0: a forward join or a loop header), `sum(coef * term) <= rhs`
// over one to JCLAIM_MAXT terms by value id (a cell's ALLOCA id is its version at the block); or a
// RETURN claim (blk JCLAIM_RET) over the value returned (JKEY_RET) and integer parameters. `fn` is
// the claim's function. A term's kind `tk` is JTERM_VALUE (the value, or the cell's version),
// JTERM_LEN (the length of that slice value, or of the slice cell's version), or, at a cut point,
// JTERM_EACH: EACH element cell of the fixed array at address `key` (at most one such term a
// claim): the claim is one instance per element cell k, each about that element's version. With
// it, at most one JTERM_UPTO term g (a value term, coefficient 1, not in the sum) GUARDS each
// instance: it holds where g <= k or the sum holds, a prefix `for each k < g`. gen.h states and
// owes them; nothing here is believed.
enum { JCLAIM_RET = -1, JKEY_RET = -2, JCLAIM_MAXT = 4 };
// A PART key (C.1), at a cut point: field fld (0..255) of the function's reference parameter number
// pi (0-based), key = JKEY_PART_BASE - (pi * 256 + fld), for a field no address in the function
// names (its cell is gen.h's, the field of a `var` struct handed to a call): `len(p.src) -
// entry(p.src) = 0` at a loop that reaches p.src only through calls.
enum { JKEY_PART_BASE = -1000 };
// A MAX key (C.7), at a cut point: the largest element of the local fixed array of more than
// JELEM_MAXN integers whose ALLOCA is value r, key = JKEY_MAX_BASE - r (gen.h's max cell; no address
// names it): histogram's `max(hist) - i <= 0` at the loop that counts into hist.
enum { JKEY_MAX_BASE = -(1 << 24) };
// JTERM_ENTRY: an integer cell's version on the claim's loop's single entry edge (fixed in the loop),
// or a slice cell's, by its length (C.1: `len(p.src) - entry(p.src) = 0`, a loop that keeps it)
// JTERM_HEAD: an integer cell's version at the header of the innermost loop around the claim's
// block, the block's own loop excluded: what the cell held as the current trip of that loop began
// (fixed in the trip; `head(i)` beside `i` at a join or an inner loop's header).
// JTERM_POST, JTERM_PRE: in a RETURN claim only, a FRAME SUMMARY's terms (s15): the integer that a
// `var` parameter `key` points to, or its integer field fld[k] (one level; fld -1: the pointee
// itself), as the function returns (POST) and as it was entered (PRE): `post(q.count) -
// pre(q.count) + ret = 0`. fld is read for these two kinds only; a producer sets it for them. A PRE
// term may also name a read-only reference parameter's part (s21: `peek(p P)` reads p.pos), and a
// field fld that is a slice is named by its length (pre(p.src) is p.src.len as the function was
// entered). In a return claim, JTERM_LEN of a parameter is that slice parameter's length (s21).
// JTERM_MOD: in a loop's RANKING claim only (s27), an integer cell's version FLOOR-MOD k, the r of
// x = k*q + r with 0 <= r <= k - 1 whatever x's sign (not C's `%`): a natural number, so a component
// may be bounded by it. k is the ranking's targ for the term, 2 .. JTERM_MODMAX.
// JTERM_GHOST (s31): in a loop's RANKING, or a cut-point claim at a loop's header (not a guarded
// one), a PRODUCT of the header's versions of integer cells, the monomial at index targ of the
// header's ghost list (paths_ghost offers them in that order; y*y, y*y*y, y1*x2), key its first
// factor's cell: what the loop computes as `y *? y`, followed across a trip through its factors'
// exact updates. mannadiv's `y1*x2 + y2 + y3 - x1 = 0` is a claim at its header. A ghost may also be
// the POPCOUNT of an unsigned cell the loop stores Kernighan's `x & (x - 1)` to (C.6), in [0, w],
// one less after such a trip where x was not 0: bitset's `pop(x) + n - entry(n) <= 64`. Or a FILL
// ghost (C.7): over a large unsigned array the loop stores into at a counter k's index (key the
// array's ALLOCA), max(0, a[0], .., a[k - 1]) at the header's k: histogram's `fill(hist) <= 0`.
enum { JTERM_VALUE = 0, JTERM_LEN = 1, JTERM_EACH = 2, JTERM_UPTO = 3, JTERM_ENTRY = 4, JTERM_HEAD = 5, JTERM_POST = 6, JTERM_PRE = 7,
       JTERM_MOD = 8, JTERM_MODMAX = 1 << 20, JTERM_GHOST = 9 };
typedef struct { int32_t blk, nt; int32_t key[JCLAIM_MAXT]; uint8_t tk[JCLAIM_MAXT]; __int128 coef[JCLAIM_MAXT]; __int128 rhs;
                 struct IrFunc *fn; int16_t fld[JCLAIM_MAXT];
                 int32_t targ[JCLAIM_MAXT]; } JClaim;                  // a GHOST term's index (s31), read for that kind only
// A GUARDED return claim (s7): a return claim of `fn`, as a JClaim at JCLAIM_RET (its terms and
// their parts fld, as a return claim's), that holds where each guard parameter gkey[i] is gval[i]
// at entry and, where `when` has terms (s21), where `when` holds as fn returns: `ret <= 84 where
// a0 = 48 and b0 = 36`, `pre(p.1) - pre(p.0) <= -1 where -ret <= -1` (peek returns nonzero only
// below the end). `when` is one constraint over a return claim's terms (blk JCLAIM_RET, fn this
// claim's; it need not name the returned value); ng may be 0 where it has terms. A list of its own
// beside the claims, so that no reader of a claim can take one for unguarded. gen.h owes it at fn's
// returns under its guards, and states it at every call: the bound where the arguments are those
// constants and there is no `when`, else (not a guard) or the bound. The VCs it owes name it
// ncl + its index.
// With `cut` (s30) it is a CUT-POINT claim instead, at block `blk` of fn (a forward join or a loop
// header, as a JClaim's): its terms and `when`'s (when.blk that block) a cut-point claim's terms
// there, and it holds at the block wherever its guards and `when` hold there (gcd's header: `b <= 0
// or x + y >= 1`, `when` -b <= -1 and the claim -x - y <= -1). gen.h owes it on every edge into the
// block with its guards and `when` as premises, and states it where the block's claims are as
// `not a guard | not when | sum <= rhs`. A producer that zeroes the struct makes a return claim.
enum { JGUARD_MAXP = 2 };
typedef struct { int32_t nt; int32_t key[JCLAIM_MAXT]; uint8_t tk[JCLAIM_MAXT]; __int128 coef[JCLAIM_MAXT]; __int128 rhs;
                 int32_t ng; int32_t gkey[JGUARD_MAXP]; __int128 gval[JGUARD_MAXP]; struct IrFunc *fn;
                 int16_t fld[JCLAIM_MAXT]; JClaim when; bool cut; int32_t blk; } JGuardClaim;
// A RANKING claim at a loop header: a tuple of components f_j = sum coef[j][i] * term_i + c0[j]
// over terms by value id (a cell is its version at the header; any other value dominates it, so
// its value before and after a trip is one). On each back edge, named by its predecessor `from`,
// the components before fall[e] do not rise and component fall[e] falls by at least 1 while it is
// non-negative (lexicographic, ADFG); fall[e] -1, a FREE edge, owes that some component does so,
// which may differ from trip to trip (`rank.lex`). A component may be the MAX of several rows: a
// row j with cont[j] 1 joins the rows before it (cont[0] is 0); or their MIN, cont[j] 2; one kind
// per component. fall[e] counts components, not rows; all cont 0 is one row per component. It is
// never a hypothesis: gen.h owes it on every back edge (`rank.keep`, `rank.fall`, `rank.bound`),
// and a loop of a function that must terminate with none is `outside`. A back edge it does not
// list refuses it.
// With nreg >= 1 it is PIECEWISE: region k is its guard rows reg[k].g0 .. + ng - 1 (each row >= 0,
// their conjunction G_k) and its tuple rows reg[k].t0 .. + nt - 1 (lexicographic), every row in
// exactly one of them, every edge free and every cont 0. The ranking is <rho, tuple_rho> with rho
// the largest k whose guard holds: a trip starts in some region (`rank.cover`), never moves to a
// higher one (`rank.region`), and within one lowers its tuple (`rank.lex`). A loop's, or a
// recursion measure's for a function alone in its cycle (c43: `rec.cover`, `rec.region`, `rec.lex`).
// At blk JRANK_ENTRY it is a function's measure for its recursion: over its integer parameters (or
// their slices' lengths) at entry, one component, or for a function alone in its cycle several (a
// tuple, MAX/MIN groups, regions: c42, c43), owed at every call that may close a cycle
// through it (`rec.fall`, `rec.bound`); its edges are not read. The calls `le` lists, each by its
// block and instruction index, owe only that the callee's measure not rise (`rec.le`); over the
// whole component the calls listed must close no cycle (spec 12), or the claim is refused. A loop's
// ranking claim lists none.
// With unroll k (2 .. JRANK_MAXU) it is BOUNDED UNROLLING instead, a loop's, with no rows, terms,
// edges or regions: no run of the loop takes k trips in a row, so every run takes fewer and it
// ends. gen.h owes one VC on the loop's one back edge (`rank.unroll`): k copies of the edge's path,
// each starting where the one before ends, the goal false. 0: not one.
// A PIECEWISE one may have a PREFIX, npre p >= 1 rows before its regions (rows 0 .. p - 1, each a
// component of its own, no MAX or MIN, in no region; the regions tile the rows after them): the
// ranking is <f_0, .., f_{p-1}, rho, tuple_rho>. A trip either lowers the prefix as a free edge's
// tuple falls, or keeps every prefix row from rising and owes the piecewise VCs; each of those is
// asked under the premises that no prefix row fell (`premise rank.pre j`), and that the prefix
// rows do not rise there is owed too (`rank.pre` q). A loop's only (a recursion's refuses it).
// With ti m (2 .. JRANK_MAXC) it is a DISJUNCTIVE TRANSITION INVARIANT instead (Podelski and
// Rybalchenko, LICS 2004), a loop's: rows 0 .. m - 1 (each a component of its own, no regions or
// prefix, every edge free; a row after them only cross atoms read), T_i the trips from s to s' with
// f_i(s) >= 0 and f_i(s') <= f_i(s) - 1 and its cross atoms. gen.h owes on each back edge that a trip is in some T_i, and that a trip after a run
// in T_i (from a state s0 whose terms are fresh) ends the run in some T_j (`rank.ti`). 0: not one.
enum { JRANK_MAXC = 8, JRANK_MAXT = 8, JRANK_MAXE = 8, JRANK_MAXL = 16, JRANK_MAXR = 4, JRANK_ENTRY = -1, JRANK_MAXU = 8, JRANK_MAXX = 8 };
typedef struct {
    int32_t blk, ncomp, nt, nedge;
    int32_t key[JRANK_MAXT]; uint8_t tk[JRANK_MAXT];             // as a claim's terms
    int32_t targ[JRANK_MAXT];                                    // a term's argument: JTERM_MOD's k, else 0
    __int128 coef[JRANK_MAXC][JRANK_MAXT], c0[JRANK_MAXC];
    int32_t from[JRANK_MAXE]; int8_t fall[JRANK_MAXE];
    uint8_t cont[JRANK_MAXC];                                    // row j continues a MAX (1), a MIN (2)
    uint8_t nreg; struct { uint8_t g0, ng, t0, nt; } reg[JRANK_MAXR];   // PIECEWISE regions, 0: none
    uint8_t unroll;                                              // BOUNDED UNROLLING's k, 0: none
    uint8_t npre;                                                // a PIECEWISE one's prefix rows, 0: none
    uint8_t ti;                                                  // a TRANSITION INVARIANT's relations, 0: none
    // its CROSS atoms: in relation xrel[q], f_{xa[q]}(s) - f_{xb[q]}(s0) <= xk[q] (rows of the claim)
    uint8_t nx, xrel[JRANK_MAXX], xa[JRANK_MAXX], xb[JRANK_MAXX]; __int128 xk[JRANK_MAXX];
    int32_t nle, le_blk[JRANK_MAXL], le_idx[JRANK_MAXL];      // at JRANK_ENTRY: the calls owed `<=`
    struct IrFunc *fn;
} JRank;
// A version a claim can be about: a join's or a loop header's (`head`) fresh version of a cell.
typedef struct { int32_t blk, key; const struct IrType *type; bool head; } JSlot;
// A VC a claim owes, and which claim (an index into the set it was generated with; a guarded one's,
// ncl + its index into its own list, which only a caller that passes guarded claims can receive).
typedef struct { JVc vc; int32_t claim; } JClaimVc;
// One edge into a loop header as the generator states it (its VC's hypotheses; the goal means
// nothing), and the header's versions, of the cells the loop writes and of those it only reads:
// for each, `pre` is its variable at the header's previous entry (-1 on an edge from before the
// loop) and `post` the one the edge ends with, both in THIS path's variables (one variable, for a
// cell only read). `key` is the version's cell, so one key names one quantity on every path; `tk`
// JTERM_LEN for a slice cell, whose quantity is its length.
// A CALL's path (call_paths) is the facts at a call: `from` and `at` its block and instruction
// index (as a recursion measure lists a call), `callee` the function it reaches, `pairs` the
// callee's parameters (pre: at the caller's entry when the call is a self-call, else -1; post: the
// argument), and `entry` the caller's own parameters at its entry (pre; post -1). A loop's path has
// at -1, callee NULL and no entry. `arg` is the term's argument as a ranking's targ (JTERM_MOD's k;
// 0 for every other kind): only paths_mod offers a MOD pair.
typedef struct { int32_t key, pre, post; uint8_t tk; int32_t arg; } JPathPair;
typedef struct {
    const JVc *vc; bool back; int32_t from; const JPathPair *pairs; int32_t npairs;
    int32_t at; const struct IrFunc *callee; const JPathPair *entry; int32_t nentry;
} JPath;
typedef struct { const JPath *p; int32_t n; const char *refused; } JPaths;
// What a claim VC generation covers: every claim's VCs and every obligation (ALL), the claims'
// only (CLAIMS), the function's return claims' only (POST), or a block id's claims only.
enum { JGEN_ALL = -1, JGEN_CLAIMS = -2, JGEN_POST = -3, JGEN_CLAIMS_ALLREL = -4 };   // -4: the claims' VCs, every one with every dominating fact and join (g38's second decision, g40)
// The judge's generator, offered to the proposer as calls (gen.h's jgen_offer). Each answer lives
// in the judge's region until the next call. False with `err` when the generator refuses.
typedef struct {
    void *ctx;
    // assumed[i]: claim i (a guarded one: ncl + its index) is a hypothesis only, no VC of its own; NULL: none is
    bool (*claim_vcs)(void *ctx, struct IrFunc *f, const JClaim *cl, int32_t ncl, const JGuardClaim *gc, int32_t ngc,
                      int32_t only, const uint8_t *assumed, JClaimVc **out, int32_t *nout, char *err, uint32_t errcap);
    bool (*slots)(void *ctx, struct IrFunc *f, JSlot **out, int32_t *nout, char *err, uint32_t errcap);
    bool (*terms)(void *ctx, struct IrFunc *f, int32_t blk, JSlot **out, int32_t *nout, char *err, uint32_t errcap);
    // tk: each key's kind (JTERM_VALUE, JTERM_LEN), or NULL when every key is a value
    bool (*term_kinds)(void *ctx, struct IrFunc *f, int32_t blk, const int32_t *keys, const uint8_t *tk, int32_t n, uint8_t *kind,
                       char *err, uint32_t errcap);
    // the edges into loop header `header`, with the claims `cl` as the generator states them
    bool (*paths)(void *ctx, struct IrFunc *f, const JClaim *cl, int32_t ncl, int32_t header, JPaths *out,
                  char *err, uint32_t errcap);
    // the same paths, with a MOD pair (JTERM_MOD, arg k) appended for each integer cell the loop
    // writes and divides or takes a remainder of by a constant k, as read at the header (s27): its
    // residue's variable at the previous entry and at the edge's end, defined in the path's VC.
    // Asked apart, so that no stage that takes every pair of paths() as a term names one
    bool (*paths_mod)(void *ctx, struct IrFunc *f, const JClaim *cl, int32_t ncl, int32_t header, JPaths *out,
                      char *err, uint32_t errcap);
    // the same paths with a GHOST pair (JTERM_GHOST, arg its index) appended per product of the
    // header's cells the loop computes and can follow across a trip (s31): its variable at the
    // previous entry and at the edge's end, defined in the path's VC. Asked apart, as paths_mod is
    bool (*paths_ghost)(void *ctx, struct IrFunc *f, const JClaim *cl, int32_t ncl, int32_t header, JPaths *out,
                        char *err, uint32_t errcap);
    // f's calls that may close a recursion cycle through it: per direct one, the facts at the call,
    // and per parameter of the callee its variable at f's entry (when f is the callee) and the
    // argument's at the call
    bool (*call_paths)(void *ctx, struct IrFunc *f, const JClaim *cl, int32_t ncl, JPaths *out, char *err, uint32_t errcap);
    // f's WRITTEN measure (`decreasing`) as the generator reads it, one row at f's entry; false when
    // f writes none or the generator cannot read it as a sum
    bool (*measure)(void *ctx, struct IrFunc *f, JRank *out, char *err, uint32_t errcap);
    // the VC a ranking claim UNROLL k at loop header `header` owes (`rank.unroll`), with the claims
    // `cl`, as the judge states it: k copies of the loop's one back-edge path, the goal false. False
    // with `err` where the generator refuses the claim (a loop of more than one back edge, k out of
    // range) or the function
    bool (*unroll)(void *ctx, struct IrFunc *f, const JClaim *cl, int32_t ncl, int32_t header, int32_t k, const JVc **out,
                   char *err, uint32_t errcap);
    // the guarded return claims (s7, s21) that paths, paths_mod and call_paths state from now on, at
    // calls as a VC states them, or none (NULL); `gc` must live until the next call of this
    void (*guarded)(void *ctx, const JGuardClaim *gc, int32_t ngc);
    // g42: every VC and path built from now on with every dominating fact and join and the
    // congruences (the judge's second decision's VCs), until called with false
    void (*allrel)(void *ctx, bool on);
    // C.1: every VC and path built from now on SPLITS a join's disjunct at a call's guarded `when`
    // claim (D and `not when` | D and the claim's sums), as a VC built with allrel does, until called
    // with false
    void (*split)(void *ctx, bool on);
} JudgeGen;

#endif // LAIN_JUDGE_FORMAT_H
