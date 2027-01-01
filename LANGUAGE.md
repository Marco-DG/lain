<p align="center">
  <img src="assets/logo.png" alt="Lain Logo" width="600">
</p>

<p align="center">
  <a href="https://lain-blush.vercel.app/"><strong>Official Website</strong></a>
</p>

Lain is a statically typed, compiled programming language designed for embedded systems, safety-critical software, and systems programming. Memory safety and resource safety are checked at compile time, with no garbage collector, no reference counting and no run-time bounds checks.

In Lain, nothing important is invisible.

---

## Safety Guarantees

| Safety Concern | Guarantee | Mechanism |
|:---------------|:----------|:----------|
| **Buffer Overflows** | Impossible | Static verification (§8.6) proves every array access at compile time |
| **Use-After-Free** | Impossible | Linear types (`mov`) ensure resources are consumed exactly once |
| **Double Free** | Impossible | Ownership is linear; a resource is consumed exactly once |
| **Data Races** | Not checked | Lain has no threads before 1.0, and assumes that one thread runs the program (below). An interrupt-aware model (M2) is roadmapped. |
| **Null Dereference** | Prevented | Pointer dereference requires `unsafe` |
| **Memory Leaks** | Prevented | Linear variables must be consumed; forgetting is a compile error |
| **Division by Zero** | Impossible | A refinement (`b int != 0`) or a live guard (`if d != 0`) must establish it |
| **Integer Overflow** | Impossible | Checked at compile time and REJECTED (§17); `+%` wraps, `+\|` saturates, `+?` recovers — each by request |
| **Purity Violations** | Impossible | an effect the row does not name is rejected: I/O, allocation, a panic, or a loop that is not provably finite |

---

## Scope of the Guarantees

The table holds for a program the compiler accepts, except for what its `unsafe` blocks do
through a raw pointer, a pointer cast, a cast that changes who owns a slice or a direct variant read, and provided that each `assume` in
those blocks is true. Such a program has four properties.

- Every index is within its array or slice, every divisor is nonzero, and no arithmetic overflows
  and no conversion loses a value unless the program asks to wrap, saturate or test (`+%`, `+|`,
  `+?`, `as?`).
- Every value is written before it is read, every linear value is consumed exactly once, no
  reference outlives its value, and nothing else reaches a value while it is borrowed with `var`.
- Every function does only what its effect row names, and returns unless its row names `diverge`,
  provided that each extern function it calls returns (§5.5).
- Every refinement, `requires`, `ensures`, `invariant`, `assert` and `decreasing` holds where the
  program states it.

Bounds, arithmetic, termination and the stated facts are proved by certificates, which a checker
separate from the search for proofs accepts before any C is written. Initialisation, ownership,
borrowing and effect rows are decided by the compiler's own analyses. For one program,
`lain --trust-report` lists the externs, `assume`s and `unsafe` waivers its guarantees rest on.

**What is trusted.** A bug in any of these parts could make the compiler accept a program that
lacks the properties above.

| Part | What a bug there could do |
|:-----|:--------------------------|
| The front end: lexer, parser, type checker (`src/frontends/lain/`) | give a program a meaning other than the one written, such as the wrong type for an expression or the wrong declaration for a name |
| The lowering to Lain-IR (`src/frontends/lain/lower.h`) | give the analyses and the C emitter a program other than the source, so the proofs are about the wrong program |
| The ownership, initialisation, effect and write-footprint analyses (`src/analysis/`) | accept a use after a move, a read before a write, a second path to a borrowed value or an effect the row does not name, or let a caller keep a fact about memory a call writes |
| Borrow disjointness, decided by the range analysis (`src/analysis/vra.h`) | take two borrows of one element for borrows of different elements, so the exclusive-borrow rule, and the `restrict` the C is given, rest on a false fact |
| The obligation generator (`src/judge/gen.h`, with `fieldwrites.h` and `typed.h` beside it, and `ir_int_ends` in `src/ir/ir.h`, the least and the greatest value of a type) | leave out an obligation, or state one wrongly, so that the checker proves the wrong fact |
| The certificate checker (`src/judge/kernel.h`, `src/judge/format.h`) | accept a certificate that does not prove its obligation |
| The recipes in the judge's test driver (`src/tools/judge_vc_driver.c`) that evaluate on real runs each fact the generator assumes | let a wrong assumption pass those tests |
| Type layout (`src/ir/layout.h`) | give a type a size, alignment or field offset other than the C compiler's, so a proof about `@sizeof` or an offset is false in the binary |
| The C emitter (`src/ir/emit_c.h`) | write C whose meaning differs from the IR that was proved, or C with undefined behaviour the proofs did not consider |
| The C compiler and the C library | compile the C wrongly, or misbehave inside a library call |
| Each `extern`'s declared effect row | let a function that performs I/O, allocates, panics or never returns be called where its row says it does not |

The search for invariants and ranking functions (`src/solver/`) is not trusted, and neither is the
range analysis where it only proposes facts to that search. A wrong answer from either is a
certificate the checker refuses, which costs a proof and never makes a false one.

**What is not claimed.**

- **Anything about a second thread.** Every guarantee assumes that one thread runs the program. An
  `extern` can start another, with no `unsafe` in the program, and so can an interrupt or a signal
  handler run in the middle of a function. If one of them uses memory the program uses, the
  guarantees above no longer hold.
- **Running out of stack or heap.** A recursion with a measure is accepted however deep it goes.
  `depth` below is accepted; its C crashes when built with `gcc -O0`, and exits normally with
  `-O2`, where gcc turns the recursion into a loop. When the heap is exhausted `std.mem`'s `mem_alloc`
  returns `none`, and what to do then is the program's to say.

  ```lain
  func depth(n u32) u32 {
      if n == 0 { return 0 }
      return depth(n - 1) +% 1
  }

  func main() i32 {
      return (depth(4000000000) % 2) as i32
  }
  ```
- **Time.** A function that returns may take any time to do it.
- **That two resource values are two resources.** Each value of a linear type is released exactly
  once, but a value built from a raw integer, such as `Fd(1)`, is trusted to own what it wraps:
  building two from one descriptor closes it twice (§4.3).
- **That an extern call returns**, does only what its row says (§5.5), keeps no pointer to a `var`,
  array or text argument after it returns, and does not use a raw pointer it kept to write a place
  that is lent (§10.2).
- **What `unsafe` waives (§11.2), and what `assume` states.** Inside `unsafe` a pointer that is
  read or written through, or made from an integer, is believed valid, and a variant's field read
  without a `case` is believed to belong to the variant the value holds. An `assume` is believed.
- **Clean-up on `panic`.** A `panic` ends the program at once without running `defer` (§6.7), so a
  linear resource held at that point is not released by the program.
- **Freedom from data races.** There are no threads before 1.0, as the table says.

---

## Compilation Model

```
.ln source -> [Lain Compiler] -> out.c -> [gcc/clang] -> executable
```

All safety checks (ownership, borrowing, bounds, purity, pattern exhaustiveness) happen during compilation. The generated C contains no run-time checks other than those the program asks for (`+?`, `as?` with `else`, `panic`).

---

## Quick Start

**Build the compiler** (from the repository root):
```bash
make
# or, by hand:
gcc -std=c99 -O2 -o lain src/frontends/lain/main.c -I src
```

**Compile a Lain program:**
```bash
# Step 1: Lain -> C
./lain my_program.ln -o out.c

# Step 2: C -> Executable
gcc out.c -o my_program -Dlibc_printf=printf -Dlibc_puts=puts -fno-strict-aliasing -w

# Step 3: Run
./my_program
```

> [!NOTE]
> `import std.…` resolves the module path relative to the **working directory**, so run the
> compiler from the repository root (the directory containing `std/`) when an example imports
> from the standard library.

**Run the test suite:**
```bash
make test                          # or: bash scripts/gates/run_tests.sh
```

---

## Language Reference

---

## 1. Lexical Structure

### 1.1 Keywords

The following identifiers are reserved keywords and cannot be used as variable or function names.

**Core keywords:**
| Keyword | Purpose |
|:--------|:--------|
| `var` | Mutable variable declaration |
| `mov` | Ownership transfer (move semantics) |
| `type` | Type definition (structs, enums, ADTs) |
| `func` | Pure function declaration |
| `effects` | Declares a function's effect row (`io`, `diverge`, `raises`, `alloc`) |
| `return` | Return a value from a function |
| `if` | Conditional branch |
| `else` | Default branch in conditional/case |
| `for` | Range-based for loop |
| `while` | While loop |
| `decreasing` | Termination measure for bounded `while` in `func` |
| `break` | Exit the innermost loop |
| `continue` | Skip to the next iteration |
| `case` | Pattern matching |
| `in` | Range iteration / membership in a range or a list of constants, as a constraint or a bounds-proving condition |
| `and` | Logical AND |
| `or` | Logical OR |
| `true` | Boolean true literal |
| `false` | Boolean false literal |
| `as` | Type cast operator |
| `import` | Module import |
| `extern` | External (C) declaration |
| `unsafe` | Unsafe block |
| `c_include` | Reserved: refused (`[E100]`); an `extern` declares the C function itself (§10.1) |
| `defer` | Defer execution until end of scope |
| `comptime` | Compile-time branch — only `comptime if` is implemented (§20) |
| `assert` | A fact the compiler must prove where it is written (§6.8) |
| `assume` | A fact the compiler takes without proof, inside `unsafe` only (§6.8) |
| `try` | Pass a union's marker on to the caller (§14.4) |

> [!NOTE]
> **Reserved**: `use` is recognised by the lexer and refused as an identifier or a field name; the
> module-level `use` form is not implemented, and this implementation refuses it with `[E100]`.
> `macro`, `expr`, `pre`, `post`, `end`, `export`, `fun` and `undefined` are **not** reserved —
> each is usable today as an ordinary identifier and as a struct field name.
> There is no `fun` alias for `func`, and no `undefined` initializer.

### 1.2 Operators & Punctuation

**Arithmetic operators:**
| Operator | Description |
|:---------|:------------|
| `+` | Addition |
| `-` | Subtraction / Unary negation |
| `*` | Multiplication / Pointer dereference |
| `/` | Division |
| `%` | Modulo |

Each of `+ - * /` also has a wrapping (`+%`), a saturating (`+|`) and, except `/`, a checked (`+?`) form; §17 says when you need one.

**Comparison operators:**
| Operator | Description |
|:---------|:------------|
| `==` | Equal |
| `!=` | Not equal |
| `<` | Less than |
| `>` | Greater than |
| `<=` | Less than or equal |
| `>=` | Greater than or equal |

**Logical operators:**
| Operator | Description |
|:---------|:------------|
| `and` | Logical AND (keyword) |
| `or` | Logical OR (keyword) |
| `!` | Logical NOT (prefix) |

**Bitwise operators:**
| Operator | Description |
|:---------|:------------|
| `&` | Bitwise AND |
| `\|` | Bitwise OR |
| `^` | Bitwise XOR |
| `~` | Bitwise NOT (complement) |
| `<<` | Left shift |
| `>>` | Right shift |
| `<<%` | Left shift that discards the bits shifted out |

**Assignment operators:**
| Operator | Description |
|:---------|:------------|
| `=` | Assignment |
| `+=` | Add and assign |
| `-=` | Subtract and assign |
| `*=` | Multiply and assign |
| `/=` | Divide and assign |
| `%=` | Modulo and assign |
| `&=` | Bitwise AND and assign |
| `\|=` | Bitwise OR and assign |
| `^=` | Bitwise XOR and assign |
| `<<=` | Left shift and assign |
| `>>=` | Right shift and assign |

> [!NOTE]
> `x += e` evaluates the place `x` once, so it is not always `x = x + e` (§7.5).

**Other punctuation:**
| Symbol | Description |
|:-------|:------------|
| `(` `)` | Grouping, function calls, construction (`Point(1, 2)`) |
| `[` `]` | Array indexing, array/slice type syntax |
| `{` `}` | Blocks, struct/ADT bodies |
| `.` | Field access, module path separator |
| `..` | Range (exclusive end) |
| `..=` | Range (inclusive end) |
| `...` | Variadic parameters (in `extern` declarations) |
| `,` | Separator in lists |
| `:` | Match arm separator, sentinel in slice types |
| `;` | Statement terminator (optional) |

### 1.3 Literals

**Integer literals:**
```lain
42          // Decimal integer
0           // Zero
-1          // Negative (unary minus + literal)
0xFF        // Hexadecimal: 255
0b1010      // Binary: 10
0o17        // Octal: 15
1_000_000   // An underscore between digits is a separator, nothing more
```

**Character literals:**
```lain
'A'         // Character literal
'\n'        // Escape sequence
'\0'        // Null character
```

Recognized escape sequences: `\n` (0x0A), `\t` (0x09), `\r` (0x0D), `\0` (0x00), `\\` (0x5C), `\"` (0x22), `\'` (0x27), and `\xHH`, a byte given as exactly two hex digits (`\x41` is `A`).

**String literals:**
```lain
"Hello, World!\n"    // String literal with escape sequence
```
String literals have type `u8[:0]` (null-terminated sentinel slice). They expose two fields:
- `.data`: pointer to the raw bytes (`*u8`)
- `.len`: length of the string, excluding the sentinel

```lain
extern func libc_printf(fmt *u8, ...) i32 effects io

func main() i32 effects io {
    var s = "Hello"
    libc_printf("Length: %zu\n", s.len)  // 5
    libc_printf("Content: %s\n", s.data) // Hello
    return 0
}
```

### 1.4 Comments

```lain
// Single-line comment
/* Multi-line
   comment */
```

### 1.5 Statement Termination

Semicolons are **optional**. A line end inside `(` or `[` is not a terminator, so an argument
list, a parameter list or a parenthesised condition may span lines. Both styles are valid:

```lain
var x = 10;    // With semicolon
var y = 20     // Without semicolon
```

---

## 2. Type System

### 2.1 Primitive Types

**Integers:**

| Type | Description | C Equivalent |
|:-----|:------------|:-------------|
| `int` | Alias of `i32` | `int32_t` |
| `i8` | Signed 8-bit integer | `int8_t` |
| `i16` | Signed 16-bit integer | `int16_t` |
| `i32` | Signed 32-bit integer | `int32_t` |
| `i64` | Signed 64-bit integer | `int64_t` |
| `u8` | Unsigned 8-bit integer | `uint8_t` |
| `u16` | Unsigned 16-bit integer | `uint16_t` |
| `u32` | Unsigned 32-bit integer | `uint32_t` |
| `u64` | Unsigned 64-bit integer | `uint64_t` |
| `isize` | Signed pointer-sized integer | `int64_t` (64 bits in this implementation) |
| `usize` | Unsigned pointer-sized integer | `uint64_t` (64 bits in this implementation) |
| `i1` … `i64`, `u1` … `u64` | Any width from 1 to 64 bits (`u3`, `i12`) | the narrowest `intN_t` that holds it |

> [!NOTE]
> Fixed-width integer types require `<stdint.h>` in the generated C code (included automatically).
> `int` is an alias of `i32`, identical in every respect.
> **Overflow** is a compile-time error, not a wrap: an operation that may overflow is `[E086]` unless the compiler proves it cannot, and wrapping is written when it is meant (`+%`, §17).

**Floating-point:**

| Type | Description | C Equivalent |
|:-----|:------------|:-------------|
| `f32` | 32-bit IEEE 754 floating-point | `float` |
| `f64` | 64-bit IEEE 754 floating-point | `double` |

Floating-point types support the standard arithmetic operators (`+`, `-`, `*`, `/`) and comparison operators. The modulo operator `%` is **not** available for floating-point types.

A float is initialised from a float literal. An integer literal is **not** implicitly converted:
`pi f64 = 3` is `[E012] implicit conversion between float and integer`, and the message asks
for an explicit `as` cast.

```lain
func main() i32 {
    pi f64 = 3.14159
    radius f32 = 5.0
    n i32 = 7
    scaled f64 = n as f64
    return 0
}
```

**Boolean:**

| Type | Description | C Equivalent |
|:-----|:------------|:-------------|
| `bool` | Boolean type with values `true` and `false`, stored as the byte 0 or 1 | `_Bool` |

```lain
extern func libc_printf(fmt *u8, ...) i32 effects io

func main() i32 effects io {
    x bool = true
    y bool = false

    if x and !y {
        libc_printf("x is true\n")
    }
    return 0
}
```

### 2.2 Implicit Integer Widening

Lain allows **implicit widening**: a value of lower rank can be used where a higher-rank type is expected, without an explicit cast.

**Rank hierarchy:**

| Rank | Types |
|:-----|:------|
| 1 | `u8`, `i8` |
| 2 | `u16`, `i16` |
| 3 | `u32`, `i32`, `int` |
| 4 | `u64`, `i64` |
| 5 | `usize`, `isize` |

A value of a lower rank may be used where a higher rank is expected when the higher type holds every
value of the lower. Any other conversion between integers, `i8` to `u16` for one, is accepted without
a cast where the compiler proves that the value fits, and is `[E086]` where it does not (§17).
Conversions between `float` and `int` and pointer casts are always written with `as`.

`+`, `-` and `*` give a type wide enough for every result: `u8 + u8` is a `u9`, `i32 * i32` an `i64`.
`&`, `|` and `^` give the higher-rank operand's type, and of an unsigned and a signed operand of one
width the unsigned one, whichever is on the left. §17.1 has the whole rule.

```lain
var x u8 = 42
var y int = x           // OK: implicit widening u8 -> int
var z = x + 1000        // exact: 1042, in a type one bit wider than int

var n i32 = 200
var b = n as u8         // proven: 200 fits u8
var f = n as f64        // widening, always fits
// `n as u8` at n = 1000 is [E086]. `as` is the PROVEN tier; `as?` `as%` `as|` are the
// checked, wrapping and saturating ones.
```

### 2.3 Pointer Types

Pointer types use the prefix `*` syntax:

```
*int       // Pointer to int (shared, read-only)
*var int   // Writable pointer to int
mov *int   // Owned pointer (linear)
*u8        // Pointer to u8 (C string compatible)
*void      // Opaque pointer (like C's void*)
```

| Syntax | Mode | C Equivalent |
|:-------|:-----|:-------------|
| `*T` | Read-only: a write through it is `[E009]` | `T*` |
| `*var T` | Writable | `T*` |
| `*volatile T`, `*volatile var T` | Every access through it is kept (§11.3) | `volatile T*` |
| `mov *T` | Owned (linear) | `T*` |

Reading or writing through a raw pointer is only allowed inside `unsafe` blocks (see §11). Taking an address, `&x`, is not: making a pointer is safe (§11.4).

### 2.4 Array Types

Arrays are fixed-size, stack-allocated collections. The size is part of the type.

A declaration names the element type and the length. Elements may be written one at a time, or
given as a literal, and an index reads back:

```lain
func main() i32 {
    var arr int[3]
    arr[0] = 10
    arr[1] = 20
    arr[2] = 30

    var bytes u8[256]
    bytes[0] = 1

    lit int[3] = [10, 20, 30]
    x = lit[0]
    return x
}
```

Array indices are **statically verified** at compile time. Accessing an out-of-bounds index is a compile error (see §8).

### 2.5 Slice Types

Slices are dynamic views into arrays. They consist of a pointer and a length.

```lain
func main() i32 {
    var arr int[5] = [1, 2, 3, 4, 5]
    s int[] = arr[0..3]       // Slice of elements [0, 1, 2]
    return s.len as i32
}
```

All slice types (`T[]`) expose two fields:
- `.data`: pointer to the underlying data (`*T`)
- `.len`: number of elements in the slice

**A slice borrows what it views, unless it is owned.** An owned slice, `mov T[]`, stands for storage
that has to be released, as an owned pointer does: a `mov items u8[]` field, a `mov s u8[]`
parameter, the result of a function that returns `mov u8[]`. A plain slice never becomes one: a part
of an array, a text, an array literal and a slice this function was only lent are each `[E012]`
there, since whoever releases it would release storage that is not its own.

```lain
type Lines { mov text u8[], n i32 }

func main() i32 {
    a u8[4] = [1, 2, 3, 4]
    l = Lines(a[0..4], 1)       // ERROR [E012]: the storage is a's, not the slice's to give away
    return 0
}
```

Two casts change who owns the storage, and both are written inside `unsafe`, because nothing can
check them. `s as mov T[]` says that the storage is this slice's to give away, which is how an
allocator makes its result. `_ = mov s as T[]` lets the storage go: somebody else releases it, or has
just done so. The function that frees a slice gives C the address, `s.data`, and then lets `s` go.
Neither changes the length or claims a terminator. Without `mov`, `s as T[]` only views `s`, as
`s[0..s.len]` does.

```lain
extern func malloc(n usize) mov *void effects io, alloc
extern func free(p mov *void) effects io

type Block { bytes u8[4] }

func make() mov u8[] effects io, alloc {
    unsafe {
        p = malloc(4) as mov *var Block
        p.bytes = [1, 2, 3, 4]
        s = p.bytes[0..4] as mov u8[]     // the slice owns the storage,
        _ = mov p as *Block               // and p no longer does
        return mov s
    }
}

func release(mov s u8[]) effects io {
    unsafe {
        free(s.data as *void as mov *void)
        _ = mov s as u8[]                 // released on the line above
    }
}

func main() i32 effects io, alloc {
    release(make())
    return 0
}
```

`std.mem` has `release` for an element of any type that owns nothing: `mem_free_slice(mov s)`.

An owned slice never becomes a plain one by itself either: a plain slice owes nothing, so nobody
would release the storage. A binding, a field, a payload and an assignment take what they are given,
with `mov` or without, and an argument lends a value that has a name:

```lain
func count(b u8[]) usize { return b.len }

func pass(mov b u8[]) mov u8[] {
    n = count(b)                // lent: b is still ours
    p u8[] = b                  // ERROR [E012]: nobody would release it
    return mov b
}
```

**A slice is written through only if `var` was written where it was made.** `var a[0..3]` lends the
array, so the slice can write it; so can a `var u8[]` parameter, and a `var u8[]` result. A plain
`a[0..3]` reads. A slice does not say what it views, so one kept in a struct is always read-only: it
may be text, which is in read-only memory.

```lain
type Lexer { src u8[], pos usize }

func main() i32 {
    var a u8[4] = [1, 2, 3, 4]
    var s = var a[0..3]
    s[0] = 9                     // writes a[0]
    var l = Lexer("let x", 0)
    l.pos = 1
    l.src[0] = 9                 // ERROR [E009]
    return a[0] as i32
}
```

```
[E009] Error Ln 9, Col 5: cannot write to an element or field of a slice kept inside 'l': a slice held by a struct, a variant or an array is read-only, since it may view text or a constant. Write the array it views, or keep an array there.
   |
 9 |     l.src[0] = 9                 // ERROR [E009]
   |     ^
```

The name needs no `var` for that: with `s = var a[0..3]`, `s[0] = 9` writes a[0] and `fill(var s)` lends
the elements. A `var` before the name lets the name be given another slice, and only that:
`var s = a[0..3]` is a slice that can be replaced (`s = b[0..2]`) and not written through, and so is
`var s u8[] = var a[0..3]`: the type `u8[]` is a read-only slice, as it is for a parameter. A text is
the one exception: `var s = "abc"` is a copy, and may be written unless `s` is also given another
text.

**Sentinel-terminated slices** promise that a `0` follows the last element, the terminator a C
string ends with and a C API scans for. The sentinel is always `0`, written `u8[:0]`; any other
spelling, `'\0'` included, is `[E100]`. The representation is the same as `u8[]`'s, a pointer and
a length:

```
u8[:0]     // Null-terminated byte slice (C string compatible)
```

The `0` is readable: on a `u8[:0]`, `s[s.len]` is the sentinel. A scan for the terminator then needs
no bound test of its own, and it is proved to stay in bounds and to end:

```lain
// VERIFY: exit 0
func cstrlen(s u8[:0]) usize {
    var i usize = 0
    while s[i] != 0 {
        i = i + 1
    }
    return i
}

func main() i32 {
    if cstrlen("hello") != 5 { return 1 }
    return 0
}
```

Only a read may name `s.len`: `s[s.len] = 1` is `[E085]`, as on a plain `u8[]`.

**A length in the type.** The brackets may state the length: `u8[<= 4]` has at most four elements,
`u8[n]` exactly `n`. On a parameter each call must prove it (`[E087]`), and on a result each return
(`[E086]`). The other side then knows it:

```lain
// VERIFY: exit 0
func take(s u8[], n usize <= s.len) u8[n] {
    return s[0..n]                  // proved here
}

func main() i32 {
    t u8[8] = [1, 2, 3, 4, 5, 6, 7, 8]
    three = take(t[0..8], 3)
    if three[2] != 3 { return 1 }   // known here: no test of three.len
    return 0
}
```

The length is compared with a number, a module constant, a parameter, a parameter's `.len`, or a sum
or difference of these. A signed one may be negative, and is compared as the number it is: with
`n i32` = -3, no slice is a `u8[<= n]` and every slice is a `u8[>= n]`. A result's may not name a `var` parameter, whose value can change before the
return. A struct's field may state its length too, compared with a constant (§2.7).

In any other place nothing would keep the length, so it is refused (`[E132]`): in a local, a module
constant, a variant's payload, a union's value, a marker's field, and in a function type:

```lain
func main() i32 {
    t u8[8] = [1, 2, 3, 4, 5, 6, 7, 8]
    r u8[<= 4] = t[0..8]            // ERROR [E132]: write u8[]
    return r[0] as i32
}
```

`u8[4]`, with a number alone, is an array of four elements and not a slice (§2.4). A function cannot
return one (`[E088]`); a result that is a slice of exactly four is `u8[== 4]`. With `K = 4`, `u8[K]` is
the same array in a local, a module constant, a field and a payload, and a slice of exactly `K`
elements on a parameter and a result.

### 2.6 String Literals

String literals have type `u8[:0]` (null-terminated sentinel slice). One may also fill a fixed array,
`tag u8[4] = "RIFF"`, and then it has exactly the array's length, with no `0` after it. A longer or a
shorter one is `[E012]`.

```lain
var greeting = "Hello, Lain!"       // Type: u8[:0]
var msg u8[:0] = "Explicit type"    // Explicit annotation
```

Strings can be passed to functions expecting `u8[:0]`, C functions included (§10.2), and to C functions that
expect a `*u8` via `.data`:

```lain
extern func libc_printf(fmt *u8, ...) i32 effects io

func greet(msg u8[:0]) effects io {
    libc_printf("Message: %s\n", msg.data)
}

func main() i32 effects io {
    greet("hi")
    return 0
}
```

The `effects io` is not decoration. A `func` with no row claims to do nothing observable, so one
that calls `libc_printf` without it is `[E011]` — see §5.2.

### 2.7 Struct Types

Structs are defined using the `type` keyword.

**Definition:**
```lain
type Point {
    x int
    y int
}
```

Two values of one struct type compare with `==` and `!=`, field by field (a float field as IEEE
754 compares it, an array field element by element); a struct with a slice, a union or an enum
with fields among its fields has no `==` (`[E012]`, naming the field). A plain enum compares too.

A struct is built positionally, by field name (`Point(y: 20, x: 10)`, any order, every field
named once), or declared and filled field by field. Reading a field uses the same dotted name, and assigning a struct **copies** it, so writing through the copy leaves the
original alone (for non-linear structs):

```lain
type Point {
    x int
    y int
}

func main() i32 {
    p = Point(10, 20)         // positional construction
    r = Point(y: 20, x: 10)   // by field name: the same value
    if r.x != p.x { return 1 }

    x = p.x                   // field access
    y = p.y

    var p2 = p                // a struct assignment copies
    p2.x = 30
    if p.x != 10 { return 1 } // p is untouched

    if p2 == p { return 2 }   // structs compare field by field
    var q Point               // declared, then filled field by field
    q.x = 10
    q.y = 20

    return x + y + q.x + p2.x
}
```

**Linear fields:**
Struct fields annotated with `mov` indicate ownership and make the containing struct **linear** (move-only):

```lain
extern type FILE         // C's opaque FILE

type File {
    mov handle *FILE     // Owned handle; makes the struct linear
}
```

**Field invariants:**
A field may state a fact that holds for the struct's whole life. It is proven wherever the value
is built or the field is written ([E121] otherwise), and it is a fact wherever the field is read:

- `pos usize in 0..text.len` — `pos` is a valid index into the slice or array field `text`,
  always below its length; `in 0..=text.len` for a cursor that may rest at the end;
- `pos u32 <= src.len` — a position against another field's length (`<`, `<=`, `>`, `>=`);
- `len usize <= cap` — a relation between two integer fields;
- `src u8[<= 4294967295]` — a bound on a slice field's length, in the brackets, as for a parameter.

```lain
type Lexer {
    src u8[<= 4294967295]
    pos u32 <= src.len
}
func skip_spaces(var l Lexer) {
    while l.pos < l.src.len and l.src[l.pos] == 32 {
        l.pos = l.pos + 1
    }
}
func main() i32 {
    var buf u8[4] = [32, 32, 97, 98]
    var l = Lexer(buf, 0)
    skip_spaces(var l)
    if l.pos != 2 { return 1 }
    return 0
}
```

The length bound is what lets `pos` be a `u32`: without it, `src.len` is a `usize` and
`l.pos + 1` could overflow over a source past 4 GB. A `var` reference to a field an invariant
relates (`bump(var l.pos)`) is refused, inside `unsafe` too, since a write through it would escape
the check; pass the struct (`var l`) instead.

**Layout, and asserting it:**
`@sizeof(T)` and `@alignof(T)` are the size and alignment of `T` as the C compiler lays it out
(`usize`). The size of a struct with no fields is 0, so `n / @sizeof(T)` needs a test that it is not
where `T` may be one (`[E015]`). A layout claim belongs in the program, not in a comment — a module-scope `assert`
states it where the type is declared, and a constant with no layout in it is checked by Lain
at once:

```lain
type Token {
    kind u8
    len u16
    pos u32
}
BUF usize = 64
assert @sizeof(Token) == 8
assert BUF % 16 == 0
func main() i32 {
    return 0
}
```

The operand must be a `bool` constant — literals, named constants, operators (the wrapping `+%` `-%` `*%` included), `as` and `as%`, `@sizeof`,
`@alignof` ([E133] otherwise). A false one is [E134]: from Lain when it can compute the value,
and from the C compiler (a `_Static_assert` carrying the same code) when it measures a type.

**Sending the bytes of a struct:**
Inside `unsafe`, `(&c) as *u8` gives the bytes of a struct, to send or to store. The struct is marked
`[ordered]`, which keeps its fields in the order of the declaration (`[E012]` without it). Between two
fields, and after the last, C may leave padding, so that each field is aligned. Nobody writes the
padding: it holds whatever was in that memory before, a piece of a password for example, and it goes
out with the fields. So a struct whose bytes leave the program declares its padding as fields:

```lain
extern func write(fd i32, from *u8, n usize) isize effects io

[ordered]
type Command {
    speed u32
    left u8
    right u8
    gap u8[2]          // the padding, as a field: it always has a value
}
assert @sizeof(Command) == 4 + 1 + 1 + 2

func send(c Command) bool effects io {
    unsafe { return write(1, (&c) as *u8, @sizeof(Command)) == 8 }
}

func main() i32 effects io {
    if !send(Command(500, 1, 0, [0, 0])) { return 1 }
    return 0
}
```

The `assert` adds up the sizes of the fields. If padding is left, the size is more than that sum, and
the program does not build (`[E134]`).

**Bit-exact packing — `[packed]`:**
A struct of `iN`/`uN` fields can be laid out bit-exactly in one integer — hardware registers,
protocol headers. Fields go in declaration order from bit 0, and the container is the smallest of
`uint8/16/32/64_t` that holds them:

```lain
[packed]
type Header {
    version u4
    flag u1
    priority u3
    length u8
}
assert @sizeof(Header) == 2
func main() i32 {
    var h = Header(7, 1, 5, 200)
    h.priority = 2
    if h.version != 7 or h.priority != 2 { return 1 }
    return 0
}
```

A read is a shift and a mask (an `iN` field is sign-extended); a write is a read-modify-write that
leaves the other fields alone. A field has no address, so a `var` reference to it or `&` of it is
[E121] — pass the whole struct instead.

**Declaration order — `[ordered]`:**
The compiler stores the fields of a struct by decreasing alignment, and the fields of each variant
of an ADT the same way, so that less space goes to padding. `[ordered]`, written before the `type`,
keeps them in the order of the declaration:

```lain
[ordered]
type Entry { used bool, key u64, tag u16 }
type Loose { used bool, key u64, tag u16 }

assert @sizeof(Entry) == 24     // used, 7 bytes of padding, key, tag, 6 more
assert @sizeof(Loose) == 16     // key, tag, used, 5 bytes of padding

func main() i32 { return 0 }
```

It is for a type whose bytes are read as something else: a file format, or memory from an allocator
that is viewed as entries. Without it, that cast is `[E012]`, inside `unsafe` too:

```lain
type Entry { used bool, key u64 }

func entry_at(p *var u8) *var Entry {
    unsafe { return p as *var Entry }     // ERROR [E012]: mark `Entry` [ordered]
}
```

A type that an `extern` signature names keeps its declaration order without the mark, since the C
code was written against it.

### 2.8 Algebraic Data Types (ADTs)

Lain uses a unified syntax for enums, tagged unions, and algebraic data types. All are defined with `type`.

**Simple enum (no data):**
```lain
type Color {
    Red,
    Green,
    Blue
}
```

**ADT with variant data:**
```lain
type Shape {
    Circle { radius int }
    Rectangle { width int, height int }
    Point                               // Unit variant (no data)
}
```

**Construction:**
```lain
type Color {
    Red,
    Green,
    Blue
}

type Shape {
    Circle { radius int }
    Rectangle { width int, height int }
    Point
}

func main() i32 {
    c = Color.Red
    shape = Shape.Circle(10)
    rect = Shape.Rectangle(5, 8)
    p = Shape.Point
    return 0
}
```

**Pattern matching & Data Extraction:**
See §6.5 for `case` expressions.

> [!IMPORTANT]
> The `case` expression is the **only** mechanism to safely extract data from an ADT variant. Lain does not permit direct property access (e.g., `shape.radius`) on an ADT, because the compiler cannot statically guarantee that the ADT currently holds that specific variant.

**Direct Field Notation (Unsafe Extraction):**
If you are certain of the active variant and need to bypass the branching overhead, you can extract the field directly using the variant name. This is **only allowed** inside an `unsafe` block.

```lain
// VERIFY: exit 0
type Shape {
    Circle { radius int }
    Point
}

func main() i32 {
    s = Shape.Circle(10)
    unsafe {
        r = s.Circle.radius      // Zero-overhead direct C union access
        if r as i32 != 10 { return 1 }
    }
    return 0
}
```

"Only inside `unsafe`" is enforced, and it has its own diagnostic:

```lain
type Shape {
    Circle { radius int }
    Point
}

func main() i32 {
    var s = Shape.Circle(10)
    var r = s.Circle.radius      // ERROR [E125]
    return r as i32
}
```

```
[E125] Error Ln 8, Col 13: direct ADT field access ('Shape.Circle') is only allowed inside an 'unsafe' block — destructure with `case` instead.
```

If the variant at runtime is actually a `Rectangle`, this will yield garbage data, living up to its `unsafe` name.

### 2.9 Opaque Types (`extern type`)

Opaque types declare a type whose size and layout are unknown to Lain. They can only be used behind pointers.

```lain
extern type FILE      // C's FILE struct
```

**Rules:**
- Can only be used as `*FILE`, never by value.
- Instantiating by value (`var f FILE`) is a compile error.

```lain
extern type FILE
extern func fopen(filename *u8, mode *u8) mov *FILE | none
extern func fclose(stream mov *FILE) int
```

### 2.10 The `void` Type

The `void` keyword represents the absence of a value. It is exclusively used for declaring opaque pointers (`*void`, analogous to C's `void*`).
Variables cannot be declared of type `void` (`var x void` is a compile error).

### 2.11 Nested Types

Not supported. `type Token.Kind { Identifier, Number }` is parsed, but nothing can name its
variants (`Token.Kind.Identifier` is `[E128]`), so no value of the type can be made. Give the type a
name of its own: `type TokenKind { Identifier, Number }`.

### 2.12 Nesting Limit

A type holds at most 16 levels by value. Each struct, enum, array or vector it contains, itself
included, is one level, and the fields of an enum's variant are one more:

```lain
type P { x i32, y i32 }     // 1 level
type Seg { a P, b P }       // 2: Seg, then P
type Path { s Seg[8] }      // 4: Path, the array, Seg, P
type Node { next *Node }    // 1: what a pointer refers to is not held
```

A program that uses a type holding more, as the type of a value or as what a pointer or slice
refers to, is refused where it first uses it (`[E100]`), a limit of this implementation. Hold an
inner level through a pointer, or flatten it.

---

## 3. Variables & Mutability

Lain enforces a clear distinction between immutable and mutable bindings.

### 3.1 Immutable Bindings (Default)

Variables declared by simple assignment are **immutable**. They must be initialized and cannot be reassigned.

```lain
x = 10           // Immutable binding
// x = 20        // ERROR: Cannot assign to immutable variable
```

### 3.2 Mutable Bindings (`var`)

The `var` keyword creates a mutable binding. A declaration may give an initial value or omit it —
omitting it costs nothing, which is how a large stack buffer is declared:

```lain
func main() i32 {
    var y = 10          // mutable, initialised
    y = 20

    var buffer u8[4096] // no initialiser: the storage is not written
    buffer[0] = 1

    return y
}
```

There is no `undefined` initialiser; `undefined` is an ordinary identifier, so
`var buffer u8[4096] = undefined` is `[E106] use of undeclared identifier`.

**Definite initialisation is enforced, and it is flow-sensitive.** Reading a variable the compiler
cannot show was written is `[E005]`, and a write on only one branch is not enough:

```lain
// ERROR: [E005] read of an uninitialised value — `n` is written on one path only
func main() i32 {
    var n i32
    if 1 == 1 {
        n = 7
    }
    return n
}
```

**A `var` that never changes is reported.** A `var` declared with a value and never changed after
it is reported with the warning `[W002]`, since it can be declared without `var`. A warning does not
stop the compile:

```lain
func scaled(x i32 >= 0 and <= 1000) i32 {
    var limit i32 = 100
    if x > limit { return limit * 2 }
    return x * 2
}
```

```
[W002] Warning Ln 2, Col 5: 'limit' never changes: declare it without `var`.
```

A change is an assignment, and also anything that may write the variable through another name:
passing it as `var x`, taking `&x`, writing an element or a field, or `@store` into it. A `var`
declared without a value is set later, and a reference binding such as `var x = var p.x` (§4.5)
uses `var` to name a place; neither is reported.

### 3.3 Type Annotations

Types can be optionally specified on any declaration:

```lain
var z int = 30            // Explicit type
var arr u8[5]             // Array with explicit type
name = "Lain"             // Inferred as u8[:0]
```

### 3.4 No Global Variables

What is declared at module (file) scope is a constant. A top-level `var` is `[E100]`: state that
several functions share is a struct they receive as a `var` parameter. This is why the effect row has
no `write` member: no function can write anything its signature does not show.

### 3.5 Binding vs. Assignment Disambiguation

- If `x` is **not** already in scope: `x = 10` creates a **new immutable binding**.
- If `x` **is** already in scope and was declared `var`: `x = 10` is an **assignment**.
- If `x` **is** already in scope and is immutable: `x = 10` is a **compile error**.

```lain
x = 10           // New immutable binding (x not in scope before)
var y = 20       // New mutable binding
y = 30           // Assignment (y was declared var)
// x = 40        // ERROR: x is immutable
```

**A name that is never read is reported.** Since `=` declares a name that is not in scope, a
misspelt assignment compiles: `totl = total +% a[i] as u32` declares `totl` and leaves `total` as it
was. A local that nothing reads is reported with the warning `[W001]`, and when a `var` declared
before it has a name one or two letters away, the warning names it:

```lain
func sum(a u8[]) u32 {
    var total u32 = 0
    for i in 0..a.len {
        totl = total +% a[i] as u32
    }
    return total
}
```

```
[W002] Warning Ln 2, Col 5: 'total' never changes: declare it without `var`.
[W001] Warning Ln 4, Col 9: 'totl' is never read: did you mean to change 'total'?
```

The program compiles, and `sum` returns 0. A name that begins with `_` is not reported.

`_` alone is not a name. `_ = e` computes `e` and binds nothing, as often as needed in one scope:

```lain
func step(var n i32) i32 {
    n = n +% 1
    return n
}

func main() i32 {
    var n = 0
    _ = step(var n)
    _ = step(var n)
    return n                 // 2
}
```

A parameter, a loop variable or a payload in a `case` pattern may be `_` too. Reading `_` is an error
(`[E106]`), and `var _ = e` is refused (`[E100]`). Discarding is not releasing: `_ = mov r` with `r`
linear is still `[E003]`. With a cast, `_ = mov r as T` inside `unsafe`, it lets go of `r` (§11.4).

### 3.6 Lexical Block Scoping

Variables declared within a block are only visible within that block:

```lain
func scoped() i32 {
    var total = 0
    if true {
        step = 20          // visible only inside this block
        total = total + step
    }
    return total           // 20; `step` is not in scope here
}

func main() i32 {
    return scoped()
}
```

> [!IMPORTANT]
> **Shadowing is forbidden**, not allowed. Re-declaring a name that is already in scope — in an
> inner block or the same one — is `[E013]`, so a name means one thing for the whole of its
> function. There is no inner variable that quietly replaces an outer one.

```lain
func f() i32 {
    var x = 10
    if true {
        var x = 20       // ERROR [E013]
        return x
    }
    return x
}
```

```
[E013] Error Ln 4, Col 9: 'x' is already a local of this function, and a name is declared once in its scope and never shadowed: rename this one
   |
 4 |         var x = 20       // ERROR [E013]
   |         ^
```

`panic` is the language's own name, and nothing is declared under it: no local, parameter, loop variable, function, constant or
type (`[E013]`). A call of it ends the program, and what follows is proved from that. A field and a variant may have the name.

## 4. Ownership & Borrowing

Lain guarantees memory safety without garbage collection through a strict **Ownership & Borrowing** system based on linear logic.

### 4.1 Ownership Modes

Every parameter, variable and field has one of three ownership modes:

| Mode | Syntax | Semantics | C Emission |
|:-----|:-------|:----------|:-----------|
| **Shared** | `p T` | Immutable borrow. Multiple shared references can coexist. | `T*` for a struct or an array, `T` for a number |
| **Mutable** | `var p T` | Exclusive read-write borrow. Only one at a time. | `T*` |
| **Owned** | `mov p T` | Ownership transfer. Value must be consumed exactly once. | `T` (by value) |

A shared parameter's elements and fields are read-only too, an array's or a slice's as well as a
struct's. A function that fills the caller's array declares it `var`, and the caller lends it:
`fill(var buf, 7)`.

```lain
func fill(var out u8[4], v u8) {
    out[0] = v
    out[3] = v
}

func clear(b u8[4]) {
    b[0] = 0                     // ERROR [E009]
}
```

```
[E009] Error Ln 7, Col 5: cannot write to an element or field of 'b', an immutable binding: its elements and fields are immutable too. Declare it `var`.
   |
 7 |     b[0] = 0                     // ERROR [E009]
   |     ^
```

### 4.2 Move Semantics (`mov`)

The `mov` operator transfers ownership of a value. After a move, the source variable is **invalidated**.

**Variable-to-variable move, and a move at a call site.** The moved-from variable is invalidated in
both cases, and the invalidation is what `mov` buys: it is why no second consumer can exist.

```lain
// VERIFY: exit 0
type Resource { id i32 }

func take_ownership(mov r Resource) i32 {
    return r.id
}

func main() i32 {
    var a Resource
    a.id = 1
    b = mov a                // a is moved into b; a is now invalid
    if b.id != 1 { return 1 }

    var c Resource
    c.id = 7
    if take_ownership(mov c) != 7 { return 2 }
    return 0
}
```

Touch the source after the move and the program is refused:

```lain
type Resource { id i32 }

func f() i32 {
    var a Resource
    a.id = 1
    var b = mov a
    return a.id              // ERROR [E001]
}
```

```
[E001] Error Ln 7, Col 12: use of a value that was already moved
```

**Returning ownership.** A constructor takes `mov` the same way a function does, so ownership
passes into the returned value:

```lain
// VERIFY: exit 0
type Resource { id i32 }
type Container { inner Resource }

func wrap(mov r Resource) Container {
    return Container(mov r)    // Transfer ownership into return value
}

func main() i32 {
    var a Resource
    a.id = 5
    c = wrap(mov a)
    if c.inner.id != 5 { return 1 }
    return 0
}
```

### 4.3 Linear Types

A type is **linear** if it has a `mov` field. Linearity also passes outward through containment —
a struct holding a linear value is linear — but never silently: a field whose type is linear must
itself be declared `mov`, and leaving the annotation off is `[E083]`. So a type's linearity is always
visible in its own declaration, at every level. A linear value must be consumed **exactly once**:

| violation | code |
|:----------|:-----|
| Not consumed before the end of its scope | `[E003]` |
| Consumed twice | `[E002]` |
| Consumed inside a loop | `[E002]` — consuming a value declared outside the loop from inside it *is* consuming it twice |
| Consumed on some paths but not others | `[E016]` |
| Moved without writing `mov` | `[E007]` |
| More than 63 resources in one value, a limit of this implementation | `[E100]`: split the value |

The rule holds **whatever the field's type**. A `mov` field of type `i32` makes its struct linear
exactly as a pointer would: an `i32` can perfectly well be a resource, a POSIX file descriptor being
the obvious one, so the compiler does not guess from the type whether a value needs releasing. A
`mov` field may be an enum (`mov held State`), a struct or a sum that owns nothing itself: it is
given away whole, once.

```lain
extern func close(fd mov i32) i32 effects io

type Fd { mov handle i32 }

func close_fd(mov {handle} Fd) effects io {
    close(mov handle)
}

func leak(mov f Fd) {         // ERROR [E003]
}
```

```
[E003] Error Ln 9, Col 15: a linear value is not consumed before it goes out of scope
```

**Linearity tracks values, not the resources they stand for.** Each `Fd` value is released exactly
once, but `Fd(n)` can be built from any integer in safe code, and each build is a new value.
Nothing ties two values that wrap the same descriptor:

```lain
extern func close(fd mov i32) i32 effects io

type Fd { mov fd i32 }

func close_fd(mov {fd} Fd) i32 effects io {
    return close(mov fd)
}

func main() i32 effects io {
    if close_fd(Fd(1)) != 0 { return 1 }
    return close_fd(Fd(1))     // compiles: a second value, and fd 1 is closed again
}
```

The second `close` fails with `EBADF`, and if another file had been given descriptor 1 in between,
it would close that file. A module constant of a resource type is the same: it is built anew at
each mention, so `close_fd(mov STDOUT_FD)` twice closes twice. The code that builds a resource value
from a raw integer is trusted to own what it wraps, as code inside `unsafe` is trusted (§11). Build
such a value only where the resource is acquired, in the function that calls `open`, and never from
a literal elsewhere.

Holding a linear value in another struct passes the obligation outward, and the annotation is what
makes that visible — omit it and the declaration itself is refused:

```lain
type Inner { mov tag i32 }
type Outer { inner Inner, n i32 }     // ERROR [E083]
```

```
[E083] Error Ln 2, Col 14: field 'inner' in struct 'Outer' has linear type but is missing `mov` annotation. Write it `mov inner Inner`.
```

In a generic type, `mov v T` makes every instance linear, and `v T` (which needs no annotation)
makes an instance linear exactly when its `T` is (§20.2).

**Taking a value apart consumes it, and hands over what it held.** A function that takes `mov`
and does nothing with it has not consumed the value: it has moved the leak one level up, and is
itself `[E003]`. A function that takes the value apart, `mov {raw} Handle`, has consumed the
`Handle` and now owns `raw`, which is owed in the same way. It goes on to the call that releases
it:

```lain
extern func handle_close(raw mov *u8) effects io

type Handle { mov raw *u8 }     // a mov field -> Handle is linear

func close_it(mov {raw} Handle) effects io {
    handle_close(mov raw)       // the field taken out is released here
}

func ok(mov h Handle) effects io {
    close_it(mov h)             // consumed exactly once
}

func main() i32 {
    return 0
}
```

Taking the value apart releases nothing by itself, so a `close_it` that drops `raw` is `[E003]`
at the field, named in the pattern or not:

```lain
type Handle { mov raw *u8 }

func close_it(mov {raw} Handle) {     // ERROR [E003]
}
```

```
[E003] Error Ln 3, Col 19: a linear value is not consumed before it goes out of scope
```

A function that means to drop a field without releasing it says so inside `unsafe`, where the
program takes the resource on itself. `_ = mov raw as *u8` lets go of the field: a cast to its own type
without the `mov`, given to no name:

```lain
type Handle { mov raw *u8 }
type Fd { mov handle i32 }

func forget(mov {raw} Handle) {
    unsafe { _ = mov raw as *u8 }       // nothing releases the pointer
}

func forget_fd(mov {handle} Fd) {
    unsafe { _ = mov handle as i32 }    // nor the descriptor
}

func main() i32 {
    return 0
}
```

Each violation, against that same pair. Not consumed:

```lain
extern func handle_close(raw mov *u8) effects io

type Handle { mov raw *u8 }

func close_it(mov {raw} Handle) effects io {
    handle_close(mov raw)
}

func leak(mov h Handle) {       // ERROR [E003]
}
```

```
[E003] Error Ln 9, Col 15: a linear value is not consumed before it goes out of scope
```

Consumed twice, and the loop case, which is the same violation rather than a separate one:

```lain
extern func handle_close(raw mov *u8) effects io

type Handle { mov raw *u8 }

func close_it(mov {raw} Handle) effects io {
    handle_close(mov raw)
}

func twice(mov h Handle) effects io {
    close_it(mov h)
    close_it(mov h)             // ERROR [E002]
}
```

```
[E002] Error Ln 11, Col 14: this value is moved twice
```

Consuming on one path and not another is `[E016]`, *"consumed on some paths but not others"*: every
execution path must agree, consuming the value or leaving it alone.

```lain
extern func handle_close(raw mov *u8) effects io

type Handle { mov raw *u8 }

func close_it(mov {raw} Handle) effects io {
    handle_close(mov raw)
}

func branchy(mov h Handle, c bool) effects io {
    if c {
        close_it(mov h)      // ERROR [E016]: the else path does not consume h
    }
}
```

```
[E016] Error Ln 11, Col 9: consumed on some paths but not others
```

And the transfer must be written: passing a linear value to a `mov` parameter without the keyword is
`[E007]`, so an ownership transfer is never silent.

```lain
extern func handle_close(raw mov *u8) effects io

type Handle { mov raw *u8 }

func close_it(mov {raw} Handle) effects io {
    handle_close(mov raw)
}

func implicit(mov h Handle) effects io {
    close_it(h)              // ERROR [E007]
}
```

```
[E007] Error Ln 10, Col 14: parameter 1 of 'close_it' is declared `mov`, so it takes the value: give the place up with `mov`
```

### 4.4 Borrowing Rules (Read-Write Lock)

Lain enforces a "Read-Write Lock" model at compile time:

1. **Multiple shared borrows** are allowed simultaneously.
2. **Exactly one mutable borrow** is allowed at a time.
3. **Shared and mutable borrows cannot coexist** for the same variable.

| Active borrows | Operation attempted | Result |
|:---------------|:--------------------|:-------|
| None | Shared borrow | OK |
| None | Mutable borrow | OK |
| Shared borrow(s) | Shared borrow | OK |
| Shared borrow(s) | Mutable borrow | **Error** `[E004]` |
| Mutable borrow | Any other borrow | **Error** `[E004]` |
| Any active borrow | Move | **Error** `[E004]`; `[E008]` when both are arguments of one call |

**Conflict example (compile error):**
```lain
type Data { v i32 }

func modify_both(a Data, var b Data) {
    b.v = a.v
}

func main() i32 {
    var data = Data(1)
    modify_both(data, var data)     // ERROR [E004]: shared AND mutable in one call
    return 0
}
```

#### Two-Phase Borrows

When calling a method via UFCS (e.g., `x.method(x.field)`), the compiler desugars it to `method(var x, x.field)`. Without special handling, the mutable borrow of `x` for the first parameter would block reading `x.field` for the second.

An argument is lent when the call **begins**, after every argument has been evaluated, from left to right:

```lain
// The addition WRAPS: `v.data + n` on two unbounded ints is a real overflow, and this
// example is about when an argument is lent, not about arithmetic.
type Vec { data int, cap int }
func push_n(var v Vec, n int) { v.data = v.data +% n }

func main() int {
    var v = Vec(0, 10)
    v.push_n(v.cap)      // OK: v.cap is copied before v is lent
    return v.data         // 10
}
```

An argument that is itself a call has finished by then. What it only read is free again, so
`v.push(v.len())` is legal too, and so is `scale(var v, length(v))`. What it was lent `var` is free
again as well: `add(tick(var log), tick(var log))` ticks twice, the left one first, and `v.push(v.pop())`
pops, and then `push` is handed `v` as `pop` left it. What its result still refers to is not free:
`fill(var v, view(v))`, with a `view` that returns a slice of `v`, lends `v` twice (`[E004]`).

A plain value is copied when its turn comes: in `pair(v.n, inc(var v))` the first argument is `v.n`
before `inc` changes it.

A struct, an array or a slice that a parameter takes without `var` is not copied, so no later argument
may change it, wherever in that argument the change is written. The same holds for whatever owns something, an
enum or an optional too: the function is handed what `s` owns, and `see(s, renew(var s))` would release it
before `see` looks. Only what owns nothing, as a number or an enum of numbers, is a plain value. A C function
is no exception, and a slice that it takes as a pointer is lent until it returns.

```lain
type Count { n i32 }
func bump(var c Count) i32 {
    c.n = c.n +% 100
    return c.n
}
func add(c Count, x i32) i32 { return c.n +% x }

func main() i32 {
    var c = Count(1)
    // add(c, bump(var c) +% 1)     // ERROR [E004]: `add` would read the changed c
    x = bump(var c) +% 1            // OK: the change is made first, and is seen to be
    return add(c, x)                // 203
}
```

The same holds for an array given to a constructor: `W(a, fill(var a))` is `[E004]`. A raw pointer kept in a
variable lends nothing (§11.3): with `p = &buf[0]`, `f(buf, read(0, p, n))` is accepted, and `f` sees what `read`
wrote, because `buf` is lent when the call of `f` begins.

#### Replacing What a `var` Place Owns

A place lent `var` belongs to the caller, who expects to find it whole. In between, the function may move
out what the place owns, if it puts a new value in before it returns:

```lain
import std.mem.{mem_free}
type Buf { mov data *u8, n usize }

func set_data(var b Buf, mov data *u8, n usize) effects io {
    mem_free(mov b.data)            // taken out
    b.data = mov data               // put back, before returning
    b.n = n
}
```

While `b.data` is out, `b` cannot be lent, and `b.data` cannot be read (`[E001]`); its other fields can. A
path that leaves the function without a new value there is refused, at the move:

```lain
import std.mem.{mem_free}
type Buf { mov data *u8, n usize }

func empty(var b Buf) effects io {
    mem_free(mov b.data)            // ERROR [E020]
}
```

```
[E020] Error Ln 5, Col 14: moved out of `b`, which is lent to this function, and not put back on the path that leaves the function at Ln 5: store a new value there first
```

`try` and `return` leave the function. `panic` does not go back to the caller, so it owes nothing. A new
value over one that nobody took out would lose the old one (`[E021]`). Only a place that can be named is
replaced this way: the parameter, a field, an element of an array at a constant index. An element at a
variable index and a place behind a reference binding are still borrows (`[E020]`).

`std.mem` has the two common cases: `swap(var a, var b)` exchanges two places of any type, and
`old = replace(var p, mov v)` puts `v` in `p` and hands back what was there, which must then be released.

### 4.5 Non-Lexical Lifetimes (NLL)

Borrows expire at their **last use**, not at the end of the lexical scope. This makes many common patterns valid that a purely scope-based system would reject.

```lain
type Buffer { n i32 }
func read(b Buffer) i32 { return b.n }
func mutate(var b Buffer) { b.n = b.n +% 1 }

func main() i32 {
    var data = Buffer(0)
    var guard i32 = 0
    // OK: the shared borrow `read(data)` expires after evaluation, so it does not conflict
    // with the mutable borrow `mutate(var data)` in the loop body.
    while guard < 10 {
        if read(data) >= 10 { break }
        mutate(var data)
        guard = guard + 1
    }
    return data.n              // 10
}
```

The counter is not part of the borrow lesson — it is there because the loop needs a bound the
compiler can see. `while read(data) < 10` alone is refused for TERMINATION (`E011`): nothing relates
the call's result to the body's work, which is a separate obligation from the borrow one being
demonstrated here.

**Reference bindings.** A borrow can also be *named*: `var x = var p.x` binds `x` to the place
`p.x`, and `var r = get_ref(var ctx)` binds `r` to the reference a function returns. Reading `x`
reads `p.x`; assigning `x` writes it. The loan lasts until the binding's last use, exactly like
the call-site borrows above, and while it lasts nothing else may touch the place — read, write or
borrow (`E004`). Different fields, and elements at different constant indices, are different
places.

```lain
type P { x i32, y i32 }

func main() i32 {
    var p = P(1, 2)
    var x = var p.x          // x names p.x
    var y = var p.y          // OK: p.y is a different place
    x = 7
    y = 8
    var n usize = 4
    var r = var n
    r = r + 1                // writes n, and the compiler knows n is now 5
    return p.x +% p.y        // 15: x and y are no longer used, so p is free again
}
```

```lain
type P { x i32, y i32 }

func main() i32 {
    var p = P(1, 2)
    var q = var p
    p.y = 5                  // E004: q is used on the next line, so p is still lent out
    q.x = 3
    return 0
}
```

**Slices.** A slice is a borrow of what it views, for as long as it is used. Until then that memory may
not be written, freed, moved, replaced or lent `var` (`E004`), wherever the slice is kept: in a
variable, a struct, a payload or an array, or by the function it was passed to. A slice that a call
returns is a borrow of the arguments the function can return it from.

```lain
type Line { text u8[8], len usize <= 8 }
func words(l Line) u8[] { return l.text[0..l.len] }
func clear(var l Line) { l.text[0] = 0 }

func main() i32 {
    var l = Line([7, 7, 7, 0, 0, 0, 0, 0], 3)
    w = words(l)
    clear(var l)             // E004: w is read on the next line
    if w.len > 0 { return w[0] as i32 }
    return 0
}
```

```
[E004] Error Ln 8, Col 5: this lends `l` as `var` while `w`, a slice of it, is still used: end the use of `w` first, or copy the value
```

Read `w` before `clear`, or copy what you need out of it. What the slice does not view stays free:
another field, or a constant index outside its range. A struct that only holds a slice of somebody
else's memory, as a lexer holds its source, does not own that memory, so it may change while a slice
taken through it is still used.

An address into a buffer that a value owns is a borrow in the same way: an element lent to a call, a
`var` binding of one, and the elements a `for` is going through. While it is used, the owner may not
be moved or lent `var` (`E004`). Arguments are evaluated from left to right, so in
`set(var b.bytes[0], refill(var b))` the address is taken first, and `refill` may free the buffer it
points into. Call `refill` in a statement before it. To change the owner while you go through its
elements, loop over an index and compare it with the length on every turn:

```lain
type Buf { mov bytes u8[] }
extern func refill(b var Buf) i32 effects io, alloc

func sum(var b Buf) i32 effects io, alloc {
    var total = 0
    n = b.bytes.len
    for i in 0..n {
        if i < b.bytes.len { total = total +% (b.bytes[i] as i32) }
        total = total +% refill(var b)
    }
    return total
}
```

A whole array and a pointer variable cannot be bound yet (`E100`): `var r = var a[0..4]` lends the
elements of an array.

A binding to a local may not outlive the function (`E010`), and a function returning `var T`
hands a binding back as `return var r` (`E017` without the `var`). A field cannot hold one
(`E126`).

`var` and `mov` are passing modes, not parts of a type. A parameter has one, a result has one, and
a binding has one, before its name: `var r = var x`, with no type, and `mov f File = open()`.
Anywhere else a type is written, a mode is refused (`E100`): `y var i32 = x`, `f mov File = open()`,
`Box(var i32)`, `n as var i32`. A cast makes a value, so its target may be `mov`, for a raw pointer,
a slice or a scalar (`p as mov *T`, `s as mov u8[]`). `mov f File` with no value is assigned one before it is read (`E005`). The `var` of a raw pointer, `*var T`, is not a mode: it makes the
pointer writable.

### 4.6 Caller-Site Annotations

When calling a function, the caller must explicitly annotate `var` and `mov` to signal the intended ownership:

```lain
// VERIFY: exit 0
type Data { value int }

func read_data(d Data) int { return d.value }    // Shared borrow
func modify_data(var d Data) { d.value = 1 }     // Mutable borrow
func consume_data(mov d Data) { }                // Ownership transfer

func main() i32 {
    var data Data
    data.value = 3
    if read_data(data) != 3 { return 1 }    // Implicit shared borrow
    modify_data(var data)                   // Explicit mutable borrow
    if read_data(data) != 1 { return 2 }
    consume_data(mov data)                  // Explicit ownership transfer
    return 0
}
```

The annotation is the parameter's mode, whatever the argument is, and a `var` argument is a place
the callee can write: a variable, a field or an element. A value has no place, and `var` where a
value is taken would hand over its address:

```lain
func bump(var n i32) {
    n = n +% 1
}

func twice(n i32) i32 {
    return n *% 2
}

func demo() i32 {
    var a i32 = 3
    bump(var a)
    bump(5)                  // ERROR [E017]
    return twice(a)
}
```

```
[E017] Error Ln 12, Col 10: only a place can be lent `var`, and this argument is a value: parameter 'n' of 'bump' is declared `var`, so it needs a variable, a field or an element to write through
    |
 12 |     bump(5)                  // ERROR [E017]
    |          ^
```

`twice(var a)` is `[E017]` as well (`twice` takes a value), and `var a` anywhere but an argument, a
reference binding (`var r = var a`) or `return var` is `[E012]`.

### 4.7 Destructuring in Parameters

Parameters can be destructured at the function signature level. `mov {a, b} T` takes the value
apart and owns what it holds: every `mov` field, named or not, must be released in turn (§4.3). `{a, b} T` lends it
for reading. A `var` parameter is not destructured ([E100]): take it whole and write
`var a = var p.a` in the body, where every write to a field is checked.

```lain
// VERIFY: exit 0
type Resource { id int }

func drop(mov {id} Resource) int {
    return id             // 'id' is extracted from Resource, consuming the struct
}

func main() i32 {
    var r Resource
    r.id = 4
    if drop(mov r) as i32 != 4 { return 1 }
    return 0
}
```

### 4.8 Return Ownership

**`return mov` — transfer ownership:**
```lain
// VERIFY: exit 0
type Item { id int }

func transfer(mov item Item) Item {
    return mov item       // Transfer ownership to the caller
}

func main() i32 {
    var i Item
    i.id = 6
    j = transfer(mov i)
    if j.id as i32 != 6 { return 1 }
    return 0
}
```

A value that must be **released** (a `mov` pointer, or a struct holding one) leaves a function only
under a `mov` return type, which hands the caller the obligation. Returned as a plain value, the
obligation would end there with nothing released:

```lain
func launder(mov p *i32) *i32 {
    return p              // ERROR [E140]
}
```

```
[E140] Error Ln 2, Col 5: a value that must be released is returned as a plain one, which releases nothing: declare the return type `mov`, so the caller receives the obligation
```

Declared `func launder(mov p *i32) mov *i32 { return mov p }`, it compiles, and its caller must
release what it receives.

A resource may be a number, a file descriptor for example, and it does not become a plain number by
itself either:

```lain
extern func open_port(n i32) mov i32 effects io
extern func close_port(fd mov i32) i32 effects io

func serve(n i32) i32 effects io {
    fd i32 = open_port(n)     // ERROR [E012]
    return fd
}
```

```
[E012] Error Ln 5, Col 5: cannot convert a `mov` value to a plain one: nobody would release what it owns. Declare what takes it `mov`, or release it; `as mov T` keeps the duty; inside `unsafe`, `_ = mov x as T` lets it go
```

So it is in a field, an element, a payload and a union, and through a cast, `open_port(n) as i64`,
inside `unsafe` too (§11.4).
Write `mov fd = open_port(n)`, and close it. A number that is owned can still be read where it stays:
`fd < 0`, `fd + 1`, and as an argument, `show(fd)`, which lends it.

**`return var` — return a mutable reference:**
```lain
type Context { counter int }

func get_ref(var ctx Context) var int {
    return var ctx.counter    // Return a mutable reference to a field
}

func main() i32 {
    return 0
}
```

Returning a mutable reference to a **local** is refused, because the reference would outlive what it
borrows. `return var` is restricted to data that outlives the call — a field of a `var` parameter,
as above:

```lain
func dangle() var int {
    var local = 5
    return var local      // ERROR [E010]
}
```

```
[E010] Error Ln 3, Col 5: this reference would outlive the value it borrows
```

**`return` (default) — return by value (copy):**
```lain
func compute(a int >= 0 and <= 1000, b int >= 0 and <= 1000) int {
    return a + b          // Return a copy
}
```

---

## 5. Functions

Lain enforces a strict boundary between pure computation and side effects.

### 5.1 Functions with the Empty Row

A function with no `effects` clause has the empty row, and is **pure, deterministic, and
guaranteed to terminate**:
- It modifies no global state; Lain has none.
- It calls no function whose row names an effect its own row does not.
- Its loops are `for` loops, or `while` loops whose termination the compiler can show (§6.3); an
  unbounded `while` needs `effects diverge`.
- It may recurse, when the compiler can see the recursion end (below).

```lain
func add(a int >= 0 and <= 1000, b int >= 0 and <= 1000) int {
    return a + b
}
```

**Termination guarantee.** A `func` must be *total*: it has to terminate on every input. That
does not ban recursion — it requires the compiler to be able to see why the recursion stops.
A parameter that strictly shrinks toward a bound is enough, and it is inferred:

```lain
func factorial(n int) int {
    if n <= 1 { return 1 }
    return n *% factorial(n - 1)    // OK: n shrinks toward the n <= 1 base case
}
```

What is rejected is a recursion whose measure the compiler cannot see shrinking:

```lain
func collatz(n int) int {
    if n <= 1 { return 0 }
    if n % 2 == 0 { return collatz(n / 2) }
    return collatz(3 * n + 1)     // Compile error [E011]: no decreasing measure
}
```

The same rule governs loops — see §5.5.

### 5.2 The effect row

`func` is the only introducer. A function's effects are worked out from its body by following the
call graph, and the default is the empty row — **pure and total**. A function that deviates names
which way, with one clause covering the whole family:

```lain
extern func libc_printf(fmt *u8, ...) i32 effects io

func log_line(msg u8[:0]) effects io {
    libc_printf("%s\n", msg.data)
}

func fib(n int >= 0 and <= 30) int {
    if n < 2 { return n }
    return fib(n-1) +% fib(n-2)    // accepted: the measure is inferred
}

func main() int effects io {
    log_line("hi")
    return fib(5)
}
```

The four effects are `io`, `diverge`, `raises` and `alloc`. Two rules govern the clause:

1. **Silence means the empty row.** An effect the body has and the row does not name is an error
   (`E011` when no row was written, `E130` when one was and it understates). So the row is a
   *complete* upper bound, and a caller can rely on what it reads.
2. **An `extern` inverts both.** It has no body, so nothing can be inferred: its row is *believed*,
   its default is *every* effect, and writing one NARROWS. Forgetting a row on a C function that
   performs I/O therefore costs precision, never soundness.

```lain
extern func libc_puts(s *u8) i32 effects io    // believed; narrows the default
extern func abs(n int) int effects             // the empty row — genuinely pure
```

There is no separate introducer for effectful code. `proc` was that introducer and has been
**removed** — an effect used to be spelled by a keyword (`proc`), by an attribute (`@diverges`),
and by this clause, and one concern with three spellings is what the language's own law L3 refuses.
The keyword stays reserved and tells you the replacement:

```
[E100] `proc` was removed: there is one introducer, `func`, and an effect row.
       Write `func NAME(...) RET effects io`, or `effects diverge` for a loop the
       compiler cannot bound. Silence means no effects at all
```

The attributes that spelled the same thing are gone with it, and refuse themselves the same way:

```lain
import std.c.{libc_printf}

@io
func p(s u8[:0]) {            // ERROR [E100]
    libc_printf("%s", s.data)
}
```

```
[E100] Error Ln 3, Col 1: `@io` was removed: an effect is stated once, in the row. Write `func NAME(...) RET effects io`, listing every effect the function has (silence means none).
```

So all three spellings now lead to the row, and "one concern with three spellings" is a statement
about the past rather than an aspiration. The attributes `[cold]`, `[hot]`, `[allocator]` and
`[noreturn]` remain, because they are not effects; their older spelling `@cold` is still accepted
and is scheduled for removal.

A **function-pointer type** carries a row in the same position, which is what replaced the two
points `*func` (total and pure) and `*proc` (anything):

```lain
func apply(f *func(i32) i32 effects io, x i32) i32 effects io { return f(x) }
```

Assignment to such a pointer is row containment — the function may do no more than the arrow
admits — and a call through it charges the arrow's row, so `apply` above must acknowledge `io` and
nothing else. `*proc` could only have said "may do anything".

### 5.3 Parameter Modes

Every function supports three parameter modes:

```lain
// VERIFY: exit 0
type Context { value int }
type Resource { id int }

func process(tag int, var ctx Context, mov res Resource) {
    if res.id > tag {
        ctx.value = res.id
    } else {
        ctx.value = tag
    }
}

func main() i32 {
    var c Context
    c.value = 0
    var r Resource
    r.id = 9
    process(4, var c, mov r)      // the call site repeats the modes
    if c.value as i32 != 9 { return 1 }
    return 0
}
```

`tag` is a shared borrow (read-only), `var ctx` a mutable borrow, `mov res` owned and consumed by
the function — and the call site states the last two again, which is §4.6. See §4.1 for full
semantics.

A refinement on a `var` parameter is part of its type, written inline or as an alias: every write
through the parameter must land in it, and the callee may assume it. Because the place is shared
with the caller, the place lent must be refined the same way, as an array's elements behind a
reference are. `var y Small` lent to `var x i32` is `[E012]` (the callee could write -5), and so
is `var y i32` lent to `var x Small` (the callee would read any i32 as at most 10). A bound must be
a literal; name a shared bound with an alias.

The same holds for every place that can be lent. A refinement written on a struct field, or on a
`var` result, is the place's type too: `var d.v` of a field `v i32 >= 0 and <= 3` lends a [0, 3]
place, and a `var` result must be refined as the place it returns, so `func get(var d D) var i32
{ return var d.v }` is `[E012]`. A reference binding (`var r = var d.v`), an address (`&d.v`) and a
copy (`var y = d.v`) have the field's type, as they would of a field declared `Small`.

```lain
// VERIFY: exit 0
type D { v i32 >= 0 and <= 3 }

func get(var d D) var i32 >= 0 and <= 3 {   // the field's refinement: the same set
    return var d.v
}

func main() i32 {
    var d = D(1)
    var r = get(var d)
    r = 2                         // a write through r lands in [0, 3]
    if d.v != 2 { return 1 }
    return 0
}
```

```lain
type D { v i32 >= 0 and <= 3 }
func clear(var x i32) { x = 100 }
func main() i32 {
    var d = D(1)
    clear(var d.v)                // ERROR [E012]: refined differently
    return d.v
}
```

```lain
// VERIFY: exit 0
type Small = i32 >= 0 and <= 10

func clamp3(var x i32 >= 0 and <= 10) {
    if x > 3 { x = 3 }            // a write through x lands in [0, 10]
}

func main() i32 {
    var y Small = 9               // the same set as the parameter
    clamp3(var y)
    if y != 3 { return 1 }
    return 0
}
```

```lain
type Small = i32 >= 0 and <= 10
func reset(var x i32) { x = 0 - 5 }
func main() i32 {
    var y Small = 5
    reset(var y)                  // ERROR [E012]: refined differently
    return y
}
```

A parameter list and a call's arguments may span lines: a line end inside `(` or `[` does not end
a statement (§1.5), so a signature with long refinements can give each parameter its own line. The
return type (of a function with a body), the `effects` and `decreasing` clauses, and the `{` of the
body, may each begin a line of their own:

```lain
// VERIFY: exit 0
func area(width i32 >= 0 and <= 1000,
          height i32 >= 0 and <= 1000) i32 {
    return width * height
}

func countdown(n u32) u32
    decreasing n
{
    if n == 0 { return 0 }
    return countdown(n - 1)
}

func main() i32 {
    if area(3,
            4) != 12 { return 1 }
    if countdown(5) != 0 { return 2 }
    return 0
}
```

### 5.4 Return Types & Void Functions

```lain
extern func libc_printf(fmt *u8, ...) i32 effects io

// The refinements are not decoration: unbounded `int + int` is a real overflow at
// INT32_MAX and does not compile. `int` is the alias of i32, and it is checked like one.
func add(a int >= 0 and <= 1000, b int >= 0 and <= 1000) int {    // Returns int
    return a + b
}

func greet(msg u8[:0]) effects io {    // Void (no return type)
    libc_printf("%s\n", msg.data)
}

func main() int {
    return 0
}
```

In void functions, `return` at the end of the block is optional. Using `return` without an expression is allowed for early exit:
```lain
func check(valid bool) {
    if !valid { return }   // Early exit from void function
    // ...
}
```

> [!IMPORTANT]
> `main` is an ordinary `func`. It carries a row like any other function — `func main() int
> effects io` for a program that prints — and a `main` that does nothing observable needs no row
> at all. (An earlier revision of this page required `proc main()`; that introducer has been
> removed.)

### 5.5 Termination Guarantees

There is one introducer, so the table is no longer about two keywords — it is about what the row
says. The left column is the default (no clause written):

| Feature | default row (∅) | with the effect named |
|:--------|:----------------|:----------------------|
| `for` loops | allowed | allowed |
| Bounded `while` (`decreasing`) | allowed | allowed |
| Unbounded `while` | rejected (`E011`) | allowed under `effects diverge` |
| Recursion | allowed **if a measure is inferred or given** | allowed under `effects diverge` |
| Calling a function whose row has `io` | rejected (`E011`) | allowed under `effects io` |
| Calling one that may `panic` | rejected (`E011`) | allowed under `effects raises` |
| Calling one that allocates | rejected (`E011`) | allowed under `effects alloc` |
| Global mutable state | does not exist in the language (`E100`) | — |

The right column is not an escape hatch: naming an effect puts it in *this* function's row too, so
it propagates to every caller, which must acknowledge it in turn or be rejected.

> [!NOTE]
> **An `extern`'s row is believed, and its default is every effect.** There is no body to infer
> from, so silence is read as "may do anything" and a written row narrows it. This is the one place
> the direction reverses, and the reason is the absence of a body rather than a special rule.
>
> `extern func abs(n int) int effects` — the empty row, so `abs` is pure and callable from a
> function with no row of its own.
> `extern func printf(fmt *u8, ...) int effects io` — performs I/O, so a caller needs `effects io`.
> `extern func getchar() int` — *no* row, so it may do anything, and a caller must acknowledge the
> lot (`effects io, diverge, raises, alloc`). Narrow the declaration instead.

**Termination holds provided that each extern call returns.** A row without `diverge` says that the
function's own loops and recursion end. It cannot say that of an extern, whose body the compiler
never sees. `getchar` can wait for input forever, yet a function that calls it once needs only
`effects io`:

```lain
extern func getchar() i32 effects io

func first_byte() i32 effects io {
    return getchar()
}
```

So `first_byte` returns if `getchar` does, and `lain --trust-report` lists "that it ends" among
what it believes about each extern a program calls. A loop that reads until the end of input is
still refused (`[E011]`), since nothing in it decreases.

### 5.6 Universal Function Call Syntax (UFCS)

Lain supports **UFCS** for all types. Any call of the form `target.method(arg)` is automatically translated by the compiler into `method(target, arg)`.

```lain
func is_even(n int) bool {
    return n % 2 == 0
}

func main() {
    x = 10
    even = x.is_even()      // Equivalent to: is_even(x)
}
```

This works for all types, including slices, pointers, and structs. The ownership mode of the first parameter is inferred automatically from the function declaration:

```lain
// VERIFY: exit 0
type Vec { len int }

func push(var v Vec, item int) {
    v.len = item
}

func main() i32 {
    var v Vec
    v.len = 0
    v.push(42)              // Desugars to: push(var v, 42)
    if v.len != 42 { return 1 }
    return 0
}
```

### 5.7 Contracts: `requires` and `ensures`

A fact about one parameter is a refinement on its type (§8). A fact that no single type can
carry is a **contract**, written after the effect row:

- `requires P`: the function assumes P on entry, and every call must establish it (`[E012]`
  otherwise);
- `ensures P`: the function must establish P at every return, an `else return` and a `try` that
  returns a marker included (`[E144]`), and every caller learns it after the call. Inside it,
  `old e` is the value `e` had on entry.

A contract is a `bool` over the parameters, their fields and `.len`, with exact `+`, `-` and `*`
(they never narrow, so they never overflow). It may convert between integer types and name `@sizeof` and
`@alignof`, but it calls no function (`[E141]`). `x as T` stands for `x` itself, which must be
proved to fit `T` where the contract is written (`[E086]`); `as%` wraps and `as|` clamps, but not
to a refined type (`[E141]`): compare the value with the type's bounds instead. A
contract costs nothing at run time: the emitted C is the program's without its contracts, byte for
byte. A loop's `invariant`, an `assert` and an `assume` (§6.8) are written in the same language,
over every name in scope. `requires`, `ensures` and `old` are not
reserved words.

```lain
// VERIFY: exit 0
type Cursor {
    src u8[]
    pos usize <= src.len
}

func current(cur Cursor) u8
    requires cur.pos < cur.src.len       // a fact about two fields: no type carries it
{
    return cur.src[cur.pos]
}

func advance(var cur Cursor)
    requires cur.pos < cur.src.len
    ensures cur.pos >= 1
{
    cur.pos = cur.pos + 1
}

func main() i32 {
    var b u8[3] = [7, 8, 9]
    var k = Cursor(b, 0)
    if k.pos < k.src.len {
        if current(k) != 7 { return 1 }
        advance(var k)
        if k.src[k.pos - 1] != 7 { return 2 }   // pos >= 1, from the ensures
    }
    return 0
}
```

What a call leaves alone needs no `ensures`: a caller keeps every fact about the fields the
callee does not write, through any calls it makes (its write footprint, read from its body, in
another module as in this one). `advance` writes `cur.pos` only, so `main` still knows `k.src`.

A call that cannot establish a `requires` is refused where it is made:

```lain
type Cursor {
    src u8[]
    pos usize <= src.len
}
func current(cur Cursor) u8
    requires cur.pos < cur.src.len
{
    return cur.src[cur.pos]
}
func main() i32 {
    var b u8[3] = [7, 8, 9]
    return current(Cursor(b, 3)) as i32     // ERROR [E012]
}
```

A contract may read one element of an array or slice, `a[i]`. Its index must be within `a` where
the contract is written (`[E148]` otherwise): from the parameters' types and the `requires`
before it, or from a guard to its left, since `and` and `or` read left to right.

```lain
// VERIFY: exit 0
func safe(a u8[], i usize) u8
    requires i >= a.len or a[i] > 0      // a[i] is read only where i < a.len
{
    if i < a.len { return 100 / a[i] }
    return 0
}

func main() i32 {
    b u8[3] = [4, 5, 6]
    if safe(b[0..3], 2) != 16 { return 1 }
    return 0
}
```

The bit operators, the shifts, the wrapping operators, and `/` and `%` by a divisor that is not a
literal compute as they do in the body, at the type their operands have where the contract is
declared: `requires x +% y == 300` over two `u32` parameters holds when a caller passes the `u8`
values 200 and 100. Inside such an operator, `+`, `-` and `*` compute at their type too and must be
proved to fit (`[E086]`). Each owes what it owes in a body, a nonzero divisor (`[E015]`) or a shift
within the width (`[E086]`), and the function owes it, not its callers. A guard to its left does
not pay for it:

```lain
func ratio(x u32, y u32) u32
    requires y == 0 or x / y == 2     // ERROR [E015]
{
    return x
}
```

```
[E015] Error Ln 2, Col 26: divisor is not provably non-zero
```

A refinement on the parameter does:

```lain
// VERIFY: exit 0
func chunks(len u32, size u32 >= 1) u32
    requires len % size == 0          // `%` by a parameter: size >= 1 pays for it
{
    return len / size
}

func main() i32 {
    if chunks(12, 4) != 3 { return 1 }
    return 0
}
```

A contract may quantify over a range of integers: `forall k in lo..hi: P` (or `lo..=hi`) says
P holds for every `k` in it. `k` is a fresh name, visible in P only, and P reaches as far right
as it can. A `forall` is written in a `requires`, an `ensures`, an `invariant` or an `assert`,
never as a value (`[E141]`):

```text
func decode(t u8[256], nib u8[16], s u8[]) u8
    requires forall k in 0..256: t[k] < 16       // every entry indexes nib

for k in 0..n
    invariant forall m in 0..k: a[m] == 0        // the cells written so far
{
    a[k] = 0
}
```

The prover does not read a quantifier yet, so a quantified contract is refused for now: it fails
closed, and no fact comes from it. `--check-contracts` already checks each one on the run, over
every value of its range, and names the first value that breaks it.

`lain --check-contracts` runs a program, even one the compiler does not accept yet, and checks
every contract as it goes: the first that does not hold stops the run with `CONTRACT FAILED` and
its place (exit 95). A contract is useful in testing the day it is written, before it is proved.

A **lemma** is a function with no result, no effects and no write its caller can see (through a
parameter, a reference bound to one, or a raw pointer it was handed), written for its `ensures`.
Its body is often empty: the `ensures` is then proved from the parameters alone (`[E144]` if it
does not follow). A call to it states the `ensures` where it is made, and, like a contract, emits
no C:

```lain
// VERIFY: exit 0
func mid_in(lo usize, hi usize >= lo)
    ensures lo <= (lo + hi) / 2 and (lo + hi) / 2 <= hi
{
}

func pick(a u8[], lo usize, hi usize) u8 {
    if lo <= hi and hi < a.len {
        mid_in(lo, hi)                   // the midpoint is between lo and hi from here
        return a[(lo + hi) / 2]
    }
    return 0
}

func main() i32 {
    b u8[4] = [1, 2, 3, 4]
    if pick(b, 1, 3) != 3 { return 1 }
    return 0
}
```

A comparison of one read-only parameter with a literal, a name or a `.len` belongs on the
parameter's type, so `requires i < a.len` is `[E143]` with the spelling `i usize < a.len`. A
contract's arithmetic is exact, so `ensures cur.pos == old cur.pos + 1` is proved over the integers,
with no overflow to rule out. A contract the proof engine cannot read is refused at its obligation,
never assumed.

---

## 6. Control Flow

### 6.1 If / Else

There is no `elif`. A chained branch is written `else if`.

```lain
func classify(x i32) i32 {
    if x > 10 {
        return 2
    } else if x > 5 {
        return 1
    } else {
        return 0
    }
}

func main() i32 {
    return classify(7)
}
```

Conditions do not require parentheses. The body must be enclosed in `{ }`, and its `{` may begin
the next line, as for every statement with a body: no statement begins with `{`, so it can only
open that body. The condition contributes to **range analysis**: inside the `if x < y` branch, the compiler knows `x < y` and propagates this constraint (see §8).

### 6.2 For Loops (Range-Based)

For loops iterate over finite ranges, so they are always allowed: the bound is the range.

A range's bounds are integers, and the diagnostic names the type that was not:

```lain
func f(a f64) i32 {
    for i in 0..a {         // ERROR [E012]
        return 1
    }
    return 0
}
```

```
[E012] Error Ln 2, Col 17: a `for` range counts in integers, so its bounds are integers; this one is 'f64'.
```

**Single variable form:**
```lain
func last_index(n usize) usize {
    var seen usize = 0
    for i in 0..n {
        seen = i            // i ranges from 0 to n-1 (exclusive end)
    }
    return seen
}

func main() i32 {
    return 0
}
```

**Two variable form:**
```lain
// VERIFY: exit 0
func f() i32 {
    var last = 0
    for i, val in 0..10 {
        last = val as i32   // over a range both names hold the value; over an array, i is the index
    }
    return last             // the last value is 9
}

func main() i32 {
    if f() != 9 { return 1 }
    return 0
}
```

> [!NOTE]
> The loop variable `i` is statically known to be in `[0, n-1]`, enabling safe array indexing without runtime checks.

The loop variables belong to the loop: after the closing `}` the name is free again, so two loops
in a row may both use `i`. A loop variable may not repeat a local or parameter already in scope
(`[E013]`), like any other declaration.

### 6.3 While Loops

A `while` loop must be provably finite unless the row says otherwise. The compiler infers a
measure where it can, `decreasing <expr>` supplies one where it cannot, and `effects diverge`
is how a function states that it genuinely may not terminate:

```lain
import std.c.{libc_printf}

func count_up() effects io {
    var i = 0
    while i < 10 {
        libc_printf("%d ", i)
        i = i + 1
    }
}
```

**A loop with no bound is not an exception to that; it is a different claim.** `while 1` cannot be
proven to terminate, and `break` on a runtime condition does not change that — the compiler would
have to know the condition eventually holds. So the function has to say so:

```lain
func serve(ready bool) effects diverge {
    while 1 {
        if ready { break }
    }
}
```

Drop `effects diverge` and the same loop is refused:

```lain
func serve(ready bool) {
    while 1 {               // ERROR [E011]
        if ready { break }
    }
}
```

```
[E011] Error Ln 2, Col 11: this loop is not provably terminating, and no measure could be inferred
   |
 2 |     while 1 {               // ERROR [E011]
   |           ^
```

#### Loop Invariants

A loop may state what holds every time it comes back to its test: an `invariant P` clause after
the condition (or a `for`'s range) and before `decreasing`. It is owed where the loop is entered
(`[E146]`) and at the end of every path back to the test, a `continue` included (`[E147]`); in
return, the body and the code after the loop may use it. It is the comment a careful programmer
writes anyway, checked, and it costs nothing at run time. `invariant` is not a reserved word.

```lain
// VERIFY: exit 0
func total(a u32[<= 4294967295]) u64 {
    var s u64 = 0
    for i in 0..a.len
        invariant s <= i * 4294967295    // so s + a[i] fits: (2^32 - 1)^2 < 2^64
    {
        s = s + a[i]
    }
    return s
}

func main() i32 {
    var t u32[3] = [4294967295, 4294967295, 7]
    if total(t) != 8589934597 { return 1 }
    return 0
}
```

An invariant the body does not keep is refused where the loop is:

```lain
func f(n u32) u32 {
    var i u32 = 0
    var k u32 = 0
    while i < n
        invariant k <= i                 // ERROR [E147]: k rises by two per trip
    {
        i = i + 1
        if k < 4000000000 { k = k + 2 }
    }
    return k
}
```

#### Bounded While — Termination Measure

A `while` loop may carry an explicit **termination measure** via the `decreasing` keyword. It is
what lets a loop the compiler cannot measure by itself appear in a function that does not state
`effects diverge` — not a second kind of loop, and not a relaxation: the measure is verified, and
the compiler checks that

1. the measure is **non-negative** when the loop condition holds, and
2. the measure **strictly decreases** on every iteration.

```lain
func count_up(n int) int {
    var i = 0
    while i < n decreasing n - i {  // measure: n - i
        i += 1                       // i increases, so n - i decreases
    }
    return i
}
```

This is what lets a finite state machine — a lexer, a parser, a protocol handler — be written with
an empty effect row, which is to say as a function the caller may treat as pure and total.

**Supported patterns:**

| Condition | Measure | Why it works |
|:----------|:--------|:-------------|
| `i < n` | `n - i` | `i` increases, so measure decreases |
| `n > 0` | `n` | `n` decreases directly |
| `a < b` | `b - a` | Either `a` increases or `b` decreases |
| `i in 0..arr.len` | `arr.len - i` | the range's upper bound gives `i < arr.len` (see §8.3.2) |

The measure is compile-time only; it produces no runtime overhead.

**Two codes, and which one you get depends on whether you supplied a measure.** A loop or recursion
the compiler cannot bound *at all* is `[E011]` — the same code as an unacknowledged effect, because
non-termination *is* an effect the row did not name:

```lain
func g(flag bool) i32 {
    while flag {          // ERROR [E011]
    }
    return 0
}
```

```
[E011] Error Ln 2, Col 5: this loop is not provably terminating, and no measure could be inferred
```

When a candidate falls on some paths through the loop but not on all of them, the error shows the
path on which it does not, test by test. This is the loop that froze every Zune 30 on 31 December 2008, day 366
of a leap year:

```lain
func year_of(days0 u32) i32 {
    var days u32 = days0
    var year i32 = 1980
    while days > 365 {               // ERROR [E011]
        if year % 4 == 0 {
            if days > 366 {
                days = days - 366
                year = year + 1
            }
        } else {
            days = days - 365
            year = year + 1
        }
    }
    return year
}
```

```
[E011] Error Ln 4, Col 11: this loop is not provably terminating, and no measure could be inferred
   |
 4 |     while days > 365 {               // ERROR [E011]
   |           ^
       `days` falls toward 365 on some paths through the loop, but not on this one:
   |
 5 |         if year % 4 == 0 {
   |            ^ true
 6 |             if days > 366 {
   |                ^ false
       this loop never ends for year_of(366): at line 4, days = 366 and year = 1980 come back after every lap
```

The last line is an input the compiler found by running the loop: from `year_of(366)` the loop comes
back to the same state after every lap, so it never ends. A line like it is printed only when such
a run repeats a state, leaving out any value nothing in the loop depends on; without one, `[E011]`
means only that no proof was found. A recursion can get such a line too,
`this recursion never returns for ...`, printed when a run calls a function again with exactly the
arguments, and the values they reach, of a call that has not yet returned. When the run reads an
`extern` declared `effects io` that reaches none of the program's memory, the line may assume the
`extern` returns one value every time, and it says so (`... if nondet() returns 0 every time`).

The fix is an `else { break }` on the inner test: then every path through the loop either lowers
`days` or leaves the loop.

A `decreasing` measure that is supplied and does not hold is `[E082]`:

```lain
type Small = i32 >= 0 and <= 100

func f(n Small, m Small) i32 decreasing m {
    if n == 0 { return 0 }
    return f(m, n)        // ERROR [E082]: swapping the arguments does not decrease m
}
```

```
[E082] Error Ln 5, Col 12: the `decreasing` measure written is not provably smaller at this call than at the caller's entry
```

> [!NOTE]
> **A written measure is a claim the compiler defends, even where it does not need it.** On a loop it
> could already bound by itself, the measure you wrote is still checked, so a wrong one is reported
> rather than ignored.

```lain
func f(n i32) i32 {
    var i = 0
    while i < n decreasing i {    // ERROR [E082]: `i` rises
        i = i + 1
    }
    return i
}
```

```
[E082] Error Ln 3, Col 11: the `decreasing` measure written does not provably fall on every iteration
```

The loop *does* terminate, by `n - i`, but not for the reason stated. A measure is an assertion
about *why*, and the compiler checks the measure written rather than one it could find for itself,
so an assertion it cannot confirm is refused even when the conclusion happens to hold.

### 6.4 Break & Continue

`break` exits the innermost loop. `continue` skips to the next iteration. Either one outside the
body of a `while` or a `for` is `[E149]`: there is no loop for it to leave or go back to.

```lain
// VERIFY: exit 0
import std.c.{libc_printf}

func example() i32 effects io {
    var total = 0
    var i = 0
    while i < 10 {
        i = i + 1
        if i == 5 { continue }    // Skip 5
        if i == 8 { break }       // Stop at 8
        libc_printf("%d ", i)     // prints: 1 2 3 4 6 7
        total = total + i
    }
    return total
}

func main() i32 effects io {
    if example() != 23 { return 1 }    // 1 + 2 + 3 + 4 + 6 + 7
    return 0
}
```

### 6.5 Case (Pattern Matching)

`case` is used for pattern matching on enums, ADTs, characters, integers, `bool`s, strings (`"red":`) and unions (§14.2). It can act as either a **statement** or an **expression**.

**Matching on an enum, and on an ADT with destructuring.** A variant's payload is bound
positionally in the pattern; an enum match needs no `else`, because its patterns can name every
value:

```lain
import std.c.{libc_printf}

type Color {
    Red,
    Green,
    Blue
}

type Shape {
    Circle { radius i32 }
    Rectangle { width i32, height i32 }
    Point
}

func describe(color Color) effects io {
    case color {
        Red:   libc_printf("Red\n")
        Green: libc_printf("Green\n")
        Blue:  libc_printf("Blue\n")
    }
}

func outline(shape Shape) effects io {
    case shape {
        Circle(r):       libc_printf("Circle radius: %d\n", r)
        Rectangle(w, h): libc_printf("Rect: %d x %d\n", w, h)
        Point:           libc_printf("Just a point\n")
    }
}

func main() i32 effects io {
    describe(Color.Red)
    outline(Shape.Circle(10))
    return 0
}
```

**Multiple patterns, ranges, and `case` as an expression.** Arms take comma-separated pattern
lists and ranges (`start..end` excludes `end`, `start..=end` includes it). As an expression every arm must yield the
same type. An integer or character match **does** need `else`: no finite set of patterns can name
every value of an integer type, and leaving it out is `[E014]`.

```lain
// VERIFY: exit 0
func kind(c u8) i32 {
    return case c {
        'a'..='z', 'A'..='Z': 1        // ..= includes its end: 'z' is a letter
        '0'..='9':            2
        '_', '-':             3
        else:                 0
    }
}

func label(width i32) u8[:0] {
    size = case width {
        1..=10:  "Small"
        11..=50: "Medium"
        else:    "Large"
    }
    return size
}

func main() i32 {
    if kind('z') != 1 { return 1 }
    if kind('9') != 2 { return 2 }
    if kind('-') != 3 { return 3 }
    if label(10) != "Small" { return 4 }
    if label(11) != "Medium" { return 5 }
    return 0
}
```

Written with `..`, the same ranges would exclude `'z'`, `'9'` and `10`: `kind('z')` would be 0.

Drop the `else` from an integer match and the program is refused:

```lain
func rank(x i32) i32 {
    var r = case x {      // ERROR [E014]
        1: 1
        2: 2
    }
    return r
}
```

```
[E014] Error Ln 2, Col 13: a `case` on 'i32' needs an `else:` arm: its patterns cannot name every value.
   |
 2 |     var r = case x {      // ERROR [E014]
   |             ^
```

**Case arms** can be:
- One statement on the same line: `Red: return 1`
- Several statements, one per line, starting on the line after the `:`. There are no braces: a `{`
  after the `:` is `[E100]`.
- Several patterns or ranges: `1, 2, 5..10: return 2`

In a `case` *expression* an arm is one expression.

#### Non-Consuming Match (`case &expr`)

By default, `case expr` consumes the scrutinee (for linear types). To inspect a value **without consuming it**, prefix the scrutinee with `&`:

```lain
// VERIFY: exit 0
func inspect() i32 {
    x = 42
    var result = 0
    case &x {            // Borrowed match: x is NOT consumed
        42: result = 1
        else: result = 0
    }
    return x + result    // x is still usable: 42 + 1
}

func main() i32 {
    if inspect() != 43 { return 1 }
    return 0
}
```

The `&` registers a shared borrow on the scrutinee for the duration of the match, so an arm may
not mutate it:

```lain
func f() i32 {
    var x = 42
    var y = 0
    case &x {
        42: x = 99       // ERROR [E004]
        else: y = 2
    }
    return x
}
```

```
[E004] Error Ln 5, Col 13: conflicting borrows of the same value
   |
 5 |         42: x = 99       // ERROR [E004]
   |             ^
```

Particularly useful with ADTs, where you want to inspect a variant without consuming the value:

```lain
import std.c.{libc_printf}

type Shape {
    Circle { radius i32 }
    Rectangle { width i32, height i32 }
}

func report(shape Shape) effects io {
    case &shape {
        Circle(r):       libc_printf("radius: %d\n", r)
        Rectangle(w, h): libc_printf("area: %d\n", w * h)
    }
    // shape is still available here
}

func main() i32 effects io {
    report(Shape.Circle(3))
    return 0
}
```

A value that owns something is looked at in the same way, and released afterwards:

```lain
// VERIFY: exit 0
extern func malloc(n usize) mov *void effects io, alloc
extern func free(p mov *void) effects io

type Block { mov p *void, size i32 }

type Slot {
    Used { mov b Block }
    Free
}

func drop_block(mov {p, size} Block) effects io { free(mov p) }

func drop_slot(mov s Slot) effects io {
    case s {
        Used(b): drop_block(mov b)
        Free: return
    }
}

func main() i32 effects io, alloc {
    s = Slot.Used(Block(malloc(16), 16))
    var n = 0
    case &s {
        Used(b): n = b.size      // b is lent, as s is
        Free: n = 0
    }
    drop_slot(mov s)             // s is whole
    if n != 16 { return 1 }
    return 0
}
```

What an arm names is lent with the scrutinee. It may be read, passed to a function that reads it, or
ignored; moving it out is `[E020]`, because `s` still owns it. The loan is on the place that was looked
at, so it is the same for a field (`case &p.s`) and an element (`case &a[i]`). In an arm of `case &a[0]` a call
may change `a[1]`, and one that writes to `a`, or to a slice of it with `a[0]` in it, is `[E004]`. A slice taken from the
payload in an arm keeps `s` lent for as long as the slice is used.

Without the `&`, a `case` on something the function does not own takes nothing out of it either: a `var`
parameter, a part of one, what a reference or an owned pointer leads to. A payload that owns something is
then lent for as long as it is used, not to the end of the match:

```lain
extern func malloc(n usize) mov *void effects io, alloc
extern func free(p mov *void) effects io

type Block { n i32 }

type Slot {
    Used { mov p *var Block }
    Free
}

func fill() mov Slot effects io, alloc {
    unsafe {
        p = malloc(4) as mov *var Block
        p.n = 5
        return Slot.Used(mov p)
    }
}

func drop(mov s Slot) effects io {
    case s {
        Used(p): unsafe { free(mov p as mov *void) }
        Free: return
    }
}

func refill(var s Slot) effects io, alloc {
    old = mov s
    drop(mov old)
    s = fill()
}

func size(p *var Block) i32 { unsafe { return p.n } }

func f(var s Slot) i32 effects io, alloc {
    case s {
        Used(p):
            n = size(p)
            refill(var s)        // right: p is not used after this line
            return n
        Free: return 0
    }
}

func g(var s Slot) i32 effects io, alloc {
    case s {
        Used(p):
            refill(var s)        // ERROR [E004]: what p points to is released here
            return size(p)
        Free: return 0
    }
}
```

A payload that owns nothing is a copy, so an arm may replace what it was taken from:
`case s { Num(n): s = State.Num(n + 1) }`.

### 6.6 Exhaustiveness Checking

`case` statements must be **exhaustive**. The compiler verifies:

1. **Enums**: All variants must be covered, OR an `else` arm must be present.
2. **ADTs**: All variants must be covered, OR an `else` arm must be present.
3. **Integers**: An `else` arm is always required (integers are not finite).

A name inside a pattern is a new name for the field, unless the field is an enum and the name is one of its
variants: then the arm takes that variant only, and the other ones need an arm as well.

```lain
type E { Good, Bad }
type R { Ok { n i32 }, Err { e E } }

func f(r R) i32 {
    case r {              // ERROR [E014]
        Ok(n):     return n
        Err(Good): return 1
    }
}
```

```
[E014] Error Ln 5, Col 5: this `case` on 'R' has no arm for R.Err(Bad). Add one, or an `else:`.
```

An arm with several patterns cannot name a field, since each pattern would read another one: write one arm for each
pattern, or `_` in the place (`A(_), B(_):`). Every field has its place; `A:` alone takes any A.

Nothing else can be tested inside a pattern yet: a number, `true`, a text, `E.Good`, a variant with fields. It is
`[E100]`; name the field and test it in the arm.

```lain
// VERIFY: exit 0
// All 3 variants covered, so no `else` is needed
type Status { Ready, Running, Done }

func rank(s Status) i32 {
    case s {
        Ready:   return 1
        Running: return 2
        Done:    return 3
    }
    return 0
}

func main() i32 {
    if rank(Status.Done) != 3 { return 1 }
    return 0
}
```

Drop one arm and the diagnostic names the variant you forgot, which is what makes exhaustiveness
usable rather than merely strict:

```lain
type Status { Ready, Running, Done }

func rank(s Status) i32 {
    case s {              // ERROR [E014]
        Ready:   return 1
        Running: return 2
    }
    return 0
}
```

```
[E014] Error Ln 4, Col 5: this `case` on 'Status' has no arm for Status.Done. Add one, or an `else:`.
```

Lain makes no other value of `Status`, but C can: a function declared `extern func poll() Status` may
return 7. A `case` without an `else` gives such a value to its last arm, here `Done`. To tell it apart,
name every variant and add an `else`:

```lain
type Status { Ready, Running, Done }

extern func poll() Status effects io

func rank() i32 effects io {
    case poll() {
        Ready:   return 1
        Running: return 2
        Done:    return 3
        else:    return -1       // C returned something else
    }
}
```

### 6.7 Defer Statement

`defer` schedules **one statement** to run as the current scope is left. It is the primary
mechanism for deterministic resource cleanup (RAII):

```lain
import std.fs.{open_file, close_file}

func process_file() effects io, raises, alloc {
    var f = open_file("data.txt", "r")
    defer close_file(mov f)
    // ... use f ...
    // f is closed on every exit from this scope
}
```

`defer { … }` with a braced block **is not accepted**: a block is not a statement here.

```lain
func f() {
    defer { g() }     // ERROR [E100]
}
```

```
[E100] Error Ln 2, Col 11: unexpected `{` where an expression starts
```

For several cleanup actions, write several `defer`s; they run in LIFO order, so the one written
last runs first.

**Rules for defer:**
1. Deferred statements execute in reverse order (LIFO, Last In First Out).
2. They execute on all exit paths: fall-through, `return`, `break`, or `continue`.
3. If control flow exits multiple scopes, the deferred statements of all exited scopes run, innermost scope first.
4. Control may not leave a deferred statement: a `return`, or a `break`/`continue` aimed at a loop outside it, is `[E138]`.
5. A `panic` runs no `defer`: it aborts the program at once, unlike Go's.
6. A `return` evaluates its value first, then runs the deferred statements, then returns. A
   defer cannot change the value returned, and the value can read what a defer releases:
   after `defer close_file(mov f)`, a `return` whose value reads `f` reads the open file.

```lain
// VERIFY: exit 0
func count() i32 {
    var acc = 5
    defer acc = acc + 1
    return acc              // 5: the value is taken, then the defer runs
}

func main() i32 {
    if count() != 5 { return 1 }
    return 0
}
```

Rule 1 is observable, so it is checked rather than asserted. Each iteration of the loop is a scope,
and the `defer` registered *last* runs *first* — which is why the one that reads `b_done` sees it
already set. Were the order FIFO, this program would return 0:

```lain
// VERIFY: exit 0
func lifo() i32 {
    var b_done = false
    var a_saw_b = false
    var i = 0
    while i < 1 {
        defer a_saw_b = b_done      // registered FIRST, so it runs LAST
        defer b_done = true         // registered LAST, so it runs FIRST
        i = i + 1
    }
    if a_saw_b { return 1 }
    return 0
}

func main() i32 {
    if lifo() != 1 { return 2 }      // 2, so a failure is never the LIFO answer
    return 0
}
```

Rule 4 is enforced, and the diagnostic explains why the rule has to exist:

```lain
func f() i32 {
    var x = 1
    defer return 2      // ERROR [E138]
    return x
}
```

```
[E138] Error Ln 3, Col 11: `return` inside a deferred statement would leave it. A `defer` runs while its scope is being left, so it cannot start another exit.
```

### 6.8 `assert` and `assume`

`assert P` states a fact the compiler must **prove** where it is written, and a predicate the
analysis cannot discharge is `[E012]`. Its practical use is to say where a lost fact should be
reported, instead of at whatever later line first needs it:

```lain
// VERIFY: exit 0
func last(a u8[]) u8 {
    if a.len > 0 {
        n = a.len - 1
        assert n < a.len
        return a[n]
    }
    return 0
}

func main() i32 {
    var t u8[3] = [7, 8, 9]
    if last(t) != 9 { return 1 }
    return 0
}
```

The predicate is a contract (§5.7) over the names in scope, and the program never evaluates it:
an `assert` costs nothing at run time, and removing one changes nothing the program does. So the
predicate calls no function. A call could print, or change a variable through a `var` argument,
and the program would then depend on a line that is only meant to be proved:

```lain
import std.c.{printf}

func say(x i32) i32 effects io {
    printf("I\n")
    return x
}

func main() i32 effects io {
    assert say(1) == 1          // ERROR [E141]
    return 0
}
```

```
[E141] Error Ln 9, Col 12: an `assert` is never run, so its predicate cannot call a function: it is built from literals, names, fields, `.len`, elements `a[i]`, arithmetic, conversions, comparisons, `and`, `or`, `!` and `forall`
```

The predicate may use every operator a contract may (§5.7), and an `assert` and an `assume` both owe
what those operators owe: a divisor that is not zero (`[E015]`), a shift amount below the width
(`[E086]`), an index within its array (`[E148]`).

`assume P` is the opposite: a fact the compiler **takes without proof**. Every proof after it
depends on it being true, so it is allowed only inside `unsafe` (`[E129]` outside). Its predicate
is a contract in the same way, and is never evaluated either:

```lain
func ratio(x i32) i32 {
    unsafe {
        assume x > 0              // believed, not checked
    }
    return 10 / x                 // the divisor is proven non-zero from the assumption
}
```

---

## 7. Expressions & Operators

### 7.1 Arithmetic

```lain
// SYNOPSIS
a + b      // Addition
a - b      // Subtraction
a * b      // Multiplication
a / b      // Integer division
a % b      // Modulo (remainder)
```

Each carries a proof obligation, so an operand bound is usually what makes the arithmetic
acceptable — here a refinement alias supplies it, and `/` and `%` need the divisor's range to
exclude 0 (§17, and §12 for `[E015]`):

```lain
// VERIFY: exit 0
type Small = i32 >= 1 and <= 100

func arith(a Small, b Small) i32 {
    sum  = a + b
    diff = a - b
    prod = a * b
    quot = a / b
    rem  = a % b
    return sum + diff + prod + quot + rem
}

func main() i32 {
    if arith(10, 3) != 54 { return 1 }    // 13 + 7 + 30 + 3 + 1
    return 0
}
```

### 7.2 Comparison

```lain
// SYNOPSIS
a == b     // Equal
a != b     // Not equal
a < b      // Less than
a > b      // Greater than
a <= b     // Less than or equal
a >= b     // Greater than or equal
```

A comparison is a `bool`, not an integer — as are `true`, `false`, `x in lo..hi` and the logical
operators below. A `bool` never converts to or from an integer implicitly (spec 07): returning
`a < b` from an `i32` function, `n + (a < b)`, `take(1)` for a `bool` parameter and `flag == 1`
are all [E012]. Convert explicitly: `(a < b) as i32`, `n as bool` (which is `n != 0`). An integer
is still accepted as an `if` / `while` condition, where non-zero is true, and so is a union or an
`Option(T)`, true when it holds a value. A float, a pointer, an array, a slice or a struct is not
([E012]): compare it.

### 7.3 Logical Operators

Lain uses keyword-based logical operators:

```lain
// SYNOPSIS
x > 0 and x < 100    // Logical AND
x == 0 or x == 1     // Logical OR
!condition            // Logical NOT
```

Their operands are `bool` (spec 08): `x and n` with an integer `n`, or `!n`, is [E012] — write
`n != 0`.

### 7.4 Bitwise Operators

```lain
// SYNOPSIS
a & b      // Bitwise AND
a | b      // Bitwise OR
a ^ b      // Bitwise XOR
~a         // Bitwise NOT (complement)
a << n     // Left shift
a >> n     // Right shift
```

The bitwise operators take integers. On two booleans, write `and` / `or` / `!=` (spec 08).

**A left shift must be proven not to lose bits.** `a << n` is refused unless the result fits the
left operand's type — `[E086]`, *"unsigned left shift may lose bits … prove it fits, or say you
mean to discard them: `<<%` wraps"*. Bounding both operands discharges it:

```lain
// VERIFY: exit 0
func bits(a u8, b u8) u8 {
    var v = a & b
    v = v | (a ^ b)
    v = v & ~a
    return v
}

func shifts(a u8, n u8) u8 {
    if a < 16 and n < 4 {
        return (a << n) >> n      // proven: a << n is at most 120, which fits a u8
    }
    return a
}

func main() i32 {
    if bits(12, 10) != 2 { return 1 }
    if shifts(12, 2) != 12 { return 2 }
    return 0
}
```

**A right shift rounds down.** `a >> n` is ⌊a / 2ⁿ⌋ for every integer type. On a negative signed
value the sign bit is copied in, so `-7 >> 1` is `-4`, while `-7 / 2` is `-3`, because division
truncates toward zero. A right shift cannot overflow, so only its shift amount is checked.

```lain
// VERIFY: exit 0
func half_down(x i32) i32 {
    return x >> 1
}

func main() i32 {
    if half_down(-7) != -4 { return 1 }    // rounds down
    if -7 / 2 != -3 { return 2 }           // division rounds toward zero
    return 0
}
```

### 7.5 Compound Assignment

A compound assignment applies an operator to a place and a value, and writes the result to the
place. On a variable:

```lain
// SYNOPSIS
x += 5     // Equivalent to: x = x + 5
x -= 3     // Equivalent to: x = x - 3
x *= 2     // Equivalent to: x = x * 2
x /= 4     // Equivalent to: x = x / 4
x %= 3     // Equivalent to: x = x % 3
x &= mask  // Equivalent to: x = x & mask
x |= flag  // Equivalent to: x = x | flag
x ^= bits  // Equivalent to: x = x ^ bits
```

The place is evaluated first, and once. Then the value on the right is evaluated, and then the place
is read and written. So a call inside the place runs once:

```lain
// VERIFY: exit 0
type I = i32 >= 0 and <= 1

func next(var i I) I {
    old = i
    i = 1
    return old
}

func main() i32 {
    var a i32[2] = [10, 20]
    var i I = 0
    a[next(var i)] += 1           // next runs once: this is a[0]
    if a[0] != 11 or a[1] != 20 { return 1 }
    return 0
}
```

Written out, `a[next(var i)] = a[next(var i)] + 1` calls `next` twice and names two elements. The
other difference is a value on the right that writes the place itself: `n |= f(var n)` reads `n`
after the call, and `n = n | f(var n)` before it.

A compound form carries exactly the obligation that `x = x op e` does for that place — and the
comparison and logical operators from §7.2 and §7.3 are checked here too:

```lain
// VERIFY: exit 0
func compare(a i32, b i32) i32 {
    var n = 0
    if a == b { n = n + 1 }
    if a != b { n = n + 2 }
    if a <  b { n = n + 4 }
    if a >  b { n = n + 8 }
    if a <= b { n = n + 16 }
    if a >= b { n = n + 32 }
    return n
}

func logic(x i32) bool {
    return (x > 0 and x < 100) or x == -1
}

func compound(x0 u8) u8 {
    var x = x0
    x &= 15
    x |= 3
    x ^= 1
    return x
}

func main() i32 {
    if compare(2, 5) != 22 { return 1 }    // != , < and <= hold: 2 + 4 + 16
    if logic(50) != true { return 2 }
    if compound(255) != 14 { return 3 }
    return 0
}
```

### 7.6 Type Cast (`as`)

The `as` operator performs explicit type conversions between numeric types:

```lain
var x i32 = 200
var y = x as u8           // Narrow i32 to u8; 200 fits, so it is exact
var big = 42 as i64       // Widen int to i64
var n = 'A' as int        // char to int: 65
// `300 as u8` is [E086]: `as` narrows only where the value is PROVEN to fit. The other
// three tiers say what to do when it does not — `as?` takes its `else` arm, `as%` wraps,
// `as|` clamps.
```

**Rules:**
- An integer conversion keeps the value wherever the target holds it. Where it may not — a
  narrowing, or a signedness change such as `u32` to `i32` or `usize` to `i64` — `as` needs a
  proof ([E086] otherwise), and `as?`, `as%`, `as|` state what happens to a value that does not
  fit.
- A float-to-integer conversion truncates toward zero, and `as` needs a proof that the float is
  a **number** (not a NaN) whose integral part fits the target ([E086] otherwise). The proof comes
  from a constant, a float local stored once, or comparisons that guard the cast
  (`if x >= 0.0 and x < 256.0 { x as u8 }`). An early return on the opposite test does not prove
  it: a NaN fails every comparison and reaches the cast. `as|` clamps (a NaN gives 0), `as?` takes
  its `else` arm for a NaN or a value out of range, and `as%` does not take a float ([E012]).
- Pointer casts (`*int as *void`) require an `unsafe` block.
- Non-numeric casts (e.g., struct to int) are not allowed.
- Into a refined type, the tiers keep the whole refinement. `as` owes that the value satisfies it
  ([E086]), the value it excludes included; `as?` takes its `else` arm for every other value; and
  `as|` clamps to the refinement's ends. A float is judged by its integral part: 0.5 is no
  `i32 != 0`.

```lain
// VERIFY: exit 0
type Small = u8 <= 3
type Digit = i32 >= 1 and <= 9

func small(x u8) Small { return x as| Small }
func digit(x i32) Digit { return x as| Digit }

func main() i32 {
    if small(6) != 3 { return 1 }      // clamped to the refinement's top
    if digit(-5) != 1 { return 2 }     // and to its bottom
    if digit(7) != 7 { return 3 }      // a value inside is kept
    return 0
}
```

`as%` wraps modulo a width, which a refinement does not follow, so into a refined type it is refused
and the compiler says how to write it:

```lain
type Small = u8 <= 3

func get(x u8) Small {
    return x as% Small          // ERROR [E012]
}
```

```
[E012] Error Ln 4, Col 12: `as%` wraps to a width, and 'Small' is a refined type: wrap into the base type, then convert: `(x as% u8) as Small`, which owes the fit.
```

```lain
// VERIFY: exit 0
type Small = u8 <= 3

func get(x u16) Small {
    b = x as% u8                // wraps at u8: 258 gives 2
    if b <= 3 { return b as Small }
    return 0
}

func main() i32 {
    if get(258) != 2 { return 1 }
    return 0
}
```

A refinement that excludes a value inside its range has no single nearest end for that value, so
`as|` into it is refused:

```lain
type NonZero = i32 != 0

func get(x i32) NonZero {
    return x as| NonZero        // ERROR [E012]
}
```

```
[E012] Error Ln 4, Col 12: `as|` clamps to the ends of a range, and 'NonZero' excludes 0 inside it: write `as` (proven to fit) or `as?` with `else`.
```

Both of these convert into `NonZero`:

```lain
// VERIFY: exit 0
type NonZero = i32 != 0

func share(n i32, d NonZero) i32 { return n /% d }

func proven(n i32, x i32) i32 {
    if x == 0 { return 0 }
    return share(n, x as NonZero)          // x is not 0 here
}

func tested(n i32, x f64) i32 {
    return share(n, x as? NonZero else 1)  // 0.5 gives 0, which NonZero excludes
}

func main() i32 {
    if proven(10, 0) != 0 or proven(10, 5) != 2 { return 1 }
    if tested(10, 0.5) != 10 or tested(10, 2.5) != 5 { return 2 }
    return 0
}
```

A contract has no branches to clamp with, so it cannot clamp to a refined type either (§5.7):

```lain
type Digit = i32 >= 1 and <= 9

func f(x i32, y i32) i32
    requires x as| Digit == y   // ERROR [E141]
{
    return y
}
```

```
[E141] Error Ln 4, Col 14: a contract cannot clamp to a refined type: compare the value with its bounds instead
```

### 7.7 Operator Precedence

| Precedence | Operators | Associativity | Description |
|:-----------|:----------|:-------------|:------------|
| 1 (highest) | `()` `[]` `.` | Left | Grouping, indexing, field access |
| 2 | `!` `~` `-` `*` | Right | Unary NOT, complement, negation, deref |
| 3 | `as` | Left | Type cast |
| 4 | `*` `/` `%` | Left | Multiplicative |
| 5 | `+` `-` | Left | Additive |
| 6 | `<<` `>>` | Left | Bit shift |
| 7 | `&` | Left | Bitwise AND |
| 8 | `^` | Left | Bitwise XOR |
| 9 | `\|` | Left | Bitwise OR |
| 10 | `<` `>` `<=` `>=` `in` | Left | Comparison / bounds check |
| 11 | `==` `!=` | Left | Equality |
| 12 | `and` | Left | Logical AND |
| 13 (lowest) | `or` | Left | Logical OR |

> [!NOTE]
> Use parentheses to override precedence when intent is unclear: `(a + b) * c`.

### 7.8 Structural Equality

The equality operators (`==` and `!=`) compare two values of one type. They are defined for:
- Integers, `bool`, and floats as IEEE 754 compares them (a NaN is unequal to itself)
- Pointers, by address
- An enum whose variants have no fields
- An array whose elements are integers or `bool`s, element by element
- A struct whose every field has them, field by field
- A slice against a **string literal**: `s == "red"` compares the bytes and the lengths

```lain
// VERIFY: exit 0
type Mode { Read, Write }
type Request { id i32, mode Mode, tag u8[2] }

func main() i32 {
    a = Request(7, Mode.Read, [1, 2])
    b = Request(7, Mode.Write, [1, 2])
    if a == b { return 1 }              // the modes differ
    if a.tag != b.tag { return 2 }
    return 0
}
```

Any other slice or array, an enum with fields, a union, and a struct with a field of one of these
have no `==`: using it is `[E012]`, and for a struct the message names the field. Compare the
elements, or match the value with `case`.

### 7.9 Numeric Conversions

Lain supports **implicit widening** between integer types: a value of lower rank can be used where a higher-rank integer is expected, without an explicit cast (see §2.2).

**Widening (implicit, no cast needed):**
```lain
var x u8 = 42
var y int = x        // OK: u8 widened to int implicitly
var z = x + 1000     // OK: result type is int
```

**Narrowing (explicit, requires `as`):**
```lain
var n int = 42
var b = n as u8      // Explicit: int -> u8

// `as` is the PROVEN tier: it narrows only where the compiler can show the value fits, and is
// [E086] otherwise — `var n int = 300` then `n as u8` does not compile, and neither does
// an unbounded `u32` narrowed to `u8`, or converted to `i32` (a signedness change narrows
// too). To narrow a value you cannot bound, say which behaviour you mean: `as?` checks at
// run time and takes its `else` arm, `as%` truncates modulo 2^N, `as|` clamps. Spec §8,
// cast tiers.
```

**Float/float.** `f32` to `f64` is implicit, because it is exact. `f64` to `f32` rounds, so it
is written: `d as f32` ([E012] without it), giving the nearest `f32`, ±infinity beyond its range,
and a NaN for a NaN. A float literal takes an `f32` destination's type, but two literals compute in
`f64`, so `x f32 = 0.5 * 3.0` also needs `as f32`.

```lain
func narrow(d f64) f32 {
    x f32 = d                 // ERROR [E012]: rounds the value, write `as f32`
    return x
}
```

**Float/int (explicit, requires `as`).** Note the literal: `f f64 = 3` is itself `[E012]`,
because an integer literal does not implicitly become a float either.

```lain
func main() i32 {
    f f64 = 3.0
    i = f as int         // Explicit: float -> int (3.0 is a constant, so it is proven to fit)
    g = i as f64         // Explicit: int -> float
    return 0
}
```

A float that is not a constant must be shown to fit before `as` converts it. This is the
conversion that destroyed Ariane 5 in 1996: a 64-bit float, larger than 32767, converted to a
16-bit integer.

```lain
func horizontal_bias(bh f64) i16 {
    return bh as i16     // ERROR [E086]: bh may be a NaN, or beyond what an i16 holds
}
```

```lain
// VERIFY: exit 0
func bias(bh f64) i16 {
    if bh >= -32768.0 and bh < 32768.0 { return bh as i16 }   // proven
    return bh as| i16                                          // or say what you mean: clamp
}

func main() i32 {
    if bias(100.9) != 100 { return 1 }
    if bias(40000.0) != 32767 { return 2 }
    return 0
}
```

**Pointer casts (requires `unsafe`):**
```lain
func main() i32 {
    var n int = 42
    p = &n
    unsafe {
        vp = p as *void        // pointer cast inside unsafe
    }
    return 0
}
```

### 7.10 Evaluation Order

The evaluation of expressions, function arguments, and operands is strictly defined as **Left-to-Right**.
For `foo(a(), b())`, `a()` is guaranteed to execute and return before `b()` is executed.

---

## 8. Type Constraints

Lain uses **equation-style type constraints** to statically verify function requirements and guarantees. All checks are performed at compile time with zero runtime overhead.

### 8.1 Parameter Constraints

Constraints on parameters are written directly after the type:

```lain
func safe_div(a int, b int != 0) i64 {
    return a / b          // i32 / i32 is an i33: TYPE_MIN / -1 is 2^31, and an i64 holds it
}
```

The compiler verifies at each call site that `b` cannot be zero. (The quotient is returned wide
because one signed quotient does not fit its operands' type — `TYPE_MIN / -1`. Returning an `int`
instead needs a fact that rules it out, such as `b int > 0`, or an explicit policy: `a /% b`
wraps, `a /| b` saturates.)
```lain
func safe_div(a int, b int != 0) i64 {
    return a / b
}

func main() i32 {
    var ok = safe_div(10, 2)      // OK: 2 != 0
    var bad = safe_div(10, 0)     // ERROR [E012]: 0 violates b != 0
    return 0
}
```

**Supported constraint operators:**
| Constraint | Meaning |
|:-----------|:--------|
| `b int != 0` | b must not be zero |
| `b int > 0` | b must be positive |
| `b int >= 0` | b must be non-negative |
| `b int < a` | b must be less than a |
| `b int > a` | b must be greater than a |
| `b int == 1` | b must equal 1 |

A bound is a number, an integer module constant (folded to its value), another parameter, or a sum
or difference of these. A name that is none of these is refused: `[E106]` when nothing has that
name, `[E100]` when it names something else. A bound compares the numbers, whatever the types on its
two sides: with `a i32` = -1 no `n u16` is `< a`, and every `u8` is `< 300`.

```lain
// VERIFY: exit 0
MAX i32 = 1000

func scale(x i32 >= 0 and <= MAX) i32 {
    return x * 1000          // proven: at most 1,000,000
}

func main() i32 {
    if scale(7) != 7000 { return 1 }
    return 0
}
```

### 8.2 Return Type Constraints

Constraints on the return value are written after the return type:

```lain
// The refinement on `x` is doing real work: `0 - x` at INT32_MIN has no positive
// answer in i32, so an unrefined `abs` does not compile. This is the one place the
// C version of this function is famously wrong.
func abs(x int >= -2147483647) int >= 0 {
    if x < 0 { return 0 - x }
    return x
}
```

The compiler verifies that **all** return paths satisfy `result >= 0`:
```lain
// ERROR [E086]: -1 does not satisfy >= 0
func bad_abs(x int) int >= 0 {
    return -1
}
```

### 8.3 Membership (`in`): ranges and lists of constants

**`in` means membership in a set.** The set is written either as a range — `lo..hi` excluding
`hi`, or `lo..=hi` including it, each bound evaluated once — or as a list of constants,
`[a, b, c]` (§8.3.3). The value being tested comes first: `x in lo..hi`, `x in [a, b, c]`.

An index into a container is the case that matters most, and it is now spelled out rather than
implied: the indices of `arr` are `0..arr.len`.

> [!IMPORTANT]
> **`x in <container>` was retired.** It read as "x is a valid index into arr", which is not what
> membership means — `arr` is a sequence of elements, not a set of indices. Write the range you mean.
> Both old spellings are refused, with the replacement in the message:

```lain
func f(a i32[8], i usize) i32 {
    if i in a { return a[i] }          // ERROR [E100]
    return 0
}
```

```
[E100] Error Ln 2, Col 8: `i in a` as an index test was retired: `in` means membership in a set, and a's indices are the range `0..a.len`. Write `i in 0..a.len` (or `i < a.len`). Membership in a container's ELEMENTS is a scan, which is a function you write; `in` takes a list of constants (`x in [a, b]`).
```

```lain
type L {
    src u8[],
    pos usize in src                   // ERROR [E100]
}
```

```
[E100] Error Ln 3, Col 18: `in src` as an index refinement was retired: `in` means membership in a set. Write `in 0..src.len` for an index, always below the length, or `in 0..=src.len` for a cursor that may rest at the end.
```

#### 8.3.1 Parameter constraint (`i int in 0..arr.len`)

As a parameter constraint, `in` declares which set a value belongs to, so the body may index it
without a check:

```lain
func get(arr int[10], i int in 0..arr.len) int {
    return arr[i]      // always safe: the caller established 0 <= i < 10
}

func main() i32 {
    var a int[10] = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9]
    return get(a, 5) as i32
}
```

It means the same as the two clauses `i >= 0 and i < arr.len`. The obligation is the **caller's**,
and a call that does not establish it is refused:

```lain
func get(arr int[10], i int in 0..arr.len) int {
    return arr[i]
}

func main() i32 {
    var a int[10] = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9]
    return get(a, 15) as i32        // ERROR [E012]
}
```

```
[E012] Error Ln 7, Col 12: a required precondition is not established here
```

#### 8.3.2 Bounds-proving condition (`idx in 0..arr.len`)

As an expression, `idx in 0..arr.len` is a `bool`. Used as the condition of an `if` or `while` it
creates an **in-guard** that authorises `arr[idx]` in the guarded body, with no `unsafe` and no
runtime check:

```lain
func peek(data u8[:0], pos usize) int {
    if pos in 0..data.len { return data[pos] as int }   // safe: in-guarded
    return 0
}
```

**While loops.** The counter is a `usize`, and it has to be: the range's upper bound is `data.len`,
a `usize`, so an `int` counter could leave `i32` on a long enough slice. The not-found answer is the
length rather than `-1` for the same reason — it keeps the return type `usize`.

```lain
func find_zero(data u8[:0]) usize {
    var i usize = 0
    while i in 0..data.len decreasing data.len - i {
        if (data[i] as int) == 0 { return i }   // safe: in-guarded
        i += 1
    }
    return data.len
}
```

**And-chain composition.** The guard propagates through `and`, so the right-hand side may index:

```lain
type Lexer {
    src u8[],
    pos usize in 0..=src.len
}

func scan_to_quote(var l Lexer) {
    while l.pos in 0..l.src.len and (l.src[l.pos] as int) != '"' decreasing l.src.len - l.pos {
        l.pos += 1   // l.src[l.pos] is safe on both sides of the `and`
    }
}

func main() i32 {
    return 0
}
```

> [!IMPORTANT]
> **An index and a cursor are different sets, and the field says which.** A scanning cursor is
> `pos usize in 0..=src.len` — it may rest one past the last byte, which is where the loop above
> leaves it. An index is `pos usize in 0..src.len`, always below the length; a loop that advances past
> the last byte breaks that form on its final iteration and the store is refused with `[E121]`.
>
> The guard inside the loop is what turns the cursor back into an index where one is needed. That is
> the division of labour: the field carries what is always true, the guard proves what is true here.
> (`pos usize <= src.len` is the same set as `in 0..=src.len`, written as a relation.)

**Termination.** `idx in 0..arr.len` gives `idx < arr.len`, so the measure `arr.len - idx` is
recognised as non-negative by the termination verifier (§6.3).

**Scoping.** In-guards are scoped to the body of the `if`/`while`. They do not extend to an `else`
branch or to code after the block.

> [!NOTE]
> A guard matches the access **structurally**: `pos in 0..data.len` guards exactly `data[pos]`. A
> different offset is not guarded and is refused on its own merits — `data[pos + 1]` under that guard
> is `[E085]`, because the guard says nothing about `pos + 1`.

#### 8.3.3 List membership (`x in [a, b, c]`)

`x in [a, b, c]` is `true` when `x` equals one of the elements. `x` is evaluated once and compared
with each element in turn:

```lain
// VERIFY: exit 0
func is_space(c u8) bool {
    return c in [' ', 9, 10, 13]
}

func main() i32 {
    if !is_space(' ') { return 1 }
    if !is_space(10) { return 2 }
    if is_space('a') { return 3 }
    return 0
}
```

The elements are **closed constants**: number and character literals, and arithmetic on them —
`' '`, `-3`, `'a' + 1`. A name is not followed, so a value known only at run time is refused with the
spelling to use instead:

```lain
func f(x i32, y i32) bool {
    return x in [1, y]                 // ERROR [E012]
}
```

```
[E012] Error Ln 2, Col 21: each element of a membership list is a constant (numbers and characters, and arithmetic on them); for a value known only at run time, compare: `x == a or x == b`.
```

**The test is exact; the narrowing is the hull.** These are two different facts, and confusing them
is the natural mistake. `i in [0, 2]` is true for `0` and `2` and **false for `1`** — but inside the
true branch the analysis knows only that `i` lies between the smallest element and the largest,
`0..=2`. That is enough to prove an index into a three-element array:

```lain
// VERIFY: exit 0
func pick(t u8[3], i usize) u8 {
    if i in [0, 2] { return t[i] }     // the hull 0..=2 proves the index
    return 0
}

func main() i32 {
    var t u8[3] = [7, 8, 9]
    if pick(t, 2) != 9 { return 1 }    // 2 is a member
    if pick(t, 1) != 0 { return 2 }    // 1 is inside the hull, but not in the set
    return 0
}
```

Because the narrowing is the hull, a gap in the list does not help a bound: over the same array,
`i in [0, 5]` narrows `i` to `0..=5`, which does not fit, and `t[i]` is `[E085]`.

**The comparison is mathematical**, not C's. A `u8` holding `44` does not match `300`, although
`300` reduced to a byte is `44`; and `255` does not match `-1`. Each element is compared with `x` as
the integer it is, whatever the types:

```lain
// VERIFY: exit 0
func hit(c u8) i32 {
    if c in [-1, 300, 7] { return 1 }
    return 0
}

func main() i32 {
    if hit(255) != 0 { return 1 }      // not -1
    if hit(44) != 0 { return 2 }       // not 300, though 300 mod 256 = 44
    if hit(7) != 1 { return 3 }
    return 0
}
```

`in` tests an integer against integers, so a `bool` on the left is `[E012]`, and an empty list
`x in []` is the parser's `[E100]`. Membership in a container's **elements** — "is `v` anywhere in
`arr`?" — is not `in` at all: it is a scan, and a scan is a function you write.

### 8.4 Relational Constraints Between Parameters

Constraints can reference other parameters:

```lain
// `b > a` alone does not bound `b - a`: at a = INT32_MIN and b = INT32_MAX the
// difference does not fit. Bounding the operands is what makes the subtraction provable.
func require_lt(a int >= 0 and <= 1000, b int > a and <= 1000) int {
    return b - a     // Always positive
}

func clamp(x int, lo int, hi int >= lo) int >= lo and <= hi {
    if x < lo { return lo }
    if x > hi { return hi }
    return x
}
```

### 8.5 Multiple Constraints

Chain constraints with `and`:

```lain
func bounded(x int >= 0 and <= 100) int {
    return x
}
```

### 8.6 Static Verification Mechanism

Two parts work together. The **range analysis** (Value Range Analysis, VRA) goes over every
function and works out what the values can be: a range for each variable and how pairs of
variables compare. It always terminates, in time polynomial in the size of the function. What it
finds is used as candidate facts.

The **judge** decides. It restates each obligation (an index in bounds, an operation that cannot
overflow, a divisor that is not zero, a measure that falls) as a question in linear integer
arithmetic: do the facts at this point imply it? An untrusted solver looks for a proof within a
fixed budget, and a small checker replays that proof step by step in exact integers. A proof that
is not found within the budget is a refusal, with the obligation's code, never an assumption.

| Property | Value |
|:---------|:------|
| Deterministic | Yes (the same program gets the same verdict; the budget counts steps, not time) |
| Terminates | Yes (the range analysis is polynomial, the judge's search is budgeted) |
| Sound | Yes (a program is accepted only with a checked proof of every obligation) |
| Complete | No (may reject valid programs: a fact it cannot state, or a proof past its budget) |
| Runtime overhead | Zero |

`--judge=vra` lets the range analysis decide on its own instead, as the compiler did before the
judge; it is kept to compare the two.

**How the range analysis works:**

1. **Interval tracking**: Every integer variable carries a range `[min, max]`.
   - Literals: `10` -> `[10, 10]`
   - Types: `u8` -> `[0, 255]`, `int` -> `[-2^31, 2^31-1]`

2. **Arithmetic propagation**:
   - `[a, b] + [c, d]` -> `[a+c, b+d]`
   - `[a, b] - [c, d]` -> `[a-d, b-c]`

3. **Control flow refinement**:
   - Inside `if x < 10`: `x` is narrowed to `[min, 9]`
   - Inside `else`: `x` is narrowed to `[10, max]`
   - After merge: conservative hull (union of both branches)

4. **Assignment tracking**: Ranges are updated through assignments.

5. **Linear constraint propagation**: `x = y + 1` implies `x > y`, as a *relation* and not
   merely as two separate ranges.

That last one is worth seeing, because a relation between two variables is invisible in any single
variable's range. The way to observe it is reachability: if the compiler knows `x > y`, then the
branch `x <= y` is dead, and code inside it is never required to prove anything — so a division by
zero there is accepted:

```lain
type Small = i32 >= 0 and <= 1000

func rel(y Small) i32 {
    x = y + 1
    if x <= y {
        return 5 /% 0      // unreachable: the compiler has x > y
    }
    return x
}

func main() i32 {
    return rel(3)
}
```

Take the relation away — two independent parameters with the same ranges — and the identical branch
is refused, which is what makes the example evidence rather than illustration:

```lain
type Small = i32 >= 0 and <= 1000

func rel(y Small, x Small) i32 {
    if x <= y {
        return 5 /% 0      // ERROR [E015]: reachable, and the divisor is 0
    }
    return x
}
```

```
[E015] Error Ln 5, Col 16: divisor is not provably non-zero
```

### 8.7 Facts After a Loop

The analysis carries facts across a loop. A counter's final value is known after it, and so is a
total accumulated at a fixed step:

```lain
// VERIFY: exit 0
func main() i32 {
    var x = 0
    for i in 0..10 {
        x = x + 1
    }
    assert x == 10                  // proven: the loop ran exactly 10 times
    t u8[10] = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9]
    var j usize = 0
    while j < 10 {
        j = j + 1
    }
    if t[j - 1] != 9 { return 1 }   // j is 10 after the loop, so this is t[9]
    return 0
}
```

What the analysis cannot bound across a loop, such as a total of values it knows nothing about,
needs a bound from elsewhere: §17.3 shows the three places one can come from.

---

## 9. Module System

### 9.1 Import

The `import` keyword loads another Lain module. Module paths use dot-notation corresponding to the filesystem hierarchy:

```lain
import std.c            // Loads std/c.ln
import std.io           // Loads std/io.ln
import std.fs           // Loads std/fs.ln
import tests.stdlib.dummy   // Loads tests/stdlib/dummy.ln
import std.fs as fs         // Namespace aliasing
```

An `import` makes the module's declarations available through the last segment of its path: after `import std.math`, write `math.max`. A bare `max` is `[E105]`, and the message names both remedies. `import std.math.{max, min}` brings the listed names in unqualified, and those alone. `import std.fs as fs` chooses the qualifier: `fs.open_file()`.

Import a name from the module that defines it. `std.io` uses `printf` from `std.c` and does not define it, so `import std.io.{printf}` and `io.printf` are `[E106]`, and the message names `std.c`. A `[private]` name cannot be imported (`[E084]`), and a name imported from a module cannot also be defined in the file that imports it (`[E013]`).

A qualifier does not reserve its name. After `import std.c.{libc_printf}`, a parameter or local
named `c` is allowed, and inside its scope `c.pos` reads the local's field.

### 9.2 Names of Different Modules

A module's names are its own. What a module does not list in an import takes no name away from it: a program that imports `{put}` may define its own `File`, although the module has a `File` too, and the same holds for the module's helpers, its `[private]` names and the C functions it declares. The two `File`s are different types.

```lain
import std.fs                       // std.fs has a type `File`

type File { lines i32 }             // and so has this program

func count(f File) i32 { return f.lines }

func size_of_name(f fs.File) i32 { return 1 }   // the other one, by its qualifier
```

A message about a program with two such names calls the imported one by its module: `std_fs__File`.

An `extern` names a C function, and C has one function of each name. Two modules may declare the same one, if they declare it alike; declarations that differ are `[E013]`. A Lain function may have the name of a C function that another module declares.

In the generated C code a function is `static` and its name has the prefix `lain_f_`, so it can never meet a name of a C library linked with the program; `main`, an `extern` and a type keep their own names. No type or `extern` may begin with a prefix the compiler uses there (`[E013]`): `lain_f_` for a function, `lain_ro_` for a constant table, `Slice_`, `Vec_` and `Fn_` for the types it names, and `lain_b_`, `lain_c_`, `lain_m`, `lain_rt_` and `lain_vt`.

| Lain Declaration | Generated C Name |
|:-----------------|:-----------------|
| `func add(...)` in `main.ln` | `lain_f_add(...)` |
| `func print(...)` in `std/io.ln` | `lain_f_print(...)` |
| `type File` in `std/fs.ln` | `File` (`typedef struct File File;`) |

A function or a type of an imported module whose name another module also has is written with its
module there too: `lain_f_geom__area`, `std_fs__File`.

Circular imports are implicitly prevented; each module is loaded at most once.

### 9.3 Standard Library

Lain ships with a minimal standard library:

| Module | Purpose |
|:-------|:--------|
| `std.c` | Core C bindings (stdio, stdlib) |
| `std.io` | Console output (`print`/`println`) |
| `std.fs` | File operations with ownership safety |
| `std.mem` | Heap memory, owned: `mem_alloc`, `mem_free` |
| `std.math` | Pure math utilities |
| `std.option` | Generic `Option(T)` type |
| `std.result` | Generic `Result(T, E)` type |
| `std.string` | Comparison and search over byte strings (`u8[]`) |

**`std/c.ln`** — Core C bindings:
```lain
extern type FILE

extern func printf(fmt *u8, ...) int effects io
extern func fopen(filename *u8, mode *u8) mov *FILE | none effects io, alloc
extern func fclose(stream mov *FILE) int effects io
extern func fputs(s *u8, stream *FILE) int effects io
extern func fgets(s *var u8, n int, stream *FILE) *var u8 | none effects io
extern func libc_printf(fmt *u8, ...) int effects io
extern func libc_puts(s *u8) int effects io
```

> [!IMPORTANT]
> Every one of these carries `effects io`, and the two that hand back storage carry `alloc` as
> well. The row is not decoration here: an `extern` with no row is read as doing *everything*, so
> these declarations are what let a caller's row be as narrow as `effects io`.

**`std/io.ln`** — Basic I/O:
```lain
import std.c.{libc_printf, libc_puts}

func print(s u8[:0]) effects io {
    // An explicit "%s", so a '%' in the caller's bytes is never read as a
    // conversion specifier — passing `s.data` as the format is the classic
    // format-string vulnerability.
    libc_printf("%s", s.data)
}

func println(s u8[:0]) effects io {
    libc_puts(s.data)
}

func main() i32 { return 0 }
```

**`std/fs.ln`** — File system with ownership:
```lain
import std.c.{FILE, fopen, fclose, fputs}

type File {
    mov handle *FILE       // Owned file handle -> File is linear
}

// fopen answers `none` when it fails, and a File holds a handle, so the failure is
// met here: a panic, not a later fputs on no file.
func open_file(path u8[:0], mode u8[:0]) mov File effects io, raises, alloc {
    raw = fopen(path.data, mode.data) else panic("open_file: could not open file")
    return File(raw)
}

func close_file(mov {handle} File) effects io {
    fclose(mov handle)
}

func write_file(f File, s u8[:0]) effects io {
    fputs(s.data, f.handle)
}

func main() i32 { return 0 }
```

> [!NOTE]
> The `File` type is a safe wrapper around C's `FILE*`. Because `handle` is declared `mov`, `File` is
> **linear**: it must be consumed exactly once, via `close_file(mov f)`. Forgetting to close a file is
> `[E003]` — a linear value not consumed before it goes out of scope. (`[E002]` is the opposite
> mistake, closing it twice.)
>
> Note also that `close_file` takes the `File` apart, `mov {handle} File`, and then passes
> `mov handle` on to `fclose`, which releases it. Both steps are needed: §4.3 explains why a
> function that takes `mov` and does nothing with it has not consumed anything, and why taking the
> value apart leaves `handle` owed.

**`std/mem.ln`** — Heap memory. An allocation is an owned pointer, so forgetting to free it is `[E003]`
and freeing it twice is `[E002]`:

| Function | Signature | Description |
|:---------|:----------|:------------|
| `mem_alloc` | `func mem_alloc(size usize) mov *u8 \| none effects io, alloc` | `size` bytes, not initialised, or `none` when there is no memory |
| `mem_alloc_zeroed` | `func mem_alloc_zeroed(size usize) mov *u8 \| none effects io, alloc` | The same, every byte 0 |
| `mem_free` | `func mem_free(ptr mov *u8) effects io` | Frees it, and consumes the pointer |
| `mem_free_slice` | `func mem_free_slice(T type, mov s T[]) effects io` | Frees the storage of an owned slice (§2.5) |
| `swap`, `replace` | see §4.4 | Exchange two places, or put a new value where an owned one was |

The pointer can be used only after the test for `none`, so a program cannot forget that memory may run
out. C lets `malloc(0)` return null, so `mem_alloc(0)` may be `none` on one system and a pointer on another.

There is no `realloc`: when it fails, C keeps the old block, but its owner has given it away.

The module also declares C's own `libc_malloc` and `libc_calloc`, which return `mov *void | none`, and
`libc_free`. A pointer from `mem_alloc` is read-only until it is cast, and `as mov` passes the ownership on:

```lain
import std.mem.{mem_alloc, mem_free}

func main() i32 effects io, raises, alloc {
    buf = mem_alloc(2) else panic("out of memory")
    var second u8 = 0
    unsafe {
        p = buf as mov *var u8      // p owns the memory from here
        *p = 65
        *(p + 1) = 66
        second = *(p + 1)
        mem_free(mov p as *u8)
    }
    if second != 66 { return 1 }
    return 0
}
```

**`std/math.ln`** — Pure math utilities:

| Function | Signature | Description |
|:---------|:----------|:------------|
| `min` | `func min(a int, b int) int` | Returns the smaller of two values |
| `max` | `func max(a int, b int) int` | Returns the larger of two values |
| `abs` | `func abs(x int) int` | Returns the absolute value |
| `clamp` | `func clamp(x int, lo int, hi int) int` | Clamps x to [lo, hi] |

All functions in `std/math` are pure (`func`), with no side effects or external dependencies.

**`std/string.ln`** — Byte strings. A string literal is a `u8[:0]`, which passes as a `u8[]`:

| Function | Signature | Description |
|:---------|:----------|:------------|
| `eq` | `func eq(a u8[], b u8[]) bool` | The same bytes |
| `starts_with` | `func starts_with(s u8[], p u8[]) bool` | `s` begins with `p` |
| `ends_with` | `func ends_with(s u8[], p u8[]) bool` | `s` ends with `p` |
| `index_of` | `func index_of(s u8[], c u8) usize <= s.len` | The first position of `c`, or `s.len` when there is none |
| `compare` | `func compare(a u8[], b u8[]) i32 >= -1 and <= 1` | Byte order, unsigned; a proper prefix first |

They are written in Lain: every index is proven in bounds and every loop to end.

**`std/option.ln`** — Generic Option type:
```lain
import std.option.{Option}

func main() int {
    var a = Option(int).Some(42)
    var b = Option(int).None

    var x = 0
    case a {
        Some(v): x = v
        None: x = 0
    }
    return x  // 42
}
```

`Option(T)` is a compile-time generic ADT with two variants: `Some { value T }` and `None`.

**`std/result.ln`** — Generic Result type:
```lain
import std.result.{Result}

func main() int {
    var r = Result(int, int).Ok(15)
    var x = 0
    case r {
        Ok(v): x = v
        Err(e): x = e
    }
    return x  // 15
}
```

`Result(T, E)` is a compile-time generic ADT with variants `Ok { value T }` and `Err { error E }`. Combined with pattern matching, it provides type-safe error handling.

### 9.4 Name Resolution & Forward Declarations

Lain uses a multi-pass compiler. Functions, types and module constants can be referenced before they are declared in the source file; a local cannot. There is no need for forward declarations or header files.

```lain
func main() int { return helper() }
func helper() int { return 42 }      // OK: defined after use
```

---

## 10. C Interoperability

Lain compiles to C and provides first-class mechanisms for interfacing with C code.

### 10.1 C Headers

A Lain program includes no C header. Each C function it calls is declared with `extern`
(§10.2), and the generated C declares that function with the prototype the `extern` states, in
Lain's types. A header would declare the same function again in C's types, and the C compiler
refuses the pair when they differ: `extern func puts(s *u8) int` declares `uint8_t *` where
`<stdio.h>` declares `const char *`. The rest of a header, its macros and constants, cannot be
named from Lain. So `c_include` is a reserved word, and a declaration is refused:

```lain
c_include "<stdio.h>"      // ERROR [E100]

func main() i32 {
    return 0
}
```

### 10.2 Extern Functions

The `extern` keyword declares functions defined in C:

```lain
extern func abs(n int) int
extern func malloc(size usize) mov *void
extern func free(ptr mov *void)
extern func exit(status int)
```

Ownership annotations (`mov`) can be applied to extern parameters and return types.
`malloc` returns `mov *void` (the caller owns the allocation).
`free` takes `mov *void` (it consumes the pointer).

**What C receives.** A struct reaches C as a copy, as between two C functions. A `var` parameter and an
array reach it as a pointer to the caller's storage. A text (`u8[:0]`) reaches it as a pointer to its
first byte, without its length: C finds the end by the `0`. These four

```lain
type Point { x i32, y i32 }

extern func show(p Point) effects io
extern func turn(p var Point) effects io
extern func fill(a var i32[4]) effects io
extern func say(s u8[:0]) effects io
```

are declared in the C as

```c
void show(Point);
void turn(Point* restrict);
void fill(int32_t* restrict);
void say(uint8_t*);
```

**Declare a C string as `u8[:0]`.** Then the C function can be given only what ends with a `0`. A part of an
array may not, and is refused:

```lain
extern func strlen(s u8[:0]) usize effects io

func main() i32 effects io {
    b = [72 as u8, 105]
    if strlen("Hi") != 2 { return 1 }
    return strlen(b[0..2]) as% i32        // ERROR [E089]
}
```

If `s` is declared `*u8`, `strlen(b[0..2].data)` compiles, and the C reads past the end of `b`. C stops at the
first `0`, so for `"a\0b"` this `strlen` returns 1, while the text's `.len` is 3.

Every other slice is refused as a parameter, and every slice and text as a result (`[E131]`): declare
`p *u8, n usize`. A C function that takes a text cannot become a function value (`[E122]`), because a call
through a value passes the length too. A Lain function that calls it can.

**A `var` argument is lent for the call only.** The C function may use such a pointer, of a `var` parameter,
an array or a text, only until it returns. The compiler relies on this, and after the call it assumes that nothing but
the program changes the argument. A C function that keeps the pointer is a broken extern, in the
same way as one that does more than its effect row says. Rust's FFI has the same rule: a `&mut T`
passed to C is valid for the call only. With this C,

```c
static uint32_t *kept;
void ext_keep(uint32_t *x) { kept = x; }
void ext_poke(void) { if (kept) *kept = 5; }
```

the program below is accepted, and the C it is compiled to reads `t[5]`:

```lain
extern func ext_keep(x var u32) effects io
extern func ext_poke() effects io

func main() i32 effects io {
    var n u32 = 1
    ext_keep(var n)               // the C keeps &n: a broken extern
    t u8[4] = [10, 11, 12, 13]
    if n < 4 {
        ext_poke()                // writes 5 into n
        return t[n] as i32        // proven in bounds; reads t[5]
    }
    return 99
}
```

To give C a pointer it may keep, declare the parameter as a raw pointer and pass `&n`. C may then
write `n` during any later call, as long as `n` is not lent at that moment, so test `n` after those
calls:

```lain
extern func ext_keep(x *var u32) effects io
extern func ext_poke() effects io

func main() i32 effects io {
    var n u32 = 1
    ext_keep(&n)                  // C may keep this pointer
    ext_poke()                    // and write n through it
    t u8[4] = [10, 11, 12, 13]
    if n < 4 {
        return t[n] as i32
    }
    return 99
}
```

**What an `extern` promises.** Lain cannot look into a C function, so it believes the following of each
one. A C function that breaks one of them makes the program's behaviour undefined:

- it does what its declaration says: it takes and returns those types, it has no effect its row does
  not name, every value it returns or writes is a valid one of its type, and a `[noreturn]` function does
  not return;
- it keeps no pointer it received for a `var`, array or text parameter after it returns, nor one from a slice that
  a struct brought along;
- it may keep a raw pointer, but while the place that pointer names is lent, `var` or for reading, it
  does not write the place, nor let it be written, through that pointer: it does not hand the pointer
  back, or to a callback, for Lain code to write through;
- when it calls a Lain function, through a function pointer, no argument overlaps one that is `var`;
- it starts no thread that uses the program's memory.

The third is the one that is easy to break. A C function that keeps a buffer and fills it while nobody has
it lent is fine: `ext_poke` above writes `n` between two uses in the function that owns it, and `n` is
tested after the call. Here the same C function writes a value that is lent:

```lain
extern func ext_keep(x *var u32) effects io
extern func ext_poke() effects io         // writes 5 through the pointer it kept

type Slot { n u32, used bool }

func pick(s Slot, t u8[4]) u8 effects io {
    if s.n < 4 {
        ext_poke()                        // s is lent: a broken extern
        return t[s.n]                     // proven in bounds; reads t[5]
    }
    return 0
}

func main() i32 effects io {
    var s = Slot(1, true)
    ext_keep(&s.n)
    return pick(s, [10, 11, 12, 13]) as i32
}
```

`lain --trust-report` lists the externs a program calls, with what each row claims, so it lists the C
functions this has to be true of.

**The command line.** `main` takes no parameters, or exactly C's two: `func main(argc i32, argv
**u8) i32` (`argc` may be spelled `int`). Any other parameter list is `[E100]`. `argv` is a raw
pointer, so reading it is done inside `unsafe`:

```lain
// VERIFY: exit 1
func main(argc i32, argv **u8) i32 {
    if argc >= 2 {
        var c u8 = 0
        unsafe {
            first = *(argv + 1)       // argv[1], a NUL-terminated C string
            c = *first                // its first byte
        }
        return c as i32
    }
    return 1                          // run with no arguments, argc is 1
}
```

Write the binding `first = *(argv + 1)` without a type: `first *u8 = *(argv + 1)` reads as a
multiplication.

### 10.3 Extern Types (Opaque)

See §2.9. Opaque types allow wrapping C handles safely:

```lain
extern type FILE
extern func fopen(filename *u8, mode *u8) mov *FILE | none
```

### 10.4 Variadic Parameters

C-style variadic parameters are supported in extern declarations:

```lain
extern func printf(fmt *u8, ...) int
```

The `...` is only valid in `extern` function declarations.

### 10.5 Type Mapping

| Lain Type | C Type | Context |
|:----------|:-------|:--------|
| `int` | `int32_t` | The alias of `i32` |
| `u8` | `uint8_t` | |
| `usize` | `uint64_t` | 64 bits in this implementation |
| `*u8`, `*T` | `uint8_t*`, `T*` | Read-only: the compiler refuses a write (`[E009]`) |
| `*var u8`, `*var T` | `uint8_t*`, `T*` | Writable |
| `mov *T` | `T*` | Owned pointer |
| `T[]` | `struct { T* data; size_t len; }` | Passed as two parameters, the length first; an `extern` may neither take nor return one, nor a function type with one (`[E131]`) |
| `T[:0]` | `struct { T* data; size_t len; }` | As `T[]`, but an `extern` may take one, and C receives `T*` |

---

## 11. Unsafe Code

While Lain prioritizes safety, low-level systems programming sometimes requires bypassing safety checks.

> [!TIP]
> `unsafe` does not help an array access: inside it as outside, `a[i]` needs a proof. An in-guard (§8.3.2) gives one. Code like `if idx in 0..arr.len { arr[idx] }` or `while i in 0..data.len decreasing data.len - i { data[i] }` is fully verified at compile time with zero runtime overhead.

### 11.1 Unsafe Blocks

Operations that bypass safety checks must be enclosed in an `unsafe` block:

```lain
// VERIFY: exit 0
func main() i32 {
    var x = 7
    unsafe {
        var ptr = &x as *var i32    // Address-of and the cast: OK inside unsafe
        val = *ptr                  // Pointer dereference: OK inside unsafe
        *ptr = 42                   // Write through pointer
        if val != 7 { return 1 }
    }
    if x != 42 { return 2 }         // the write landed
    return 0
}
```

Outside an `unsafe` block the dereference is refused:

```lain
func f(p *i32) i32 {
    return *p           // ERROR [E060]
}
```

```
[E060] Error Ln 2, Col 12: pointer dereference outside 'unsafe' block. Dereference it inside 'unsafe { }', or use a slice and an index (`a[i]`), whose bounds the compiler proves.
```

### 11.2 What `unsafe` waives, and what it does not

**`unsafe` allows the operations whose safety the compiler cannot check, and takes the programmer's
word for them.** Everything the compiler can check, it still checks inside the block. An index, an
arithmetic result, a narrowing and a divisor each have a safe spelling (an in-guard, `+%` `+|` `+?`,
`as%` `as|` `as?`, a guard), so none of them needs `unsafe`. (Specification, chapter 18.)

**Allowed only inside an `unsafe` block:**

| operation | code outside the block |
|:------|:-----|
| Pointer dereference, including a field read through a raw pointer | `[E060]` |
| Pointer/integer casts | `[E012]` |
| A cast that changes who owns a slice: `s as mov T[]`, `_ = mov s as T[]` | `[E012]` |
| Direct ADT field access | `[E125]` |
| The difference of two pointers, `q - p` | `[E060]` |

**Still fully active inside an `unsafe` block:**

| check | code |
|:------|:-----|
| Bounds verification | `[E085]` |
| Overflow, and a narrowing that may not fit, into a refined type too | `[E086]` |
| Division or remainder by zero | `[E015]` |
| Ownership and move semantics | `[E001]`–`[E003]` |
| Borrow checking | `[E004]` |
| Definite initialisation | `[E005]` |
| Pattern exhaustiveness | `[E014]` |
| Struct field invariants | `[E121]` |
| The effect row | `[E011]`, `[E130]` |
| Type checking | — |

> [!WARNING]
> **A raw pointer is believed.** `unsafe { *p }` reads whatever `p` points at, and nothing checks
> that it points at a live value of its type. A value written through it must respect the type it
> lands in: one outside a refinement, one that breaks a struct invariant, or a slice longer than its
> field's bound is undefined behaviour at the write itself, since the safe code that reads the place
> may assume the fact without proof (§11.3).

An array keeps its proof inside the block:

```lain
func pick(a i32[4], i usize) i32 {
    unsafe { return a[i] }      // ERROR [E085]: unsafe does not waive bounds
}
```

```
[E085] Error Ln 2, Col 21: index is not provably within bounds
```

An in-guard is the answer: `if i in 0..a.len { return a[i] }` needs no `unsafe` and costs nothing
at run time.

A double move is refused inside `unsafe` exactly as outside it:

```lain
type Resource { id i32 }

func consume(mov r Resource) {
}

func f() {
    var r Resource
    r.id = 1
    unsafe {
        consume(mov r)
        consume(mov r)      // ERROR [E002]
    }
}
```

```
[E002] Error Ln 11, Col 17: this value is moved twice
```

### 11.3 Raw Pointers

Raw pointers (`*int`, `*void`) bypass Lain's ownership system. **Dereferencing** a raw pointer is only allowed inside `unsafe` blocks.

```lain
func main() i32 {
    x int = 3
    p = &x

    unsafe {
        y = *p          // OK: the compiler does not check where p points
    }
    return 0
}
```

**A raw pointer may alias a `var` parameter.** A raw pointer can name storage that is also lent to a
call as a `var` argument, and a store through it inside the call is defined. The callee sees the
stored value when it next reads the parameter, so `kept` returns 6, not the 3 it stored itself, and
the C it is compiled to does not mark the parameter `restrict`. This does not hold for a pointer that a C
function kept from an earlier call and handed back (§10.2):

```lain
// VERIFY: exit 0
func kept(var n u32, q *var u32) u32 {
    n = 3
    six u32 = 6
    unsafe { *q = six }
    return n
}

func main() i32 {
    var y u32 = 0
    py = &y
    if kept(var y, py) != 6 { return 1 }
    return 0
}
```

**Two ways to use what a pointer points to.** Reading and writing `*p` always means what it says,
whatever else points at the same place. Lending it, `f(var *p)`, is a promise: until the call
returns, nothing else uses that place. The compiler cannot check the promise, so it is written inside
`unsafe`, and it passes the promise on to the C compiler.

```lain
// VERIFY: exit 0
func add_all(var s i32, a i32[]) {
    for x in a { s = s +% x }
}

func sum_into(p *var i32, a i32[]) {
    for x in a {
        unsafe { *p = *p +% x }   // *p is read and written
    }
}

func sum_fast(p *var i32, a i32[]) {
    unsafe { add_all(var *p, a) }   // promised: *p is not in a
}

func main() i32 {
    a i32[4] = [1, 2, 3, 4]
    var t i32 = 0
    sum_into(&t, a)
    sum_fast(&t, a)
    if t != 20 { return 1 }
    return 0
}
```

What the promise buys is that the C compiler may keep the sum in a register and write it once at the
end. In most code the two take the same time. In this loop `sum_fast` took 0.6 of the time of
`sum_into` (gcc -O3, 20,000 elements).

What it costs is that a false promise is undefined behaviour. Give both functions a pointer into the
array itself, `p = &a[8]` with sixteen ones in `a`, and `a[8]` should end as 25. `sum_into` gives 25
with every compiler. `sum_fast` gives 25 with gcc -O2 and 17 with clang -O2.

A slice used while its place is lent `var` breaks the same promise, and is undefined too.

**Moving a pointer.** `p + n` and `p - n` move it by `n` elements, and need no `unsafe`. `q - p`, the
number of elements between two pointers, is written inside `unsafe` (`[E060]` outside): it states that
both are in one object, a whole number of elements apart. A pointer may be moved to any element of the
array it points into, or to one past the last. Moving it further is undefined behaviour, even if nothing
is read there. A pointer to bytes, `(&s) as *u8`, may step over all the `@sizeof(S)` bytes of `s`, to copy or
hash them (a struct has to be `[ordered]` for that cast, §2.7). From `(&s.a[0]) as *u8` it may step over the
array `a`, and not over the rest of `s`. `&p.f` on a raw `p` is written inside `unsafe` as well (`[E060]`).

**Comparing two pointers.** `p == q` is true where both hold one address, whatever they were made from: one
past the end of an array may equal the start of the next. `<`, `<=`, `>` and `>=` give the order of the two
addresses. Inside `unsafe` these four state in addition that both pointers are in **one** object, one past its
end included, as `q - p` does: `while p < end` is then as fast as in C, and with pointers into two objects it
is undefined behaviour.

**An access through a raw pointer copies bytes.** `*p` through a `*T` reads the `@sizeof(T)` bytes
at the address, and `*p = v` writes them, whatever the memory held. The address need not be a
multiple of `@alignof(T)`, and bytes written as one type may be read as another, with no
strict-aliasing rule: the value is the one the bytes encode. `word_at` reads a `u32` at an odd
offset of a byte array:

```lain
func word_at(p *u8) u32 {
    unsafe { return *(p as *u32) }      // four bytes from p, wherever p points
}

func main() i32 {
    b u8[8] = [0, 7, 7, 7, 7, 0, 0, 0]
    var w u32 = 0
    unsafe { w = word_at(&b[1]) }       // offset 1: not a multiple of @alignof(u32)
    if w != 117901063 { return 1 }      // 0x07070707
    return 0
}
```

The C it is compiled to makes the read a copy, which C defines at any address and over memory of any
type (`#line` markers left out):

```c
  v1 = (uint32_t*)v0;
  { uint32_t lain_m; __builtin_memcpy(&lain_m, (const char *)v1, sizeof lain_m); v2 = lain_m; }
```

The bytes must still be a value of the type read: as a `bool` a byte other than 0 or 1, or as an
enum a value that is none of its variants, is undefined behaviour, as writing one is (below).

**A pointer from a shared borrow is read-only.** `&` of a place reached through a shared borrow (a
shared parameter, a field or element of one, an element of a shared slice) gives a pointer that may
only be read through. Casting it to `*var` and writing through it is undefined behaviour, inside the
call and after it returns: the caller lent the place shared, so it keeps what it knew about the
place across the call (Specification, chapter 18). Rust has the same rule for a pointer made from a
`&T`. Below, `g` has tested `s.v < 4`, so after `f(s)` it indexes `t` with no check, and the C it is
compiled to reads `t[9]`:

```lain
type S { v u32, w u32 }

func f(s S) {
    p = &s.v                      // a *u32
    nine u32 = 9
    unsafe {
        *(p as *var u32) = nine   // undefined: s is a shared borrow
    }
}

func g(var s S) i32 {
    t u8[4] = [10, 11, 12, 13]
    if s.v < 4 {
        f(s)                      // lent shared, so s.v is still below 4
        return t[s.v] as i32      // no bounds check; reads t[9]
    }
    return 99
}

func main() i32 {
    var s = S(1, 2)
    return g(var s)
}
```

A place the function owns, or holds as a `var` parameter, is not covered: inside `g`, the same
write through `&s.v` is defined, and the compiler then no longer takes `s.v < 4` as proven.

**A write must leave a value of the type that is read.** A store through a raw pointer may write
any bytes, and a later read of the place assumes them to be a value of its type. A `bool` is the
byte 0 or 1, so writing 2 into one, as `*(&v as *var u8) = 2` does, is undefined behaviour: the C
it is compiled to may then find both `v` and `!v` false. Writing into an enumeration a value that
is none of its variants is undefined in the same way.

So is a store that leaves a refined place outside its refinement, two related fields
(`len u32 <= cap`) out of their relation, or a slice field (`src u8[<= 4096]`) longer than its bound.
It is undefined at the store itself, even if nothing reads the place afterwards or a later store puts
a good value there (Specification, chapter 18).

If the pointer's own type states the fact, the store must be proved instead, in `unsafe` too. The
address of a field keeps the field's refinement, and a cast takes it away:

```lain
type D { v i32 >= 0 and <= 3 }

func main() i32 {
    var d = D(1)
    h i32 = 100
    unsafe {
        p = &d.v                  // its type has the refinement
        *p = h                    // ERROR [E086]
        q = &d.v as *var i32      // a plain pointer
        *q = h                    // undefined, and not refused
    }
    return 0
}
```

A relation between two fields is no part of a field's address. With `p` a pointer to the struct,
`p.len = x` must be proved (`[E121]`), while a store through `q = &p.len` is believed.

**A call through a function pointer needs the function's own type.** A cast from one
function-pointer type to another is `[E012]`, or `[E122]` when only the `var` or the `mov` of a
parameter or of the result differs. Inside `unsafe` a function pointer can be cast to `*void` and
from there to any function-pointer type. Calling a function through a pointer whose parameters,
result or modes differ from its own is undefined behaviour. Below, `f` takes an `f32` and is
called with the integer 42; the C it is compiled to returns 2, since `f` reads its argument from a
register the call never set:

```lain
func f(x f32) i32 {
    if x > 1.0 { return 1 }
    return 2
}

func main() i32 {
    h *func(f32) i32 = f
    var r i32 = 0
    unsafe {
        g = (h as *void) as *func(i32) i32
        r = g(42)       // undefined: f reads a float it was never given
    }
    return r
}
```

**A field through a pointer.** Which form to write depends on how you hold the struct.

Held by **borrow** — a parameter `s S`, or `var s S` to modify it — `s.v` is the form. It is safe and
checked, and needs no `unsafe`:

```lain
// VERIFY: exit 0
type S { v i32 }

func get(s S) i32 {
    return s.v
}

func main() i32 {
    var x S
    x.v = 7
    if get(x) != 7 { return 1 }
    return 0
}
```

Through a **raw pointer**, a field access is a dereference — `p.v` reads through `p` even though no `*`
is written — so it needs `unsafe`. `(*p).v` is the same access spelled out:

```lain
// VERIFY: exit 0
type S { v i32 }

func main() i32 {
    var s S
    s.v = 7
    p = &s
    var a = 0
    var b = 0
    unsafe {
        a = p.v           // a dereference: reads through p
        b = (*p).v        // the same thing, spelled out
    }
    if a != 7 { return 1 }
    if b != 7 { return 2 }
    return 0
}
```

Outside `unsafe`, the field read is refused. It used not to be — a read through a null raw pointer
compiled in safe code and crashed at run time — which is why the message names both ways out:

```lain
type S { v i32 }

func value(p *S) i32 {
    return p.v            // ERROR [E060]
}

func main() i32 { return 0 }
```

```
[E060] Error Ln 4, Col 12: reading a field through a raw pointer outside 'unsafe': `.` dereferences it. Read it inside 'unsafe { }', or take the struct as a borrow (`func f(s S)` or `func f(var s S)`), which the compiler checks.
```

Note that `*p.v` is **not** `(*p).v`: unary `*` binds more loosely than `.`, so it means `*(p.v)` — a
dereference of the field — and is refused unless `v` is itself a pointer.

**Volatile access.** A C compiler may merge, move or drop a read or write through a raw pointer,
since to it that is plain memory. A device register is not: a status register changes between two
reads, and two writes to a control register are two commands. Through a `*volatile T` (read-only)
or `*volatile var T` (writable), every read and every write, of a field or an element too, is one
access, kept and in program order:

```lain
type Regs { status u32, ctrl u32 }

func wait_ready(status *volatile u32) effects io, diverge {
    unsafe {
        while (*status & 1) == 0 {      // reads the register on every trip
        }
    }
}

func kick(r *volatile var Regs) effects io {
    unsafe {
        r.ctrl = 1                      // two writes, both made
        r.ctrl = 0
    }
}

func main() i32 {
    return 0
}
```

A volatile access is `io`: a device sees it, so a function that makes one says so. To every proof,
each read is a value nothing predicts (two reads of one register are two values) and each write is
one no later read can count on; this is why `wait_ready` declares `diverge`, since no proof can
see the device set the bit. The rules, each `[E012]`:

- Each access reads or writes one scalar: an integer, a bool, a float, a pointer or an enum without
  payloads. A whole struct through the pointer is several accesses in an order C does not fix, so
  read or write its fields one at a time.
- A `*volatile` pointer does not become a plain one implicitly (a plain one may become volatile,
  and `unsafe` may cast the qualifier away). `&r.ctrl` is a `*volatile var u32`.
- No `var` reference to a volatile place: whoever holds the reference would read and write it as
  plain memory. Pass the pointer.
- No `@load` or `@store` vector access through a volatile pointer.

```lain
type Regs { status u32, ctrl u32 }

func copy_out(r *volatile Regs) u32 effects io {
    unsafe {
        var x = *r          // ERROR [E012]: a whole struct, read through the pointer
        return x.status
    }
}
```

A volatile access is not a byte copy. It is one access of the pointee's type, since a register
answers to its own width, and the compiler emits it as one, through a helper such as

```c
static inline uint32_t lain_rt_vload_u32(uint32_t* p) { typedef uint32_t lain_vt; return *(const volatile lain_vt *)p; }
```

So its address must be a multiple of the pointee's alignment, `@alignof(u32)` for a
`*volatile u32`: a misaligned volatile access is undefined behaviour.

The interpreter (`--interpret`) has no device, so it stops at a volatile access as NOT MODELLED.
Volatile is not for sharing data with an interrupt handler or another thread: that needs atomic
access or a critical section, and Lain has no concurrency model yet.

### 11.4 The Address-Of Operator (`&`)

The unary address-of operator `&` creates a raw pointer to a local variable, and taking an address is
**permitted in safe code**: making a pointer is harmless. What needs `unsafe` is reading or writing
*through* it, which is the danger — the same split as Rust's.

```lain
// VERIFY: exit 0
func main() i32 {
    var x = 42
    var p = &x          // safe: p is of type *int
    unsafe {
        *p = 100        // writing through it needs unsafe
    }
    if x != 100 { return 1 }
    return 0
}
```

`&` binds more loosely than a postfix operator, so `&s.v` is `&(s.v)`: a pointer to the field.

An address is a raw pointer, and a raw pointer never becomes an owned one (`mov *T`), since whatever
consumes an owned pointer frees it. `mem_free(&x)`, `Box(&x)` for a `mov` field, and
`mem_free(mov p)` for a `*u8` parameter `p` are each `[E012]`, inside `unsafe` too. An owned pointer
comes from a function that returns `mov *T`, perhaps with `| none` (`mem_alloc`, `fopen`). A cast hands it on where the place
that takes it says `mov`: `libc_free(mov p as *void)`, or `return mov p as *u8` in a function that
returns `mov *u8`. To adopt a raw pointer, say so: `p as mov *T`, a pointer cast and so
written inside `unsafe`, states that `p` owns its block.

Nor does an owned pointer become a raw one by itself. `p *u8 = mem_alloc(8)`, a `*u8` field given an
owned pointer, and `count(mem_alloc(8))` for a `*u8` parameter are each `[E012]`: the block would be
released by nobody. Declare what takes it `mov`, or leave out the type (`p = mem_alloc(8)` owns the
block); a call borrows an owned pointer that has a name.

A cast does not change that, inside `unsafe` either. The type written here says that `p` owes nothing,
and the block would leak:

```lain
extern func libc_malloc(n usize) mov *void effects io, alloc

func main() i32 effects io, alloc {
    unsafe {
        p = libc_malloc(4) as *var u8     // ERROR [E012]
        *p = 65
    }
    return 0
}
```

```
[E012] Error Ln 5, Col 13: cannot convert a `mov` value to a plain one: nobody would release what it owns. Declare what takes it `mov`, or release it; `as mov *var u8` keeps the duty; inside `unsafe`, `_ = mov x as *var u8` lets it go.
```

`p = libc_malloc(4) as mov *var u8` makes `p` the owner. A cast that is lent or read through takes
nothing: `look(p as *u8)`, and `(p as *var Block).bytes[0]`. A parameter of type `*u8 | none` is not lent an
owned pointer (`[E012]`): declare it `*u8`, and test before the call. To let go of a value on purpose, because
somebody else releases it, write `_ = mov p as *u8` inside `unsafe`. No other statement ends a duty without
a release.

An owned number is not lent `var`. `func reset(var k i32) { k = 0 }` takes a plain number, and what
it stores would replace the resource: with `reset(var h)` allowed, `close(mov h)` would close
descriptor 0, and nobody would close the one that was opened. Lend the struct that holds it: its
type says what the field owns, so the function has to release what is there before it stores anything.

```lain
extern func open_log() mov i32 effects io
extern func close(fd mov i32) i32 effects io

type Log { mov fd i32, lines i32 }

func reset(var k i32) { k = 0 }

func reopen(var log Log) effects io {
    _ = close(mov log.fd)
    log.fd = open_log()          // an owned value again, before returning
}

func main() i32 effects io {
    var log = Log(open_log(), 0)
    reopen(var log)
    reset(var log.lines)         // a plain field
    reset(var log.fd)            // ERROR [E012]
    return close(mov log.fd)
}
```

### 11.5 Nesting Rules

Unsafe blocks can be nested and combined with control flow:

```lain
// VERIFY: exit 0
func main() i32 {
    var x = 7
    p = &x
    unsafe {
        unsafe {
            val = *p            // OK: nested unsafe
            if val != 7 { return 1 }
        }
        val2 = *p               // OK: still inside outer unsafe
        if val2 != 7 { return 2 }
    }
    return 0
}
```

### 11.6 Null Pointers & C Interop

Lain does not have a native `null` concept for its safe reference types. However, pointers returned by `extern` functions (like `*void` from `malloc` or `*FILE` from `fopen`) can natively be null. A function whose pointer may be null is declared to return `*T | none`: `none` is the null pointer, at no cost, and the pointer is reached only through the test for it. The literal `0` is not a pointer, inside `unsafe` too:

```lain
func is_null(p *i32) bool { return p == 0 }     // ERROR [E012]

func main() i32 { return 0 }
```

Nothing checks a plain `*T` from C, and one that is null is still a `*T`.

With `mov *T | none` nothing is owed on the `none` arm, where there is nothing to release:

```lain
extern type FILE
extern func fopen(path *u8, mode *u8) mov *FILE | none effects io, alloc
extern func fclose(f mov *FILE) i32 effects io

func exists(path u8[:0]) bool effects io, alloc {
    mov f *FILE | none = fopen(path.data, "rb")
    case f {
        none: return false
        else: fclose(mov f)
    }
    return true
}

func main() i32 effects io, alloc {
    if exists("no/such/file") { return 1 }
    return 0
}
```

---

## 12. Safety Guarantees

Lain rules out these classes of bugs at compile time, without run-time checks, within the scope stated under [Scope of the Guarantees](#scope-of-the-guarantees).

| Safety Concern | Guarantee | Mechanism |
|:---------------|:----------|:----------|
| **Buffer Overflows** | Impossible | Static verification (§8.6) proves every array access at compile time. No runtime bounds checks needed. |
| **Use-After-Free** | Impossible | Linear Types (`mov`) ensure resources are consumed exactly once. Accessing a moved variable is a compile error. |
| **Double Free** | Impossible | Ownership is linear; a resource must be consumed exactly once, preventing double destruction. |
| **Data Races** | Not applicable | Lain has no threads before 1.0. Memory shared with an interrupt handler or with C code is reached through `unsafe` pointers and is not checked. Within one thread, the borrow checker's exclusive-mutability rule still rules out aliasing bugs. Interrupt-aware concurrency (M2) is roadmapped. |
| **Null Dereference** | Prevented | References are valid by construction. Raw pointer dereference requires `unsafe`. |
| **Memory Leaks** | Prevented | Linear variables (`mov`) must be consumed. Forgetting to use or destroy a resource is a compile error. |
| **Division by Zero** | Prevented | Every divisor must be proven non-zero (`[E015]`); a refinement such as `b int != 0` is how a caller supplies the proof. |
| **Integer Overflow** | Prevented | An operation that may overflow is `[E086]` unless proven not to; wrapping and saturation are written when meant (`+%`, `+|`, §17). |

---

## 12.1 Error Codes

Compiler errors are prefixed with error codes for easy reference:

This is a convenience index. **Annex B of the specification is the authority** on what a code means,
and it is reconciled against the compiler's own strings by a gate.

| Code | Category | Triggering Condition |
|:-----|:---------|:---------------------|
| `[E001]` | Use after move | Reading or passing a value whose linear state is consumed |
| `[E002]` | Consumed twice | A second `mov` of an already-consumed value — including consuming a value from inside a loop it was declared outside of |
| `[E003]` | Unconsumed linear value | A linear value goes out of scope without being consumed |
| `[E004]` | Borrow conflict | A mutable borrow conflicts with an existing borrow, or memory is changed while a slice of it, or an address into it, is still used |
| `[E005]` | Use of an uninitialised value | A read on a path that did not write it (definite initialisation) |
| `[E007]` | Implicit move | A linear value transferred to a `mov` parameter without writing `mov` |
| `[E008]` | Move of a borrowed value | Borrowing and moving the same value in one call, `f(x, mov x)`; a move while a held borrow is live is `[E004]` |
| `[E009]` | Illegal mutation | Assigning to an immutable binding, or mutating through a raw pointer in safe code |
| `[E010]` | Dangling reference | A reference that would outlive the value it borrows (`return var` of a local) |
| `[E011]` | Unacknowledged effect | the body has an effect the row does not name, and no row was written; also an unbounded `while` or a recursion with no measure |
| `[E012]` | Type or constraint violation | Type mismatch, or an operand pair with no common type |
| `[E013]` | Redeclaration or shadowing | Re-declaring a name already in scope (§3.6) |
| `[E014]` | Exhaustiveness | Non-exhaustive case: missing variant or `else` |
| `[E015]` | Not provably non-zero | A divisor whose range includes 0 — not only a literal `0` |
| `[E016]` | Inconsistent linear use | Consumed on some paths and not others |
| `[E082]` | Termination measure | A supplied `decreasing` measure is not proven well-founded (an *absent* one is `[E011]`) |
| `[E085]` | Bounds | An index not provably within bounds |
| `[E086]` | Overflow or narrowing | A result, or a narrowing, not proven to fit |
| `[E106]` | Undeclared identifier | Using a name nothing in scope declares |
| `[W001]` | Never read (warning) | A local that nothing reads (§3.5); a name beginning with `_` is exempt |
| `[W002]` | Never changes (warning) | A `var` with a value that nothing changes (§3.2) |

Every diagnostic gives the code, the line and column, the message, the file position, and a
source excerpt with a caret under the construct. The column is where the construct starts, and
an operation is reported at its own expression.

```
[E004] Error Ln 10, Col 5: conflicting borrows of the same value
  --> e4.ln:10:5
    |
 10 |     d.v = 99
    |     ^
```

The excerpt is uniform across front-end and analysis errors. Until 2026-10-02 the analyses
printed only the code, the message and the position, so a bounds or overflow error pointed at a
line you then had to go and look up.

---

## 13. Compilation Pipeline

### 13.1 Lain -> C Code Generation

```
 .ln source -> [Lain Compiler] -> out.c -> [C Compiler] -> executable
```

All safety checks occur during compilation. The generated C contains no check the program did not write: the only run-time tests are the ones it asks for (`+?`, `as?` with `else`, `panic`).

The generated C is C99 with GNU extensions (`__attribute__`, `__builtin_` functions, `__int128`, vector types) and C11's `_Static_assert` and `_Alignof`, which gcc and clang accept.

### 13.2 Building the Compiler

The Lain compiler is written in C99, as one translation unit. From the repository root:

```bash
make
# or, by hand:
gcc -std=c99 -O2 -o lain src/frontends/lain/main.c -I src
```

### 13.3 Compiling Programs

```bash
# Step 1: Lain -> C
./lain my_program.ln -o out.c

# Step 2: C -> Executable
gcc out.c -o my_program -Dlibc_printf=printf -Dlibc_puts=puts -fno-strict-aliasing -w
```

`-fno-strict-aliasing` is belt and braces. A read or write through a raw pointer, which `unsafe` may cast to any pointee type (§11.3), is emitted as a copy of its bytes, which C defines whatever type the memory holds, so the emitted C reads the same at every optimisation level without the flag. The flag covers C edited by hand, and a pun through a `*volatile` pointer, which stays one typed access.

### 13.4 C Compilation Flags

When compiling the generated `out.c`:

| Flag | Purpose |
|:-----|:--------|
| `-Dlibc_printf=printf` | Maps Lain's `libc_printf` to C's `printf` |
| `-Dlibc_puts=puts` | Maps Lain's `libc_puts` to C's `puts` |
| `-fno-strict-aliasing` | Belt and braces for C edited by hand (§13.3) |
| `-w` | Suppress C compiler warnings from generated code |

Do not use `-Ofast`: it changes the results of floating-point operations, and it lets gcc write to
memory at a moment the program does not.

> [!IMPORTANT]
> The `libc_` prefix convention exists to avoid name collisions between Lain's extern declarations and C's standard library during compilation. Without these flags, the linker will report undefined symbol errors.

### 13.5 Test Framework

Tests live under `tests/`, one directory per topic (`ownership/`, `borrow/`, `vra/`, `types/`,
`match/`, `effects/`, …), and `scripts/gates/run_tests.sh` runs them, four at a time
(`LAIN_GATE_JOBS` sets how many). A test's file name says what it must do:

- **`*_fail.ln`** must be **refused**. A `// EXPECT: [E010]` line requires that code in the output,
  a `// EXPECT-TEXT: …` line requires that text, and the first error must say where it is.
- **`*_pass.ln`** must **compile**, and gcc must accept the C it emits. A `// EXPECT-WARNING: …`
  line requires that warning, and then no other may be printed; several are required in the order
  they are written, which is the order of their lines, since warnings print in source order.
  `// EXPECT-NO-WARNING` requires none. A test with neither is not checked for warnings.
- **Any other `.ln`** must compile.

Beside a test that is not `_fail`, two more files may say what its program does:

- a **`.expected`** file holds the program's output: the program is built and run, for at most 30
  seconds, and what it prints must match;
- a **`.grep`** file lists lines the emitted C must contain (blank lines and `//` lines are
  skipped).

A `.expected` or `.grep` with no `.ln` beside it fails the suite, since nothing would run it. A
**`.sh`** file under `tests/` is run as a script, and passes when it exits 0.

```bash
# The whole suite
make test

# Only these tests, in this order (a path is read from the directory you run it in;
# a missing file, or one outside the repository, exits 2)
bash scripts/gates/run_tests.sh tests/borrow/ref_binding_linear_read_pass.ln tests/borrow/escape_call_field_read_fail.ln
```

The programs in `tests/trust/` are compiled here like any other test, and run by
`scripts/gates/run_trust.sh`, built with AddressSanitizer and UndefinedBehaviorSanitizer and given
adversarial inputs: a sanitizer report there means the compiler accepted a program it should have
refused.

---

## 14. Error Model

Lain has no exceptions, no stack unwinding and no `catch`. A function that can fail says so in its
return type, and the caller cannot reach the result without deciding what happens on failure. The
one construct for this is the **union type**, `T | markers`, and three operators work on it:
`case` and `if` to test it, `else` to handle it, and `try` to pass it on.

### 14.1 Union Types: a Value or a Marker

`T | M1 | M2` holds either a value of `T` or one of the **markers** `M1`, `M2`. A marker is just a
name. Writing it in a union type declares it, and nothing else is needed:

```lain
// VERIFY: exit 0
func find(p *u8, ok bool) *u8 | NotFound {
    if ok { return p }            // a *u8 converts to the union
    return NotFound               // the marker
}

func main() i32 {
    r *u8 | NotFound = find("x", false)
    var got = 9
    case r {
        NotFound: got = 0
        else: got = 1
    }
    if got != 0 { return 1 }
    return 0
}
```

Absence is the same construct: `*u8 | none` is a pointer or nothing, and `none` is an ordinary
marker. A marker can also carry data, `T | ParseErr(line i32)`, written `ParseErr(42)` and taken
apart in a `case` arm as `ParseErr(line)`.

A local that holds a union must have its type written out: `r = find("x", false)` is
`[E012]`.

### 14.2 Testing a Union

A union is not a value of its value type, since it may hold a marker. Using it as one before a
test has ruled the markers out is `[E063]`:

```lain
func first(x *u8 | none) *u8 {
    return x                      // ERROR [E063]: x may be none
}
```

Two tests rule the markers out. `if x` is true exactly when `x` holds a value, and inside that
branch `x` *is* the value, up to a statement that may write `x` (an assignment to it, or a
`var x` or `&x`): from there on it is the union again.

```lain
// VERIFY: exit 0
func pick(x *u8 | none, d *u8) *u8 {
    if x { return x }             // here x holds a value
    return d
}

func main() i32 {
    var d u8[:0] = "d"
    a *u8 | none = none
    if pick(a, d.data) != d.data { return 1 }   // none: the default
    return 0
}
```

A `case` lists the markers. The value is matched by `else:`, which is therefore required, and
a payload marker's fields are bound by name:

```lain
// VERIFY: exit 0
func parse(x i32, bad bool) i32 | ParseErr(line i32) {
    if bad { return ParseErr(42) }
    return x
}

func main() i32 {
    r i32 | ParseErr(line i32) = parse(7, true)
    var line_seen i32 = 0
    case r {
        ParseErr(line): line_seen = line
        else: line_seen = -1
    }
    if line_seen != 42 { return 1 }
    return 0
}
```

### 14.3 Handling a Failure: `else`

`u else h` is the value of `u` when it holds one, and otherwise decided by `h`:

| Form | On a marker |
|:-----|:------------|
| `u else f` | the result is `f`, which must have the value type |
| `u else return v` | the function returns `v`: its `defer`s run, and `v` must satisfy the result type, as for any `return` |
| `u else return` | the same in a function with no result; in one that has a result it is `[E012]`, as a bare `return` is |
| `u else panic("why")` | the program aborts; the function's row must include `raises` |

```lain
// VERIFY: exit 0
type Small = u8 < 200

func get(ok bool) Small | NotFound {
    if ok {
        v Small = 7
        return v
    }
    return NotFound
}

func or_zero(ok bool) Small {
    return get(ok) else 0                  // a fallback
}

func or_leave(ok bool) Small | Failed {
    v = get(ok) else return Failed         // NotFound leaves as Failed
    return v
}

func set(var n i32, ok bool) {
    v = get(ok) else return                // no result: n stays as it was
    n = v
}

func main() i32 {
    if or_zero(true) != 7 { return 1 }
    if or_zero(false) != 0 { return 2 }
    a Small | Failed = or_leave(false)
    var got = 9
    case a {
        Failed: got = 0
        else: got = 3
    }
    if got != 0 { return 3 }
    var n i32 = 1
    set(var n, false)
    if n != 1 { return 4 }
    set(var n, true)
    if n != 7 { return 5 }
    return 0
}
```

`else` binds more loosely than any other operator: `a + b else c` is `(a + b) else c`. On a value
that is neither a union nor the result of a checked operator (§14.5) it is `[E066]`.

### 14.4 Passing a Failure On: `try`

`try u` is the value of `u`, and on a marker the enclosing function returns that marker, with its
data and after running its `defer`s. The function's return type must list every marker `u` can
hold, and may list more:

```lain
// VERIFY: exit 0
func open_it(p *u8, ok bool) *u8 | NotFound {
    if ok { return p }
    return NotFound
}

func check(p *u8, ok bool) *u8 | Denied {
    if ok { return p }
    return Denied
}

func load(p *u8, a bool, b bool) *u8 | NotFound | Denied {
    f = try open_it(p, a)      // on NotFound, load returns NotFound
    g = try check(f, b)        // on Denied, load returns Denied
    return g
}

func main() i32 {
    r *u8 | NotFound | Denied = load("x", true, false)
    var got = 9
    case r {
        NotFound: got = 1
        Denied: got = 0
        else: got = 2
    }
    if got != 0 { return 1 }
    return 0
}
```

A marker the return type does not list is `[E065]`, and the message names it. A function with no
result has no type to list one, so `try` is `[E065]` there:

```lain
func open_it(p *u8, ok bool) *u8 | NotFound | Denied {
    if ok { return p }
    return Denied
}

func read_cfg(p *u8) *u8 | NotFound {
    f = try open_it(p, true)      // ERROR [E065]: Denied is not a marker of *u8 | NotFound
    return f
}
```

A `try` or an `else return` inside a `defer` is `[E138]`: it would leave the deferred statement
the way a `return` does.

### 14.5 Checked Operators

`a +? b`, `a -? b`, `a *? b` and `x as? T` compute what `+`, `-`, `*` and `as` compute, but on
overflow, or on a value `T` cannot hold, they fail instead. The failure must be handled on the
spot with `else`, and no union is ever stored (§17):

```lain
// VERIFY: exit 0
func main() i32 effects raises {
    a i32 = 2000000000
    s = a +? a else 0                  // overflows: the fallback
    if s != 0 { return 1 }
    big i32 = 300
    n = big as? u8 else 255            // 300 does not fit a u8
    if n != 255 { return 2 }
    k i32 = 7
    p = k *? k else panic("overflow")  // fits: 49
    if p != 49 { return 3 }
    return 0
}
```

A checked operator with no `else` is `[E067]`.

### 14.6 What a Union Costs

Nothing, when its markers carry no data. The union occupies exactly its value type's storage,
and each marker sits in a bit pattern the value type cannot hold: the zero page of a pointer, the
values a refinement excludes, the patterns of a `bool` other than 0 and 1. `*u8 | NotFound |
Denied` is one pointer, and with `type Small = u8 < 200`, `Small | NotFound | Denied` is one byte:

```lain
// VERIFY: exit 0
type Small = u8 < 200

func main() i32 {
    if @sizeof(Small | NotFound | Denied) != 1 { return 1 }
    if @sizeof(*u8 | NotFound | Denied) != 8 { return 2 }
    return 0
}
```

A value type with no spare patterns cannot hold a marker for free. Lain then refuses the union
rather than add a hidden tag: `i32 | none` is `[E064]`, and a refined alias makes the room. A
union whose markers carry data may need a tag, and the compiler says so with `[W120]`.

### 14.7 `Option` and `Result`

`Option(T)` and `Result(T, E)` are ordinary generic ADTs from the standard library (`Some`/`None`
and `Ok`/`Err`), for code that wants a named sum. A `case` on one is exhaustive by the rules of
§6.6, with no special syntax:

```lain
// VERIFY: exit 0
import std.result.{Result}

type FileResult = Result(i32, i32)

func handle(r FileResult) i32 {
    return case r {
        Ok(v):     v
        Err(code): code
    }
}

func main() i32 {
    var good = FileResult.Ok(7)
    if handle(good) != 7 { return 1 }
    return 0
}
```

---

## 15. Memory Model

### 15.1 Stack Allocation

All local variables, structs, and arrays in Lain are **stack-allocated** by default. There is no implicit heap allocation.

```lain
type Point { x i32, y i32 }

func main() i32 {
    x int = 42               // Stack-allocated integer
    var arr int[100]         // Stack-allocated array of 100 ints
    var p Point              // Stack-allocated struct
    return 0
}
```

### 15.2 Heap Allocation

Heap allocation is performed through C interop, using `malloc` and `free`:

```lain
extern func malloc(size usize) mov *void effects io, alloc
extern func free(ptr mov *void) effects io

func main() int effects io, alloc {
    ptr = malloc(1024)        // Heap allocation
    // ... use ptr ...
    free(mov ptr)             // Explicit deallocation
    return 0
}
```

Lain's ownership system tracks heap-allocated resources through `mov` annotations, preventing leaks and double-frees.

### 15.3 No Garbage Collector

Lain never performs automatic memory management. All resource lifetimes are statically determined at compile time via the ownership system:
- Resources are freed at known, predictable points.
- No GC pauses, no reference counting, no tracing.
- No runtime allocator needed beyond what the programmer explicitly uses.

---

## 16. Initialization & Zero Values

### 16.1 Explicit Initialization

A variable may be declared **without an initialiser**. There is no `undefined` to assign — see
§3.2 — and nothing is zeroed on your behalf; instead the compiler's **definite initialisation
analysis** requires a write on every path that reaches a read:

```lain
// VERIFY: exit 0
func pick(c bool) i32 {
    var y i32              // no initialiser: not yet readable
    if c {
        y = 1
    } else {
        y = 2
    }
    return y               // every path assigned y, so this read is allowed
}

func main() i32 {
    if pick(true) != 1 { return 2 }
    return 0
}
```

Leave one path unassigned and the read is refused — the analysis is flow-sensitive, so it is the
missing path that is the error, not the declaration:

```lain
func pick(c bool) i32 {
    var y i32
    if c { y = 1 }
    return y              // ERROR [E005]
}
```

```
[E005] Error Ln 4, Col 12: read of an uninitialised value
```

### 16.2 Struct Initialization

A struct is built either all at once with its constructor, or declared without an initialiser and
filled field by field. There is no placeholder for a single uninitialised field:

```lain
// VERIFY: exit 0
type Point { x int, y int }

func main() i32 {
    p = Point(10, 20)      // all fields at once
    var q Point            // no initialiser
    q.x = 10               // ...filled field by field
    q.y = 20
    if (p.x + q.y) as i32 != 30 { return 1 }
    return 0
}
```

### 16.3 Arrays, and Paths at Any Depth

The analysis follows every path a program writes: a field, an element at a constant index, and
any nesting of the two (`a[0].x`, `p.arr[3]`, `p.b.c.x`). A write initialises exactly the part it
names, and a read needs every part it reaches written. An element written at a computed index
could be any element, so it initialises none of them on its own. An array counts as wholly
written by a whole value, by a comprehension, or by a loop `for k in 0..N` over the array's full
length that stores `a[k]` as a top-level statement of its body and does not `break` or
`continue`:

```lain
// VERIFY: exit 0
func main() i32 {
    var cum u32[256]
    var run u32 = 0
    for k in 0..256 {
        run = run +% 1
        cum[k] = run       // every element, on every trip
    }
    if cum[255] != 256 { return 1 }
    return 0
}
```

The same loop written with `while`, from `var k = 0` to the length by ones, counts too, and one loop
may fill several arrays.

An array of more than 256 scalar parts, or whose length is known only at run time (`var a u8[n]`),
is tracked as one value, so only those ways initialise all of it. A write to a single element counts
for that element alone.

An element just written may be read back, in any array and at any index: after `a[k] = v`, `a[k]` is
written as long as `k` has not changed and the array is still the same one.

A prefix can be counted instead. When every change of a local `n` is `n = 0`, a decrease, or `n + 1`
after a write of `a[n]`, the slice `a[0..n]` is written, whatever `n` is:

```lain
// VERIFY: exit 0
func sum(s u8[]) i32 {
    var t i32 = 0
    for i in 0..s.len { t = t +% s[i] as i32 }
    return t
}

func main() i32 {
    var digits u8[8]
    var n usize = 0
    for i in 0..20 {
        if i % 5 == 1 and n < 8 {
            digits[n] = 7
            n = n + 1
        }
    }
    if sum(digits[0..n]) != 28 { return 1 }    // four were written
    return 0
}
```

Only the slice is: a single element `a[i]` for an `i` below `n` is not yet counted.

### 16.4 Using a Place Before It Is Written

Every use of a place as a value reads all of it: an operand, an argument, a constructor's field, a
payload, `==`, a returned value. So does naming it for later, with a slice kept in a variable
(`s = a[0..4]`) or a reference (`var r = var x`). Each is `[E005]` when nothing of the place is
written yet, and `[E019]` when only a part is.

Lending a place `var` is the way to have it filled. The compiler looks at what the callee does with
the parameter, through the calls it makes: the call is legal when no path reads a part that is not
written yet, and what the callee writes on every path to its return is written after the call.

```lain
// VERIFY: exit 0
func split(n i32, var tens i32, var ones i32) {
    tens = n / 10
    ones = n % 10
}

func fill(var s u8[]) {
    for i in 0..s.len { s[i] = 1 }
}

func main() i32 {
    var t i32
    var o i32
    split(42, var t, var o)        // neither is written yet: split writes both
    if t != 4 or o != 2 { return 1 }
    var buf u8[16]
    fill(var buf[0..16])
    if buf[15] != 1 { return 2 }
    return 0
}
```

A callee that reads first is named at the call, with the line that reads:

```lain
func bump(var x i32) {
    x = x +% 1
}

func main() i32 {
    var n i32
    bump(var n)           // ERROR [E005]
    return n
}
```

```
[E005] Error Ln 7, Col 5: 'n' is not written yet, and 'bump' reads it before writing it (Ln 2): write it before the call
```

Two callees cannot be looked into. A call through a function value counts as reading its argument. An
`extern` is `[E005]` too, unless the call is inside `unsafe`: there it states that the C function writes
the place before reading it, and the place counts as written.

The address of a place says nothing of who will write through it, so `&x` of an unwritten place is
`[E005]` outside `unsafe`, wherever it appears. Inside, it is allowed, and `&x` given DIRECTLY to a
`*var T` parameter, or to a variadic one, states that the function writes exactly that place: `&buf[0]`
states it of one element, `&buf as *var u8` of the whole array. A pointer kept in a variable first states
nothing.

```lain
extern func c_read(fd i32, p *var u8, n usize) i32 effects io

func first(fd i32) i32 effects io {
    var buf u8[64]
    unsafe { c_read(fd, &buf as *var u8, 64) }    // states that c_read writes all of buf
    return buf[0] as i32
}
```

`lain --trust-report` lists each of these statements (`'buf' is written by c_read`).

---

## 17. Arithmetic Overflow

**Integer overflow is a compile-time error, not a runtime behaviour.** `+`, `-` and `*` on
integers are checked: if the compiler cannot prove the result stays in range, the program is
rejected with `[E086]`. There is no wrapping to fall back on unless you ask for it.

### 17.1 The policies, and where the obligation falls

| Operator | Behaviour on overflow |
|:---------|:----------------------|
| `+` `-` `*` | **Rejected at compile time** unless provably in range |
| `+%` `-%` `*%` | Modular (two's complement wrapping) — you have asked for it |
| `+\|` `-\|` `*\|` | Saturating — clamps to the type's range |
| `+?` `-?` `*?` | Checked, handled inline by `else` (a fallback value, or `else panic(...)`) |
| `as?` | Checked narrowing cast, handled the same way |
| inside `unsafe { }` | The same as outside: `unsafe` waives no arithmetic obligation |
| **Floating-point** (`f32`, `f64`) | IEEE 754: overflow to ±infinity, underflow to 0 or denormal. Only `+` `-` `*` `/`: the other forms take integers (`[E012]`) |

`+` **widens**: `a + b` on two `i32` has an intermediate type wide enough to hold any result,
so the addition itself never overflows. The obligation is on the **narrowing** — storing that
result back into an `i32`, or returning it as one:

```lain
func widened(a i32, b i32) i64 { return a + b }   // OK: i64 holds every i32 + i32
```

```lain
func narrowed(a i32, b i32) i32 {
    var s i32 = a + b     // ERROR [E086]: the sum may not fit an i32
    return s
}
```

```
[E086] Error Ln 2, Col 5: arithmetic is not provably free of overflow
   |
 2 |     var s i32 = a + b     // ERROR [E086]: the sum may not fit an i32
   |     ^
       this overflows for narrowed(2147483647, 2147483647)
```

The last line is an input the compiler found by running the function: on it, this addition does
not fit. A line like it is printed only when such a run fails the check at this place, on an input
the parameters' types admit, their refinements included; an integer or bool argument is shown by
value, a struct (passed or pointed to) by its fields that are not 0 (`m zeroed` when none is), a
slice by its elements. `[E085]` and `[E015]` get the same line (`this index is out of bounds for
...`, `this divides by 0 for ...`). Without one, the error means only that no proof was found.

A comparison computes its operands exactly, up to 128 bits. `off + n <= a.len` on two `usize`
compares the true sum, `w * h <= cap` on two `u64` the true product, and `x - 1 < y` at `x = 0`
compares -1, where C's wrapping arithmetic would say true for a sum or a product that wrapped. So
a guard is never itself the overflow:

```lain
// VERIFY: exit 0
func last(a u8[], off usize, n usize >= 1) u8 {
    if off + n > a.len { return 0 }     // exact: at off = usize max it is true
    return a[off + n - 1]
}

func main() i32 {
    b u8[4] = [10, 20, 30, 40]
    if last(b, 18446744073709551615, 1) != 0 { return 1 }
    if last(b, 1, 2) != 30 { return 2 }
    return 0
}
```

Outside a comparison the rule above stands: `(lo + hi) / 2` owes that the sum fits a `usize`, and
`a[off + n - 1]` that its index does (here the guard proves both). Past 128 bits (`a * b * c` on
three `u64`), and on a target without a 128-bit C integer (cortex-m4), a comparison's operands
follow it too.

### 17.2 A policy operator computes in one type

An operator carrying a policy cannot widen, because wrapping and saturation are only defined
relative to a width. It computes in **one** integer type, chosen from its operands. An integer
literal takes the other operand's type on either side, so **the order of the operands cannot
change the answer**:

```lain
// VERIFY: exit 0
func wadd(x i64) i64 { return 100 +% x }
func wadd_mirror(x i64) i64 { return x +% 100 }

func main() i32 {
    x i64 = 9223372036854775787
    if wadd(x) != wadd_mirror(x) { return 1 }
    if wadd(x) != -9223372036854775729 { return 2 }
    return 0
}
```

The policy applies to the operand's **exact value**, never to a truncated copy of it. On a `u8`
with `x` = 10, `x +| 300` saturates the exact 310 and gives **255**, where truncating the literal
to a `u8` first would give 54. For `+%` the two readings happen to coincide — both give 54 — which
is why the wrong one survives being tested:

```lain
// VERIFY: exit 0
func sat(x u8) u8 { return x +| 300 }

func main() i32 {
    if sat(10) as i32 != 255 { return 1 }
    return 0
}
```

Where both operands state a type and neither type holds every value of the other, no such type
exists and the program has to say which one it means:

```lain
func clamp_add(a u32, b i32) u32 {
    return a +| b          // ERROR [E012]
}
```

```
[E012] Error Ln 2, Col 12: `+|` takes its operands in one integer type, and of `u32` and `i32` neither holds every value of the other: convert one, e.g. `(a as i32) +| b`.
   |
 2 |     return a +| b
   |            ^
```

Two literals state no type between them, so the operation takes the type of the place its result
goes: `x u8 = 250 +% 10` is 4. Where the result goes nowhere typed, as in `y = 250 +% 10`, it is
the literals' own type, `i32` (260 here), or `i64` for a literal outside `i32`.

The full selection rule — including what happens when an operand is itself plain arithmetic the
compiler has already widened — is stated once, in the specification's chapter 7 on types.

### 17.3 What the compiler can prove without help

The compiler proves what it can from guards, refinements and loop structure, so ordinary
bounded arithmetic needs no annotation:

```lain
func bounded(a i32, b i32) i32 {
    if a < 1000 and a > 0 and b < 1000 and b > 0 {
        s i32 = a + b         // proven: at most 1998
        return s
    }
    return 0
}
```

> [!WARNING]
> An **unbounded accumulator is a real overflow** and is rejected: `while i < n { s = s + i }`
> can exceed `s`'s type for a large enough `n`. A total's bound is `start + trips × step`, a
> product, so bound one of the three factors: the trip count (a length with a refinement, or a
> counter that falls by a fixed step: `while d > 365 { d = d - 365 }` runs at most `d / 365`
> times), the **element**, or the total (a wider accumulator, widening the addend too) — or use
> `+%` if wrapping is what you mean. When the loop itself is not shown to end (`[E011]`), a total
> it leaves unbounded is reported as a note under that error, not as an `[E086]` of its own.
>

Bounding the element needs no special syntax, because a refinement **alias is an element type**:

```lain
type Small = i32 >= 0 and <= 1000

func total(a Small[64]) i32 {
    var s i32 = 0
    var i usize = 0
    while i < 64 {
        s = s + a[i]          // proves: 64 × 1000 = 64000 fits i32
        i = i + 1
    }
    return s
}
```

The bound is multiplied by the trip count, not merely noted — widen `Small` and the same function is
refused — and it is enforced where the values are produced, so the proof rests on a checked fact
rather than a believed one.

---

## 18. Visibility & Modules

### 18.1 Public by Default, `[private]` When Marked

A top-level declaration is visible to every module that imports its own. Marked `[private]`, it is
visible only inside its module, and a use from another module is `[E084]`, as is naming it in an import
list. Another module may have a name like it.

```lain
[private]
func helper() i32 {
    return 1
}

func api() i32 {
    return helper() + 1           // the same module: allowed
}
```

### 18.2 `export` is not a keyword

There is no `export`, and **`export` is not a reserved word** — it appears nowhere in the compiler
and is usable today as an ordinary identifier:

```lain
// VERIFY: exit 0
func main() i32 {
    export = 3
    if export != 3 { return 1 }
    return 0
}
```

It is equally usable as a function name — though not both at once in one program, since §3.6's
rule against shadowing covers a local that would hide a function.

So `[private]` is the whole visibility system, and no other syntax is waiting for one. §1.1 lists
every keyword; of the names a future design might want, only `use` is one.

---

## 19. String & Text Handling

### 19.1 Byte-Oriented Strings

Lain strings are **byte arrays**. The type `u8[:0]` is a null-terminated byte slice.

- `.len` returns the number of **bytes** (not Unicode codepoints)
- `.data` returns a pointer to the raw bytes

```lain
var s = "Hello"      // Type: u8[:0], .len = 5
```

### 19.2 Encoding

Lain does not enforce any particular text encoding. String literals are stored as raw bytes in the source file's encoding (typically UTF-8). Multi-byte characters are represented as multiple `u8` values.

```lain
var s = "café"       // .len = 5 (4 ASCII bytes + 1 two-byte UTF-8 char)
```

### 19.3 Comparing Strings

A string compares against a **string literal** with `==` and `!=`, byte by byte and length
included, and a `case` matches string literals the same way. Two slices that are not literals
have no `==` (`[E012]`); compare them in a loop.

```lain
// VERIFY: exit 0
func is_red(s u8[]) bool {
    return s == "red"
}

func kind(s u8[]) i32 {
    return case s {
        "red": 1
        "blue": 2
        else: 0
    }
}

func main() i32 {
    if !is_red("red") { return 1 }
    if is_red("reds") { return 2 }            // a longer string is not equal
    if kind("blue") != 2 { return 3 }
    if kind("blu") != 0 { return 4 }          // nor is a prefix
    return 0
}
```

---

## 20. Generics

A type parameter is an ordinary parameter whose type is `type`. There is no separate generic
syntax, no `<T>` and no keyword — the dependent-parameter mechanism carries types and values
alike. Instantiation is **monomorphized**: each distinct set of type arguments produces an
independent concrete specialization.

### 20.1 Type Parameters

```lain
func identity(T type, x T) T {
    return x
}

func max_val(T type, a T, b T) T {
    if a > b { return a }
    return b
}

func main() i32 {
    return max_val(i32, 3, 5)    // generates a concrete i32 specialization
}
```

A generic type or function takes at most 8 type parameters, and a generic function at most 64
value parameters. A declaration with more is refused where it is declared (`[E124]`), a limitation
of this implementation.

### 20.2 Generic Types

A type declaration takes parameters the same way:

```lain
type Option(T type) {
    Some { val T }
    None
}

func unwrap_or(T type, o Option(T), fallback T) T {
    return case o {
        Some(v): v
        None: fallback
    }
}

func main() i32 {
    return unwrap_or(i32, Option(i32).None, 7)
}
```

An instantiation can be named with a type alias:

```lain
type Option(T type) {
    Some { val T }
    None
}

type OptInt = Option(i32)

func main() i32 {
    o OptInt = OptInt.Some(42)
    return case o {
        Some(v): v
        None: 0
    }
}
```

The standard library provides `std/option.ln` (`Option(T)`) and `std/result.ln` (`Result(T, E)`) built on this mechanism.

A mode belongs to the use it is written at, and every instance keeps it. A field `mov v T` is owned
whatever `T` is, so the type is linear in every instance. A field `v T` takes its argument's
linearity:

```lain
type Box(T type) { v T }         // linear exactly when T is
type Owner(T type) { mov v T }   // linear for every T

func main() i32 {
    var a = Box(i32, 4)
    var b = a                    // Box(i32) copies freely
    return a.v +% b.v
}
```

A type argument may be any type, including an array type or an alias of one. The length is part
of the instance, so `G(u8[4])` and `G(u8[8])` are two instances rather than one:

```lain
type Quad = u8[4]

type G(T type) {
    Has { v T }
    No
}

func get(g G(Quad)) u8 {
    case g {
        Has(v): return v[3]
        No: return 0
    }
}

func main() i32 {
    xs Quad = [1, 2, 3, 4]
    a = G(Quad).Has(xs)
    return get(a) as i32
}
```

> [!NOTE]
> Whether an instantiation is tag-free depends on its payload. `Option(*u8)` packs into a single
> pointer using the null niche; `Option(i32)` has no spare bit pattern, so it falls back to a tag
> byte and says so with `[W120]`. The `G(u8[4])` above warns for the same reason. §14.6 states
> the rule for unions, which is the same one.

---

## 21. Complete Examples

### Hello World

```lain
import std.c.{libc_printf}

func main() int effects io {
    libc_printf("Hello, World!\n")
    return 0
}
```

### Pure Function with Bounds Checking

```lain
// Safe linear search (i statically in [0, 9])
func find(arr int[10], target int) int {
    for i in 0..10 {
        if arr[i] == target { return i }
    }
    return 0 - 1
}

// Safe access using an in-guard
func peek(data u8[:0], pos usize) int {
    if pos in 0..data.len { return data[pos] as int }
    return 0
}
```

### File Handling with Ownership

```lain
import std.fs.{open_file, close_file, write_file}

func process() effects io, raises, alloc {
    var f = open_file("log.txt", "w")
    defer close_file(mov f)       // guaranteed even on early return

    write_file(f, "Processing...\n")
    // f is closed automatically here
}
```

### ADT and Pattern Matching

The payload fields are **refined, and they have to be**: `r * r * 314` on an unbounded `int`
overflows long before the division brings it back. A variant field carries a refinement exactly as a
struct field does — written inline, or named by a **refinement type alias** when the same bound
appears more than once:

```lain
type Shape {
    Circle    { radius int >= 0 and <= 1000 }
    Rectangle { width int >= 0 and <= 1000, height int >= 0 and <= 1000 }
    Point
}

func area(s Shape) int {
    return case s {
        Circle(r):       r * r * 314 / 100
        Rectangle(w, h): w * h
        Point:           0
    }
}
```

The same thing with an alias, which is the form to prefer once a bound is repeated — three times
here, and the alias also gives it a name a reader can learn:

```lain
type Dim = int >= 0 and <= 1000

type Shape {
    Circle    { radius Dim }
    Rectangle { width Dim, height Dim }
    Point
}

func area(s Shape) int {
    return case s {
        Circle(r):       r * r * 314 / 100
        Rectangle(w, h): w * h
        Point:           0
    }
}
```

"They have to be" is not a figure of speech. Widen the fields to a bare `int` and all three arms are
refused:

```lain
type Shape {
    Circle    { radius int }
    Rectangle { width int, height int }
    Point
}

func area(s Shape) int {
    return case s {
        Circle(r):       r * r * 314 / 100     // ERROR [E086]
        Rectangle(w, h): w * h                 // ERROR [E086]
        Point:           0
    }
}
```

### Option and Result

```lain
import std.option.{Option}
import std.c.{libc_printf}
func find_positive(arr i32[10]) Option(i32) {
    for i in 0..10 {
        if arr[i] > 0 { return Option(i32).Some(arr[i]) }
    }
    return Option(i32).None
}

func main() int effects io {
    var arr i32[10] = [0 for i in 0..10]

    case find_positive(arr) {
        Some(v): libc_printf("Found: %d\n", v)
        None:    libc_printf("Not found\n")
    }
    return 0
}
```

### Bounded While Loop in a Pure Function (Lexer)

```lain
// String length as a pure, provably-terminating function.
// The counter is a `usize` because the range's bound is `src.len`, which is one.
func string_length(src u8[:0]) usize {
    var i usize = 0
    while i in 0..src.len decreasing src.len - i {
        i += 1
    }
    return i
}

// Scan for a delimiter, safe with an in-guard and an and-chain
func scan_until(src u8[:0], delim u8) usize {
    var i usize = 0
    while i in 0..src.len and (src[i] as int) != (delim as int) decreasing src.len - i {
        i += 1
    }
    return i
}
```

---

## Appendix A: Type Summary

| Syntax | Description | Example |
|:-------|:------------|:--------|
| `T` | Named/primitive type | `int`, `Point` |
| `*T` | Raw pointer, read-only | `*u8`, `*FILE` |
| `*var T` | Raw pointer, writable | `*var int` |
| `mov *T` | Owned pointer (linear) | `mov *FILE` |
| `*func(P) R effects ..` | Function pointer, with its row | `*func(i32) i32 effects io` |
| `T[N]` | Fixed-size array | `int[10]`, `u8[256]` |
| `T[]` | Slice (pointer and length) | `int[]`, `u8[]` |
| `T[n]`, `T[>= n]` | Slice whose length is constrained | `i32[n]`, `u8[>= 2]` |
| `T[:0]` | Slice followed by a `0` (a C string) | `u8[:0]` (a string literal) |
| `T \| M1 \| M2` | A value or a marker (§14) | `*u8 \| none`, `i32 \| ParseErr(line i32)` |
| `type N = T < k` | Refined alias | `type Small = u8 < 200` |
| `T type` | Type parameter (§20) | `func id(T type, x T) T` |
| `var T` | Mutable borrow (in params/returns) | `var int`, `var Point` |
| `mov T` | Owned type (in params/returns) | `mov File` |
| `type` | Meta-type (a type as a value) | `T type` in a parameter list |
| `*void` | Opaque pointer (like C's `void*`) | `malloc` return |
| `u8x16`, `Vec(N, T)` | SIMD vector | `f32x8` |

---

## Appendix B: Keyword Reference

**Core keywords:**
| Keyword | Purpose |
|:--------|:--------|
| `and` | Logical AND operator |
| `as` | Type cast operator (§7.6) |
| `break` | Loop exit |
| `c_include` | Reserved: refused (`[E100]`, §10.1) |
| `case` | Pattern matching (§6.5) |
| `comptime` | Compile-time branch, `comptime if` (§20) |
| `continue` | Loop iteration skip |
| `decreasing` | Termination measure, on a `while` loop (§6.3) or a recursive function (§5.1) |
| `assert` | A fact the compiler must prove (§6.8) |
| `assume` | A fact taken without proof, inside `unsafe` only (§6.8) |
| `try` | Pass a union's marker on to the caller (§14.4) |
| `defer` | Deferred cleanup (§6.7) |
| `else` | Default branch |
| `extern` | C interop declarations |
| `false` | Boolean false literal |
| `for` | Range-based loop |
| `func` | Function (pure unless its effect row says otherwise) |
| `if` | Conditional |
| `import` | Module import |
| `in` | Range iteration / membership in a range or a list of constants (§8.3): a constraint, or a bounds-proving condition |
| `mov` | Ownership transfer |
| `or` | Logical OR operator |
| `effects` | Effect row (`io`, `diverge`, `raises`, `alloc`) |
| `return` | Return value |
| `true` | Boolean true literal |
| `type` | Type definition |
| `unsafe` | Unsafe block |
| `var` | Mutable binding |
| `while` | While loop; must be provably finite unless the row names `diverge`. `while cond decreasing measure` states the measure |

**Reserved**: `use` alone. It is recognised by the lexer and refused as an identifier and as a
field name; the module-level `use` form is not implemented and this implementation refuses it with
`[E100]`. `end`, `export`, `expr`, `macro`, `post`, `pre`, `fun` and `undefined` are **not**
reserved — each is usable today as an ordinary identifier and as a struct field name. §1.1 is the
authority; this list exists only because an appendix that contradicts it is worse than no appendix.

**Primitive types:**
| Type | Description |
|:-----|:------------|
| `int` | Alias of `i32` |
| `i8`, `i16`, `i32`, `i64` | Signed fixed-width integers |
| `u8`, `u16`, `u32`, `u64` | Unsigned fixed-width integers |
| `i1` … `i64`, `u1` … `u64` | Any width from 1 to 64 bits |
| `isize` | Signed pointer-sized integer |
| `usize` | Unsigned pointer-sized integer |
| `f32`, `float` | 32-bit floating-point (`float` is an alias) |
| `f64` | 64-bit floating-point |
| `bool` | Boolean type |

---

## Appendix C: Planned Syntax

These are names the design has earmarked, **not** words the lexer reserves. Each is usable today
as an ordinary identifier and as a struct field name; only `use` is actually refused (§1.1).

### `pre` / `post` — Contract Annotations

Not planned any more: contracts are `requires` and `ensures` (§5.7), with refinements on parameter and return types for facts about one value (§8).

---

## Appendix D: Grammar

The grammar is specified once, in the specification's Annex A (`spec/grammar.tex`), which is
checked against the parser production by production. A second copy here would drift, as the one
that stood here did.

## Appendix E: Compiler Flags

Moved to **[USAGE.md](USAGE.md)**, which is the compiler's manual: every flag, the exit codes, why
`-Dlibc_printf=printf` and `-w` are needed when compiling the emitted C, how to run a program on the
IR's own semantics instead of emitting C, and how to read a diagnostic.

The table lived here because this was the only page long enough to hold it, which is not a reason. A
language manual describes the language; what a particular compiler accepts on its command line is a
different document, and a reader looking for "how do I run this" was never going to find it in an
appendix to §20. One further reason to keep it in one place: the flag list is checked against
`src/frontends/lain/args.h` in both directions — a flag named in a document must be accepted, and a
flag the compiler accepts must be documented — and two copies of a checked table are two things to
keep true.
