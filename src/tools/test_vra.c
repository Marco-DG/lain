// test_vra.c — soundness/precision of the octagon VRA on hand-built IR. Hand-built
// (not lowered) so we can feed it UNSAFE programs the old sema would reject with an
// exit(): the whole point is to confirm the new engine PROVES the safe patterns and
// REFUSES the unsafe ones. A VRA that "proves" an out-of-bounds access is worse than
// none, so the negatives matter as much as the positives.
//
//   gcc -std=c99 -o /tmp/test_vra src/analysis/test_vra.c -I src && /tmp/test_vra
#include "utils/common/def.h"
#include "utils/arena.h"
#include "utils/common/system/memory.h"
/* no ast.h — this is a pure IR+analysis test (sovereignty) */
#include "ir/ir.h"
#include "ir/build.h"
#include "analysis/vra.h"
#include "ir/wide.h"
#include <stdio.h>

static Arena A;
static IrName *nm(const char *s){ return ir_intern(&A, s, (isize)strlen(s)); }
static IrType *arr_i32(int n){ IrType *t=ir_type_new(&A,IRT_ARRAY); t->elem=ir_type_int(&A,32,true); t->array_len=n; return t; }

static int failures=0;
static void vra_expect(const char *what, bool got, bool want){
    printf("  %-42s : %s (expected %s)%s\n", what, got?"PROVEN":"not-proven",
           want?"PROVEN":"not-proven", (got==want)?"":"   <<< WRONG");
    if (got!=want) failures++;
}

// Build `while i <CMP> BOUND { a[i]=0; i=i+1 }` over a fixed array of length `alen`,
// analyze it, and return whether the single a[i] index was proven check-free.
static bool counted_loop_proven(IrCmp cmp, int64_t bound, int alen) {
    IrFunc *f = ir_func_new(&A, nm("f"), ir_type_int(&A,32,true), IR_FUNC_PROC);
    IrType *usize = ir_type_int(&A,64,false);
    IrBlock *entry=f->entry, *head=ir_new_block(f), *body=ir_new_block(f), *exit=ir_new_block(f);
    IrValue *a = ir_alloca_array(f, entry, arr_i32(alen));
    IrValue *islot = ir_alloca(f, entry, usize);
    ir_store(f, entry, islot, ir_const_int(f,entry,0,usize));
    ir_set_br(entry, head);
    // head: i < bound ?
    IrValue *iv = ir_load(f, head, islot, usize);
    IrValue *bnd = ir_const_int(f, head, bound, usize);
    IrValue *c = ir_icmp(f, head, cmp, iv, bnd);
    ir_set_br_cond(head, c, body, exit);
    // body: a[i]=0 ; i=i+1
    IrValue *iv2 = ir_load(f, body, islot, usize);
    IrValue *p = ir_elem_ptr(f, body, a, iv2, ir_type_int(&A,32,true));
    ir_store(f, body, p, ir_const_int(f,body,0,ir_type_int(&A,32,true)));
    IrValue *iv3 = ir_load(f, body, islot, usize);
    IrValue *ni = ir_binop(f, body, IR_ADD, iv3, ir_const_int(f,body,1,usize), usize);
    ir_store(f, body, islot, ni);
    ir_set_br(body, head);
    ir_set_ret(exit, NULL);
    ir_finalize_cfg(f);

    Vra *V=vra_analyze(f);
    bool proven=false, found=false;
    for (int i=0;i<V->nchecks;i++) if (V->checks[i].kind==VRA_BOUNDS){ proven=V->checks[i].ok; found=true; }
    vra_free(V);
    return found && proven;
}

// REVERSE over a fixed array: `i=0; while i<N { a[(N-1)-i]; i+=1 }`. The index is
// const − i (a sum relation r+i=N-1); with i∈[0,N-1] the octagon gets r∈[0,N-1].
static bool reverse_fixed_proven(int N) {
    IrFunc *f=ir_func_new(&A,nm("rv"),ir_type_int(&A,32,true),IR_FUNC_PROC);
    IrType *i32=ir_type_int(&A,32,true);
    IrBlock *e=f->entry,*head=ir_new_block(f),*body=ir_new_block(f),*ex=ir_new_block(f);
    IrValue *a=ir_alloca_array(f,e,arr_i32(N)), *islot=ir_alloca(f,e,i32);
    ir_store(f,e,islot,ir_const_int(f,e,0,i32)); ir_set_br(e,head);
    IrValue *iv=ir_load(f,head,islot,i32);
    IrValue *cmp=ir_icmp(f,head,IR_CMP_SLT,iv,ir_const_int(f,head,N,i32));
    ir_set_br_cond(head,cmp,body,ex);
    IrValue *iv2=ir_load(f,body,islot,i32);
    IrValue *idx=ir_binop(f,body,IR_SUB,ir_const_int(f,body,N-1,i32),iv2,i32);  // (N-1) - i
    ir_elem_ptr(f,body,a,idx,i32);
    IrValue *iv3=ir_load(f,body,islot,i32);
    ir_store(f,body,islot,ir_binop(f,body,IR_ADD,iv3,ir_const_int(f,body,1,i32),i32));
    ir_set_br(body,head); ir_set_ret(ex,NULL); ir_finalize_cfg(f);
    Vra *V=vra_analyze(f); bool ok=false;
    for(int i=0;i<V->nchecks;i++) if(V->checks[i].kind==VRA_BOUNDS) ok=V->checks[i].ok;
    vra_free(V); return ok;
}

// Build `a[i]=0` with `i` an unconstrained parameter over a length-`alen` array.
static bool unguarded_param_proven(int alen) {
    IrFunc *f = ir_func_new(&A, nm("g"), ir_type_int(&A,32,true), IR_FUNC_PROC);
    IrValue *pi = ir_add_param(f, ir_type_int(&A,64,false), nm("i"));
    IrBlock *e=f->entry;
    IrValue *a = ir_alloca_array(f, e, arr_i32(alen));
    IrValue *p = ir_elem_ptr(f, e, a, pi, ir_type_int(&A,32,true));
    ir_store(f, e, p, ir_const_int(f,e,0,ir_type_int(&A,32,true)));
    ir_set_ret(e, NULL);
    ir_finalize_cfg(f);
    Vra *V=vra_analyze(f);
    bool proven=false, found=false;
    for (int i=0;i<V->nchecks;i++) if (V->checks[i].kind==VRA_BOUNDS){ proven=V->checks[i].ok; found=true; }
    vra_free(V);
    return found && proven;
}

static IrType *slice_i32(void){ IrType *t=ir_type_new(&A,IRT_SLICE); t->elem=ir_type_int(&A,32,true); return t; }

// MASK idiom: a[ x & MASK ] for an unconstrained x. Provable iff MASK < alen
// (x & MASK ∈ [0,MASK] for any x when MASK ≥ 0).
static bool mask_index_proven(int mask, int alen) {
    IrFunc *f=ir_func_new(&A,nm("mk"),ir_type_int(&A,32,true),IR_FUNC_PROC);
    IrType *u32=ir_type_int(&A,32,false), *i32=ir_type_int(&A,32,true);
    IrValue *x=ir_add_param(f,u32,nm("x"));
    IrBlock *e=f->entry;
    IrValue *a=ir_alloca_array(f,e,arr_i32(alen));
    IrValue *idx=ir_binop(f,e,IR_AND,x,ir_const_int(f,e,mask,u32),u32);
    ir_elem_ptr(f,e,a,idx,i32);
    ir_set_ret(e,NULL); ir_finalize_cfg(f);
    Vra *V=vra_analyze(f); bool ok=false;
    for(int i=0;i<V->nchecks;i++) if(V->checks[i].kind==VRA_BOUNDS) ok=V->checks[i].ok;
    vra_free(V); return ok;
}

// A bit intrinsic is bounded by its OPERAND's width, for ANY input: @popcount(x) on a u32
// is in [0,32]. Modelling ctz/clz/popcount as IR ops rather than opaque calls is what makes
// `a[@popcount(x)]` provable with no runtime check — and refusable when the array is too
// small, which is the soundness half. @ctz/@clz OWE a non-zero argument (E015, undefined at 0),
// so in an accepted program they count at most width - 1; *nonzero_ok is that obligation's
// verdict, and the index's verdict assumes it, as the analysis does.
static bool bitcount_index_proven2(IrOp op, int opbits, int alen, bool *nonzero_ok);
static bool bitcount_index_proven(IrOp op, int opbits, int alen) { bool nz; return bitcount_index_proven2(op, opbits, alen, &nz); }
static bool bitcount_index_proven2(IrOp op, int opbits, int alen, bool *nonzero_ok) {
    IrFunc *f=ir_func_new(&A,nm("bc"),ir_type_int(&A,32,true),IR_FUNC_PROC);
    IrType *ub=ir_type_int(&A,opbits,false), *u32=ir_type_int(&A,32,false), *i32=ir_type_int(&A,32,true);
    IrValue *x=ir_add_param(f,ub,nm("x"));
    IrBlock *e=f->entry;
    IrValue *a=ir_alloca_array(f,e,arr_i32(alen));
    IrValue *idx=ir_bitcount(f,e,op,x,u32);
    ir_elem_ptr(f,e,a,idx,i32);
    ir_set_ret(e,NULL); ir_finalize_cfg(f);
    Vra *V=vra_analyze(f); bool ok=false; *nonzero_ok=true;
    for(int i=0;i<V->nchecks;i++) {
        if(V->checks[i].kind==VRA_BOUNDS) ok=V->checks[i].ok;
        if(V->checks[i].kind==VRA_DIVZERO && V->checks[i].bitcount && !V->checks[i].ok) *nonzero_ok=false;
    }
    vra_free(V); return ok;
}

// The RELATIONAL frontier the old engine REJECTS: sliding window a[i+1] under a
// guard `i+1 < a.len`. Intervals can't relate i+1 to len; octagons can. Build it
// by hand (sema would exit on the reject) and confirm the new engine PROVES it.
//   func f(a i32[]) { i=0; while i+1 < a.len { a[i+1]; i=i+1 } }
static bool sliding_window_proven(void) {
    IrFunc *f = ir_func_new(&A, nm("win"), ir_type_int(&A,32,true), IR_FUNC_PROC);
    IrType *usize=ir_type_int(&A,64,false), *i32=ir_type_int(&A,32,true);
    IrValue *a = ir_add_param(f, slice_i32(), nm("a"));
    IrBlock *entry=f->entry, *head=ir_new_block(f), *body=ir_new_block(f), *exit=ir_new_block(f);
    IrValue *islot=ir_alloca(f, entry, usize);
    ir_store(f, entry, islot, ir_const_int(f,entry,0,usize));
    ir_set_br(entry, head);
    // head: (i+1) < a.len ?
    IrValue *iv=ir_load(f,head,islot,usize);
    IrValue *ip1=ir_binop(f,head,IR_ADD,iv,ir_const_int(f,head,1,usize),usize);
    IrValue *L=ir_slice_len(f,head,a);
    IrValue *cmp=ir_icmp(f,head,IR_CMP_ULT,ip1,L);
    ir_set_br_cond(head,cmp,body,exit);
    // body: a[i+1] ; i=i+1
    IrValue *iv2=ir_load(f,body,islot,usize);
    IrValue *idx=ir_binop(f,body,IR_ADD,iv2,ir_const_int(f,body,1,usize),usize);
    IrValue *data=ir_slice_data(f,body,a,i32);
    ir_elem_ptr(f,body,data,idx,i32);              // bounds obligation: idx < len(a)
    IrValue *iv3=ir_load(f,body,islot,usize);
    IrValue *ni=ir_binop(f,body,IR_ADD,iv3,ir_const_int(f,body,1,usize),usize);
    ir_store(f,body,islot,ni);
    ir_set_br(body,head);
    ir_set_ret(exit,NULL);
    ir_finalize_cfg(f);
    Vra *V=vra_analyze(f);
    bool proven=false; for(int i=0;i<V->nchecks;i++) if(V->checks[i].kind==VRA_BOUNDS) proven=V->checks[i].ok;
    vra_free(V); return proven;
}

// TWO-POINTER relational: a[i] under `i ≤ j` and `j < a.len`. Neither guard alone
// bounds i by len; only the octagon's transitive closure (i ≤ j ≤ len−1) does.
//   func f(a i32[], i usize, j usize) { if i<=j { if j<a.len { a[i] } } }
static bool two_pointer_proven(void) {
    IrFunc *f = ir_func_new(&A, nm("tp"), ir_type_int(&A,32,true), IR_FUNC_PROC);
    IrType *usize=ir_type_int(&A,64,false), *i32=ir_type_int(&A,32,true);
    IrValue *a=ir_add_param(f, slice_i32(), nm("a"));
    IrValue *i=ir_add_param(f, usize, nm("i"));
    IrValue *j=ir_add_param(f, usize, nm("j"));
    IrBlock *e=f->entry, *b1=ir_new_block(f), *b2=ir_new_block(f), *ex=ir_new_block(f);
    IrValue *c1=ir_icmp(f,e,IR_CMP_ULE,i,j);      // i <= j
    ir_set_br_cond(e,c1,b1,ex);
    IrValue *L=ir_slice_len(f,b1,a);
    IrValue *c2=ir_icmp(f,b1,IR_CMP_ULT,j,L);     // j < len
    ir_set_br_cond(b1,c2,b2,ex);
    IrValue *data=ir_slice_data(f,b2,a,i32);
    ir_elem_ptr(f,b2,data,i,i32);                 // prove i < len via i<=j<len
    ir_set_ret(b2,NULL); ir_set_ret(ex,NULL);
    ir_finalize_cfg(f);
    Vra *V=vra_analyze(f);
    bool proven=false; for(int k=0;k<V->nchecks;k++) if(V->checks[k].kind==VRA_BOUNDS) proven=V->checks[k].ok;
    vra_free(V); return proven;
}

static bool find_ok(Vra *V, VraCheckKind k){ for(int i=0;i<V->nchecks;i++) if(V->checks[i].kind==k) return V->checks[i].ok; return false; }
static bool find_any(Vra *V, VraCheckKind k){ for(int i=0;i<V->nchecks;i++) if(V->checks[i].kind==k) return true; return false; }

// `x + x` for a u8 param, optionally under an `x < 100` guard. Overflow-proven iff
// the guard bounds x enough that x+x fits u8.
static bool add_overflow_proven(bool guarded) {
    IrFunc *f = ir_func_new(&A, nm("ov"), ir_type_int(&A,8,false), IR_FUNC_PROC);
    IrType *u8=ir_type_int(&A,8,false);
    IrValue *x = ir_add_param(f, u8, nm("x"));
    IrBlock *e=f->entry;
    IrBlock *body = guarded ? ir_new_block(f) : e;
    if (guarded) {
        IrValue *c=ir_const_int(f,e,100,u8);
        IrValue *cmp=ir_icmp(f,e,IR_CMP_ULT,x,c);
        IrBlock *els=ir_new_block(f);
        ir_set_br_cond(e, cmp, body, els);
        ir_set_ret(els, NULL);
    }
    ir_binop(f, body, IR_ADD, x, x, u8);      // overflow obligation here
    ir_set_ret(body, NULL);
    ir_finalize_cfg(f);
    Vra *V=vra_analyze(f); bool ok=find_any(V,VRA_OVERFLOW)&&find_ok(V,VRA_OVERFLOW); vra_free(V); return ok;
}
// `a / b` for i32 params, optionally under a `b > 0` guard.
static bool div_proven(bool guarded) {
    IrFunc *f = ir_func_new(&A, nm("dv"), ir_type_int(&A,32,true), IR_FUNC_PROC);
    IrType *i32=ir_type_int(&A,32,true);
    IrValue *a=ir_add_param(f,i32,nm("a")), *b=ir_add_param(f,i32,nm("b"));
    IrBlock *e=f->entry, *body = guarded?ir_new_block(f):e;
    if (guarded) {
        IrValue *z=ir_const_int(f,e,0,i32);
        IrValue *cmp=ir_icmp(f,e,IR_CMP_SGT,b,z);      // b > 0
        IrBlock *els=ir_new_block(f);
        ir_set_br_cond(e,cmp,body,els); ir_set_ret(els,NULL);
    }
    ir_binop(f, body, IR_SDIV, a, b, i32);     // div-by-zero obligation here
    ir_set_ret(body, NULL);
    ir_finalize_cfg(f);
    Vra *V=vra_analyze(f); bool ok=find_any(V,VRA_DIVZERO)&&find_ok(V,VRA_DIVZERO); vra_free(V); return ok;
}

// NESTED loops: `i=0; while i<N { j=0; while j<N { a[j]; j+=1 } i+=1 }` — two loop
// headers, two induction cells. Confirms the multi-header fixpoint proves a[j].
static bool nested_loop_proven(int N) {
    IrFunc *f=ir_func_new(&A,nm("ns"),ir_type_int(&A,32,true),IR_FUNC_PROC);
    IrType *i32=ir_type_int(&A,32,true);
    IrBlock *e=f->entry,*oh=ir_new_block(f),*ii=ir_new_block(f),*ih=ir_new_block(f),
            *ib=ir_new_block(f),*ol=ir_new_block(f),*ex=ir_new_block(f);
    IrValue *a=ir_alloca_array(f,e,arr_i32(N)), *is=ir_alloca(f,e,i32), *js=ir_alloca(f,e,i32);
    ir_store(f,e,is,ir_const_int(f,e,0,i32)); ir_set_br(e,oh);
    IrValue *iv=ir_load(f,oh,is,i32);
    ir_set_br_cond(oh, ir_icmp(f,oh,IR_CMP_SLT,iv,ir_const_int(f,oh,N,i32)), ii, ex);
    ir_store(f,ii,js,ir_const_int(f,ii,0,i32)); ir_set_br(ii,ih);
    IrValue *jv=ir_load(f,ih,js,i32);
    ir_set_br_cond(ih, ir_icmp(f,ih,IR_CMP_SLT,jv,ir_const_int(f,ih,N,i32)), ib, ol);
    IrValue *jv2=ir_load(f,ib,js,i32);
    ir_elem_ptr(f,ib,a,jv2,i32);                       // prove j < N
    ir_store(f,ib,js,ir_binop(f,ib,IR_ADD,ir_load(f,ib,js,i32),ir_const_int(f,ib,1,i32),i32));
    ir_set_br(ib,ih);
    ir_store(f,ol,is,ir_binop(f,ol,IR_ADD,ir_load(f,ol,is,i32),ir_const_int(f,ol,1,i32),i32));
    ir_set_br(ol,oh);
    ir_set_ret(ex,NULL); ir_finalize_cfg(f);
    Vra *V=vra_analyze(f); bool ok=false;
    for(int i=0;i<V->nchecks;i++) if(V->checks[i].kind==VRA_BOUNDS) ok=V->checks[i].ok;
    vra_free(V); return ok;
}

// PE.4: the header-state sink. `i = 0; s = 0; while i < 10 { i = i + 1; s = s + 1 }` must report,
// at its header, i − s <= 0 and s − i <= 0 over the two CELLS, and 0 <= i <= 10; a tool reads these
// as candidate invariants. And the sink is silent where no tool installed it.
static int hdr_calls; static VraRel hdr_r[256]; static int hdr_n; static int hdr_bid;
static void hdr_sink(void *ctx, IrFunc *f, int bid, const VraRel *r, int n) {
    (void)ctx; (void)f;
    if (hdr_calls++ == 0) { hdr_bid = bid; hdr_n = n < 256 ? n : 256; memcpy(hdr_r, r, sizeof *r * (size_t)hdr_n); }
}
static bool hdr_has(int a, int sa, int b, int sb, int64_t c) {
    for (int k = 0; k < hdr_n; k++) {
        const VraRel *x = &hdr_r[k];
        if (x->a == a && x->sa == sa && x->b == b && x->sb == sb && x->c == c) return true;
        if (b >= 0 && x->a == b && x->sa == sb && x->b == a && x->sb == sa && x->c == c) return true;
    }
    return false;
}
static bool header_sink_reports(void) {
    IrFunc *f=ir_func_new(&A,nm("t"),ir_type_int(&A,32,true),IR_FUNC_PURE);
    IrType *i32=ir_type_int(&A,32,true);
    IrBlock *e=f->entry,*head=ir_new_block(f),*body=ir_new_block(f),*ex=ir_new_block(f);
    IrValue *islot=ir_alloca(f,e,i32), *sslot=ir_alloca(f,e,i32);
    ir_store(f,e,islot,ir_const_int(f,e,0,i32)); ir_store(f,e,sslot,ir_const_int(f,e,0,i32)); ir_set_br(e,head);
    IrValue *iv=ir_load(f,head,islot,i32);
    ir_set_br_cond(head, ir_icmp(f,head,IR_CMP_SLT,iv,ir_const_int(f,head,10,i32)), body, ex);
    IrValue *i2=ir_load(f,body,islot,i32), *s2=ir_load(f,body,sslot,i32);
    ir_store(f,body,islot,ir_binop(f,body,IR_ADD,i2,ir_const_int(f,body,1,i32),i32));
    ir_store(f,body,sslot,ir_binop(f,body,IR_ADD,s2,ir_const_int(f,body,1,i32),i32));
    ir_set_br(body,head); ir_set_ret(ex,ir_load(f,ex,sslot,i32)); ir_finalize_cfg(f);
    hdr_calls = 0; hdr_n = 0;
    Vra *V=vra_analyze(f); vra_free(V);                     // no sink installed: no call
    if (hdr_calls != 0) return false;
    vra_header_sink = hdr_sink; vra_header_ctx = NULL;
    V=vra_analyze(f); vra_free(V);
    vra_header_sink = NULL;
    int ic = islot->id, sc = sslot->id;
    return hdr_calls >= 1 && hdr_bid == head->id
        && hdr_has(ic, 1, sc, -1, 0) && hdr_has(ic, -1, sc, 1, 0)        // i == s, as two relations
        && hdr_has(ic, 1, -1, 0, 10) && hdr_has(ic, -1, -1, 0, 0);        // 0 <= i <= 10
}

// I.196: a return OUTSIDE `unsafe` of a value that an unchecked instruction (one inside `unsafe`)
// computed still owes its narrowing, i32 into the i8 result here: the returned value's defining
// instruction used to waive it. With the return itself flagged unchecked it is owed too: a
// landing is never waived, and inside `unsafe` a narrowing that wraps is a modular cast before
// the return (I.69).
static IrInstr *last_instr(IrBlock *b) { IrInstr *i = b->instrs; while (i && i->next) i = i->next; return i; }
static bool ret_narrowing_owed(bool return_unchecked) {
    IrFunc *f=ir_func_new(&A,nm("rw"),ir_type_int(&A,8,true),IR_FUNC_PROC);
    IrType *i32=ir_type_int(&A,32,true);
    IrValue *a=ir_add_param(f,i32,nm("a")), *b=ir_add_param(f,i32,nm("b"));
    IrBlock *e=f->entry;
    ir_binop(f,e,IR_ADD,a,b,i32);
    IrInstr *add = last_instr(e); add->unchecked = true;     // computed inside `unsafe`
    ir_set_ret(e, add->result); e->term.unchecked = return_unchecked;
    ir_finalize_cfg(f);
    Vra *V=vra_analyze(f); bool owed=find_any(V,VRA_OVERFLOW); vra_free(V); return owed;
}

// termination: `i=0; while i <cmp> B { i = i + step }`.
static bool loop_terminates(int step, IrCmp cmp, int bound) {
    IrFunc *f=ir_func_new(&A,nm("t"),ir_type_int(&A,32,true),IR_FUNC_PURE);  // termination is a func property
    IrType *i32=ir_type_int(&A,32,true);
    IrBlock *e=f->entry,*head=ir_new_block(f),*body=ir_new_block(f),*ex=ir_new_block(f);
    IrValue *islot=ir_alloca(f,e,i32);
    ir_store(f,e,islot,ir_const_int(f,e,0,i32)); ir_set_br(e,head);
    IrValue *iv=ir_load(f,head,islot,i32);
    ir_set_br_cond(head, ir_icmp(f,head,cmp,iv,ir_const_int(f,head,bound,i32)), body, ex);
    IrValue *iv3=ir_load(f,body,islot,i32);
    ir_store(f,body,islot,ir_binop(f,body,IR_ADD,iv3,ir_const_int(f,body,step,i32),i32));
    ir_set_br(body,head); ir_set_ret(ex,NULL); ir_finalize_cfg(f);
    Vra *V=vra_analyze(f); bool term=false;
    for(int i=0;i<V->nchecks;i++) if(V->checks[i].kind==VRA_TERMINATION) term=V->checks[i].ok;
    vra_free(V); return term;
}

// termination when the BOUND is a local cell rather than a value defined above the header:
// `n = N; i = 0; while i < n { i = i + 1; [n = n + 1] }`. The block-order test for
// loop-invariance fails on the load (it sits in the header), so the rule falls back to "no
// store to that cell inside the loop" — and `bump_bound` is the case that must still refuse.
// The corpus cannot state this: `func` with a bound the loop writes is stopped by [E011] in
// the old front end long before the new pass runs, which is exactly why these live here.
static bool loop_bound_in_cell(bool bump_bound) {
    IrFunc *f=ir_func_new(&A,nm("t"),ir_type_int(&A,32,true),IR_FUNC_PURE);
    IrType *i32=ir_type_int(&A,32,true);
    IrBlock *e=f->entry,*head=ir_new_block(f),*body=ir_new_block(f),*ex=ir_new_block(f);
    IrValue *islot=ir_alloca(f,e,i32), *nslot=ir_alloca(f,e,i32);
    ir_store(f,e,islot,ir_const_int(f,e,0,i32));
    ir_store(f,e,nslot,ir_const_int(f,e,8,i32));
    ir_set_br(e,head);
    IrValue *iv=ir_load(f,head,islot,i32);
    IrValue *nv=ir_load(f,head,nslot,i32);                 // the BOUND, loaded in the header
    ir_set_br_cond(head, ir_icmp(f,head,IR_CMP_SLT,iv,nv), body, ex);
    IrValue *iv3=ir_load(f,body,islot,i32);
    ir_store(f,body,islot,ir_binop(f,body,IR_ADD,iv3,ir_const_int(f,body,1,i32),i32));
    if (bump_bound) {                                      // the loop RAISES its own bound
        IrValue *nv3=ir_load(f,body,nslot,i32);
        ir_store(f,body,nslot,ir_binop(f,body,IR_ADD,nv3,ir_const_int(f,body,1,i32),i32));
    }
    ir_set_br(body,head); ir_set_ret(ex,NULL); ir_finalize_cfg(f);
    Vra *V=vra_analyze(f); bool term=false;
    for(int i=0;i<V->nchecks;i++) if(V->checks[i].kind==VRA_TERMINATION) term=V->checks[i].ok;
    vra_free(V); return term;
}

// The counter on the RIGHT of the guard: `i = 1; while <bound> CMP i { i = i + step }`.
// The predicate relates operands[0] to operands[1], so reading it from the COUNTER's side
// means turning it round — and not doing so was a FALSE PROOF, not a missed one:
// `while 0 < i { i = i + 1 }` lowers to `icmp.slt 0, i`, was read as `i < 0`, and a rising
// step then satisfied "counts up toward a bound". The engine proved an INFINITE loop
// terminating. Unreachable from source only because the old front end refuses that shape
// with [E082] first, which is an accident this stops relying on.
static bool swapped_loop(IrCmp cmp, int bound, int step) {
    IrFunc *f=ir_func_new(&A,nm("t"),ir_type_int(&A,32,true),IR_FUNC_PURE);
    IrType *i32=ir_type_int(&A,32,true);
    IrBlock *e=f->entry,*head=ir_new_block(f),*body=ir_new_block(f),*ex=ir_new_block(f);
    IrValue *islot=ir_alloca(f,e,i32);
    ir_store(f,e,islot,ir_const_int(f,e,1,i32)); ir_set_br(e,head);
    IrValue *iv=ir_load(f,head,islot,i32);
    ir_set_br_cond(head, ir_icmp(f,head,cmp,ir_const_int(f,head,bound,i32),iv), body, ex);
    IrValue *iv3=ir_load(f,body,islot,i32);
    ir_store(f,body,islot,ir_binop(f,body,IR_ADD,iv3,ir_const_int(f,body,step,i32),i32));
    ir_set_br(body,head); ir_set_ret(ex,NULL); ir_finalize_cfg(f);
    Vra *V=vra_analyze(f); bool term=false;
    for(int i=0;i<V->nchecks;i++) if(V->checks[i].kind==VRA_TERMINATION) term=V->checks[i].ok;
    vra_free(V); return term;
}

// A loop whose counter is updated on TWO paths:
//   i = 0; while i < 8 { if c != 0 { i += then_step } [else { i += else_step }] }
// `has_else == false` leaves a path through the body that does NOT touch i — one update site,
// and the loop does not terminate. The whole point of the MUST analysis is that COUNTING
// update sites cannot tell these apart: the terminating two-armed form has two and the
// non-terminating one-armed form has one.
static bool two_arm_loop(int then_step, int else_step, bool has_else) {
    IrFunc *f=ir_func_new(&A,nm("t"),ir_type_int(&A,32,true),IR_FUNC_PURE);
    IrType *i32=ir_type_int(&A,32,true);
    IrValue *c = ir_add_param(f, i32, nm("c"));
    IrBlock *e=f->entry,*head=ir_new_block(f),*body=ir_new_block(f);
    IrBlock *thn=ir_new_block(f),*els=ir_new_block(f),*join=ir_new_block(f),*ex=ir_new_block(f);
    IrValue *islot=ir_alloca(f,e,i32);
    ir_store(f,e,islot,ir_const_int(f,e,0,i32)); ir_set_br(e,head);
    IrValue *iv=ir_load(f,head,islot,i32);
    ir_set_br_cond(head, ir_icmp(f,head,IR_CMP_SLT,iv,ir_const_int(f,head,8,i32)), body, ex);
    ir_set_br_cond(body, ir_icmp(f,body,IR_CMP_NE,c,ir_const_int(f,body,0,i32)),
                   thn, has_else ? els : join);
    IrValue *tv=ir_load(f,thn,islot,i32);
    ir_store(f,thn,islot,ir_binop(f,thn,IR_ADD,tv,ir_const_int(f,thn,then_step,i32),i32));
    ir_set_br(thn,join);
    if (has_else) {
        IrValue *ev=ir_load(f,els,islot,i32);
        ir_store(f,els,islot,ir_binop(f,els,IR_ADD,ev,ir_const_int(f,els,else_step,i32),i32));
    }
    ir_set_br(els,join);
    ir_set_br(join,head); ir_set_ret(ex,NULL); ir_finalize_cfg(f);
    Vra *V=vra_analyze(f); bool term=false;
    for(int i=0;i<V->nchecks;i++) if(V->checks[i].kind==VRA_TERMINATION) term=V->checks[i].ok;
    vra_free(V); return term;
}

// i = 0; while i < 8 { i = i + 1; [reset(&i)] } — the call is handed the counter's ADDRESS,
// so it can put i back and the loop may never end. There is no IR_STORE for that write, so a
// store-only scan sees a clean +1 per iteration and calls it progress.
static bool call_resets_counter(bool pass_addr) {
    IrFunc *f=ir_func_new(&A,nm("t"),ir_type_int(&A,32,true),IR_FUNC_PURE);
    IrType *i32=ir_type_int(&A,32,true);
    IrBlock *e=f->entry,*head=ir_new_block(f),*body=ir_new_block(f),*ex=ir_new_block(f);
    IrValue *islot=ir_alloca(f,e,i32);
    ir_store(f,e,islot,ir_const_int(f,e,0,i32)); ir_set_br(e,head);
    IrValue *iv=ir_load(f,head,islot,i32);
    ir_set_br_cond(head, ir_icmp(f,head,IR_CMP_SLT,iv,ir_const_int(f,head,8,i32)), body, ex);
    IrValue *iv3=ir_load(f,body,islot,i32);
    ir_store(f,body,islot,ir_binop(f,body,IR_ADD,iv3,ir_const_int(f,body,1,i32),i32));
    if (pass_addr) {
        IrInstr *call = ir_instr(f, IR_CALL, i32, 1);
        call->aux.callee = nm("reset"); call->operands[0] = islot;
        ir_emit(body, call);
    }
    ir_set_br(body,head); ir_set_ret(ex,NULL); ir_finalize_cfg(f);
    Vra *V=vra_analyze(f); bool term=false;
    for(int i=0;i<V->nchecks;i++) if(V->checks[i].kind==VRA_TERMINATION) term=V->checks[i].ok;
    vra_free(V); return term;
}

// x = X; while x > 0 { x = x & (x - 1) } — clears the lowest set bit, so x strictly falls for
// x >= 1. The popcount idiom, and the one measure in the language that is neither a counter nor
// a division. It had NO test: the old front end refuses it with [E082], so no source-level test
// can reach the new engine's answer, and the gap table had it recorded as "both engines reject
// it, still unimplemented" — which was wrong about the new engine for weeks.
static bool mask_clear_loop(void) {
    IrFunc *f=ir_func_new(&A,nm("t"),ir_type_int(&A,32,false),IR_FUNC_PURE);
    IrType *u32=ir_type_int(&A,32,false);
    IrValue *x0 = ir_add_param(f, u32, nm("x0"));
    IrBlock *e=f->entry,*head=ir_new_block(f),*body=ir_new_block(f),*ex=ir_new_block(f);
    IrValue *xs=ir_alloca(f,e,u32);
    ir_store(f,e,xs,x0); ir_set_br(e,head);
    IrValue *xv=ir_load(f,head,xs,u32);
    ir_set_br_cond(head, ir_icmp(f,head,IR_CMP_UGT,xv,ir_const_int(f,head,0,u32)), body, ex);
    IrValue *xb=ir_load(f,body,xs,u32);
    IrValue *sub=ir_binop(f,body,IR_SUB,xb,ir_const_int(f,body,1,u32),u32);
    IrValue *xb2=ir_load(f,body,xs,u32);
    ir_store(f,body,xs,ir_binop(f,body,IR_AND,xb2,sub,u32));
    ir_set_br(body,head); ir_set_ret(ex,NULL); ir_finalize_cfg(f);
    Vra *V=vra_analyze(f); bool term=false;
    for(int i=0;i<V->nchecks;i++) if(V->checks[i].kind==VRA_TERMINATION) term=V->checks[i].ok;
    vra_free(V); return term;
}

// B1's bound is s0 + T*delta, and BOTH factors are recovered by scanning IR_STOREs. A call
// handed either cell's ADDRESS writes it with no store to find:
//   i=0; s=0; while i < 4 { s = s + 100; i = i + 1; [reset(&i) | reset(&s)] }   with s an i16.
// Without a call T = 4, so s <= 400 and the narrowing to i16 is provable. With one, the loop
// may run forever (counter) or s may be assigned behind the loop's back (accumulator), and the
// overflow obligation must NOT be discharged. `which`: 0 none, 1 counter, 2 accumulator.
static bool accum_bounded(int which) {
    IrFunc *f=ir_func_new(&A,nm("t"),ir_type_int(&A,32,true),IR_FUNC_PROC);
    IrType *i32=ir_type_int(&A,32,true), *i16=ir_type_int(&A,16,true);
    IrBlock *e=f->entry,*head=ir_new_block(f),*body=ir_new_block(f),*ex=ir_new_block(f);
    IrValue *islot=ir_alloca(f,e,i32), *sslot=ir_alloca(f,e,i16);
    ir_store(f,e,islot,ir_const_int(f,e,0,i32));
    ir_store(f,e,sslot,ir_const_int(f,e,0,i16)); ir_set_br(e,head);
    IrValue *iv=ir_load(f,head,islot,i32);
    ir_set_br_cond(head, ir_icmp(f,head,IR_CMP_SLT,iv,ir_const_int(f,head,4,i32)), body, ex);
    IrValue *sv=ir_load(f,body,sslot,i16);
    ir_store(f,body,sslot,ir_binop(f,body,IR_ADD,sv,ir_const_int(f,body,100,i16),i16));
    IrValue *iv3=ir_load(f,body,islot,i32);
    ir_store(f,body,islot,ir_binop(f,body,IR_ADD,iv3,ir_const_int(f,body,1,i32),i32));
    if (which) {
        IrInstr *call = ir_instr(f, IR_CALL, i32, 1);
        call->aux.callee = nm("reset");
        call->operands[0] = (which==1) ? islot : sslot;
        ir_emit(body, call);
    }
    ir_set_br(body,head); ir_set_ret(ex,NULL); ir_finalize_cfg(f);
    Vra *V=vra_analyze(f);
    bool all_ok = true; int n=0;
    for(int i=0;i<V->nchecks;i++) if(V->checks[i].kind==VRA_OVERFLOW){ n++; if(!V->checks[i].ok) all_ok=false; }
    vra_free(V); return n>0 && all_ok;
}

// THE RETURN IS A NARROWING SITE. Path-F widens, so a chain of multiplies on i16 parameters
// has a wide result type, and `ret` out of a function declared `-> i16` narrows it. That site
// had NO obligation: the engine proved every multiply (correctly — none overflows its own
// widened type) and called the function check-free. Found by fuzz_overflow.sh executing what
// the engine had proved; UBSan reported the overflow. `wide` selects whether the returned
// value is genuinely too wide for the declared return type.
static bool ret_narrowing_checked(bool wide) {
    IrType *i16t = ir_type_int(&A,16,true), *i48t = ir_type_int(&A,48,true);
    IrFunc *f = ir_func_new(&A, nm("f"), i16t, IR_FUNC_PURE);
    IrValue *a = ir_add_param(f, i16t, nm("a"));
    IrValue *v;
    if (wide) {                       // a * a * a in a 48-bit result: cannot fit i16
        IrValue *m1 = ir_binop(f, f->entry, IR_MUL, a, a, ir_type_int(&A,32,true));
        v = ir_binop(f, f->entry, IR_MUL, m1, a, i48t);
    } else {
        v = a;                        // already an i16: not a narrowing at all
    }
    ir_set_ret(f->entry, v); ir_finalize_cfg(f);
    Vra *V = vra_analyze(f);
    bool all_ok = true; int n = 0;
    for (int i=0;i<V->nchecks;i++) if (V->checks[i].kind==VRA_OVERFLOW) { n++; if(!V->checks[i].ok) all_ok=false; }
    bool res = wide ? all_ok : (n==0 || all_ok);
    vra_free(V); return res;
}

// ── WIDE VALUES (contracts plan, Phase 7) ─────────────────────────────────────────────────────
// Hand-built, because no front end produces a value past 64 bits yet: these pin the VRA audit's
// three fail-opens before sema's ceiling is raised (an i128 narrowing that owed nothing, a lookup
// that fails before the check exists, u64's clamp carried into a wide copy), and the exactness
// that makes the rule useful (u64 * u64 always fits u128). Each answer is a check's state at one
// instruction: -1 no check there, 0 owed, 1 proven.
static IrValue *wcast(IrFunc *f, IrBlock *b, IrValue *x, IrType *t, IrWrapMode wm) {
    IrInstr *cv = ir_instr(f, IR_CAST, t, 1);
    cv->operands[0] = x;
    cv->aux.cast_kind = x->type->bits > t->bits ? IR_CAST_TRUNC : x->type->is_signed ? IR_CAST_SEXT : IR_CAST_ZEXT;
    cv->wrap = wm;
    ir_emit(b, cv);
    return cv->result;
}
static void wide_expect(const char *what, bool holds) {
    printf("  %-56s : %s\n", what, holds ? "holds" : "WRONG   <<< WRONG");
    if (!holds) failures++;
}
static int check_at(Vra *V, VraCheckKind k, const IrInstr *at) {
    for (int i = 0; i < V->nchecks; i++) if (V->checks[i].kind == k && V->checks[i].at == at) return V->checks[i].ok ? 1 : 0;
    return -1;
}
static IrInstr *def_of(IrValue *v, IrBlock *b) {
    for (IrInstr *i = b->instrs; i; i = i->next) if (i->result == v) return i;
    return NULL;
}
// `(a as W) op (b as W)` on two parameters of type P, then `as T` (checked). which = 0: the
// operation's own check; 1: the narrowing's.
static int wide_op_then_narrow(IrType *P, IrType *Wt, IrOp op, IrType *T, int which) {
    IrFunc *f = ir_func_new(&A, nm("w"), ir_type_int(&A,32,true), IR_FUNC_PROC);
    IrValue *a = ir_add_param(f, P, nm("a")), *b = ir_add_param(f, P, nm("b"));
    IrBlock *e = f->entry;
    IrValue *wa = wcast(f, e, a, Wt, IR_WRAP_CHECK), *wb = wcast(f, e, b, Wt, IR_WRAP_CHECK);
    IrValue *p = ir_binop(f, e, op, wa, wb, Wt);
    IrValue *n = wcast(f, e, p, T, IR_WRAP_CHECK);
    ir_set_ret(e, ir_const_int(f, e, 0, ir_type_int(&A,32,true))); (void)n;
    ir_finalize_cfg(f);
    Vra *V = vra_analyze(f);
    int r = check_at(V, VRA_OVERFLOW, def_of(which ? n : p, e));
    vra_free(V);
    return r;
}
// A checked cast of a parameter of type P INTO the wide type Wt: owed where P has a value Wt lacks.
static int widen_checked(IrType *P, IrType *Wt) {
    IrFunc *f = ir_func_new(&A, nm("w"), ir_type_int(&A,32,true), IR_FUNC_PROC);
    IrValue *x = ir_add_param(f, P, nm("x"));
    IrBlock *e = f->entry;
    IrValue *w = wcast(f, e, x, Wt, IR_WRAP_CHECK);
    wcast(f, e, w, ir_type_int(&A,8,false), IR_WRAP_MODULAR);   // a use, as wide.h requires
    ir_set_ret(e, ir_const_int(f, e, 0, ir_type_int(&A,32,true)));
    ir_finalize_cfg(f);
    Vra *V = vra_analyze(f); int r = check_at(V, VRA_OVERFLOW, def_of(w, e)); vra_free(V);
    return r;
}
// `x as u128` for x of type P, narrowed back to T (checked): proven only if P's EXACT range fits T.
static int widen_then_narrow(IrType *P, IrType *T) {
    IrFunc *f = ir_func_new(&A, nm("w"), ir_type_int(&A,32,true), IR_FUNC_PROC);
    IrValue *x = ir_add_param(f, P, nm("x"));
    IrBlock *e = f->entry;
    IrValue *w = wcast(f, e, x, ir_type_int(&A,128,false), IR_WRAP_CHECK);
    IrValue *n = wcast(f, e, w, T, IR_WRAP_CHECK);
    ir_set_ret(e, ir_const_int(f, e, 0, ir_type_int(&A,32,true)));
    ir_finalize_cfg(f);
    Vra *V = vra_analyze(f); int r = check_at(V, VRA_OVERFLOW, def_of(n, e)); vra_free(V);
    return r;
}
// `x as u128` for x of type P, through a SIGNED i128, narrowed to T: the u64 escape ("hi ==
// INT64_MAX may be larger") is keyed on an UNSIGNED type, so on an i128 copy of a u64 the clamp read
// as a bound, and `u64 -> i128 -> i64` was "cannot lose": no check at all.
static int widen_signed_then_narrow(IrType *P, IrType *T) {
    IrFunc *f = ir_func_new(&A, nm("w"), ir_type_int(&A,32,true), IR_FUNC_PROC);
    IrValue *x = ir_add_param(f, P, nm("x"));
    IrBlock *e = f->entry;
    IrValue *n = wcast(f, e, wcast(f, e, x, ir_type_int(&A,128,true), IR_WRAP_CHECK), T, IR_WRAP_CHECK);
    ir_set_ret(e, ir_const_int(f, e, 0, ir_type_int(&A,32,true)));
    ir_finalize_cfg(f);
    Vra *V = vra_analyze(f); int r = check_at(V, VRA_OVERFLOW, def_of(n, e)); vra_free(V);
    return r;
}
// `n = ((x as u128) * (x as u128)) as u16` on x u8, then `arr[n]` over arr i32[65026]: the
// narrowing out of the wide value states n <= 65025 (a copy of a value the octagon does not track
// would state nothing). Returns the index check's state.
static int wide_narrowing_keeps_bounds(void) {
    IrFunc *f = ir_func_new(&A, nm("w"), ir_type_int(&A,32,true), IR_FUNC_PROC);
    IrType *u8 = ir_type_int(&A,8,false), *u16 = ir_type_int(&A,16,false), *u64 = ir_type_int(&A,64,false);
    IrType *u128 = ir_type_int(&A,128,false), *i32 = ir_type_int(&A,32,true);
    IrValue *x = ir_add_param(f, u8, nm("x"));
    IrBlock *e = f->entry;
    IrValue *w = wcast(f, e, x, u128, IR_WRAP_CHECK);
    IrValue *n = wcast(f, e, ir_binop(f, e, IR_MUL, w, w, u128), u16, IR_WRAP_CHECK);
    IrValue *arr = ir_alloca_array(f, e, arr_i32(65026));
    IrValue *p = ir_elem_ptr(f, e, arr, wcast(f, e, n, u64, IR_WRAP_CHECK), i32);
    ir_set_ret(e, ir_load(f, e, p, i32));
    ir_finalize_cfg(f);
    Vra *V = vra_analyze(f); int r = check_at(V, VRA_BOUNDS, def_of(p, e)); vra_free(V);
    return r;
}
// `if (a as i128) <= i64::MAX { return 0 } else { arr[5] }` with a u64 and arr i32[1]: the else
// arm runs at a = 2^63. Read as a copy of u64's clamp, `a as i128` was at most i64::MAX, the arm was
// dead, and its out-of-bounds index recorded nothing. Returns the index check's state.
static int wide_compare_keeps_arm_live(void) {
    IrFunc *f = ir_func_new(&A, nm("w"), ir_type_int(&A,32,true), IR_FUNC_PROC);
    IrType *u64 = ir_type_int(&A,64,false), *i128 = ir_type_int(&A,128,true), *i32 = ir_type_int(&A,32,true);
    IrValue *a = ir_add_param(f, u64, nm("a"));
    IrBlock *e = f->entry, *th = ir_new_block(f), *el = ir_new_block(f);
    IrValue *w = wcast(f, e, a, i128, IR_WRAP_CHECK);
    IrValue *c = ir_icmp(f, e, IR_CMP_SLE, w, ir_const_int(f, e, INT64_MAX, i128));
    ir_set_br_cond(e, c, th, el);
    ir_set_ret(th, ir_const_int(f, th, 0, i32));
    IrValue *arr = ir_alloca_array(f, el, arr_i32(1));
    IrValue *p = ir_elem_ptr(f, el, arr, ir_const_int(f, el, 5, u64), i32);
    ir_set_ret(el, ir_load(f, el, p, i32));
    ir_finalize_cfg(f);
    Vra *V = vra_analyze(f); int r = check_at(V, VRA_BOUNDS, def_of(p, el)); vra_free(V);
    return r;
}
// `r = ((a as u128) + 1) as% u64` then `100 / r`: r is 0 at a = 2^64 - 1. Read as a copy, r >= 1
// and the division was proven. Returns the division check's state.
static int wide_modular_cast_is_not_a_copy(void) {
    IrFunc *f = ir_func_new(&A, nm("w"), ir_type_int(&A,64,false), IR_FUNC_PROC);
    IrType *u64 = ir_type_int(&A,64,false), *u128 = ir_type_int(&A,128,false);
    IrValue *a = ir_add_param(f, u64, nm("a"));
    IrBlock *e = f->entry;
    IrValue *w = ir_binop(f, e, IR_ADD, wcast(f, e, a, u128, IR_WRAP_CHECK), ir_const_int(f, e, 1, u128), u128);
    IrValue *r = wcast(f, e, w, u64, IR_WRAP_MODULAR);
    IrValue *q = ir_binop(f, e, IR_UDIV, ir_const_int(f, e, 100, u64), r, u64);
    ir_set_ret(e, q);
    ir_finalize_cfg(f);
    Vra *V = vra_analyze(f); int k = check_at(V, VRA_DIVZERO, def_of(q, e)); vra_free(V);
    return k;
}
// The shape ir/wide.h enforces: true where the verifier REFUSES the function.
static bool wide_verify_refuses(int shape) {
    IrType *u64 = ir_type_int(&A,64,false), *u128 = ir_type_int(&A,128,false), *i32 = ir_type_int(&A,32,true);
    IrFunc *f = ir_func_new(&A, nm("w"), shape == 2 ? u128 : i32, IR_FUNC_PROC);
    IrValue *a = ir_add_param(f, u64, nm("a"));
    IrBlock *e = f->entry;
    IrValue *w = wcast(f, e, a, u128, IR_WRAP_CHECK);
    IrValue *p = ir_binop(f, e, IR_MUL, w, w, u128);
    if (shape == 1) { IrValue *s = ir_alloca(f, e, u128); ir_store(f, e, s, p); }       // stored
    if (shape == 3) {                                                                 // used in another block
        IrBlock *nx = ir_new_block(f); ir_set_br(e, nx);
        IrValue *n = wcast(f, nx, p, u64, IR_WRAP_CHECK); (void)n;
        ir_set_ret(nx, ir_const_int(f, nx, 0, i32));
    } else if (shape == 4) {                                                          // u128 constant below 0
        ir_binop(f, e, IR_ADD, p, ir_const_int(f, e, -1, u128), u128);
        ir_set_ret(e, ir_const_int(f, e, 0, i32));
    } else if (shape == 2) ir_set_ret(e, p);                                          // returned
    else { wcast(f, e, p, u64, IR_WRAP_CHECK); ir_set_ret(e, ir_const_int(f, e, 0, i32)); }   // 0: the good shape
    ir_finalize_cfg(f);
    return ir_wide_verify_module(f);
}

int main(void) {
    A = arena_new(memory_alloc, MEMORY_PAGE_MINIMUM_SIZE*256);
    {   // WIDE VALUES (Phase 7): see wide_op_then_narrow and its neighbours
        IrType *u8 = ir_type_int(&A,8,false), *u16 = ir_type_int(&A,16,false), *u64 = ir_type_int(&A,64,false);
        IrType *i64 = ir_type_int(&A,64,true), *u128 = ir_type_int(&A,128,false), *i128 = ir_type_int(&A,128,true);
        printf("  (the wide-shape verifier prints four 'internal error' lines on stderr here, on purpose)\n");
        wide_expect("wide: u64*u64 in u128 cannot overflow", wide_op_then_narrow(u64,u128,IR_MUL,u64,0) == 1);
        wide_expect("wide: ...and its narrowing to u64 is OWED", wide_op_then_narrow(u64,u128,IR_MUL,u64,1) == 0);
        wide_expect("wide: u64*u64 in i128 may overflow (2^128 > i128)", wide_op_then_narrow(u64,i128,IR_MUL,u64,0) == 0);
        wide_expect("wide: i64*i64 in i128 cannot overflow", wide_op_then_narrow(i64,i128,IR_MUL,i64,0) == 1);
        wide_expect("wide: i128 -> i64 narrowing EXISTS and is owed", wide_op_then_narrow(i64,i128,IR_MUL,i64,1) == 0);
        wide_expect("wide: u64-u64 in i128 -> u64 is owed", wide_op_then_narrow(u64,i128,IR_SUB,u64,1) == 0);
        wide_expect("wide: u8*u8 in u128 -> u16 is proven (<= 65025)", wide_op_then_narrow(u8,u128,IR_MUL,u16,1) == 1);
        wide_expect("wide: u8*u8 in u128 -> u8 is owed", wide_op_then_narrow(u8,u128,IR_MUL,u8,1) == 0);
        wide_expect("wide: a checked i64 -> u128 is owed (a negative i64)", widen_checked(i64, u128) == 0);
        wide_expect("wide: a checked u64 -> i128 owes nothing (it fits)",  widen_checked(u64, i128) == -1);
        wide_expect("wide: u64 -> u128 -> u64 is proven (exact top)", widen_then_narrow(u64, u64) == 1);
        wide_expect("wide: u64 -> u128 -> i64 is owed (2^64-1 > i64)", widen_then_narrow(u64, i64) == 0);
        wide_expect("wide: u64 -> i128 -> i64 EXISTS and is owed",        widen_signed_then_narrow(u64, i64) == 0);
        wide_expect("wide: u64 -> i128 -> u64 is proven",                 widen_signed_then_narrow(u64, u64) == 1);
        wide_expect("wide: a checked narrowing out of it keeps its bounds", wide_narrowing_keeps_bounds() == 1);
        wide_expect("wide: (a as i128) <= i64::MAX keeps its else arm", wide_compare_keeps_arm_live() == 0);
        wide_expect("wide: `as%` out of a wide value is not a copy", wide_modular_cast_is_not_a_copy() == 0);
        wide_expect("wide: the verifier accepts the expression shape", !wide_verify_refuses(0));
        wide_expect("wide: the verifier refuses a stored wide value", wide_verify_refuses(1));
        wide_expect("wide: the verifier refuses a returned wide value", wide_verify_refuses(2));
        wide_expect("wide: the verifier refuses a use in another block", wide_verify_refuses(3));
        wide_expect("wide: the verifier refuses a u128 constant below 0", wide_verify_refuses(4));
    }
    vra_expect("ret of a 48-bit value from `-> i16` must NOT prove",
               ret_narrowing_checked(true),  false);
    vra_expect("ret of an i16 from `-> i16` is no narrowing",
               ret_narrowing_checked(false), true);
    vra_expect("B1: T=4 bounds the running total",
               accum_bounded(0), true);
    vra_expect("B1: a call may reset the COUNTER -> T is not a trip count",
               accum_bounded(1), false);
    vra_expect("B1: a call may assign the ACCUMULATOR -> s0+T*d says nothing",
               accum_bounded(2), false);
    vra_expect("while x > 0 { x = x & (x-1) } terminates", mask_clear_loop(), true);
    vra_expect("the header sink reports i == s and 0 <= i <= 10 (PE.4)", header_sink_reports(), true);
    vra_expect("a checked return of an unchecked value owes its narrowing (I.196)", ret_narrowing_owed(false), true);
    vra_expect("a return flagged unchecked owes its narrowing too (I.69)", ret_narrowing_owed(true), true);
    vra_expect("counter cell never escapes -> terminates",
               call_resets_counter(false), true);
    vra_expect("a call is handed the counter's ADDRESS -> must NOT prove",
               call_resets_counter(true),  false);
    // Progress on EVERY path, not a count of update sites. The two-armed form terminates with
    // two updates; the one-armed form does not terminate with one.
    vra_expect("both arms advance the counter -> terminates",
               two_arm_loop( 1,  2, true),  true);
    vra_expect("only the THEN arm advances -> must NOT prove",
               two_arm_loop( 1,  0, false), false);
    vra_expect("one arm advances, the other RETREATS -> must NOT prove",
               two_arm_loop( 1, -1, true),  false);
    vra_expect("both arms retreat in a counting-up loop -> must NOT prove",
               two_arm_loop(-1, -2, true),  false);
    // ★ the false proof: rising counter, guard `0 < i`, which never becomes false.
    vra_expect("while 0 < i { i = i + 1 } is INFINITE -> must NOT prove",
               swapped_loop(IR_CMP_SLT, 0,  1), false);
    vra_expect("while 8 > i { i = i + 1 } counts up to a bound",
               swapped_loop(IR_CMP_SGT, 8,  1), true);
    vra_expect("while 0 < i { i = i - 1 } counts down to a bound",
               swapped_loop(IR_CMP_SLT, 0, -1), true);
    vra_expect("bound in a cell the loop never writes -> terminates",
               loop_bound_in_cell(false), true);
    vra_expect("bound in a cell the loop RAISES -> must NOT prove",
               loop_bound_in_cell(true),  false);

    // POSITIVES — the canonical safe patterns must be proven.
    vra_expect("counted loop  i < 8  over a[8]",          counted_loop_proven(IR_CMP_ULT, 8, 8), true);
    vra_expect("counted loop  i < 8  over a[16] (slack)", counted_loop_proven(IR_CMP_ULT, 8, 16), true);

    // NEGATIVES — the VRA must REFUSE these (each is a real out-of-bounds).
    vra_expect("off-by-one   i <= 8  over a[8]  (i hits 8)", counted_loop_proven(IR_CMP_ULE, 8, 8), false);
    vra_expect("over-bound   i < 16 over a[8]  (i hits 8..15)", counted_loop_proven(IR_CMP_ULT, 16, 8), false);
    vra_expect("unguarded param index  a[i], i:param, a[4]",   unguarded_param_proven(4), false);

    // OVERFLOW (design §2.6) — prove when the range fits, refuse when it can wrap.
    vra_expect("u8 x+x under guard x<100  (≤198 fits u8)",  add_overflow_proven(true),  true);
    vra_expect("u8 x+x unguarded          (≤510 wraps u8)", add_overflow_proven(false), false);
    // DIV-BY-ZERO — prove when the divisor is provably nonzero, else refuse.
    vra_expect("i32 a/b under guard b>0   (b≠0)",           div_proven(true),  true);
    vra_expect("i32 a/b unguarded         (b may be 0)",    div_proven(false), false);
    // RELATIONAL frontier — octagons crack these; intervals/recognizers struggle.
    vra_expect("sliding window a[i+1] under i+1<a.len",     sliding_window_proven(), true);
    vra_expect("two-pointer a[i] under i<=j & j<a.len",     two_pointer_proven(),    true);
    // MASK idiom — nonlinear transfer: x & (N-1) ∈ [0,N-1] for ANY x.
    // ── 3.4: RECURSION TERMINATION ─────────────────────────────────────────────────────
    // A self-recursive function is total when some parameter STRICTLY SHRINKS at every
    // self-call and is bounded below. Both halves are octagon questions asked at the call
    // edge — the loop measure lifted from a back-edge. Without it, the conservative cycle
    // rule calls every recursion DIVERGE, so a well-founded one can never be a total `func`.
    // ★ What makes a recursion WELL-FOUNDED, stated as the four cases that actually differ.
    // The original test asserted that `f(n − 1)` on a bare u64 is total. It is not: at n = 0
    // the subtraction underflows to U64MAX and the recursion runs forever. It passed only
    // because the domain used to record `n − 1` as an exact ℤ relation for an UNSIGNED
    // subtraction that can wrap — the same defect the corpus's own soundness lock caught
    // (CORPUS_CORRECTIONS C-6/C-7). A guard is what makes the shape total, so the test now
    // says that: with `n ≥ 1` assumed it is total, and without it it is not.
    //
    // A SIGNED measure does not help either, and for a different reason worth keeping: it is
    // not GROUNDED. `f(n − 1)` on an i32 descends forever toward INT32_MIN.
    { IrType *u64t = ir_type_int(&A,64,false);
      struct { const char *what; int delta; bool guard; bool want; } rc[] = {
          { "recursion f(n-1) under `n >= 1` is TOTAL",        -1, true,  true  },
          { "recursion f(n-1) with NO guard: n=0 WRAPS",       -1, false, false },
          { "recursion f(n+1) DIVERGES (measure grows)",       +1, false, false },
          { "recursion f(n)   DIVERGES (measure stuck)",        0, false, false },
      };
      for (unsigned t=0;t<sizeof rc/sizeof rc[0];t++) {
        IrFunc *f=ir_func_new(&A,nm("rec"),u64t,IR_FUNC_PROC);
        IrValue *n=ir_add_param(f,u64t,nm("n"));
        IrBlock *e=f->entry;
        if (rc[t].guard)
            ir_assume(f, e, ir_icmp(f, e, IR_CMP_UGE, n, ir_const_int(f,e,1,u64t)));
        IrValue *arg = rc[t].delta==0 ? n
                     : ir_binop(f,e, rc[t].delta<0?IR_SUB:IR_ADD, n,
                                ir_const_int(f,e,1,u64t), u64t);
        IrInstr *call = ir_instr(f, IR_CALL, u64t, 1);
        call->operands[0]=arg; call->aux.callee = nm("rec"); ir_emit(e, call);
        ir_set_ret(e, call->result); ir_finalize_cfg(f);
        Vra *V=vra_analyze(f);
        bool tot = vra_recursion_terminates(V, f);
        vra_free(V);
        vra_expect(rc[t].what, tot, rc[t].want);
      }
    }

    // ── B4: a STATIC REFINEMENT on the TYPE ────────────────────────────────────────────
    // `type Small = u8 < 200` is a property of the TYPE, so every value of it inherits the
    // interval with no assume and no side-map. Resolving the alias to its base DISCARDED it,
    // making `n Small` indistinguishable from `n u8`. The negative case matters equally: the
    // refinement must not prove an access the interval does not cover.
    { IrType *u8r = ir_type_int(&A,8,false);
      u8r->has_refine = true; u8r->refine_lo = 0; u8r->refine_hi = 199;
      IrType *u8p = ir_type_int(&A,8,false);          // the same width, NO refinement
      struct { const char *what; IrType *ty; int alen; bool want; } cs[] = {
          { "refined u8<200 indexes a[200]  PROVES",       u8r, 200, true  },
          { "refined u8<200 indexes a[150]  refused",      u8r, 150, false },
          { "PLAIN u8 indexes a[200]        refused",      u8p, 200, false },
      };
      for (unsigned t=0;t<sizeof cs/sizeof cs[0];t++) {
        IrFunc *f=ir_func_new(&A,nm("ref"),ir_type_int(&A,32,true),IR_FUNC_PROC);
        IrValue *n=ir_add_param(f,cs[t].ty,nm("n"));
        IrBlock *e=f->entry;
        IrValue *a=ir_alloca_array(f,e,arr_i32(cs[t].alen));
        ir_elem_ptr(f,e,a,n,ir_type_int(&A,32,true));
        ir_set_ret(e,NULL); ir_finalize_cfg(f);
        Vra *V=vra_analyze(f); bool ok=false;
        for(int k=0;k<V->nchecks;k++) if(V->checks[k].kind==VRA_BOUNDS) ok=V->checks[k].ok;
        vra_free(V);
        vra_expect(cs[t].what, ok, cs[t].want);
      }
    }

    // ── S2: rank-N strided regions ─────────────────────────────────────────────────────
    // `a[i*w + j]` over a region declared `i32[h*w]`. The FLAT obligation
    // `i*w + j < h*w` is NONLINEAR and no octagon can express it; with the shape it FACTORS
    // into `i < h ∧ j < w`, both already in the octagon. The negative cases matter as much:
    // widen either guard by one and the access leaves its row / the region, and factoring
    // must refuse.
    { IrType *u64t=ir_type_int(&A,64,false), *i32t=ir_type_int(&A,32,true);
      // build: shape(a,h,w); assume i<h; assume j<(w or w+1); a.data[i*w+j]
      // `hi_slack`/`wi_slack` widen a guard to make the access genuinely out of bounds.
      struct { const char *what; int hs, ws; bool want; } cases[] = {
          { "2D a[i*w+j] under i<h, j<w  PROVES (factored)",      0, 0, true  },
          { "2D a[i*w+j] under i<h, j<w+1 refused (out of row)",  0, 1, false },
          { "2D a[i*w+j] under i<h+1, j<w refused (past end)",    1, 0, false },
      };
      for (unsigned t=0; t<sizeof cases/sizeof cases[0]; t++) {
        IrFunc *f=ir_func_new(&A,nm("m2d"),i32t,IR_FUNC_PROC);
        IrValue *a=ir_add_param(f,slice_i32(),nm("a"));
        IrValue *h=ir_add_param(f,u64t,nm("h")), *w=ir_add_param(f,u64t,nm("w"));
        IrValue *i=ir_add_param(f,u64t,nm("i")), *j=ir_add_param(f,u64t,nm("j"));
        IrBlock *e=f->entry;
        IrValue *ext[2]={h,w}; ir_shape(f,e,a,ext,2);
        ir_slice_len(f,e,a);                                  // canonical length var
        IrValue *hb=h, *wb=w;
        if (cases[t].hs) hb=ir_binop(f,e,IR_ADD,h,ir_const_int(f,e,1,u64t),u64t);
        if (cases[t].ws) wb=ir_binop(f,e,IR_ADD,w,ir_const_int(f,e,1,u64t),u64t);
        ir_assume(f,e, ir_icmp(f,e,IR_CMP_ULT,i,hb));
        ir_assume(f,e, ir_icmp(f,e,IR_CMP_ULT,j,wb));
        IrValue *idx=ir_binop(f,e,IR_ADD, ir_binop(f,e,IR_MUL,i,w,u64t), j, u64t);
        ir_elem_ptr(f,e, ir_slice_data(f,e,a,i32t), idx, i32t);
        ir_set_ret(e,NULL); ir_finalize_cfg(f);
        Vra *V=vra_analyze(f); bool ok=false;
        for(int k=0;k<V->nchecks;k++) if(V->checks[k].kind==VRA_BOUNDS) ok=V->checks[k].ok;
        vra_free(V);
        vra_expect(cases[t].what, ok, cases[t].want);
      }
    }

    // ESCAPE: a call may write through any address it was given, so a cell whose address
    // escaped cannot keep its value across one. Modelling a scalar alloca as a stable cell
    // without this proved an out-of-bounds a[i] check-free after `bump(var i)` set i = 100.
    { IrFunc *f=ir_func_new(&A,nm("esc"),ir_type_int(&A,32,true),IR_FUNC_PROC);
      IrType *i32e=ir_type_int(&A,32,true); IrBlock *e=f->entry;
      IrValue *a=ir_alloca_array(f,e,arr_i32(4));
      IrValue *i=ir_alloca(f,e,i32e);
      ir_store(f,e,i,ir_const_int(f,e,0,i32e));      // i = 0  (in bounds for a[4])
      { IrInstr *c=ir_instr(f,IR_CALL,NULL,1); c->operands[0]=i; ir_emit(e,c); }  // f(&i)
      ir_elem_ptr(f,e,a,ir_load(f,e,i,i32e),i32e);   // a[i]  — must NOT be proven
      ir_set_ret(e,NULL); ir_finalize_cfg(f);
      Vra *V=vra_analyze(f); bool ok=false;
      for(int k=0;k<V->nchecks;k++) if(V->checks[k].kind==VRA_BOUNDS) ok=V->checks[k].ok;
      vra_free(V);
      vra_expect("a[i] after a call took &i is NOT proven", ok, false); }
    // ...but a cell whose address never escapes keeps its value across a call
    { IrFunc *f=ir_func_new(&A,nm("noesc"),ir_type_int(&A,32,true),IR_FUNC_PROC);
      IrType *i32e=ir_type_int(&A,32,true); IrBlock *e=f->entry;
      IrValue *a=ir_alloca_array(f,e,arr_i32(4));
      IrValue *i=ir_alloca(f,e,i32e);
      ir_store(f,e,i,ir_const_int(f,e,0,i32e));
      { IrInstr *c=ir_instr(f,IR_CALL,NULL,0); ir_emit(e,c); }   // a call touching nothing
      ir_elem_ptr(f,e,a,ir_load(f,e,i,i32e),i32e);
      ir_set_ret(e,NULL); ir_finalize_cfg(f);
      Vra *V=vra_analyze(f); bool ok=false;
      for(int k=0;k<V->nchecks;k++) if(V->checks[k].kind==VRA_BOUNDS) ok=V->checks[k].ok;
      vra_free(V);
      vra_expect("a[i] across a call that never saw &i IS proven", ok, true); }

    vra_expect("mask a[x & 7] over a[8]  (0..7 < 8)",        mask_index_proven(7,8),  true);
    vra_expect("mask a[x & 15] over a[8] (0..15 escapes)",   mask_index_proven(15,8), false);
    vra_expect("a[@popcount(u32 x)] over a[33] (0..32 < 33)", bitcount_index_proven(IR_POPCOUNT,32,33), true);
    vra_expect("a[@popcount(u32 x)] over a[32] (32 escapes)", bitcount_index_proven(IR_POPCOUNT,32,32), false);
    vra_expect("a[@ctz(u8 x)] over a[9]      (0..8 < 9)",     bitcount_index_proven(IR_CTZ,8,9),        true);
    // @clz(0) is undefined, not 8: the argument owes `x != 0` (E015), so the index ranges over
    // 0..7 and fits a[8]; the program is refused by that obligation when x may be 0, which it
    // may here. And clz(1) = 7 still escapes a[7].
    { bool nz; bool ix = bitcount_index_proven2(IR_CLZ,8,8,&nz);
      vra_expect("a[@clz(u8 x)] over a[8]: index (0..7 < 8)",  ix, true);
      vra_expect("...but @clz(x), x may be 0: owes x != 0",    nz, false); }
    vra_expect("a[@clz(u8 x)] over a[7]      (7 escapes)",    bitcount_index_proven(IR_CLZ,8,7),        false);
    vra_expect("reverse a[(N-1)-i] over a[10]  (i<10)",       reverse_fixed_proven(10), true);
    vra_expect("nested loops: a[j] under j<N (2 headers)",    nested_loop_proven(10),   true);
    // TERMINATION — a func's loops must drain their bound.
    vra_expect("terminates: i+=1 while i<8",                  loop_terminates(1,IR_CMP_SLT,8),  true);
    vra_expect("terminates: i+=2 while i<=8",                 loop_terminates(2,IR_CMP_SLE,8),  true);
    vra_expect("NON-term: i+=0 while i<8 (stuck)",            loop_terminates(0,IR_CMP_SLT,8),  false);
    vra_expect("NON-term: i-=1 while i<8 (diverges)",         loop_terminates(-1,IR_CMP_SLT,8), false);


    // ── INFERRED RETURN RANGES ────────────────────────────────────────────────────────
    // A call's result used to be FORGOTTEN, so an index computed by a helper could never be
    // proven. The range now comes from the callee's body. Both directions matter: a callee
    // that really does bound its result must PROVE, and one that does not must NOT — the
    // failure mode here is a removed bounds check.
    {
        IrType *u8t = ir_type_int(&A,8,false);
        // callee: `func g(c u8) u8 { return c & MASK }`  (MASK=15 ⇒ result in [0,15])
        // caller: `proc caller() { a[g(200)] }` over a[16]
        // `mask` < 0 builds the UNBOUNDED callee `return c`, which must not prove.
        struct { int mask; int alen; bool want; const char *what; } cases[] = {
            { 15, 16, true,  "a[g(x)] where g returns x & 15, a[16]" },
            { 15,  8, false, "...same g, but a[8] — 15 is out of range" },
            { -1, 16, false, "a[g(x)] where g returns x unmasked (0..255)" },
        };
        for (unsigned k=0; k<sizeof cases/sizeof *cases; k++) {
            IrFunc *g = ir_func_new(&A, nm("g"), u8t, IR_FUNC_PURE);
            IrValue *c = ir_add_param(g, u8t, nm("c"));
            IrValue *rv = c;
            if (cases[k].mask >= 0)
                rv = ir_binop(g, g->entry, IR_AND, c, ir_const_int(g,g->entry,cases[k].mask,u8t), u8t);
            ir_set_ret(g->entry, rv);

            IrFunc *f = ir_func_new(&A, nm("caller"), ir_type_int(&A,32,true), IR_FUNC_PROC);
            IrValue *a = ir_alloca_array(f, f->entry, arr_i32(cases[k].alen));
            IrInstr *call = ir_instr(f, IR_CALL, u8t, 1);
            call->aux.callee = g->name;
            call->operands[0] = ir_const_int(f,f->entry,200,u8t);
            ir_emit(f->entry, call);
            ir_elem_ptr(f, f->entry, a, call->result, ir_type_int(&A,32,true));
            ir_set_ret(f->entry, NULL);

            f->next = g; vra_mod = f;              // the module the callee is looked up in
            g->ret_range_state = 0;                // fresh query per case
            Vra *V = vra_analyze(f);
            bool ok=false; for (int i=0;i<V->nchecks;i++) if (V->checks[i].kind==VRA_BOUNDS) ok=V->checks[i].ok;
            vra_free(V); vra_mod = NULL;
            vra_expect(cases[k].what, ok, cases[k].want);
        }

        // A self-recursive callee must terminate the query rather than recurse forever, and
        // must not invent a range: `state == 1` (in progress) falls back to nothing known.
        {
            IrFunc *g = ir_func_new(&A, nm("rec"), u8t, IR_FUNC_PURE);
            IrValue *c = ir_add_param(g, u8t, nm("c"));
            IrInstr *self = ir_instr(g, IR_CALL, u8t, 1);
            self->aux.callee = g->name; self->operands[0] = c;
            ir_emit(g->entry, self);
            ir_set_ret(g->entry, self->result);

            IrFunc *f = ir_func_new(&A, nm("caller2"), ir_type_int(&A,32,true), IR_FUNC_PROC);
            IrValue *a = ir_alloca_array(f, f->entry, arr_i32(4));
            IrInstr *call = ir_instr(f, IR_CALL, u8t, 1);
            call->aux.callee = g->name;
            call->operands[0] = ir_const_int(f,f->entry,200,u8t);
            ir_emit(f->entry, call);
            ir_elem_ptr(f, f->entry, a, call->result, ir_type_int(&A,32,true));
            ir_set_ret(f->entry, NULL);

            f->next = g; vra_mod = f; g->ret_range_state = 0;
            Vra *V = vra_analyze(f);               // must return, not spin
            bool ok=false; for (int i=0;i<V->nchecks;i++) if (V->checks[i].kind==VRA_BOUNDS) ok=V->checks[i].ok;
            vra_free(V); vra_mod = NULL;
            vra_expect("a recursive callee terminates and proves nothing", ok, false);
        }
    }

    if (failures==0) printf("VRA: all soundness+precision expectations met\n");
    else             printf("VRA: %d WRONG results\n", failures);
    return failures?1:0;
}
