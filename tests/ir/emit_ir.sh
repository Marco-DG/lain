#!/usr/bin/env bash
# ix1: `--emit-ir <file>` writes the module's IR in the exchange grammar (src/ir/exchange.h), reads
# back under scripts/gates/ir_exchange_check.py, and changes nothing else.
#   1. a program with a linear struct, a sum, a string, a float and an extern: the same C and exit
#      status as without the flag, a file the checker reads, and in it the facts the ownership
#      kernel reads (`owns` on a `mov` parameter, `linear` on the type of a `mov` field, the
#      `consume` of a move, an extern with no body);
#   2. a program the analyses refuse still has its IR written (exit 1, the file reads);
#   3. a program the front end refuses has no IR: the file is left empty;
#      It also says which parameters are `var`, and which calls are written inside `unsafe`;
#   4. a file that cannot be written is refused before anything is compiled.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
D="$(mktemp -d)"; trap 'rm -rf "${D:?}"' EXIT
CHECK="python3 $ROOT/scripts/gates/ir_exchange_check.py"
cat > "$D/p.ln" <<'LN'
extern type FILE
extern func fopen(filename *u8, mode *u8) mov *FILE effects io, alloc
extern func fclose(stream mov *FILE) i32 effects io
extern func fputs(s *u8, stream *FILE) i32 effects io
type F {
    mov h *FILE
    id i32
}
type Box { Full { n i32 }, Empty }
func close_f(mov {h} F) effects io {
    fclose(mov h)
}
func size(b Box) i32 {
    case b {
        Full(n): return n
        Empty: return 0
    }
    return 0
}
func zero(var xs i32[2]) { xs[0] = 0 }
func half(xs i32[2]) i32 { return xs[0] / 2 }
func peek(p *i32) i32 {
    var a = half([4, 2])
    unsafe { a = size(Box.Full(*p)) }
    return a
}
func main() i32 effects io, alloc {
    var f = F(fopen("/dev/null", "w"), 7)
    fputs("x\"y\n", f.h)
    var r f64 = 2.5
    var s = size(Box.Full(3))
    var k = r as i32
    close_f(mov f)
    if s == 3 and k == 2 { return 0 }
    return 1
}
LN
cat > "$D/leak.ln" <<'LN'
extern type FILE
extern func fopen(filename *u8, mode *u8) mov *FILE effects io, alloc
func main() i32 effects io, alloc {
    var f = fopen("/dev/null", "w")
    return 0
}
LN
printf 'func main() i32 { return undefined_name }\n' > "$D/bad.ln"
cd "$D" || exit 1
"$ROOT/lain" p.ln -o a.c > /dev/null 2>&1; rp=$?
"$ROOT/lain" p.ln --emit-ir p.ir -o b.c > /dev/null 2>&1; re=$?
[ $rp -eq 0 ] && [ $re -eq 0 ] || { echo "1: exit $rp / $re"; exit 1; }
cmp -s a.c b.c || { echo "1: the emitted C differs with --emit-ir"; exit 1; }
$CHECK p.ir > chk.txt || { echo "1: the file does not read:"; cat chk.txt; exit 1; }
head -1 p.ir | grep -qx 'lain-ir 1' || { echo "1: no version line"; exit 1; }
tail -1 p.ir | grep -qx 'end-module' || { echo "1: no end-module"; exit 1; }
grep -qE '^func "[^"]*close_f" ' p.ir || { echo "1: no close_f"; exit 1; }
awk '/^func "[^"]*close_f"/{getline; print; exit}' p.ir | grep -qE '^  param v0 t[0-9]+ owns' \
    || { echo "1: close_f's mov parameter does not say owns"; exit 1; }
grep -qE '^type t[0-9]+ ptr elem t[0-9]+ .*linear' p.ir || { echo "1: no linear pointer type"; exit 1; }
grep -qE '^type t[0-9]+ struct .*name "F" fields 2 "h" t[0-9]+ "id" t[0-9]+' p.ir || { echo "1: struct F without its fields"; exit 1; }
grep -qE '^type t[0-9]+ sum .*name "Box" fields 2 "Full" t[0-9]+ "Empty" -' p.ir || { echo "1: sum Box without its variants"; exit 1; }
grep -qE '^    consume \(v[0-9]+\) ' p.ir || { echo "1: no consume"; exit 1; }
grep -qF 'str "x\"y\x0A' p.ir || { echo "1: the string is not escaped as the grammar says"; exit 1; }
grep -qE 'const \(\) fimm 0x1\.4p\+1 ' p.ir || { echo "1: the float 2.5 is not exact"; exit 1; }
awk '/^func "fclose"/{print; getline; while ($1 == "param") getline; print; exit}' p.ir | tail -1 | grep -qx 'end' \
    || { echo "1: the extern fclose has a body"; exit 1; }
awk '/^func "[^"]*zero"/{getline; print; exit}' p.ir | grep -qE '^  param v0 .* var$' || { echo "1: zero's parameter does not say var"; exit 1; }
awk '/^func "[^"]*half"/{getline; print; exit}' p.ir | grep -qE ' var$' && { echo "1: half's parameter says var"; exit 1; }
awk '/^func "[^"]*peek"/{on=1} /^end$/{on=0} on && /call.*size"/' p.ir | grep -q ' in-unsafe ' || { echo "1: a call inside unsafe does not say so"; exit 1; }
awk '/^func "[^"]*peek"/{on=1} /^end$/{on=0} on && /call.*half"/' p.ir | grep -q ' in-unsafe ' && { echo "1: a call outside unsafe says in-unsafe"; exit 1; }
"$ROOT/lain" leak.ln --emit-ir leak.ir -o c.c > /dev/null 2>&1; rc=$?
[ $rc -eq 1 ] || { echo "2: exit $rc, not 1"; exit 1; }
$CHECK leak.ir > /dev/null || { echo "2: a refused program's IR does not read"; exit 1; }
"$ROOT/lain" bad.ln --emit-ir bad.ir -o d.c > /dev/null 2>&1; rc=$?
[ $rc -ne 0 ] && [ -f bad.ir ] && [ ! -s bad.ir ] || { echo "3: exit $rc, or the file is not empty"; exit 1; }
out=$("$ROOT/lain" p.ln --emit-ir no/such/dir/p.ir -o e.c 2>&1); rc=$?
[ $rc -eq 1 ] && echo "$out" | grep -q "cannot write 'no/such/dir/p.ir'" || { echo "4: exit $rc: $out"; exit 1; }
echo "emit_ir: ok"
