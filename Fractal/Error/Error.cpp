// Error.cpp
// Contains the Error related method implementations
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include "Error.h"
#include <iostream>
#include "Utilities.h"
#include <stdlib.h>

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

	std::string color(Color color) {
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

	bool ErrorHandler::hasErrors() const {
		return !m_errorList.empty();
	}

	void ErrorHandler::print(const Error& error, ErrorType type) const {
		std::string _color;
		if (type == ErrorType::Error) {
			_color = color(Color::Red);
			std::cout << _color << attribute(Attribute::Underlined) << "Error"
				<< attribute(Attribute::NotUnderlined) << ": " << attribute(Attribute::Reset);
		}
		else if (type == ErrorType::Warning) {
			_color = color(Color::LightBlue);
			std::cout << _color << attribute(Attribute::Underlined) << "Warning"
				<< attribute(Attribute::NotUnderlined) << ": " << attribute(Attribute::Reset);
		}

		std::cout << color(Color::White) << error.message << attribute(Attribute::Reset) << '\n';

		// Messages that are not tied to a source location have nothing to underline.
		if (error.position.sourceFilePath.empty()) return;

		// Starting and ending indices of the error in the 'line' string
		uint32_t startIndex = error.position.startIndex - error.position.lineIndexOffset;
		uint32_t endIndex = error.position.endIndex - error.position.lineIndexOffset;
		std::string filename = error.position.sourceFilePath.filename().string();

		// Name of the file, line:position of the error that occured
		std::string paddingString = filename + " " + std::to_string(error.position.line) + ":" + std::to_string(startIndex) + ":  ";

		std::cout << paddingString;

		// Get the line in which the error occured from the file
		std::string line = readLine(error.position.sourceFilePath, error.position.line);

		// Will use this to compute the new starting index, after leading whitespace is removed
		uint32_t startingIndexOffset = trimLeadingWhitespace(line);
		std::cout << line.substr(0, startIndex - startingIndexOffset) << _color
			<< line.substr(startIndex - startingIndexOffset, (endIndex - startingIndexOffset) - (startIndex - startingIndexOffset))
			<< color(Color::Default) << line.substr(endIndex - startingIndexOffset) << '\n';

		for (size_t i = 0; i < paddingString.size(); i++)
			std::cout << " ";

		for (size_t i = 0; i < startIndex - startingIndexOffset; i++) {
			if (line[i] == '\t')
				std::cout << '\t';
			else
				std::cout << " ";
		}
		std::cout << _color << "^";
		for (int32_t i = 0; i < int32_t(endIndex) - int32_t(startIndex + 1); i++)
			std::cout << "~";
		std::cout << color(Color::Default) << "\n";
	}
}