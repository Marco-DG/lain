#!/usr/bin/env python3
"""linear_twins.py: N7, metamorphic twins of the ownership tests (local -> parameter).

    python3 scripts/gates/linear_twins.py [--keep DIR] [TEST...]

Holes 16-18 (local/research/suites/SCOREBOARD.md) were refused on a LOCAL resource and accepted
on a pointer or sum PARAMETER, or the other way round: lowering gives a pointer or sum parameter
no home slot, and a `case` on a local scrutinee did not track its payload. Of 837 _fail tests,
one had a `mov` pointer parameter. This instrument takes the corpus's own ownership tests and
moves their resource to where the tests are thin, so every rule the corpus pins on a local is
also pinned on a parameter:

    param    at the top-level declaration of a linear local `r` (a `mov *T`, or a struct or sum
             with a `mov` field), the rest of the function moves into a helper taking `mov r T`;
             the function ends by calling it
    generic  the same helper, generic: `func h(T_ type, mov r T_)`, called with the type
             (a pointer type cannot be a type argument, E124: those are skipped)
    rebind   the helper takes `mov tw_r T` and moves it into a local `var r = mov tw_r` first
             (hole 17's path for a pointer or sum parameter; the only twin when the moved code
             writes r, since a `mov` parameter is immutable)
    direct   `var s = EXPR` then `case s {` becomes `case EXPR {` (s used nowhere else)
    rebound  `case EXPR {` (a call or a constructor) becomes `var tw_s = EXPR` then `case tw_s {`
    rebind-case  `case s {` on a linear sum (a `mov` parameter or a local) becomes
             `var tw_s = mov s` then `case tw_s {` (hole 16: a local scrutinee)

THE ORACLE. A twin of a _fail test must be refused with the original's expected codes (its
`// EXPECT:` lines). ACCEPTED is the finding (a rule that holds on a local and not on a
parameter); refused WITHOUT the expected code is listed for triage (OTHER). A twin of a _pass
test must compile, and its compiled program must print and exit as the original's does.

A twin that cannot be built (the moved code uses another local, the type cannot be inferred,
a pointer type argument) is SKIPPED and counted. THE FLOOR: of the tests with a linear local,
at least LINEAR_TWINS_FLOOR percent (default 50) must give a parameter twin (param, generic or
rebind), or the run fails: a generator that builds nothing judges nothing.

THE KERNEL LEG: see KERNEL_FLAG below (reported, never failing).

EXPECTED FAILURES. scripts/gates/linear_twins_expected.txt lists `TEST KIND/RESOURCE HOLE` for
twins that are findings already known and owned by a fix (holes 16-18: Soundness's lm2, lm5). They are
reported as KNOWN and do not fail the run; when a fix lands they turn SAME, and a listed twin
that is no longer a finding fails the run (STALE), so the list only shrinks.
"""
import os
import re
import subprocess
import sys

DIRS = ['ownership', 'linear', 'memory', 'borrow', 'match', 'generics']
LAIN = os.environ.get('LAIN', './lain')
FLOOR = int(os.environ.get('LINEAR_TWINS_FLOOR', '50'))
IND = '    '


def blocks(text):
    """Top-level declarations: (kind, name, first line, last line) for `func` and `type`."""
    lines = text.split('\n')
    out = []
    i = 0
    while i < len(lines):
        m = re.match(r'^(func|type)\s+([A-Za-z_][A-Za-z0-9_]*)', lines[i])
        if m and lines[i].rstrip().endswith('{') and not lines[i].rstrip().endswith('}'):
            j = i + 1
            while j < len(lines) and not lines[j].startswith('}'):
                j += 1
            out.append((m.group(1), m.group(2), i, j))
            i = j + 1
            continue
        if m:
            out.append((m.group(1), m.group(2), i, i))
        i += 1
    return lines, out


def linear_types(lines, decls):
    """Type names with a `mov` field in their body (struct fields or variant payloads)."""
    lin = set()
    for kind, name, a, b in decls:
        if kind != 'type':
            continue
        body = ' '.join(lines[a:b + 1])
        if re.search(r'\bmov\b', body):
            lin.add(name)
    # a type holding a linear type by value is linear too (one level is enough for the corpus)
    for kind, name, a, b in decls:
        if kind == 'type' and name not in lin:
            body = ' '.join(lines[a + 1:b + 1])
            if any(re.search(r'\b%s\b' % t, body) for t in lin):
                lin.add(name)
    return lin


def func_sigs(lines):
    """name -> (params text, return type text, effects text) for every `func` and `extern func`."""
    sigs = {}
    for ln in lines:
        m = re.match(r'^(?:extern\s+)?func\s+([A-Za-z_][A-Za-z0-9_]*)\((.*)\)\s*([^{]*?)\s*\{?\s*$', ln)
        if not m:
            continue
        rest = m.group(3)
        eff = ''
        e = re.search(r'\beffects\b.*$', rest)
        if e:
            eff = e.group(0).strip()
            rest = rest[:e.start()]
        sigs[m.group(1)] = (m.group(2), rest.strip(), eff)
    return sigs


def infer(expr, typ, lin, sigs, typenames):
    """The resource's type, as a parameter type, and whether it is linear: (T, is_pointer) or None."""
    if typ:
        t = typ.strip()
        if t.startswith('*') or t.startswith('mov *'):
            return None                         # a declared pointer: its ownership is not in its type
        base = re.match(r'[A-Za-z_][A-Za-z0-9_]*', t)
        return (t, False) if base and base.group(0) in lin else None
    m = re.match(r'^([A-Z][A-Za-z0-9_]*)(?:\.[A-Za-z_][A-Za-z0-9_]*)?\s*(\(|$)', expr)
    if m and m.group(1) in typenames:
        return (m.group(1), False) if m.group(1) in lin else None
    m = re.match(r'^([a-z_][A-Za-z0-9_]*)\(', expr)
    if m and m.group(1) in sigs:
        ret = sigs[m.group(1)][1]
        if ret.startswith('mov *'):
            return (ret[4:].strip(), True)
        base = re.match(r'[A-Za-z_][A-Za-z0-9_]*', ret)
        if base and base.group(0) in lin and '(' not in ret:
            return (ret, False)
    return None


DECL = re.compile(r'^    (?:var\s+)?([a-z_][A-Za-z0-9_]*)(\s+[^=]+?)?\s*=\s*(.+?)\s*$')
WORD = lambda w: re.compile(r'(?<![A-Za-z0-9_.])%s(?![A-Za-z0-9_])' % re.escape(w))


STD_SIGS = None


def std_sigs():
    """Signatures of every `func` in std/ (a test's resource may come from `std.mem`)."""
    global STD_SIGS
    if STD_SIGS is None:
        STD_SIGS = {}
        for root, _, files in os.walk('std'):
            for f in sorted(files):
                if f.endswith('.ln'):
                    STD_SIGS.update(func_sigs(open(os.path.join(root, f)).read().split('\n')))
    return STD_SIGS


def param_twins(text):
    """Yield (kind, twin text, note) for each linear local at the top level of a function."""
    lines, decls = blocks(text)
    lin = linear_types(lines, decls)
    sigs = dict(std_sigs()) if re.search(r'^\s*(pub\s+)?import\s+std\b', text, re.M) else {}
    sigs.update(func_sigs(lines))
    typenames = {n for k, n, a, b in decls if k == 'type'}
    generic = {n for k, n, a, b in decls if k == 'type' and re.match(r'^type\s+%s\s*\(' % n, lines[a])}
    lin -= generic                                  # `Box(T)`: its instance is not spelled `Box`
    found = False
    for kind, fname, a, b in decls:
        if kind != 'func' or a == b:
            continue
        head = lines[a]
        m = re.match(r'^func\s+%s\((.*)\)\s*([^{]*?)\s*\{\s*$' % fname, head)
        if not m:
            continue
        params, rest = m.group(1), m.group(2)
        eff = ''
        e = re.search(r'\beffects\b.*$', rest)
        if e:
            eff, rest = e.group(0).strip(), rest[:e.start()]
        ret = rest.strip()
        body = lines[a + 1:b]
        for k, ln in enumerate(body):
            d = DECL.match(ln)
            if not d or ln.startswith(IND + ' '):
                continue
            r, typ, expr = d.group(1), (d.group(2) or '').strip(), d.group(3)
            if r in ('var', 'return') or '==' in ln:
                continue
            ty = infer(expr, typ, lin, sigs, typenames)
            if not ty:
                continue
            found = True
            T, is_ptr = ty
            rem = body[k + 1:]
            if not any(WORD(r).search(x) for x in rem):
                yield ('param', None, 'skip: %s is not used after its declaration' % r)
                continue
            # locals declared before, and used after: not passed (skip); the function's own
            # parameters are passed along with their declared modes
            before = set()
            for x in body[:k]:
                dd = DECL.match(x)
                if dd and not x.startswith(IND + ' '):
                    before.add(dd.group(1))
                for w in re.findall(r'\b(?:var|for)\s+([a-z_][A-Za-z0-9_]*)', x):
                    before.add(w)
            used = sorted(w for w in before if w != r and any(WORD(w).search(x) for x in rem))
            if used:
                yield ('param', None, 'skip: the moved code uses local(s) %s' % ' '.join(used))
                continue
            pnames, ptexts, pargs = [], [], []
            for p in [q.strip() for q in params.split(',') if q.strip()]:
                pm = re.match(r'^(mov\s+|var\s+)?([a-z_][A-Za-z0-9_]*)\s+(.+)$', p)
                if not pm:
                    continue
                if any(WORD(pm.group(2)).search(x) for x in rem):
                    ptexts.append(p)
                    pargs.append(((pm.group(1) or '').strip() + ' ' + pm.group(2)).strip())
            ptype = ('*' + T if is_ptr and not T.startswith('*') else T)
            head_ret = (' ' + ret if ret else '') + (' ' + eff if eff else '')
            writes = any(re.search(r'(?<![A-Za-z0-9_.])%s(?:\.[A-Za-z_][A-Za-z0-9_]*|\[[^]]*\])*\s*([-+*/%%&|^]|<<|>>)?=(?!=)' % re.escape(r), x)
                         or re.search(r'\bvar\s+%s\b' % re.escape(r), x) for x in rem)
            for tk in ('param', 'generic', 'rebind'):
                if tk in ('param', 'generic') and writes:
                    yield ('%s/%s' % (tk, r), None, 'skip: the moved code writes %s (a mov parameter is immutable; see rebind)' % r)
                    continue
                if tk == 'generic' and is_ptr:
                    yield ('generic/%s' % r, None, 'skip: a pointer type cannot be a type argument (E124)')
                    continue
                hname = 'tw_%s_%s' % (fname, r)
                if tk == 'param':
                    sig = 'func %s(%s)%s {' % (hname, ', '.join(['mov %s %s' % (r, ptype)] + ptexts), head_ret)
                    call = '%s(%s)' % (hname, ', '.join(['mov ' + r] + pargs))
                elif tk == 'generic':
                    sig = 'func %s(TW_ type, %s)%s {' % (hname, ', '.join(['mov %s TW_' % r] + ptexts), head_ret)
                    call = '%s(%s)' % (hname, ', '.join([T, 'mov ' + r] + pargs))
                else:   # rebind: the parameter moved into a local of the same name (hole 17's path)
                    sig = 'func %s(%s)%s {' % (hname, ', '.join(['mov tw_%s %s' % (r, ptype)] + ptexts), head_ret)
                    call = '%s(%s)' % (hname, ', '.join(['mov ' + r] + pargs))
                newf = lines[a:a + 1] + body[:k + 1] + [IND + ('return ' if ret else '') + call, '}']
                helper = [sig] + ([IND + 'var %s = mov tw_%s' % (r, r)] if tk == 'rebind' else []) + rem + ['}']
                out = lines[:a] + helper + newf + lines[b + 1:]
                yield ('%s/%s' % (tk, r), '\n'.join(out), '%s %s: %s %s' % (fname, r, ptype, 'pointer' if is_ptr else ''))
    if not found:
        yield ('none', None, 'no linear local at the top level of a function')


def case_twins(text):
    lines, decls = blocks(text)
    lin = linear_types(lines, decls)
    sigs = func_sigs(lines)
    typenames = {n for k, n, a, b in decls if k == 'type'}
    for kind, fname, a, b in decls:
        if kind != 'func':
            continue
        body = list(range(a + 1, b))
        # the linear names a `case` may move: `mov` parameters of a linear type, linear locals
        hm = re.match(r'^func\s+%s\((.*)\)' % fname, lines[a])
        linnames = set()
        for q in [x.strip() for x in (hm.group(1) if hm else '').split(',')]:
            pm = re.match(r'^mov\s+([a-z_][A-Za-z0-9_]*)\s+([A-Za-z_][A-Za-z0-9_]*)$', q)
            if pm and pm.group(2) in lin:
                linnames.add(pm.group(1))
        for j in body:
            d = DECL.match(lines[j])
            if d and not lines[j].startswith(IND + ' '):
                ty = infer(d.group(3), (d.group(2) or '').strip(), lin, sigs, typenames)
                if ty and not ty[1]:
                    linnames.add(d.group(1))
        for i in body:
            m = re.match(r'^(\s+)case\s+([a-z_][A-Za-z0-9_]*)\s*\{\s*$', lines[i])
            if m and m.group(2) in linnames and not any(WORD(m.group(2)).search(lines[j]) for j in body if j > i):
                # a linear scrutinee moved into a local first (hole 16's path: a local scrutinee)
                out = list(lines)
                out[i:i + 1] = ['%svar tw_s = mov %s' % (m.group(1), m.group(2)), '%scase tw_s {' % m.group(1)]
                yield ('rebind-case/%s' % m.group(2), '\n'.join(out), '%s: case %s -> var tw_s = mov %s; case tw_s' % (fname, m.group(2), m.group(2)))
        for i in body:
            m = re.match(r'^(\s+)case\s+([a-z_][A-Za-z0-9_]*)\s*\{\s*$', lines[i])
            if m:
                s = m.group(2)
                decl = [j for j in body if j < i and re.match(r'^\s+(?:var\s+)?%s\s*=\s*(.+)$' % s, lines[j])]
                uses = [j for j in body if j != i and WORD(s).search(lines[j])]
                if len(decl) == 1 and uses == decl:
                    e = re.match(r'^\s+(?:var\s+)?%s\s*=\s*(.+?)\s*$' % s, lines[decl[0]]).group(1)
                    if '(' in e and not re.search(r'\b(var|mov)\s', e):   # a scrutinee cannot lend or move
                        out = list(lines)
                        out[i] = '%scase %s {' % (m.group(1), e)
                        del out[decl[0]]
                        yield ('direct/%s' % s, '\n'.join(out), '%s: case %s -> case %s' % (fname, s, e))
            m = re.match(r'^(\s+)case\s+([A-Za-z_][A-Za-z0-9_.]*\(.*\))\s*\{\s*$', lines[i])
            if m:
                out = list(lines)
                out[i:i + 1] = ['%svar tw_s = %s' % (m.group(1), m.group(2)), '%scase tw_s {' % m.group(1)]
                yield ('rebound', '\n'.join(out), '%s: case %s -> rebound' % (fname, m.group(2)))


def compile_(src_dir, name, text):
    """Compile a tree-relative path from the tree root, as run_tests does: an `import` resolves
    against the working directory (module.h: `std.mem` -> std/mem.ln), and an ABSOLUTE input path
    makes lain chdir to the file's directory first (main.c, the C.1 fix), losing std."""
    p = os.path.join(src_dir, name)
    open(p, 'w').write(text)
    c = p[:-3] + '.c'
    if os.path.exists(c):
        os.remove(c)
    # the verdict: the compiler as users run it (the kernel enforces beside linearity.h, ok2)
    r = subprocess.run([LAIN, p, '-o', c], capture_output=True, text=True, timeout=300)
    codes = sorted(set(re.findall(r'^\[(E\d+)\]', r.stdout + r.stderr, re.M)))
    out = r.stdout + r.stderr
    if KERNEL_FLAG:     # the kernel leg: a second compile in shadow, for its disagreement lines only
        k = subprocess.run([LAIN] + KERNEL_FLAG + [p, '-o', c[:-2] + '.k.c'], capture_output=True, text=True, timeout=300)
        out = k.stdout + k.stderr
    return r.returncode, codes, (c if r.returncode == 0 and os.path.exists(c) else None), out


# THE KERNEL LEG. Where the tree has the ownership kernel (src/judge/own_kernel.h, ok1), every
# twin is compiled a second time with it in shadow, which prints a line for each function where it
# and linearity.h disagree (own_kernel_gate.sh). The verdict is the first, ordinary compile, where
# the kernel refuses beside linearity.h (ok2): shadow mode would take that authority away. A twin should keep its original's agreement, so a
# disagreement CLASS the twin shows and its original does not is reported, as NEW. On a KNOWN twin
# (a hole linearity.h accepts) `kernel-only` is the kernel being right. Reported, never failing:
# a kernel refusal is already in the verdict, and own_kernel_gate.sh owns its exceptions.
KERNEL_FLAG = ['--own-kernel=shadow'] if os.path.exists('src/judge/own_kernel.h') else []
KCLASS = re.compile(r'^own-kernel: (kernel-only|analysis-only|incomplete) (\S+) (Ln \d+: \S+)?', re.M)


def kernel_classes(out):
    """{class: first 'function Ln N: RULE'} from one compile's own-kernel lines."""
    k = {}
    for m in KCLASS.finditer(out):
        # the name is mangled from the file's path: keep the twin's own function (`tw_main_p`)
        fn = re.sub(r'^.*__tw\d+_(param|generic|rebind_case|rebind|direct|rebound)_', '', m.group(2))
        k.setdefault(m.group(1), '%s %s' % (fn, m.group(3) or ''))
    return k


# run_tests' own mapping of the C library names (scripts/gates/run_tests.sh GCC_FLAGS)
LIBC = ['-Dlibc_printf=printf', '-Dlibc_puts=puts', '-Dlibc_putchar=putchar', '-Dlibc_malloc=malloc',
        '-Dlibc_free=free', '-Dlibc_realloc=realloc']


def run_c(c, flags):
    b = c[:-2] + '.bin'
    g = subprocess.run(['gcc', '-std=c99', '-O0', '-w', '-o', b, c] + LIBC + flags, capture_output=True, text=True)
    if g.returncode != 0:
        return 'BROKEN-C ' + g.stderr[:200]
    try:
        x = subprocess.run([b], capture_output=True, text=True, timeout=20)
        return '%s|rc=%d' % (x.stdout, x.returncode)
    except subprocess.TimeoutExpired:
        return 'TIMEOUT'


def main():
    os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
    if not os.access(LAIN, os.X_OK):
        print('linear_twins: no compiler at %s (build first: make)' % LAIN)
        return 2
    args = sys.argv[1:]
    keep = None
    if args[:1] == ['--keep']:
        keep, args = args[1], args[2:]
    tests = args or sorted(os.path.join('tests', d, f) for d in DIRS if os.path.isdir(os.path.join('tests', d))
                           for f in os.listdir(os.path.join('tests', d)) if f.endswith('.ln'))
    expected = {}
    ef = 'scripts/gates/linear_twins_expected.txt'
    if os.path.exists(ef):
        for ln in open(ef):
            ln = ln.split('#')[0].split()
            if len(ln) >= 3:
                expected[(ln[0], ln[1])] = ln[2]
    stats = dict(tests=0, linear=0, param_built=0, twins=0, same=0, findings=0, known=0, other=0, skipped=0, stale=0,
                 kernel_new=0)
    kern = []
    seen_expected = set()
    rows = []
    # inside the tree (see compile_), under local/: gitignored, and removed again
    made_local = not os.path.isdir('local')
    td = os.path.join('local', 'linear_twins.%d' % os.getpid())
    os.makedirs(td)
    try:
        run_all(tests, td, keep, expected, stats, seen_expected, rows, kern)
    finally:
        subprocess.run(['rm', '-rf', '--', td])
        if made_local:
            try:
                os.rmdir('local')
            except OSError:
                pass
    report(rows, stats, expected, seen_expected)
    if KERNEL_FLAG:
        report_kernel(kern, stats, expected)
    rc = 0
    if stats['linear'] and stats['param_built'] * 100 < stats['linear'] * FLOOR:
        print('  FLOOR: %d of %d tests with a linear local gave a parameter twin (need %d%%). FAIL.'
              % (stats['param_built'], stats['linear'], FLOOR)); rc = 1
    if stats['findings'] or stats['stale']:
        rc = 1
    return rc


def run_all(tests, td, keep, expected, stats, seen_expected, rows, kern):
    for t in tests:
        text = open(t).read()
        stats['tests'] += 1
        exp = sorted(set(re.findall(r'^//\s*EXPECT:\s*\[(E\d+)\]', text, re.M)))
        is_fail = t.endswith('_fail.ln')
        if is_fail and not exp:
            continue
        d = os.path.join(td, os.path.dirname(t))
        os.makedirs(d, exist_ok=True)
        # the original, compiled the same way as its twins: its verdict and output are the reference
        orc, ocodes, oc, oout = compile_(d, os.path.basename(t), text)
        okern = kernel_classes(oout)
        if is_fail and orc == 0:
            rows.append((t, 'original', 'SETUP', 'the _fail test compiles here')); continue
        ref_out = run_c(oc, []) if (not is_fail and oc) else None
        twins = list(param_twins(text)) + list(case_twins(text))
        if any(k.split('/')[0] == 'param' for k, _, _ in twins):
            stats['linear'] += 1
        if any(k.split('/')[0] in ('param', 'generic', 'rebind') and tx for k, tx, _ in twins):
            stats['param_built'] += 1
        for n, (kind, tx, note) in enumerate(twins):
            if kind == 'none':
                continue
            if tx is None:
                stats['skipped'] += 1; rows.append((t, kind, 'SKIPPED', note)); continue
            stats['twins'] += 1
            name = os.path.basename(t)[:-3] + '__tw%d_%s.ln' % (n, kind.split('/')[0])
            rc, codes, c, out = compile_(d, name, tx)
            if keep:
                os.makedirs(os.path.join(keep, os.path.dirname(t)), exist_ok=True)
                open(os.path.join(keep, os.path.dirname(t), name), 'w').write(tx)
            key = (t, kind)
            if KERNEL_FLAG:
                new = {k: v for k, v in kernel_classes(out).items() if k not in okern}
                if new:
                    stats['kernel_new'] += 1
                    kern.append((t, kind, ', '.join('%s (%s)' % kv for kv in sorted(new.items()))))
            if is_fail:
                if rc == 0:
                    v = 'ACCEPTED'
                elif set(exp) <= set(codes):
                    v = 'SAME'
                else:
                    v = 'OTHER'
            else:
                if rc != 0:
                    v = 'REFUSED'
                elif ref_out is None or ref_out.startswith('BROKEN-C'):
                    v = 'SAME'          # the original does not link here: the twin must compile
                else:
                    o = run_c(c, [])
                    v = 'SAME' if o == ref_out else 'OUTPUT'
                    if v == 'OUTPUT':
                        note += ' | original %r, twin %r' % (ref_out[:80], o[:80])
            if v in ('ACCEPTED', 'REFUSED', 'OUTPUT') and key in expected:
                seen_expected.add(key); stats['known'] += 1
                rows.append((t, kind, 'KNOWN (hole %s)' % expected[key], note)); continue
            if key in expected and v == 'SAME':
                seen_expected.add(key); stats['stale'] += 1
                rows.append((t, kind, 'STALE: listed for hole %s, now SAME' % expected[key], note)); continue
            if v == 'SAME':
                stats['same'] += 1
            elif v == 'OTHER':
                stats['other'] += 1
                note += ' | expected %s, got %s' % (' '.join(exp), ' '.join(codes) or 'accepted')
            else:
                stats['findings'] += 1
                if v == 'REFUSED':
                    note += ' | ' + (out.strip().split('\n') or [''])[0][:120]
            rows.append((t, kind, v, note))


def report(rows, stats, expected, seen_expected):
    for t, kind, v, note in rows:
        if v not in ('SAME',):
            print('%-62s %-8s %-10s %s' % (t, kind, v, note))
    print('=' * 72)
    print('linear_twins: %(tests)d tests, %(linear)d with a linear local (%(param_built)d gave a parameter twin); '
          '%(twins)d twins built, %(skipped)d skipped' % stats)
    kinds = {}
    for t, kind, v, note in rows:
        if v != 'SKIPPED' and kind != 'original':
            kinds[kind.split('/')[0]] = kinds.get(kind.split('/')[0], 0) + 1
    print('  twins by kind: ' + ', '.join('%s %d' % kv for kv in sorted(kinds.items())))
    print('  SAME %(same)d   FINDINGS %(findings)d (ACCEPTED / REFUSED / OUTPUT)   KNOWN %(known)d   '
          'OTHER %(other)d (refused without the expected code: triage)   STALE %(stale)d' % stats)
    for key in sorted(set(expected) - seen_expected):
        print('  listed but not built here: %s %s (hole %s)' % (key[0], key[1], expected[key]))



def report_kernel(kern, stats, expected):
    print('  kernel leg (--own-kernel=shadow): %d of %d twins show a disagreement their original does '
          'not' % (stats['kernel_new'], stats['twins']))
    for t, kind, what in kern:
        tag = 'KNOWN hole %s, ' % expected[(t, kind)] if (t, kind) in expected else ''
        print('    %-58s %-14s %sNEW %s' % (t, kind, tag, what))


if __name__ == '__main__':
    sys.exit(main())
