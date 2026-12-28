#!/usr/bin/env bash
# No proof may take the size of a type with no bytes to be at least 1. Each such type is asked for
# in a division, and one of them in every other proof that needs the bound; the same programs over
# types with a byte are accepted and right.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
LAIN="$ROOT/lain"
D="$(mktemp -d)"; trap 'rm -rf "$D"' EXIT
TYPES='type E { }
type Two { a E, b E }
type Nest { t Two }
type Arr { a E[4] }
type G(T type) { x T }
type None(T type) { }
type Pair(T type) { x T[2] }
type Own { mov e E }
type Byte { e E, v u8 }
type Sum { A { e E }
    B { e E } }
'
check() {   # check CODE|ok DECLARATIONS MAIN'S BODY
  printf '%s%s\nfunc main() i32 {\n%s\n    return 0\n}\n' "$TYPES" "$2" "$3" > "$D/t.ln"
  out="$(cd "$D" && "$LAIN" t.ln -o t.c 2>&1)"; rc=$?
  if [ "$1" = ok ]; then
    [ $rc -eq 0 ] || { echo "refused, and it holds: $2 $3"; echo "$out" | head -3; exit 1; }
    gcc -std=c99 -w -o "$D/t" "$D/t.c" && "$D/t" || { echo "accepted, and its run fails: $2 $3"; exit 1; }
  else
    [ $rc -ne 0 ] || { echo "accepted, and the size is 0: $2 $3"; exit 1; }
    echo "$out" | grep -qF "[$1]" || { echo "refused with another code than $1: $2 $3"; echo "$out" | head -3; exit 1; }
  fi
}
divide()  { check "$1" '' "    if 100 / @sizeof($2) > 100 { return 1 }"; }
for t in E 'E[3]' Two Nest Arr 'G(E)' 'None(i32)' 'Pair(E)' Own; do divide E015 "$t"; done
for t in Byte Sum u8 '*E'; do divide ok "$t"; done
uses() {    # uses TYPE INDEX REMAINDER RETURN ARGUMENT ASSERT LOOP: what each proof is to say
  check "$2" '' "    a u8[8] = [1, 2, 3, 4, 5, 6, 7, 8]
    s = @sizeof($1)
    if s > 8 { return 0 }
    if a[s - 1] < 1 { return 1 }"
  check "$3" '' "    if 100 % @sizeof($1) > 99 { return 1 }"
  check "$4" "func size() usize >= 1 { return @sizeof($1) }" "    if size() == 0 { return 1 }"
  check "$5" 'func need(n usize >= 1) i32 { return 0 }' "    return need(@sizeof($1))"
  check "$6" '' "    s = @sizeof($1)
    assert s >= 1"
  check "$7" '' "    s = @sizeof($1)
    if s > 8 { return 0 }
    var i usize = 0
    while i < 10 decreasing 10 - i {
        i += s
        if i > 10 { i = 10 }
    }"
}
uses E    E086 E015 E086 E012 E012 E082
uses Byte ok   ok   ok   ok   ok   ok
check E015 'func count(T type, n usize) usize { return n / @sizeof(T) }' '    if count(E, 100) > 100 { return 1 }'
check ok   'func count(T type, n usize) usize { return n / @sizeof(T) }' '    if count(Byte, 100) > 100 { return 1 }'
check ok   '' '    s = @sizeof(E)
    if s == 0 { return 0 }
    if 100 / s > 100 { return 1 }'
check ok   '' '    if 100 / @alignof(E) > 100 { return 1 }'
exit 0
