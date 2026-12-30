#!/usr/bin/env bash
# The address of a block's first field is the block's own address, and freeing it frees the block. The interpreter called that "a
# free into the middle", exit 99, a proof that is false. A field further on is the middle, and so is a later element.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"; D="$(mktemp -d)"; trap 'rm -rf "$D"' EXIT; bad=0
prog() { cat > "$D/$1.ln" <<LN
extern func calloc(n usize, size usize) *void effects io, alloc
extern func free(ptr mov *void) effects io
$2
func main() i32 effects io, alloc {
    unsafe {
        q = calloc(1, 20) as *var B
        q.d = [1, 2, 3, 4]
        q.k = 5
        s = q.d[$3..4]
        free(s.data as *void as mov *void)
        return 0
    }
}
LN
}
want() {                                                       # name, exit, text
    out=$(timeout 60 "$ROOT/lain" "$D/$1.ln" --interpret 2>&1); rc=$?
    if [ $rc -ne "$2" ] || ! grep -q -- "$3" <<<"$out"; then echo "$1: expected exit $2 and '$3', got $rc: $(tail -1 <<<"$out")"; bad=1; fi
}
prog first '[ordered]
type B { d u32[4], k u32 }' 0
want first 0 ""
prog second '[ordered]
type B { k u32, d u32[4] }' 0
want second 99 "free of a pointer into the middle of an allocation"
prog element '[ordered]
type B { d u32[4], k u32 }' 1
want element 99 "free of a pointer into the middle of an allocation"
[ $bad -eq 0 ] && echo "interp_free_at_the_first_field: ok"
exit $bad
