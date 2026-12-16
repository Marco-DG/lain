#!/usr/bin/env bash
# The website's overview shows what the compiler printed for each program in
# lain-website/showcase/ (lain-website/app/language.generated.json). This regenerates it from a
# compiler built out of `git archive HEAD` and fails if anything differs: a changed diagnostic, a
# program that is no longer refused (or accepted), a grammar rule or a quoted sentence of
# LANGUAGE.md that moved. Fix by rerunning scripts/website/gen_showcase.py and reviewing the diff.
cd "$(dirname "$0")/../.." || exit 2
exec python3 scripts/website/gen_showcase.py --check
