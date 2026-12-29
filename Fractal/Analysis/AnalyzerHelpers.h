// AnalyzerHelpers.h
// What the parts of the SemanticAnalyzer share.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once
#include "Parser/Nodes.h"

namespace Fractal {

// Best-effort source position of an expression, for error messages.
Position exprPosition(Expression* e);

// Folds a constant expression (literals, `&null`, operators and casts on
// them) into the bits it is stored as. False if `e` isn't one.
bool evalConstant(Expression* e, int64_t& out);

// True if every path through `s` ends in a `return`.
bool alwaysReturns(Statement* s);

// Reports a condition that is not a bool, a number or a pointer.
bool checkCondition(Expression* condition, ErrorHandler* errorHandler);

} // namespace Fractal
