# Changes: bug-fix and hardening pass

This pass fixes every problem found in the project review, adds pointer
arithmetic, and starts on the larger design changes. Changes were kept as small
as possible: no files were restructured, and every existing test still passes.

**Tests: 48 → 86, all passing.** Every bug below has a regression test. Each new
end-to-end program returns the wrong value or crashes on the compiler from
before this pass.

It builds on the uncommitted work in progress that was in the tree (the
`NullPointer` node, `&null` syntax and `getCommonPointerType`), which is now
finished.

---

## 1. Build fix

| Problem | Fix |
|---|---|
| `tryCast` contained an unfinished line (`if(std::static_pointer_cast<>)`), so the tree did not compile. | Finished it: a pointer converts to the same pointer type, and `&null` converts to any pointer type (through `getCommonPointerType`). |

## 2. Wrong-code and crash fixes

| Symptom (before) | Cause | Fix | Test |
|---|---|---|---|
| `sub2(id(10), id(3))` returned 0 instead of 7. | Arguments were loaded into their registers one by one, so a later argument that was itself a call overwrote an earlier one. | `visit(Call)` evaluates all arguments into stack slots first, then loads the registers just before the `call`. | `nested_call_args` |
| `one() < two()` was false. | Both call results were the same `eax` operand (`cmp eax, eax`). | Call and division results are copied to a stack slot right away (`spill()`). Comparisons also spill both sides. | `compare_calls` |
| `let b: i64 = a;` followed by another use of `a` crashed with a segfault. | `CastExpression` called `setSize()` on the variable's shared operand, so `a` was later written as 8 bytes and overwrote the saved `rbp`. | Cast no longer touches the inner operand; legalization handles widening and narrowing. Operands are now immutable (see §5). | `cast_keeps_variable` |
| `2 or 0` was false. | `or` compared each side with `1`. | Compares with `0` and jumps on non-zero. | `logical_or_nonzero` |
| `!0` was 0. | Codegen had no case for `!` and just copied the value. | `!x` emits `cmp x, 0` / `sete`. | `logical_not` |
| 64-bit `/` crashed with SIGFPE. | Always emitted `cdq`. | Emits `cqo` for 64-bit division (`CdqInstruction` now has a size). | `div_i64` |
| A global `let g = 7` read as garbage (208). | Globals got a stack slot outside any function and were never emitted. | Globals are emitted to `.data` and addressed as `[rel symbol]` (new `GlobalOperand`). | `globals` |
| Integer literals above 2³¹ crashed the compiler. | `std::stoi` threw. | `std::stoll` inside a try/catch reports "Integer literal is out of range" for values beyond 64 bits. Literals that don't fit in 32 bits are typed `i64`. Float literals are guarded the same way. | `mul_i64_large_literal`, parser test |
| `[i32, x]` crashed the compiler. | `std::stoi` on a non-number. | Reports "Expected a positive integer array size". | parser test |
| i64 `+ - *` between two stack values lost the upper 32 bits. | Scratch registers R10 and R11 defaulted to 32-bit. | The scratch register takes the operand's size. | `mul_i64_large_literal` |
| Immediates larger than 32 bits produced instructions that don't exist (`mov [mem], imm64`, `add …, imm64`, …). | x86 only accepts 32-bit immediates outside `mov reg, imm64`. | `validateImmediate()` loads large constants into R10 first (in `mov`, `add`, `sub`, `imul`, `cmp` and `push`). | `globals` |
| The stack could be misaligned at `call`, so libc functions could crash. | The frame size was not rounded, and call padding depended on whether the argument count was even. | The frame is rounded up to 16 bytes. Padding is added only for an odd number of stack arguments. | `printf_aligned`, `stack_arguments` |
| On Windows, stack arguments and shadow space were in the wrong order, and the callee read stack parameters from the wrong offset. | Shadow space was reserved before pushing arguments, and the callee ignored it. | Order is now: align, push stack arguments, load registers, reserve shadow space, `call`. The callee reads stack parameters from `[rbp + 16 + 32 + …]` on Windows. | (not tested on Windows) |
| Variadic C functions (`printf`) on macOS read garbage from `al`. | `al` must hold the number of vector registers used. | Emits `mov eax, 0` before every call on macOS. | `printf_aligned` |
| Comparing an `i64` or a pointer only compared the low 32 bits when the left side was loaded into a register. | `validateCmp` used a 32-bit `eax`. | The scratch register takes the comparison's size. | `pointer_arithmetic` |
| 8-bit and 16-bit registers printed as `ax` / `r10`. | `getRegister` had no case for those sizes. | Correct names for every size (`al`, `ax`, `dil`, `r10b`, `r10w`, …). | — |
| A program using an unsupported feature was still assembled and linked. | The pipeline ignored errors reported during code generation. | `compilePipeline` stops and prints the errors. | — |
| Unknown variables in codegen silently became null operands. | `m_localVarMap[name]` inserted an empty entry. | `lookupVariable()` checks locals then globals and reports an internal error. | — |
| `extern _printf, ` had a trailing comma (NASM warning). | | The extern list is now comma-separated without one. | — |

## 3. Language rules now checked by the semantic analyzer

| Rule | Before | Now |
|---|---|---|
| Functions and classes may be used before their definition. | "Undefined name" | Pass 1 declares every class name and function signature before any body is analyzed. Recursion and mutual recursion work. |
| `const` | Parsed, never enforced. | Assigning to a const is an error; a const needs an initializer. |
| `f() = 1` | Accepted. | "Cannot assign to non-lvalues". |
| Function with a return type that can fall off its end | Silently returned 0. | Error: "does not return a value on every path". `if`/`else` must return in both branches. A `loop` with no `break` counts as never ending. |
| Unknown type names (`let x: Foo`) | Accepted. | "Unknown type 'Foo'" (unless `Foo` is a defined class). |
| `if` / `while` conditions | Any type. | Must be a number or a pointer. |
| Arithmetic and unary `-` `~` | Any two values of the same type (e.g. `"a" + "b"`). | Numbers only. |
| `and` / `or` / `!` | Same as arithmetic. | Numbers or pointers, result `i32`. |
| Comparisons | Result typed as the left operand. | Result is `i32` (0 / 1), produced as a full 32-bit value. |
| Global initializers | Anything (and never emitted). | Must be an integer constant (`42`, `-1`, `~0`, `&null`). |
| `@external let x` | — | Declares an external variable; an initializer is an error. |
| `@internal` definitions | Dropped by both the analyzer and codegen. | Analyzed and generated like normal definitions. |
| Statements outside `<define>` | Analyzed, silently never compiled. | Warning: "checked but not compiled; put executable code inside fn main()". |

## 4. New feature: pointer arithmetic

| Expression | Type | Meaning |
|---|---|---|
| `p + n`, `p - n` | `(T)` | Moves `p` by `n` elements (`n` × size of `T` bytes). |
| `n + p` | `(T)` | Same as `p + n`. |
| `p - q` (same `(T)`) | `i64` | Distance in elements. |
| `p == q`, `p < q`, … | `i32` | Allowed between compatible pointers, including `&null`. |
| `p + q`, arithmetic on `&null` | — | Error. |

How it works: the analyzer stores `leftScale`, `rightScale` and `resultDivisor` on
the `BinaryOperation` node and casts the integer operand to `i64`. Codegen
multiplies the integer by the element size (or divides the byte distance) and
uses the same size table as the analyzer, `typeSize()` in `Types/Type.h`.
`@(p + 1)` therefore already works. Making `p[i]` mean `@(p + i)` is the
natural next step for arrays.

## 5. Design changes started ("what I'd do differently")

| Item | Status |
|---|---|
| **Immutable IR operands.** | Done. `OperandPtr` is now `shared_ptr<const Operand>`, operand fields are `const`, and `setSize()` is gone. The compiler now rejects the kind of shared-operand mutation that caused the cast crash. |
| **Shared fundamental types.** | Done. `fundamental(BasicType)` returns one cached instance per basic type instead of allocating a new one for every literal or type. |
| **Two-pass semantic analysis.** | Done (§3). |
| **Legalization that repeats until nothing changes.** | Done. Validation repeats until a pass inserts nothing, instead of running exactly twice. Every validator was made idempotent (running it again changes nothing; e.g. sign-extension into a register no longer inserts a redundant `mov rax, rax`). An iteration cap reports an internal error instead of looping forever. |
| **One shared type-size table.** | Done. `typeSize()` in `Types/Type.h` is used by both the analyzer and codegen. |
| **Parser error recovery.** | Done. After an error the parser skips ahead to the next statement or definition boundary and continues. Follow-up errors caused by the first one are suppressed until then. One compile now reports several independent errors. |
| **Source positions on every error.** | Done. `@` / `&` nodes carry their position; index and condition errors point at the code. Messages without a location no longer print a stray `0:0: ^` line. |
| **Regression tests, including programs that must fail.** | Done: 13 end-to-end programs, 22 analyzer tests, 3 parser tests. |
| **Three-address IR between the AST and x86, plus register allocation.** | Not started. This is the next large step: it would replace the fixed scratch registers (AX, R10, R11) and the "every value lives on the stack" strategy. The `spill()` helper is the stop-gap until then. |

## 6. Smaller cleanups

- Compiler warnings: none left (sign-compare warnings in the lexer fixed).
- `TempOperand::stackOffest` renamed to `stackOffset`.
- `ErrorHandler` gained `errorCount()` / `warningCount()` (used by tests).
- `m_saveMode` in the analyzer was never set. It now marks `@external`
  definitions (no body or initializer to check).
- README: the language reference described features that are not parsed
  (`%`, `+=`, bitwise operators, `true`/`false`) and said top-level statements
  act as `main`. It now has a status column per feature and a
  "Semantic rules" section.
- `Test/src/test.frc` and the `create` project template: the comment now says
  execution starts at `fn main()`. The test program now declares
  `printf(fmt: str, value: i32)` and calls it with a format string; it
  previously passed an integer as the format.

## 7. Files changed

| File | What changed |
|---|---|
| `Fractal/Types/Type.h` | `fundamental()`, `typeSize()`, `isScalarType()`, `isFundamental()`; null-safe `isNumType` / `isPointerType`. |
| `Fractal/Parser/Nodes.h` | Positions on `DereferenceExpression` / `AddressOfExpression`; pointer-arithmetic fields on `BinaryOperation`; `VariableDefinition::constantValue`. |
| `Fractal/Parser/Parser.{h,cpp}` | Error recovery (`reportError`, `synchronize`); `parseInteger()`; array-size check; node positions. |
| `Fractal/Analysis/SemanticAnalyzer.{h,cpp}` | Declaration pass, type and const checks, return-path check, operator checks, pointer arithmetic, finished `tryCast`, constant global initializers. |
| `Fractal/CodeGeneration/Instructions.h` | Immutable operands, `GlobalOperand`, `IntegerConstant::fitsImm32()`, `CdqInstruction` size. |
| `Fractal/CodeGeneration/CodeGenerator.{h,cpp}` | Call lowering, `spill()`, globals, `!`, `or`, comparisons, `cqo`, pointer arithmetic, frame alignment, repeated validation, immediate and scratch-size fixes. |
| `Fractal/CodeEmission/IntelCodeEmission.{h,cpp}` | Register names for every size, `[rel symbol]` operands, `.data` globals, `cqo`, extern list. |
| `Fractal/Sequence/Sequence.cpp` | Stop on codegen errors; template comment. |
| `Fractal/Error/{Error.h,Error.cpp}` | Error/warning counts; no location line for position-less messages. |
| `Fractal/Lexer/Lexer.cpp`, `Fractal/Common.h` | Warning fixes; `<cstdint>`. |
| `Tests/…` | New programs and test cases (§5). |
| `README.md`, `Test/src/test.frc` | Documentation (§6). |

## 8. Known limitations and suggested next steps

1. **Arrays:** lower `[T, N]` locals and `[a, b, c]` literals, and make `a[i]`
   / `p[i]` mean `@(p + i)`.
2. **Three-address IR and register allocation** (§5).
3. **Windows:** the calling-convention changes follow the Win64 ABI but have
   only been tested on macOS.
4. **Unsigned types** are treated as signed (`movsx`, `idiv`, signed `setcc`).
5. **Not parsed yet:** `%`, bitwise `& | ^`, compound assignment, `true` / `false`.
6. **Address-of** works only on named variables (`&x`), not on `&@p` or members.

---

# Changes: diagnostics and error handling

Every message the compiler can produce was triggered with a small program
(about 45 cases) and checked for where it points. A new test runs 30 of those
programs and fails if any error is reported without a source location.

**Tests: 86 → 98, all passing.**

## 1. Missing or wrong locations

| Message | Before | Now |
|---|---|---|
| "Expected expression" | Pointed at the token *after* the bad one (e.g. at `!` in `<!define>`). | Points at the bad token and names it: "Expected an expression, found ';'". |
| Missing `}` before `<!define>` | "Expected expression" on the `<!define>` line. | "Expected '}' to close the block opened on line 2, found '<!define>'". |
| Missing `;` | Pointed at the start of the next token, often on the next line. | Points just after the previous token (like clang). |
| Errors at end of file | Printed an empty source line with `N:0:`. | Prints "(end of file)". |
| `fn` / `class` outside `<define>` | "Expected expression", then follow-up errors from the body. | "'fn' definitions must be inside <define> ... <!define>"; the body is skipped. |
| Wrong argument type | Pointed at the function name. | Points at the argument: "Argument 1 of 'f' must be 'i32', got 'str'". |
| Wrong initializer type | "Initializer Expression does not match the variable's type" at the name. | "Cannot initialize 'x' of type 'i32' with a value of type 'str'" at the value. |
| Wrong return type | Pointed at `return`. | Points at the returned value. |
| Assigning to a non-variable | Pointed at `=`. | Points at the left side, with a message explaining what can be assigned. |
| Non-constant global initializer | Pointed at the name. | Points at the initializer. |
| Statements outside `<define>` (warning) | No location. | Points at the first such statement. |
| Array literals in codegen ("not implemented") | No location. | Points at the `[` (new `ArrayList::position`). |
| Missing source file | "No valid file specified." | "Source file '<path>' does not exist". |

## 2. Underline ranges

Token positions are now half-open ranges `[startIndex, endIndex)`
everywhere, so the `^~~~` underline covers exactly the token:

- Numbers and strings were underlined one character short (the closing
  quote was never included).
- Single-character tokens had an empty range.
- Escape-sequence errors underline `\q`; an unterminated string underlines
  the whole literal.
- Expression statements and array elements end at their last token, not
  the following `;` / `,`.

## 3. Error handling

| Change | Detail |
|---|---|
| The analyzer keeps going after an error. | Recovery happens per top-level definition: a file with three broken functions reports three errors instead of one. A global with a bad initializer is still declared (when its type is written), so functions using it do not produce follow-up "Undefined name" errors. |
| The lexer keeps going after an error. | All unknown characters are reported in one run (the lexer now skips the bad character instead of stopping). |
| The parser reports fewer follow-up errors. | An unknown decorator no longer cascades; the parser reports it and keeps parsing the definition it decorates. A decorator with no definition after it is an error instead of a null node. |
| Output format | Locations are printed as `file:line:column` with a 1-based column, so terminals and editors can jump to them. |
| Summary line | "2 errors and 1 warning generated." Warnings are now also shown when the build succeeds. |
| stderr | Diagnostics go to stderr. ANSI colors are used only when stderr is a terminal. |
| No crashes while printing | Highlight ranges are clamped to the source line (they could previously underflow and throw from `substr`). |
| `build_config.json` | Malformed JSON or a missing key used to crash with an uncaught exception. It now prints the problem and the expected keys. |
| Type names in messages | Use the source syntax: `str`, `char`, `null` (were `String`, `Char`, `Null`). |
| Clearer wording | e.g. "'x' is not a function", "'f' expects 1 argument, but got 2", "Can only take the address of a variable", "Unknown decorator '@foo' (expected @external or @internal)", "Class members must start with 'public' or 'private'". Fixed the "Unkown" typo. |

New API: `ErrorHandler::outputSummary()`, `errors()`, `clearErrors()` (was
declared but never defined); `Parser::previous()`, `Parser::atDefineEnd()`.

## 4. Files changed

`Fractal/Error/Error.{h,cpp}`, `Fractal/Lexer/Lexer.cpp`,
`Fractal/Parser/{Parser.h,Parser.cpp,Nodes.h}`,
`Fractal/Analysis/SemanticAnalyzer.cpp`,
`Fractal/CodeGeneration/CodeGenerator.cpp`, `Fractal/Sequence/Sequence.cpp`,
`Fractal/Types/Type.h`, `Tests/test_{lexer,parser,analyzer}.cpp`.

## 5. Still without a location (by design)

- "Internal error: instruction legalization did not converge": a compiler
  bug, not tied to user code.
- Build-system errors (missing `build_config.json`, failed `nasm` / `gcc`
  commands): not about a source position.

---

# Arrays and indexing

Fixed-size arrays now compile end to end, together with indexing on arrays
and pointers.

**Tests: 98 → 128, all passing** (9 end-to-end programs, 20 analyzer tests,
1 parser test).

## Language

```frc
let a: [i32, 5] = [1, 2, 3, 4, 5];   // sized, initialized
let b = [10, 20, 30];                 // type and size inferred: [i32, 3]
let c: [i64] = [1, 2];                // size inferred: [i64, 2]
let buf: [i64, 16];                   // uninitialized (globals: zero-filled)
let m: [[i32, 3], 2] = [[1, 2, 3], [4, 5, 6]];

a[i + 1] = a[0] * 2;                  // read and write elements
m[1][2] = 0;                          // nested indexing
let p: (i32) = &a[2];                 // address of an element
let q: (i32) = a;                     // array -> pointer to first element
sum(a, 5);                            // fn sum(p: (i32), n: i32): i32
q[3] = 7;                             // pointers index too: @(q + 3)
```

## Rules (checked by the semantic analyzer)

| Rule | Error message |
|---|---|
| Index must be an integer; it is widened to `i64`. | "Array index must be an integer, got 'str'" |
| Only arrays and pointers can be indexed. | "Cannot index a value of type 'i32'; …" |
| Constant out-of-range index on a sized array. | "Index 3 is out of bounds for an array of 3 elements" |
| A literal's length must match the declared size. | "Array literal has 2 elements, but 'a' has 3" |
| Elements must convert to the element type. | "Cannot store a value of type 'str' in 'a', whose elements are 'i32'" |
| An inferred literal needs one element type; numbers widen to the widest. | "Array elements must all have the same type: …" |
| An array without a size needs a literal initializer. | "Array 'a' needs a size, e.g. [i32, 10], …" |
| Array literals only initialize array variables. | "Array literals can only initialize array variables …" |
| Arrays are not copied or assigned as a whole. | "Arrays cannot be copied; …" / "Arrays cannot be assigned as a whole; …" |
| Arrays are not parameters or return values (use pointers). | "Parameter 'a' cannot be an array; use a pointer '(i32)' …" |
| Global array initializers must be integer constants. | "Global variable 'a' must be initialized with an integer constant" |

`[T, N]` converts to `(T)` (same element type) wherever a value is
converted: arguments, initializers, assignments and returns.

## Code generation

- **Storage.** A local array is a block of `N × element size` bytes on the
  stack, with its first element 8-byte aligned. A global array is emitted to
  `.data` as `dd` / `dq` values, or as `times N db 0` when it has no
  initializer.
- **Addresses.** A new `CodeGenerator::address()` computes the address of
  any lvalue: `x` (`lea`), `@p` (the pointer's value) and `a[i]`
  (base + i × element size). Base is the array's address or, for a pointer,
  its value. Loads (`a[i]`, `@p`), stores (`a[i] = v`, `@p = v`), `&x`,
  `&a[i]` and array-to-pointer conversion all use it, through two new helpers
  `loadThrough()` / `storeThrough()`. The previous separate dereference code
  paths were replaced by these.
- **Literals** are stored element by element straight into the array's stack
  slots (`storeArrayLiteral()`, recursive for nested arrays).

## Fixes made along the way

- **Parser:** the index was parsed at `[`'s binding power, so `a[i + 1]`
  failed with "Expected ']'". It is now a full expression.
- **`sameType`** ignored array sizes (`[i32, 2]` equalled `[i32, 3]`).
- **Pointer arithmetic** on pointers to arrays scaled by 8 instead of the
  array's byte size (`typeByteSize()` replaces `typeSize()` there).
- A function whose signature was rejected in pass 1 reported the same
  error a second time when its body was analyzed.

## Not supported yet

- Runtime bounds checks.
- Arrays as struct/class members (classes are not lowered yet).
- Array literals outside a variable initializer (e.g. as call arguments).
- `@external` arrays.

---

# Three-address IR

Code generation now goes through an intermediate representation, the first
step towards real register allocation (the main remaining item from the
"what I'd do differently" list).

**Tests: 128 → 139, all passing** (11 new IR unit tests; every existing test,
including all end-to-end programs, passes unchanged on the new pipeline).

## Pipeline

Before: `AST → CodeGenerator (x86 instructions, every value in a stack slot,
shared scratch registers) → legalization → emission`.

Now: `AST → IRBuilder → IR → CodeGenerator (IR → x86) → legalization →
emission`.

| Stage | Responsibility |
|---|---|
| `IR/IRBuilder` (new) | Target-independent: evaluation order, control flow, short-circuiting, pointer-arithmetic scaling, array addressing, string interning, globals. |
| `IR/IR.h`, `IR/IR.cpp` (new) | The IR data types and a printer (`Fractal -v` shows the IR). |
| `CodeGeneration/CodeGenerator` | Now only IR → x86: one stack slot per temp, the calling conventions (System V / Win64), stack frame, then the unchanged legalization pass. |

The public interface (`CodeGenerator::generate()`, `instructions()`,
`genObjects()`) is unchanged, so `Sequence` and the tests did not change
apart from printing the IR in verbose mode. `GlobalVariable` moved from
`CodeGenerator.h` to `IR/IR.h`.

## The IR

- **Values:** integer constants, *temps* (unlimited virtual registers with a
  size), globals, and *stack objects* (local arrays) at a byte offset.
- **Instructions** (one operation, at most one result): `Copy`,
  `SignExtend`, `Truncate`, `Negate`, `BitNot`, `LogicalNot`, `Add`, `Sub`,
  `Mul`, `Div`, `Compare`, `Jump`, `JumpIfZero`, `JumpIfNotZero`, `Label`,
  `Call`, `Return`, `AddressOf`, `StringAddress`, `Load`, `Store`.
- **Variables are temps** named after the variable; parameters too.
  `TempInfo::addressTaken` records temps whose address escapes (`&x`), which
  a register allocator must keep in memory.
- **Invariants** the lowering relies on: every computed result goes into a
  fresh temp (a result never aliases its second operand), and operand sizes
  match (casts become explicit `SignExtend` / `Truncate`).

## Behaviour and code quality

The generated programs behave the same. Along the way:

- **Evaluation order is now explicit.** If a later operand may write to a
  variable (an assignment or a call), an earlier operand that reads the
  variable is copied first: `x + (x = 5)` uses the old `x`, and
  `f(x, x = 2)` passes the old `x` first. Before, this worked only because
  of how the x86 code happened to be laid out.
- **Constant casts are folded** (`let x: i64 = 5` stores 5 directly instead of
  sign-extending a temporary).
- **Constant-index access to local arrays** (`a[2]`, `m[1][0]`) reads and
  writes the stack slot directly instead of computing an address and loading
  through it.
- **No redundant `return 0`** after a function that already ends in `return`.
- Call and division results no longer need the old `spill()` workaround: the
  IR gives every result its own temp.

## Next steps

1. **Register allocation:** compute liveness over the IR, build an
   interference graph, color temps onto the free registers (rbx, r12-r15,
   then caller-saved ones around calls), and spill the rest to stack slots.
   Only `CodeGenerator::operand()` and the prologue / epilogue need to change.
2. **IR optimizations** that are now easy: constant folding and propagation,
   copy propagation, dead-code elimination.

---

# Register allocation

Temps are now kept in machine registers instead of one stack slot each.
On a hot loop (100 million array reads) the generated program runs about
**8.7x faster** (0.70 s -> 0.08 s; measured under Rosetta on Apple silicon,
so relative numbers only). The loop in `Tests/programs/array_to_pointer.frc`
went from ~30 memory-heavy instructions per iteration to 9.

**Tests: 139 → 146, all passing.**

## How it works (`CodeGeneration/RegisterAllocator.{h,cpp}`, new)

1. **Liveness:** backward dataflow over the IR (successors from labels and
   jumps, iterated to a fixed point) gives the temps live after every
   instruction.
2. **Interference:** a temp written by an instruction conflicts with every
   temp live after it, except the source of a plain copy (so `x = t` can
   share a register and the move disappears). For `dst = a op b`, dst also
   conflicts with b, because the lowering writes dst before reading b.
   Parameters conflict with each other (they all arrive at once).
3. **Assignment:** temps are ranked by uses, weighted x10 per loop nesting
   level (loops found from backward jumps), and each takes the first register
   no already-assigned neighbour holds. Temps left over, and address-taken
   temps (`&x`), use stack slots.

Only **callee-saved** registers are allocated: `rbx`, `r12`-`r15`, and also
`rsi`/`rdi` on Windows. Values survive calls with no extra code; each function
saves the registers it uses in its prologue and restores them before every
`ret`. The scratch registers the lowering uses (rax, rdx, r10, r11) and the
argument registers are never allocated, so calls, division and legalization
work unchanged.

## Lowering changes (`CodeGenerator`)

- `operand()` returns the temp's register when it has one.
- **Compare-and-branch fusion:** `t = a < b; if t == 0 goto L`, with `t`
  unused afterwards (from liveness), becomes `cmp a, b; jge L` instead of
  materializing a 0/1 value and testing it.
- **Comparisons** zero their result after the `cmp` (`mov` keeps the flags), so
  the result may share a register with an operand.
- **Loads and stores** address memory through the register already holding
  the address (`mov ebx, [r14]`) instead of copying it to r10 first, and skip
  the r11 bounce when the value is a register or a 32-bit immediate.
- **`mov r, r`** (same register and size) is never emitted.
- Stack parameters (7th+ on macOS, 5th+ on Windows) that get a register are
  loaded from the caller's frame in the prologue.

## New options

- `Fractal --no-regalloc ...` keeps every temp in memory (the previous code
  generation), for debugging and comparison.
- `Fractal -v` prints the register assignment per function after the IR, e.g.
  `fn sum: t0.p=r15 t2.total=r12 t3.i=rbx ...`.

## Tests

- **Property test over every program in `Tests/programs`**, with pools of 1,
  2 and 5 registers: no two simultaneously live temps share a register, `dst`
  never shares `b`'s register, address-taken temps stay in memory, and no
  more registers are used than the pool has.
- Liveness unit tests (straight-line code, loops) and allocation-priority
  tests (loop counters win; address-taken variables stay in memory).
- New end-to-end program `register_pressure`: more values live than
  registers (spills) across a call to a function using the same registers.
- Eight end-to-end programs are also run with `--no-regalloc`, so the
  stack-only path stays working.

## Next steps

1. **Caller-saved registers** (rcx, rsi, rdi, r8, r9 on macOS) for temps that
   are not live across a call; needs care around argument setup.
2. **Coalescing and better spill choice** (spill the temp with the lowest
   weight per conflict, not just the lowest weight).
3. **IR optimizations:** constant folding/propagation, copy propagation and
   dead-code elimination now pay off directly, since every removed temp frees
   a register.

---

# Caller-saved registers

Temps that are not needed across a call can now also use the caller-saved
registers, which need no saving: `rcx`, `rsi`, `rdi`, `r8`, `r9` on macOS and
`rcx`, `r8`, `r9` on Windows (`rdx` stays reserved for division). Temps live
across a call still use only callee-saved registers.

**Tests: 146 → 150, all passing.**

## Effect

- Leaf functions usually need no callee-saved registers at all, so they no
  longer save and restore any, and a function without stack slots has no
  `sub rsp, 0`. For example:

  ```
  _mix:                    ; (a * 3 + b) - c * 2 + a, all i64
      push rbp
      mov rbp, rsp
      mov r8, rdx
      mov rcx, rdi
      imul rcx, 3
      add rcx, rsi
      mov rsi, r8
      imul rsi, 2
      sub rcx, rsi
      add rcx, rdi
      mov rax, rcx
      mov rsp, rbp
      pop rbp
      ret
  ```
- A loop making 100 million calls to that function: 0.30 s → 0.26 s
  (~12% faster). Recursive `fib(37)` is unchanged (0.22 s): its values must
  survive its own calls, so they need callee-saved registers either way.
  (Measured under Rosetta; relative numbers only.)

## Changes

- **Allocator** (`allocateRegisters(function, calleeSaved, callerSaved,
  hints)`): temps live after a call (other than the call's own result) are
  restricted to callee-saved registers; everything else tries caller-saved
  registers first. `usedRegisters` now lists only the callee-saved registers
  that need saving.
- **Register hints:** a parameter prefers the register it arrives in, and a
  call argument the register it is passed in, so most of those moves vanish.
- **Parallel moves** (`CodeGenerator::emitParallelMoves`): argument
  registers for a call, and parameters copied out of the argument registers
  on entry, are filled as one parallel move. A move is emitted once no pending
  move still reads its destination; when only cycles remain (e.g. swapping
  `rdi` and `rsi`), one value is parked in `r10`. On entry, parameters that
  live in memory are stored first, while the argument registers are intact.
- **Emitter:** no `sub rsp, 0` for functions without stack slots.

## Tests

- The allocation property check now runs every program with and without a
  caller-saved pool, and also checks that no value live across a call is in a
  caller-saved register.
- Unit tests: a value kept across a call gets a callee-saved register while
  one computed after it gets a caller-saved one; a leaf function uses no
  callee-saved registers; hinted parameters keep their incoming registers.
- New end-to-end program `argument_shuffle`: parameters passed on rotated
  (a chain of moves) and swapped (a cycle through `r10`), with and without
  register allocation.

## Next steps

1. **IR optimizations:** constant folding/propagation, copy propagation and
   dead-code elimination (every removed temp frees a register).
2. **Better spill choice and coalescing** in the allocator.
3. **Result hints:** let a function's return value and call results prefer
   `rax` (currently a scratch register, so each costs a move).

---

# Arrays as parameters (pointer + size)

Arrays can now be passed to functions as a whole: the function receives the
caller's array as its start address and its element count, and can ask for
the size with `.size`.

**Tests: 150 → 169, all passing.**

## Language

```frc
// Any length: the size arrives with the array.
fn sum(a: [i32]): i32 {
    let total: i32 = 0;
    let i: i64 = 0;
    while i < a.size => {
        total = total + a[i];
        i = i + 1;
    }
    return total;
}

// Exactly 3 elements, checked at compile time; a.size is the constant 3.
fn dot3(a: [i32, 3], b: [i32, 3]): i32 { … }

let x: [i32, 4] = [1, 2, 3, 4];
sum(x);                 // 10; also works for global arrays and rows: sum(m[1])
let n: i64 = x.size;    // .size works on every array
```

| Rule | Error message |
|---|---|
| `[T]` accepts arrays of any length with element type `T`. | "Argument 1 of 'f' must be '[i64]', got '[i32, 2]'" |
| `[T, N]` accepts exactly `N` elements. | "Argument 1 of 'dot3' must be '[i32, 3]', got '[i32, 4]'" |
| A `[T]` parameter passes on to `[T]` or converts to `(T)`, but not to `[T, N]` (size unknown at compile time). | "… must be '[i32, 3]', got '[i32]'" |
| `a.size` is an `i64` and read-only; arrays have no other members. | "An array's size cannot be assigned" / "Arrays have one member, '.size'" |
| `&a` on an array parameter is an error (it is not a variable). | "Cannot take the address of array parameter 'a'; use &a[0] …" |
| Inner arrays need a size (`[[i32, 3]]`, not `[[i32]]`). | "Inner arrays need a size …" |
| Arrays still cannot be returned, copied or assigned whole. | (unchanged) |

**Semantics:** passing is by reference, like `std::span`: writes through the
parameter change the caller's array. Copying an array into the function (as
`std::array` passed by value does) would need a memcpy per call and is not
what the (pointer, size) description asks for; it can be added later as an
explicit copy.

## Implementation

- **ABI:** an array argument is two machine words, the address of the first
  element and the element count (`i64`), in consecutive argument slots. So
  `fn dot3(a: [i32, 3], b: [i32, 3])` takes four words (rdi, rsi, rdx, rcx on
  macOS). Sized parameters also receive the count, so every array parameter
  has the same layout.
- **Analyzer:** array parameter types are allowed; `[T, N]` converts to a
  `[T]` parameter; `.size` on arrays (new handling in
  `visit(MemberAccess)`); calls record the callee's signature
  (`Call::calleeType`) for the IR builder; `[T]` prints as `[T]` in
  messages (it printed as `[T, 0]`).
- **IR builder:** an array parameter becomes two IR parameters (temps
  `a` and `a.size`); its address is the pointer temp itself, so indexing,
  `&a[i]`, conversion to a pointer and passing it on reuse the existing
  address code. At a call, an array argument becomes `address(arg)` plus its
  size (a constant for sized arrays, the size temp for a `[T]` parameter).
- **Code generation and register allocation are unchanged:** the extra
  parameters are ordinary temps. In the `sum` loop above, the pointer and the
  size each sit in a register and the loop test is `cmp rcx, rbx`.

## Tests

- End-to-end `array_parameters`: `[T]` and `[T, N]` parameters, `.size`,
  writes visible to the caller, a `[T]` passed on and converted to a pointer,
  rows of a 2D array, a global array; run with and without register
  allocation.
- 16 analyzer tests for the rules above; 2 IR tests (an array parameter is
  two IR parameters; a sized argument passes a constant size).

## Also updated

The Fractal skill (`~/.claude/skills/fractal`: SKILL.md, reference.md,
examples.md) described arrays as not passable to functions; it now documents
array parameters and `.size`, and its sorting example uses `fn sort(a: [i32])`
(compiled and run to check it).

## Next steps

1. Runtime bounds checks for indexing (optional, e.g. a `--bounds-checks`
   flag), now that every array knows its size.
2. Array slices (`a[1..3]` as a `[T]` view).

---

# Runtime bounds checks

Every array index is now checked at runtime, using the size every array
carries (from its type, or passed with a `[T]` parameter).

**Tests: 169 → 177, all passing.**

## Behaviour

```
$ ./read_oob
read_oob.frc:5:13: index 3 is out of bounds for an array of 3 elements
$ echo $?
101
```

- **Checked:** `a[i]` on local and global arrays, `[T, N]` and `[T]`
  parameters, reads, writes and `&a[i]`. A negative index fails the same
  check.
- **Not checked:** constant indexes into sized arrays (the analyzer already
  rejects bad ones at compile time) and pointer indexing `p[i]` (a pointer has
  no size).
- **On by default.** `Fractal --no-bounds-checks` removes them. Exit code 101
  (as Rust panics use) distinguishes a failed check from normal exit codes.

## Implementation

- **Check:** the IR builder emits `t = index <u size; if t != 0 goto ok`
  before computing an element's address. A new unsigned IR condition
  (`Cond::Below`, x86 `jb` / `jae`) makes one comparison cover negative
  indexes too, and the existing compare-and-branch fusion turns it into
  `cmp index, size; jb .InBoundsN`.
- **Failure path:** passes the index, the size, the file name (a string
  literal) and the line and column of the `[` to a generated function,
  `__fractal_bounds_error`, which calls `dprintf(2, …)` (stderr) and
  `exit(101)`; on Windows, `printf` instead of `dprintf`. The function is
  built in IR (`IRBuilder::addBoundsErrorHandler`) only if a program has a
  check, so the normal calling convention handles it on both platforms.
  `dprintf` / `exit` are added to the externs once.
- **No register cost:** calls now have a `noReturn` flag. Liveness treats a
  `noReturn` call like a return (nothing is live after it), so the failure
  call does not force the values it skips over into callee-saved registers.
  It may clobber caller-saved registers freely, since it never returns.
- **Options:** `IRBuilderOptions` (`boundsChecks`, `reportWithDprintf`),
  `CodeGenerator::setBoundsChecks`, `BuildOptions::boundsChecks`, CLI
  `--no-bounds-checks`.

## Cost

The hot loop from the register-allocation benchmark (100 million array reads
and nothing else) goes from 0.08 s to 0.11 s with checks, the worst case for
this feature. Each access adds one `cmp` and one predictable `jb`. Removing
checks the loop condition already proves (`while i < a.size` with `i` never
negative) would recover most of this; see next steps.

## Smaller code improvements

- Parameters the function never reads are no longer copied to the stack on
  entry (`fn count(a: [i32]): i64 { return a.size; }` is now just
  `mov rax, rsi`).
- A truncating move within one register (`mov ecx, ecx` after narrowing
  `rcx`) is no longer emitted.

## Tests

- End-to-end: out-of-bounds read, negative-index write and `[T]` parameter
  overrun all exit with 101 (the last also without register allocation).
- IR: a variable index emits one unsigned compare and a `noReturn` call; no
  check for constant indexes into sized arrays or for pointers; constant
  indexes into `[T]` parameters are checked; checks can be turned off; the
  handler is generated only when used.
- Register allocation: liveness after a `noReturn` call is empty, and a value
  live across it still gets a caller-saved register.

## Also updated

README (array rules, command-line options) and the Fractal skill
(`~/.claude/skills/fractal`: SKILL.md, reference.md) now describe the checks,
the exit code and `--no-bounds-checks`.

## Next steps

1. **Bounds-check elimination:** skip the check when a dominating loop
   condition proves `index < size` and the index cannot be negative (e.g. it
   starts at 0 and only grows).
2. Slices (`a[1..3]` as a `[T]`).

---

# `return;` and bounds-check elimination

**Tests: 177 → 200, all passing.**

## `return;` in functions without a return type

Before, `return;` was a parse error everywhere ("Expected an expression,
found ';'"), so a function without a return type could not leave early.

- The parser accepts `return;` (`ReturnStatement::expression` is `nullptr`).
- The analyzer allows it only in functions without a return type. In a
  function with one it reports "Function 'f' must return a value of type
  'i32'"; `return 5;` in a function without one now reports "Function 'f' has
  no return type, so it cannot return a value; write `return;` or give it a
  return type" (was "Cannot return type 'i32' from a function which returns
  type 'null'").
- In `main` without a return type, `return;` exits with 0, like falling off
  the end, so the exit code is always defined.
- Tests: end-to-end `early_return` (exit 10), four analyzer rules, one parser
  test.

## Bounds-check elimination (`Analysis/BoundsCheckElimination.{h,cpp}`, new)

Runtime bounds checks that the program's own conditions already guarantee are
removed at compile time. On the 100-million-access benchmark this brings the
checked build back to the unchecked speed (0.11 s → 0.08 s): all its checks
are proven redundant.

An access `a[i]` loses its check only when all of these hold:

1. **A guard proves `i < size`:** a `while` or `if` condition, or the left
   side of an `and`, of the form `i < a.size` (same array) or `i < N` with
   `N` at most the array's static size; `a.size > i` also works.
2. **`i` is unchanged since the guard:** not assigned earlier in the same
   iteration, nor anywhere in a nested loop between the guard and the access,
   nor inside the expression containing the access.
3. **`i` is never negative:** a local defined exactly once with a constant
   ≥ 0, only ever assigned constants ≥ 0 or `i = i + c` with `c` ≥ 0, and
   its address is never taken.
4. **`i` cannot wrap:** `i64`, or an `i32` whose bound plus its largest
   increment fits in 32 bits. So an `i32` counter over a `[T]` parameter
   (size unknown) keeps its check; an `i64` counter does not need one.
5. **Names are unambiguous:** the array (for `.size` guards) and the index
   are each defined at most once in the function and are not shadowing a
   global. Constant guards (`c < 3`) work for any array expression of known
   size, e.g. the inner access in `m[r][c]`.

The pass runs per function on the analyzed AST, before IR building, and only
sets `IndexExpression::provenInBounds`; the IR builder skips the check for
flagged accesses. `IRBuilderOptions::eliminateRedundantChecks` turns it off.

Tests: 17 IR tests covering eliminated cases (`while`/`if` guards, `.size` and
constant bounds, `and` conditions, nested 2D loops) and every reason to keep a
check (index changed first, possibly negative, decremented, a parameter,
address-taken, guard on another array, bound larger than the array, `i32`
over `[T]`, change in a nested loop, access outside the guard). The three
out-of-bounds programs still exit with 101.

## Also updated

README (rules), and the Fractal skill (`~/.claude/skills/fractal`): `return;`
is now documented as supported (it was listed under "not implemented"), with
the two new error messages, and the reference explains which loops compile
without checks.

## Next steps

1. Recognize more loop shapes (`i <= a.size - 1`, counting down from
   `a.size - 1` to 0).
2. Slices (`a[1..3]` as a `[T]`).

---

# Bounds-check elimination: more loop shapes, and a soundness fix

**Tests: 200 → 214, all passing.**

## Soundness bug fixed (in the previous commit, cd22cef)

An `i32` index counted as "never negative" if its increments stayed in range
*near the guard*. But a counter can be incremented anywhere, for example
2^31 times in an unrelated loop, wrapping to a negative value that then
passes `i < a.size`:

```frc
let i: i32 = 0;
while k < 3000000000 => { i = i + 1; k = k + 1; }   // i wraps negative
if i < 4 => return a[i];                             // check was removed
```

Now an `i32` counter only counts as never negative when **every** increment
in the function happens under a guard that keeps the result within 32 bits
(checked in a first walk over the function). `i64` counters cannot
realistically wrap. Programs written in the usual shape
(`while i < a.size => { … i = i + 1; }` over a sized array) still lose their
checks; IR tests cover both the wrapping case (checked) and the `i64` version
(not checked).

## New loop shapes

The pass now establishes a **lower** bound (`i >= 0`) and an **upper** bound
(`i < size`) separately, each from either a guard or a whole-function
invariant of the variable:

| Source | Lower bound | Upper bound |
|---|---|---|
| Guard (just true, `i` unchanged since) | `i >= 0`, `i > -1`, `0 <= i` | `i < a.size`, `i < a.size - k`, `i <= a.size - k` (k ≥ 1), `i < N`, `i <= N - 1` |
| Invariant of `i` | starts at a constant ≥ 0, only increases | starts at `a.size - k` (k ≥ 1) or a constant below the size, only decreases |

Newly accepted:

```frc
while i <= a.size - 1 => { … a[i] … i = i + 1; }      // inclusive bound
let i: i64 = a.size - 1;
while i >= 0 => { … a[i] … i = i - 1; }               // counting down
if i >= 0 and i < a.size => return a[i];              // both from guards (also for parameters)
```

Like increments, `i32` decrements must each be under a lower guard to rule
out wrapping; `i64` always qualifies.

## Restructured analysis

- **Facts are tracked individually** and dropped as soon as their variable is
  assigned (before: one "modified" set per variable, which a later guard on
  the same variable could clear, reviving a stale fact about it; the new
  lower-bound guards would have exposed this). IR test: `if i < a.size =>
  { i = i + 1; if i >= 0 => return a[i]; }` keeps its check.
- After an `if`, facts changed in either branch are dropped; at the head of a
  loop, facts about anything the loop assigns are dropped.
- Two walks: the first classifies every increment / decrement as guarded or
  not (needed for the `i32` invariants), the second marks accesses.
- Constants include negated literals (`-1` parses as `-(1)`), so `i > -1`
  works and `let i = -1` is correctly not "≥ 0".

## Tests

- 13 IR tests: the new shapes (inclusive bounds, constant inclusive bounds
  inside and past the array, counting down with `>= 0` and `> -1`, `i32`
  counting down from a constant, both bounds from guards on a parameter),
  cases that must keep their check (counting down from `a.size`, no lower
  guard, counting down but also incremented) and the two soundness cases.
- End-to-end `loop_shapes` (counting down and an inclusive bound; no checks
  remain in its assembly; result 31).

## Also updated

README and the Fractal skill (`~/.claude/skills/fractal`) describe the shapes
that compile without checks.

## Next steps

1. Slices (`a[1..3]` as a `[T]`).
2. Relational facts between variables (`i < j` with `j < a.size`), as in
   two-pointer loops like in-place reversal.

# Machine-readable (JSON) diagnostics

`--json` (or `--diagnostics-format json`) prints every error and warning as
one JSON document on stdout, for editors and other tools. The format is
documented in the README ("Machine-readable diagnostics").

## What a diagnostic carries

- `severity`, `message`.
- `stage`: the pass that reported it (`lexer`, `parser`, `analyzer`,
  `codegen`, `build`). `ErrorHandler::setStage` stamps it, so no reporting
  site changed.
- `file` (absolute), `range` with `line`/`column` (1-based) and `offset`
  (0-based byte offset) for both `start` and `end` (exclusive), computed from
  the file's text, so multi-line ranges and LSP conversions are exact.
- `sourceLine`: the text of the line, so a tool needs no file access.
- `notes`: related locations. New: "already defined" errors for functions,
  globals, locals and parameters now point at the first definition (symbol
  table entries remember where they were defined). Text output shows these
  as `Note:` blocks too.
- `detail`: extra text, e.g. a failed `nasm`/`gcc` run's output.
- Top level: `version`, `success`, `errorCount`, `warningCount`, and
  `output` (the executable's path on success).

## Build-system errors are diagnostics now

They used to be printed directly, partly on stdout, so tools could not see
them. Now they go through the error handler like everything else:

- Missing `build_config.json` or source file: `stage: "build"`, no location.
- Malformed `build_config.json`: located at the byte where parsing failed
  (in text mode, the config line is shown and underlined).
- Unknown `Architecture`: underlines the value; `detail` lists valid values.
- `nasm`/`gcc` failure: their output is captured and attached as `detail`
  instead of being interleaved with the compiler's output. On success their
  output (e.g. the harmless macOS `ld` warning) is passed through to stderr
  in text mode and dropped in JSON mode.

## Other behavior changes

- Diagnostics are printed once, when the build finishes (previously warnings
  on a successful build were printed before assembling). In JSON mode stdout
  holds only the JSON document: `-v` dumps go to stderr.
- JSON diagnostics are sorted by file and position; text output keeps its
  order (warnings, then errors).
- Build-system messages now go to stderr with the usual `Error:` prefix and
  count towards the summary line.
- An unknown `--diagnostics-format` value is rejected.

## Tests

8 tests in `Tests/test_diagnostics.cpp` (214 → 222): document shape and a
range checked against the source text; line/column agreeing with offsets for
lexer, parser and analyzer errors; stages; notes on all four kinds of
duplicate; sort order; location-less errors (`null` file and range);
`build_config.json` errors located in the config; a successful `-v` build
whose stdout is still pure JSON and whose `output` exists. A failing
assembler was checked by hand with a fake `nasm` on `PATH`.

## Next steps

1. Stable error codes (e.g. `"code": "E0103"`) so editors can attach quick
   fixes and documentation per error.
2. Fix-it suggestions (e.g. a missing `;` with its insertion point).
3. More notes: e.g. "declared here" for a call with wrong arguments, or the
   function signature for a bad `return`.

---

# Source line markers

Each IR instruction now records the source line of the statement it came
from (`IR::Instruction::line`, `IR::Function::line`), and both the IR
listing (`-v`) and the generated assembly show a `; line N` comment wherever
the line changes. Editors use them to match source lines to instructions
(Fractal Editor's Compiler Explorer highlights the instructions for the
line under the cursor).

- **Parser:** every statement and definition records the line it starts on
  (`Statement::line`), set in `parseStatement()` / `parseDefinition()`.
- **IRBuilder:** `emit()` stamps the current line; `visitStatement()` sets
  it for a statement's code and restores the enclosing statement's line
  afterwards, so a loop's jump back and an `if`'s end label carry the
  `while` / `if` line. The bounds-check handler has no line.
- **CodeGenerator:** a `SourceLine` pseudo-instruction is inserted wherever
  the IR line changes; validation ignores it. The function's own line is
  written after its label (it covers the prologue and parameter moves).
- **Emission:** `SourceLine` becomes `    ; line N` (a NASM comment, so the
  assembled code is unchanged).

**Tests: 222 → 226** (`Tests/test_lines.cpp`): lines on IR instructions
(including the loop's jump back), the exact marker sequence in the IR
listing and in the assembly, and no markers in generated code.

# Programs with several files, `expects` and `<external>`

## What changed for programs

- **Top-level code runs.** The code outside `<define>` / `<external>` used to
  be type-checked and dropped (with a warning). In the main file it is now
  the program: it is compiled as `main(): i32`, `return n;` sets the exit
  code, and `return;` or reaching the end exits with 0. Programs with
  `fn main` in `<define>` and no top-level code still work; having both is an
  error that points at `fn main`, with a note where the top-level code starts.
- **Projects compile every file.** `Fractal build` compiles every `.frc` file
  under `SourcePath` (subfolders included); `<Name>.frc` is the main file.
  All definitions of all files are visible everywhere, without imports.
- **A non-main file's code is a function named after the file**
  (`src/square.frc` → `square`), callable from any file.
- **`expects(name: type, ...)[: type];`** before a file's code declares that
  function's parameters (same syntax as `fn`, array parameters included) and
  return type. No `: type`, or no `expects`, means it returns nothing.
- **`<external> … <!external>`**: every declaration in it is `@external`.
  Functions end with `;`; a body, a class or `@internal` there is an error.
- `expects` is a keyword now.
- `Fractal create` writes a sample that uses top-level code and `<external>`.

## How

- Parser: `<external>` sections (`handleDefinitions(external)`,
  `markExternal`); `expects` parsed at the top level into
  `ProgramFile::expects`, rejected in blocks and functions, after code, or
  twice; `ProgramFile::codePosition` records where the code starts.
  Section starts and ends are recognized for both `define` and `external`
  (`atSectionStart` / `atSectionEnd`), including in error recovery.
- New `combineFiles` (`Fractal/Parser/CombineFiles.{h,cpp}`) merges the
  parsed files into one `ProgramFile` and wraps each file's code in a
  `FunctionDefinition` (marked with `topLevelOf`). It checks: `expects` in
  the main file, `fn main` plus top-level code, file names that aren't
  identifiers. Duplicate names across files (including two `util.frc` in
  different folders) are the analyzer's usual "already defined" error, with
  the note in the other file.
- Analyzer: in the main file's code `return;` and falling off the end are
  allowed; messages about a file's code say "The code of 'f.frc'" instead of
  naming a function the user never wrote. The "not compiled" warning and its
  helper are gone.
- Sequence: lexes and parses each file separately (one broken file doesn't
  hide another's errors), combines them, and reports "The program has no code
  to run" when there is no `main`. A missing main file is an error.
- Codegen and IR are unchanged: the generated functions are ordinary ones.

## Tests

27 new tests. The suite now has 253, which includes the 4 in
`Tests/test_lines.cpp` from the separate, uncommitted line-marker work.
- `Tests/test_files.cpp` (16): whole projects built and run — top-level main
  (exit code, falling off the end, `return;`), a file function with
  `expects`, definitions shared across files (array parameter, pointer
  parameter without a return value, `const` and `fn` from a subfolder file),
  file functions calling each other recursively, `<external>` in its own
  file, old-style `fn main`; errors in two files reported in their files,
  wrong arguments, missing return path, returning a value without a type,
  invalid file name, same file name in two folders, a name defined in two
  files, no code to run, missing main file.
- Parser (7): `expects` parameters and return type, placement rules,
  rejection in blocks and functions; `<external>` marking, explicit
  `@external`, bodies / `@internal` / classes rejected, mismatched end marker.
- Analyzer (net +4): the warning test became "top-level code becomes main", plus
  `return;` / end in main, a non-integer return, `fn main` plus code, and
  `expects` in the main file. "return outside a function" is now valid.
- Found while testing: `expects` inside a block reported an error without
  consuming it, so the block parser looped forever; the clause is now always
  consumed first.

## Also updated

README ("File structure", new "Programs with several files", sample,
project configuration, build steps) and the Fractal skill, which now has a
multi-file example (compiled and run).

## Next steps

1. Several files without a project: `Fractal -f main.frc other.frc`.
2. Per-file privacy: `@internal` is parsed but not enforced; it could make a
   definition visible only inside its own file.
3. Calling a file's code with named or default parameters.

# File names in source line markers

With several files, `; line 12` no longer said which file line 12 is in.
Markers now name it: `; line 12 lib/math.frc`.

- **Format:** `; line N <file>`, where `<file>` is relative to the project's
  `SourcePath`, with `/` separators. For `Fractal -f file.frc` it is just the
  file name. It is everything after the number and one space, so tools that
  read only `; line N` keep working.
- **Where:** the IR listing (`-v`), the function-label marker and every
  marker in the assembly.
- **How:** each IR function records its file (`IR::Function::file`, from the
  definition's position; a file's top-level code takes the file it came
  from). `IRBuilderOptions::sourceRoot` / `CodeGenerator::setSourceRoot`
  give the folder paths are relative to; Sequence passes the project's
  `SourcePath`. `SourceLineInstruction` and `FunctionDefInstruction` carry
  the file, and one helper, `sourceLineMarker` (`Common.h`), formats markers
  for both the IR and the assembly.

**Tests: 253 → 255** (`Tests/test_lines.cpp`): the existing assembly checks
now expect the file name; every marker of a single file names that file; a
three-file project (one in a subfolder) marks each function with its own
file and lines (`lib/math.frc`, `square.frc`, `app.frc`).

---

# Duplicate class names

Class names were never checked: two `class A` definitions, or `class A` next
to `fn A`, compiled without a word. Struct layouts would have made that a
real ambiguity, so it is now an error.

- **Two classes with the same name**, in one file or across files:
  "Class 'A' is already defined", with a note pointing at the first one.
- **A class and a function or global variable with the same name**, in
  either order: "Function 'A' has the same name as a class" (or "Global
  variable …"), with a note pointing at the class. This covers `@external`
  functions and file functions, so a file `shape.frc` can't coexist with
  `class shape`. Local variables and parameters may still reuse a class name.
- **How:** `ClassDefinition` keeps its name token (`nameToken`), so errors
  point at the name. `m_userDefinedTypes` is now a map from class name to
  where it is defined. `declareTypes` reports duplicates; it runs before
  functions and globals are declared, so those check against classes
  themselves via `classNameClash()`. The `declareTypes` loop now takes part
  in error recovery like the other passes.

**Tests: 255 → 262**: five analyzer tests (duplicate class, function/class
in both orders, external function, global variable, distinct names still
accepted) and two project tests (a class defined in two files, a file named
like a class).

---

# Classes: fields (structs)

Classes now compile as C-like structs: objects can be locals, globals,
array elements and fields of other objects, and their fields are reached
with `.` (on an object) or `->` (through a pointer).

```frc
class Point { public x: i32; public y: i64; }
class Node  { public value: i32; public next: (Node); }

let p: Point;
p.x = 1;
let q: (Point) = &p;
q->y = 2;
let ps: [Point, 4];
ps[i].x = 3;
```

## Syntax change

Members are written without `let` / `fn`: `public x: i32;` is a field,
`public len(): i32 { ... }` a method. The old forms are a parse error that
names the new one ("Class members are written without 'let': …"). Field
initial values (`public x: i32 = 3;`) are rejected for now.

## Layout

Fields are laid out in order, each aligned to its own alignment (C's
rules), and the size is rounded up to the strictest alignment:
`{ a: i32, b: i64, c: i32 }` is offsets 0, 8, 16 and 24 bytes. Layouts are
computed in a pass after all class names are known, so order and files
don't matter. A class that contains itself (directly, through another
class, or through an array of objects) is an error; a pointer to itself is
fine.

## Rules

- `.` needs an object, `->` a pointer to one; using the wrong one says
  which to use. Unknown fields ("Class 'P' has no field 'z'"), duplicate
  fields, fields of type `null` or `[T]`, and access to `private` fields
  are errors.
- Fields can be read, assigned and have their address taken (`&p.x`).
- Not yet (each a clear error with the alternative): copying an object
  (`let q = p;`), assigning one as a whole, objects as parameters or return
  values (pass `(P)`; arrays of objects `[P]` work as parameters), and
  methods.
- `&a.size` is now rejected in the analyzer; it used to reach the code
  generator as an internal error.

## How

- **Types (`Type.h`):** `StructLayout` (fields with offsets, size,
  alignment) is owned by the `ClassDefinition` node. `UserDefinedType`
  carries a pointer to it once resolved. New helpers: `isStructType`,
  `isAggregateType` (arrays and objects), `structLayout`, `typeAlignment`;
  `typeByteSize` knows objects.
- **Analyzer:** `validateType` now also resolves class names in place
  (rebuilding pointer and array types around them), so every type the later
  stages see has its layout. `computeLayout` runs after `declareTypes`.
  `visit(MemberAccess)` records the field's offset on the node
  (`MemberAccess::fieldOffset`).
- **IR builder:** objects are stack objects like local arrays, and globals
  are zero-filled. A field's address is the object's address (or the
  pointer's value) plus its offset; a chain like `p->a.b.c` adds its offsets
  up first, so it costs one addition. A field of a local object with a known
  offset is read and written directly in its stack slot (`stack0[8]`), with
  no address computation at all.
- **Bounds-check elimination and `mayWrite`** no longer treat a field name
  (`p.i`) as a use of a variable named `i`.

## Tests: 262 → 277

- **Parser (3):** fields and methods without `let`/`fn`, the old forms'
  error, field initial values.
- **Analyzer (8):** offsets, sizes and alignment; order independence;
  self-containment (direct, mutual, through an array; a pointer is fine);
  bad fields; access errors; copy/assign/by-value rules; `&a.size`.
- **IR (2):** local fields are direct stack slots; a pointer chain is one
  addition.
- **End to end (1):** `Tests/programs/classes.frc` (nested objects, array
  fields, a linked list, arrays of objects as `[T]` parameters, a global
  object, `&ps[1].x`), with and without register allocation.
- **Projects (1):** a class defined in one file, used in a second, and
  passed by pointer to a third file's code.

## Next steps

1. ~~**Methods**~~ (done, see below).
2. **Copies:** whole-object copy and assignment, done as 8-byte moves.
3. **Objects by value** across calls (the System V and Win64 rules for small
   structs in registers, a hidden return pointer for large ones).
4. **Field initial values** and object literals.

---

# Classes: methods

```frc
class Counter {
    private count: i64;
    public step: i64;
    public reset() { this->count = 0; }
    public add(n: i64): i64 {
        this->count = this->count + n * this->step;
        return this->count;
    }
}

let c: Counter;
c.reset();
c.add(5);          // Counter.add(&c, 5)
let p: (Counter) = &c;
p->add(1);         // Counter.add(p, 1)
```

## Rules

- Inside a method, `this` is a pointer `(Class)` to the object the method
  was called on; members are reached with `this->x` and `this->f()`. A bare
  field name is an error with a hint ("Undefined name 'x'; use 'this->x'
  for the field"). `this` can't be reassigned, and is an error outside
  methods.
- `private` fields and methods are usable only from the class's own
  methods (any object of that class, e.g. a parameter `o: (C)`).
- `obj.f()` on an object, `ptr->f()` through a pointer, as with fields;
  calls work on nested objects (`pair.a.get()`) and array elements
  (`cs[i].reset()`), and across files.
- Fields and methods share one namespace per class. A method may share its
  name with a function or another class's method.
- Errors name the method as `Class.method` and don't count `this`: "'C.add'
  expects 1 argument, but got 2", "Argument 1 of 'C.add' must be 'i64'",
  "Class 'C' has no method 'nope'", "'n' is a field of class 'C', not a
  method", "Method 'f' of class 'A' does not return a value on every path",
  "Cannot assign to the result of a method call".

## How

- **A method is a function.** In pass 1 the analyzer renames each method
  to `Class.method` (a name no source function can have, since `.` can't
  appear in one) and adds the hidden first parameter `this: (Class)`
  (`FunctionDefinition::methodOf` / `methodName` remember the original).
  From then on it is declared, analyzed and compiled like any function; the
  IR builder emits each class's methods.
- **A method call is a call.** `obj.f(a)` / `ptr->f(a)` is analyzed as a
  member access whose right side is a call; the analyzer then replaces the
  member-access node with the call `Class.f(&obj, a)` / `Class.f(ptr, a)`.
  A visit can now replace its own node: it leaves the new node in
  `m_replacement` and `analyze(ExpressionPtr&)` swaps it in. The IR builder
  and code generator see ordinary calls and needed no changes.
- **Layouts list methods** (`StructLayout::methods`: name, function name,
  private), so member lookups and private checks use the same data as
  fields. `m_currentClass` is the class whose method is being analyzed.
- **Parser:** `this` is an expression; class members record their line,
  so methods get a line marker after their label like functions do.

## Tests: 277 → 288

- **Analyzer (6):** method functions and the hidden `this`; private
  members inside vs outside; call errors (arity, argument type, missing
  method, calling a field, `.` on a pointer, assigning to a call); `this`
  rules and the bare-field hint; one namespace for fields and methods;
  methods sharing names with functions and other classes' methods.
- **Parser (1), IR (1), lines (1):** `this` parses; a call passes the
  object's address first; a method's label has its line marker.
- **End to end (1):** `Tests/programs/methods.frc`: methods on objects,
  through pointers, on nested objects and array elements, private members,
  a method calling another, recursion through `this->next->sum()`; with and
  without register allocation.
- **Projects (1):** a method defined in one file, called from a second
  file and through a pointer from a third.

## Next steps

All four were done next (see below), except object literals.

---

# Objects as values, field initial values, implicit members

## Members by name inside methods

Inside a method, a member's name alone now means that member of `this`:
`count` is `this->count` and `add(n)` is `this->add(n)`. Lookup order:
locals and parameters, then the class's members, then globals. So a
parameter `x` hides the field `x` (still reachable as `this->x`), and a
field or method hides a global or function with the same name. Outside
methods nothing changes. The "use 'this->x'" hint is gone.

**How:** `visit(Identifier)` / `visit(Call)` replace the node with
`this->name` (`replaceWithThisMember`, using the node-replacement mechanism
from methods) when `isImplicitMember` says the name is not a local but a
member. The assignment check for constants skips such names, so a field
named like a global constant can be assigned.

## Copies

`let q = p;`, `let q: P = p;` and `q = p;` copy every byte of the object.
Copies work between any objects: locals, globals, fields, array elements,
`@ptr`, parameters and call results. Objects of different classes don't
convert into each other.

**How:** `IRBuilder::copyObject` emits one load and one store per 8 bytes
(plus 4 for a tail; object sizes are multiples of 4). Between local
objects the loads and stores are direct stack-slot moves. Objects over
128 bytes are copied with a loop instead, to keep the code small. An
object's location is a `Place` (a stack object, or an address in a temp);
`placeOf` finds it for variables, fields, elements, `@p`, calls and
assignments.

## Objects as parameters and results

Functions (and methods, and a file's code through `expects`) can take and
return objects by value. A parameter is the function's own copy: changes
don't reach the caller.

**Calling convention** (Fractal's own; C's differs, so `@external` /
`<external>` functions taking or returning objects are an error):

- **Parameters:** the caller copies the argument into a temporary stack
  object and passes its address. An argument that is itself a call's
  result is already a fresh object and is passed without a copy.
- **Results:** the caller passes the address to build the result at as a
  hidden first parameter (before `this` for methods). `let v = make();`
  passes `v`'s own storage, and `return make();` passes the caller's
  address on, so neither copies. Other uses get a temporary.

## Field initial values

```frc
class Body {
    public mass: i64 = 1;
    public next: (Body) = &null;
    public tags: [i32, 3] = [1, 2, 3];
}
```

- The value must be an integer constant (literals, `-5`, `~0`, `&null`),
  like a global's initializer; array fields take an array literal of
  constants. Errors: non-constant values, the wrong type, array literal
  length, and initial values for object fields (their own class's values
  apply instead).
- Every new object gets them: locals (at their declaration), globals (in
  the data section), array elements, and objects inside objects. Fields
  without one start at zero in globals and undefined in locals, as before.
  Copies, parameters and results are copied whole and not re-initialized.

**How:** `StructField::initial` holds the analyzed constants
(`analyzeFieldInitial`, run in pass 2 before the methods).
`forEachInitialValue` walks a type's (nested) fields with initial values.
Locals store them directly into their stack slots (values that don't fit
a 32-bit immediate go through a register first); a large array of objects
(more than 64 values) gets a loop over its elements. Globals are emitted
as a 4-byte-unit image of the object with the values filled in.

## Tests: 288 → 298

- **Analyzer:** copies, assignment, by-value parameters and results (and
  mixing two classes is an error); `@external` restrictions; implicit
  members; lookup order (parameter hides field, field hides global
  constant and function, nothing changes outside methods); field initial
  values (stored constants and five errors). The old "not supported yet"
  test and the "use 'this->x'" check were rewritten.
- **IR (4):** a call's result built at the caller's address (`let a =
  make()` copies nothing); small copies as direct slot moves and large
  ones as a loop; an object argument copied by the caller; initial values
  stored at declaration, including a 64-bit one.
- **Parser:** the initial-value test now checks they parse.
- **End to end:** `Tests/programs/objects_by_value.frc` (copies, a 336-byte
  object through the copy loop, by-value parameters not leaking back,
  chained calls on results like `make(-5, 7).add(d).len1()`, initial values
  in locals, globals and arrays of objects, implicit members and a private
  method called by name), with and without register allocation.
- **Projects:** a file's code taking and returning an object by value
  through `expects(v: Vec): Vec`.

## Next steps

All four were done next; see below.

---

# Object literals, object equality, array copies, C struct passing

## Object literals

```frc
let v = Vec { x: 3, y: 4 };
let b = Body { pos: Vec { x: 1 }, tags: [1, 2, 3] };
return Vec { x: pos.x * k };
sum(Vec { x: 5 });
Vec { x: 11 }.x
```

- Fields not given get their initial value, or zero (so every byte of a
  literal is defined). Values are any expressions, converted to the field's
  type; array fields take array literals; object fields take objects
  (including nested literals).
- Errors: unknown class, unknown field (or naming a method), a private
  field outside the class's methods, a field given twice (with a note at
  the first), wrong types, wrong array literal length.
- Globals take constant literals, including arrays of them:
  `let gs: [V, 2] = [V { x: 1 }, V { y: 7 }];`.
- **Parsing:** `Name {` is a literal only when followed by `}` or
  `field:`, so a typo like `if x { ... }` still gets the usual error.
- **Code:** `let v = V { ... }` and `return V { ... }` build straight into
  the variable / the caller's result; other uses build a temporary. A
  literal used as an argument is passed without the usual copy.

## Comparing objects

`a == b` / `a != b` on two objects of the same class compare every field
(nested objects and array fields too), never the padding between fields,
which may hold garbage in locals. Array fields of more than 16 elements are
compared in a loop. Other operators, and objects of different classes, are
errors.

## Copying arrays

`let b = a;`, `b = a;` and `b = [1, 2, 3];` copy whole arrays. The sizes
must match, and both must be known at compile time: a `[T]` parameter
can't be copied ("Cannot copy an array whose size is only known at run
time"). Array parameters are still references to the caller's array, and
arrays still can't be returned (wrap one in a class).

## C struct passing

`@external` functions can now take and return objects by value, following
the platform's C rules, so a class laid out like a C struct can be passed
to C directly. Only integer and pointer fields are supported (an object
with `f32` / `f64` fields is an error for C functions).

| | System V (macOS, Linux) | Windows x64 |
|---|---|---|
| argument up to 16 bytes | 1–2 integer registers, or the stack if not enough are left | 4 or 8 bytes: a register |
| larger argument | copied onto the stack | address of a copy |
| result up to 16 bytes | `rax` (and `rdx`) | 4 or 8 bytes: `rax` |
| larger result | hidden first argument | hidden first argument |

**How:**
- `Call::calleeExternal` (set by the analyzer) sends such calls to
  `IRBuilder::externalCall`.
- **System V arguments:** an object travels as its 8-byte pieces, loaded at
  the call. If it is over 16 bytes, or there aren't enough registers left
  for all its pieces, they are marked stack-only.
- **New IR fields:** `Instruction::argOnStack` (arguments passed on the
  stack even when a register is free) and `Instruction::dst2` (a second
  result, from `rdx`).
- **The code generator** assigns registers to the other arguments in order
  and pushes the rest in argument order.
- **The register allocator** treats `dst2` as a second definition: it
  interferes with everything live after the call and with `dst`, and isn't
  "live across" the call.
- **Windows** passes 4- and 8-byte objects as one value and everything else
  like Fractal's own convention, which already matches.

## Tests: 298 → 307

- **C interop (e2e):** `Tests/programs/c_structs.c` defines C functions
  over 4-, 8-, 12-, 16- and 24-byte structs, a struct with a pointer field,
  and a call where a 16-byte struct no longer fits in the registers left
  (it goes on the stack and the next integer takes `r9`).
  `c_structs.frc` calls each and checks the results. The test links the
  two itself: Fractal's own link step fails on the missing C symbols (the
  test log shows that error) but leaves the object file.
- **Analyzer:** object literal rules (eight errors), constant literals in
  globals, equality rules. The array-copy tests now check that copies
  work, plus the size and run-time-size errors. The external-objects test
  now checks they're allowed, and the float error.
- **Parser (2):** literals parse, and `x {` without `field:` isn't one.
- **IR (3):** a literal built straight into its variable; `==` compares
  fields, not padding; a 24-byte C argument goes on the stack in three
  pieces, and a 16-byte C result uses `rax` and `rdx`.
- **End to end:** `Tests/programs/object_literals.frc` (literals
  everywhere, global literals, `==` / `!=` including a 248-byte object with
  a 30-element array, array copies and literal assignment), with and
  without register allocation.

---

# `--check`: report problems without building

`Fractal build --check` and `Fractal -f file.frc --check` run the whole
pipeline up to code generation (so codegen's own errors are still
reported), then stop: no `.asm` is written and neither `nasm` nor the linker
runs. With `--json` the document's `output` is `null`. Editors use it to
check a project on every pause in typing (Fractal Editor checks whole
projects this way, since a file can't be checked on its own when it uses
another file's definitions). With `-v` the IR and register dump are still
printed.

- `BuildOptions::checkOnly`, set by `--check`; `compilePipeline` returns
  after code generation.
- **Tests: 307 → 308** (`Tests/test_files.cpp`): a two-file project checks
  clean without creating `build/`, and an error in the second file is
  reported in that file, again without writing anything.

---

# `--symbols`: definitions, references and types for editors

`--symbols` (implies `--json`) adds a `symbols` object to the JSON document:
every definition (classes with their layout, fields, methods, functions,
file functions, globals, constants, parameters, locals), every reference
to one with the definition's id, and the type of every name in an
expression. See "Symbols for editors" in the README. Fractal Editor uses it
for Quick Help, jump to definition, Find References and Rename across a
project's files.

- `Analysis/SymbolIndex.h`: the index. `ErrorHandler::enableSymbols()`
  creates one; the analyzer fills it when it exists (`record`, `referTo`,
  `typeAt`) and `toJson` writes it.
- Definitions are recorded where the analyzer declares them: classes and
  their fields and methods in pass 1 (`declareTypes`, `computeLayout`),
  functions in `declareFunctions` (with their signature), globals and locals
  in `visit(VariableDefinition)`, parameters in `analyzeParameters` (not the
  hidden `this`). Class layouts are copied in at the end of `analyze()`.
  `SymbolEntry::symbolId` links a scope entry to its definition.
- References and types are recorded in `visit(Identifier)`, `visit(Call)`,
  `analyzeMethodCall`, `visit(MemberAccess)` and `visit(ObjectLiteral)`. A
  member used by name inside a method is analyzed as `this->member`, so the
  JSON keeps the last type recorded at a position (the member's), and each
  reference once.
- Positions become line and column with a per-file table of line starts.
- **Tests: 308 → 313** (`Tests/test_symbols.cpp`): definitions with types,
  signatures and layouts; references across files, through pointers, by
  name in methods and in object literals; types of names; symbols of the
  parts that analyze when there are errors; no `symbols` without the flag.

---

# Class names in types are references

`--symbols` now also reports every class name written in a type —
`let p: (Vec)`, `[Vec, 4]`, field, parameter and return types — as a
reference to the class, so editors can find and rename them with the rest.

- `UserDefinedType::position`: where the parser read the class name (empty
  for types the compiler builds itself). `validateType` keeps it when it
  resolves the class, and records the reference there.
- "Unknown type 'X'" now points at the class name in the type rather than
  at the variable, parameter or function it belongs to.
- **Tests: 313 → 315** (`Tests/test_symbols.cpp`): class names in field,
  pointer, array, parameter, return and local types; the unknown-type
  position.

---

# Booleans, `%`, bitwise operators, shifts, compound assignment

## Booleans

- `bool` is now its own type (it used to be another name for `i32`), with
  the literals `true` and `false`. Comparisons, `and`, `or`, `!` and
  object `==` produce `bool` (they used to produce `i32`).
- Like C, a bool is 0 or 1 as a number: `true + 1` is 2, `(a < b) + w` is
  an `i64`. Two bools keep `==` `!=` `&` `|` `^` as bools. A number or
  pointer converts to `bool` wherever one is expected (`let b: bool = n;`
  means `n != 0`, folded for constants), and bools convert to integers
  (`return a < b;` in an `i32` function still works). Conditions take a
  bool, a number or a pointer.
- A bool is 4 bytes, like `i32`.

## `%`, `&`, `|`, `^`, `<<`, `>>`

- On integers, with the usual widening. `%` has the sign of its left side
  (C's rule). `>>` is arithmetic (keeps the sign). A shift's result has its
  left side's type, and the count is converted to it.
- **Precedence** (highest first): `* / %`, `+ -`, `<< >>`, `&`, `^`, `|`,
  comparisons, `== !=`, `and`, `or`. Unlike C, the bitwise operators bind
  tighter than comparisons, so `x & 1 == 0` means `(x & 1) == 0`.
- **Constants:** global initializers and field initial values can now use
  every operator on literals (`const FLAGS: i32 = 1 << 4 | 3;`). Division by
  zero is not a constant. Constant casts to `i32` now wrap like the code
  would, and casts to `bool` normalize to 0 / 1.

## Compound assignment

`+= -= *= /= %= &= |= ^= <<= >>=`. The target is evaluated once:
`a[f()] += 1` calls `f` once. Pointers move with `p += n` / `p -= n`. The
result must fit the target ("Cannot use '-=' on '(i32)': the result is
'i64'"). `const` targets, `.size` and method-call results can't be assigned.

**How:** the analyzer rewrites `x op= y` as `x = <current> op y`, where
`<current>` is a new `CompoundValue` node standing for x's current value.
The right side is then checked by the normal binary-operator rules,
including pointer scaling and conversions. The IR builder evaluates the
target once:
- a variable or a local's stack slot is updated in place;
- anything else is loaded from its address, combined, and stored back.

The bounds-check pass reads `CompoundValue` as its target, so loops
counting with `i += 1` still lose their checks.

## Back end

- **New IR operations:** `Mod`, `BitAnd`, `BitOr`, `BitXor`, `ShiftLeft`,
  `ShiftRight`.
- `%` uses `idiv` like `/` and takes the remainder from `rdx`.
- `and`/`or`/`xor` are validated like `add` (32-bit immediates, one memory
  operand).
- **Shifts:** a constant count is an immediate. A variable count must be in
  `cl`, but `rcx` may hold an allocated value, so the shift is done in `r10`
  while `rcx` is parked in `r11` (both are scratch registers), then
  restored.
- **Lexer:** new tokens `|`, `<<`, `>>`, `%=`, `&=`, `|=`, `^=`, `<<=`, `>>=`.
  `<` and `>` are lexed in one place, covering all four forms of each.

## Tests: 315 → 331

- **Lexer (2):** the new tokens, including `<<<`; `true` and `false`.
- **Parser (4):** bitwise above comparisons; the full precedence chain;
  `%` with `*`; `true` and compound-assignment nodes.
- **Analyzer (5):**
  - bool results;
  - bools as numbers and conversions;
  - types of the bitwise operators and `%`, with errors on pointers and
    strings;
  - compound assignment (allowed forms, plus six errors);
  - constant folding of globals (division by zero isn't a constant).
- **IR (4):**
  - a compound assignment to a variable is updated in place;
  - through an address, the address is computed once;
  - an integer becomes a bool by comparing it with zero;
  - loops counting with `i += 1` lose their bounds checks.
- **End to end (1):** `Tests/programs/operators.frc`, with and without
  register allocation. It includes a variable shift count with live values
  in `rcx`, and `popcount` written with `&=` and `>>=`.

All existing tests pass unchanged. Comparisons now produce `bool`, but the
programs that used them as numbers keep working through the bool-to-integer
conversion.

---

# Enums

```frc
enum Color { Red, Green, Blue }                   // 0, 1, 2
enum Status { Ok = 200, Created, NotFound = 404 } // 200, 201, 404

let c = Color.Green;
if c == Color.Red => ...
weights[Color.Blue] = 3;
```

## Rules

- **Values:** a value without `= n` is one more than the previous one (the
  first is 0). `= n` is an integer constant, operators on literals
  included. Values must fit in 32 bits. A trailing comma is allowed.
- **Access:** values are written `Enum.Value`, which needs a `.`; a
  variable with the enum's name would hide it, but such a name clash is
  already an error.
- **Typing:** each enum is its own type, stored as an `i32`, and works for
  variables, fields (with initial values), globals, parameters, results and
  arrays.
- **Comparisons:** values of the same enum compare with `==` `!=` `<` `>`
  `<=` `>=`. Arithmetic, conditions, comparing with numbers or with another
  enum, and assigning to `Enum.Value` are errors.
- **Conversions:** an enum value converts to an integer where one is
  expected: assignments, arguments, array indexes. Integers don't convert
  to enums.
- **Names:** enums share one namespace with classes, functions and globals.
  "Enum 'E' is already defined", "Enum 'E' has the same name as a class",
  "Function 'E' has the same name as an enum", "Class 'E' has the same name
  as an enum".
- **Errors in enums:** a duplicate value name (with a note), a value that
  isn't constant ("The value of 'E.A' must be an integer constant", even
  for a call), and a value too big for 32 bits. Enums can't be in
  `<external>`.

## How

- **Types:** `EnumInfo` (name and values) is owned by the new
  `EnumDefinition` node. `EnumType` points at it and has a new
  `TypeInfo::Enum`; `sameType` compares names.
- **Pass 1:** the analyzer declares enums and computes their values
  (`declareEnum`), before classes' layouts, so fields can have enum types.
  `validateType` resolves an enum's name in a type to its `EnumType`.
- **Values:** `Enum.Value` is checked in `visit(MemberAccess)` before the
  left side is analyzed. It is replaced (via `m_replacement`) by an
  `IntegerLiteral` typed with the enum, so the rest of the compiler only
  ever sees a constant: global initializers and field initial values fold
  it, and the IR builder emits an immediate.
- **Parser:** `enum` definitions, with error recovery. An error inside an
  enum skips to its `}` and keeps parsing the section; before, any error
  would have ended the `<define>` section. Recovery also stops at `enum`.
- **`--symbols`:** enums (`kind: "enum"`) and their values (`kind:
  "enumerator"`, `container` the enum, `signature` `"Red = 0"`) are
  definitions. References are recorded for the enum's name in types and in
  `Color.Red`, and for the value.
- **Merged duplicate check:** one check now covers class/enum duplicates
  (`typeNameTaken`), and `classNameClash` also covers enums.

## Tests: 331 → 341

- **Parser (3):** enums with and without values; three errors in a section
  that still parses the function after them; enums in `<external>`.
- **Analyzer (4):**
  - counting values, including negative and folded ones;
  - typing and the eight errors;
  - enums in classes, globals and functions;
  - definition and name-clash errors.
- **IR (1):** `Status.Missing` is the constant 404.
- **Symbols (1):** enum and value definitions, plus references in a type,
  in `Color.Green` and in a comparison.
- **End to end (1):** `Tests/programs/enums.frc`, with and without register
  allocation.

---

# Casts and `match`

## Casts: `type(expr)`

A built-in type's name followed by a value in parentheses converts it:
`i32(w)`, `i64(n)`, `bool(x)`, and `Color(2)` for enums (it parses as a call;
the analyzer turns it into a conversion).

| From → to | Meaning |
|---|---|
| integer → integer | wraps to fewer bits, sign-extends to more |
| integer / pointer → `bool` | not zero |
| `bool` → integer | 0 or 1 |
| pointer → `i64` / `u64` | its address |
| enum → integer | the value's number |
| integer → enum | the value with that number (not checked) |
| a type → itself | nothing |

Anything else is "Cannot convert 'X' to 'Y'". Explicit casts fold in
constants (`const A: i32 = i32(5000000000);`). They use the existing
`CastExpression` node with `isExplicit` set; the IR builder already handled
every conversion above.

## `match`

```frc
match expr {
    1 => stmt;
    2, 3 => { ... }
    else => ;
};
```

- **Matched value and arms:** the value is an integer, bool or enum. Arm
  values are constants of its type. Each arm has one or more values, and a
  value may appear in only one arm. `else` is optional and must be last.
  An arm's body is any statement, `;` included. The `;` after the closing
  `}` is optional.
- **Evaluation:** the value is computed once and compared with the arms in
  order; the first equal one runs, with no fallthrough. With no match,
  `else` runs, or nothing. `break` / `continue` in an arm belong to the
  enclosing loop.
- **Warnings and returns:** a match on an enum without `else` warns about
  the values it leaves out. A match covering every value (an `else`, all
  of an enum's values, or both bools) whose arms all return counts as
  returning on every path.
- **Errors:**
  - "Can only match integers, bools and enums";
  - a value of the wrong type (another enum, an enum in an integer match);
  - non-constant values;
  - a value matched twice (with a note);
  - `else` not last, or given twice;
  - an empty match;
  - an arm without a statement.

**How:**
- **Parser:** `MatchStatement` / `MatchArm` nodes. While the matched value
  is parsed, `x {` isn't read as an object literal (inside parentheses and
  call arguments it still is). Errors inside a match recover at the next
  arm.
- **Analyzer:** checks and folds the values, and computes `exhaustive`.
  `alwaysReturns` and `containsBreak` look into the arms.
- **IR:** one compare-and-jump per value, then a jump to `else` (or past
  the match), then each arm's code. A constant matched value goes into a
  temp first, since x86 has no `cmp imm, imm`.
- **Bounds-check elimination:** each arm starts from the facts that held
  before the match. Afterwards, anything any arm assigned is forgotten.
  Without this, an assignment inside an arm could have left a bounds check
  wrongly removed; a test covers it.

## Tests: 341 → 354

- **Casts (3):** the parser (and `i32 + 1` needing parentheses); allowed
  and rejected conversions; constant folding.
- **Parser (3):** arms, several values, `else`, the trailing `;`; the matched
  value followed by `{` isn't an object literal; empty match and missing
  arm statement.
- **Analyzer (4):** value rules and six errors; the missing-values warning;
  returning on every path (enum, `else`, bool; not when a value is missing
  or an arm falls through); `break` in an arm.
- **IR (2):** one compare per value; an assignment in an arm keeps the
  bounds check after it.
- **End to end (1):** `Tests/programs/match.frc`, which covers match on
  enums, integers, bools and constants, `break` from an arm, and casts.
  Run with and without register allocation.

---

# Enums whose variants carry values, and bare names in `match`

```frc
enum Node {
    Number(i32),
    Text(str),
    Empty
}

let a: Node = Node.Text("Hello");
match a {
    Text => puts(a.extract(Text));
    else => ;
}
```

## Rules

- **Declaring:** a variant can carry a value of any sized type, written
  `Variant(T)`: integers, strings, classes, arrays, pointers, other enums.
  The enum then holds one variant at a time (a tagged union).
- **Making one:** `Enum.Variant(value)` (the value converts like an
  argument, and array literals work), or `Enum.Variant` for a variant
  without a value. Errors: a missing or extra value, the wrong type, an
  unknown variant.
- **Reading:** `x.extract(Variant)` (or `extract(Enum.Variant)`) is the
  value, typed as the variant's. It is checked at run time: if `x` holds
  another variant, the program prints `file:line:column:
  extract(Node.Text) on a value that is another variant` to stderr and
  exits with 102. Extracting a variant without a value, a non-variant, or
  reading `x.field` are compile errors.
- **Matching:** `match` compares the variant. Missing variants are warned
  about, and exhaustive returning matches count as returning, as for other
  enums.
- **As a value:** copied, assigned, passed, returned (with Fractal's object
  convention), stored in arrays, fields and globals (constant
  initializers), and pointed to. A new one is the first variant carrying
  zero.
- **Not allowed:** `==` / `!=` (use `match`), passing one to a C function,
  and an enum carrying itself directly (through a class too). Carry a
  pointer instead: `Cons((Cell))`.

## Bare names in `match` arms

In a `match` on any enum, an arm can name a value without the enum's name:
`Red =>` is `Color.Red =>`. `Color.Red` still works. This is only for
match arm values (and `extract`'s argument); elsewhere values need the
enum's name.

## How

- **Layout:** such an enum is laid out like an object, so all of the
  object machinery (copies, parameters, results, arrays, fields, pointers)
  applies. It is a 4-byte tag, then room for the largest value, aligned for
  the strictest one.
  - Its type is a `UserDefinedType` whose `StructLayout` has `enumInfo`
    set.
  - The layout's only fields are a hidden `$tag`, whose initial value is
    the first variant, and `$value` (zeros). That makes "first variant,
    carrying zero" the default everywhere initial values apply.
  - `computeEnumLayout` runs with class layouts and shares their cycle
    detection (`ensureLayout`).
- **New nodes:** `EnumValue` (made from `Node.Text(...)`) and `EnumExtract`
  (made from `x.extract(V)`), both created by the analyzer through
  `m_replacement`.
  - In the IR, an `EnumValue` stores the tag and the value; `let` and
    `return` build it in place.
  - An `EnumExtract` loads the tag, compares, calls the generated
    `__fractal_extract_error` handler (never returns) on a mismatch, and is
    then the value's place.
- **Matching:** a match on such an enum (`MatchStatement::onTag`) loads
  the 4-byte tag and compares it.
- **Arm names:** `variantOf()` resolves `Variant` / `Enum.Variant` for
  match arms and `extract`, and records `--symbols` references.
- **Constants:** global initializers fold `Enum.Variant(constant)` into
  tag and value pieces.

## Tests: 354 → 364

- **Parser (1):** variants with value types.
- **Analyzer (4):**
  - layouts (tag, value offset, size, alignment);
  - making and reading values, with eight errors;
  - bare names in match arms (both enum kinds, a wrong variant, a variant
    matched twice, the missing-variant warning);
  - definition errors (an enum containing itself directly or through a
    class, `[T]`, C functions).
- **IR (2):** a value built in place with the checked extract and its
  handler; a match compares the 4-byte tag.
- **Symbols (1):** variant references in a construction, a bare match arm
  and `extract`; `extract`'s type.
- **End to end (2):** `Tests/programs/enum_values.frc` covers everything
  above, including a recursive list summed through pointers, with and
  without register allocation. `extract_wrong.frc` exits with 102.

---

# Enums in `--symbols`: layouts and what variants carry

- An enum's definition now has a `layout`: 4 bytes for a plain enum; for
  one whose variants carry values, its size and alignment, a `tag` field
  (i32 at 0) and a `value` field (where the carried value starts, sized for
  the largest).
- A variant's `signature` names what it carries: `At(P) = 1`, `Empty = 2`.
- Filled in by `recordLayouts()` once enum layouts are computed.
- **Tests: 364 → 365** (`Tests/test_symbols.cpp`): both layouts, both
  signatures, references to variants as `Color.Green`, as a bare name in a
  match arm and in `extract(...)`.

---

# Standard library

Two files under `std/`, compiled with the program when `--std` is given or
`build_config.json` has `"Std": true` (`Fractal create` sets it; existing
projects and `-f` builds are unchanged unless they opt in):

- **`std/c.frc`**: only an `<external>` section declaring about 75 C
  functions once: printing and formatting (`printf`, `fprintf`, `snprintf`,
  `scanf`, `puts`, …), files, memory, strings, conversions, `ctype.h`,
  `rand`, `exit`, `getenv`, `system`, `time`. It uses `i64` for `long long`
  and `size_t`, and the `llabs` / `atoll` / `strtoll` forms, so the
  declarations are right on Windows too, where `long` is 32 bits.
- **`std/std.frc`**: Fractal code built on those functions.
  - printing (`println`, `printInt`, …);
  - `panic` / `assert`;
  - integer math (`min`, `max`, `clamp`, `sign`, `power`, `gcd`, `lcm`,
    `isqrt`, `isPrime`);
  - strings (`streq`, `startsWith`, `endsWith`, `contains`, `concat`,
    `repeat`, `intToStr`, `parseInt`, `prefix`, `split`);
  - `StringBuilder`, `I64List` (with quicksort) and `StrList`;
  - `readLine(): Line` with `enum Line { Text(str), End }`;
  - randomness and time;
  - array sums and sorts;
  - `class File { }` for C's `FILE`.

## How it's built in

- **Finding the files:** `--std-path <dir>`, else `$FRACTAL_STD_PATH`,
  else the `std/` folder of the source tree (`FRACTAL_STD_DIR`, set by
  CMake). A missing library is an error that says which file is missing.
- **Library files** (`ProgramFile::isLibrary`) can only contain
  definitions. Their definitions come first in the program, so a program
  defining a name the library uses gets the error at its own definition,
  with a note: "'println' is part of the standard library, defined here
  (choose another name)".
- **Only what's used:** a program contains only the library code it uses.
  `IRBuilder::pruneUnused` keeps the program's own functions and every
  library function reachable from them through calls. Library functions
  are marked `FunctionDefinition::fromLibrary` → `IR::Function::library`.
  It also drops C declarations nothing calls and string literals nothing
  uses, and adds the runtime-error handlers (bounds, extract) only if
  remaining code calls them. A hello world with `--std` contains `main`,
  `println` and one `extern printf`: the same size as without the library.
  String labels now come from a counter, since pruning removes entries.

## Language additions it needed

- **`...` in C functions:** `fn printf(format: str, ...): i32;`. Extra
  arguments may be numbers, bools and enums (passed as `i32`), pointers
  and strings; anything else is an error. Calls need at least the declared
  arguments ("'printf' expects at least 1 argument, but got 0"). Only
  `<external>` / `@external` functions can be variadic, and `...` must be
  last. Implemented as `FunctionType::variadic`; the IR passes the extra
  arguments like any others.
- **`(null)` is `void *`:**
  - any pointer or `str` converts to `(null)`, and `(null)` converts to any
    pointer or `str`;
  - `p + n`, `p - n` and `p - q` on `(null)` count bytes (GNU C's rule);
  - dereferencing and indexing it stay errors.

  Before this, `(null)` was only the type of `&null`, and nothing converted
  to it.

## Tests: 364 → 375

- **`Tests/test_std.cpp` (9):**
  - every library function's output, including a 300-character line read
    through `readLine`;
  - `panic` exits with 1;
  - a hello world contains no unused library code, C functions or bounds
    handler;
  - a clash with a library name, and the same program without `--std`;
  - library files with top-level code, and a missing library;
  - a `"Std": true` project made by `Fractal create` builds;
  - `...` with numbers, i64s, strings, bools and enums, and its three
    errors;
  - `(null)` conversions and byte arithmetic, end to end.
- **Parser (1):** `...` parses and must be last.

---

# Bytes: real 1- and 2-byte integers, characters, string bytes

- **Small integers:** `i8` / `u8` are 1 byte and `i16` / `u16` 2 bytes in
  memory (locals, arrays, fields, globals). Before, they were stored as
  `i32`, and integer literals didn't even convert to them. Like C, they
  become `i32` in arithmetic, comparisons and unary operators, so `u8(200)
  + 100` is 300; storing back wraps (`let b: u8 = 250; b += 10;` gives 4).
  Passing one to `...` widens it to `i32`, as C does.
- **Unsigned widening:** `u8` / `u16` / `u32` / `u64` now widen with zeros
  (a new IR `ZeroExtend`, emitted as `movzx`, or a 32-bit `mov` for 32-bit
  sources). Signed ones still widen with their sign (`movsx` / `movsxd`).
- **Characters:** `'a'` is the `u8` 97, and escapes like `'\n'` work. A
  literal must be exactly one byte: "A character literal holds one byte;
  use "..." for a string". It used to fail in code generation.
- **String bytes:** `s[i]` reads or writes a string's byte as a `u8`.
  `str` converts to and from `(u8)`, a `[u8, N]` array converts to `str`,
  and an array passed to `...` passes its first element's address, as C
  does.
- **Constants:** conversions wrap to the target's size and sign:
  `u8(300)` is 44, `i8(200)` is -56, `u16(-1)` is 65535. The analyzer and
  the IR share one `fitConstant`.
- **Objects:** classes with small fields are laid out with their real
  alignment, so sizes need not be multiples of 4. Copies, zeroing and
  global object images now work byte by byte past the last 8-byte word.
  Global images are emitted as bytes (`db`), and globals can be `db` / `dw`
  too. C functions can't take or return an object whose size isn't a
  multiple of 4 yet (an error says so).
- **Standard library:** new `toUpper`, `toLower`, `trim` and `indexOfChar`,
  written in Fractal with `s[i]`.

**Tests: 375 → 383.**
- **Analyzer (5):** sizes, promotion types and a class layout with small
  fields; character literals and their two errors; conversions between
  `str` and `(u8)`; constant wrapping; the C-object size error.
- **IR (2):** zero- vs sign-extension; a string index loads one byte with
  no scaling.
- **End to end:** `Tests/programs/bytes.frc`, with and without register
  allocation.
- **Standard library:** the new string functions are added to its test.

---

# Floating point

`f32` and `f64` now compile (they used to fail in code generation).

- **Literals:** `1.5`, `1e-3` are `f64`; `f32(1.5)` is an `f32`.
- **Operators:** `+ - * /`, comparisons and unary `-`. Comparisons follow
  IEEE: NaN is unequal to everything (`nan != nan` is true; every other
  comparison with NaN is false). `%`, bitwise operators, `~` and using a
  float as a condition are errors.
- **Conversions:** integers convert to floats implicitly (`let x: f64 = 1;`,
  `x * 2`), and `f32` with `f64` gives `f64`. A float converts to an integer
  only with a cast, rounding toward zero (`i64(-7.9)` is -7); assigning one
  to an integer is an error, and so is `n += 0.5` on an integer.
- **Constants** fold: `const A: f64 = 1.5 * 2.0 + 1;`, `f32(0.5)`,
  `i32(-7.9)`, `1.5 < 2.0`.
- **C functions:** float arguments go in SSE registers and float results
  come back in `xmm0`, by each platform's rules.
  - System V: `xmm0`-`xmm7`, then the stack; `al` holds the count for
    variadic calls.
  - Windows: `xmm<position>`, and the general register too.

  So `printf("%f", x)`, `sqrt(x)` and `pow(x, y)` work, and `f32`
  arguments to `...` become `f64`, as in C. C objects with float fields are
  still rejected.

## How

- **Storage:** a float is stored as its bits: in general registers, stack
  slots, fields, arrays and constants, like an integer of its size. So
  copies, loads, stores, objects and calls between Fractal functions needed
  no change, and neither did the register allocator.
- **New IR operations:** `FAdd`, `FSub`, `FMul`, `FDiv`, `FCompare`,
  `FNegate`, `IntToFloat`, `FloatToInt`, `FloatConvert`.
  - Arithmetic loads its operands into `xmm0` / `xmm1` (`movq`, or `movsd`
    / `movss` from memory), computes with the scalar SSE instruction
    (`addsd`, `addss`, ...) and moves the result back.
  - `FCompare` uses `ucomisd` with `seta` / `setae` (operands swapped for
    `<` / `<=`), and `sete & setnp` / `setne | setp` for `==` / `!=`.
  - `FNegate` flips the sign bit.
  - Conversions use `cvtsi2sd`, `cvttsd2si`, `cvtsd2ss` and their `ss`
    forms. Unsigned integers are zero-extended to 64 bits first, and small
    ones widened to 32.
- **Code generator:** `xmm0`-`xmm7` are registers in the code generator
  (never allocated). A `TextInstruction` emits SSE instructions as written.
- **C calls:** `Instruction::argFloat` / `floatResult` mark a C call's
  float arguments and result; `lowerCall` places them by the platform's
  rules.
- **Standard library:** `std/c.frc` declares `math.h` (`sqrt`, `pow`,
  `sin`, `floor`, `fmod`, `strtod`, ...); `std.frc` adds `printFloat`,
  `printlnFloat` and `parseFloat`.

## Tests: 383 → 389

- **Analyzer (3):** float types and mixing; the six things floats can't
  do; constant folding.
- **IR (2):** float operations; float flags on C calls (including `...`).
- **End to end:** `Tests/programs/floats.frc`, with and without register
  allocation. It covers NaN, conversions, `f32`, fields with float initial
  values, `[f64]` parameters, a Fractal function with 10 float parameters,
  C's math functions, and `snprintf` with 10 floats (8 in registers, 2 on
  the stack).
- **Standard library:** its test covers the float functions.

---

# Generics

Classes, enums and functions take type parameters:

```frc
class Box<T> { public value: T; }
enum Option<T> { Some(T), None }
fn largest<T>(a: T, b: T): T { if a > b => return a; return b; }

let b: Box<i64>;
let o = Option.Some(5);                  // Option<i32>
let none: Option<i64> = Option.None;
let m = largest(3, 9);                   // largest<i32>
let n = largest::<i64>(3, 9);
let p = Box::<f64> { value: 2.5 };
```

## Rules

- **Types:** `Name<Type, ...>`, nesting included (`Box<Box<i32>>`: the `>>`
  is split).
- **In expressions:** explicit type arguments are written `Name::<Type>`,
  then a call, an object literal or `.Variant`. `max<i64>(...)` would read
  as comparisons.
- **Inference:**
  - A generic function's type arguments come from its arguments; numbers
    combine like arithmetic (the wider integer, a float over an integer).
  - A generic enum's come from the value it carries (`Option.Some(5)`), or
    from the type the value is going to: a declared variable, an
    assignment's target, or the function's return type
    (`let x: Option<i64> = Option.None;`).
  - When nothing decides them, an error suggests the explicit form.
- **`T(x)`** inside a template converts to `T`'s type.
- **Lazy methods:** a generic class's methods are checked and compiled only
  if something calls them, so `List<Point>` works even though `List.sort`
  uses `<`.
- **Errors in a template's code** carry a note naming the instance and
  where it was made: "In 'largest<P>', made here".
- **Other errors:** a missing or wrong number of type arguments, type
  arguments on a non-generic type, conflicting inferred types, and type
  parameters on methods.

## How

- **Templates:** the parser turns a definition with `<T, ...>` after its
  name into a `GenericDefinition`. That node holds its parameters, its own
  tokens, and a parse of the template with the parameters as plain names,
  which is used to infer types from function parameters and enum payloads.
- **Instances:** the analyzer makes an instance per distinct list of type
  arguments (`instantiate`). It parses the template's tokens again with
  each parameter replaced by its type (`Parser::instantiate`; `parseType`
  substitutes) and renames the definition to `Box<i64>`. It then declares
  the instance like any definition: its types, layout and signatures
  immediately, its body after the program's own code. Instances join the
  program's definitions, so the rest of the compiler needs nothing new.
  - Instances are cached by name.
  - Instances that keep making deeper ones stop at depth 32, with an error.
  - Instances made from library templates count as library code, and are
    left out when unused.
- **Lazy methods:** a generic class's methods are marked `lazy`. A method
  call queues its body for checking; the IR builder skips methods that
  were never checked.
- **Symbols:** instance names like `Box<i64>.get` are kept in the IR. In the
  assembly, characters NASM symbols can't hold become `$` plus their hex
  code. Source names never contain `$`, so this can't clash.
- **`ErrorHandler::addNoteToErrorsFrom`** adds the instance note to the
  errors found while checking an instance.

## Standard library

- **`min`, `max` and `clamp` are generic:** they work on any number type.
  `min(3, 9)` is now an `i32`; it was an `i64` before.
- **New `sizeOf::<T>()`:** the size of a `T`, taken from pointer arithmetic.
- **New generic `List<T>`:** `push`, `pop`, `get`, `set`, `at` (an
  element's address), `size`, `isEmpty`, `indexOf`, `contains`, `sum`,
  `reverse`, `sort`, `clear` and `release`. `I64List` and `StrList` stay.

## Tests: 389 → 401

- **Parser (3):** templates, type arguments in types and expressions (with
  `>>`), methods with type parameters.
- **Analyzer (5):** one instance per type; inferred, widened, given and
  expected type arguments; six errors; the instance note; lazy methods.
- **IR (1):** instance names; an unused method left out.
- **End to end:** `Tests/programs/generics.frc`, with and without register
  allocation.
- **Projects (1):** a generic defined in one file and used in two others.
- **Standard library (1):** `List<T>` with `i32`, `str`, `Point` (changed
  through `at`) and `f64`, plus the generic `min`, `max` and `clamp`, and
  `sizeOf`.
# `-g`: debug builds

For debuggers (Fractal Editor drives LLDB with it):

- **Line table:** after each `; line N <file>` marker the assembly gets a
  NASM `%line N+0 /absolute/file` directive, and nasm runs with
  `-g -F dwarf` (macOS; `-F cv8` on Windows), so the object file maps
  instructions to source lines. Breakpoints and stepping work by line.
- **Variables in memory:** register allocation is off and every parameter
  is stored, even one the function never reads.
- **`<name>.debug.json`** next to the `.asm`: each function's symbol, file
  and line, and its variables — name, source type, declaration line,
  `[rbp + offset]`, size, and `indirect` when the slot holds the value's
  address (object and array parameters; an array parameter's count is the
  variable `<name>.size`) — plus the globals. NASM can't write DWARF
  variable information, so this is how a debugger finds and types values.
- **How:** `IR::TempInfo` gains the type, declaration line and `indirect`;
  `IR::Function::stackObjectInfo` names local arrays and objects; the
  code generator records each named temp's slot and each named stack
  object's offset (`CodeGenerator::debugFunctions`); `IntelCodeEmission::
  setDebugLines` writes the directives.
- **Tests: 375 → 378** (`Tests/test_debug.cpp`): `%line` with the absolute
  path (and none without `-g`); the variable map (scalars, a local array,
  object and array parameters with `indirect`, an object local, a global);
  the `-g` program runs with the same result.

---

# Constructors and destructors: `init()` and `destroy()`

- **`Class(args)`** makes an object: its fields at their initial values,
  then `Class.init(&object, args)`. `let p: Class;` runs an `init()` without
  parameters. Without `init()`, `Class()` (no arguments) is the default
  object. Generic classes: `Box::<i64>(4)`, or `Box(4)` where `Box<i64>` is
  expected.
- **`destroy()`** runs when a local object goes out of scope — end of its
  block, `return`, `break`, `continue` — newest first. `return p;` of a
  local moves it to the caller.
- **Rules** (each an error naming the alternative): no direct `init()` /
  `destroy()` calls; both return nothing and `destroy()` takes no
  parameters; objects with `destroy()` aren't copied, assigned, passed by
  value or held in fields, arrays or globals (use a pointer); a new one must
  be stored in a variable or returned; no globals of classes with `init()`;
  a private `init()` only from the class's methods.
- **How:** the analyzer turns `Class(args)` into an object literal with an
  `initCall` (a call to `Class.init` without `this`; `constructObject`).
  `m_ownedTarget` marks the one expression allowed to make a new object with
  `destroy()` (a `let` initializer or a returned value). `ReturnStatement::
  movedLocal` names a local that moves to the caller. The IRBuilder builds
  the object, then calls `init` with its address (`callArguments` is shared
  with ordinary calls); `m_destroyScopes` holds each block's objects with
  `destroy()`, called at the block's end and by `return` (after the value is
  taken), `break` and `continue` (down to the loop's depth). Generic
  instances' `init` / `destroy` are compiled when used (`useMethod`).
- **Tests: 404 → 406:** `Tests/programs/constructors.frc` (the order of
  init / destroy through blocks, a loop with `continue` and `break`, an early
  return, a returned local, a no-argument init, `Class()`, a generic class;
  with and without register allocation) and the analyzer's rules (19 checks,
  generic forms included).

---

# Generic constructors infer their types from `init()`

`Box(4)` for `class Box<T> { public init(v: T) ... }` is a `Box<i32>`:
the template's `init` parameters are matched against the arguments' types
(the same `unify` generic function calls use), so `Pair(1, 2.5)` is a
`Pair<i32, f64>` and `Holder(&n)` a `Holder<(i64)>`. An expected type
(`let b: Box<i64> = Box(4);`) still wins, and `Box::<i64>(4)` still works.
When `init()` doesn't mention a type parameter: "Can't tell what 'T' is
from the arguments of 'E(...)'; write E::<T>(...) with the types".
`inferConstructed` analyzes the arguments once (`constructObject` doesn't
analyze them again).

**Tests:** the analyzer's constructor rules (inferred one- and
two-parameter instances, a pointer argument, the error) and
`Tests/programs/constructors.frc` (an inferred `Box(7)`).

---

# `-g` on macOS: the compiler writes the DWARF line table

NASM's own line information for Mach-O (`nasm -g -F dwarf`) is wrong in two
ways that broke debugging: every source file is recorded in the folder of
the .asm file (whatever folder it's in), and once the line program passes
roughly 940 bytes (a few hundred source lines) its last sequence is never
terminated, so LLDB ignores the whole table and no breakpoint resolves.

With `-g` on macOS NASM now runs without `-g`, and the emitter writes the
DWARF itself (`IntelCodeEmission::writeDwarf`):

- each line marker defines `__fractal_line_N equ $ - $$` (its offset in
  .text, which is its address in the object file; LLDB reads a .o's DWARF
  addresses as stored, without relocations), as does each function's end;
- `__debug_line` (DWARF 4): the source folders and files with their real
  directory indexes, and one terminated sequence per function
  (`DW_LNE_set_address`, `DW_LNS_set_file`, `DW_LNS_advance_line`,
  `DW_LNS_fixed_advance_pc` with the difference of two offsets, `DW_LNS_copy`,
  `DW_LNE_end_sequence`);
- `__debug_info` with one compile unit (name, folder, line table, address
  range) and its `__debug_abbrev`.

`equ` names are absolute symbols, so they neither become frame names nor
split NASM's local labels. Windows keeps NASM's `-g -F cv8` with `%line`.

**Tests:** `Tests/test_debug.cpp` checks the sections, the offsets, no
`%line`, and (with `dwarfdump`) a terminated line table naming `prog.frc`
in its folder.

---

# A larger standard library, in modules

- **Modules:** `std/` is now `c.frc`, `std.frc` (printing, errors, math,
  randomness, time), `strings.frc`, `collections.frc`, `io.frc` and
  `arrays.frc`. The compiler loads `c.frc` and `std.frc`, then every other
  `.frc` file in the folder by name. `Fractal --std-files` prints the files.
- **Generic types:** `Option<T>` and `Result<T, E>` (with `unwrap`,
  `unwrapOr`, `expect`, `isSome`, `okOr`, ...), `Pair<A, B>`, `Triple<A, B,
  C>`, `Stack<T>`, `Queue<T>`, `Deque<T>` (a ring buffer), `Map<K, V>` and
  `Set<T>` (open addressing, FNV-1a over the key's bytes), `StrMap<V>` and
  `StrSet` (text keys).
- **`List<T>`** gains `first`, `last`, `insert`, `removeAt`, `remove`,
  `swap`, `lastIndexOf`, `countOf`, `smallest`, `largest`, `isSorted`,
  `binarySearch`, `shuffle`, `fill`, `extend`, `copy`, `slice`, `dedup`,
  `equals`, `truncate`, `reserve` and `data`; `sort` is now a quicksort.
  `listOf(array)` and `range(start, end)` make lists.
- **Strings:** `indexOf`, `lastIndexOf`, `lastIndexOfChar`, `countOf`,
  `substring`, `replace`, `reverseStr`, `padLeft`, `padRight`, `trimStart`,
  `trimEnd`, `isBlank`, `equalsIgnoreCase`, `capitalize`, `floatToStr`,
  `boolToStr`, `charToStr`, `tryParseInt`, `tryParseFloat`, `lines`, `words`,
  and character tests (`isDigit`, `isLetter`, ...). `StringBuilder` appends
  in place (it used `strcat`) and gains `appendLine`, `appendFloat`,
  `appendBool`, `appendRepeated`, `isEmpty` and `toOwned`. `StrList` gains
  `pushCopy`, `pop`, `set`, `isEmpty`, `contains`, `sort`, `reverse` and
  `clear`.
- **Math:** generic `absolute`, `between` and `swap`; `isEven`, `isOdd`,
  `factorial`, `fibonacci`, `digitCount`, `pi`, `toRadians`, `toDegrees`,
  `lerp`, `approxEqual`, `roundTo`, `printChar`. **Random and time:**
  `randomFloat`, `randomBool`, `seedRandomWith`, `millis`, `Stopwatch`;
  `randomInt` uses 45 random bits (Windows' `rand()` gives 15).
- **I/O:** `readInt`, `prompt`, `eprint`, `eprintln`, `readFile`,
  `readLines`, `writeFile`, `appendFile`, `fileExists`, `deleteFile`.
- **Arrays:** generic `arraySum`, `arrayMin`, `arrayMax`, `arrayIndexOf`,
  `arrayContains`, `reverseArray`, `fillArray`, `sortArray`,
  `isSortedArray`, `binarySearchArray`.

## Fix: nested type lists in generic definitions

`List<List<K>>` inside a generic class or function failed to parse
("Expected '>' after the type arguments"): splitting the `>>` changed the
token, and a template's tokens are parsed again for each instance. The
parser now remembers that the first half was used (`m_halfGreater`).

## Fix: a generic enum value takes the type it's going to

`return Result.Ok(4);` in a function returning `Result<i64, str>` was an
error ("Cannot return type 'Result<i32, str>' …"): the value's own type
decided first. Now a declared variable, an assignment's target or the
function's return type decides, and the value converts to it (an `i32` 4
becomes an `i64`; a `str` where an `i64` is carried is still an error).

## Unknown generic types

`let l: List<i64>;` without a `List` said "'List' is not generic: it takes
no type arguments". It now says "Unknown type 'List'", like a type without
arguments; the old message stays for a class or enum that exists.

## Tests: 406 → 408

- **Standard library (2):** a program using every new type and function,
  with its exact output; nested type lists inside a generic class.
- **Analyzer:** an expected type decides a generic enum value (a variable,
  an assignment, a return), and its error; an unknown generic type.

---

# Array literals as call arguments

`sum([1, 2, 3])`, `listOf([2.5, 1.5])`, `sortArray([3, 1, 2])`,
`f(p)` with `p: (i64)` given `[7, 8]`.

- **Types:** the literal is inferred first (for a generic function's type
  arguments), then fitted to the parameter: its elements convert to the
  parameter's element type (`[1, 2]` for an `[i64]` parameter is an
  `[i64, 2]`). A `[T, N]` parameter needs N elements. Errors name the
  argument: "Cannot store a value of type 'str' in 'argument 1 of sum',
  whose elements are 'i64'".
- **Where it lives:** the caller builds it in a fresh stack temporary for
  each call (`IRBuilder::address` of an `ArrayList` → `placeOf`, which
  already built literals in a new stack object) and passes (address, count)
  as for any array. Not in the data section like strings: array parameters
  are writable, so a shared copy would keep a callee's changes for the next
  call, and elements needn't be constants.
- **Only as a whole argument:** `SemanticAnalyzer::analyzeArgument` allows a
  literal for each argument of function, method, generic and constructor
  calls; inside other expressions it's still an error.

**Tests: 408 → 410:** literal arguments to `[T]`, `[T, N]`, `(T)`, a method,
generic library functions, a 2D array, each call in a loop getting a fresh
array (with and without register allocation and `-g`), and the errors. The
analyzer test that said `f([1, 2])` is an error now checks it's allowed.

---

# Inheritance, first step: `class Child inherits Parent`

- **What a child gets:** every field and method of its parent and the
  parent's ancestors. One parent per class; the parent may be a generic
  instance (`inherits List<i32>`), and a generic class may inherit
  (`class Named<T> inherits Box<T>`, which the instance resolves).
- **Layout:** a copy of the parent's layout (same offsets), then the
  child's own fields from the parent's whole size, padding included, so a
  write through a `(Parent)` never reaches the child's fields. Inherited
  fields keep the parent's initial values. A `(Child)` pointer converts
  implicitly to a pointer to any ancestor; nothing converts downwards, and
  objects don't convert by value.
- **Methods:** an inherited method keeps its symbol (`Shape.area`); the
  child's object is a valid `this` for it. Calls are chosen from the static
  type: no virtual dispatch yet.
- **Private members** are usable only in the methods of the class that
  declares them, not in a child's.
- **Errors:** inheriting from itself (directly or in a cycle), from an
  unknown type, an enum or a non-class type; redefining an inherited member
  (no overriding yet), with a note at the inherited one; inheriting from a
  class with `init()` or `destroy()` (a child wouldn't run them yet). A child
  may have its own `init()` and `destroy()`.
- **How:** `inherits` is a keyword; the parser reads the parent with
  `parseType` into `ClassDefinition::parentType`. `SemanticAnalyzer::
  inheritLayout` resolves it and copies its fields and methods;
  `StructLayout::parent` links the layouts, and `StructField::owner` /
  `StructMethod::owner` name the declaring class (privacy checks, error
  messages, and `--symbols` references to inherited fields).
  `analyzeFieldInitials` checks a parent's initial values before its child's,
  in any definition order. `tryCast` accepts the upward pointer conversion
  (a no-op: the parent is at offset 0). `--symbols` gives a class's
  `inherits`. The VS Code grammar highlights `inherits Parent`.

**Tests: 411 → 419:** `Tests/programs/inheritance.frc` (inherited fields,
methods and initial values over two levels, upward pointer conversions,
copies and comparisons of a child; with and without register allocation),
the analyzer (layout, members, privacy, redefinition, every error, generic
parents and children) and `--symbols` (`inherits`, references to inherited
fields). gcc isn't installed here, so the e2e test is skipped in this
environment; the program was linked with MSVC's `link.exe` and returns 42
both ways.

---

# Virtual methods, `super`, and init / destroy chains

- **Overriding:** `public virtual f()` in a class; `public override f()` in
  a class inheriting it, with the same parameters, return type and access.
  Errors: overriding a method that isn't virtual (naming where to add
  `virtual`), `override` with nothing to replace, redefining a virtual
  method without `override`, a different signature or access (with a note
  at the original), and `virtual` / `override` on init(), destroy() or a
  field.
- **Dispatch:** a call through a pointer (`p->f()`, `f()` / `this->f()` in
  a method), `@p` or `p[i]` loads the function from the object's vtable; a
  call on a variable, field, array element or new object, whose class is
  exact, stays direct.
- **`super.f(args)`:** the parent's version of f (own or inherited), called
  directly on `this`. Only method calls; not `super.destroy()`.
- **init():** a child without one is made with its parent's. A child's own
  must start with `super.init(args);` (the only place it's allowed), or gets
  `super.init();` added when the parent's takes no arguments.
- **destroy():** the class's own, then each ancestor's (`destroyChain`); a
  class without its own runs its ancestors'.
- **Objects:** the first class in a chain with a virtual method gets a hidden
  `$vtable` field (8-aligned, after its parent's fields); classes below use
  the same offset. Its "initial value" is the address of the class's vtable
  (`StructField::initialSymbol`), so every way of making an object sets it:
  locals and their arrays, object literals and `Class(args)`, fields, and
  globals (an address in the data, `GlobalVariable::addresses`). A copy
  (`let`, assignment, argument, return) resets the copy's pointer to its own
  class, so a `Shape` copied from a `Rect` through a pointer is a `Shape`.
  Virtual calls inside a parent's init() already reach the child's versions.
- **How:** `virtual`, `override` and `super` are keywords. `StructMethod::
  slot` and `StructLayout::vtable` / `vtableOffset` / `vtableSymbol`
  (`SemanticAnalyzer::addMethod`); overrides are checked once all
  signatures are declared (`checkOverrides`; generic instances made earlier
  wait in `m_overrideChecks`). `Call::virtualSlot` / `vtableOffset` make the
  IRBuilder load `[[this + offset] + 8 * slot]` and emit an IR `Call` with no
  label and the address in `a`; the CodeGenerator moves it to r11 before the
  arguments and emits `call r11`. Each class's vtable is a global of `dq`
  addresses (`Class.$vtable`), and its functions are kept by `pruneUnused`
  and compiled for generic instances (`useMethod`). `analyzeSuperCall`,
  `chainInit` (inserts `super.init()`), `IRBuilder::callDestroy` (runs the
  chain), `resetVtable` (after copies). The VS Code grammar highlights the
  new keywords.

**Tests: 419 → 424:** `Tests/programs/virtual_methods.frc` (overrides over
three levels, dispatch through pointers, `this`, an array of pointers and
`@p`, `super.name()`, `super.init(s, s)`, a copy through a pointer, the
order of a three-level init / destroy chain) and `virtual_edges.frc` (a
vtable added below a class without one, global objects and arrays of them,
a 100-element array, objects in fields and returned by value, a private
override, a virtual method returning an object, generic parents and
children, an inherited destroy()), both with and without register
allocation; analyzer tests for the vtable layout, every overriding error,
`super`, and the init / destroy chains. gcc isn't installed here, so the e2e
tests are skipped in this environment: both programs (and every existing
e2e program) were linked with MSVC's `link.exe` and return what the tests
expect, the new ones also with `-g`.

# Tests: `test "name" { ... }` and `Fractal test`

```frc
<define>
test "adds negative numbers" {
    assert(add(-2, -3) == -5, "-2 + -3 should be -5");
}
<!define>
```

- **Running:** `Fractal test` (a project) or `Fractal test -f file.frc`
  builds the tests as `<name>-tests` and runs each in its own process, so a
  failed `assert`, a `panic`, a bounds error or a crash stops only that test.
  Exit code 0 passes. Text output: `test "name" ... ok` / `FAILED (exit code
  1)` with what it printed, then a count; the exit code is 1 if any failed.
  `--filter <text>` (`--exact`) picks tests; with `--check` they're only
  checked. `--report <file>` also writes the JSON document to a file (for
  any build), so an editor can show the text run in a terminal and still
  read the results.
- **Other builds** check the tests too (errors say `Test 'name'`) but leave
  them out of the program.
- **JSON:** a `tests` list (name, file, range of `test "name"`, status, and
  after a run the exit code, time and output). `--symbols` lists tests as
  `kind: "test"`.
- **How:** `test` is recognized only before a string inside `<define>`
  (`Parser::definitionTest`), so it stays a valid name. A test is a
  `FunctionDefinition` with `testName`; `combineFiles` names it
  `__test_<n>`, warns about two tests with one name, and marks it
  `fromLibrary` outside test builds so `pruneUnused` drops it. In a test
  build, the main file's code is left out (a `fn main` is renamed), and
  `addTestMain` parses a generated `main` (`Lexer::analyzeText`) that calls
  the test numbered `atoi(getenv("FRACTAL_TEST"))`, declaring the two C functions unless
  the program does. `runTests` (Sequence.cpp) runs the tests and fills
  `ErrorHandler::setTests`.

Also fixed: `<algorithm>` is included in Common.h (g++ didn't compile the
analyzer, code generator and emitter without it), and `Fractal -f file.frc`
for a file in the current folder no longer stops with "cannot create
directories".

**Tests: 424 → 434:** `Tests/test_tests.cpp`: parsing (`test` still a name,
a missing body), naming and leaving tests out, the duplicate warning, the
test build's `main`, the JSON list and an error inside a test; with nasm and
gcc, a run (passing, an assert, a bounds error, `return;`, output captured,
the main file's code not run, the program still built separately) and
filters. Its toolchain check also works on Windows (`where`), where these
tests ran with WinLibs gcc and nasm.

# Doc comments

```frc
/// Adds two numbers.
fn add(a: i64, b: i64): i64 { return a + b; }
```

- `///` lines right above a definition document it. The compiler treats them
  as comments; with `--symbols` each definition that has them carries `doc`
  (the lines without `///` and one space, joined with `\n`). Parameters and
  a file's own code have none (a comment above a function isn't theirs).
- The VS Code grammar colors `///` as documentation.
- **Tests: 434 → 435** (`symbols: /// doc comments above a definition`).

# Error codes and `Fractal explain`

```
Error[E0022]: Cannot use '+' between 'i32' and 'str'
main.frc:4:12:      return a + "hi";
...
For what a code means, run: Fractal explain <code>
```

- Every error and warning has a code: `E0001`–`E0120` for errors,
  `W0001`–`W0004` for warnings. The text output shows it as `Error[E0022]:`,
  and the JSON diagnostics carry it as `"code"`.
- `Fractal explain E0022` prints what the code means, with an example and a
  fix. The code can be written `e22` or `E0022`. `explain --all` lists every
  code, and with `--json` both print JSON (`code`, `title`, `explanation`).
  An unknown code exits with 1.
- The codes are given in one place, `Error/Codes.cpp`: a table of codes and
  ordered rules matching the messages. Messages stay as they were, so a
  diagnostic no rule matches has no code. A test checks that every message
  the compiler can report has one.
- **Tests: 435 → 439** (`codes: …`).

# A language server: `Fractal lsp`

- `Fractal lsp` is a Language Server Protocol server on stdin/stdout
  (`Lsp/Server.cpp`): diagnostics as the editor types (with their codes and
  notes), Go to Definition, Find References, Hover (with `///` docs),
  document symbols and Rename, across a project's files. See the README for
  Neovim and Helix setups.
- Each change runs the compiler's own check (`--check --symbols`) in
  process. The editor's unsaved text reaches it through file overlays:
  `setFileOverlay(path, text)` makes `readFile` / `readLine` return the
  text instead of the file's (keyed by absolute path; on Windows any case
  and slash).
- On Windows, stdin and stdout are switched to binary for the server
  (`Content-Length` counts bytes).
- **Tests: 439 → 442** (`lsp: …`: URIs, diagnostics following unsaved text,
  and definition / references / hover / symbols / rename in a project).

# Packages: `Fractal add`, `fetch`, `remove`

- `Fractal add <git-url> [--name n] [--rev r]` clones a repository into
  `packages/<name>`, lists it under `"Packages"` in build_config.json and
  pins its commit in `fractal.lock`; `Fractal fetch` brings every package
  back to its locked commit; `Fractal remove <name>` undoes `add`
  (`Sequence/Packages.cpp`). See the README's Packages section.
- `Fractal build` compiles the packages' `.frc` files as libraries, like
  the standard library: definitions only (`Package files can only contain
  definitions`, E0005), unused ones left out. A package that isn't fetched
  is an error (`Package 'x' isn't fetched: run 'Fractal fetch' in …`,
  E0005); building never uses the network.
- `"PackagesPath"` in build_config.json moves the packages' folder (an
  editor checking a copy of the project points it at the real one).
- git runs with quoted arguments that can't reach the shell (no quotes,
  `$`, `%`, backticks or newlines; nothing starting with `-`), and
  never waits for a password.
- **Tests: 442 → 444** (`packages: …`, with a local repository: add at a
  tag, build, fetch the locked commit rather than the newest, a package
  with top-level code, remove).

# Unsigned arithmetic, `@internal`, keyword hover, and the tests on Windows

- **`u32` and `u64` are unsigned in arithmetic too:** `/`, `%`, `>>`,
  `<` `<=` `>` `>=`, constant folding, and conversions to and from floats
  (IR: `UDiv`, `UMod`, `UShiftRight`, `Below` … `AboveEqual`). Two integers
  of one size, one of them unsigned, combine to the unsigned type like in C;
  before, the right side's type won, so `u + 1` was an `i32`. **This changes
  what existing programs with `u32` / `u64` do.** Comparing one with
  `>= 0` or `< 0` warns (W0005), since it can't be negative.
- **Bounds-check elimination** only trusts `i32` and `i64` variables:
  unsigned ones wrap to large indexes, and `i8` / `i16` ones wrap early. It
  also no longer looks through explicit narrowing (`i32(i) < a.size` says
  nothing about a big `i`), which removed checks that were needed.
- **`@internal` is enforced** (E0013): only the file that defines it can name
  it. The code of a generic definition counts as being in its own file.
- **`Fractal lsp`:** hovering a keyword explains it (`Lsp/Keywords.cpp`, the
  same texts as the Fractal Editor). Rename refuses every keyword of the
  lexer, instead of a separate list.
- **Names the assembler reserves** (`abs`, `to`, `at`, `far`, `r8`,
  `static`…) work on Windows and Linux: they're written `$abs` in NASM.
- **Large stack frames on Windows** (4 KB of locals or more) touch each page
  in order; a function with a big local array could crash before.
- **The tests that run programs were skipped on Windows** (they looked for
  the tools with `which … > /dev/null`, which cmd.exe can't run). They run
  now.
- **Tests: 444 → 450.**

# Renaming methods, packages of packages, and characters outside ASCII

- **Rename in `Fractal lsp`** renames a virtual method together with the ones
  it overrides and the ones that override it; before, only one was renamed
  and the program stopped compiling. `--symbols` has the link: `overrides`.
- **Rename and Find References on a generic's members** cover every instance:
  `Box<i32>` and `Box<bool>` have their own definitions, and only one's uses
  were found. Names from the standard library or a package can't be renamed.
- **Document symbols** list enum values (they looked for a kind that doesn't exist).
- **Packages of packages** are fetched, pinned and compiled too, flat in
  `packages/`. Two packages that need different versions of another are an
  error, unless the project lists it itself. `remove` deletes what only the
  removed package needed.
- **"Unknown character"** shows the whole character (`é`, `“`), once,
  instead of one error with half a character per byte. A UTF-8 byte-order
  mark at the start of a file is skipped.
- **`Fractal packages`** lists what a project uses (`--json` with each
  package's files, for editors).
- The test runner takes `--shard i/n`.
- **Tests: 450 → 455.**
- **The VS Code extension** (`vscode-fractal/`) runs `Fractal lsp`: errors,
  navigation, hover and rename, next to the highlighting it had.

---

# Optimizer, faster code generation and fixes from a full review

Every source file was read again. The bugs below were confirmed on the
previous compiler first; each has a regression test.

## Fixes

| Problem (before) | Fix | Test |
|---|---|---|
| An out-of-bounds access after `P(&i)` or `P(i = 9)` crashed instead of stopping with 101: bounds-check elimination didn't look at constructor arguments. | `children()` includes `initCall`. | `bounds_constructor` |
| An array field of more than 128 bytes that isn't given (`[u8, 133]`) kept garbage in its last bytes, or zeroed bytes after it. | `zeroFill` ends with 4, 2 and 1 byte pieces, as needed. | `number_edges` |
| Objects compared float fields by their bits: `0.0 == -0.0` was false, NaN equalled itself. | `compareObjects` uses float comparisons. | `number_edges` |
| `u32` / `u64` division, remainder, `>>` and comparisons were signed, in constants too. | New IR operations (`UDiv`, `UMod`, `UShiftRight`) and conditions; constants fold the same way. | `number_edges`, `optimizer: unsigned constants...` |
| `u32 op i32` took the type of the right side. | The unsigned type wins when sizes are equal, as in C. | `analyzer: between equal sizes...` |
| `a == u32(3000000000)` and some `f32` constants didn't assemble. | 32-bit constants are written as signed 32-bit immediates. | `number_edges` |
| `1099511627776 > 16` was false: two 64-bit constants were compared by their low halves. | The first is loaded at its own size. | `number_edges` |
| A float comparison inside an array index (`a[i32(x < 1.0)]`) crashed the compiler (endless recursion). | `evalFloat` no longer hands floats back to `evalConstant`. | `analyzer: a float comparison...` |
| Files with Windows line ends didn't compile. | `\r` is whitespace. | `lexer: Windows line ends...` |
| An unterminated `/*` silently dropped the rest of the file, and `/*/` counted as a whole comment. | Reported as an error; the opening `*` can't close it. | `lexer: a comment that never ends...` |

Also: folding `INT64_MIN / -1` or `-INT64_MIN` in a constant is no longer
undefined behaviour in the compiler; six compiler warnings, a duplicate
include and unused functions are gone; `repeat()` no longer rescans its
result for every piece, and `isPrime()` tests a third of the divisors.

**Behaviour change:** programs that relied on `u32` / `u64` acting signed give
different results now.

## Optimizer

New `Fractal/IR/Optimizer.cpp`, with blocks, dominators and liveness in
`Fractal/IR/Flow.cpp` (shared with the register allocator). The README lists
what it does. It runs by default; `--no-optimize` or `-g` turn it off.

- **Not SSA:** a variable stays one temp with several definitions. Facts cross
  blocks only for temps with a single definition that dominates their uses.
- **What it keeps:** division by a value that may be zero is never removed or
  moved; loads move out of a loop only when they would run anyway and nothing
  in the loop writes memory.
- **`copyObject`** copies small plain objects field by field instead of in
  8-byte words, so that copies of local objects can be split too.

## Code generation

- `Load` / `Store` take `base + index * scale + disp`.
- Three-operand `lea` and `imul`, `test` for comparisons with 0, `movzx` for
  small loads, a load and its widening in one instruction.
- Division by constants with multiplications and shifts (`u64` by anything but
  a power of two still uses `div`).
- Floats live in SSE registers; a float comparison and its branch fuse.
- No frame for functions that use no stack; `al` is set only for C functions.
- The allocator prefers a register that makes a copy disappear, and works on
  blocks instead of single instructions.

## Measurements

User time, best of 5, before and after (macOS, Rosetta):

| Program | Before | After |
|---|---|---|
| list: fill a `List<i32>`, 20 passes over 3 million | 0.36 s | 0.06 s |
| matrix: 300 x 300 `f64` multiplication | 0.16 s | 0.03 s |
| nbody: small objects of floats, 30 million steps | 2.52 s | 0.58 s |
| mix: hashing and digit sums (`%`, `/`) | 0.59 s | 0.41 s |
| sort: 3 million elements in a `List<i32>` | 0.43 s | 0.35 s |
| sieve: 12 rounds over a `[u8, 5000000]` | 0.33 s | 0.29 s |
| fib: `fib(40)`, recursive calls | 0.88 s | 0.84 s |

## Tests: 410 → 431

- **`test_optimizer.cpp`:** each optimization, and a check that the optimized
  IR of every program in `Tests/programs` is well formed.
- **Register allocator:** the conflict check also runs on optimized programs
  with float registers.
- **End to end:** programs with and without the optimizer.
- **Outside the suite:** about 190 random programs (arithmetic, loops, objects,
  pointers, calls) gave the same output with and without the optimizer and
  the register allocator.
- **Faster runs:** the suite is split into 6 independent parts:
  `ctest -j 6`. `fractal_tests --filter TEXT` runs matching tests only.

---

# Loops, function values, slices, contracts, units and more

The README's language reference describes each feature. This entry is about the
decisions behind them, and how they're built.

## Language

| Feature | Decision |
|---|---|
| `for i in 0..n`, `for x in values` | The variable is constant and a copy. Works on classes with `size()` and `operator []`. |
| `$"{x:.2}"` | Written with `$`, because existing strings (JSON, `printf`) contain braces. |
| `fn(i32): bool`, `fn(x) => x * 2` | Outside variables are copied in, and assigning one is an error, since it wouldn't change the original. |
| `a[1..3]` | Only an argument, loop or operand, never a variable: it can't outlive what it points into. |
| `value?` | Works on any two-variant enum with `None`, or with `Ok` and `Err`, not only the library's. |
| `defer` | Runs with `destroy()` calls, last first, after the returned value is computed. |
| `Circle(r) =>` in `match` | Replaces `extract`, and needs no runtime check. |
| `operator +`, `[]`, `[]=`, ... | `a += b` uses `+`, `!=` uses `==`. |
| Default and named arguments | Defaults see global names only. |
| `where` conditions | Checked by the function, not the caller, so every call is covered. Exit code 103. |
| `f64<m/s>` | Units don't scale; a conversion is a division by a constant with a unit. |
| Constants from constants | In any order, also as array sizes and enum values. A cycle is an error. |
| `0xFF`, `1_000_000` | |
| `example f(1) == 2;` | Compiled in every build, run by `Fractal test`. |
| Methods with type parameters | `list.map(...)` needs them. |

**Behaviour changes:** `for` and `defer` are statements now, `where`, `example`
and `operator` have a meaning where they can appear, and new exit code 103.

## Commands

- **`Fractal run file.frc 5`** builds a command line from `expects`.
- **`Fractal test`** runs the examples. One that ends the program counts as
  failed; the rest run in a new process.
- **`--performance-notes`** lists the checks, copies, allocations and calls
  left in loops, and why.
- **`--no-contracts`** leaves out `where` checks.

## Standard library

`List` has `each`, `map`, `filter`, `reduce`, `find`, `any`, `all`, `sortBy` and
`[]`; `Deque`, `Map`, `StrMap`, `I64List` and `StrList` have `[]`. New:
`mapOption`, `mapResult`, `eachOf`, `mapArray`, `reduceArray`, `sortArrayBy`.

## How it's built

- **Mostly in the analyzer** (`AnalyzerFeatures.cpp`): new syntax becomes
  existing AST nodes, so the optimizer handles it like any other code. Variables
  the compiler makes start with `$`, and `--symbols` leaves them out.
- **Function values** are addresses of records. The back end gained calls
  through an address; everything else about them is in `IRFeatures.cpp`.
- **Contracts and `for`** feed bounds-check elimination.
- **Units** are part of the number types and are gone before the IR.
- **`run` and `test`** generate a file and compile it with the program
  (`Harness.cpp`).

## Tests: 431 → 445

- **`test_features.cpp`** and `Tests/features/`: five programs with expected
  output, each with and without the optimizer and the register allocator; the
  errors; exit codes; `run`, `test`, notes and symbols.
- **Outside the suite:** 76 random programs using the new syntax gave the same
  output in four build variants; the compiler ran clean under the address and
  undefined-behaviour sanitizers.
- Not run on Windows.

---

# Merging `optimizer` with `compiler-hardening`

Both branches grew from the same commit: one with the optimizer and the
language features above, the other with inheritance, tests, packages, error
codes and the language server.

## Decisions

| Both branches had | Now |
|---|---|
| `Fractal test`: tests on one, examples on the other | It runs the tests, then the examples. `--filter`, `--exact`, `--check`, `--report` and `--json` cover both. The exit code is 1 if either has a failure. |
| `examples` in the JSON | Has the form of `tests` (`status`, `range`, ...) instead of `line`, `column`, `ran` and `passed`. |
| `Fractal test <file>` and `-f <file>` | Both work. The first uses the standard library and leaves no files; the second behaves like `Fractal -f`. |
| Unsigned arithmetic | One version. |

## The features together

- **Methods with type parameters** are inherited, but can't be overridden or
  called with `super`: a table of virtual methods has one entry per method.
- **`super.f(...)`** takes named arguments, defaults and conditions.
- **`super.init()` is added** when all the parent's parameters have defaults.
- **Virtual calls** check `where` when they run, not when compiling: the method
  that runs may have another condition.
- **The optimizer** knows a class's table of virtual methods is used, and
  doesn't take it for a constant. `--performance-notes` names virtual calls.

## Found on the way

- A value in `$"..."` with a parameter whose type starts with a parenthesis,
  such as `{total(shapes, fn(s: (Shape)) => s->area())}`, was read as an
  unterminated string.
- `fractal_tests` with an option it doesn't know ran every test; now it's an
  error.
- Every message has an error code, with new ones for units (E0025), named
  arguments (E0026), `where` (E0027), `for` (E0032), `defer` (E0033), `?`
  (E0034), function values (E0042), slices (E0051) and values in strings
  (E0052). The language server and the VS Code grammar know the new keywords.

**Tests: 455 and 445 → 493.** Not run on Windows.

## After the merge, for editors

- **Named arguments** (`box(4, height: 2)`) are references to the parameter in
  `--symbols` and the language server, so renaming it changes the calls too.
- **An example's text** in the report is what the source says. Before, strings
  lost their escapes, `$"..."` came out garbled and `0xFF` became `255`, so an
  editor couldn't run that example with `--filter ... --exact`.
- **Keyword and error explanations** no longer pass a number to `print`.

**Tests: 493 → 495.**
