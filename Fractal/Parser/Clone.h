// Clone.h
// Copies an expression the analyzer hasn't checked yet: a default argument
// for each call that uses it, a contract for its function and for each call
// it can be decided at.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once
#include <functional>
#include "Nodes.h"

namespace Fractal {

// Asked about every node first; a non-null result is used instead of a copy.
using CloneHook = std::function<ExpressionPtr(const Expression&)>;

// Null for what can't be copied (a function written inside the expression).
ExpressionPtr cloneExpression(const Expression* e, const CloneHook& hook = nullptr);

} // namespace Fractal
