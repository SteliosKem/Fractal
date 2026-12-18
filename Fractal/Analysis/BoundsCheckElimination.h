// BoundsCheckElimination.h
// Removes runtime bounds checks that the program's own control flow already
// makes unnecessary, e.g. the a[i] in
//
//     let i: i64 = 0;
//     while i < a.size => { total = total + a[i]; i = i + 1; }
//
// An access a[i] is marked IndexExpression::provenInBounds when ALL hold:
//   1. A guard proves i < size: a `while` / `if` condition (or the left side
//      of an `and`) of the form `i < a.size` or `i < N`, with N at most the
//      array's static size.
//   2. i was not assigned since that guard was evaluated (in this iteration,
//      or anywhere in a nested loop, which may run the access again later).
//   3. i is never negative: a local defined exactly once with a constant
//      >= 0, only ever assigned constants >= 0 or `i = i + c` (c >= 0), and
//      its address is never taken.
//   4. i cannot overflow into negative values: i64, or an i32 whose bound
//      plus its largest increment fits in 32 bits.
//   5. The array and index names each refer to one variable in the function
//      (defined at most once, not also a global).
// Anything else keeps its check. The pass only sets flags; the IRBuilder
// skips the check for flagged accesses.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once

#include "Parser/Nodes.h"

#include <set>
#include <string>

namespace Fractal {

// Marks provably in-bounds array accesses in `function` (see above).
// `globalNames` are the program's global variables visible to it.
void eliminateBoundsChecks(FunctionDefinition& function,
                           const std::set<std::string>& globalNames);

} // namespace Fractal
