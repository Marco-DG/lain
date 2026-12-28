#!/usr/bin/env bash
# Every way out of a function owes what a `return` owes (er1). Each exit below is written against each promise of
# the function: once broken, which must be refused with the promise's code, and once kept, which must be accepted.
# `else return X` and a `try` that propagates once owed neither the result's refinement nor the `ensures`.
# A NEW WAY TO LEAVE A FUNCTION IS A NEW LINE IN `EXITS`.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
D="$(mktemp -d)"; trap 'rm -rf "$D"' EXIT
python3 - "$ROOT/lain" "$D" <<'PY'
import sys, subprocess, re, concurrent.futures as F
LAIN, D = sys.argv[1:3]
PRE = '''extern func malloc(n usize) mov *void effects alloc
extern func free(p mov *void) effects alloc
type C { n i32 }
type Ev { n i32 <= m, m i32 }
type S { SA { v i32 }
    SB }
type Big = i32 >= 10
func no() i32 | Err(code i32) { return Err(1) }
func drop(p mov *void) effects alloc { free(mov p) }
func big() i32 { return 2147483647 }
func sm() S { return S.SB }
func one(x i32) i32 { return x }
func dummy() { }
'''
# promise: (parameters, arguments, result, ensures, before the exit when broken, when kept, X broken, X kept, the state's?, code)
OWED = {
 'bound':     ('n i32', '2', 'i32 >= 10', '', '', '', '3', '30', False, 'E086'),
 'by_length': ('a u8[], n usize', 'b, 9', 'usize <= a.len', '', '', '', 'n', '0', False, 'E086'),
 'equal':     ('n i32', '2', 'i32 == 5', '', '', '', '4', '5', False, 'E086'),
 'not_equal': ('n i32', '2', 'i32 != 0', '', '', '', '0', '5', False, 'E086'),
 'type':      ('n i32', '2', 'i32', '', '', '', '2.5', '30', False, 'E012'),
 'fit':       ('n i32', '300', 'u8', '', '', '', 'n', '30', False, 'E086'),
 'consumed':  ('n i32', '2', 'i32', '', '', '', 'no()', '30', False, 'E063'),
 'view':      ('n i32', '2', 'u8[]', '', '    q u8[2] = [1, 2]\n', '', 'q[0..1]', '"ab"', False, 'E010'),
 'ensures':   ('c var C', 'var c', 'i32', 'c.n >= 10', '    c.n = 3\n', '    c.n = 13\n', '5', '5', True, 'E144'),
 'old':       ('c var C', 'var c', 'i32', 'c.n == old c.n', '    n0 = c.n\n    c.n = 3\n', '    n0 = c.n\n    c.n = n0\n', '5', '5', True, 'E144'),
 'owner':     ('p mov *void', 'mov malloc(4)', 'i32', '', '', '    drop(mov p)\n', '5', '5', True, 'E003'),
 'own_local': ('n i32', '4', 'i32', '', '    p = malloc(4)\n', '    p = malloc(4)\n    defer drop(mov p)\n', '5', '5', True, 'E003'),
 'invariant': ('e var Ev', 'var ev', 'i32', '', '    e.n = 900\n', '    e.n = e.m\n', '5', '5', True, 'E121'),
}
# exit: its statements; {R} is `return X`, {F} what follows it (which keeps every promise)
EXITS = {
 'return':        '    {R}\n',
 'if':            '    if big() > 3 { {R} }\n{F}',
 'case':          '    case big() {\n        3: {R}\n        else: {R}\n    }\n',
 'case_sum':      '    case sm() {\n        SA(v): {R}\n        SB: {R}\n    }\n',
 'unsafe':        '    unsafe { {R} }\n',
 'generic':       '    {R}\n',
 'sum':           '    {R}\n',
 'union':         '    {R}\n',
 'else':          '    z = no() else {R}\n{F}',
 'else_op':       '    z = big() +? 1 else {R}\n{F}',
 'else_cast':     '    z = big() as? u8 else {R}\n{F}',
 'else_unsafe':   '    unsafe { z = no() else {R} }\n{F}',
 'else_loop':     '    for i in 0..3 { z = no() else {R} }\n{F}',
 'else_argument': '    z = one(no() else {R})\n{F}',
 'else_arm':      '    z = case big() { 3: 1, else: (no() else {R}) }\n{F}',
 'else_index':    '    t i32[4] = [1, 2, 3, 4]\n    z = t[(no() else {R}) & 3]\n{F}',
 'else_if':       '    if (no() else {R}) > 3 { dummy() }\n{F}',
 'else_assign':   '    var w = no() else {R}\n    w = 3\n    w = no() else {R}\n{F}',
 'else_generic':  '    z = no() else {R}\n{F}',
 'else_sum':      '    z = no() else {R}\n{F}',
 'else_union':    '    z = no() else {R}\n{F}',
 'try':           '    z = try no()\n{F}',
 'try_wider':     '    z = try no()\n{F}',
 'try_argument':  '    z = one(try no())\n{F}',
 'try_generic':   '    z = try no()\n{F}',
 'end':           '',
 'defer':         '    defer {R}\n{F}',               # no way out: E138, whatever is promised
 'defer_else':    '    defer one(no() else {R})\n{F}',
}
def program(o, e, broken):
    par, arg, rt, ens, before, kept, xb, xk, state, code = OWED[o]
    if not state and (e.startswith('try') or e in ('end', 'sum', 'else_sum')): return None
    x = xb if broken else xk; setup = before if broken else kept; tail = xk
    if e.endswith('sum') and e != 'case_sum': rt = 'S'; x = tail = 'S.SB'
    if e.endswith('union'):
        if o in ('by_length', 'equal', 'not_equal', 'consumed', 'view'): return None      # not a union's payload
        if o == 'fit':
            setup += '    u u8 = 30\n'; tail = 'u'
            if broken: code = 'E012'
            else: x = 'u'
        rt = ('Big' if o == 'bound' else rt) + ' | Err(code i32)'
    if e.startswith('try'): rt += ' | Two | Err(code i32)' if e == 'try_wider' else ' | Err(code i32)'
    if e == 'end': rt = ''
    after = '    return %s\n' % tail
    if broken: after = {'owner': '    drop(mov p)\n', 'own_local': '    drop(mov p)\n', 'ensures': '    c.n = 13\n', 'old': '    c.n = n0\n'}.get(o, '') + after
    if e.startswith('defer'): code = 'E138'
    gen = e.endswith('generic')
    s = PRE + 'func g(%s%s) %s%s' % ('T type, ' if gen else '', par, rt, ' effects alloc' if o in ('owner', 'own_local') else '')
    s += ('\n    ensures %s\n{\n' % ens if ens else ' {\n') + setup + EXITS[e].replace('{R}', 'return ' + x).replace('{F}', after) + '}\n'
    s += 'func main() i32 effects alloc {\n    var c = C(13)\n    var ev = Ev(1, 5)\n    b u8[2] = [1, 2]\n'
    s += '    %sg(%s%s)%s\n    return 7\n}\n' % ('k = ' if rt else '', 'i32, ' if gen else '', arg, ' else ' + xk if ' | ' in rt else '')
    return s, code
def run(job):
    o, e, broken = job; p = program(*job)
    if not p: return None
    f = '%s/%s_%s_%d' % (D, o, e, broken)
    open(f + '.ln', 'w').write(p[0])
    r = subprocess.run([LAIN, f + '.ln', '-o', f + '.c'], capture_output=True, text=True, timeout=300)
    got = re.findall(r'^\[(E\d+)\]', r.stdout + r.stderr, re.M)
    if e.startswith('defer') or broken:
        return r.returncode == 1 and (p[1] in got or e.startswith('defer') and got != []), 'must be refused with ' + p[1], r.returncode, got
    return r.returncode == 0, 'keeps the promise and must be accepted', r.returncode, got
jobs = [(o, e, b) for e in EXITS for o in OWED for b in (True, False)]
with F.ThreadPoolExecutor(2) as ex: out = list(ex.map(run, jobs))
bad = [(j, r) for j, r in zip(jobs, out) if r and not r[0]]
for (o, e, b), r in bad: print('exit `%s`, promise `%s`, %s: %s (exit %d, %s)' % (e, o, 'broken' if b else 'kept', r[1], r[2], ', '.join(r[3]) or 'no error'))
n = sum(r is not None for r in out)
if n < 500: print('only %d programs were built' % n); bad = True
sys.exit(1 if bad else 0)
PY
