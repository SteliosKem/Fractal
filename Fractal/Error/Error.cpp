// Error.cpp
// Contains the Error related method implementations
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include "Error.h"
#include <iostream>
#include "Utilities.h"
#include <stdlib.h>
#include <algorithm>
#include <cstdio>
#if defined(_WIN32) || defined(_WIN64)
#include <io.h>
#else
#include <unistd.h>
#endif

namespace Fractal {
	uint32_t trimLeadingWhitespace(std::string& string) {
		uint32_t i = 0;
		while (i < string.size()) {
			if (string[i] == '\t' || string[i] == ' ')
				i++;
			else break;
		}
		string = string.substr(i);
		return i;
	}

	// Colors only when stderr is a terminal, so redirected output and logs
	// do not fill up with escape codes.
	static bool useColor() {
#if defined(_WIN32) || defined(_WIN64)
		static const bool enabled = _isatty(_fileno(stderr));
#else
		static const bool enabled = isatty(fileno(stderr));
#endif
		return enabled;
	}

	std::string color(Color color) {
		if (!useColor()) return "";
		switch (color)
		{
		case Color::Red:       return "\033[91m";
		case Color::White:     return "\033[97m";
		case Color::Purple:    return "\033[95m";
		case Color::LightBlue: return "\033[96m";
		case Color::Default:   return "\033[0m";
		default:               return "";
		}
	}

	std::string attribute(Attribute attribute) {
		if (!useColor()) return "";
		switch (attribute)
		{
		case Attribute::Bold:          return "\033[1m";
		case Attribute::Underlined:    return "\033[4m";
		case Attribute::NotUnderlined: return "\033[24m";
		case Attribute::Reset:         return "\033[0m";
		default:                       return "";
		}
	}

	void ErrorHandler::reportError(const Error& error) {
		m_errorList.push_back(error);
	}

	void ErrorHandler::reportWarning(const Error& error) {
		m_warningList.push_back(error);
	}

	void ErrorHandler::outputErrors() const {
		for (const auto& error : m_errorList)
			print(error, ErrorType::Error);
	}

	void ErrorHandler::outputWarnings() const {
		for (const auto& warning : m_warningList)
			print(warning, ErrorType::Warning);
	}

	void ErrorHandler::outputSummary() const {
		if (m_errorList.empty() && m_warningList.empty()) return;
		auto plural = [](size_t n, const std::string& word) {
			return std::to_string(n) + " " + word + (n == 1 ? "" : "s");
		};
		std::string summary;
		if (!m_errorList.empty()) summary = plural(m_errorList.size(), "error");
		if (!m_warningList.empty())
			summary += (summary.empty() ? "" : " and ") + plural(m_warningList.size(), "warning");
		std::cerr << summary << " generated.\n";
	}

	bool ErrorHandler::hasErrors() const {
		return !m_errorList.empty();
	}

	void ErrorHandler::clearErrors() {
		m_errorList.clear();
		m_warningList.clear();
	}

	// Output format (file:line:column is 1-based, so editors can jump to it):
	//
	//   Error: Undefined name 'missing'
	//   test.frc:2:25:  return missing + 1;
	//                          ^~~~~~~
	void ErrorHandler::print(const Error& error, ErrorType type) const {
		std::ostream& out = std::cerr;

		std::string _color = type == ErrorType::Error ? color(Color::Red) : color(Color::LightBlue);
		out << _color << attribute(Attribute::Underlined)
			<< (type == ErrorType::Error ? "Error" : "Warning")
			<< attribute(Attribute::NotUnderlined) << ": " << attribute(Attribute::Reset);
		out << color(Color::White) << error.message << attribute(Attribute::Reset) << '\n';

		// Messages that are not tied to a source location have nothing to underline.
		const Position& pos = error.position;
		if (pos.sourceFilePath.empty()) return;

		std::string line = readLine(pos.sourceFilePath, pos.line);

		// Columns of the highlighted range inside `line`, clamped so a range
		// that runs past the line (or a default position) can never throw.
		size_t start = pos.startIndex >= pos.lineIndexOffset ? pos.startIndex - pos.lineIndexOffset : 0;
		size_t end = pos.endIndex >= pos.lineIndexOffset ? pos.endIndex - pos.lineIndexOffset : start;
		start = std::min(start, line.size());
		end = std::min(std::max(end, start), line.size());

		std::string location = pos.sourceFilePath.filename().string() + ":"
			+ std::to_string(pos.line) + ":" + std::to_string(start + 1) + ":  ";
		out << location;

		if (line.find_first_not_of(" \t\r") == std::string::npos) {
			// Errors at the end of the file land on an empty line.
			out << "(end of file)\n";
			return;
		}

		// Show the line without its indentation, highlighting the range.
		size_t indent = trimLeadingWhitespace(line);
		size_t s = start > indent ? start - indent : 0;
		size_t e = end > indent ? end - indent : s;
		out << line.substr(0, s) << _color << line.substr(s, e - s)
			<< color(Color::Default) << line.substr(e) << '\n';

		// Caret line: keep tabs so the caret lines up with the text above.
		out << std::string(location.size(), ' ');
		for (size_t i = 0; i < s; i++)
			out << (line[i] == '\t' ? '\t' : ' ');
		out << _color << "^";
		if (e > s + 1) out << std::string(e - s - 1, '~');
		out << color(Color::Default) << "\n";
	}
}
