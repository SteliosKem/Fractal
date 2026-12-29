// PerformanceNotes.h
// `--performance-notes`: says what still costs time inside the program's
// loops after optimizing, and why the compiler couldn't remove it.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once

#include "Error/Error.h"
#include "IR.h"

#include <filesystem>
#include <set>

namespace Fractal::IR {

// Reports a hint for each place in a loop of `program` (already optimized)
// that checks an index, copies a large object, allocates memory, or calls a
// function that wasn't inlined. Places in `ignored` files are left out.
void reportPerformance(const Program& program, const std::set<std::filesystem::path>& ignored, ErrorHandler& errorHandler);

} // namespace Fractal::IR
