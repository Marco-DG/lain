#ifndef AST_H
#define AST_H

#include "utils/arena.h"
#include "token.h"

/*──────────────────────────────────────────────────────────────────╗
│ FORWARD DECLARATIONS                                              │
╚──────────────────────────────────────────────────────────────────*/

typedef struct Id Id;

typedef struct Decl Decl;
typedef struct Stmt Stmt;
typedef struct Expr Expr;

typedef struct IdList IdList;
typedef struct ExprList ExprList;
typedef struct StmtList StmtList;
typedef struct DeclList DeclList;

/*──────────────────────────────────────────────────────────────────╗
│ IDENTIFIER NODE                                                   │
╚──────────────────────────────────────────────────────────────────*/

typedef struct Id {
    isize       length;
    const char* name;
} Id;

/*──────────────────────────────────────────────────────────────────╗
│ TYPE NODE                                                   │
╚──────────────────────────────────────────────────────────────────*/

// Ownership mode for linear type system
typedef enum {
    MODE_OWNED,    // mov T - linear, must consume exactly once
    MODE_SHARED,   // T     - immutable borrow (default)
    MODE_MUTABLE,  // mut T - mutable borrow
} OwnershipMode;

typedef enum {
    TYPE_SIMPLE,    // e.g. "u8", "Kind"
    TYPE_ARRAY,     // e.g. "u8[]"
    TYPE_SLICE,     // e.g. "u8[:0]"
    TYPE_POINTER,   // pointer to element type, e.g. "u8 *"
    TYPE_UNION,     // T | m1 | m2 — value type (element_type) + nullary markers (union_markers)
    TYPE_COMPTIME,  // comptime modifier
    TYPE_VARIANT,   // inner payload of an ADT variant
    TYPE_FUNC,      // non-capturing function pointer: *func(params) ret / *proc(params) ret
    TYPE_META,      // the meta-type `type` — the "type" of a type parameter (`T type`)
    TYPE_VECTOR,    // SIMD vector `Vec(N, T)`: N lanes of element type T
    TYPE_NONE,      // the "type" of a call whose callee has no result (vc1). NULL means NOT KNOWN,
                    // and every conversion check skips it; this is known, and is no value.
    TYPE_CONST,     // a VALUE given as a type argument, `Buf(4)` / `Buf(SIZE)`: size_expr holds it,
                    // and array_len its value once monomorphization has evaluated it
} TypeKind;

/* P2/S2: the value-range refinement carried ON a type — the interval component
   of a refinement predicate {ν : τ | lo ≤ ν ≤ hi}. `known == false` is ⊤ (no
   refinement / the type's full width). This is the first piece of the canonical
   refinement that will absorb the name-keyed VRA facts (relational/difference
   constraints follow later); during the migration it is DUAL-WRITTEN alongside
   the existing RangeTable / alias-constraint machinery, so removing it changes
   nothing yet — it only makes the fact travel WITH the type. */
typedef struct Refinement {
    bool    known;      // false ⇒ ⊤ (no interval refinement)
    int64_t lo, hi;     // inclusive bounds when known
} Refinement;

// ── the effect lattice ──────────────────────────────────────────────────────────────────
// Declared HERE, above Type, because a function-POINTER type carries an effect row (E.5/E.6):
// the arrow's bound is part of the type, so the lattice must exist before the type does.
typedef enum {
    EFFECT_UNMODELLED_WRITE   = 1 << 0,  // writes mutable GLOBAL state (a hidden side effect; a var-param
                              //   mutation is declared/exclusive, not an effect)
    EFFECT_DIVERGE = 1 << 1,  // may not terminate: unbounded `while` or recursion
    EFFECT_RAISES  = 1 << 2,  // `panic` (later: propagates an error value)
    EFFECT_IO      = 1 << 3,  // calls a `proc` / `extern proc` (external side effects)
    EFFECT_ALLOC   = 1 << 4,  // allocates from an Arena
} Effect;
typedef unsigned EffectSet;

// ⊤ — "may do anything", the default row of a declaration with no body (E.5). It is the join of
// every SAYABLE effect, not a hand-picked list, so that every bit in it can be taken back by a
// word the row accepts. EFFECT_UNMODELLED_WRITE is excluded for exactly that reason: `write` is
// rejected by the row parser (Lain has no mutable global state), so a ⊤ containing it would be
// a bound no annotation could discharge. Mirrors IR_EFFECT_TOP.
#define EFFECT_TOP (EFFECT_DIVERGE | EFFECT_RAISES | EFFECT_IO | EFFECT_ALLOC)

typedef struct Type {
    TypeKind kind;
    OwnershipMode mode;         // Ownership semantics (owned/shared/mutable)
    Id* base_type;              // The base type, e.g., "u8"
    struct Type* element_type;  // Used for nested arrays, e.g., "SomeType[][]"

    /* For fixed-length arrays (TYPE_ARRAY), or -1 for dynamic-length arrays:
       - array_len >= 0 : a compile-time fixed length (u8[5])
       - array_len == -1 : dynamic-length array / runtime slice (u8[])
    */
    isize array_len;

    /* Sized-slice annotations: i32[out.len], i32[>= n], i32[a.len + b.len]
       size_expr  == NULL → no size constraint (plain dynamic slice)
       size_relop == TOKEN_EQUAL_EQUAL → arr.len == size_expr  (i32[out.len])
       size_relop == other relop       → arr.len relop size_expr (i32[>= n])
    */
    struct Expr *size_expr;
    TokenKind    size_relop;
    bool         size_of_param;   // a type parameter stands for this type: its length came from an argument (kl1b, for a message)

    /* A local `var a T[n]` with a runtime length and NO initializer is an
       OWNED stack array (a VLA), realized in C as `T a[n]` with native
       indexing — distinct from a sized-slice VIEW (a parameter, or an
       initialized `var s = arr[a..b]`), which stays a fat `{len,ptr}`. Set only
       by the var-declaration parser. */
    bool         is_vla;

    /* `T[:0]`: the slice is followed by a 0 element. 0 is the only sentinel (parser/type.h). */
    bool        has_sentinel;

    /* TYPE_POINTER only: `*var T` sets this — the POINTEE is mutable, so the C type
       is `T*` (not `const T*`). Purely a const-ness flag on the raw pointer; it does
       NOT change mode (stays MODE_SHARED: a raw pointer is by-value, single-deref),
       so it does not perturb borrow/deref/param lowering the way MODE_MUTABLE would. */
    bool        pointee_mutable;
    /* TYPE_POINTER only: `*volatile T` / `*volatile var T` sets this. Every read and write
       through the pointer (its fields and elements included) is one access the C compiler
       keeps: lowering makes each a call to an `effects io` intrinsic (lower.h). */
    bool        pointee_volatile;

    /* TYPE_FUNC (non-capturing function pointer, `*func(P..)R [effects ...]`):
       func_params = ordered parameter types; element_type = return type (NULL = void).

       ★ THE ARROW CARRIES A ROW, not a boolean. It used to be `func_is_total`, so the type
       system's effect bound on a function pointer had exactly TWO points — `*func` (total and
       pure) and `*proc` (anything) — spelled by a keyword, which is the same defect the
       declaration side had before E.4 and one the row removes here identically:
       `*func(i32) i32` is the bound ∅ and `*func(i32) i32 effects io` admits exactly `io`.
       Assignment is row CONTAINMENT (the source's row ⊆ the arrow's), which subsumes the old
       `func <: proc` subtyping, and a call through the pointer charges the arrow's row, which
       is what an indirect call could not express before: "may print, but terminates". */
    struct TypeList *func_params;
    EffectSet       func_effects;

    /* Generic type-application `Vec(i32)`: a TYPE_SIMPLE whose base_type names a
       generic type, with the concrete type arguments here (NULL = not an
       application). Sema instantiates it and rewrites the node to the instance. */
    struct TypeList *type_args;

    /* TYPE_UNION `T | m1 | m2`: element_type = the value type T; union_markers =
       the ordered nullary marker names. Sema lowers this to a niche-optimized
       anonymous enum (one payload variant T + one empty variant per marker). */
    struct IdList *union_markers;

    /* P2/S1: cached integer width/signedness on the node, so the type name
       ("i32") is parsed once instead of on every width query.
       int_width_cache: 0 = not computed yet, -1 = not an integer, 1..64 = width, and 65..128 for
       a WIDE type sema builds (Phase 7), which no name parses to. */
    short int_width_cache;
    bool        int_signed_cache;

    /* P2/Stage0: the mode/refinement-stripped canonical CORE of this type.
       Set to the interned core by every constructor; ownership wrappers
       (type_move/type_mut) inherit it via struct-copy, so `mov i32`, `var i32`
       and `i32` all share one canon. NULL only on Types built without a
       constructor — core_identical() falls back to pointer identity there. */
    struct Type *canon;

    /* P2/S2: value-range refinement carried on the type (interval component of
       {ν:τ | P(ν)}). Populated (dual-write) from refinement aliases / param
       constraints / inferred ranges; ⊤ (known=false) by default. */
    Refinement refine;

    /* F3.5 Path-F: set on the (fresh, per-occurrence) result type of a widened
       `+`/`-`/`*` — e.g. i32+i32 -> i33. It marks a CONSERVATIVE widening whose
       narrowing back to an operand-width type is judged by the window policy
       (check_value_fits_type — still catches a KNOWN overflow) rather than the
       fail-closed lossy-narrowing check, so idiomatic `x = x + 1` / `s = s + v`
       stay ergonomic while a genuine truncation (`i32 -> i8`) is still rejected.
       Stripped when the value is bound to a variable (it becomes a real iN). */
    bool arith_widened;

    struct Variant* variant; // For TYPE_VARIANT
} Type;


/*──────────────────────────────────────────────────────────────────╗
│ LIST NODES                                                        │
╚──────────────────────────────────────────────────────────────────*/

typedef struct IdList {
    Id*       id;
    IdList*   next;
    struct DeclList *fields;  // F3.4 payload markers: a union marker `Err{a T, ...}`
                              // carries these fields (NULL for a nullary marker).
} IdList;

typedef struct ExprList {
    Expr*       expr;
    ExprList*   next;
    // A construction's argument may name its field (`Point(y: 20, x: 10)`, nc1). `order` is where
    // the argument was WRITTEN: the parser sets -(index + 1) on a named argument (not yet placed);
    // sema (sema_named_args) moves the argument to its field's position and sets order = index;
    // lowering evaluates the arguments in that order. Unnamed: name NULL, order unused.
    Id*         name;
    int         order;
} ExprList;

typedef struct StmtList {
    Stmt*       stmt;
    StmtList*   next;
} StmtList;

typedef struct DeclList{
    Decl*       decl;
    DeclList*   next;
} DeclList;

typedef struct TypeList {
    struct Type*     type;
    struct TypeList* next;
} TypeList;

/*──────────────────────────────────────────────────────────────────╗
│ DECLARATION NODES                                                 │
╚──────────────────────────────────────────────────────────────────*/

typedef enum {
    DECL_VARIABLE,
    // ★ DECL_PROCEDURE and DECL_EXTERN_PROCEDURE are DELETED with the `proc` keyword. Nothing
    // could construct them once the parser rejected `proc`, and an unconstructible kind is worse
    // than dead code: every `k == DECL_FUNCTION || k == DECL_PROCEDURE` chain still READ as though
    // two kinds of callable existed, which is exactly the two-mechanism picture the effect row
    // replaced. 43 such disjuncts are gone with them.
    DECL_FUNCTION,
    DECL_EXTERN_FUNCTION,
    DECL_STRUCT,
    DECL_ENUM,
    DECL_IMPORT,
    DECL_EVAL_IMPORT,
    DECL_DESTRUCT,
    DECL_EXTERN_TYPE,
    DECL_TYPE_ALIAS, // New: type Name = Expr
    DECL_STATIC_ASSERT, // module-scope `assert <constant expression>` (DECIDE-O)
} DeclKind;

typedef struct {
    struct Expr *cond;   // a bool constant expression: literals, operators, @sizeof, @alignof
} DeclStaticAssert;

typedef struct {
    Id *name;
} DeclExternType;

typedef struct {
    IdList* names;  // The fields to extract
    Type*   type;   // The struct type
} DeclDestruct;

typedef struct {
    Id*   name;
    Type* type;

    // OPTIONAL "in <identifier>" annotation used in struct field
    // definitions like: `cursor u8 in text`
    
    // Equation-style constraints: b int != 0, x int >= 0 and <= 100
    ExprList* constraints;
    
    bool  is_parameter; // New: true if this is a function parameter
    bool  is_mutable;   // New: true if declared with 'var' (mutable binding)
    struct Expr* init;  // top-level constant initializer (`NAME T = expr`), else NULL
} DeclVariable;

typedef struct {
    Id* name;
    Expr* expr; // The right-hand side of type Alias = Expr
    struct ExprList *constraints; // Q-002 refinement: type Foo = int >= 0 and <= 100
} DeclTypeAlias;

typedef struct Variant {
    Id*       name;
    DeclList* fields; // NULL if no fields (like a simple enum variant)
    struct Variant* next;
} Variant;

typedef struct EnumDecl {
    Id* type_name;          // Enum name
    Variant* variants;      // Linked list of variants
    DeclList* type_params;  // generic params `type R(T type){...}` (NULL = non-generic)
    bool is_union;          // synthesized from `T | m1 | m2` (payload variant `some` + markers)
    int backing_bits;       // `type K u8 { A, B }`: the DECLARED width (8/16/32/64), 0 = none.
                            // Only a plain enum carries one; the parser refuses the rest.
    bool is_ordered;        // DECIDE-U: [ordered] — every payload keeps its declaration order
} DeclEnum;

typedef struct StructDecl {
    Id* name;          // Struct name
    DeclList* fields;  // List of fields (should be DeclList)
    bool is_packed;    // Q-002 / Sprint 19: bit-exact layout via [packed]
    bool is_ordered;   // DECIDE-U: [ordered] — storage keeps the declaration order
    DeclList* type_params;  // generic params `type Vec(T type){...}` (NULL = non-generic)
} DeclStruct;

// F3.3 effect row: the closed lattice of effects a function may have, inferred and
// propagated by set inclusion (callee.effects ⊆ caller.effects). It unified what three
// separate analyses decided (W130's has-effects walk, since deleted, the emit const/pure
// classification, and func/proc + termination) into one artifact. A function with no
// stated row is exactly one whose effects avoid IO and Diverge (pure + total).

typedef struct {
    Id*         name;           // Function name
    DeclList*   params;         // Parameters (linked list or array)
    Type*       return_type;    // Changed to Type* to support array types
    StmtList*   body;           // Function body
    ExprList*   pre_contracts;  // New: pre-conditions (requires/pre)
    ExprList*   post_contracts; // New: post-conditions (ensures/post)
    ExprList*   return_constraints; // Equation-style: func f() int >= 0
    // F3: `effects io, alloc` — a declared UPPER BOUND on the effect row. The row is already
    // computed (analysis/effects.h, on the IR); this lets the language STATE a bound and have it checked, so
    // "this hot path allocates nothing" becomes a compile error rather than a code review.
    // Same rule as F1: believed on an extern, CHECKED against the inferred row with a body.
    bool        effects_declared;
    EffectSet   effects_bound;
    Id*         ret_borrow_of;     // F1: `... var i32 in a` — the parameter the RETURNED
                                   // reference borrows. On an EXTERN this is believed (there
                                   // is no body to check it against, which is what `extern`
                                   // means); on a function WITH a body it is CHECKED against
                                   // the mask the borrow pass infers, because an annotation
                                   // the compiler trusts and never verifies is defect D-4.
    struct Expr* decreasing_measure; // `func f(...) R decreasing <measure>`: permits
                                     // recursion — each self-call must strictly decrease
                                     // this well-founded (>=0) measure. NULL = no recursion.
    // Did the PROGRAMMER write it? Sema's inference installs its candidate in the same field, so by
    // lowering the two are indistinguishable, and Annex B makes the code depend on the difference
    // (E011 when no measure is given, E082 when a given one fails), as for a loop (`measure_written`).
    // Set at PARSE time (I.130: an inferred self-call measure turned a cycle's E011 into E082).
    bool        decreasing_written;
    bool        is_extern;      // true for “extern func”
    Id*         link_name;      // an extern whose C name is not `name` (names.h); NULL when it is
    bool        is_variadic;    // true for “...”
    bool        is_cold;        // @cold:     GCC moves to .text.cold, pessimizes branch
    bool        is_hot;         // @hot:      GCC optimizes aggressively, prefers inline
    bool        is_allocator;   // @allocator: return ptr doesn't alias any existing ptr
    bool        is_noreturn;    // @noreturn:  function never returns (exit, panic, etc.)
} DeclFunction;

typedef struct {
    Id *module_name;   // contains "foo.bar"
    Id *alias;         // `import foo.bar as baz` → baz; else NULL (qualifier = last segment)
    IdList *selected;  // `import foo.{a, b}` → [a, b] brought unqualified; NULL = whole (qualified only)
} DeclImport;

// Attribute support (Q-017): [name] or [name(args)] before declarations
typedef struct Attr {
    Id *name;             // attribute name (e.g., "fast_math", "private")
    struct ExprList *args; // optional args
    struct Attr *next;
} Attr;

typedef struct Decl {
    DeclKind kind;
    union {
        DeclVariable    variable_decl;
        DeclStruct      struct_decl;
        DeclEnum        enum_decl;
        DeclFunction    function_decl;
        DeclImport      import_decl;
        DeclDestruct    destruct_decl;
        DeclExternType  extern_type_decl;
        DeclTypeAlias   type_alias_decl;
        DeclStaticAssert static_assert_decl;
    } as;
    isize line;  // NEW
    isize col;   // NEW
    Attr *attributes;   // Q-017: linked list of attributes; NULL if none
    bool is_private;    // Q-018: cached from [private] attribute (default: false = public)
    const char *defining_module;  // Q-018: module path where this decl was defined (set by load_module); NULL = current/main
} Decl;

/*──────────────────────────────────────────────────────────────────╗
│ STATEMENT NODES                                                   │
╚──────────────────────────────────────────────────────────────────*/

typedef enum {
    STMT_VAR,
    STMT_ASSIGN,
    STMT_EXPR,
    STMT_IF,
    STMT_FOR,
    STMT_CONTINUE, // continue has no payload
    STMT_BREAK,     // break has no payload
    STMT_MATCH_CASE,
    STMT_MATCH,
    STMT_USE,
    STMT_RETURN,
    STMT_UNSAFE,
    STMT_WHILE,
    STMT_DEFER,
    STMT_ASSERT,        // assert(pred) / assume(pred) — `is_assume` picks which. The IR has
                        // had IR_ASSERT and IR_ASSUME from the start; the LANGUAGE could not
                        // say either, so a programmer could not state a checked obligation
                        // inline nor hand the analyzer a fact it cannot infer.
    STMT_COMPTIME_IF,
} StmtKind;

typedef struct {
    struct Expr *cond;
    bool         is_assume;   // false = assert (must be PROVEN), true = assume (a given)
} StmtAssert;

typedef struct {
    Id*         name;     // Variable declaration
    Type*       type;     // NULL if no annotation
    Expr*       expr;     // NULL if no init
    bool        is_mutable; // New: true if declared with 'var'
    Expr*       in_expr;  // NULL, or the container for `var p *T in arr` (local pointer invariant)
} StmtVar;

typedef struct {
    //Id*         name;       // Assignment target
    Expr*       target;     // Assignment target (any expression, typically an identifier or member‐access)
    Expr*       expr;       // Assigned expression
    bool        is_const;    // ← new field: true if turned into a decl
} StmtAssign;

typedef struct {
    Expr* expr; // Expression used as a statement
} StmtExpr;

typedef struct {
    Expr *target;     // the thing being aliased (identifier or member)
    Id   *alias_name; // the new local name
} StmtUse;

typedef struct StmtIf {
    Expr *cond;
    StmtList *then_body;
    StmtList *else_branch;  // possibly NULL, or a single-item list if it’s an “else if”
  } StmtIf;

typedef struct {
    Id       *index_name;  // may be NULL if you wrote `for c in …`
    Id       *value_name;  // always non‐NULL
    Expr     *iterable;
    StmtList *body;
    ExprList *invariants;  // `invariant P` clauses (spec 09, loop invariants), NULL if none
} StmtFor;

typedef struct {
    Expr     *cond;
    Expr     *measure;   // termination measure (NULL = unbounded, banned in func)
    // Did the PROGRAMMER write `decreasing ...`, as opposed to sema inferring one? The two are
    // indistinguishable in `measure` by the time lowering runs, because inference INSTALLS its
    // candidate in the same field — and the difference is load-bearing twice over: Annex B makes
    // the diagnostic depend on it (E011 for a loop whose measure is neither given nor inferable,
    // E082 for one that is present and fails), and D-44's rule is about a claim the PROGRAMMER
    // made, not one the compiler guessed.
    bool      measure_written;
    StmtList *body;
    ExprList *invariants;  // `invariant P` clauses (spec 09, loop invariants), NULL if none
} StmtWhile;

typedef struct StmtMatchCase {
    ExprList        *patterns;        // NULL for `else`
    StmtList        *body;
    struct StmtMatchCase   *next;
} StmtMatchCase;

typedef struct {
    Expr *value;
    StmtMatchCase *cases;
    bool is_borrowed;  // true for `case &expr { ... }` — non-consuming match
} StmtMatch;

typedef struct {
    Expr *value;    // the expression to return
} StmtReturn;

typedef struct {
    StmtList *body;
} StmtUnsafe;

typedef struct {
    struct Stmt *stmt; // The statement to be executed later (usually a block or an expression)
} StmtDefer;

typedef struct {
    Expr *cond;              // compile-time condition (e.g. @os == .Linux)
    StmtList *then_body;
    StmtList *else_branch;   // NULL if no else
    bool evaluated;          // true after sema has resolved this
    bool is_taken;           // which branch was selected (true = then, false = else)
} StmtComptimeIf;

typedef struct Stmt {
    StmtKind kind;
    isize line;  // source line number
    isize col;   // source column number
    union {
        StmtVar         var_stmt;
        StmtAssign      assign_stmt;
        StmtExpr        expr_stmt;
        StmtIf          if_stmt;
        StmtFor         for_stmt;
        StmtUse         use_stmt;
        StmtMatch       match_stmt;
        StmtReturn      return_stmt;
        StmtUnsafe      unsafe_stmt;
        StmtWhile       while_stmt;
        StmtDefer       defer_stmt;
        StmtAssert      assert_stmt;
        StmtComptimeIf  comptime_if_stmt;
    } as;
} Stmt;

/*──────────────────────────────────────────────────────────────────╗
│ EXPRESSION NODES                                                  │
╚──────────────────────────────────────────────────────────────────*/

typedef enum {
    EXPR_BINARY,
    EXPR_UNARY,
    EXPR_IDENTIFIER,
    EXPR_LITERAL,
    EXPR_MEMBER,
    EXPR_CALL,
    EXPR_STRING,
    EXPR_CHAR,
    EXPR_RANGE,
    EXPR_INDEX,
    EXPR_MOVE,
    EXPR_MUT, // New
    EXPR_CAST, // x as Type
    EXPR_FLOAT_LITERAL,
    EXPR_MATCH,
    EXPR_TYPE,      // a resolved Type* used as a parameter value
    EXPR_ANON_STRUCT,
    EXPR_ANON_ENUM,
    EXPR_ARRAY_LITERAL,
    EXPR_ARRAY_COMPREHENSION,   // [ body for idx in start..end ]
    EXPR_BUILTIN,
    EXPR_ADDR,   // &lvalue — address of an element
    EXPR_DEREF,  // *ptr   — dereference a pointer (safe when ptr in arr proven)
    EXPR_TRY,    // try <expr> — if a `T | markers` value is a marker, return it from
                 // the enclosing function; otherwise the expression is the value T.
    EXPR_ELSE,   // <expr> else <arm> — if a marker, evaluate <arm> (a fallback value
                 // or `panic`); otherwise the value T. The recoverable-error handler.
    EXPR_FORALL, // forall k in lo..hi: P — a contract's quantifier (spec 12), never code
} ExprKind;

typedef enum {
    BUILTIN_OS,
    BUILTIN_ARCH,
    BUILTIN_LIKELY,          // @likely(cond)        → __builtin_expect(!!(cond), 1)
    BUILTIN_UNLIKELY,        // @unlikely(cond)      → __builtin_expect(!!(cond), 0)
    // SIMD / bit-scan intrinsics (proof_licensed_performance.md §4). All single-arg.
    BUILTIN_CTZ,             // @ctz(x)      → __builtin_ctz      (count trailing zeros → u32)
    BUILTIN_CLZ,             // @clz(x)      → __builtin_clz      (count leading zeros  → u32)
    BUILTIN_POPCOUNT,        // @popcount(x) → __builtin_popcount (set-bit count        → u32)
    BUILTIN_MOVEMASK,        // @movemask(v) → _mm{256,}_movemask_epi8 (Vec(N,u8) → u32 bitmask)
    BUILTIN_LOAD,            // @load(T, ptr, off) → read sizeof(T) bytes at ptr+off into a vector T
    BUILTIN_SPLAT,           // @splat(T, x)       → a vector T with every lane = x
    BUILTIN_STORE,           // @store(ptr, off, v)→ write vector v to ptr+off (sizeof(v) bytes)
    BUILTIN_SHUFFLE,         // @shuffle(tbl, idx) → per-lane table lookup (pshufb): r[i]=tbl[idx[i]]
    BUILTIN_SIZEOF,          // @sizeof(T)  → usize: the size of T as the C backend lays it out
    BUILTIN_ALIGNOF,         // @alignof(T) → usize: its alignment
} BuiltinKind;

typedef struct {
    DeclList* fields;
} ExprAnonStruct;

typedef struct {
    Variant* variants;
} ExprAnonEnum;

typedef struct {
    Expr*       left;   // Left operand
    TokenKind   op;     // Operator
    Expr*       right;  // Right operand
    bool        l3_upper_dead; // L3: upper-bound part of `ptr in arr` is dead code
    bool        l3_lower_dead; // L3: lower-bound part of `ptr in arr` is dead code
} ExprBinary;

typedef struct {
    TokenKind   op;     // Unary operator
    Expr*       right;  // Right operand
} ExprUnary;

typedef struct {
    Expr*       expr;   // The expression being moved
} ExprMove;

typedef struct {
    Expr*       expr;   // lvalue whose address is taken (&expr)
} ExprAddr;

typedef struct {
    Expr*       expr;   // pointer being dereferenced (*ptr)
} ExprDeref;

typedef struct {
    Expr*       expr;
} ExprMut; // New

// F3.5 tiered casts: the policy for an out-of-range narrowing.
//   as   (PROVEN)     — must be proven to fit; a plain reinterpret in C.
//   as?  (CHECKED)    — runtime bounds check, traps (abort) on overflow.
//   as%  (WRAPPING)   — modular truncation (the C narrowing cast; -fwrapv-safe).
//   as|  (SATURATING) — clamp to the target type's [min,max].
// PROVEN must be 0 so a zero-initialized ExprCast defaults to the plain cast.
typedef enum {
    CAST_PROVEN = 0,
    CAST_CHECKED,
    CAST_WRAPPING,
    CAST_SATURATING,
} CastKind;

typedef struct {
    Expr*       expr;        // expression being cast
    Type*       target_type; // target type
    CastKind    kind;        // F3.5: as / as? / as% / as|
} ExprCast;


typedef struct {
    Id*         id;   // Identifier name
    bool        via_qualifier; // true if rewritten from `Module.name` (exempt from glob-retirement)
    // The variant a bare name denotes, set by the resolver when it rewrites `Red` to
    // `<mod>_<Enum>_Red` (I.105). Read it, never the mangled name's suffix: `Dark_Red` ends in `_Red`.
    Variant*    variant;
} ExprIdentifier;

typedef struct {
    int64_t     value;  // Literal integer value (64-bit; was 32-bit int — truncated
                        // any literal above 2^31-1, e.g. i64/u64 constants).
    bool        is_bool;// `true` / `false`: value 1 / 0, typed `bool` (not an integer)
} ExprLiteral;

typedef struct {
       Expr *target;    // the “a”
       Id   *member;    // the “b”
} ExprMember;

typedef struct {
    Expr*       callee;   // The function being called (could be an identifier or another expression)
    ExprList*   args;     // A list of argument expressions
} ExprCall;

typedef struct {
    const char* value;
    isize       length;
} ExprString;

typedef struct {
    Expr *start;
    Expr *end;
    bool  inclusive;    // true for '..=' (inclusive), false for '..' (exclusive)
} ExprRange;

typedef struct {
    // UNSIGNED: a character literal is a u8, 0..255. As plain `char` (signed here) `'\xff'` was
    // stored as -1, and the lowering made it the IR constant -1, so the range analysis proved
    // `'\xff' + 1` fits a u8 and the C wrapped it to 0.
    unsigned char value;
} ExprChar;

typedef struct {
    double value;
} ExprFloat;

typedef struct {
    Expr *target;   // e.g. the `text`
    Expr *index;    // e.g. the `start..cursor` (an ExprRange)
} ExprIndex;

typedef struct ExprMatchCase {
    ExprList        *patterns;        // NULL for `else`
    struct Expr     *body;
    struct ExprMatchCase   *next;
} ExprMatchCase;

typedef struct {
    struct Expr *value;
    ExprMatchCase *cases;
    bool is_borrowed;  // true for `case &expr { ... }` — non-consuming match
} ExprMatch;

// `try <operand>` — F3.4 error propagation. `operand` has a `T | markers` union
// type; when it is a marker, the enclosing function returns that marker (widened
// into its own return union); otherwise the expression's value is the payload T.
// `operand_enum`/`return_enum` are the lowered niche enums, resolved by sema so
// emit can test the marker sentinels and re-encode the propagated marker.
typedef struct {
    struct Expr *operand;
    struct Decl *operand_enum;   // the `T | markers` union enum of `operand`
    struct Decl *return_enum;    // the enclosing function's return union enum
} ExprTry;

// `<operand> else <arm>` — F3.4 recoverable handling. When `operand` is a marker,
// the expression's value is `arm` (a fallback value of type T, or `panic`, which
// aborts); otherwise it is the payload T. `is_panic` marks `else panic(...)`,
// whose arm never yields a value (it aborts), so no T-typed result is required.
typedef struct {
    struct Expr *operand;
    struct Expr *arm;
    struct Decl *operand_enum;
    bool         is_panic;
    bool         arm_is_return;  // `else return X` — on failure, `return X` from the
                                 // enclosing function (X coerced to its return type).
                                 // The propagation bridge: map a failure to your own
                                 // union marker without materializing `T | Overflow`.
} ExprElse;

typedef struct {
    Type *type_value; // The resolved type
} ExprType;

typedef struct {
    ExprList *elements;
} ExprArrayLiteral;

typedef struct {
    struct Expr *body;   // element expression, references `idx`
    Id          *idx;    // loop variable, bound inside `body`
    struct Expr *range;  // an EXPR_RANGE giving the index bounds
} ExprArrayComprehension;

typedef struct {
    Id          *var;    // the bound variable, a fresh local of the range's integer type
    struct Expr *range;  // an EXPR_RANGE: lo..hi or lo..=hi
    struct Expr *body;   // a bool, read with `var` bound; extends as far right as it can
    struct Type *var_type;   // the variable's type, set by resolve (the range's integer type)
} ExprForall;

typedef struct {
    BuiltinKind builtin_kind;
    struct Expr *arg;   // argument for @likely/@unlikely; NULL for @os/@arch
    // @load(T, ptr, off):   vec_type = T,  arg = ptr, arg2 = off
    // @splat(T, x):          vec_type = T,  arg = x
    // @store(ptr, off, v):   arg = ptr, arg2 = off, arg3 = v
    // @shuffle(tbl, idx):    arg = tbl, arg2 = idx
    struct Type *vec_type;
    struct Expr *arg2;
    struct Expr *arg3;
} ExprBuiltin;

typedef struct Expr {
    ExprKind kind;
    isize line;  // source line number
    isize col;   // source column number
    union {
        ExprBinary      binary_expr;
        ExprUnary       unary_expr;
        ExprIdentifier  identifier_expr;
        ExprLiteral     literal_expr;
        ExprMember      member_expr;
        ExprCall        call_expr;
        ExprString      string_expr;
        ExprChar        char_expr;
        ExprRange       range_expr;
        ExprIndex       index_expr;
        ExprMove        move_expr;
        ExprMut         mut_expr; // New
        ExprCast        cast_expr;
        ExprFloat       float_expr;
        ExprMatch       match_expr;
        ExprType        type_expr;
        ExprAnonStruct  anon_struct_expr;
        ExprAnonEnum    anon_enum_expr;
        ExprArrayLiteral array_literal_expr;
        ExprArrayComprehension array_comprehension_expr;
        ExprTry         try_expr;
        ExprElse        else_expr;
        ExprBuiltin     builtin_expr;
        ExprAddr        addr_expr;
        ExprDeref       deref_expr;
        ExprForall      forall_expr;
    } as;
    Type *type;
    Decl *decl;      // The declaration this expression refers to (if any)
    bool  is_global; // True if this refers to a global symbol
    int   inner_pattern; // inside a variant pattern: k+1 tests variant k of the field's enum, -1 binds a name, 0 not judged
    bool  ro_root;    // a call argument whose storage is an IMMUTABLE binding's (an immutable
                      // local array, a module constant): the callee must not write it
    bool  load_ref;   // rv1: a call returning `var T`, used where a T VALUE is taken: lowering
                      // reads through the reference (ownership_spelling.h decides the position)
    struct TextCopy *text_copy; // resolve: a name bound by `var s = "abc"`, its own copy of the text
    long   made_line;      // resolve: the line that declares this local, for a message, and how it does:
    char   made_how;       // 't' with a type written, 'c' from a call, 'v' from another value
    int8_t local_writable; // resolve: an identifier naming a LOCAL binding, 1 writable (a `var`
                      // binding or a `var` parameter), 2 not; 0 = not a local (or not resolved)
    bool  checked_ok; // Q1: a checked op (`+?`/`as?`) that IS handled by an
                      // enclosing `else` — set top-down before inference; a bare
                      // checked op leaves it false and is rejected (must handle).
    bool  idx2d_ovf_ok; // `i*w` row-base of a recognized 2D index `a[i*w+j]` over
                        // `a[h*w]` (i<h,j<w): i*w < h*w = len(a), so it cannot
                        // overflow — the `*` overflow check skips it.
    bool  exact;      // Phase 7: a `+ - *` in a comparison's operand whose exact value
                      // is past 64 bits; every typing of this node keeps it exact (sema_exact_type)
} Expr;

/*──────────────────────────────────────────────────────────────────╗
│ ID CONSTRUCTOR                                                    │
╚──────────────────────────────────────────────────────────────────*/

// A type and a foreign function keep their names in the C, beside those the compiler gives: a function `f` is
// `lain_f_f`, a constant table `t` is `lain_ro_t`, a slice of `i32` is `Slice_i32`. Which of those prefixes does
// this name begin with, or NULL? No name in the C is two things, so none of the program's begins so (E013).
static const char *c_own_prefix(const char *name, isize length) {
    static const char *const own[] = { "lain_b_", "lain_c_", "lain_f_", "lain_m", "lain_ro_", "lain_rt_", "lain_vt", "Slice_", "Vec_", "Fn_" };
    for (size_t k = 0; k < sizeof own / sizeof *own; k++) {
        size_t n = strlen(own[k]);
        if ((size_t)length >= n && memcmp(name, own[k], n) == 0) return own[k];
    }
    return NULL;
}
Id *id(Arena *arena, isize length, const char* name) {
    Id *id = arena_push_aligned(arena, Id);
    id->length = length;
    id->name = name;
    return id;
}

// ★ `_` DISCARDS (ds1). It is no name: `_ = e` evaluates e and binds nothing, any number of times in a
// scope, and in a parameter list. It was an ordinary immutable binding, so a second `_ = e` was E009, a
// second `_` parameter E013, and `return _` read it. Where a name is BOUND each `_` becomes a name of
// its own that no program can write, so every rule about a local holds of it (a linear value in it is
// not consumed: E003) and none can meet another's. Any `_` left in an expression is a read, refused in
// sema_resolve_expr. The `_` first keeps it out of W001 (unused.h).
static bool id_is_discard(const Id *n) { return n && n->length == 1 && n->name[0] == '_'; }
static Id *id_bound(Arena *arena, Id *n) {
    static int k = 0;
    if (!id_is_discard(n)) return n;
    char *b = arena_push_many_aligned(arena, char, 16);
    int l = snprintf(b, 16, "_$%d", ++k);
    return id(arena, l, b);
}
// The payloads a variant pattern binds: `S(_, x)`, nested ones included.
static ExprList *patterns_bound(Arena *arena, ExprList *ps) {
    for (ExprList *p = ps; p; p = p->next)
        if (p->expr && p->expr->kind == EXPR_CALL)
            for (ExprList *a = p->expr->as.call_expr.args; a; a = a->next) {
                if (a->expr && a->expr->kind == EXPR_IDENTIFIER) a->expr->as.identifier_expr.id = id_bound(arena, a->expr->as.identifier_expr.id);
                else if (a->expr && a->expr->kind == EXPR_CALL) {
                    ExprList one = { a->expr, NULL };
                    patterns_bound(arena, &one);
                }
            }
    return ps;
}

/*──────────────────────────────────────────────────────────────────╗
│ TYPE CONSTRUCTORS                                               │
╚──────────────────────────────────────────────────────────────────*/

// P2/S1b: intern TYPE_SIMPLE nodes so equal scalar/nominal types (same name,
// same mode) share ONE canonical, immutable node. Safe: Type nodes are now
// immutable and nothing compares Type* by identity. Single-shot compiler, so a
// global list is fine.
typedef struct InternedSimple {
    Type *type;
    struct InternedSimple *next;
} InternedSimple;
static InternedSimple *g_interned_simple = NULL;

static bool id_bytes_equal(Id *a, Id *b) {
    if (!a || !b || a->length != b->length) return false;
    for (isize i = 0; i < a->length; i++) if (a->name[i] != b->name[i]) return false;
    return true;
}

// P2/Stage0: parse an iN/uN type name to width (1..64) + signedness. Sets
// *w = -1 for non-fixed-width names. This is the AUTHORITATIVE source of a
// TYPE_SIMPLE's integer width — set eagerly at construction (below), not
// re-derived from the name string on each query.
static void ast_parse_int_width(const char *n, isize len, short *w, bool *sgn) {
    *w = -1; *sgn = false;
    // `int` is the documented alias of i32, and it was missing here for exactly the reason
    // usize/isize were below: is_integer_type() and type_integer_range() special-case it
    // AFTER parse_iN_uN, so the type read as an integer and carried a range everywhere
    // EXCEPT the one place that asks parse_iN_uN directly — path_f_result_type. Without a
    // width there, `int + int` did not widen to i33, so nothing ever narrowed back and the
    // op-level overflow check had nothing to fire on:
    //     func add(a int, b int) int { return a + b }   // add(INT32_MAX, 1)
    // compiled, ran, and printed -2147483648. Same bug as usize/isize, one alias over.
    //
    // ★ It goes FIRST. "int" is three characters starting with 'i', so it enters the iN
    // branch below, fails to parse "nt" as digits, and RETURNS — any check placed after
    // that branch is unreachable for this exact name.
    if (n && len == 3 && memcmp(n, "int", 3) == 0) { *w = 32; *sgn = true; return; }
    if (n && len >= 2 && len <= 3 && (n[0] == 'i' || n[0] == 'u')) {
        int v = 0; bool ok = true;
        for (isize k = 1; k < len; k++) {
            if (n[k] < '0' || n[k] > '9') { ok = false; break; }
            v = v * 10 + (n[k] - '0');
        }
        // Past 64 bits no NAME is an integer: a wide type exists only inside the expression that
        // computes it (contracts plan, Phase 7), built by sema's make_int_type, never written.
        if (ok && v >= 1 && v <= 64) { *w = (short)v; *sgn = (n[0] == 'i'); }
        return;
    }
    // `usize`/`isize` are the pointer-width integers (size_t / ptrdiff_t). Treat
    // them as 64-bit for range purposes: the LOWER bound (0 for usize) is what
    // makes unsigned underflow (`x - 1` at x = 0) provable, and is correct for
    // any unsigned width; the upper bound matches u64/i64 as used elsewhere.
    // Without this, parse_iN_uN failed on usize → type_integer_range returned
    // "no range" → every overflow/underflow check on usize was skipped.
    if (n && len == 5) {
        if      (memcmp(n, "usize", 5) == 0) { *w = 64; *sgn = false; }
        else if (memcmp(n, "isize", 5) == 0) { *w = 64; *sgn = true;  }
    }
}

// Simple names: no element_type, no sentinel
Type *type_simple(Arena *arena, Id *base) {
    for (InternedSimple *it = g_interned_simple; it; it = it->next) {
        if (it->type->mode == MODE_SHARED && id_bytes_equal(it->type->base_type, base))
            return it->type;  // canonical, deduplicated
    }
    Type *t = arena_push_aligned(arena, Type);
    t->kind      = TYPE_SIMPLE;
    t->mode      = MODE_SHARED;  // default ownership
    t->base_type = base;
    // Authoritative integer width/signedness, computed once at construction.
    ast_parse_int_width(base ? base->name : NULL, base ? (isize)base->length : 0,
                        &t->int_width_cache, &t->int_signed_cache);
    t->canon = t;  // interned scalar/nominal core is its own canon
    InternedSimple *node = arena_push_aligned(arena, InternedSimple);
    node->type = t;
    node->next = g_interned_simple;
    g_interned_simple = node;
    return t;
}

/* Modify type_array constructor to accept a length parameter.
   array_len >= 0 -> fixed-length array
   array_len == -1 -> dynamic-length array (slice-like) */
Type *type_array(Arena *arena, Type *element_type, isize array_len) {
    Type *t = arena_push_aligned(arena, Type);
    t->kind         = TYPE_ARRAY;
    t->mode         = MODE_SHARED;  // default ownership
    t->element_type = element_type;
    t->array_len    = array_len;
    t->canon = t;
    return t;
}

/* Dynamic slice with a size constraint expression: i32[out.len], i32[>= n].
   size_relop defaults to TOKEN_EQUAL_EQUAL for the implicit-equality case. */
Type *type_sized_array(Arena *arena, Type *element_type, struct Expr *size_expr, TokenKind size_relop) {
    Type *t = type_array(arena, element_type, -1);
    t->size_expr  = size_expr;
    t->size_relop = size_relop;
    return t;
}

/* SIMD vector `Vec(N, T)`: N lanes of element type T. Lowers to a GCC/Clang
   `vector_size` typedef (§3 of proof_licensed_performance.md). The lane count
   reuses array_len; element_type is the (primitive) lane type. A Vec is a plain
   Copy value type — no linearity, register-resident. */
Type *type_vector(Arena *arena, isize lanes, Type *element_type) {
    Type *t = arena_push_aligned(arena, Type);
    t->kind         = TYPE_VECTOR;
    t->mode         = MODE_SHARED;
    t->element_type = element_type;
    t->array_len    = lanes;
    t->canon = t;
    return t;
}

// A slice terminated by 0, `T[:0]`
Type *type_slice(Arena *arena, Type *element_type) {
    Type *t = arena_push_aligned(arena, Type);
    t->kind              = TYPE_SLICE;
    t->mode              = MODE_SHARED;  // default ownership
    t->element_type      = element_type;
    t->has_sentinel      = true;
    t->canon = t;
    return t;
}

// Create a copy of a type with MODE_OWNED (linear/move semantics)
Type *type_move(Arena *arena, Type *inner) {
    assert(inner != NULL);
    Type *t = arena_push_aligned(arena, Type);
    *t = *inner;           // Copy all fields from inner type
    t->mode = MODE_OWNED;  // Override mode to owned
    // ★ AN OWNED UNION OWNS ITS VALUE (ou1). `|` binds looser than `mov`, so the type spelling
    // `q mov *u8 | none` is `(mov *u8) | none`, while the mode spelling `mov q *u8 | none` (a
    // parameter, a field) put the mode on the union node and left its value a plain `*u8`. The
    // lowered sum then held nothing linear, and the parameter was never tracked: an empty body,
    // a release twice and a release in two tests were all accepted (a leak, a double free).
    // Owning `T | m` means owning the T it may hold, so the mode goes to the value as well.
    if (inner->kind == TYPE_UNION && inner->element_type)
        t->element_type = type_move(arena, inner->element_type);
    return t;
}

// Create a copy of a type with MODE_MUTABLE (mutable borrow)
Type *type_mut(Arena *arena, Type *inner) {
    assert(inner != NULL);
    Type *t = arena_push_aligned(arena, Type);
    *t = *inner;            // Copy all fields from inner type
    t->mode = MODE_MUTABLE; // Override mode to mutable
    return t;
}




// `inner` in the mode a use writes. ★ A MODE IS CARRIED BY A COPY, NEVER WRITTEN ON A TYPE THAT IS
// SHARED (mg1): type_simple interns, so a write to its result changes every earlier use of the name.
Type *type_with_mode(Arena *arena, Type *inner, OwnershipMode mode) {
    if (!inner || inner->mode == mode) return inner;
    Type *t = arena_push_aligned(arena, Type);
    *t = *inner;
    t->mode = mode;
    return t;
}

Type *type_comptime(Arena *arena, Type *base) {
    assert(base != NULL);
    Type *t = arena_push_aligned(arena, Type);
    t->kind         = TYPE_COMPTIME;
    t->mode         = base->mode;  // preserve ownership
    t->element_type = base;
    t->canon = t;
    return t;
}

Type *type_pointer(Arena *arena, Type *element_type) {
    assert(element_type != NULL);
    Type *t = arena_push_aligned(arena, Type);
    t->kind         = TYPE_POINTER;
    t->mode         = MODE_SHARED;  // pointers default to shared
    t->element_type = element_type;
    t->canon = t;
    return t;
}

// T | m1 | m2 — a value of type `value`, or one of the nullary markers. The one
// construct for optionality (`T | none`) and errors (`T | A | B`). Lowered by
// sema to a niche-optimized anonymous enum; zero-cost or rejected.
Type *type_union(Arena *arena, Type *value, struct IdList *markers) {
    assert(value != NULL);
    Type *t = arena_push_aligned(arena, Type);
    t->kind          = TYPE_UNION;
    t->mode          = MODE_SHARED;
    t->element_type  = value;
    t->union_markers = markers;
    t->canon = t;
    return t;
}

// A generic type-application `Name(args)` in type position (e.g. `Vec(i32)`).
// A fresh, non-interned TYPE_SIMPLE carrying the type arguments; sema replaces
// it with the concrete instance type.
Type *type_application(Arena *arena, Id *name, struct TypeList *type_args) {
    Type *t = arena_push_aligned(arena, Type);
    t->kind      = TYPE_SIMPLE;
    t->mode      = MODE_SHARED;
    t->base_type = name;
    t->type_args = type_args;
    t->canon     = t;
    return t;
}

// The meta-type `type` — the "type" of a type parameter (`T type`). A parameter
// whose type is TYPE_META is a type parameter; the function/type is generic.
Type *type_meta(Arena *arena) {
    Type *t = arena_push_aligned(arena, Type);
    t->kind = TYPE_META;
    t->mode = MODE_SHARED;
    t->canon = t;
    return t;
}

// Non-capturing function pointer type. `ret == NULL` means a void return.
// `row` is the arrow's effect bound: ∅ for a bare `*func(...)`, whatever the `effects` clause
// names otherwise. See Type.func_effects.
Type *type_func(Arena *arena, TypeList *params, Type *ret, EffectSet row) {
    Type *t = arena_push_aligned(arena, Type);
    t->kind          = TYPE_FUNC;
    t->mode          = MODE_SHARED;  // a bare function pointer is a shared value
    t->element_type  = ret;          // return type (NULL = void)
    t->func_params   = params;
    t->func_effects  = row;
    t->canon = t;
    return t;
}


/*──────────────────────────────────────────────────────────────────╗
│ LISTS CONSTRUCTORS                                                │
╚──────────────────────────────────────────────────────────────────*/

IdList *id_list(Arena *arena, Id *id) {
    IdList *l = arena_push_aligned(arena, IdList);
    l->id = id;
    l->next = NULL;
    return l;
}

ExprList *expr_list(Arena *arena, Expr *expr) {
    ExprList *l = arena_push_aligned(arena, ExprList);
    l->expr = expr;
    l->next = NULL;
    l->name = NULL; l->order = 0;     // the arena does not zero
    return l;
}

TypeList *type_list(Arena *arena, Type *type) {
    TypeList *l = arena_push_aligned(arena, TypeList);
    l->type = type;
    l->next = NULL;
    return l;
}

StmtList *stmt_list(Arena *arena, Stmt *stmt) {
    StmtList *l = arena_push_aligned(arena, StmtList);
    l->stmt = stmt;
    l->next = NULL;
    return l;
}

DeclList *decl_list(Arena *arena, Decl *decl) {
    DeclList *l = arena_push_aligned(arena, DeclList);
    l->decl = decl;
    l->next = NULL;
    return l;
}

/*──────────────────────────────────────────────────────────────────╗
│ DECLARATION CONSTRUCTORS                                          │
╚──────────────────────────────────────────────────────────────────*/

Decl *decl_variable(Arena *arena, Id *name, Type *type) {
    Decl *d = arena_push_aligned(arena, Decl);
    d->attributes = NULL;
    d->is_private = false;
    d->defining_module = NULL;
    d->kind = DECL_VARIABLE;
    d->as.variable_decl.name = name;
    d->as.variable_decl.type = type;
    d->as.variable_decl.constraints = NULL; // default: no constraints
    d->as.variable_decl.is_parameter = false;
    d->as.variable_decl.is_mutable = false; // default
    d->as.variable_decl.init = NULL;        // default: no initializer
    return d;
}

Decl *decl_function(Arena *arena, Id *name, DeclList *params, Type *return_type, StmtList *body, bool is_extern, bool is_variadic) {
    Decl *d = arena_push_aligned(arena, Decl);
    d->attributes = NULL;
    d->is_private = false;
    d->defining_module = NULL;
    d->kind = is_extern ? DECL_EXTERN_FUNCTION : DECL_FUNCTION;
    d->as.function_decl.name = name;
    d->as.function_decl.params = params;
    d->as.function_decl.return_type = return_type;
    d->as.function_decl.body = body;
    d->as.function_decl.pre_contracts = NULL;
    d->as.function_decl.post_contracts = NULL;
    d->as.function_decl.return_constraints = NULL;
    d->as.function_decl.ret_borrow_of = NULL;
    d->as.function_decl.effects_declared = false;
    d->as.function_decl.effects_bound = 0;
    d->as.function_decl.is_extern   = is_extern;
    d->as.function_decl.is_variadic = is_variadic;
    d->as.function_decl.link_name   = NULL;
    return d;
}

// `decl_procedure` is DELETED with the `proc` keyword: with one introducer there is one
// constructor, and a factory for a DeclKind nothing can produce is a live-looking path
// into a dead one.

Decl* decl_struct(Arena* arena, Id* name, DeclList* fields) {
    Decl* d = arena_push_aligned(arena, Decl);
    d->attributes = NULL;
    d->is_private = false;
    d->defining_module = NULL;
    d->kind = DECL_STRUCT;  // FIXED: Use correct enum value
    d->as.struct_decl.name = name;  // FIXED: Correct member
    d->as.struct_decl.fields = fields;  // FIXED: Correct member
    d->as.struct_decl.is_packed = false;
    d->as.struct_decl.is_ordered = false;
    d->as.struct_decl.type_params = NULL;
    return d;
}

Decl *decl_enum(Arena *arena, Id *type_name, Variant *variants) {
    Decl *d = arena_push_aligned(arena, Decl);
    d->attributes = NULL;
    d->is_private = false;
    d->defining_module = NULL;
    d->kind = DECL_ENUM;
    d->as.enum_decl.type_name = type_name;
    d->as.enum_decl.variants = variants;
    d->as.enum_decl.type_params = NULL;
    d->as.enum_decl.is_union = false;
    d->as.enum_decl.backing_bits = 0;
    d->as.enum_decl.is_ordered = false;
    return d;
}

// A decl is a generic TEMPLATE iff it carries a type parameter: a function with
// a parameter of meta-type `type`, or a struct/enum with a `(…)` header. Pure
// AST predicate (used by both sema/monomorph and emit, so it lives here).
static bool decl_is_generic_template(Decl *d) {
    if (!d) return false;
    if (d->kind == DECL_STRUCT) return d->as.struct_decl.type_params != NULL;
    if (d->kind == DECL_ENUM)   return d->as.enum_decl.type_params != NULL;
    if (d->kind == DECL_FUNCTION) {
        for (DeclList *p = d->as.function_decl.params; p; p = p->next)
            if (p->decl && p->decl->kind == DECL_VARIABLE &&
                p->decl->as.variable_decl.type &&
                p->decl->as.variable_decl.type->kind == TYPE_META)
                return true;
    }
    return false;
}

Variant *variant(Arena *arena, Id *name, DeclList *fields) {
    Variant *v = arena_push_aligned(arena, Variant);
    v->name = name;
    v->fields = fields;
    v->next = NULL;
    return v;
}

Decl* decl_import(Arena* arena, Id* module_name) {
    Decl* d = arena_push_aligned(arena, Decl);
    d->attributes = NULL;
    d->is_private = false;
    d->defining_module = NULL;
    d->kind = DECL_IMPORT;
    d->as.import_decl.module_name = module_name;
    d->as.import_decl.alias = NULL;
    d->as.import_decl.selected = NULL;
    return d;
}

Decl* decl_destruct(Arena* arena, IdList* names, Type* type) {
    Decl* d = arena_push_aligned(arena, Decl);
    d->attributes = NULL;
    d->is_private = false;
    d->defining_module = NULL;
    d->kind = DECL_DESTRUCT;
    d->as.destruct_decl.names = names;
    d->as.destruct_decl.type = type;
    return d;
}

Decl *decl_extern_type(Arena *arena, Id *name) {
    Decl *d = arena_push_aligned(arena, Decl);
    d->attributes = NULL;
    d->is_private = false;
    d->defining_module = NULL;
    d->kind = DECL_EXTERN_TYPE;
    d->as.extern_type_decl.name = name;
    return d;
}

/*──────────────────────────────────────────────────────────────────╗
│ STATEMENT CONSTRUCTORS                                            │
╚──────────────────────────────────────────────────────────────────*/

Stmt *stmt_var(Arena *arena, Id *name, Type* type, Expr *expr) {
    Stmt *s = arena_push_aligned(arena, Stmt);
    s->kind = STMT_VAR;
    s->as.var_stmt.name = name;
    s->as.var_stmt.expr = expr;
    s->as.var_stmt.type = type;
    s->as.var_stmt.is_mutable = false; // default
    s->as.var_stmt.in_expr = NULL; // default: no pointer invariant
    // A local `var a T[n]` with a runtime length and NO initializer is an owned
    // stack array (VLA), not a sized-slice view. Mark the type so codegen emits
    // a native `T a[n]` and indexes it natively.
    if (!expr && type && type->kind == TYPE_ARRAY && type->array_len < 0
        && type->size_expr != NULL) {
        type->is_vla = true;
    }
    return s;
}

Stmt *stmt_unsafe(Arena *arena, StmtList *body) {
    Stmt *s = arena_push_aligned(arena, Stmt);
    s->kind = STMT_UNSAFE;
    s->as.unsafe_stmt.body = body;
    return s;
}

Stmt *stmt_assign(Arena *arena, Expr *lhs, Expr *rhs) {
    Stmt *s = arena_push_aligned(arena, Stmt);
    s->kind = STMT_ASSIGN;
    s->as.assign_stmt.target = lhs;
    s->as.assign_stmt.expr   = rhs;
    s->as.assign_stmt.is_const = false;  // default
    return s;
}

Stmt *stmt_expr(Arena *arena, Expr *expr) {
    Stmt *s = arena_push_aligned(arena, Stmt);
    s->kind = STMT_EXPR;
    s->as.expr_stmt.expr = expr;
    return s;
}

Stmt *stmt_if(Arena *arena, Expr *cond, StmtList *then_branch, StmtList *else_branch) {
    Stmt *s = arena_push_aligned(arena, Stmt);
    s->kind = STMT_IF;
    s->as.if_stmt.cond         = cond;
    s->as.if_stmt.then_body = then_branch;
    s->as.if_stmt.else_branch = else_branch;  // may be NULL
    return s;
}


Stmt *stmt_for(Arena *arena, Id *index_name, Id *value_name, Expr *iterable, StmtList *body)
{
    Stmt *s = arena_push(arena, Stmt);
    s->kind = STMT_FOR;
    s->as.for_stmt.index_name = id_bound(arena, index_name);
    s->as.for_stmt.value_name = id_bound(arena, value_name);
    s->as.for_stmt.iterable   = iterable;
    s->as.for_stmt.body       = body;
    s->as.for_stmt.invariants = NULL;
    return s;
}

Stmt *stmt_while(Arena *arena, Expr *cond, Expr *measure, StmtList *body) {
    Stmt *s = arena_push(arena, Stmt);
    s->kind = STMT_WHILE;
    s->as.while_stmt.cond = cond;
    s->as.while_stmt.measure = measure;
    s->as.while_stmt.measure_written = (measure != NULL);   // set at PARSE time — see the field
    s->as.while_stmt.body = body;
    s->as.while_stmt.invariants = NULL;
    return s;
}

Stmt *stmt_continue(Arena *arena) {
    Stmt *s = arena_push_aligned(arena, Stmt);
    s->kind = STMT_CONTINUE;
    return s;
}

Stmt *stmt_break(Arena *arena) {
    Stmt *s = arena_push_aligned(arena, Stmt);
    s->kind = STMT_BREAK;
    return s;
}

StmtMatchCase *stmt_match_case(Arena *arena, ExprList *patterns, StmtList *body) {
    StmtMatchCase *node = arena_push_aligned(arena, StmtMatchCase);
    node->patterns = patterns_bound(arena, patterns); // NULL means `else`
    node->body    = body;
    node->next    = NULL;
    return node;
}


Stmt *stmt_match(Arena *arena, Expr *value, StmtMatchCase *cases, bool is_borrowed) {
    Stmt *s = arena_push(arena, Stmt);
    s->kind = STMT_MATCH;
    s->as.match_stmt.value = value;
    s->as.match_stmt.cases = cases;
    s->as.match_stmt.is_borrowed = is_borrowed;
    return s;
}

Stmt *stmt_use(Arena *arena, Expr *target, Id *alias) {
    Stmt *s = arena_push(arena, Stmt);
    s->kind                 = STMT_USE;
    s->as.use_stmt.target   = target;
    s->as.use_stmt.alias_name = alias;
    return s;
}

Stmt *stmt_return(Arena *arena, Expr *value) {
    Stmt *s = arena_push(arena, Stmt);
    s->kind = STMT_RETURN;
    s->as.return_stmt.value = value;
    return s;
}

Stmt *stmt_assert(Arena *arena, Expr *cond, bool is_assume) {
    Stmt *s = arena_push_aligned(arena, Stmt);
    memset(s, 0, sizeof *s);
    s->kind = STMT_ASSERT;
    s->as.assert_stmt.cond = cond;
    s->as.assert_stmt.is_assume = is_assume;
    return s;
}

Stmt *stmt_defer(Arena *arena, Stmt *deferred_stmt) {
    Stmt *s = arena_push(arena, Stmt);
    s->kind = STMT_DEFER;
    s->as.defer_stmt.stmt = deferred_stmt;
    return s;
}

Stmt *stmt_comptime_if(Arena *arena, Expr *cond, StmtList *then_branch, StmtList *else_branch) {
    Stmt *s = arena_push(arena, Stmt);
    s->kind = STMT_COMPTIME_IF;
    s->as.comptime_if_stmt.cond = cond;
    s->as.comptime_if_stmt.then_body = then_branch;
    s->as.comptime_if_stmt.else_branch = else_branch;
    s->as.comptime_if_stmt.evaluated = false;
    s->as.comptime_if_stmt.is_taken = false;
    return s;
}

/*──────────────────────────────────────────────────────────────────╗
│ EXPRESSION CONSTRUCTORS                                           │
╚──────────────────────────────────────────────────────────────────*/

Expr *expr_binary(Arena *arena, TokenKind op, Expr *left, Expr *right) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_BINARY;
    e->as.binary_expr.left = left;
    e->as.binary_expr.op = op;
    e->as.binary_expr.right = right;
    return e;
}

Expr *expr_unary(Arena *arena, TokenKind op, Expr *right) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_UNARY;
    e->as.unary_expr.op = op;
    e->as.unary_expr.right = right;
    return e;
}

Expr *expr_identifier(Arena *arena, Id *id) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_IDENTIFIER;
    e->as.identifier_expr.id = id;
    e->as.identifier_expr.via_qualifier = false;
    e->as.identifier_expr.variant = NULL;
    return e;
}

Expr *expr_literal(Arena *arena, int64_t value) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_LITERAL;
    e->as.literal_expr.value = value;
    return e;
}

Expr *expr_float_literal(Arena *arena, double value) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_FLOAT_LITERAL;
    e->as.float_expr.value = value;
    return e;
}

Expr *expr_member(Arena *arena, Expr *target, Id *member) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_MEMBER;
    e->as.member_expr.target = target;
    e->as.member_expr.member = member;
    return e;
}



Expr *expr_type(Arena *arena, Type *type_value) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_TYPE;
    e->as.type_expr.type_value = type_value;
    e->type = NULL; // A type expression has type `type`
    return e;
}

Expr *expr_call(Arena *arena, Expr *callee, ExprList *args) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_CALL;
    e->as.call_expr.callee = callee;
    e->as.call_expr.args = args;
    return e;
}

Expr *expr_string(Arena *arena, const char* value, isize length) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_STRING;
    e->as.string_expr.value = value;
    e->as.string_expr.length = length;
    return e;
}

Expr *expr_array_literal(Arena *arena, ExprList *elements) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_ARRAY_LITERAL;
    e->as.array_literal_expr.elements = elements;
    return e;
}

Expr *expr_array_comprehension(Arena *arena, Expr *body, Id *idx, Expr *range) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_ARRAY_COMPREHENSION;
    e->as.array_comprehension_expr.body  = body;
    e->as.array_comprehension_expr.idx   = idx;
    e->as.array_comprehension_expr.range = range;
    return e;
}

Expr *expr_char_literal(Arena *arena, unsigned char value) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_CHAR;
    e->as.char_expr.value = value;
    return e;
}

// A range is where its start is: a refusal at a range PATTERN (`1..10:` on a `u8[]` scrutinee,
// E012) named Ln 0, Col 0, the position of none (fuzz_malformed)
Expr *expr_range(Arena *arena, Expr *start, Expr *end, bool inclusive) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind               = EXPR_RANGE;
    e->as.range_expr.start     = start;
    e->as.range_expr.end       = end;
    e->as.range_expr.inclusive = inclusive;
    if (start) { e->line = start->line; e->col = start->col; }
    return e;
}

Expr *expr_forall(Arena *arena, Id *var, Expr *range, Expr *body, isize line, isize col) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_FORALL;
    e->as.forall_expr.var = var;
    e->as.forall_expr.range = range;
    e->as.forall_expr.body = body;
    e->line = line; e->col = col;
    return e;
}

Expr *expr_index(Arena *arena, Expr *target, Expr *index) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_INDEX;
    e->as.index_expr.target = target;
    e->as.index_expr.index  = index;
    return e;
}

Expr *expr_move(Arena *arena, Expr *expr) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_MOVE;
    e->as.move_expr.expr = expr;
    return e;
}

Expr *expr_mut(Arena *arena, Expr *expr) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_MUT;
    e->as.mut_expr.expr = expr;
    return e;
}

Expr *expr_addr(Arena *arena, Expr *expr) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_ADDR;
    e->as.addr_expr.expr = expr;
    return e;
}

Expr *expr_deref(Arena *arena, Expr *expr) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_DEREF;
    e->as.deref_expr.expr = expr;
    return e;
}

// A checked-arithmetic (`+?`/`-?`/`*?`) or checked-cast (`as?`) expression.
// F3.4/Q1: these are recoverable but do NOT materialize a `T | Overflow` union
// (that would be niche-less, violating zero-cost). They must be handled inline
// by `else` (fallback/`panic`) at the operator — the value type is T throughout.
static inline bool expr_is_checked_op(Expr *e) {
    if (!e) return false;
    if (e->kind == EXPR_BINARY) {
        TokenKind o = e->as.binary_expr.op;
        return o == TOKEN_PLUS_QUESTION || o == TOKEN_MINUS_QUESTION || o == TOKEN_ASTERISK_QUESTION;
    }
    if (e->kind == EXPR_CAST) return e->as.cast_expr.kind == CAST_CHECKED;
    return false;
}

Expr *expr_try(Arena *arena, Expr *operand) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_TRY;
    e->as.try_expr.operand = operand;
    return e;
}

Expr *expr_else(Arena *arena, Expr *operand, Expr *arm, bool is_panic) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_ELSE;
    e->as.else_expr.operand  = operand;
    e->as.else_expr.arm      = arm;
    e->as.else_expr.is_panic = is_panic;
    return e;
}

Expr *expr_cast(Arena *arena, Expr *expr, Type *target_type) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_CAST;
    e->as.cast_expr.expr = expr;
    e->as.cast_expr.target_type = target_type;
    e->type = target_type;
    return e;
}

ExprMatchCase *expr_match_case(Arena *arena, ExprList *patterns, Expr *body) {
    ExprMatchCase *node = arena_push_aligned(arena, ExprMatchCase);
    node->patterns = patterns_bound(arena, patterns);
    node->body = body;
    node->next = NULL;
    return node;
}

Expr *expr_match(Arena *arena, Expr *value, ExprMatchCase *cases, bool is_borrowed) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_MATCH;
    e->as.match_expr.value = value;
    e->as.match_expr.cases = cases;
    e->as.match_expr.is_borrowed = is_borrowed;
    return e;
}

Expr *expr_anon_struct(Arena *arena, DeclList *fields) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_ANON_STRUCT;
    e->as.anon_struct_expr.fields = fields;
    e->type = NULL;
    return e;
}

Expr *expr_anon_enum(Arena *arena, Variant *variants) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_ANON_ENUM;
    e->as.anon_enum_expr.variants = variants;
    e->type = NULL;
    return e;
}

Decl *decl_type_alias(Arena *arena, Id *name, Expr *expr) {
    Decl *d = arena_push_aligned(arena, Decl);
    d->attributes = NULL;
    d->is_private = false;
    d->defining_module = NULL;
    d->kind = DECL_TYPE_ALIAS;
    d->as.type_alias_decl.name = name;
    d->as.type_alias_decl.expr = expr;
    d->as.type_alias_decl.constraints = NULL;
    return d;
}

Expr *expr_builtin(Arena *arena, BuiltinKind kind) {
    Expr *e = arena_push_aligned(arena, Expr);
    e->kind = EXPR_BUILTIN;
    e->as.builtin_expr.builtin_kind = kind;
    e->as.builtin_expr.arg = NULL;
    return e;
}

Expr *expr_builtin_arg(Arena *arena, BuiltinKind kind, Expr *arg) {
    Expr *e = expr_builtin(arena, kind);
    e->as.builtin_expr.arg = arg;
    return e;
}


// ★ ONE READER OF A REFINEMENT. The literal clauses of an alias or a field (`u8 < 200`,
// `i32 >= 0 and <= 3`, `!= 7`) applied to an integer interval [*lo, *hi], and the excluded value
// if any. Lowering's IrType refinement (ir_refine_int_type_from) and a generic instance's name
// (mono_mangle_type) both read it here: an alias argument named `Option_Small` in a signature
// and `Option_u8` in an expression because two readers saw two different facts. A clause whose
// bound is not a literal is per-value, not the type's, and is skipped (F7 folds constants first).
// Returns whether any clause applied.
// `*open` says that nothing gave an UPPER end (ue2): hi is an int64, so for a u64 it holds 2^63 - 1 both where
// `<= 9223372036854775807` is written and where nothing is. The caller starts it true for a 64-bit unsigned base.
static bool refine_apply_clauses(ExprList *constraints, int64_t *lo, int64_t *hi, bool *open,
                                 bool *has_ne, int64_t *ne) {
    bool got = false;
    for (ExprList *cn = constraints; cn; cn = cn->next) {
        Expr *e = cn->expr;
        if (!e || e->kind != EXPR_BINARY) continue;
        Expr *r = e->as.binary_expr.right;
        if (!r || r->kind != EXPR_LITERAL) continue;
        int64_t k = (int64_t)r->as.literal_expr.value;
        switch (e->as.binary_expr.op) {
            case TOKEN_ANGLE_BRACKET_LEFT:        if (k-1 < *hi || *open) { *hi = k-1; *open = false; got = true; } break;
            case TOKEN_ANGLE_BRACKET_LEFT_EQUAL:  if (k   < *hi || *open) { *hi = k;   *open = false; got = true; } break;
            case TOKEN_ANGLE_BRACKET_RIGHT:       if (k+1 > *lo) { *lo = k+1; got = true; } break;
            case TOKEN_ANGLE_BRACKET_RIGHT_EQUAL: if (k   > *lo) { *lo = k;   got = true; } break;
            // `type Zero = i32 == 0` is the interval [0,0].
            case TOKEN_EQUAL_EQUAL:
                if (k > *lo) *lo = k;
                if (k < *hi || *open) *hi = k;
                *open = false;
                got = true; break;
            case TOKEN_BANG_EQUAL:
                *has_ne = true; *ne = k; got = true; break;
            default: break;
        }
    }
    return got;
}

#endif /* AST_H */
