#!/usr/bin/env bash
# An enum that C made may hold a number that is no variant. Inside a pattern it took no arm of its own variant and went on to
# another one's, which read a slice out of two numbers (SEGV). The last variant takes it, in every form and at every level.
set -u
ulimit -c 0
cd "$(dirname "$0")/../.." || exit 1
D="$(mktemp -d)"; trap 'rm -rf "$D"' EXIT
cat > "$D/c.c" <<'C'
#include <stdint.h>
uint8_t pick(int32_t n) { return (uint8_t)n; }
C
head='type E { Good, Bad, Ugly }
type R { Err { e E, a usize, b usize }, Ok { s u8[] } }
extern func pick(n i32) E effects io
'
tail='func main() i32 effects io {
    if f(R.Err(pick(0), 4096, 4096)) != 1 or f(R.Err(pick(1), 4096, 4096)) != 2 { return 20 }
    if f(R.Err(pick(2), 4096, 4096)) != 3 or f(R.Ok("a")) != 97 { return 21 }
    return f(R.Err(pick(200), 4096, 4096))
}
'
arms() { printf '        Err(Good, _, _): %s1\n        Err(Ugly, _, _): %s3\n        Err(Bad, _, _): %s2\n        Ok(s): %s(s[0] as i32 if_len)\n' "$1" "$1" "$1" "$1"; }
bad=0
for form in 'case r' 'case &r' value; do
    if [ "$form" = value ]; then body="    return case r {
$(arms '' | sed 's/(s\[0\] as i32 if_len)/first(s)/')
    }"; else body="    $form {
$(arms 'return ' | sed 's/(s\[0\] as i32 if_len)/first(s)/')
    }"; fi
    printf '%s' "$head" > "$D/a.ln"
    printf 'func first(s u8[]) i32 { if s.len > 0 { return s[0] as i32 }\n    return 0 }\nfunc f(r R) i32 {\n%s\n}\n%s' "$body" "$tail" >> "$D/a.ln"
    ./lain "$D/a.ln" -o "$D/a.c" > "$D/o" 2>&1 || { echo "$form: refused"; cat "$D/o"; bad=1; continue; }
    for o in -O0 -O2; do
        gcc -w $o -o "$D/a" "$D/a.c" "$D/c.c" || { bad=1; continue; }
        "$D/a"; rc=$?
        [ $rc -eq 3 ] || { echo "$form $o: $rc, not 3 (the last variant)"; bad=1; }
    done
done
exit $bad
