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

See [Language Reference](#language-reference) for what the language has.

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
Fractal run                        Build and run the project in the cwd
Fractal run <file> [args...]       Run a file; the args are the values its `expects`
                                   asks for, in order or as --name value
Fractal test                       Run the tests and examples of the project in the cwd
Fractal test <file>                Run the tests and examples of a file
Fractal -f <file>                  Compile a single .frc source file
Fractal -f <file> -o <out>         Compile a single file to a custom output dir
Fractal test -f <file> [-o <out>]  The same, keeping the test program like -f does
Fractal explain <code>             What an error code (E0010, W0001) means
Fractal explain --all              Every code (with --json: a JSON array)
Fractal lsp                        A language server on stdin/stdout, for editors

Options:
  -v, --verbose          Print tokens, AST, IR, register assignment and asm
  --no-optimize          Compile the code exactly as written (debugging)
  --no-regalloc          Keep every value in memory (debugging)
  --no-bounds-checks     Don't check array indexes at runtime
  --no-contracts         Don't check `where` conditions at runtime
  --performance-notes    Say what still costs time in loops, and why
  --diagnostics-format <text|json>
                         How errors and warnings are reported (default text)
  --json                 Same as --diagnostics-format json
  --report <file>        Also write the JSON document to <file>; the text
                         output stays (an editor's terminal shows the run)
  --check                Only report errors and warnings: write no files,
                         don't assemble or link (for editors)
  -g                     Debug build: a DWARF line table (nasm -g), every
                         variable in memory, and <name>.debug.json saying
                         where each variable lives (for debuggers)
  --std / --no-std       Compile with / without the standard library
                         (default: the project's "Std"; off for -f)
  --std-path <dir>       Where the standard library is (also FRACTAL_STD_PATH)
  --filter <text>        Fractal test: only the tests whose name contains <text>
                         and the examples whose code does
  --exact                With --filter: only those that are exactly <text>
```

**`Fractal run`** prints what the file's code returns: with `expects(n: i32): i32;
return n * n;` in `square.frc`, `Fractal run square.frc 5` prints 25. Arguments
can be numbers, bools, text and enum values; a wrong or missing one shows the
usage. Compiler options go before the file. `run <file>` and `test <file>` use
the standard library unless the file declares C functions itself, and leave no
files behind. `test -f <file>` works like `-f`: without the standard library
unless `--std` is given, with the program written beside the file.

**`--performance-notes`** reports, for each loop of the optimized program, the
index checks, large copies, allocations and function calls that remain, why, and
what would remove them (in JSON: diagnostics with severity `hint`).

### Diagnostics

By default errors and warnings go to stderr as text, located as
`file:line:column` (1-based), with the line and the offending range
underlined, any notes (e.g. where a duplicate name was first defined) and a
summary line. Colors are used only on a terminal.

Each error and warning has a code, shown as `Error[E0010]: Undefined name 'y'`.
`Fractal explain E0010` (or `e10`) prints what it means, with an example and
the usual fix; `Fractal explain --all` lists every code.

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
      "code": "E0012",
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
| `severity` | `"error"`, `"warning"`, or `"hint"` (only with `--performance-notes`). |
| `stage` | Which pass reported it: `lexer`, `parser`, `analyzer`, `codegen` or `build` (configuration, missing files, `nasm`/`gcc`). |
| `code` | The error code (`E0012`, `W0001`), or absent for a message without one. `Fractal explain <code> --json` gives `code`, `title` and `explanation`. |
| `file` | Absolute path, or `null` when the diagnostic has no location. Usually the source file; configuration errors point into `build_config.json`. |
| `range` | `null` or `start`/`end`. `line` and `column` are 1-based; `offset` is a 0-based byte offset into the file. `end` is exclusive, so the range covers bytes `[start.offset, end.offset)`; it can be empty (e.g. "expected ';'" at end of file). Columns count bytes, and a tab counts as one. |
| `sourceLine` | The whole line `range.start` is on, without its line ending. |
| `notes` | Related locations, each with `message`, `file`, `range`, `sourceLine`. |
| `detail` | Present only when there is more to say than the message, e.g. the output of a failed `nasm`/`gcc` run, or the accepted values of a config key. |
| `tests` | Every `test "name" { ... }` of the program (once the files are parsed), in the order they run: `name`, `file`, `range` (covering `test "name"`) and `status`: `"notRun"`, or after `Fractal test` ran it `"passed"` / `"failed"` with `exitCode`, `milliseconds` and `output` (what it printed, stdout and stderr together). |
| `examples` | With `Fractal test`: every `example` of the program: `text`, `file`, `range` (the whole line) and `status` like a test's. One that failed has `got` and `expected` (for `a == b`), what it printed in `output`, and `exitCode` if it ended the program. |

For editors using the Language Server Protocol, subtract 1 from `line` and
`column` to get LSP's 0-based positions (exact for ASCII source).

#### Symbols for editors (`--symbols`)

With `--symbols` (which implies `--json`) the document also has a `symbols`
object: what the analyzer learned about every name. It is filled in as far
as analysis got, so a program with errors still gets the symbols of the
parts that analyzed. Combine it with `--check` to skip assembling and
linking.

```json
"symbols": {
  "definitions": [
    {"id": 0, "kind": "class", "name": "Vec", "file": "/p/src/app.frc", "range": {…},
     "layout": {"size": 16, "alignment": 8,
                "fields": [{"name": "x", "type": "i32", "offset": 0, "size": 4}, …]}},
    {"id": 1, "kind": "field", "name": "x", "type": "i32", "container": "Vec", "file": …, "range": …},
    {"id": 3, "kind": "method", "name": "len", "type": "i64", "signature": "len(): i64", "container": "Vec", …},
    {"id": 5, "kind": "file", "name": "square", "type": "i32", "signature": "square(n: i32): i32", …}
  ],
  "references": [{"file": "/p/src/app.frc", "range": {…}, "definition": 5}, …],
  "types": [{"file": "/p/src/app.frc", "range": {…}, "type": "(Vec)"}, …]
}
```

| Field | Meaning |
|---|---|
| `definitions` | Every class, field, method, enum, enum value (`kind: "enumerator"`, with `signature` `"Red = 0"` and the enum as `container`), function, file function (`kind: "file"`: a file's top-level code, `main` for the main file), test (`kind: "test"`, named and with the `signature` `test "name"`), `example` (its text is the name), global, constant, parameter and local. `type` is the declared or inferred type (a function's or method's return type); `signature` is `name(params): type` for functions and methods (without the hidden `this`); `container` is the class of a field or method; `private`, `external` and `const` appear when true. Classes have their `layout` (as the code generator uses it; a child's starts with its inherited fields), and `inherits`, the parent class's name, when they have one. A method that overrides a parent's has `overrides`, the `id` of the one it replaces. Each instance of a generic (`Box<i32>`, `Box<bool>`) has definitions of its own, at the same place. `file`/`range` are where the name is defined (`range` covers the name), or `null`. `doc` is its documentation: the `///` lines right above it, without the `///` (and one space), joined with line breaks. |
| `references` | Every use of a name, with the `id` of the `definition` it resolves to: variables, parameters, calls, fields and methods (through `.` and `->`, and by name inside methods), object literals' classes and fields, and class names in type annotations (`let p: (Vec)`, `[Vec, 4]`, parameter, field and return types). |
| `types` | The type of every name in an expression (variables, calls, fields, method calls), as the analyzer resolved it, e.g. `Vec`, `(Vec)`, `[i32, 4]`. |

Ranges use the same format as diagnostics' ranges.

### Language server (`Fractal lsp`)

`Fractal lsp` speaks the Language Server Protocol on stdin/stdout, so any
editor with an LSP client gets:

- **Diagnostics** as you type: each change runs the same check as
  `--check --symbols`, in process, with the editor's unsaved text (open
  files are read from the editor, the rest from disk). A file of a project
  (a folder with build_config.json whose sources contain it) is checked
  with the whole project, and every file's problems are published. Each
  diagnostic has its `code` (`Fractal explain <code>`) and its notes as
  related information.
- **Go to Definition**, **Find References** (across the project's files),
  **Hover** (the definition as Fractal, its type and its `///` doc, or
  what a keyword does), the
  file's **symbols** (functions, classes, methods, fields, enums, globals,
  tests) and **Rename** (a method together with those it overrides and
  those that override it; refused for keywords, C functions, names from a
  library or package, and a file's own code — rename the file).

Positions are LSP's (0-based, UTF-16); documents are synced whole
(`"change": 1`). Single files are checked without the standard library
unless the client's `initializationOptions` say `{"singleFileStd": true}`.

VS Code: the extension in [vscode-fractal](vscode-fractal/README.md) starts it.

Neovim (0.11+):

```lua
vim.filetype.add({ extension = { frc = "fractal" } })
vim.lsp.config("fractal", { cmd = { "Fractal", "lsp" }, filetypes = { "fractal" }, root_markers = { "build_config.json" } })
vim.lsp.enable("fractal")
```

Helix (`languages.toml`):

```toml
[language-server.fractal]
command = "Fractal"
args = ["lsp"]

[[language]]
name = "fractal"
scope = "source.fractal"
file-types = ["frc"]
roots = ["build_config.json"]
comment-token = "//"
language-servers = ["fractal"]
```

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

The file `src/<project>.frc` is the **main file**: its code outside
`<define>` / `<external>` is the program, run from the top. Every other `.frc`
file under `src/` (subfolders included) is part of the program too; see
[Programs with several files](#programs-with-several-files).

---

## Project configuration

`build_config.json` lives at the project root:

```json
{
    "Name":         "hello",
    "SourcePath":   "src",
    "BuildPath":    "build",
    "Architecture": "x86_64-intel-mac",
    "Std":          true
}
```

| Field          | Description                                                 |
| -------------- | ----------------------------------------------------------- |
| `Name`         | Project name. The main source file must be `<Name>.frc`.    |
| `SourcePath`   | Directory holding `.frc` sources, relative to project root. Every `.frc` file in it, subfolders included, is compiled. |
| `BuildPath`    | Output directory for intermediate `.asm`/`.o` and binaries. |
| `Architecture` | `x86_64-intel-win` or `x86_64-intel-mac`.                   |
| `Std`          | Optional. `true`: compile with the [standard library](#standard-library). `Fractal create` sets it. |
| `Packages`     | Optional. The project's [packages](#packages): `{"name": {"git": url, "rev": tag/branch/commit}}`. `Fractal add` writes it. |
| `PackagesPath` | Optional. Where packages are cloned (default `packages`), relative to the project root or absolute. |

### Packages

A package is Fractal code from a git repository: a library of definitions
(functions, classes, enums) the program can use.

```sh
Fractal add https://github.com/me/vec-math.git            # newest commit
Fractal add https://github.com/me/vec-math.git --rev v1.2 # a tag, branch or commit
Fractal add <url> --name vec                               # another name
Fractal fetch                                              # after a clone of the project
Fractal remove vec-math
Fractal packages                                           # what the project uses (--json for editors)
```

- `add` clones the repository into `packages/<name>`, lists it in
  build_config.json and pins the exact commit in `fractal.lock`. Commit
  build_config.json and fractal.lock; ignore `packages/` (like
  `node_modules`).
- `fetch` makes every package's folder match fractal.lock (cloning what's
  missing), so everyone builds the same code; a package added by hand to
  build_config.json is pinned at what it fetched. Building never fetches:
  a package that isn't there is an error that says to run `Fractal fetch`.
- A package's sources are its own SourcePath (if it has a build_config.json;
  its main file, its own program, is left out), else its `src/`, else its
  folder. They're compiled like the standard library: definitions only
  (`Package files can only contain definitions`), and only what the
  program uses ends up in it.
- The packages a package lists in its own build_config.json come with it,
  into the same `packages/` folder and fractal.lock. When two packages need
  different versions of another one, `add` / `fetch` say so; add the version
  to use to the project itself, whose choice always wins. `remove` also
  deletes the packages nothing needs any more.
- Private repositories work through git's own credentials; git is never
  left waiting for a password (`GIT_TERMINAL_PROMPT=0`).

---

## Language reference

### Sample

```frc
/* Definitions go inside <define>...<!define>; C functions inside
   <external>...<!external>. The code outside them runs from the top. */

<external>
fn printf(fmt: str, value: i32): i32;
<!external>

<define>
let counter: i32 = 10;      // global; initializer must be an integer constant

fn add(a: i32, b: i32): i32 {
    return a + b;
}
<!define>

let result: i32 = add(2, 3);

let p: (i32) = &result;     // (T) is a pointer to T
let v:  i32  = @p;          // @ dereferences a pointer

if v == 5 => {
    printf("v = %d\n", v);
} else {
    printf("unexpected %d\n", v);
}
return 0;                   // the exit code; without it the program exits with 0
```

### Source files

- Extension: `.frc`
- Encoding: UTF-8
- Single-line comments: `// ...`
- Multi-line comments: `/* ... */`
- Doc comments: `/// ...` lines right above a definition (function, method,
  class, field, enum, global, constant, local) document it. They're ordinary
  comments to the compiler; `--symbols` gives them to editors as `doc`.

### File structure

A source file has up to three parts, in any order and any number of times:

```
<define>
    // definitions: fn, let, const, class, decorated definitions
<!define>

<external>
    // declarations of C functions and variables; each is @external
<!external>

// code: statements, run from the top
```

- **The main file's code is the program.** It is compiled as `main(): i32`:
  `return n;` sets the exit code; `return;` or reaching the end exits with 0.
  A program can instead define `fn main(): i32` in `<define>` and have no
  top-level code (the older style); having both is an error.
- **Everything in `<external>` is `@external`**: functions are declared with
  `;` instead of a body (`fn puts(s: str): i32;`). Writing `@external` there
  is allowed but redundant; bodies, classes and `@internal` are errors.

### Programs with several files

In a project every `.frc` file under `SourcePath` is compiled into one
program. No imports are needed: every definition (`<define>` and
`<external>`) in any file can be used in every other file.

The code of a file other than the main file becomes a function named after
the file (`src/square.frc` → `square`), which any file can call. Its
parameters and return type come from an `expects` line before the code:

```frc
// src/square.frc
expects(x: i32): i32;
return x * x;
```

```frc
// src/app.frc (the main file)
let n: i32 = square(7);     // 49
```

- `expects(name: type, ...)` uses the same parameter syntax as `fn`, including
  array parameters (`expects(values: [i32]): i64;`). `: type` is the return
  type; without it the file returns nothing (`return;` leaves early).
- Without `expects`, a file's code takes no parameters and returns nothing.
- A file with neither code nor `expects` only contributes its definitions.
- `expects` must come before the file's code (definitions may come first),
  once per file, and not in the main file.
- The file name must be a valid identifier that is not a keyword, and two
  files with code can't share a name even in different folders.
- Variables declared in a file's code are local to that call, like in any
  function; to share state, use globals in `<define>`.

`Fractal -f file.frc` compiles a single file; that file is the main file.

### Tests

A `test` in `<define>` is code that checks the program, run by
`Fractal test` instead of the program itself:

```frc
<define>
fn add(a: i64, b: i64): i64 {
    return a + b;
}

test "adds negative numbers" {
    assert(add(-2, -3) == -5, "-2 + -3 should be -5");
}
<!define>
```

```
$ Fractal test math.frc
test "adds negative numbers" ... ok

1 passed, 0 failed
```

- A test passes if it finishes, and fails if it stops the program: `assert`
  and `panic` from the standard library (exit code 1), an index out of
  bounds (101), `exit(n)` with any other code than 0, or a crash. Its
  output is shown when it fails.
- Each test runs in a process of its own, so one that fails or crashes
  doesn't stop the others, and globals start fresh in every test.
- Tests take no parameters and return nothing (`return;` ends one early).
  They can be in any file of a project and use everything in it; they run
  in the order of the files, the main file first.
- `test` is a keyword only before a name in quotes, so it is still a valid
  name for variables and functions.
- `Fractal test` builds the tests as a program of their own
  (`<name>-tests`, beside the program), without the main file's code: its
  `main` runs the test numbered by the `FRACTAL_TEST` environment variable.
  Other builds check the tests but leave them out. `--filter <text>` runs
  the tests whose name contains `<text>` (`--exact`: named `<text>`);
  `--check` checks them and lists them without running any.
- [Examples](#examples) run after the tests, with the same options. The exit
  code is 1 if a test or an example failed.
- A test that never ends is never stopped: press Ctrl-C.

### Types

| Keyword       | Meaning                          | Codegen status |
| ------------- | -------------------------------- | -------------- |
| `i8` / `i16`  | 8/16-bit signed integers         | full; 1 and 2 bytes in memory; arithmetic in i32 |
| `u8` / `u16`  | 8/16-bit unsigned integers (a `u8` is a byte or character) | full; widened with zeros; arithmetic in i32 |
| `i32`         | 32-bit signed integer            | full           |
| `i64`         | 64-bit signed integer            | full           |
| `u32` / `u64` | unsigned integers                | full: `/` `%` `>>` and comparisons are unsigned, and results wrap |
| `f32` / `f64` | floating-point                   | full: arithmetic, comparisons, conversions, C calls (`sqrt`, `printf("%f")`) |
| `bool`        | `true` / `false`                 | full; 4 bytes; converts to and from integers (see below) |
| `str`         | pointer to a NUL-terminated string | full: literals, passing to C, `s[i]` (a `u8`, readable and assignable); converts to and from `(u8)` |
| `null`        | no value (function without a return type) | full  |
| `(T)`         | pointer to `T`                   | full, including pointer arithmetic |
| `[T, N]`      | array of `N` elements of `T`     | full (locals, globals, parameters, nested) |
| `[T]`         | array parameter of any length    | full; passed as (pointer, size) |
| user-defined  | classes                          | fields and methods (locals, globals, arrays of objects, pointers) |
| user-defined  | enums                            | full; stored as `i32` |

### Definitions

```frc
// Variables
let   name: i32 = 5;        // mutable; type may be inferred if initializer present
const PI:  f32  = 3.14;     // immutable

// Functions
fn foo(x: i32, y: i32): i32 {
    return x + y;
}

// Classes: fields are `name: type`, methods `name(params): type { ... }`,
// each after `public` or `private` (no `let` / `fn`).
class Point {
    public  x: i32;
    public  y: i32;
    private id: i32;
    public  len(): i32 { return x + y; }       // x is this->x
}

// Enums
enum Color { Red, Green, Blue }     // 0, 1, 2

// Decorators
@external                   // links against a symbol provided elsewhere (libc, etc.)
fn printf(fmt: str, value: i32): i32;

@internal                   // only this file can use it (its name is still taken)
fn helper(): i32 { return 0; }
```

### Enums

```frc
enum Color { Red, Green, Blue }                   // 0, 1, 2
enum Status { Ok = 200, Created, NotFound = 404 } // 200, 201, 404

let c = Color.Green;
if c == Color.Red => ...
let n: i32 = Status.NotFound;                     // 404
weights[Color.Blue] = 3;
```

- A value without `= n` is one more than the previous one (the first is
  0). `= n` takes an integer constant (operators on literals are fine:
  `A = 1 << 3`); values must fit in 32 bits. A trailing comma is allowed.
- Values are written `Enum.Value`. Each enum is its own type: variables,
  fields (with initial values), parameters, results and array elements can
  have it.
- Values of the same enum compare with `==` `!=` `<` `>` `<=` `>=`. Nothing
  else applies to them, and they don't compare with numbers or other enums.
- An enum value converts to an integer where one is expected (`let n: i32 =
  c;`, an argument, an array index), but an integer doesn't convert to an
  enum. Enums can't be conditions; write `c == Color.Red`.
- Enums are defined inside `<define>`, are visible in every file, and share
  their names with classes, functions and globals (a clash is an error).
- In a `match` on an enum, arms can name values alone: `Red =>` is
  `Color.Red =>`.

#### Enums whose variants carry values

Like Rust's enums, a variant can carry a value of a given type; the enum
then holds one variant at a time, with its value (a tagged union):

```frc
enum Node {
    Number(i32),
    Text(str),
    At(Point),          // any type: classes, arrays, pointers, other enums
    Empty               // carries nothing
}

let a: Node = Node.Text("Hello");
let e = Node.Empty;

match a {
    Text => puts(a.extract(Text));          // the value, typed str
    Number => total += a.extract(Number);
    At => x = a.extract(At).x;
    Empty => ;
}
```

- `Enum.Variant(value)` makes one (the value converts to the variant's type
  like an argument); a variant without a value is just `Enum.Variant`.
- `x.extract(Variant)` reads the value. It's checked when the program runs:
  if `x` holds another variant, the program prints
  `file:line:column: extract(Node.Text) on a value that is another variant`
  to stderr and exits with code 102. Read it inside the variant's `match`
  arm.
- `match` compares the variant (any constant `= n` given to variants is
  their tag); arms name variants with or without `Enum.`.
- Such an enum is a value like an object: it can be copied, assigned,
  passed, returned, stored in arrays, fields and globals (`let g =
  Node.Number(5);` must be constant), and pointed to. A new one without an
  initializer is the first variant carrying zero.
- It's laid out as a 4-byte tag followed by room for the largest value
  (aligned for it). A variant can't carry its own enum directly (use a
  pointer, as in `Cons((Cell))`); `==` doesn't apply (use `match`); C
  functions can't take one.

### Generics

Classes, enums and functions can take type parameters:

```frc
class Box<T> {
    public value: T;
    public get(): T { return value; }
}

enum Option<T> { Some(T), None }

fn largest<T>(a: T, b: T): T {
    if a > b => return a;
    return b;
}

let b: Box<i64>;                         // types: Name<Type, ...>
let o = Option.Some(5);                  // Option<i32>, from the value
let none: Option<i64> = Option.None;     // from the declared type
let e = Option::<str>.None;              // or given: Name::<Type>
let m = largest(3, 9);                   // largest<i32>, from the arguments
let n = largest::<i64>(3, 9);
let p = Box::<f64> { value: 2.5 };
```

- **Instances:** each combination of types used (`Box<i64>`, `Box<f64>`,
  `largest<i32>`) is a separate instance, made from the template as if it
  had been written out with the types in place. Instances behave like
  ordinary classes, enums and functions: layouts, methods, copies,
  `match`, C calls.
- **Type arguments of a function call** come from the arguments' types.
  When they disagree, numbers combine as arithmetic does: `largest(3, w)`
  with an `i64` `w` is `largest<i64>`, and `largest(2, 1.5)` is
  `largest<f64>`. When they can't be inferred (`zero<T>(): T`, or
  `Option.None` without a declared type), write them: `zero::<i64>()`,
  `Option::<i64>.None`.
- **`T(x)`** inside a template converts to the type `T` stands for (`T(0)`
  is a zero of any number type).
- **Methods of a generic class are checked only when called:** `List<Point>`
  works even though `List.sort` compares with `<`, as long as `sort` isn't
  called on it. Errors inside a template's code name the instance: "In
  'largest<P>', made here".
- Nesting works (`Box<Box<i32>>`: the `>>` closes both lists).
- Generic definitions can't be `@external`.

### Classes

A class lays out its fields in memory like a C struct: in order, each
aligned to its own size, the whole rounded up to its largest alignment.

```frc
class Vec { public x: i32 = 0; public y: i32 = 0; }   // 8 bytes
class Body { public pos: Vec; public mass: i64 = 1; public next: (Body) = &null; }

let b: Body;                  // a local object (on the stack)
b.pos.x = 3;                  // `.` on an object
let p: (Body) = &b;
p->mass = 10;                 // `->` through a pointer
let list: [Body, 4];          // arrays of objects: list[i].pos.y
let c = b;                    // a copy
c = list[2];                  // copied again
let v = Vec { x: 3 };         // an object literal: y gets its initial value
if c == b => ...              // field by field
```

- Fields: `public name: type;` or `private name: type;`. Any type except
  `null` and `[T]`; a class can contain another class, but not itself
  (use a pointer: `next: (Body)`).
- **Initial values:** `public mass: i64 = 1;` gives the field that value in
  every new object: locals, globals, array elements and objects inside
  objects. It must be an integer constant (or `&null`); an array field
  takes an array literal of constants. Fields without one start at zero in
  globals and undefined in locals, like other variables.
- `.` reaches a member of an object, `->` a member through a pointer.
  Fields can be read, assigned, and have their address taken (`&b.pos.x`).
- `private` members can be used only inside the class's own methods.
- **Object literals:** `Vec { x: 3, y: 4 }` makes an object; fields not
  given get their initial value, or zero. Any expression can be a field's
  value (`Body { pos: Vec { x: k }, tags: [1, 2, 3] }`), and a literal can be
  used anywhere an object can: `let`, assignment, arguments, `return`,
  array literals, and even `Vec { x: 1 }.x`. Private fields can only be
  given inside the class's methods. A global's literal must be constant.
- **Objects are values:** `let c = b;` and `c = b;` copy every byte,
  objects are passed to functions as copies (changes inside don't reach the
  caller), and functions can return them. Use a pointer `(Body)` to share
  one object instead.
- **Comparing:** `a == b` and `a != b` compare two objects of the same class
  field by field (nested objects and array fields included; padding is
  ignored). Other operators don't apply to objects.
- **C functions** (`@external` / `<external>`) take and return objects by
  value following the platform's C rules, so a class whose fields match a C
  struct can be passed to C directly (integer and pointer fields only).
- Classes from every file of a project are visible everywhere.

#### Methods

```frc
class Counter {
    private count: i64 = 0;
    public step: i64 = 1;

    public add(n: i64): i64 {
        count = count + n * step;     // this->count, this->step
        return count;
    }
    public get(): i64 { return count; }
    public addTwice(n: i64): i64 {
        add(n);                       // this->add(n)
        return this->add(n);          // the same, written out
    }
}

let c: Counter;
c.step = 2;
c.add(5);                     // on an object
let p: (Counter) = &c;
p->add(1);                    // through a pointer
```

- A method is `public name(params): type { ... }` (or `private`). Inside
  it, `this` is a pointer to the object it was called on, and a member's
  name alone means that member of `this`: `count` is `this->count`,
  `add(n)` is `this->add(n)`. Locals and parameters come first, then the
  class's members, then globals: a parameter `x` hides the field `x`
  (still reachable as `this->x`). `this` can't be reassigned.
- A method is compiled as an ordinary function named `Class.method` with
  `this` as a hidden first parameter: `c.add(5)` is `Counter.add(&c, 5)`,
  `p->add(1)` is `Counter.add(p, 1)`. The name shows up in `-v` output and
  the assembly (`_Counter.add` on macOS); no source function can have it.
- Fields and methods share one namespace per class. A method may have the
  same name as a function or another class's method.
- Methods can take and return objects like functions: `public add(o: Vec): Vec`.

#### Constructors and destructors: `init()` and `destroy()`

```frc
class File {
    public handle: (null);
    public init(path: str) { handle = fopen(path, "r"); }
    public destroy() { if handle => fclose(handle); }
}

let f = File("notes.txt");   // a new File: its fields, then init("notes.txt")
let g: Counter;              // a class whose init() takes no arguments: runs it
// … f is destroyed when its block ends (or at return / break / continue)
```

- **`init(params)`** runs when an object is made with `Class(args)`, after
  its fields get their initial values. `let p: Class;` runs an `init()` that
  takes no arguments (one that needs arguments makes it an error). A class
  without `init()` can still be made with `Class()`, or with an object
  literal. For a generic class the type arguments come from `init()`'s
  arguments (`Box(4)` is a `Box<i32>`, `Pair(1, 2.5)` a `Pair<i32, f64>`),
  from the expected type (`let b: Box<i64> = Box(4);`), or are written:
  `Box::<i64>(4)`.
- **`destroy()`** runs when a local object goes out of scope: at the end of
  its block, and on `return`, `break` and `continue` out of it, newest
  first. `return p;` of a local moves it to the caller (it isn't destroyed
  there; the caller's variable is).
- Neither is called directly (`p.init()` / `p.destroy()` are errors). Both
  return nothing; `destroy()` takes no parameters. A private `init()` lets
  only the class's own methods make objects.
- **An object with `destroy()` is never copied**, so it's destroyed exactly
  once: `let q = p;`, `q = p;`, passing it by value, and holding it in a
  field, an array or a global are errors (use a pointer `(Class)`). A new
  one must go into a variable or be returned (`File("x").handle` is an
  error).
- Globals of a class with `init()` aren't supported (it would have to run
  before the program).

#### Inheritance

```frc
class Shape {
    public id: i32 = 7;
    private area2: i64 = 0;
    public setArea(a: i64) { area2 = a * 2; }
    public area(): i64 { return area2 / 2; }
}

class Rect inherits Shape {
    public w: i64 = 0;
    public h: i64 = 0;
    public fill() { setArea(w * h); }     // an inherited method, by name
}

fn areaOf(s: (Shape)): i64 { return s->area(); }

let r = Rect { w: 3, h: 4 };              // id is 7: Shape's initial value
r.fill();
areaOf(&r);                               // 12: a (Rect) is a (Shape)
```

- `class Child inherits Parent` gives the child every field and method of
  its parent, and of the parent's parent, and so on. Only one parent per
  class. The parent can be a generic instance (`inherits List<i32>`), and a
  generic class can inherit (`class Named<T> inherits Box<T>`).
- **Layout:** a child's object starts with its parent's whole object (same
  offsets, padding included), then its own fields. A `(Child)` pointer
  converts implicitly to a pointer to any class it inherits from. Nothing
  converts the other way, and objects don't convert by value (`let s: Shape
  = r;` is an error).
- **Methods:** an inherited method is the parent's own function
  (`r.area()` is `Shape.area(&r)`), so it only sees the parent's part of the
  object. A child can't redefine an inherited field, or an inherited method
  that isn't virtual.
- **Private members** are usable only inside the methods of the class that
  declares them, not those of classes inheriting them (`Rect` reaches
  `area2` only through `setArea` and `area`).

#### Virtual methods and `super`

```frc
class Shape {
    public virtual area(): i64 { return 0; }
    public virtual name(): i32 { return 1; }
    public describe(): i64 { return area() * 10 + i64(name()); }   // runs the object's area()
}

class Rect inherits Shape {
    public w: i64 = 0;
    public h: i64 = 0;
    public override area(): i64 { return w * h; }
    public override name(): i32 { return super.name() + 1; }       // Shape's name(), plus one
}

let r = Rect { w: 3, h: 4 };
let s: (Shape) = &r;
s->area();                                // 12: Rect's area, through a (Shape)
r.describe();                             // 122
```

- `public virtual f()` can be replaced in a class that inherits it with
  `public override f()`, which must take the same parameters, return the
  same type and keep the same access (public or private). An override is
  virtual too, so its own children can override it again. `override`
  without an inherited virtual method to replace is an error, and so is
  redefining a virtual method without `override`.
- **Which version runs:** through a pointer (`s->area()`, and a member's
  name alone inside a method, which is `this->area()`), through `@p` or
  `p[i]`, the version of the object's own class, looked up when the call
  runs. On a variable, field or array element (`r.area()`), whose class is
  known exactly, the call goes straight to that class's version.
- **`super.f(args)`**, inside a method of a class that inherits, calls the
  parent's version of `f` (its own or the one it inherits) on the same
  object, without looking it up: an override can build on what it
  replaces. `super` reaches methods only.
- **Objects:** a class with virtual methods (its own or inherited) has a
  hidden 8-byte field, a pointer to its class's table of virtual methods
  (the vtable). The first class in the chain to declare a virtual method
  places it, aligned to 8, after its parent's fields, and every class below
  it uses the same spot. Every new object gets its class's table; copying an
  object sets the copy's table to the copy's class (`let plain: Shape = @s;`
  of a `Rect` is a plain `Shape`). Such classes are no longer laid out like
  the matching C struct.
- While a parent's `init()` runs for a child's object, virtual calls already
  run the child's versions (the object's class is set before any `init()`).

#### Constructors and destructors of children

```frc
class Buffer {
    public size: i64;
    public init(size: i64) { this->size = size; }
    public destroy() { }
}
class Named inherits Buffer {
    public name: str;
    public init(name: str, size: i64) { super.init(size); this->name = name; }
    public destroy() { }              // runs first, then Buffer's
}
class Plain inherits Buffer { }       // Plain(16): Buffer's init()
```

- **`init()`:** a child without its own `init()` is made with its parent's
  (`Plain(16)`). A child's own `init()` runs its parent's first: written as
  `super.init(args);`, which must be its first statement, or added by itself
  when the parent's `init()` can be called without arguments (otherwise it's
  an error to leave out). `super.init` can't appear anywhere else.
- **`destroy()`:** a child's object runs its class's own `destroy()`, then
  its parent's, and so on up to the first class; a class without its own
  just runs its ancestors'. `super.destroy()` is an error.
- Methods with type parameters are inherited, but can't be `virtual`,
  overridden or called with `super`. Other `super` calls can use named
  arguments and defaults.
- `init()` and `destroy()` can't be `virtual` or `override`. A child of a
  class with `destroy()` is never copied either (see above).

#### How objects are passed

Between Fractal functions: an object argument is copied by the caller into
a temporary and its address is passed; a function returning an object
receives, as a hidden first parameter, the address to build the result at.
`let v = make();` and `let v = Vec { ... };` build straight into `v`, without
a copy.

To C functions, the platform's rules:

| | System V (macOS, Linux) | Windows x64 |
|---|---|---|
| argument up to 16 bytes | in one or two integer registers (8 bytes each), or on the stack if not enough are left | 4 or 8 bytes: in a register |
| larger argument | copied onto the stack | the address of a copy |
| result up to 16 bytes | `rax` (and `rdx`) | 4 or 8 bytes: `rax` |
| larger result | built at an address passed as a hidden first argument | the same |

### Statements

```frc
// Compound
{ stmt1; stmt2; }

// Control flow — note the `=>` after if/while conditions
if cond => stmt else stmt
while cond => stmt
for i in 0..n => stmt       // also `for x in values`
loop stmt                   // infinite loop
break;
continue;

// Match: the first arm with an equal value runs (no fallthrough)
match expr {
    1 => stmt;                  // any statement, a { block }, or just `;`
    2, 3 => { stmt; stmt; }     // several values
    else => stmt;               // anything else (optional, last)
};                              // the `;` after `}` is optional

// Return / expression
return expr;
expr;
```

#### match

- The matched value is an integer, a bool or an enum. Each arm's values are
  constants of that type (`Color.Red`, `-1`, `1 << 3`, `true`), and a value
  can appear in only one arm.
- The value is compared with the arms in order, and the first equal one
  runs; then the match ends (no fallthrough). With no equal arm, `else`
  runs, or nothing.
- `break` and `continue` inside an arm belong to the enclosing loop.
- A match on an enum without `else` warns about the values it leaves out
  ("This match doesn't handle Color.Blue"). A match that covers every value
  (an `else`, every value of an enum, or both bools) and returns in every
  arm counts as returning, so a function can end with it.

### Expressions

| Category       | Operators                                   | Status |
| -------------- | ------------------------------------------- | ------ |
| Arithmetic     | `+`  `-`  `*`  `/`  `%`                     | full (integers); `%` has the sign of the left side, like C |
| Bitwise        | `&`  `\|`  `^`  `<<`  `>>`                  | full (integers); `>>` keeps the sign (of an unsigned number it fills with zeros); a shift has its left side's type |
| Pointer arithmetic | `p + n`  `n + p`  `p - n`  `p - q`      | full; `n` counts elements, `p - q` gives elements |
| Comparison     | `==`  `!=`  `<`  `>`  `<=`  `>=`            | full; result is `bool` |
| Logical        | `and`  `or`  `!`                            | full; short-circuit; result is `bool`; any non-zero number or pointer is true |
| Unary          | `-x`  `~x`                                  | full (integers) |
| Assignment     | `=`                                         | full |
| Conversion     | `i32(x)`  `i64(x)`  `bool(x)`  `Color(x)` … | full; see below |
| Compound assignment | `+=` `-=` `*=` `/=` `%=` `&=` `\|=` `^=` `<<=` `>>=` | full; the target is evaluated once; `p += n` moves a pointer |
| Array size     | `a.size`                                    | full; `i64`, read-only |
| Member access  | `obj.field`  `ptr->field`  `obj.m()`  `ptr->m()` | full (fields: read, assign, `&`); `a.size` on arrays |
| Address / Deref | `&name` (address-of)  `@expr` (dereference) | full |
| Null pointer   | `&null`                                     | full; converts to any pointer type |
| `void *`       | `(null)`                                    | any pointer or `str` converts to it, and it to any pointer or `str`; `+ n` / `- n` move by bytes; can't be dereferenced |
| Indexing       | `a[i]`  `p[i]`                              | full; on arrays and pointers, readable and assignable |
| Grouping       | `(expr)`                                    | full |
| Calls          | `name(arg, arg, ...)`                       | full, any number of arguments |
| Literals       | `42`  `"string"`  `true`  `false`           | full; integers beyond 32 bits are `i64` |
| Literals       | `'c'`  `'\n'`                               | full; one byte, a `u8` |
| Literals       | `3.14`  `1e-3`                              | full; an `f64` (`f32(1.5)` for an `f32`) |
| Arrays         | `[1, 2, 3]`  `[[1, 2], [3, 4]]`             | full, as array variable initializers and as call arguments (`sum([1, 2, 3])`) |

**Floats:** `f64` and `f32` support `+ - * /`, comparisons (NaN is unequal
to everything, itself included) and unary `-`; not `%`, bitwise operators or
use as a condition. An integer converts to a float implicitly (`let x: f64 =
1;`, `x * 2`), and `f32` mixes with `f64` as `f64`; a float converts to an
integer only explicitly, rounding toward zero (`i64(x)`). Floats are passed
to and returned from C functions in SSE registers (`printf("%f", x)`,
`sqrt(x)`); `f32` arguments to `...` become `f64`, as in C.

**Small integers:** `i8`, `u8`, `i16` and `u16` take 1 and 2 bytes in
memory (arrays, fields, globals), but like C they become `i32` in arithmetic
and comparisons, so `u8(200) + 100` is 300; storing back wraps
(`let b: u8 = 250; b += 10;` gives 4). Unsigned values widen with zeros.

**Unsigned arithmetic:** `/`, `%`, `>>` and comparisons of `u32` and `u64`
treat their values as unsigned. When an operator's two sides differ, the
wider type wins; between `i32` and `u32` (or `i64` and `u64`) the unsigned
one does, like in C. So with `let u: u32 = 1;`, `u > -1` is false: `-1`
becomes 4294967295.

A character literal `'a'` is the `u8` of that byte. A string's bytes are
`s[i]`, and `str` converts to and from `(u8)` (a `[u8, N]` array converts
to `str`), so text can be read and changed byte by byte.

**Booleans:** `true`, `false`, comparisons and `and` / `or` / `!` are
`bool`. Like C, a bool is 0 or 1 when used as a number (`true + 1` is 2; two
bools keep `==` `!=` `&` `|` `^` as bools), and a number or pointer converts
to `bool` wherever one is expected (`let b: bool = n;` is `n != 0`). Conditions
take a bool, a number or a pointer.

**Conversions:** a type's name followed by a value in parentheses converts
the value: `i32(w)` wraps an `i64` to 32 bits, `i64(n)` sign-extends,
`bool(n)` is `n != 0`, `i32(flag)` is 0 or 1, `i64(p)` is a pointer's
address, `i32(Color.Blue)` is an enum value's number and `Color(2)` makes
an enum value from a number (not checked: it can be outside the enum).
Anything else, like `i32("text")`, `i32(p)` or one enum to another, is an
error. Built-in types: `i8` … `u64`, `bool`, `f32`, `f64`.

Constant expressions (global initializers, field initial values) can use
every operator on literals, and conversions: `const FLAGS: i32 = 1 << 4 | 3;`.

### Loops over ranges and values

```frc
for i in 0..n => total += i;        // 0 to n - 1; 0..=n includes n
for x in values => println($"{x}"); // an array, a slice, or an object
```

The variable is an `i64` (a range) or a copy of each element, and can't be
assigned. The ends of a range are evaluated once. An object works if its
class has `size(): i64` and `operator [](index: i64)`, as `List`, `Deque` and
`StrList` do. `break` and `continue` work as in `while`. Looping over an
array needs no bounds checks.

### Strings with values

`$"{name} is {age}"` makes a string. `{{` and `}}` are the characters.
A plain `"..."` never changes: braces are only special after `$`.

| In braces | Shows |
|---|---|
| `{x}` | a number, `true` / `false`, a string, an enum value's name, a pointer |
| `{x:.2}` | 2 decimals |
| `{x:8}` `{x:<8}` `{x:05}` | at least 8 wide; aligned left; filled with zeros |
| `{n:x}` `{b:c}` `{e:d}` | hexadecimal; a byte as a character; an enum's number |

Written directly in `print` / `println` nothing is allocated, and a string
passed to a library function that only reads it (`streq`, `writeFile`, ...) is
freed after the call. Anywhere else the new string is yours: `free()` it.

### Function values

```frc
fn apply(f: fn(i32): i32, x: i32): i32 { return f(x); }

apply(triple, 5);                          // a function's name
apply(fn(x: i32): i32 { return x + k; }, 5);
list.map(fn(x) => x * 2);                  // types and result known from the call
```

- The type is `fn(i32, str): bool`; without `: T` it returns nothing.
- `fn(x) => value` leaves out parameter types where the call gives them.
- Variables from around it are **copied** when the function is made, and can't
  be assigned inside; to change one, use a pointer to it. Inside a method,
  `this` is a pointer, so fields can change. Objects with `destroy()` and
  `[T]` parameters can't be copied in.
- A function that uses such variables allocates memory for them, unless it's
  only called, or passed to a function that only calls it. That memory isn't
  freed; make such functions outside hot loops.
- C functions take functions that use no variables from around them
  (`qsort(&a[0], 4, 4, compare)`), without floats or objects as parameters.
- Methods can have type parameters too: `public map<U>(f: fn(T): U): List<U>`.

### Slices

`a[1..3]`, `a[..n]`, `a[n..]` and `a[1..=3]` are parts of an array, a slice, a
pointer or a string (a pointer needs an end). A slice is an array argument of any
length (`sum(a[1..3])`), can be looped over, indexed, sliced and asked for its
`.size`, and shares the original's memory. It can't be stored in a variable. A
slice outside its array is an error, at compile time when known, else at run
time (exit code 101).

### `value?`

In a function returning an `Option` or `Result`, `parse(text)?` is the value
inside, or returns the `None` / `Err` to the caller:

```frc
fn sum(a: str, b: str): Option<i64> {
    return Option.Some(tryParseInt(a)? + tryParseInt(b)?);
}
```

It works on any enum with two variants of which one fails: `None`, or one
named `Err`, whose type must be the same in both. It can't be used in the main
file's code or in `defer`.

### `defer`

`defer free(p);` or `defer { ... }` runs at the end of the block it is in,
however the block is left, last one first, together with `destroy()` calls. It
must stand directly in a block and can't `return`, `break` out of it or use `?`.

### Naming the value in `match`

```frc
match shape {
    Circle(r) => println($"radius {r}");
    Empty => ;
}
```

### Operators for classes

```frc
class Vec {
    public x: f64;
    public init(x: f64) { this->x = x; }
    public operator +(o: Vec): Vec { return Vec(x + o.x); }
    public operator -(): Vec { return Vec(-x); }
}
```

`+ - * / % & | ^ << >> == != < <= > >=` (one parameter), `- ! ~` (none),
`[]` (the index) and `[]=` (the index and the value). `!=` uses `==` if it isn't
defined, and `a += b` uses `+`.

### Default and named arguments

`fn box(width: i32, height: i32 = 1, label: str = "")` can be called as
`box(4)` or `box(4, label: "x")`. Arguments run in the order of the parameters.
Defaults can use global names only.

### Contracts

`fn half(n: i32 where n > 0): i32`, also in `expects`. A call that breaks the
condition with values known at compile time is an error. Otherwise it is
checked when the function starts: `main.frc:2:22: 'half' requires n > 0 (for
'n')`, exit code 103. The compiler relies on it: with `where i >= 0 and i <
a.size`, `a[i]` needs no check of its own. `--no-contracts` leaves the checks out.

### Units

```frc
let d: f64<m> = 100.0;
let t: f64<s> = 9.58;
let v = d / t;                 // f64<m/s>
let g: f64<m/s^2> = 9.81;
```

Any name is a unit. `+ -` and comparisons need the same unit, `*` and `/`
combine them, and a number written out takes the unit that is needed.
`f64<m>(x)` gives a plain value a unit, `f64(d)` removes it. A conversion
between units doesn't scale: divide by a constant, `const KM: f64<m/km> = 1000.0;`.
Units exist only while compiling; they cost nothing at run time.

### Constants and number literals

Constants can use other constants, in any order, also as array sizes
(`const SIZE: i32 = ROWS * COLS; let a: [i32, SIZE];`). Numbers can be written
`0xFF` and `1_000_000`.

### Examples

`example square(3) == 9;` inside `<define>` states something that must hold.
`Fractal test` runs them after the [tests](#tests) and shows what didn't; other
builds only check that they compile. Each one that ends the program (a failed
bounds check, a `panic`) counts as failed and the rest still run. Use an example
for one line that shows what a function does, and a test for anything longer:

```
$ Fractal test math.frc
test "adds negative numbers" ... ok

1 passed, 0 failed
FAILED  math.frc:9: example square(3) == 10
        got 9, expected 10
1 of 2 examples hold
```

All examples run in one process, so they share globals; each test has its own.

### Semantic rules

- Functions and classes may be used before they are defined.
- Variables must be defined before use (global constants in any order).
- `const` variables must be initialized and cannot be assigned to.
- A function with a return type must `return` on every path; falling off the
  end is an error. (`loop` without a `break` counts as never ending.)
- Global variables are initialized with a constant: a number, bool, enum value
  or `&null`, or an expression of constants. Strings aren't possible.
- `if` / `while` conditions, `and`, `or` and `!` take numbers or pointers.
- Arithmetic takes numbers; mixed `i32` / `i64` operands widen to `i64`. As in
  C, a signed and an unsigned number of the same size are both treated as
  unsigned (so `u32(1) > -1` is false). `n >= 0` and `n < 0` on an unsigned
  number give a warning: they never change.
- A definition marked `@internal` can only be named in its own file. Other
  files can still use what that file shares, also when it is made with the
  internal one.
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
- An array literal can be a call's argument for an array or pointer
  parameter: `sum([1, 2, 3])`, `listOf([2.5, 1.5])`. Its elements take the
  parameter's element type, and the caller builds it in a temporary for that
  call (a callee that changes it changes only that copy). Elsewhere in an
  expression (`1 + [2]`) it's still an error.
- An array converts to a pointer to its first element: pass `a` where a
  `(i32)` is expected. Arrays are copied by `let b = a;` and `a = b;` (sizes
  must match; a `[T]` parameter, whose size is only known at run time, can't
  be copied), and `a = [1, 2, 3];` assigns a literal. Arrays can't be return
  values (wrap one in a class to return it).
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

Operator precedence (highest first): member access → unary → `* / %` →
`+ -` → `<< >>` → `&` → `^` → `|` → relational → equality → `and` → `or` →
assignment. Unlike C, the bitwise operators bind tighter than comparisons:
`x & 1 == 0` is `(x & 1) == 0`.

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
debugging). Temps holding floats that aren't needed across a call live in
`xmm2`-`xmm15` (Windows: `xmm2`-`xmm5`).

#### The optimizer

Between the two, `IR::optimize` (`Fractal/IR/Optimizer.cpp`) rewrites the IR:

- **Values:** constants and copies are propagated, expressions folded and
  simplified (`x * 8` is a shift, `x % 2 == 0` a bit test), repeated
  computations and loads done once, unused results dropped. Globals nobody
  writes count as constants.
- **Control flow:** branches with a known outcome, jumps to jumps and
  unreachable code disappear.
- **Objects:** a local object whose address isn't needed becomes one temp per
  field, so it can live in registers.
- **Calls:** functions of up to about 24 IR instructions, or 120 when called
  from one place, are inlined; `return f(...)` inside `f` becomes a loop.
- **Loops:** the condition is tested at the bottom, and what doesn't change
  between iterations is computed before the loop.
- **Addresses:** `base + index * scale + offset` is folded into the load or
  store. Failed bounds checks move to the end of the function.

The code generator then divides by constants with multiplications and shifts,
and leaves out the stack frame of functions that don't need one.

`--no-optimize` turns the optimizer off, and so does `-g`. Inlined code
carries the line of the call it replaced, and a function whose calls were all
inlined isn't in the output, so use `--no-optimize` to compare the assembly
with the source line by line. The IR as built, before optimizing:

```
fn sum(t0.p:i64, t1.n:i32):
    ; line 3 main.frc
    t2.total:i32 = 0
    ; line 4 main.frc
    t3.i:i32 = 0
    ; line 5 main.frc
.While1:
    t4:i32 = t3.i < t1.n
    if t4 == 0 goto .EndWhile2
    ; line 6 main.frc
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

A function value is the address of a record: the function's code address, then
the variables it copied. Calling one is a `call` through that address, with the
record as a hidden argument.

#### Source line markers

Every IR instruction records the line of the statement it came from. The IR
listing and the generated assembly show `; line N file` wherever the line
changes, so a tool (or a person) can match instructions to source lines:

```nasm
_sum:
    ; line 2 lib/math.frc     ; the definition: prologue and parameter moves
    push rbp
    ...
    ; line 5 lib/math.frc
.While1:
    cmp rcx, rbx
    jge .EndWhile2
    ; line 6 lib/math.frc
    ...
```

The file is the path relative to the project's `SourcePath`, with `/`
separators (for `Fractal -f file.frc`, just the file name); everything after
the line number and one space is the path. Each function's code comes from
one file, so a marker's file only changes between functions.

A statement's line is where it starts. Code a statement emits after its
body belongs to the statement again: a `while` loop's jump back and an
`if`'s end label show the `while` / `if` line. Generated code without a
source line (the bounds-check error handler) has no markers.

### Sequence (build system)

`Sequence` (`Fractal/Sequence/`) is the project layer that:

1. Reads `build_config.json` and finds every `.frc` file under `SourcePath`
2. Lexes and parses each file on its own, then `combineFiles`
   (`Fractal/Parser/CombineFiles.cpp`) merges them into one program and turns
   each file's top-level code into a function (`main` for the main file)
3. Drives analyzer → codegen → emitter on that program
4. Writes `<BuildPath>/intermediate/<Name>.asm`
5. Shells out to `nasm -f {elf64|macho64}` then `gcc` to assemble and link
6. Collects every diagnostic, including failed `nasm`/`gcc` runs (their
   output becomes the error's `detail`), and prints them once at the end as
   text or JSON

`Fractal run` and `Fractal test` (`Harness.cpp`) add a generated file to the
program, which reads the arguments and calls the file's code, or runs the
examples, and build it in a temporary folder.

---

## Standard library

With `--std`, or `"Std": true` in `build_config.json` (new projects have it),
the files in [`std/`](std) are compiled with the program:

- **[`std/c.frc`](std/c.frc)**: only an `<external>` section, declaring the C
  functions a program commonly needs, once: `printf` / `fprintf` /
  `snprintf` / `scanf` (with `...`), `puts`, `putchar`, `getchar`, files
  (`fopen`, `fdopen`, `fgets`, `fputs`, `fread`, `fwrite`, ...), memory
  (`malloc`, `calloc`, `realloc`, `free`, `memcpy`, `memset`, ...), strings
  (`strlen`, `strcmp`, `strcpy`, `strcat`, `strdup`, `strstr`, ...),
  conversions (`atoi`, `atoll`, `strtoll`), `abs` / `llabs`, `rand` /
  `srand`, `exit`, `getenv`, `system`, `time`, `timespec_get`, `ctype.h` and
  `math.h` (`sqrt`, `pow`, `sin`, `floor`, `fmod`, ...).
- **[`std/std.frc`](std/std.frc)**: printing, errors, math, randomness, time.
- **[`std/strings.frc`](std/strings.frc)**: string functions,
  `StringBuilder`, `StrList`, characters.
- **[`std/collections.frc`](std/collections.frc)**: `Option`, `Result`,
  `Pair`, `Triple`, `List`, `Stack`, `Queue`, `Deque`, `Map`, `Set`, `StrMap`,
  `StrSet`, `I64List`, hashing.
- **[`std/io.frc`](std/io.frc)**: reading input, standard error, files.
- **[`std/arrays.frc`](std/arrays.frc)**: sums, sorting and searching for
  arrays of any length and type.

| Area | What it has |
|---|---|
| Printing | `print`, `println`, `printInt`, `printlnInt`, `printFloat`, `printlnFloat`, `printBool`, `printlnBool`, `printChar`, `newline`; `eprint`, `eprintln` (standard error) |
| Errors | `panic(message)` (prints `panic: …` to stderr, exits with 1), `assert(condition, message)` |
| Math | `min`, `max`, `clamp`, `absolute`, `between`, `swap(&a, &b)` (generic: any number type); `sign`, `power`, `gcd`, `lcm`, `isqrt`, `isPrime`, `isEven`, `isOdd`, `factorial`, `fibonacci`, `digitCount`; `pi`, `toRadians`, `toDegrees`, `lerp`, `approxEqual`, `roundTo`; `sizeOf::<T>()` |
| `Option<T>` | `enum Option<T> { Some(T), None }` with `isSome`, `isNone`, `unwrap`, `unwrapOr`, `expect`, `mapOption` |
| `Result<T, E>` | `enum Result<T, E> { Ok(T), Err(E) }` with `isOk`, `isErr`, `unwrapOk`, `unwrapErr`, `okOr`, `okValue`, `mapResult` |
| `Pair<A, B>`, `Triple<A, B, C>` | `Pair(1, "one")`: fields `first`, `second` (`third`); `swapped()` |
| `List<T>` | a growable list: `push`, `pop`, `get`, `set`, `at` (an element's address), `first`, `last`, `insert`, `removeAt`, `remove`, `swap`, `indexOf`, `lastIndexOf`, `contains`, `countOf`, `sum`, `smallest`, `largest`, `reverse`, `sort` (quicksort), `isSorted`, `binarySearch`, `shuffle`, `fill`, `extend`, `copy`, `slice`, `dedup`, `equals`, `truncate`, `reserve`, `data`, `list[i]`; with a function: `each`, `map`, `filter`, `reduce`, `find`, `any`, `all`, `sortBy` (keeps the order of equal values), `size`, `isEmpty`, `clear`, `release`; `listOf(array)`, `range(start, end)` |
| `Stack<T>`, `Queue<T>`, `Deque<T>` | `push` / `pop` / `peek`; a deque: `pushFront`, `pushBack`, `popFront`, `popBack`, `front`, `back`, `get` (a ring buffer) |
| `Map<K, V>`, `Set<T>` | hash tables for keys that are numbers, bools, characters, enums or pointers: `set`, `get` (an `Option`), `getOr`, `entry(key, initial)` (the value's address: `@counts.entry(k, 0) += 1;`), `map[key]` (panics if missing), `map[key] = value`, `each(fn(key, value))`, `has`, `remove`, `keyList`, `valueList`, `entries` (pairs); a set: `add`, `has`, `remove`, `items` |
| `StrMap<V>`, `StrSet` | the same with text keys (compared by their text; the map keeps its own copies) |
| Strings | `streq`, `startsWith`, `endsWith`, `contains`, `indexOf`, `lastIndexOf`, `indexOfChar`, `lastIndexOfChar`, `countOf`, `concat`, `repeat`, `prefix`, `substring`, `replace`, `split`, `lines`, `words`, `toUpper`, `toLower`, `capitalize`, `trim`, `trimStart`, `trimEnd`, `padLeft`, `padRight`, `reverseStr`, `isBlank`, `equalsIgnoreCase`; `intToStr`, `floatToStr`, `boolToStr`, `charToStr`, `parseInt`, `parseFloat`, `tryParseInt` / `tryParseFloat` (an `Option`); new strings: `free()` them |
| Characters | `isDigit`, `isLetter`, `isAlphanumeric`, `isWhitespace`, `isUpper`, `isLower`, `toUpperChar`, `toLowerChar` |
| `StringBuilder` | `append`, `appendLine`, `appendInt`, `appendFloat`, `appendBool`, `appendChar`, `appendRepeated`, `length`, `isEmpty`, `toStr`, `toOwned`, `clear`, `release` |
| `StrList` | a list of strings it owns: `push`, `pushCopy`, `pop`, `get`, `set`, `size`, `isEmpty`, `indexOf`, `contains`, `join`, `sort`, `reverse`, `clear`, `release` |
| `I64List` | a growable list of integers (`List<i64>` does the same) |
| Input | `readLine(): Line` (`enum Line { Text(str), End }`), `readInt()`, `prompt(message)` |
| Files | `readFile` (an `Option<str>`), `readLines`, `writeFile`, `appendFile`, `fileExists`, `deleteFile` |
| Random, time | `randomInt(low, high)`, `randomFloat()`, `randomBool()`, `seedRandom()`, `seedRandomWith(seed)`, `now()`, `millis()`, `Stopwatch` |
| Arrays | `arraySum`, `arrayMin`, `arrayMax`, `arrayIndexOf`, `arrayContains`, `reverseArray`, `fillArray`, `sortArray`, `isSortedArray`, `binarySearchArray` (any element type); `eachOf`, `mapArray`, `reduceArray`, `sortArrayBy`; `sumI32`, `sumI64`, `sortI32`, `sortI64` |
| C types | `class File { }`, C's `FILE`, used as `(File)` |

```frc
let counts: StrMap<i64>;
let ws = words("the cat and the dog");
for w in ws => @counts.entry(w, 0) += 1;
println($"{counts["the"]}");              // 2

let scores = listOf(values);               // values: an array
scores.sort();
match tryParseInt("42") {
    Some => ...
    None => ...
}
```

- **Containers own memory:** call `release()` when done. They have no
  `destroy()`, so they can be copied (the copy shares the memory), kept in
  fields, arrays and globals, and returned.
- **Methods are checked per type when used**: `List<T>.sort()` needs `<` on
  `T`, `indexOf` needs `==`, `sum` needs `+`.
- **`Map` keys are hashed by their bytes:** use `StrMap` / `StrSet` for
  text; a `str` key in a `Map` is found by its address, not its text.

- A program contains only the library code it uses: library functions it
  never reaches, C functions nothing calls and their strings are left out.
  A hello world built with `--std` is the same size as one without it.
- The library's names are taken: a program defining `println` gets
  "Function 'println' is already defined" with a note pointing at the
  library. Build without `--std` to use your own.
- The library is found at `--std-path <dir>`, else `$FRACTAL_STD_PATH`, else
  the `std/` folder of the source tree the compiler was built from. It's
  `c.frc` and `std.frc` (both required), then every other `.frc` file in the
  folder. `Fractal --std-files` prints them, one per line (for editors).
- Library files can only contain definitions (no top-level code).

Two language features exist mostly for the library:

- **`...`**: a C function in `<external>` can end its parameters with `...`
  (`fn printf(format: str, ...): i32;`). Calls then take any number of
  further numbers, bools and enums (as `i32`), pointers and strings, as in
  C. Fractal functions can't use it.
- **`(null)` is `void *`**: see the Expressions table. `malloc` returns one,
  so `let p: (i64) = malloc(64);` and `let s: str = malloc(16);` work, and
  `free` takes any pointer or string.

---

## Repository layout

```
Fractal-1/
├── CMakeLists.txt
├── CMakePresets.json
├── std/                          # the standard library (--std)
│   ├── c.frc                     # C functions, as <external> declarations
│   └── *.frc                     # Fractal code built on them
├── Fractal/                      # compiler source
│   ├── Fractal.cpp               # CLI entry point
│   ├── Common.h, Utilities.*     # shared helpers
│   ├── Lexer/                    # tokens, lexer, language types
│   ├── Parser/                   # AST nodes, Pratt parser, merging files
│   ├── Types/                    # language types
│   ├── Analysis/                 # semantic analyzer, bounds-check elimination
│   ├── IR/                       # three-address IR, optimizer, performance notes
│   ├── CodeGeneration/           # x86-64 code generator, register allocator
│   ├── CodeEmission/             # NASM assembly emitter
│   ├── Sequence/                 # project / build orchestration, run and test
│   └── Error/                    # error reporting
├── Tests/                        # test suite: ctest -j 6
└── Test/
    ├── build_config.json         # example project config
    └── src/test.frc              # example source
```

---

## License

MIT — see [LICENSE](LICENSE).
