# Using the Lain compiler

How to build the compiler, compile a program, run one without compiling it, and read what comes
back. This is about the **compiler**; for the language see [LANGUAGE.md](LANGUAGE.md), and for what
the language *is* rather than what this implementation does, the specification in [spec/](spec/).

Every command and every exit code on this page was taken from a run, and the flag table is checked
against `src/frontends/lain/args.h` by `scripts/gates/readme_gate.sh` in both directions: a flag
named here must be accepted, and a flag the compiler accepts must appear here.

---

## 1. Build the compiler

```bash
make
```

That is `gcc -std=c99 -O2 -Wall -Wextra` over a single translation unit. The equivalent by hand:

```bash
gcc -std=c99 -O2 -o lain src/frontends/lain/main.c -I src
```

`-O2` is not cosmetic: at `-O0` the compiler is roughly 122× slower on `bench/simd_lexer`, for
identical verdicts.

## 2. Compile a program

Lain emits C99 with GNU extensions (`__attribute__`, `__builtin_` functions, `__int128`, vector
types), which gcc and clang accept. There are two steps, and the second is an ordinary C compile:

```bash
./lain my_program.ln -o out.c                                        # Lain -> C
gcc out.c -o my_program -Dlibc_printf=printf -fno-strict-aliasing -w # C    -> executable
```

**Why `-D`.** The standard library declares C functions under a `libc_` prefix — today exactly
`libc_printf` and `libc_puts` — so that a Lain program's names cannot collide with C's during
compilation. The emitted C still calls them by those names, so each one used must be mapped back:

```bash
gcc out.c -o prog -Dlibc_printf=printf -Dlibc_puts=puts -fno-strict-aliasing -w
```

Omit a mapping a program needs and the linker reports an undefined symbol.

**Why `-w`.** Without it gcc warns `conflicting types for built-in function 'printf'`, because the
emitted declaration is `int32_t printf(uint8_t*, ...)`. The mismatch is real rather than spurious —
it is the prefix convention meeting gcc's built-in prototype — and it is a warning, not an error, so
the program still builds. `-w` silences it.

**Why `-fno-strict-aliasing`.** Belt and braces. A read or write through a raw pointer, which
`unsafe` may cast to any pointee type, is emitted as a copy of its bytes (`__builtin_memcpy`), which
C defines whatever type the memory holds, so a program reads the same at `-O0` and `-O2` without
the flag. The flag covers C edited by hand, and a pun through a `*volatile` pointer, which stays one
typed access.

**A flag to avoid.** Do not build with `-Ofast`. It turns on `-ffast-math`, which changes the results
of floating-point operations, and `-fallow-store-data-races`, which lets gcc write to memory at a
moment the program does not. `-O3` has neither.

**Where the output goes.** `-o` is relative to the **working directory**, not to the source file.
Without `-o` the C is written to `out.c`.

**Where imports are found.** `import std.math` reads `std/math.ln`, and where that path starts
depends on how you name the source file:

- **A relative path that does not climb** (`./lain demo/app.ln`): imports resolve from the
  **working directory**. Run the compiler from the directory that contains `std/` (the repository
  root), wherever the source file lives. Run it from `demo/` and the same import is
  `[E106] ... there is no module 'std.math' (no file 'std/math.ln')`.
- **An absolute path, or a relative one with a `..` in it** (`./lain /home/me/demo/app.ln`,
  `./lain ../demo/app.ln`): the compiler first changes to the **source file's directory**, and
  imports resolve from there. So `std/` must sit beside the file. `./lain sub/../app.ln` run from
  the repository root still finds `std/`, because the file's directory is the root itself. `-o`
  still resolves against the directory you ran the compiler from.

The same file can therefore build when named one way and not the other. When in doubt, compile
from the repository root with a relative path.

## 3. Run a program without emitting C

`--interpret` runs an accepted program on the IR's own semantics instead of emitting anything, and
**every proof the compiler discharged is checked as it is used**:

```bash
./lain my_program.ln --interpret ; echo "exit: $?"
```

The process exits with the value `main` returns (see §4 for the one catch). `--check-invariants`
implies `--interpret` and adds a stronger check: the range analysis's state at each block must
contain the running program's, so a proof that does not describe the real execution is caught rather
than believed.

> [!NOTE]
> The interpreter runs the IR's semantics, so it cannot see a wrongly-typed **IR** — it would
> execute the same mistake faithfully. It catches a wrong *analysis*, not a wrong *lowering*.

## 4. Exit codes

| code | meaning |
|:-----|:--------|
| `0` | success — the program was accepted and the C written |
| `1` | the program was refused, or the input could not be read, or a flag was not recognised |
| `70` | **internal error**: the compiler's own fault, not the program's — please report it with the source. Every exit-70 message begins `internal error:`; for instance a function that would reach code generation without having been analysed, or an analysis that did not reach a fixpoint. The one exception is `--check-certificate`: a message beginning `internal error: the certificate for` is a compiler bug only if this compiler wrote that certificate for this same program, since the search and the check then disagree. If the certificate was edited, or came from another build or program, the certificate is wrong |
| *other* | with `--interpret` only: the value `main` returned |

Two things worth knowing about the last row. An exit status is **8 bits**, so a returned value is
seen modulo 256: `main` returning 256 exits 0, and 300 exits 44. And a compile failure also exits 1,
so a program whose `main` legitimately returns 1 is indistinguishable from a refused one by status
alone — check stderr, which is empty on success.

## 5. Flags

```bash
./lain                      # prints a usage summary
./lain FILE.ln [options]
```

| Flag | Effect |
|:-----|:-------|
| `--help` | Print the option table and exit 0. |
| `-o <file>` | Write the emitted C to `<file>` (default `out.c`). A relative path resolves against the working directory. |
| `--target=<triple>` | Set the target triple used for layout and emission. |
| `--interpret` | Run the accepted program on the IR's own semantics (`src/ir/interp.h`) instead of emitting C. Every discharged proof is checked as it is used, and the process exits with the value `main` returns. |
| `--check-contracts` | Implies `--interpret`, and runs the program even when the analyses refuse it (the refusals are printed first). Every `requires`, `ensures` and loop `invariant` is evaluated as the program runs, over exact integers; the first that does not hold stops the run with `CONTRACT FAILED`, its place and which clause it was (exit 95). Every operation is still checked as `--interpret` checks it. A contract whose arithmetic leaves 128 bits stops the run as `NOT MODELLED` (exit 98) rather than guess. |
| `--check-erasure` | After emitting, lower the same program again with every `requires` and `ensures` removed, emit it, and require the two C texts to be byte-identical. It adds a check and skips none: a program is still emitted only when it is accepted. A difference is an internal error (exit 70). |
| `--trust-report` | For an accepted program, print on stdout what its guarantees rest on without proof, then compile as usual: each `extern` it calls (its C body, and what its declared effect row says it does not do, such as that it ends), each `assume` with its line, and each `unsafe` block that allowed an unchecked operation, with its dereferences, pointer casts, slice ownership casts and direct variant reads, and the note that each pointer is believed valid. It also counts the obligations proved. No mathematical fact is believed, and the report has no place for one. A refused program prints its errors and no report. |
| `--try-invariants` | For each `assert` inside a loop that is refused, compile the program again with the assert's condition added to the innermost loop's `invariant` clauses, and print what that compile found: the condition is proved as an invariant and the assert with it; or it is not true where the loop is entered (E146); or the loop does not keep it (E147); or it is proved and the assert still is not; or it cannot be an invariant there (it is not a contract over names visible at the loop). One more compile per assert, eight at most; the program is refused either way. Without the flag, the refusal of such an assert already names the loop and says what an invariant would owe. |
| `--check-invariants` | Implies `--interpret`. The range analysis's state at each block must contain the running program's, so a proof that does not describe the real execution is caught. |
| `--dump-ast` | Print the parsed syntax tree. |
| `--dump-effects` | Print the effect row the compiler uses for each function, the row that decides gcc's `pure` and `const` attributes and what is evaluated at compile time, one line each: `[effects] func say : {IO}`. It covers the functions defined in the file named on the command line, not those of the modules it imports, and the instances made from generics, under their instance names; a generic template has no row of its own and is not printed. An `extern` prints as `extern func NAME` with the row it declares, or every effect when it declares none. The rows come from the analyses, so a program they refuse still prints them, and one refused before them prints none. |
| `--dump-niche` | Print the niche-packing decision for each sum type. |
| `--dump-octagon` | Print the converged octagon state per basic block. A value that came from a named local prints as `%2:i`; the rest are temporaries. |
| `--dump-measures` | Print the measure behind each termination proof, in the program's own names, one line per loop or recursion — and `no measure found` for a loop that is about to be refused. By default it is the measure the judge certified, marked `(the judge's)`; another version of the compiler may certify a different one for the same loop. With `--judge=vra` it is the range analysis's measure and the reason it holds. |
| `--emit-certificate <file>` | Write what the range analysis found, per function, to `<file>`: the loop-header octagon states, each loop's and recursion's termination measure, element and return ranges, call-site ranges with the callee's certificate nested, and accumulator bounds. It is text meant to be read by a person. |
| `--certificate-roundtrip <file>` | Parse a certificate and print it back. This is the format's own test — emitting, parsing and re-emitting must give the same text — rather than a tool for everyday use. |
| `--check-certificate <file>` | Compile while CHECKING the certificates in `<file>` instead of searching for the proofs: each function's loop-header states and side facts are read from the file, every other state is rebuilt from them in one pass, and every stated fact is checked. A certificate that does not check is an internal error (exit 70), not a diagnostic. It attests the derivation, not the transfer functions the check shares with the analysis. |
| `--emit-ir <file>` | Write the module's Lain-IR to `<file>`, complete, in a versioned text grammar meant to be read by other programs (the grammar is in `src/ir/exchange.h`, and `scripts/gates/ir_exchange_check.py` reads it): every type with all its fields and flags, every function with its parameters' ownership, every instruction with its operands and attributes. It is written after the analyses, for a program they refuse too, so a second checker can judge the same IR the compiler judged. A program the front end refuses has no IR and leaves the file empty. What the analyses compute (effect rows, footprints, ranges) is not in it: those are claims a checker receives separately. |
| `--judge=shadow` | Let the range analysis decide, as `--judge=vra` does, and also run the judge beside it, reporting on stderr every check where the two disagree. Verdicts, the exit status and the emitted C are those of `--judge=vra`. The report follows the diagnostics, one line per check, each beginning `judge-shadow:`: `vra-only` (the range analysis proves a check the judge does not), `judge-only` (the judge proves one the range analysis refuses), `unowed` (a range-analysis check with no judge obligation), `outside` (a range-analysis check beyond what the judge can state) or `judge-extra` (an unproved judge obligation of a class the range analysis does not check), then one line of counts. The termination of each loop and of each recursive function is compared too, and the counts say how many of them both prove, how many only the judge proves, and how many termination checks were not judged. It is an instrument for comparing the two engines, not a statement about a program. |
| `--judge=authority` | The default, written out: the judge decides every bounds, overflow, division, assert, object-size and termination obligation. An obligation it does not prove refuses the program with that obligation's code; when the obligation is beyond what the judge models (`outside`) or past its budget, a second line says so. A compiler bug the judge detects is an internal error (exit 70). |
| `--judge=vra` | Let the range analysis decide every obligation on its own, without the judge, as the compiler did before the judge. It is kept to compare the two engines: it refuses programs the judge proves, such as an access guarded by a test over three quantities (`if i + j < a.len`), and still proves a few the judge refuses. Any mode other than `vra`, `shadow` and `authority` is refused. |
| `--own-kernel=shadow` | Do not let the ownership kernel refuse the program, for this compile: report instead, on stderr, every function where it and the linearity analysis disagree. By default the kernel enforces: it runs beside the linearity analysis and a function either one refuses is refused, under the linearity analysis's code for the same kind of error (E001, E002, E003, E016, E020, E021, E022, E040), at the use or the move that is wrong, or, for a value that is lost, where it was made. Where the linearity analysis already refuses a function, only its diagnostics are printed. Where the kernel cannot follow a function the linearity analysis accepts (a value that owes a release nested more than 24 fields deep, or in an array of more than 256 such elements; a value handed to a call it cannot see), the function is refused as past an implementation limit (E100), never taken to owe nothing. The kernel is the small checker meant to take over the ownership verdicts: it checks a witness (which states every place may be in at the entry of every block) against the ownership rules, and refuses a function when no such witness satisfies them. With this flag the verdicts, the exit status and the emitted C are the linearity analysis's alone, and the report follows the diagnostics, one line per function, each beginning `own-kernel:`: `kernel-only` (the kernel refuses a function the linearity analysis accepts, naming the rule and the line), `analysis-only` (the analysis refuses one the kernel accepts, with its codes) or `incomplete` (the kernel could not decide), then one line of counts. It is an instrument for diagnosis, not a statement about a program. |
| `--no-line-directives` | Omit `#line` directives from the emitted C. |

### Accepted and ignored

Three flags are accepted and do nothing. They are listed here rather than in the table above,
because a no-op documented as a feature is worse than an absent one:

- `--engine=…` and `--backend=…` — legacy selectors. There is one engine and one backend.
- `--no-w130` — the warning this suppressed was removed along with `proc`. The compiler's warnings
  are `W001` and `W002` (a name never read, a `var` never changed) and `W120` (a sum given a tag).

An unrecognised flag is an error rather than a filename, so a mistyped flag fails the build instead
of being read as a source path.

`--help` prints the same table and exits 0, and so does running `lain` with no arguments. An
unrecognised option prints it to stderr and exits 1. All three come from one table in the compiler,
so they cannot disagree with each other — and this page is checked against the flags the compiler
accepts, in both directions, so it cannot disagree with them either.

## 6. Reading a diagnostic

```lain
func narrowed(a i32, b i32) i32 {
    var s i32 = a + b     // ERROR [E086]
    return s
}
```

```
[E086] Error Ln 2, Col 5: arithmetic is not provably free of overflow
   |
 2 |     var s i32 = a + b     // ERROR [E086]
   |     ^
```

The code, the line and column, the message, the file position, and an excerpt with a caret under the
construct.

**The caret points at the operation that carries the obligation, which is not always the one you
expect.** Here it is under `var`, not under `a + b`: `+` *widens*, so the addition cannot overflow,
and what needs proving is the **narrowing** — storing a value that may not fit back into an `i32`.
Read the caret as "this is the step that needs a proof", not as "this is the suspicious-looking
operator".

A code is stable and means one thing: `LANGUAGE.md` §12.1 indexes them, and **Annex B of the
specification is the authority**, reconciled against the compiler's own strings by
`scripts/gates/spec_gate.sh`.

## 7. Checking the project itself

```bash
make test        # the test corpus: pass tests exit 0, fail tests exit non-zero
make gates       # every gate, including the documentation gates
make fuzz        # the fuzzers
```

The documentation gates are worth knowing individually, because each reads a different *kind* of
claim and "the gates are green" means much less than it sounds:

| gate | what it checks |
|:-----|:---------------|
| `readme_gate.sh` | every ```lain block on this page, README and LANGUAGE compiles — or fails, if it says it illustrates an error; every flag in both directions; every diagnostic code named; and every block marked `// VERIFY: exit N` is **run** |
| `spec_gate.sh` | Annex B against the codes the compiler emits, the PDF against its sources, and the specification's own examples |
| `quoted_diag_gate.sh` | a diagnostic quoted in a document is still what the compiler prints |
| `prose_gate.sh` | a probe per documented claim, each naming the claim and the code it expects |
