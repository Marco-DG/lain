#!/usr/bin/env bash
# Every access through a `*volatile` pointer reaches the machine. Before the qualifier existed a
# raw pointer was plain memory to gcc: `while (*status & 1) == 0 { }` became one read and `jmp .`
# for ever, and `r.ctrl = 1; r.ctrl = 0` kept only the 0. Each access is now a call to a static
# inline intrinsic doing one volatile access (lower.h, ir_volatile_access). Checked in the C (two
# store calls, one load call in the loop, each intrinsic `volatile`) and, on x86-64, in gcc -O2's
# assembly: the loop reads the register on every trip, and both stores are there.
cd "$(dirname "$0")/../.." || exit 2
LAIN=./lain
[ -x "$LAIN" ] || { echo "no ./lain"; exit 2; }
D="$(mktemp -d)"; trap 'rm -rf "$D"' EXIT
bad=0
cat > "$D/mmio.ln" <<'LN'
type Regs { status u32, ctrl u32 }

func wait_ready(status *volatile u32) effects io, diverge {
    unsafe {
        while (*status & 1) == 0 {
        }
    }
}

func kick(r *volatile var Regs) effects io {
    unsafe {
        r.ctrl = 1
        r.ctrl = 0
    }
}

func main() i32 {
    return 0
}
LN
"$LAIN" --target=cortex-m4-bare "$D/mmio.ln" -o "$D/mmio.c" > "$D/out" 2>&1 || { echo "lain refused it:"; head -3 "$D/out"; exit 1; }
body() { sed -n "/^[a-z].*lain_f_$1(.*{\$/,/^}/p" "$D/mmio.c"; }
[ "$(body kick | grep -c 'lain_rt_vstore_u32(')" = 2 ] || { echo "kick does not make two volatile stores"; bad=1; }
[ "$(body wait_ready | grep -c 'lain_rt_vload_u32(')" = 1 ] || { echo "wait_ready does not make a volatile load"; bad=1; }
grep -q 'lain_rt_vload_u32(.*return \*(const volatile lain_vt \*)p; }' "$D/mmio.c" || { echo "the load intrinsic is not one volatile read"; bad=1; }
grep -q 'lain_rt_vstore_u32(.*\*(volatile lain_vt \*)p = v; }' "$D/mmio.c" || { echo "the store intrinsic is not one volatile write"; bad=1; }
if [ "$(uname -m)" = x86_64 ]; then
    sed 's/^static \(.*lain_f_\)/\1/' "$D/mmio.c" > "$D/ext.c"     # gcc would inline it away
    gcc -O2 -S -w -o "$D/mmio.s" "$D/ext.c" || { echo "gcc refused the C"; exit 1; }
    asm() { sed -n "/^lain_f_$1:/,/^\s*\.cfi_endproc/p" "$D/mmio.s"; }
    [ "$(asm kick | grep -cE 'mov[a-z]*\s+\$[01], 4\(%rdi\)')" = 2 ] || { echo "gcc kept $(asm kick | grep -cE 'mov[a-z]*\s+\$[01], 4\(%rdi\)') of kick's two stores"; bad=1; }
    # the loop: a label, a read of (%rdi) and a jump back to the label, with nothing that jumps to itself
    asm wait_ready | awk '/^\.L[0-9]+:/ { l = substr($1, 1, length($1) - 1); seen = 0; next }
                          /\(%rdi\)/ { seen = 1 }
                          /^\s*j[a-z]+\s+\.L[0-9]+/ { if ($2 == l && !seen) bad = 1; if ($2 == l && seen) ok = 1 }
                          END { exit (bad || !ok) }' || { echo "gcc's wait_ready loop does not read the register on every trip"; bad=1; }
fi
exit $bad
