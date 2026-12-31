// Codes.h
// Error codes: every diagnostic of a known kind gets a code (E0010, W0001…)
// with a title and an explanation, shown by `Fractal explain <code>` and
// given to editors in the JSON (`code`). The code is found from the message
// (and the stage that reported it), so reporting an error stays one line.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once

#include <string>
#include <vector>


namespace Fractal {
	enum class Stage;

	struct ErrorCode {
		const char* code;
		const char* title;
		// What it means, why, and how to fix it, with an example.
		const char* explanation;
	};

	// The code for a diagnostic, or null for one of no known kind.
	const ErrorCode* errorCodeFor(const std::string& message, Stage stage, bool warning);

	// The code named `code` (case-insensitive, "E10" = "E0010"), or null.
	const ErrorCode* findErrorCode(const std::string& code);

	// Every code, in order.
	const std::vector<ErrorCode>& allErrorCodes();
}
