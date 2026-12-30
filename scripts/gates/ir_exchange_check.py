#!/usr/bin/env python3
# ir_exchange_check.py FILE...: reads files written by `lain --emit-ir` and checks them against the
# grammar in src/ir/exchange.h (ix1). Exit 0 when every file reads, 1 with `file:line: why` for
# each one that does not.
#
# It is the grammar made executable, and the first reader of the format that is not the C that
# writes it: every line must parse; every type, value and block a line names must be defined (a
# type anywhere in the table, a value by a parameter or an instruction of the same function, a
# block in the same function); ids must be unique and below the counts the `func` line states;
# the file must end with `end-module`. A writer that leaves a field out, or names a type it never
# defines, fails here before a second implementation trips over it.
import re, sys

TOK = re.compile(r'"(?:[^"\\]|\\.)*"|[()]|[^\s()]+')
KINDS = {'int', 'bool', 'float', 'ptr', 'slice', 'array', 'struct', 'sum', 'func', 'vector', 'unit', 'never', 'zint'}
EFFS = {'write', 'diverge', 'raises', 'io', 'alloc'}
OPS = {'const', 'cast', 'add', 'sub', 'mul', 'sdiv', 'udiv', 'srem', 'urem', 'neg', 'and', 'or', 'xor', 'shl',
       'lshr', 'ashr', 'bnot', 'ctz', 'clz', 'popcount', 'sizeof', 'alignof', 'icmp', 'alloca', 'load', 'store',
       'vec_movemask', 'vec_shuffle', 'field_ptr', 'elem_ptr', 'slice_len', 'slice_data', 'make_slice', 'seq_eq',
       'subslice', 'array_new', 'str_const', 'struct_new', 'sum_new', 'sum_tag', 'sum_payload', 'func_ref', 'call',
       'shape', 'init', 'borrow', 'borrow_end', 'opaque', 'assume', 'assert', 'consume', 'qvar', 'forall', 'phi'}
CMPS = {'eq', 'ne', 'slt', 'sle', 'sgt', 'sge', 'ult', 'ule', 'ugt', 'uge'}
CASTS = {'zext', 'sext', 'trunc', 'itof', 'ftoi', 'bitcast', 'ptr', 'exact'}
WRAPS = {'modular', 'saturate', 'exact'}

class Bad(Exception): pass

def is_str(t): return len(t) >= 2 and t[0] == '"' and t[-1] == '"'
def unstr(t):
    if not is_str(t): raise Bad('a string expected, got %r' % t)
    s = t[1:-1]
    if re.search(r'\\(?!["\\]|x[0-9A-F]{2})', s): raise Bad('a bad escape in %s' % t)
    return s
def num(t):
    if not re.fullmatch(r'-?\d+', t): raise Bad('a number expected, got %r' % t)
    return int(t)
def ref(t, p):
    if not re.fullmatch(p + r'(\d+)', t): raise Bad('%s<n> expected, got %r' % (p, t))
    return int(t[len(p):])
def row(t):
    if t == '-': return
    for e in t.split(','):
        if e not in EFFS: raise Bad('an effect expected, got %r' % e)
def modes(t):                              # a function type's parameter modes (fm1)
    if t == '-': return
    for m in t.split(','):
        if m not in ('mov', 'shared', 'var'): raise Bad('a parameter mode expected, got %r' % m)

def check(path):
    lines = open(path, encoding='utf-8', errors='strict').read().split('\n')
    errs = []
    if not lines or lines[0] != 'lain-ir 1': return ['%s:1: not `lain-ir 1`' % path]
    i = 1; ntypes = 0; type_refs = []      # (line, k): checked once the table is read
    func = None; nfuncs = 0; ended = False
    def fail(n, why): errs.append('%s:%d: %s' % (path, n, why))
    def end_func(n):
        if not func: return
        for (ln, v) in func['uses']:
            if v not in func['defs']: fail(ln, 'v%d is used and never defined in %s' % (v, func['name']))
        for (ln, b) in func['targets']:
            if b not in func['blocks']: fail(ln, 'b%d is named and never defined in %s' % (b, func['name']))
    while i < len(lines):
        n = i + 1; line = lines[i]; i += 1
        if line == '' and i == len(lines): break
        try:
            if ended: raise Bad('text after end-module')
            t = TOK.findall(line)
            if not t: raise Bad('an empty line')
            if line.startswith('type '):
                if func or nfuncs: raise Bad('a type after the first function')
                k = ref(t[1], 't')
                if k != ntypes: raise Bad('t%d out of order (t%d expected)' % (k, ntypes))
                if t[2] not in KINDS: raise Bad('an unknown kind %r' % t[2])
                j = 3
                while j < len(t):
                    a = t[j]; j += 1
                    if a in ('signed', 'mut', 'raw', 'volatile', 'borrowed', 'linear', 'sentinel', 'packed', 'ordered', 'niche'): continue
                    if a in ('bits', 'fbits', 'len', 'ne', 'backing'): num(t[j]); j += 1; continue
                    if a == 'refine': num(t[j]); num(t[j + 1]); j += 2; continue
                    if a == 'elem': type_refs.append((n, ref(t[j], 't'))); j += 1; continue
                    if a == 'row': row(t[j]); j += 1; continue
                    if a == 'modes': modes(t[j]); j += 1; continue
                    if a == 'name': unstr(t[j]); j += 1; continue
                    if a == 'fields':
                        m = num(t[j]); j += 1
                        for _ in range(m):
                            if t[j] != '-': unstr(t[j])
                            if t[j + 1] != '-': type_refs.append((n, ref(t[j + 1], 't')))
                            j += 2
                        continue
                    raise Bad('an unknown type attribute %r' % a)
                ntypes += 1
            elif line.startswith('data '):
                if func or nfuncs: raise Bad('data after the first function')
                unstr(t[1]); type_refs.append((n, ref(t[2], 't')))
                if t[3] != 'lo' or t[5] != 'hi' or t[7] != 'vals': raise Bad('lo, hi, vals expected')
                num(t[4]); num(t[6]); m = num(t[8])
                if len(t) != 9 + m: raise Bad('%d values announced, %d given' % (m, len(t) - 9))
                for x in t[9:]: num(x)
            elif line.startswith('func '):
                if func: raise Bad('a function inside a function')
                func = {'name': unstr(t[1]), 'defs': set(), 'uses': [], 'blocks': set(), 'targets': [], 'values': None, 'nblocks': None, 'cur': None}
                nfuncs += 1; j = 2
                while j < len(t):
                    a = t[j]; j += 1
                    if a in ('pure', 'proc', 'extern', 'variadic', 'noreturn', 'cold', 'hot', 'allocator'): continue
                    if a in ('volatile', 'retborrow'): num(t[j]); j += 1; continue
                    if a == 'declared-row': row(t[j]); j += 1; continue
                    if a == 'ret':
                        if t[j] != '-': type_refs.append((n, ref(t[j], 't')))
                        j += 1; continue
                    if a == 'values': func['values'] = num(t[j]); j += 1; continue
                    if a == 'blocks': func['nblocks'] = num(t[j]); j += 1; continue
                    if a == 'entry': func['targets'].append((n, ref(t[j], 'b'))); j += 1; continue
                    if a == 'incomplete':
                        if t[j] != '-': unstr(t[j])
                        j += 1; continue
                    raise Bad('an unknown function attribute %r' % a)
                if func['values'] is None or func['nblocks'] is None: raise Bad('no `values` or `blocks` count')
            elif line == 'end':
                if not func: raise Bad('`end` outside a function')
                end_func(n); func = None
            elif line == 'end-module':
                if func: raise Bad('end-module inside a function')
                ended = True
            elif line.startswith('  param '):
                if not func or func['cur'] is not None: raise Bad('a parameter outside a function head')
                j = val(t, 1, func, n, type_refs)
                if t[j:] not in ([], ['var']): raise Bad('trailing %r' % t[j:])
            elif line.startswith('  block '):
                if not func: raise Bad('a block outside a function')
                b = ref(t[1], 'b')
                if b in func['blocks'] or b >= func['nblocks']: raise Bad('b%d repeated or past `blocks %d`' % (b, func['nblocks']))
                func['blocks'].add(b); func['cur'] = b
            elif line.startswith('    term '):
                if not func or func['cur'] is None: raise Bad('a terminator outside a block')
                k = t[1]; j = 2
                if k == 'br': func['targets'].append((n, ref(t[2], 'b'))); j = 3
                elif k == 'br_cond':
                    func['uses'].append((n, ref(t[2], 'v'))); func['targets'] += [(n, ref(t[3], 'b')), (n, ref(t[4], 'b'))]; j = 5
                elif k == 'ret':
                    if t[2] != '-': func['uses'].append((n, ref(t[2], 'v')))
                    j = 3
                elif k == 'unreachable': j = 2
                elif k == 'switch':
                    func['uses'].append((n, ref(t[2], 'v'))); func['targets'].append((n, ref(t[3], 'b'))); j = 4
                    while j < len(t) and not t[j].startswith('@') and t[j] not in ('unchecked', 'hint'):
                        num(t[j]); func['targets'].append((n, ref(t[j + 1], 'b'))); j += 2
                else: raise Bad('an unknown terminator %r' % k)
                while j < len(t) and not t[j].startswith('@'):
                    if t[j] == 'unchecked': j += 1
                    elif t[j] == 'hint': num(t[j + 1]); j += 2
                    else: raise Bad('an unknown terminator attribute %r' % t[j])
                loc(t, j)
                func['cur'] = None
            elif line.startswith('    '):
                if not func or func['cur'] is None: raise Bad('an instruction outside a block')
                j = 0
                if '=' in t and t.index('=') < t.index('('):
                    j = val(t, 0, func, n, type_refs)
                    if t[j] != '=': raise Bad('`=` expected after the result')
                    j += 1
                op = t[j]; j += 1
                if op not in OPS: raise Bad('an unknown op %r' % op)
                if t[j] != '(': raise Bad('`(` expected')
                j += 1
                while t[j] != ')':
                    if t[j] != '-': func['uses'].append((n, ref(t[j], 'v')))
                    j += 1
                j += 1
                while j < len(t) and not t[j].startswith('@'):
                    a = t[j]; j += 1
                    if a in ('unchecked', 'measure', 'in-unsafe', 'ghost', 'source-as'): continue
                    if a in ('imm', 'field', 'width', 'waived', 'seal', 'ro', 'len', 'variant', 'pfield'): num(t[j]); j += 1; continue
                    if a == 'fimm':
                        if not re.fullmatch(r'-?(0x[0-9a-f.]+p[-+]\d+|0x0p\+0|inf|nan)', t[j]): raise Bad('a hex float expected, got %r' % t[j])
                        j += 1; continue
                    if a == 'cmp':
                        if t[j] not in CMPS: raise Bad('an unknown comparison %r' % t[j])
                        j += 1; continue
                    if a == 'cast':
                        if t[j] not in CASTS: raise Bad('an unknown cast %r' % t[j])
                        j += 1; continue
                    if a == 'wrap':
                        if t[j] not in WRAPS: raise Bad('an unknown wrap mode %r' % t[j])
                        j += 1; continue
                    if a == 'ty':
                        if t[j] != '-': type_refs.append((n, ref(t[j], 't')))
                        j += 1; continue
                    if a in ('callee', 'why', 'data'):
                        if t[j] != '-': unstr(t[j])
                        j += 1; continue
                    if a == 'str': unstr(t[j]); j += 1; continue
                    if a == 'writes':
                        if t[j] not in ('0', '1'): raise Bad('writes 0 or 1')
                        j += 1; continue
                    if a == 'phi':
                        while j < len(t) and t[j].startswith('v'):
                            func['uses'].append((n, ref(t[j], 'v'))); func['targets'].append((n, ref(t[j + 1], 'b'))); j += 2
                        continue
                    raise Bad('an unknown instruction attribute %r' % a)
                loc(t, j)
            else:
                raise Bad('a line of no known kind')
        except (Bad, IndexError) as e:
            fail(n, str(e) if isinstance(e, Bad) else 'the line ends early')
    if func: fail(len(lines), 'the file ends inside a function')
    if not ended: fail(len(lines), 'no end-module')
    for (ln, k) in type_refs:
        if k >= ntypes: fail(ln, 't%d is named and never defined' % k)
    return errs, ntypes, nfuncs

def val(t, j, func, n, type_refs):
    v = ref(t[j], 'v')
    if v in func['defs'] or v >= func['values']: raise Bad('v%d defined twice or past `values %d`' % (v, func['values']))
    func['defs'].add(v)
    if t[j + 1] != '-': type_refs.append((n, ref(t[j + 1], 't')))
    j += 2
    while j < len(t) and t[j] in ('owns', 'ghost', 'name'):
        if t[j] == 'name': unstr(t[j + 1]); j += 2
        else: j += 1
    return j

def loc(t, j):
    if j != len(t) - 1 or not re.fullmatch(r'@-?\d+:-?\d+', t[j]): raise Bad('`@line:col` expected last, got %r' % t[j:])

if __name__ == '__main__':
    bad = 0; nt = nf = 0
    for p in sys.argv[1:]:
        r = check(p)
        if isinstance(r, list): errs = r
        else: errs, a, b = r; nt += a; nf += b
        for e in errs[:20]: print('  ' + e)
        if len(errs) > 20: print('  (20 of %d errors in %s shown)' % (len(errs), p))
        bad += bool(errs)
    print('ir_exchange_check: %d files, %d types, %d functions, %d files with errors' % (len(sys.argv) - 1, nt, nf, bad))
    sys.exit(1 if bad or len(sys.argv) < 2 else 0)
