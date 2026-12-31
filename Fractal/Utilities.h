#pragma once
#include <optional>
#include "Common.h"

namespace Fractal {
	// Returns contents of a file at the specified path (its overlay, if it has one)
	std::string readFile(const std::filesystem::path& path);

	// Text to read in place of a file's contents (an editor's unsaved text,
	// for the language server); nullopt removes it. Keyed by the file's
	// absolute path.
	void setFileOverlay(const std::filesystem::path& path, std::optional<std::string> text);

	// Read only a certain line in a file, for error display purposes
	std::string readLine(const std::filesystem::path& path, uint32_t lineIndex);

	// Write contents of string to file at specified path
	void writeFile(const std::string& source, const std::filesystem::path& path);

	// Check if character is a digit
	bool isDigit(char character);
	// Check if character is a letter or underscore
	bool isLetter(char character);
	// Check if character is a letter or underscore or digit
	bool isAlphanumeric(char character);
}