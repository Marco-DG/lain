// test_linearity.c — the linearity pass on hand-built IR (sovereign, no AST). Hand-built so
// we can feed the exact move patterns the old sema would exit() on. A checker that MISSES a
// use-after-move is worse than none, so the positives (must fire) matter as much as the
// negatives (must stay quiet after a re-init).
//   gcc -std=c99 -o /tmp/test_lin src/tools/test_linearity.c -I src && /tmp/test_lin
#include "utils/common/def.h"
#include "utils/arena.h"
#include "utils/common/system/memory.h"
#include "ir/ir.h"
#include "ir/build.h"
#include "analysis/linearity.h"
#include <stdio.h>

static Arena A;
static IrName *nm(const char *s){ return ir_intern(&A, s, (isize)strlen(s)); }
static int failures=0;

// count findings of a given code (1=E001, 2=E002) after analysing f.
// An owned linear parameter is spilled into an owning slot in the entry block, and the body reads
// the slot, as lower.h does: linearity tracks the slot.
static IrValue *home_param(IrFunc *f, IrBlock *e, IrType *ty, IrValue *pv, IrValue **slot) {
    for (IrParam *q = f->params; q; q = q->next) if (q->value == pv) q->homed = true;
    *slot = ir_alloca(f, e, ty); ir_store(f, e, *slot, pv);
    return *slot;
}
static int count(IrFunc *f, int code){
    Lin *L=lin_analyze(f); int c=0;
    for (int i=0;i<L->nfinds;i++) if (L->finds[i].code==code) c++;
    lin_free(L); return c;
}
static void lin_expect(const char *what, int got, int want){
    printf("  %-46s : %d (expected %d)%s\n", what, got, want, got==want?"":"   <<< WRONG");
    if (got!=want) failures++;
}

int main(void){
    A = arena_new(memory_alloc, MEMORY_PAGE_MINIMUM_SIZE*256);
    IrType *i32=ir_type_int(&A,32,true), *unit=ir_type_new(&A,IRT_UNIT);

    // 1) alloca; store 0; mov; load  →  use-after-move (E001)
    { IrFunc *f=ir_func_new(&A,nm("uam"),unit,IR_FUNC_PROC); IrBlock *e=f->entry;
      IrValue *s=ir_alloca(f,e,i32);
      ir_store(f,e,s,ir_const_int(f,e,0,i32)); ir_consume(f,e,s); ir_load(f,e,s,i32);
      ir_set_ret(e,NULL);
      lin_expect("use after move fires E001", count(f,1), 1);
      lin_expect("use after move no E002",    count(f,2), 0); }

    // 2) alloca; store; mov; mov  →  double move (E002)
    { IrFunc *f=ir_func_new(&A,nm("dm"),unit,IR_FUNC_PROC); IrBlock *e=f->entry;
      IrValue *s=ir_alloca(f,e,i32);
      ir_store(f,e,s,ir_const_int(f,e,0,i32)); ir_consume(f,e,s); ir_consume(f,e,s);
      ir_set_ret(e,NULL);
      lin_expect("double move fires E002", count(f,2), 1); }

    // 3) alloca; store; mov; store (re-init); load  →  NO finding (re-initialised)
    { IrFunc *f=ir_func_new(&A,nm("reinit"),unit,IR_FUNC_PROC); IrBlock *e=f->entry;
      IrValue *s=ir_alloca(f,e,i32);
      ir_store(f,e,s,ir_const_int(f,e,0,i32)); ir_consume(f,e,s);
      ir_store(f,e,s,ir_const_int(f,e,9,i32)); ir_load(f,e,s,i32);
      ir_set_ret(e,NULL);
      lin_expect("re-init clears the move", count(f,1)+count(f,2), 0); }

    // 4) if c { mov s }  then  load s  →  maybe-moved use across the join (E001)
    { IrFunc *f=ir_func_new(&A,nm("br"),unit,IR_FUNC_PROC);
      IrBlock *e=f->entry, *t=ir_new_block(f), *j=ir_new_block(f);
      IrValue *s=ir_alloca(f,e,i32); ir_store(f,e,s,ir_const_int(f,e,0,i32));
      ir_set_br_cond(e, ir_const_int(f,e,1,ir_type_bool(&A)), t, j);
      ir_consume(f,t,s); ir_set_br(t,j);
      ir_load(f,j,s,i32); ir_set_ret(j,NULL);
      lin_expect("moved-on-one-branch use fires E001", count(f,1), 1); }

    // 5) never moved: alloca; store; load; load  →  clean
    { IrFunc *f=ir_func_new(&A,nm("clean"),unit,IR_FUNC_PROC); IrBlock *e=f->entry;
      IrValue *s=ir_alloca(f,e,i32);
      ir_store(f,e,s,ir_const_int(f,e,0,i32)); ir_load(f,e,s,i32); ir_load(f,e,s,i32);
      ir_set_ret(e,NULL);
      lin_expect("never-moved stays clean", count(f,1)+count(f,2), 0); }

    IrType *owned_ptr = ir_type_new(&A,IRT_PTR); owned_ptr->elem=i32; owned_ptr->linear=true;

    // 6) owned-ptr slot, never consumed, function returns  →  leak (E003)
    { IrFunc *f=ir_func_new(&A,nm("leak"),unit,IR_FUNC_PROC); IrBlock *e=f->entry;
      ir_store(f, e, ir_alloca(f,e,owned_ptr), ir_add_param(f, owned_ptr, NULL)); ir_set_ret(e,NULL);
      lin_expect("owned resource dropped → E003 leak", count(f,3), 1); }
    // 6b) the same slot, never filled  →  nothing to release
    { IrFunc *f=ir_func_new(&A,nm("empty"),unit,IR_FUNC_PROC); IrBlock *e=f->entry;
      ir_alloca(f,e,owned_ptr); ir_set_ret(e,NULL);
      lin_expect("an owned slot nothing filled owes nothing", count(f,3), 0); }

    // 7) owned-ptr slot consumed via mov before return  →  no leak
    { IrFunc *f=ir_func_new(&A,nm("moved"),unit,IR_FUNC_PROC); IrBlock *e=f->entry;
      IrValue *s=ir_alloca(f,e,owned_ptr); ir_consume(f,e,s); ir_set_ret(e,NULL);
      lin_expect("owned resource moved → no leak", count(f,3), 0); }

    // 8) a plain (non-linear) i32 slot dropped  →  NOT a leak
    { IrFunc *f=ir_func_new(&A,nm("noleak"),unit,IR_FUNC_PROC); IrBlock *e=f->entry;
      ir_alloca(f,e,i32); ir_set_ret(e,NULL);
      lin_expect("non-linear drop is fine", count(f,3), 0); }

    // MOVE-ON-ASSIGN: `var q = p` on a LINEAR slot transfers ownership. Without this,
    // `var q = p; free(p); free(q)` is an invisible double free (a real P0 hole).
    { IrType *lp = ir_type_new(&A,IRT_PTR); lp->elem=i32; lp->linear = true;
      // p = linear; q = p;  then USE p  →  E001 use-after-move
      { IrFunc *f=ir_func_new(&A,nm("moveassign"),i32,IR_FUNC_PROC); IrBlock *e=f->entry;
        IrValue *p=ir_alloca(f,e,lp), *q=ir_alloca(f,e,lp);
        ir_store(f,e,q, ir_load(f,e,p,lp));            // var q = p   ⇒ moves p
        ir_load(f,e,p,lp);                             // read p again
        ir_set_ret(e,NULL);
        lin_expect("var q = p then use p fires E001", count(f,1), 1); }
      // p = linear; q = p;  and p NOT touched again  →  no use-after-move
      { IrFunc *f=ir_func_new(&A,nm("moveonce"),i32,IR_FUNC_PROC); IrBlock *e=f->entry;
        IrValue *p=ir_alloca(f,e,lp), *q=ir_alloca(f,e,lp);
        ir_store(f,e,q, ir_load(f,e,p,lp));
        ir_set_ret(e,NULL);
        lin_expect("var q = p alone is not a use", count(f,1), 0); }
      // `var q = mov p` — load;consume;store. The explicit consume must NOT be double-counted
      // by move-on-assign into a spurious E002.
      { IrFunc *f=ir_func_new(&A,nm("movexplicit"),i32,IR_FUNC_PROC); IrBlock *e=f->entry;
        IrValue *p=ir_alloca(f,e,lp), *q=ir_alloca(f,e,lp);
        IrValue *v=ir_load(f,e,p,lp);
        ir_consume(f,e,p);                             // the explicit `mov`
        ir_store(f,e,q,v);
        ir_set_ret(e,NULL);
        lin_expect("explicit mov is not double-counted", count(f,2), 0); }
      // a NON-linear slot copies freely
      { IrFunc *f=ir_func_new(&A,nm("copyok"),i32,IR_FUNC_PROC); IrBlock *e=f->entry;
        IrValue *p=ir_alloca(f,e,i32), *q=ir_alloca(f,e,i32);
        ir_store(f,e,q, ir_load(f,e,p,i32));
        ir_load(f,e,p,i32);
        ir_set_ret(e,NULL);
        lin_expect("non-linear copy is not a move", count(f,1), 0); }
    }

    // OWNERSHIP vs LINEARITY (IrValue.owns). The same linear type appears in an OWNING and a
    // BORROWING binding; only the owner can leak it. Keying the leak check on the type alone
    // reported a leak in every shared-borrow callee.
    { IrType *lp = ir_type_new(&A,IRT_PTR); lp->elem=i32; lp->linear=true;
      // a struct that OWNS a linear pointer field, never consumed  →  E003
      IrType *res = ir_type_new(&A,IRT_STRUCT); res->n_fields=1; res->linear=true;
      res->fields=arena_push_many_aligned(&A,IrType*,1); res->fields[0]=lp;
      { IrFunc *f=ir_func_new(&A,nm("structleak"),unit,IR_FUNC_PROC); IrBlock *e=f->entry;
        ir_store(f, e, ir_alloca(f,e,res), ir_add_param(f, res, NULL)); ir_set_ret(e,NULL);
        lin_expect("struct owning a resource leaks", count(f,3), 1); }
      // the SAME type in a BORROWED binding  →  not a leak (the callee owes nothing)
      { IrFunc *f=ir_func_new(&A,nm("structborrow"),unit,IR_FUNC_PROC); IrBlock *e=f->entry;
        IrValue *s=ir_alloca(f,e,res); s->owns = false;      // a shared-borrow param home slot
        ir_set_ret(e,NULL);
        lin_expect("borrowed binding never leaks", count(f,3), 0); }
      // an OWNED linear struct with NOTHING releasable  →  not a leak (no obligation)
      { IrType *plain = ir_type_new(&A,IRT_STRUCT); plain->n_fields=1; plain->linear=true;
        plain->fields=arena_push_many_aligned(&A,IrType*,1); plain->fields[0]=i32;
        IrFunc *f=ir_func_new(&A,nm("plainowned"),unit,IR_FUNC_PROC); IrBlock *e=f->entry;
        ir_alloca(f,e,plain); ir_set_ret(e,NULL);
        lin_expect("owned struct with no resource is fine", count(f,3), 0); }
    }

    // PER-FIELD linear state + the opaque fail-closed rule.
    { IrType *lp = ir_type_new(&A,IRT_PTR); lp->elem=i32; lp->linear=true;
      IrType *res = ir_type_new(&A,IRT_STRUCT); res->n_fields=2; res->linear=true;
      res->fields=arena_push_many_aligned(&A,IrType*,2); res->fields[0]=lp; res->fields[1]=i32;
      // consuming the one LINEAR FIELD discharges the struct — `return mov r.handle`
      { IrFunc *f=ir_func_new(&A,nm("fieldconsume"),unit,IR_FUNC_PROC); IrBlock *e=f->entry;
        IrValue *s=ir_alloca(f,e,res);
        ir_consume(f,e, ir_field_ptr(f,e,s,0,lp));       // mov r.<linear field>
        ir_set_ret(e,NULL);
        lin_expect("consuming the linear field discharges", count(f,3), 0); }
      // consuming only the NON-linear field does not
      { IrFunc *f=ir_func_new(&A,nm("wrongfield"),unit,IR_FUNC_PROC); IrBlock *e=f->entry;
        IrValue *s=ir_alloca(f,e,res);
        ir_consume(f,e, ir_field_ptr(f,e,s,1,i32));
        ir_set_ret(e,NULL);
        lin_expect("consuming a plain field does not", count(f,3), 1); }
      // consuming the SAME field twice is a double move
      { IrFunc *f=ir_func_new(&A,nm("twicefield"),unit,IR_FUNC_PROC); IrBlock *e=f->entry;
        IrValue *s=ir_alloca(f,e,res);
        ir_consume(f,e, ir_field_ptr(f,e,s,0,lp));
        ir_consume(f,e, ir_field_ptr(f,e,s,0,lp));
        ir_set_ret(e,NULL);
        lin_expect("consuming one field twice is E002", count(f,2), 1); }
      // distinct fields are independent — no double move
      { IrFunc *f=ir_func_new(&A,nm("twofields"),unit,IR_FUNC_PROC); IrBlock *e=f->entry;
        IrValue *s=ir_alloca(f,e,res);
        ir_consume(f,e, ir_field_ptr(f,e,s,0,lp));
        ir_consume(f,e, ir_field_ptr(f,e,s,1,i32));
        ir_set_ret(e,NULL);
        lin_expect("distinct fields are independent", count(f,2), 0); }
      // an OPAQUE linear struct (a cross-module type: no visible fields) fails CLOSED
      { IrType *op = ir_type_new(&A,IRT_STRUCT); op->n_fields=0; op->linear=true;
        IrFunc *f=ir_func_new(&A,nm("opaqueleak"),unit,IR_FUNC_PROC); IrBlock *e=f->entry;
        ir_store(f, e, ir_alloca(f,e,op), ir_add_param(f, op, NULL)); ir_set_ret(e,NULL);
        lin_expect("opaque linear struct leaks (fail closed)", count(f,3), 1); }
    }


    // ── STAGE 3.2: escapes, per-path existence, and SUM PAYLOADS ────────────────────────
    // Consumption is not only `mov`. An owned value read out of its slot and handed away has
    // transferred ownership, and a resource only carries an obligation at a return it can
    // actually reach. Both were missing, and between them they produced a leak report on
    // every std wrapper (`open_file`, `mem_free`) and on every function that validates its
    // arguments before acquiring anything.
    { IrType *lp = ir_type_new(&A,IRT_PTR); lp->elem=i32; lp->linear=true;

      // RETURNING an owned value hands it to the caller — not a leak.
      { IrFunc *f=ir_func_new(&A,nm("retown"),lp,IR_FUNC_PROC); IrBlock *e=f->entry;
        IrValue *s=ir_alloca(f,e,lp); ir_set_ret(e, ir_load(f,e,s,lp));
        lin_expect("returning the owned value discharges it", count(f,3), 0); }

      // Building an AGGREGATE out of it moves it into the aggregate — `return File(raw)`.
      { IrType *box = ir_type_new(&A,IRT_STRUCT); box->n_fields=1; box->linear=true;
        box->fields=arena_push_many_aligned(&A,IrType*,1); box->fields[0]=lp;
        IrFunc *f=ir_func_new(&A,nm("intoagg"),box,IR_FUNC_PROC); IrBlock *e=f->entry;
        IrValue *s=ir_alloca(f,e,lp); IrValue *v=ir_load(f,e,s,lp);
        IrValue *fl[1]={v};
        ir_set_ret(e, ir_struct_new(f,e,box,fl,1));
        lin_expect("moving it into a returned aggregate discharges", count(f,3), 0); }

      // ...but an aggregate that is BUILT AND DROPPED still leaks: the obligation moved, it
      // did not vanish. Without this the previous rule would be a hole rather than a transfer.
      { IrType *box = ir_type_new(&A,IRT_STRUCT); box->n_fields=1; box->linear=true;
        box->fields=arena_push_many_aligned(&A,IrType*,1); box->fields[0]=lp;
        IrFunc *f=ir_func_new(&A,nm("aggdropped"),unit,IR_FUNC_PROC); IrBlock *e=f->entry;
        IrValue *s=ir_alloca(f,e,lp); IrValue *v=ir_load(f,e,s,lp);
        IrValue *fl[1]={v}; IrValue *ag=ir_struct_new(f,e,box,fl,1);
        IrValue *hs=ir_alloca(f,e,box); ir_store(f,e,hs,ag);
        ir_set_ret(e,NULL);
        lin_expect("an aggregate built and dropped still leaks", count(f,3), 1); }

      // EXISTENCE. A return that the resource never reaches carries no obligation — the
      // early `return 1` of a function that allocates further down.
      { IrFunc *f=ir_func_new(&A,nm("earlyret"),unit,IR_FUNC_PROC);
        IrBlock *e=f->entry, *late=ir_new_block(f), *bail=ir_new_block(f);
        ir_set_br_cond(e, ir_const_int(f,e,1,ir_type_bool(&A)), bail, late);
        ir_set_ret(bail,NULL);                       // returns BEFORE anything is acquired
        ir_store(f, late, ir_alloca(f,late,lp), ir_add_param(f, lp, NULL)); ir_set_ret(late,NULL); // and here it genuinely leaks
        lin_expect("a return the resource never reaches is clean", count(f,3), 1); }
    }

    // SUM PAYLOADS. Destructuring an owned sum moves the resource OUT of the scrutinee and
    // into the arm's payload binding, which then carries the obligation on exactly the path
    // where it exists. Discharging the scrutinee this way is only sound BECAUSE the payload
    // is tracked — untracked, the resource silently vanished and both a leak and a double
    // free were accepted. All four directions are pinned here for that reason.
    { IrType *lp = ir_type_new(&A,IRT_PTR); lp->elem=i32; lp->linear=true;
      IrType *box = ir_type_new(&A,IRT_SUM); box->linear=true; box->n_fields=2;
      box->fields=arena_push_many_aligned(&A,IrType*,2); box->fields[0]=lp; box->fields[1]=unit;

      // consumed on the arm that binds it ⇒ clean, and the EMPTY arm reports nothing
      { IrFunc *f=ir_func_new(&A,nm("sumok"),unit,IR_FUNC_PROC);
        IrBlock *e=f->entry, *full=ir_new_block(f), *empty=ir_new_block(f), *j=ir_new_block(f);
        IrValue *b0=ir_add_param(f,box,nm("b")); b0->owns=true;
        IrValue *hb; home_param(f,e,box,b0,&hb); IrValue *b=ir_load(f,e,hb,box);
        IrValue *tg=ir_sum_tag(f,e,b);
        ir_set_br_cond(e, ir_icmp(f,e,IR_CMP_EQ,tg,ir_const_int(f,e,0,i32)), full, empty);
        IrValue *pl=ir_sum_payload(f,full,b,0,0,lp);
        { IrValue *hs=ir_alloca(f,full,lp); ir_store(f,full,hs,pl); ir_consume(f,full,hs); }
        ir_set_br(full,j); ir_set_br(empty,j); ir_set_ret(j,NULL);
        lin_expect("payload released on its arm ⇒ clean", count(f,3)+count(f,16), 0); }

      // the arm binds it and drops it ⇒ E003 on the PAYLOAD (the leak the old rule missed)
      { IrFunc *f=ir_func_new(&A,nm("sumleak"),unit,IR_FUNC_PROC);
        IrBlock *e=f->entry, *full=ir_new_block(f), *empty=ir_new_block(f), *j=ir_new_block(f);
        IrValue *b0=ir_add_param(f,box,nm("b")); b0->owns=true;
        IrValue *hb; home_param(f,e,box,b0,&hb); IrValue *b=ir_load(f,e,hb,box);
        IrValue *tg=ir_sum_tag(f,e,b);
        ir_set_br_cond(e, ir_icmp(f,e,IR_CMP_EQ,tg,ir_const_int(f,e,0,i32)), full, empty);
        ir_sum_payload(f,full,b,0,0,lp);             // bound, never released
        ir_set_br(full,j); ir_set_br(empty,j); ir_set_ret(j,NULL);
        lin_expect("payload bound and dropped is E003", count(f,3), 1); }

      // never destructured at all ⇒ the SCRUTINEE leaks
      { IrFunc *f=ir_func_new(&A,nm("sumnever"),unit,IR_FUNC_PROC); IrBlock *e=f->entry;
        IrValue *b0=ir_add_param(f,box,nm("b")); b0->owns=true;
        IrValue *hb; home_param(f,e,box,b0,&hb);
        ir_set_ret(e,NULL);
        lin_expect("an undestructured owned sum leaks", count(f,3), 1); }

      // destructured TWICE ⇒ use-after-move: the second `case` reads a moved-from value
      { IrFunc *f=ir_func_new(&A,nm("sumtwice"),unit,IR_FUNC_PROC); IrBlock *e=f->entry;
        IrValue *b0=ir_add_param(f,box,nm("b")); b0->owns=true;
        IrValue *hb; home_param(f,e,box,b0,&hb);
        for (int k = 0; k < 2; k++) {
            IrValue *v=ir_load(f,e,hb,box); ir_sum_tag(f,e,v); IrValue *pl=ir_sum_payload(f,e,v,0,0,lp);
            IrValue *hs=ir_alloca(f,e,lp); ir_store(f,e,hs,pl); ir_consume(f,e,hs);
        }
        ir_set_ret(e,NULL);
        lin_expect("destructuring an owned sum twice is E001", count(f,1), 1); }

      // tested twice and never taken apart: a test takes nothing, so nothing is moved and the sum leaks
      { IrFunc *f=ir_func_new(&A,nm("sumtest"),unit,IR_FUNC_PROC); IrBlock *e=f->entry;
        IrValue *b0=ir_add_param(f,box,nm("b")); b0->owns=true;
        IrValue *hb; home_param(f,e,box,b0,&hb);
        ir_sum_tag(f,e,ir_load(f,e,hb,box)); ir_sum_tag(f,e,ir_load(f,e,hb,box));
        ir_set_ret(e,NULL);
        lin_expect("two tests of an owned sum move nothing", count(f,1), 0);
        lin_expect("an owned sum only tested leaks", count(f,3), 1); }
    }

    printf(failures? "LINEARITY: %d WRONG\n" : "LINEARITY: all expectations met\n", failures);
    return failures?1:0;
}
