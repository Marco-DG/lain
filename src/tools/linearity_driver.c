// src/analysis/linearity_driver.c — Phase 3.2 differential harness for the IR linearity
// pass. Prints E001/E002 findings per function; exit 1 if any (i.e. the new engine would
// REJECT), 0 if clean (ACCEPT). Compare accept/reject to the old engine over the ownership
// corpus:  pass-tests must stay clean (no false positive); move-error fail-tests must fire.
//
//   gcc -std=c99 -o /tmp/lindrv src/analysis/linearity_driver.c -I src
//   /tmp/lindrv tests/ownership/use_after_move_fail.ln
#include "utils/common/def.h"
#include "utils/arena.h"
#include "utils/file.h"
#include "utils/common/system.h"
#include "utils/panic.h"
#include <unistd.h>
#include "frontends/lain/lexer.h"
#include "frontends/lain/parser.h"
#include "frontends/lain/ast.h"
#include "frontends/lain/module.h"
#include "target.h"
#include "frontends/lain/sema.h"
#include "frontends/lain/lower.h"
#include "analysis/linearity.h"
#include "analysis/borrow.h"
#include "analysis/definite_init.h"
#include "tools/drv_lower.h"   // static evaluation first, as main.c

static char *drv_modname(Arena *a, const char *path) {
    const char *p = path;
    while ((p[0]=='.' && (p[1]=='/'||p[1]=='\\')) || p[0]=='/' || p[0]=='\\')
        p += (p[0]=='/'||p[0]=='\\') ? 1 : 2;
    size_t n = strlen(p), end = (n>3 && strcmp(p+n-3,".ln")==0) ? n-3 : n;
    char *t = arena_push_many(a, char, end+1); memcpy(t,p,end); t[end]='\0'; return t;
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr,"usage: %s <file.ln> [--quiet] [--reject]\n",argv[0]); return 2; }
    bool quiet=false, reject=false;
    for (int i=2;i<argc;i++){ if(!strcmp(argv[i],"--quiet")) quiet=true; else if(!strcmp(argv[i],"--reject")) reject=true; }
    // --reject: stand the LEGACY ownership checks down so sema completes on a program it
    // would exit() on, letting us measure whether the NEW passes catch the same violation.
    /* --reject once stood the legacy ownership checks down so sema would complete on a program it
       exited on, letting the NEW passes be measured against the same program. The legacy ownership
       checks are deleted, so the option is a no-op and the new passes always run. */
    (void)reject;
    Arena aa=arena_new(memory_alloc,MEMORY_PAGE_MINIMUM_SIZE*4096);
    Arena sa=arena_new(memory_alloc,MEMORY_PAGE_MINIMUM_SIZE*4096);
    Arena ia=arena_new(memory_alloc,MEMORY_PAGE_MINIMUM_SIZE*4096);
    target_init_for(NULL);
    const char *path=argv[1]; const char *slash=NULL;
    for (const char *q=path;*q;q++) if (*q=='/'||*q=='\\') slash=q;
    if (slash && path[0]=='/'){ char dir[4096]; size_t dl=(size_t)(slash-path);
        if (dl<sizeof dir){ memcpy(dir,path,dl); dir[dl]='\0'; if(chdir(dir)!=0){} path=slash+1; } }
    char *mod=drv_modname(&aa,path);
    DeclList *program=load_module(&aa,mod);
    if (!program){ fprintf(stderr,"load failed: %s\n",mod); return 2; }
    sema_resolve_module(program, mod, &sa);

    IrFunc *m = drv_lower_module(program, path, &ia);
    lin_mod = m;   // callee lookup: which arguments a call takes OWNERSHIP of
    int total=0;
    for (IrFunc *f=m; f; f=f->next) {
        if (f->is_extern || f->incomplete) continue;   // can't judge an unfaithful lowering
        Lin *L = lin_analyze(f);
        for (int i=0;i<L->nfinds;i++) { total++;
            const char *tag = L->finds[i].code==1?"E001 use-after-move"
                            : L->finds[i].code==2?"E002 double-move"
                            : L->finds[i].code==16?"E016 inconsistent":"E003 leak";
            const char *msg = L->finds[i].code==1?"use of moved value"
                            : L->finds[i].code==2?"moved twice"
                            : L->finds[i].code==16?"consumed on some paths but not others"
                            : "linear value not consumed";
            fprintf(stderr,"[%s] %.*s:%lld:%lld: %s (slot %%%d)\n", tag,
                f->name?(int)f->name->length:1, f->name?f->name->name:"?",
                (long long)L->finds[i].line, (long long)L->finds[i].col, msg, L->finds[i].slot);
        }
        lin_free(L);
        di_mod = m;               // the shared-borrow read rule needs callee signatures
        Di *D = di_analyze(f);
        for (int i=0;i<D->nfinds;i++) { total++;
            fprintf(stderr,"[%s] %.*s: %s\n", D->finds[i].code==5?"E005 uninitialized":D->finds[i].code==100?"E100 limit":"E019 partial-init",
                f->name?(int)f->name->length:1, f->name?f->name->name:"?",
                D->finds[i].code==5?"read of an uninitialised place":D->finds[i].code==100?"a store nested past the place walk":"read of a partially-initialised aggregate");
        }
        di_free(D);
        Borrow *B = borrow_analyze_mod(f, m);
        for (int i=0;i<B->nfinds;i++) { total++;
            fprintf(stderr,"[%s] %.*s: %s\n",
                B->finds[i].code==10?"E010 dangling":"E004 borrow-conflict",
                f->name?(int)f->name->length:1, f->name?f->name->name:"?",
                B->finds[i].code==10?"returns a reference into a local"
                                    :"conflicting borrows of the same place at one call");
        }
        borrow_free(B);
    }
    if (!quiet) fprintf(stdout,"linearity: %d finding(s) %s\n", total, total?"(REJECT)":"(accept)");
    return total ? 1 : 0;
}
