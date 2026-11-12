#!/usr/bin/env bash
# judge_ghost_conj_first.sh — ps2's loop (tests/functions/ghost_product_rank_pass.ln) is ranked
# within a capped search. f85 made its ghost stage (fd_rank_ghost) try each path's CONJUNCTIVE facts
# first: deciding every checked product's sign cases, a satisfiability question per case on a path
# of hundreds of facts, spent termination-nla's ps5 its termination account before the ranking was
# searched. Since f89 the loop no longer reaches the ghost stage: fd_rank's pass 3 (every stepping
# version together) ranks it, once each subset's scratch is given back to the loop's region (before,
# the region was full by pass 3 and its search never ran). So this asks for a ranking by pass 3 or
# by the ghost, at 120e6 (--finder-work=N, every account). Measured at bab5a72f + f89: ranked from
# 90e6 (pass 3); below that pass 2, which since f89 sets each quantity beside the cells the loop only
# reads and slices four rounds out, spends the capped account first (PE.18's local budgets are meant
# to end that coupling). At f85: ranked by its ghost from 55e6, from 66e6 without f85.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
T=$(mktemp -d); trap 'rm -rf "${T:?}"' EXIT
gcc -std=c99 -O2 -w -o "$T/jvc" "$ROOT/src/tools/judge_vc_driver.c" -I "$ROOT/src" || { echo "judge_vc_driver does not build"; exit 1; }
cp "$ROOT/tests/functions/ghost_product_rank_pass.ln" "$T/ps2.ln"
out=$(cd "$T" && timeout 120 ./jvc ps2.ln --judge --rank-stages --finder-work=120000000 2>&1)
n=$(echo "$out" | grep -c ' rank\.fall .* proved')
bad=$(echo "$out" | grep ' rank\.' | grep -v ' proved')
if [ "$n" -lt 1 ] || [ -n "$bad" ] || ! echo "$out" | grep -qE '^# rank-stage ps2_steps bb[0-9]* (ghost|pass3 [a-z-]+)$'; then
    echo "ps2's loop under a 120e6 cap: want it ranked by pass 3 or its ghost, got $n rank.fall proved"
    echo "$bad"; echo "$out" | grep '^# rank-stage'
    exit 1
fi
echo "ok: ps2's loop ranked under a 120e6 cap"
