# Fractal

A multiplatform compiler for **Fractal** — a statically-typed, object-oriented
systems language that compiles to native x86_64 assembly via NASM.

Fractal ships with **Sequence**, its built-in build system / project manager.

---

## Status

Early development. The lexer, parser, semantic analyzer, IR code generator,
and Intel assembly emitter are all in place. Currently targets:

- `x86_64-intel-win` — Windows x86_64
- `x86_64-intel-mac` — macOS x86_64

Several language features are parsed but not yet fully lowered (classes,
floating-point arithmetic). See [Language Reference](#language-reference)
for the current support matrix.

---

## Building the compiler

### Prerequisites

- CMake 3.12 or newer
- A C++20 compiler (Clang, GCC, or MSVC)
- Ninja (recommended) or Make
- For running compiled output: `nasm` and `gcc` on `PATH`

On macOS:

```sh
brew install cmake ninja nasm
```

On Debian / Ubuntu:

```sh
sudo apt install cmake ninja-build clang nasm gcc
```

### Build

From the project root:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
```

The compiler binary is produced at `build/Fractal/Fractal`.

If you prefer Make over Ninja, omit `-G Ninja`.

### Platform-specific presets

`CMakePresets.json` provides ready-made configurations:

| Preset                                | Host    | Notes                            |
| ------------------------------------- | ------- | -------------------------------- |
| `x64-debug` / `x64-release`           | Windows | MSVC, Ninja                      |
| `x86-debug` / `x86-release`           | Windows | MSVC, Ninja, 32-bit              |
| `Clang 17.0.0 arm64-apple-darwin24.5.0` | macOS | `/usr/bin/clang++`               |
| `gcc`                                 | Linux   | `/usr/bin/g++`                   |

Use them with `cmake --preset <name>`.

---

## Command-line usage

```
Fractal -h | --help                Show usage
Fractal create <project_name>      Create a new Fractal project in the cwd
Fractal build                      Build the project in the cwd
Fractal -f <file>                  Compile a single .frc source file
Fractal -f <file> -o <out>         Compile a single file to a custom output dir

Options:
  -v, --verbose          Print tokens, AST, IR, register assignment and asm
  --no-regalloc          Keep every value in memory (debugging)
  --no-bounds-checks     Don't check array indexes at runtime
  --diagnostics-format <text|json>
                         How errors and warnings are reported (default text)
  --json                 Same as --diagnostics-format json
```

### Diagnostics

By default errors and warnings go to stderr as text, located as
`file:line:column` (1-based), with the line and the offending range
underlined, any notes (e.g. where a duplicate name was first defined) and a
summary line. Colors are used only on a terminal.

#### Machine-readable diagnostics (JSON)

With `--json` (or `--diagnostics-format json`) the compiler prints exactly
one JSON document on stdout when it finishes, whether the build succeeded or
not; everything else it would print on stdout (e.g. `-v` dumps) goes to
stderr instead. The exit code is still 0 on success and 1 on failure.

```json
{
  "version": 1,
  "success": false,
  "errorCount": 1,
  "warningCount": 0,
  "output": null,
  "diagnostics": [
    {
      "severity": "error",
      "stage": "analyzer",
      "message": "Variable 'x' is already defined in local scope",
      "file": "/abs/path/src/main.frc",
      "range": {
        "start": { "line": 4, "column": 9, "offset": 49 },
        "end":   { "line": 4, "column": 10, "offset": 50 }
      },
      "sourceLine": "    let x = 2;",
      "notes": [
        {
          "message": "'x' was first defined here",
          "file": "/abs/path/src/main.frc",
          "range": {
            "start": { "line": 3, "column": 9, "offset": 34 },
            "end":   { "line": 3, "column": 10, "offset": 35 }
          },
          "sourceLine": "    let x = 1;"
        }
      ]
    }
  ]
}
```

| Field | Meaning |
|---|---|
| `version` | Format version; bumped only for incompatible changes. |
| `success` | `true` if an executable was produced. |
| `output` | Absolute path of the produced executable, or `null`. |
| `diagnostics` | Sorted: diagnostics without a file first, then by file and position. |
| `severity` | `"error"` or `"warning"`. |
| `stage` | Which pass reported it: `lexer`, `parser`, `analyzer`, `codegen` or `build` (configuration, missing files, `nasm`/`gcc`). |
| `file` | Absolute path, or `null` when the diagnostic has no location. Usually the source file; configuration errors point into `build_config.json`. |
| `range` | `null` or `start`/`end`. `line` and `column` are 1-based; `offset` is a 0-based byte offset into the file. `end` is exclusive, so the range covers bytes `[start.offset, end.offset)`; it can be empty (e.g. "expected ';'" at end of file). Columns count bytes, and a tab counts as one. |
| `sourceLine` | The whole line `range.start` is on, without its line ending. |
| `notes` | Related locations, each with `message`, `file`, `range`, `sourceLine`. |
| `detail` | Present only when there is more to say than the message, e.g. the output of a failed `nasm`/`gcc` run, or the accepted values of a config key. |

For editors using the Language Server Protocol, subtract 1 from `line` and
`column` to get LSP's 0-based positions (exact for ASCII source).

### Quick start — your first project

```sh
mkdir hello && cd hello
Fractal create hello
Fractal build
./build/intermediate/hello   # or .exe on Windows
```

`Fractal create` lays down:

```
hello/
├── build_config.json
├── src/
│   └── hello.frc        # the main file (same name as project)
└── build/               # populated on `Fractal build`
```

The file `src/<project>.frc` is the **main file** — statements outside the
`<define>...<!define>` block run at program start, equivalent to a `main()`.

---

## Project configuration

`build_config.json` lives at the project root:

```json
{
    "Name":         "hello",
    "SourcePath":   "src",
    "BuildPath":    "build",
    "Architecture": "x86_64-intel-mac"
}
```

| Field          | Description                                                 |
| -------------- | ----------------------------------------------------------- |
| `Name`         | Project name. The main source file must be `<Name>.frc`.    |
| `SourcePath`   | Directory holding `.frc` sources, relative to project root. |
| `BuildPath`    | Output directory for intermediate `.asm`/`.o` and binaries. |
| `Architecture` | `x86_64-intel-win` or `x86_64-intel-mac`.                   |

---

## Language reference

### Sample

```frc
/* Definitions go inside <define>...<!define>.
   Program execution starts at fn main(). */

<define>

@external
fn printf(fmt: str, value: i32): i32;

let counter: i32 = 10;      // global; initializer must be an integer constant

fn main(): i32 {
    let result: i32 = add(2, 3);   // functions may be used before their definition

    let p: (i32) = &result;     // (T) is a pointer to T
    let v:  i32  = @p;          // @ dereferences a pointer

    if v == 5 => {
        printf("v = %d\n", v);
    } else {
        printf("unexpected %d\n", v);
    }
    return 0;
}

fn add(a: i32, b: i32): i32 {
    return a + b;
}

<!define>
```

### Source files

- Extension: `.frc`
- Encoding: UTF-8
- Single-line comments: `// ...`
- Multi-line comments: `/* ... */`

### File structure

Each source file has two sections:

```
<define>
    // definitions: fn, let, const, class, decorated definitions
<!define>
```

Execution starts at `fn main(): i32`. Statements written outside
`<define>...<!define>` are parsed and type-checked, but not compiled; the
compiler warns when it finds any.

### Types

| Keyword       | Meaning                          | Codegen status |
| ------------- | -------------------------------- | -------------- |
| `i8` / `i16`  | 8/16-bit signed integers         | parsed; widened to i32 |
| `i32`         | 32-bit signed integer            | full           |
| `i64`         | 64-bit signed integer            | full           |
| `u32` / `u64` | unsigned integers                | parsed; arithmetic is signed |
| `f32` / `f64` | floating-point                   | parsed         |
| `bool`        | boolean                          | parsed (treated as i32) |
| `str`         | pointer to a NUL-terminated string | full (literals, passing to C) |
| `null`        | no value (function without a return type) | full  |
| `(T)`         | pointer to `T`                   | full, including pointer arithmetic |
| `[T, N]`      | array of `N` elements of `T`     | full (locals, globals, parameters, nested) |
| `[T]`         | array parameter of any length    | full; passed as (pointer, size) |
| user-defined  | classes                          | parsed; the name must be a defined class |

### Definitions

```frc
// Variables
let   name: i32 = 5;        // mutable; type may be inferred if initializer present
const PI:  f32  = 3.14;     // immutable

// Functions
fn foo(x: i32, y: i32): i32 {
    return x + y;
}

// Classes
class Point {
    public  x: i32;
    public  y: i32;
    private id: i32;
}

// Decorators
@external                   // links against a symbol provided elsewhere (libc, etc.)
fn printf(fmt: str, value: i32): i32;

@internal                   // marks a definition as module-private
fn helper(): i32 { return 0; }
```

### Statements

```frc
// Compound
{ stmt1; stmt2; }

// Control flow — note the `=>` after if/while conditions
if cond => stmt else stmt
while cond => stmt
loop stmt                   // infinite loop
break;
continue;

// Return / expression
return expr;
expr;
```

### Expressions

| Category       | Operators                                   | Status |
| -------------- | ------------------------------------------- | ------ |
| Arithmetic     | `+`  `-`  `*`  `/`                          | full (integers) |
| Pointer arithmetic | `p + n`  `n + p`  `p - n`  `p - q`      | full; `n` counts elements, `p - q` gives elements |
| Comparison     | `==`  `!=`  `<`  `>`  `<=`  `>=`            | full; result is `i32` 0/1 |
| Logical        | `and`  `or`  `!`                            | full; any non-zero value is true |
| Unary          | `-x`  `~x`                                  | full (integers) |
| Assignment     | `=`                                         | full |
| Array size     | `a.size`                                    | full; `i64`, read-only |
| Member access  | `.` (value)  `->` (through pointer)         | parsed (only `.size` on arrays compiles) |
| Address / Deref | `&name` (address-of)  `@expr` (dereference) | full |
| Null pointer   | `&null`                                     | full; converts to any pointer type |
| Indexing       | `a[i]`  `p[i]`                              | full; on arrays and pointers, readable and assignable |
| Grouping       | `(expr)`                                    | full |
| Calls          | `name(arg, arg, ...)`                       | full, any number of arguments |
| Literals       | `42`  `"string"`                            | full; integers beyond 32 bits are `i64` |
| Literals       | `3.14`  `'c'`                               | parsed |
| Arrays         | `[1, 2, 3]`  `[[1, 2], [3, 4]]`             | full, as array variable initializers |

Not implemented yet: `%`, bitwise `&` `|` `^`, compound assignment (`+=` ...),
`true` / `false`.

### Semantic rules

- Functions and classes may be used before they are defined.
- Variables (local and global) must be defined before use.
- `const` variables must be initialized and cannot be assigned to.
- A function with a return type must `return` on every path; falling off the
  end is an error. (`loop` without a `break` counts as never ending.)
- Global variables are initialized with an integer constant (or `&null`).
- `if` / `while` conditions, `and`, `or` and `!` take numbers or pointers.
- Arithmetic takes numbers; mixed `i32` / `i64` operands widen to `i64`.
  Pointers allow only the pointer arithmetic listed above.
- A function call is not assignable (`f() = 1` is an error).
- Arrays: `let a: [i32, 3] = [1, 2, 3];`, `let a = [1, 2, 3];` (size and
  type inferred) or `let a: [i32] = [1, 2, 3];` (size inferred). Without an
  initializer the size is required; locals are uninitialized, globals are
  zero-filled.
- Array parameters receive the caller's array as (pointer, size), like a
  `std::span`: `fn sum(a: [i32])` takes an array of any length,
  `fn f(a: [i32, 3])` exactly 3 elements (checked at compile time). Inside,
  `a.size` is the element count and writes go to the caller's array. A `[T]`
  parameter can be passed on to another `[T]` parameter or converted to a
  pointer, but not to a `[T, N]` parameter.
- An array converts to a pointer to its first element: pass `a` where a
  `(i32)` is expected. Arrays cannot be return values, copied (`let b = a;`)
  or assigned as a whole (`a = b;`).
- `a[i]` is `@(a + i)`: `i` is any integer, counted in elements. A constant
  index outside a sized array is a compile-time error. Every other array
  index is checked at runtime: an index outside the array prints
  `file.frc:line:col: index 5 is out of bounds for an array of 3 elements` to
  stderr and exits with code 101. Pointer indexing (`p[i]`) is not checked;
  `--no-bounds-checks` turns the checks off. Checks the code already
  guarantees are removed at compile time, e.g. counting up
  (`let i: i64 = 0; while i < a.size => { … a[i] … i = i + 1; }`, also with
  `i <= a.size - 1`) or down (`let i: i64 = a.size - 1;
  while i >= 0 => { … a[i] … i = i - 1; }`).
- `return;` (no value) leaves a function without a return type; in a function
  with one, every `return` needs a value.
- After a syntax error the parser skips to the next statement and continues,
  so one compile reports several independent errors.

Operator precedence (highest first): member access → unary → `* /` → `+ -` →
relational → equality → `and` → `or` → assignment.

---

## How it works

The compiler is a classical multi-pass pipeline:

```
.frc source
   │
   ▼
Lexer            Fractal/Lexer/         tokens
   │
   ▼
Parser           Fractal/Parser/        AST (definitions + statements)
   │
   ▼
SemanticAnalyzer Fractal/Analysis/      typed AST, scope resolution, casts
   │
   ▼
IRBuilder        Fractal/IR/            three-address IR (virtual registers)
   │
   ▼
CodeGenerator    Fractal/CodeGeneration/ x86_64 instructions: calling
   │                                    convention, stack frame, legalization
   ▼
IntelCodeEmission Fractal/CodeEmission/ NASM-syntax x86_64 assembly
   │
   ▼
nasm + gcc       (shelled out by Sequence)
   │
   ▼
native executable
```

### The IR

Code generation is split in two. `IRBuilder` turns the typed AST into a
three-address IR: each instruction does one operation and writes at most one
result into a *temp* (an unlimited virtual register with a fixed size).
`CodeGenerator` then lowers the IR to x86-64. A register allocator first
places temps in registers, preferring temps used inside loops: temps not
needed across a call can use the caller-saved `rcx`, `rsi`, `rdi`, `r8`,
`r9` (Windows: `rcx`, `r8`, `r9`); the rest use the callee-saved `rbx`,
`r12`-`r15` (plus `rsi`/`rdi` on Windows). Temps that do not fit, and any
variable whose address is taken, get stack slots. Run
`Fractal -v -f file.frc` to see the IR and the register assignment, and
`Fractal --no-regalloc ...` to compile with every temp in memory (for
debugging). The IR:

```
fn sum(t0.p:i64, t1.n:i32):
    t2.total:i32 = 0
    t3.i:i32 = 0
.While1:
    t4:i32 = t3.i < t1.n
    if t4 == 0 goto .EndWhile2
    t5:i64 = sext t3.i
    t6:i64 = t5 * 4
    t7:i64 = t0.p + t6
    t8:i32 = *t7
    t9:i32 = t2.total + t8
    t2.total:i32 = t9
    ...
```

Temps named after a variable (`t2.total`) are that variable; `stack0[8]` is
byte 8 of a local array; `@name` is a global.

### Sequence (build system)

`Sequence` (`Fractal/Sequence/`) is the project layer that:

1. Reads `build_config.json`
2. Drives lexer → parser → analyzer → codegen → emitter
3. Writes `<BuildPath>/intermediate/<Name>.asm`
4. Shells out to `nasm -f {elf64|macho64}` then `gcc` to assemble and link
5. Collects every diagnostic, including failed `nasm`/`gcc` runs (their
   output becomes the error's `detail`), and prints them once at the end as
   text or JSON

---

## Repository layout

```
Fractal-1/
├── CMakeLists.txt
├── CMakePresets.json
├── Fractal/                      # compiler source
│   ├── Fractal.cpp               # CLI entry point
│   ├── Common.h, Utilities.*     # shared helpers
│   ├── Lexer/                    # tokens, lexer, language types
│   ├── Parser/                   # AST nodes, Pratt parser
│   ├── Analysis/                 # semantic analyzer
│   ├── CodeGeneration/           # IR + code generator
│   ├── CodeEmission/             # NASM assembly emitter
│   ├── Sequence/                 # project / build orchestration
│   └── Error/                    # error reporting
└── Test/
    ├── build_config.json         # example project config
    └── src/test.frc              # example source
```

---

## License

MIT — see [LICENSE](LICENSE).
