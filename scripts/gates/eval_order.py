#!/usr/bin/env python3
# eval_order.py [--allow FILE] UNIT.c...: the places in UNIT (and all it includes from src/) whose meaning depends on the order in
# which the C compiler evaluates the arguments of a call, the operands of an operator, the two sides of an assignment or the
# elements of an initialiser. C leaves these orders open. gcc on x86-64 evaluates arguments from right to left, clang from left to right.
#
#     ir_store(c->f, c->cur, p, ir_lower_expr(c, e));       // the last argument may move c->cur on
#
# How: for every function, what it reads and what it writes (a field `Struct.field`, a file-scope or static variable, what a
# pointer parameter points to), by itself and through all it calls, to a fixed point. Then every such pair of neighbours: does one
# write what the other reads or writes? Statements, `&&`, `||`, `?:` and `,` have an order and are not asked.
#
# What it cannot see: two fields of one name in two objects of one type are one location (so it reports too much, and
# eval_order_allow.txt says why a report is harmless); a call through a function value does what any function
# with parameters of these types whose address is taken does; an extern function writes only what WRITES says; inline assembly is not read.
#
# Needs pycparser (Debian and Ubuntu: python3-pycparser) and cc.
import collections, os, re, subprocess, sys
try: from pycparser import c_parser, c_ast as A
except ImportError: sys.exit('eval_order.py: pycparser is not installed (apt-get install python3-pycparser)')
sys.setrecursionlimit(100000)
CC = os.environ.get('CC', 'cc')
DEFS = ['-D__attribute__(x)=', '-D__extension__=', '-D__inline=', '-D__restrict=', '-D__asm__(x)=', '-D__builtin_va_list=char*', '-D__int128=long', '-D__signed__=signed',
        '-D_Noreturn=', '-D__builtin_va_arg(a,b)=(*(b*)0)', '-D__builtin_offsetof(a,b)=0', '-D_Float128=double', '-D__float128=double', '-D__volatile__=', '-D__const=const',
        '-D_Static_assert(a,...)=', '-U_FORTIFY_SOURCE']
WRITES = {'memcpy', 'memset', 'memmove', 'snprintf', 'vsnprintf', 'sprintf', 'strcpy', 'strcat', 'strncpy', 'qsort', 'fread', 'fgets'}   # through the first argument
PRINTS = {'fprintf', 'printf', 'vfprintf', 'fputs', 'fputc', 'putchar', 'puts', 'fwrite'}
ENDS = {'exit', 'abort', '_exit'}
def overlap(a, b):                       # one names the other, or a part of it (`v:S` and `v:S.n`)
    return a == b or a.startswith(b + '.') or b.startswith(a + '.')
class Unit:
    def __init__(s, path):
        pre = subprocess.run([CC, '-E', '-std=c99', '-I', 'src'] + DEFS + [path], capture_output=True, text=True)
        if pre.returncode: sys.exit('eval_order.py: %s does not preprocess: %s' % (path, pre.stderr[:400]))
        t = re.sub(r"('(?:\\.|[^'\\])'|\b\w+)\s*\.\.\.\s*('(?:\\.|[^'\\])'|\b\w+)\s*:", r'\1:', pre.stdout)       # `case 'a' ... 'z':`
        t = re.sub(r"\b(case\s+(?:'(?:\\.|[^'\\])'|[^:?;'])+:|default\s*:)", r'\1;', t)                                       # `case K: Id n = ..`
        t = re.sub(r'\b(?:__)?typeof(?:__)?\s*\([^()]*\)', 'void*', t)
        s.structs, s.typedefs, s.gtypes, s.protos, s.F, s.names, s.reports = {}, {}, {}, {}, {}, {}, None
        ast = c_parser.CParser().parse(t, path); funcs = []
        for x in ast.ext:
            if isinstance(x, A.Typedef):
                b = x.type.type if isinstance(x.type, A.TypeDecl) else None
                if isinstance(b, (A.Struct, A.Union)) and not b.name: s.names[str(b.coord)] = x.name
                s.note(x.type); s.typedefs[x.name] = x.type
            elif isinstance(x, A.Decl):
                s.note(x.type)
                if isinstance(x.type, A.FuncDecl): s.protos.setdefault(x.name, x.type)
                elif x.name: s.gtypes[x.name] = x.type
            elif isinstance(x, A.FuncDef): s.protos[x.decl.name] = x.decl.type; funcs.append(x)
        for d in funcs: s.F[d.decl.name] = Fn(s, d)
        taken = set()
        for f in s.F.values(): taken |= f.taken
        for x in ast.ext:
            if isinstance(x, A.Decl) and x.init is not None: ids(x.init, taken)
        s.taken = collections.defaultdict(list)
        for n in taken:
            if n in s.F: s.taken[s.sig(s.protos[n])].append(n)
        while True:
            grew = False
            for f in s.F.values():
                b = Body(s, f)
                for e, new in zip(f.eff, (b.R, b.W)):
                    new = {x for x in new if not x.startswith('v:')}
                    if not new <= e: e |= new; grew = True
            if not grew: break
        s.reports = []
        for f in s.F.values(): Body(s, f)
    # ── types ──
    def key(s, t): return t.name or s.names.get(str(t.coord)) or 'anonymous@%s' % t.coord
    def note(s, t):
        while t is not None and not isinstance(t, (A.Struct, A.Union, A.Enum, A.IdentifierType)): t = getattr(t, 'type', None)
        if not isinstance(t, (A.Struct, A.Union)) or t.decls is None: return
        d = s.structs.setdefault(s.key(t), {})
        for m in t.decls:
            if not isinstance(m, A.Decl): continue
            s.note(m.type)
            if m.name is None: d.update(s.structs.get(s.base(m.type), {}))
            else: d[m.name] = m.type
    def strip(s, t):
        for _ in range(60):
            if isinstance(t, (A.TypeDecl, A.Typename)): t = t.type
            elif isinstance(t, A.IdentifierType) and len(t.names) == 1 and t.names[0] in s.typedefs: t = s.typedefs[t.names[0]]
            else: break
        return t
    def base(s, t):
        t = s.strip(t)
        return s.key(t) if isinstance(t, (A.Struct, A.Union)) else None
    def elem(s, t):
        t = s.strip(t)
        return t.type if isinstance(t, (A.PtrDecl, A.ArrayDecl)) else None
    def typ(s, f, e):
        if isinstance(e, A.ID): return f.types.get(e.name) or s.gtypes.get(e.name) or s.protos.get(e.name)
        if isinstance(e, A.StructRef):
            t = s.typ(f, e.name)
            if e.type == '->': t = s.elem(t)
            return s.structs.get(s.base(t), {}).get(e.field.name)
        if isinstance(e, A.ArrayRef): return s.elem(s.typ(f, e.name))
        if isinstance(e, A.UnaryOp):
            if e.op == '*': return s.elem(s.typ(f, e.expr))
            if e.op == '&': t = s.typ(f, e.expr); return A.PtrDecl([], t) if t is not None else None
            return None if e.op == 'sizeof' else s.typ(f, e.expr)
        if isinstance(e, A.Cast): return e.to_type
        if isinstance(e, A.CompoundLiteral): return e.type
        if isinstance(e, A.FuncCall): t = s.protos.get(e.name.name) if isinstance(e.name, A.ID) else None; return t.type if t is not None else None
        if isinstance(e, A.TernaryOp): return s.typ(f, e.iftrue) or s.typ(f, e.iffalse)
        if isinstance(e, A.BinaryOp): return s.typ(f, e.left) or s.typ(f, e.right)
        if isinstance(e, A.Assignment): return s.typ(f, e.lvalue)
        if isinstance(e, A.ExprList): return s.typ(f, e.exprs[-1])
        return None
    def isarr(s, f, e): return isinstance(s.strip(s.typ(f, e)), A.ArrayDecl) and not (isinstance(e, A.ID) and e.name in f.params)
    def sig(s, t):                                       # the parameters of a function (or of a pointer to one), coarsely
        t = s.strip(t)
        while isinstance(t, (A.PtrDecl, A.ArrayDecl)): t = s.strip(t.type)
        if not isinstance(t, A.FuncDecl): return None
        def kind(q):
            q = s.strip(q)
            if isinstance(q, (A.PtrDecl, A.ArrayDecl)): return '*' + (s.base(q.type) or '')
            return s.base(q) or 'number'
        k = [kind(q.type) for q in (t.args.params if t.args else []) if hasattr(q, 'type')]
        void = len(k) == 1 and isinstance(s.strip(t.args.params[0].type), A.IdentifierType) and s.strip(t.args.params[0].type).names == ['void']
        return () if void else tuple(k)
    # ── what an expression reads and writes ──
    def var(s, f, n):
        if n in f.statics: return 'static:%s.%s' % (f.name, n)
        if n in f.types: return 'v:' + n
        return 'global:' + n if n in s.gtypes else None
    def lval(s, f, e, R, W):                             # what e names; what finding it reads goes to R and W
        if isinstance(e, A.ID): l = s.var(f, e.name); return {l} if l else set()
        if isinstance(e, A.StructRef):
            t = s.typ(f, e.name)
            if e.type == '->':
                p = e.name
                if isinstance(p, A.UnaryOp) and p.op == '&': b = s.lval(f, p.expr, R, W)
                else: s.ev(f, p, R, W); b = set()
                t = s.elem(t)
            else: b = s.lval(f, e.name, R, W)
            if len(b) == 1 and next(iter(b)).startswith('v:'): return {next(iter(b)) + '.' + e.field.name}
            return {'%s.%s' % (s.base(t) or '?', e.field.name)}
        if isinstance(e, A.ArrayRef): s.ev(f, e.subscript, R, W); return s.deref(f, e.name, R, W)
        if isinstance(e, A.UnaryOp) and e.op == '*': return s.deref(f, e.expr, R, W)
        if isinstance(e, A.Cast): return s.lval(f, e.expr, R, W)
        s.ev(f, e, R, W); return set()
    def deref(s, f, p, R, W):                            # what *p names
        while isinstance(p, A.Cast): p = p.expr
        if isinstance(p, A.UnaryOp) and p.op == '&': return s.lval(f, p.expr, R, W)
        if isinstance(p, A.BinaryOp): s.ev(f, p.right, R, W); return s.deref(f, p.left, R, W)
        if isinstance(p, A.UnaryOp) and p.op in ('p++', 'p--', '++', '--'): s.ev(f, p, R, W); return s.deref(f, p.expr, set(), set())
        s.ev(f, p, R, W); a = s.isarr(f, p)
        if isinstance(p, A.ID):
            if p.name in f.params and p.name not in f.statics: return {'param:%d' % f.params.index(p.name)}
            l = s.var(f, p.name); return {l if a else l + '[]'} if l and (a or not l.startswith('v:')) else set()
        if isinstance(p, A.StructRef): return {x if a else x + '[]' for x in s.lval(f, p, set(), set())}
        return set()
    def callee(s, f, e, R, W):
        args = e.args.exprs if e.args else []
        if isinstance(e.name, A.ID) and e.name.name not in f.types:
            n = e.name.name
            if n in WRITES: W |= s.deref(f, args[0], set(), set()) if args else set(); return
            if n in PRINTS: W.add('output'); return
            fs = [n] if n in s.F else []
        else:
            s.ev(f, e.name, R, W); k = s.sig(s.typ(f, e.name))
            fs = s.taken.get(k, []) if k is not None else [n for q in s.taken for n in s.taken[q] if len(q) == len(args)]
        for n in fs:
            for S_, D in zip(s.F[n].eff, (R, W)):
                for l in S_:
                    if not l.startswith('param:'): D.add(l)
                    elif int(l[6:]) < len(args): D |= s.deref(f, args[int(l[6:])], set(), set())
    def ev(s, f, e, R, W):
        if e is None or isinstance(e, (A.Constant, A.Typename)): return
        if isinstance(e, (A.ID, A.StructRef, A.ArrayRef)):
            l = s.lval(f, e, R, W)
            if not s.isarr(f, e): R |= l                   # the name of an array is its address: nothing is read
            return
        if isinstance(e, A.UnaryOp):
            if e.op == 'sizeof': return
            if e.op == '&': s.lval(f, e.expr, R, W)
            elif e.op == '*': R |= s.deref(f, e.expr, R, W)
            elif e.op in ('p++', 'p--', '++', '--'): l = s.lval(f, e.expr, R, W); R |= l; W |= l
            else: s.ev(f, e.expr, R, W)
            return
        parts, own = [], set()
        def part(x, how=None): p = (set(), set()); parts.append(p); return (how or s.ev)(f, x, *p)
        if isinstance(e, A.Assignment):
            own = part(e.lvalue, s.lval); part(e.rvalue)
            if e.op != '=': parts[0][0].update(own)        # `x += f()`: x is read before or after f
        elif isinstance(e, A.BinaryOp):
            part(e.left); part(e.right)
            if e.op in ('&&', '||'): parts = [tuple(a | b for a, b in zip(*parts))]
        elif isinstance(e, A.FuncCall):
            for x in (e.args.exprs if e.args else []): part(x)
        elif isinstance(e, (A.InitList, A.CompoundLiteral)):
            for x in ((e if isinstance(e, A.InitList) else e.init).exprs or []): part(x.expr if isinstance(x, A.NamedInitializer) else x)
        else:
            for _, x in e.children(): s.ev(f, x, R, W)
            return
        if s.reports is not None:
            for i, a in enumerate(parts):
                for b in parts[i + 1:]:
                    c = {x for x in a[1] for y in b[0] | b[1] if overlap(x, y)} | {x for x in b[1] for y in a[0] if overlap(x, y)}
                    if c: s.reports.append((e.coord, f.name, c))
        for a in parts: R |= a[0]; W |= a[1]
        W |= {x for x in own if x}
        if isinstance(e, A.FuncCall): s.callee(f, e, R, W)
def ids(n, out):                                          # the names an expression mentions other than as the function it calls
    if n is None: return
    if isinstance(n, A.ID): out.add(n.name); return
    for k, x in n.children():
        if not (isinstance(n, A.FuncCall) and k == 'name' and isinstance(x, A.ID)) and not (isinstance(n, A.StructRef) and k == 'field'): ids(x, out)
class Fn:
    def __init__(s, u, d):
        s.name, s.d, s.types, s.params, s.statics, s.eff, s.taken = d.decl.name, d, {}, [], set(), (set(), set()), set()
        for p in (d.decl.type.args.params if d.decl.type.args else []):
            if isinstance(p, A.Decl) and p.name: s.params.append(p.name); s.types[p.name] = p.type
        s.decls(u, d.body); ids(d.body, s.taken); s.taken -= set(s.types)
    def decls(s, u, n):
        if isinstance(n, A.Decl):
            u.note(n.type)
            if n.name and not isinstance(n.type, A.FuncDecl):
                s.types[n.name] = n.type
                if 'static' in (n.storage or []): s.statics.add(n.name)
        for _, x in n.children(): s.decls(u, x)
STMT = (A.Compound, A.If, A.For, A.While, A.DoWhile, A.Switch, A.Case, A.Default, A.Return, A.Label, A.DeclList, A.Break, A.Continue, A.Goto, A.EmptyStatement)
class Body:
    def __init__(s, u, f): s.u, s.f, s.R, s.W = u, f, set(), set(); s.go(f.d.body)
    def go(s, n):
        if n is None: return
        if isinstance(n, A.Decl):
            if n.init is not None: s.u.ev(s.f, n.init, s.R, s.W)
        elif isinstance(n, A.Compound):
            its = n.block_items or []                      # what is printed right before exit() is no part of an order: nothing follows it
            last = any(isinstance(x, A.FuncCall) and isinstance(x.name, A.ID) and x.name.name in ENDS for x in its)
            for x in its:
                if not (last and isinstance(x, A.FuncCall) and isinstance(x.name, A.ID) and x.name.name in PRINTS): s.go(x)
        elif isinstance(n, STMT):
            for _, x in n.children(): s.go(x)
        else: s.u.ev(s.f, n, s.R, s.W)
allow = []; args = sys.argv[1:]
if args[:1] == ['--allow']:
    for i, l in enumerate(open(args[1], encoding='utf-8'), 1):
        w = l.split('#')[0].split()
        if not w: continue
        if len(w) < 2 or '#' not in l or not l.split('#', 1)[1].strip(): sys.exit('%s:%d: FUNCTION LOCATION... # REASON' % (args[1], i))
        allow.append([w[0], w[1:], i, 0])
    name = args[1]; args = args[2:]
nf = 0; bad = {}; ok = 0
for unit in args:
    u = Unit(unit); nf += len(u.F)
    for co, fn, c in u.reports:
        left = set()
        for x in c:
            hit = [a for a in allow if a[0] in ('*', fn) and any(x == p or (p.endswith('*') and x.startswith(p[:-1])) for p in a[1])]
            for a in hit: a[3] += 1
            if not hit: left.add(x)
        if left: bad.setdefault((os.path.normpath(co.file), co.line, fn), set()).update(left)
        else: ok += 1
for (p, l, fn), c in sorted(bad.items()):
    print('  %s:%d %s: %s' % (p, l, fn, ' '.join(sorted(c)[:6]) + (' and %d more' % (len(c) - 6) if len(c) > 6 else '')))
stale = [a for a in allow if not a[3]]
for a in stale: print('  %s:%d: nothing needs this line any more: %s %s' % (name, a[2], a[0], ' '.join(a[1])))
print('eval_order: %d functions, %d places depend on the order, %d explained, %d stale explanations' % (nf, len(bad), ok, len(stale)))
sys.exit(1 if bad or stale else 0)
