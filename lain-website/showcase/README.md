# showcase/

Sources of the specimens on the home tour (plan: `local/internal/design/website_home_and_language_plan_2026-12-09.md`).
A `NAME.mut.ln` is the same program after its one edit. Nothing here is shown unless the compiler was run on it:
the generator (to be written, `scripts/website/gen_showcase.py`) records verdict, emitted C and proof dumps, and
`scripts/gates/showcase_gate.sh` fails when the site's JSON differs from a fresh run.
Status 2026-12-09: sources copied from files that compiled (or failed with the quoted code) on HEAD 011aff03; the
generator and the gate are not written yet.
