#!/usr/bin/env python3
# judge_bit_matrix.py OUTDIR — the bitwise and shift rules' programs for judge_gate.sh: every pair of
# eight operand types under `& | ^`, and each type under the shifts, `~`, the bit counts and a
# constant mask, called on extreme values. Each result is named by an obligation the run reaches
# whatever its value (`assert k != 77777`), so --check-hyps evaluates every fact stated of it.
#
# WHY VALUES AND TYPES, NOT ONE MORE PROBE: `x & y` with x i64 = -1 and y u64 = 2^64 - 1 is -1 in an
# i64, and the generator stated 0 <= x & y. The false hypothesis was visible to --check-hyps from
# the day it was written, and no program of the corpus had such values.
#
# A call whose operand its operation's type cannot hold may stop the run (a narrowing the prover
# refuses, checked by the interpreter), so those calls come last in their program.
import itertools, os, sys

TYPES = ['u5', 'u8', 'i8', 'u32', 'i32', 'i33', 'u64', 'i64']


def bounds(t):
    w = int(t[1:])
    return (-(1 << (w - 1)), (1 << (w - 1)) - 1) if t[0] == 'i' else (0, (1 << w) - 1)


def lit(v):
    return '(-9223372036854775807 - 1)' if v == -(1 << 63) else str(v)


def values(t, lo=None, hi=None):
    a, b = bounds(t)
    lo, hi = a if lo is None else max(a, lo), b if hi is None else min(b, hi)
    return sorted({v for v in (lo, hi, -1, 1, 7, (b >> 1) + 1) if lo <= v <= hi})


def write(out, name, fns, last=lambda c: False):
    """fns: (parameters, statements before the assert, the calls' arguments)"""
    head, first, late = [], [], []
    for i, (params, body, calls) in enumerate(fns):
        head.append(f'func f{i}({params}) {{\n    {body}\n    assert k != 77777\n}}\n')
        for c in calls:
            (late if last(c) else first).append(f'    f{i}({", ".join(lit(v) for v in c)})\n')
    with open(os.path.join(out, name + '.ln'), 'w') as f:
        f.write(''.join(head) + 'func main() i32 {\n' + ''.join(first + late) + '    return 0\n}\n')


def main(out):
    os.makedirs(out, exist_ok=True)
    for a, b in itertools.product(TYPES, TYPES):
        # the signed one's maximum: past it, an operation typed by the signed one may refuse a call
        top = min((bounds(t)[1] for t in (a, b) if t[0] == 'i'), default=1 << 64)
        for on, op in (('and', '&'), ('or', '|'), ('xor', '^')):
            k = f'k = x {op} y'
            write(out, f'{on}_{a}_{b}', [
                (f'x {a}, y {b}', k, list(itertools.product(values(a), values(b)))),
                (f'x {a}, y {b} >= 0 and <= 15', k, list(itertools.product(values(a), values(b, 0, 15)))),
                (f'x {a} >= 0 and <= 15, y {b}', k, list(itertools.product(values(a, 0, 15), values(b))))],
                lambda c: max(c) > top)
    for t in TYPES:
        w, all_ = int(t[1:]), [(v,) for v in values(t)]
        counts = sorted({0, 1, w - 1})
        fns = [(f'x {t}', 'k = ~x', all_), (f'x {t}', 'k = @popcount(x)', all_),
               (f'x {t} != 0', 'k = @ctz(x)', [c for c in all_ if c[0]]), (f'x {t} != 0', 'k = @clz(x)', [c for c in all_ if c[0]])]
        for op in ('>>', '<<%'):
            fns.append((f'x {t}, y i32 >= 0 and <= {w - 1}', f'k = x {op} y', list(itertools.product(values(t), counts))))
            fns += [(f'x {t}', f'k = x {op} {n}', all_) for n in counts]
        fns.append((f'x {t} >= 0 and <= 1, y i32 >= 0 and <= {w - 2}', 'k = x << y', list(itertools.product((0, 1), (0, 1, w - 2)))))
        fns.append((f'x {t} >= 0 and <= 3, y {t}', 'k = x | (y *| 4)', list(itertools.product((0, 1, 3), values(t)))))
        for i, fn in enumerate(fns):
            write(out, f'one_{t}_{i}', [fn])
        for m in (7, 255, (1 << 31) - 1, (1 << 32) - 1, (1 << 63) - 1, (1 << 64) - 1):
            write(out, f'mask_{t}_{m}', [(f'x {t}', f'k = x & {m}', all_)])


if __name__ == '__main__':
    main(sys.argv[1])
