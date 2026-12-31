// CombineFiles.h
// Merges the parsed files of a program into one, turning each file's
// top-level code (the code outside <define> / <external>) into a function.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once
#include "Nodes.h"

namespace Fractal {

// The function that runs a program's examples in a test build: the code of
// the file `__examples.frc` that TestHarness (Sequence/Harness.h) adds.
inline constexpr const char* ExamplesFunction = "__examples";
	// Every definition of every file ends up in `out`, so all files see each
	// other without imports. The top-level code of `files[mainIndex]` becomes
	// `main(): i32` (exit code 0 unless it returns one); the top-level code of
	// any other file becomes a function named after the file, whose
	// parameters and return type come from its `expects`. A file with neither
	// top-level code nor `expects` contributes only its definitions.
	// Every `test "name" { ... }` is named `__test_<n>` and listed in
	// `out.tests`. Unless `tests` is set, the tests are left out of the
	// program (but still checked). With `tests` (`Fractal test`), `main` runs
	// the test the FRACTAL_TEST environment variable gives the number of, and
	// the main file's own code is left out.
	// Returns false if an error was reported.
	bool combineFiles(std::vector<ProgramFile>& files, size_t mainIndex, ProgramFile& out,
	                  ErrorHandler* errorHandler, bool tests = false);

	// True if `program` defines a function named `main` (after combineFiles).
	bool hasMain(const ProgramFile& program);
}
