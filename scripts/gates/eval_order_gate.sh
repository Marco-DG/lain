#!/usr/bin/env bash
# eval_order_gate.sh: nothing in src/ depends on the order in which the C compiler evaluates arguments and operands.
#
# C leaves the order open, and the two compilers we build with differ: gcc evaluates arguments from right to left, clang from
# left to right. `ir_store(c->f, c->cur, slot, ir_lower_expr(c, e))`, where lowering e moves c->cur on, stored in the block
# after e with gcc and in the one before it with clang, and a compiler built with clang refused `raw = fopen(..) else panic(..)`
# (E003). 21 lines of lower.h had that shape (2026-12-29).
#
# eval_order.py computes what every function reads and writes, through all it calls, and reports neighbours of which one writes
# what the other reads or writes. eval_order_allow.txt names the reports that make no difference, each with its reason. To repair
# one, put the call into a statement before, or pass c to a helper that reads c->cur in its own body (irc_store, lower.h).
# eval_order_probe.c holds the shapes it must see and those it must not: a tool that sees nothing does not pass.
#
#   bash scripts/gates/eval_order_gate.sh
set -u; export LC_ALL=C.UTF-8
cd "$(dirname "$0")/../.."
G=scripts/gates; T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT
python3 -c 'import pycparser' 2> /dev/null || { echo "eval_order_gate: pycparser is missing (apt-get install python3-pycparser)"; exit 2; }
python3 $G/eval_order.py $G/eval_order_probe.c > "$T/probe" 2>&1
grep -q '^eval_order: ' "$T/probe" || { cat "$T/probe"; echo "eval_order_gate: the tool did not run"; exit 2; }
seen=$(grep -oE '^  [^ ]+ (bad|good)_[a-z_]+' "$T/probe" | awk '{print $2}' | sort -u)
want=$(grep -oE '\bbad_[a-z_]+\(' $G/eval_order_probe.c | tr -d '(' | sort -u)
if [ "$seen" != "$want" ]; then
    echo "eval_order_gate: the probe's reports are wrong (< expected, > reported)"; diff <(echo "$want") <(echo "$seen"); exit 1
fi
echo "eval_order_gate: $(echo "$want" | wc -l) bad shapes seen, $(grep -cE '\bgood_[a-z_]+\(' $G/eval_order_probe.c) good ones left alone"
python3 $G/eval_order.py --allow $G/eval_order_allow.txt src/frontends/lain/main.c src/frontends/cmin/cmin.c > "$T/src" 2>&1; rc=$?
cat "$T/src"
n=$(grep -oE '^eval_order: [0-9]+' "$T/src" | grep -oE '[0-9]+')
[ -n "$n" ] && [ "$n" -ge 2000 ] || { echo "eval_order_gate: ${n:-no} functions judged: the tool read nothing"; exit 2; }
[ $rc -eq 0 ] || { echo "eval_order_gate: the C compiler may choose here. Order it, or explain it in $G/eval_order_allow.txt"; exit 1; }
echo "eval_order_gate: PASSED"
