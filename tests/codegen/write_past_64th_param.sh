#!/usr/bin/env bash
# A write through a parameter past the 64th is a write (ft1). The footprint has one bit for each of the first 64;
# a later one answered "no parameter", so the function wrote nothing, was emitted `pure`, and gcc deleted a call
# whose result was not used. It answers every parameter now.
#   1. f writes its 66th parameter: no `pure` and no `const` on it, and main reads the new value at -O2 -fno-inline;
#   2. a function of 66 parameters that writes none keeps its attribute: the test can tell the two apart.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
D="$(mktemp -d)"; trap 'rm -rf "${D:?}"' EXIT
python3 - "$D" <<'PY'
import sys
ps = ', '.join('p%d i32' % i for i in range(65)); a = ', '.join('1' for _ in range(65))
open(sys.argv[1] + '/w.ln', 'w').write('func f(%s, var w i32) i32 {\n    w = 5\n    return p0\n}\nfunc main() i32 {\n    var x i32 = 1\n'
    '    k = f(%s, var x)\n    if x == 5 { return 0 }\n    return 1\n}\n' % (ps, a))
open(sys.argv[1] + '/r.ln', 'w').write('func f(%s, w i32) i32 {\n    return p0 +%% w\n}\nfunc main() i32 {\n    k = f(%s, 1)\n'
    '    return k -%% 2\n}\n' % (ps, a))
PY
cd "$D" || exit 1
bad=0; ck() { if [ "$2" = 0 ]; then echo "ok   $1"; else echo "FAIL $1"; bad=1; fi; }
"$ROOT/lain" w.ln -o w.c > w.e 2>&1; ck "the writer compiles" $?
"$ROOT/lain" r.ln -o r.c > r.e 2>&1; ck "the reader compiles" $?
grep -E '\blain_f_f\(' w.c | grep -qE 'pure|const\)|__const__'; [ $? -ne 0 ]; ck "no pure or const on the writer" $?
grep -E '\blain_f_f\(' r.c | grep -qE 'pure|const\)|__const__'; ck "the reader keeps its attribute" $?
for o in "-O0" "-O2" "-O2 -fno-inline"; do
    gcc -w $o -o w.x w.c && ./w.x; ck "the write is seen at $o" $?
done
exit $bad
