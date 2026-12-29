// Optimizer.h
// Rewrites the IR into faster IR that computes the same results. It runs
// between the IRBuilder and the CodeGenerator and knows nothing about x86.
//
// Per function, repeated until nothing changes:
//   * control flow: unreachable code, jumps to jumps, branches on constants;
//   * values: constants and copies are propagated, expressions simplified,
//     repeated computations and loads reused, and `&object + 8` turned back
//     into a direct access to the object;
//   * local objects whose address is never needed are split into one temp per
//     field, which can then live in registers;
//   * instructions whose result nobody reads are removed.
//
// Across functions: globals nobody writes become constants, small functions
// are inlined into their callers, and functions no longer called are dropped.
//
// Then loops: the condition is tested at the bottom, and computations that
// give the same result every time move in front. Last, address arithmetic is
// folded into loads and stores (base + index * scale + disp) and code that
// stops the program (failed bounds checks) moves out of the way.
//
// The IR is not in SSA form: a variable is one temp with several definitions.
// Facts about a temp are only carried across blocks when it has a single
// definition that dominates its uses (see Values::single).
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once

#include "IR.h"

namespace Fractal::IR {

void optimize(Program& program);

// Why calls of `callee`, called in `sites` places, stay calls.
std::string whyNotInlined(const Function& callee, int sites);

// Arithmetic shared with the CodeGenerator: `value`'s low `size` bytes,
// sign- or zero-extended.
int64_t signExtended(int64_t value, Size size);
uint64_t zeroExtended(int64_t value, Size size);

} // namespace Fractal::IR
