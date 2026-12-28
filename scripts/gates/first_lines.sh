#!/usr/bin/env bash
# first_lines.sh M WHAT [INDENT] — the first M lines of its input, and how many there were when
# that is not all of them: "(8 of 338 warnings shown)". A list that is cut in silence reads as
# the whole list: 12 differences of 338 were once taken for all there were.
#   some_list | bash scripts/gates/first_lines.sh 8 warnings '  '
awk -v m="${1:?how many}" -v what="${2:?of what}" -v ind="${3:-}" \
    'NR <= m { print ind $0 } END { if (NR > m) print ind "(" m " of " NR " " what " shown)" }'
