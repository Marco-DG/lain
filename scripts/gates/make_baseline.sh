#!/usr/bin/env bash
# make_baseline.sh — RECORD what the compiler produces, so a differential can outlive the
# implementation it was differencing against.
#
# ★ WHY. `backend_corpus` and `layout_gate` each compared the IR backend against the legacy
# one. Both found real defects that nothing else could (D-62: 29 sums silently lost their
# niche packing while ten gates stayed green; D-63: a slice niche emitting C that does not
# compile). Deleting src/emit/ would delete the leg they compare against, and with it the only
# instrument that has ever caught a REPRESENTATION change.
#
# So the reference is recorded instead of retired. This writes, per corpus program:
#
#   rc=    the exit code
#   out=   every line it prints
#   ty=    every type it declares, and whether that type is a STRUCT or a flat SCALAR
#
# A file whose C does not link has `link=no` and the names it misses in place of rc= and out=: `main`
# for a library, a function it only declares, or a libc name this script does not define. One the
# compiler refuses has `refused=` and the exit code. Until 2026-12-28 both were left out without a
# word: 51 files had no entry, 18 of them programs that needed no more than malloc or free here.
#
# The ty= line is the one that matters most and the one no other gate asks: a `T | markers`
# that stops being niche-packed still prints exactly the same thing.
#
# ★ AND IT IS A STRONGER INSTRUMENT THAN THE DIFFERENTIAL IT REPLACES, not a weaker one. A
# differential says "the two agree", which is silent when both are wrong. A baseline says
# "this is the answer", and it was generated from the backend that had been shipping for
# years. Regenerate deliberately (and read the diff) when an intended change moves it.
#
#   bash scripts/gates/make_baseline.sh [outfile] [--backend=...]
#
# ⚠ The OUTFILE is a parameter because `baseline_gate.sh` runs this same recorder into a temp
# file and diffs. A gate that regenerates its own reference in place would pass unconditionally
# — it would be comparing the compiler against itself, which is the defect D-60 already taught
# this project once (`backend_corpus` comparing the IR backend to itself and reporting
# "423 agree"). One recorder, two callers, and the gate never writes the committed copy.
set -u
cd "$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${1:-tests/BASELINE.txt}"
BE="${2:-}"
TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT
[ -x ./lain ] || { echo "build first"; exit 2; }
DEFS="-Dlibc_printf=printf -Dlibc_puts=puts -Dlibc_putchar=putchar -Dlibc_malloc=malloc -Dlibc_free=free -Dlibc_realloc=realloc -Dlibc_calloc=calloc"   # as hint_gate.sh

: > "$OUT"
n=0; nolink=0; refused=0
for f in $(find tests std -name '*.ln' -type f | sort); do
  case "$f" in *_fail.ln|*/_tmp/*) continue;; esac
  flags=$(grep -o 'LAINFLAGS:.*' "$f" | sed 's/LAINFLAGS: *//' | head -1)
  ./lain $flags $BE "$f" -o "$TMP/o.c" >/dev/null 2>&1; rc=$?
  if [ $rc -ne 0 ]; then
    printf '### %s\nrefused=%s\n' "$f" "$rc" >> "$OUT"; refused=$((refused+1)); echo "  refused, exit $rc: $f"; continue
  fi
  miss=""
  if ! LC_ALL=C gcc -o "$TMP/o" "$TMP/o.c" $DEFS -w 2> "$TMP/cc"; then
    miss=$(grep -oE "undefined reference to .[A-Za-z_0-9.]+" "$TMP/cc" | sed 's/.*[^A-Za-z_0-9.]//' | LC_ALL=C sort -u | tr '\n' ' ')
    miss="${miss:-gcc rejects the C }"
    nolink=$((nolink+1)); echo "  does not link: $f: ${miss% }"
  fi
  {
    echo "### $f"
    if [ -n "$miss" ]; then echo "link=no ${miss% }"
    else
      out=$("$TMP/o" 2>/dev/null); rc=$?
      echo "rc=$rc"
      printf '%s\n' "$out" | sed 's/^/out=/'
    fi
    # ★ EVERY C ATTRIBUTE THE PROGRAM CARRIES, counted per kind. This column exists because
    # deleting src/emit/ silently dropped `cold`, `hot`, `noreturn` and `malloc`: the AST emitter
    # wrote them, the IR backend did not, `annot_gate` — the only instrument that compared
    # annotations — was retired in the same commit, and behaviour is identical because they are
    # hints. The baseline was then recorded from the backend that had already lost them, so it
    # could not see the loss either. A proof that reaches the optimizer is the project's whole
    # claim; a column that counts them is the cheapest way to notice when one stops arriving.
    grep -ohE '__attribute__\(\(([a-z_]+)' "$TMP/o.c" | sed 's/__attribute__((//' \
      | sort | uniq -c | awk '{print "at="$2" "$1}'
    # Every type the program declares, classified by how it is REPRESENTED.
    for nm in $(grep -ohE '^(typedef .*|\}) *[A-Za-z_][A-Za-z0-9_]*;' "$TMP/o.c" \
                | sed -E 's/.*[^A-Za-z0-9_]([A-Za-z_][A-Za-z0-9_]*);/\1/' | sort -u); do
      if grep -qE "struct $nm[[:space:]]*\{" "$TMP/o.c"; then echo "ty=$nm struct"
      else echo "ty=$nm scalar"; fi
    done
  } >> "$OUT"
  [ -n "$miss" ] || n=$((n+1))
done
echo "baseline: $n programs -> $OUT ($(wc -l < "$OUT") lines)${BE:+, recorded from $BE}"
echo "          and $nolink files that do not link, $refused that the compiler refuses: recorded as such, and named above"
