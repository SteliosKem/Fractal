// BoundsCheckElimination.h
// Removes runtime bounds checks that the program's own control flow already
// makes unnecessary, e.g. the a[i] in
//
//     let i: i64 = 0;
//     while i < a.size => { total = total + a[i]; i = i + 1; }
//
// An access a[i] is marked IndexExpression::provenInBounds when i is known
// to be >= 0 (lower) and < the array's size (upper). Each bound comes from
//   * a guard: a `while` / `if` condition, or the left side of an `and`, that
//     was just true and whose variable has not been assigned since:
//       upper  i < a.size,  i < a.size - k,  i <= a.size - k (k >= 1),
//              i < N,  i <= N - 1  (N up to the array's static size)
//       lower  i >= 0,  i > -1,  0 <= i
//     (`a > b` / `a >= b` are read as `b < a` / `b <= a`), or
//   * an invariant of the variable over the whole function:
//       lower  starts at a constant >= 0 and only ever increases (or is set
//              to constants >= 0);
//       upper  starts at `a.size - k` (k >= 1) or a constant below the size,
//              and only ever decreases.
//     A variable only qualifies if it is a local defined once, is not a
//     global, and its address is never taken. An i32 variable must also not
//     be able to wrap: every increment (decrement) must happen under a guard
//     that keeps the result in range; i64 cannot realistically wrap.
// Array names in `.size` bounds must refer to one variable in the function.
// Anything else keeps its check. The pass only sets flags; the IRBuilder
// skips the check for flagged accesses.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once

#include "Parser/Nodes.h"

#include <functional>
#include <set>
#include <string>

namespace Fractal {

// Marks provably in-bounds array accesses in `function` (see above).
// `globalNames` are the program's global variables visible to it.
void eliminateBoundsChecks(FunctionDefinition& function,
                           const std::set<std::string>& globalNames,
                           bool trustContracts = true);

// Calls `f` for every expression in `s` (and inside those), and `def` for
// every variable defined in it.
void forEachInStatement(Statement* s, const std::function<void(Expression*)>& f,
                        const std::function<void(VariableDefinition&)>& def);

} // namespace Fractal
