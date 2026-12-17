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
