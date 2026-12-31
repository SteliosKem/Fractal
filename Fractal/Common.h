#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <filesystem>
#include <vector>
#include <unordered_map>
#include <memory>
#include "Error/Error.h"

namespace Fractal {
	// The source line marker written in the IR listing and the assembly:
	// `; line 12 lib/math.frc`. `file` is relative to the project's source
	// folder (just the file name for a single file); left out when empty.
	inline std::string sourceLineMarker(uint32_t line, const std::string& file) {
		return "; line " + std::to_string(line) + (file.empty() ? "" : " " + file);
	}

	enum class Size : uint8_t {
        None = 0,
		Byte = 1,
		Word = 2,
		DWord = 4,
		QWord = 8
	};
}