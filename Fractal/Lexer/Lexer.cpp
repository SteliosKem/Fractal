// Lexer.cpp
// Contains the Lexer Class method implementations
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include "Utilities.h"
#include "Lexer.h"
#include <iostream>

namespace Fractal {
	Lexer::Lexer(ErrorHandler* handler) : m_errorHandler{ handler } {}

	const std::vector<Token>& Lexer::getTokenList() {
		return m_tokens;
	}

	void Lexer::print() {
		print(m_tokens);
	}

	void Lexer::print(const std::vector<Token>& tokens) {
		// Pretty prints in this format: "<Line>     | <TokenType>     | <TokenValue>"
		std::cout << "Line:\t  TokenType:\t  Value:\n";

		// First line is set to an impossible number in order to be updated immediately at the start of the loop
		int currentLine = -1;
		for (auto& token : tokens) {
			// Output 'Repeating' Symbol '|' if the line did not change since the previous token
			if ((int)token.position.line != currentLine) {
				currentLine = token.position.line;
				std::cout << std::to_string(currentLine);
			}
			else
				std::cout << "|";
			std::cout << "\t| " << token.type << "\t\t| " << token.value << "\n";
		}
	}

	void Lexer::advance(uint32_t times) {
		// If new index does not exceed the length of the source file then set the current character
		// to the one of the source string at the new index, else set it to a null character, indicating End of File
		for (uint32_t i = 0; i < times; i++) {
			m_currentSourceIndex++;
			if ((size_t)m_currentSourceIndex < m_sourceCode.size())
				m_currentCharacter = m_sourceCode[m_currentSourceIndex];
			else
				m_currentCharacter = '\0';
			m_currentPosition.startIndex = m_currentSourceIndex;
			m_currentPosition.endIndex = m_currentSourceIndex;
		}
	}

	char Lexer::peek(uint32_t depth) const {
		// If current index + depth does not exceed the length of the source file then return the character
		// of the source string at the desired index, else set return a null character
		if (m_currentSourceIndex + depth < m_sourceCode.size())
			return m_sourceCode[m_currentSourceIndex + depth];
		else
			return '\0';
	}

	bool Lexer::match(char character) {
		if (peek() == character) {
			advance();
			return true;
		}
		return false;
	}

	char Lexer::currentCharacter() const {
		// Accessing current character through a function in case other functionality is needed here
		return m_currentCharacter;
	}

	void Lexer::handleNewline() {
		m_currentLine++;
		m_currentPosition.line = m_currentLine;
		m_currentPosition.lineIndexOffset = m_currentSourceIndex + 1;
		advance();
	}

	void Lexer::handleWhitespace() {
		// While current character is whitespace, skip it
		while (true) {
			switch (currentCharacter())
			{
				// Spaces, tabs and carriage returns are just skipped
			case ' ':
			case '\t':
			// The \r of a Windows (CRLF) line ending; the \n after it ends the line.
			case '\r':
				advance();
				break;
				// In case of a newline, increase the current line index
			case '\n':
				handleNewline();
				break;
			case '/':
				// Handle Single-Line comments
				if (peek() == '/') {
					while (currentCharacter() != '\n' && currentCharacter() != '\0')
						advance();
					if (currentCharacter() == '\0')
						return;
					handleNewline();
					continue;
				}
				// Handle Multi-Line comments
				else if (peek() == '*') {
					Position opening = m_currentPosition;
					opening.endIndex = opening.startIndex + 2;
					advance(2); // so the '*' of "/*" can't also close it
					while (true) {
						if ((size_t)m_currentSourceIndex >= m_sourceCode.size()) {
							m_errorHandler->reportError({ "Unterminated comment: missing '*/'", opening });
							return;
						}
						if (currentCharacter() == '*' && peek() == '/') {
							advance(2);
							break;
						}
						if(currentCharacter() == '\n')
							handleNewline();
						else
							advance();
					}
					continue;
				}
				// If the slash turned out to not be a comment, stop checking for whitespace
				else
					return;
			default:
				return;
			}
		}
	}

	Token Lexer::lex() {
		// The byte-order mark some Windows editors start a UTF-8 file with.
		if (m_currentSourceIndex == 0 && m_sourceCode.compare(0, 3, "\xEF\xBB\xBF") == 0) advance(3);
		// Skip over any whitespace
		handleWhitespace();

		if (isDigit(currentCharacter())) return makeNumberToken();
		if (isLetter(currentCharacter())) return makeNameToken();

		Position position = m_currentPosition;

		// Token positions use an exclusive end index: [startIndex, endIndex).
		// `position` spans one character, `nextPosition` two.
		position.endIndex = position.startIndex + 1;
		Position nextPosition = position;
		nextPosition.endIndex++;

		Token to_return;

#define SINGLE_CHARACTER(x, y) case x: advance(); return Token{ y, std::string() + x, position }
#define DOUBLE_OR_SINGLE(character, first_char_name, second_char_match, double_char_str, double_char_name) case character: to_return = match(second_char_match) ? Token{ double_char_name, double_char_str, nextPosition } : Token{ first_char_name, std::string() + character, position }; advance(); return to_return;

		switch (currentCharacter())
		{
			SINGLE_CHARACTER('(', LEFT_PARENTHESIS);
			SINGLE_CHARACTER(')', RIGHT_PARENTHESIS);
			SINGLE_CHARACTER('{', LEFT_BRACE);
			SINGLE_CHARACTER('}', RIGHT_BRACE);
			SINGLE_CHARACTER('[', LEFT_BRACKET);
			SINGLE_CHARACTER(']', RIGHT_BRACKET);
			SINGLE_CHARACTER(';', SEMICOLON);
			SINGLE_CHARACTER(',', COMMA);
			SINGLE_CHARACTER('.', DOT);
			SINGLE_CHARACTER('~', TILDE);
			DOUBLE_OR_SINGLE('^', CAP, '=', "^=", CAP_EQUAL);
			DOUBLE_OR_SINGLE('&', AMPERSAND, '=', "&=", AMPERSAND_EQUAL);
			DOUBLE_OR_SINGLE('|', PIPE, '=', "|=", PIPE_EQUAL);
			DOUBLE_OR_SINGLE('%', PERCENT, '=', "%=", PERCENT_EQUAL);
			SINGLE_CHARACTER('@', AT);
			SINGLE_CHARACTER('?', QUESTION);
			SINGLE_CHARACTER(':', COLON);
			// Check for double character tokens
			DOUBLE_OR_SINGLE('+', PLUS, '=', "+=", PLUS_EQUAL);
			DOUBLE_OR_SINGLE('*', STAR, '=', "*=", STAR_EQUAL);
			DOUBLE_OR_SINGLE('/', SLASH, '=', "/=", SLASH_EQUAL);
			DOUBLE_OR_SINGLE('!', BANG, '=', "!=", BANG_EQUAL);
			case '=':	/* Match Double Arrow */ if (match('>')) { advance(); return Token{ DOUBLE_ARROW, "=>", nextPosition }; }
					to_return = match('=') ? Token{ EQUAL_EQUAL, "==", nextPosition } : Token{ EQUAL, "=", position }; advance(); return to_return;
			case '<':
			case '>': {
				// < <= << <<=   and   > >= >> >>=
				const char c = currentCharacter();
				const bool less = c == '<';
				advance();
				if (currentCharacter() == c) {
					advance();
					if (currentCharacter() == '=') {
						advance();
						Position three = position;
						three.endIndex = position.startIndex + 3;
						return Token{ less ? LESS_LESS_EQUAL : GREATER_GREATER_EQUAL, less ? "<<=" : ">>=", three };
					}
					return Token{ less ? LESS_LESS : GREATER_GREATER, less ? "<<" : ">>", nextPosition };
				}
				if (currentCharacter() == '=') {
					advance();
					return Token{ less ? LESS_EQUAL : GREATER_EQUAL, less ? "<=" : ">=", nextPosition };
				}
				return Token{ less ? LESS : GREATER, std::string(1, c), position };
			}
			case '-':	/* Match Arrow */ if (match('>')) { advance(); return Token{ ARROW, "->", nextPosition }; }
					to_return = match('=') ? Token{ MINUS_EQUAL, "-=", nextPosition } : Token{ MINUS, "-", position }; advance(); return to_return;
			case '\'':
			case '"':	
				return makeStringToken(currentCharacter());
			case '$':
				if (peek() == '"') return makeInterpolatedString();
				break;
			case '\0':	return Token{ SPECIAL_EOF, "EOF", position };
			default:
				break;
		}

		// If this part of the code is reached, then the current character does not match any known one, so an adequate error is reported.

		// A character outside ASCII is several bytes: report (and skip) all of it.
		const unsigned char lead = (unsigned char)currentCharacter();
		const uint32_t expected = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
		std::string character(1, currentCharacter());
		while (character.size() < expected && ((unsigned char)peek((uint32_t)character.size()) & 0xC0) == 0x80)
			character += peek((uint32_t)character.size());
		if (lead >= 0x80 && (lead < 0xC0 || character.size() < expected)) {
			// Not UTF-8: show the byte.
			static const char* const digits = "0123456789ABCDEF";
			character = std::string("\\x") + digits[lead >> 4] + digits[lead & 15];
			m_errorHandler->reportError({ "Unknown character '" + character + "' (the file isn't UTF-8 text)", position });
			advance();
			return Token{ SPECIAL_ERROR, "", position };
		}
		position.endIndex = position.startIndex + (int)character.size() - 1;
		m_errorHandler->reportError({ "Unknown character '" + character + "'", position });
		// Skip it and keep lexing, so every bad character is reported at once.
		advance((uint32_t)character.size());
		return Token{ SPECIAL_ERROR, "", position };
	}

	Token Lexer::makeNumberToken() {
		std::string numberValue{ "" };
		bool isFloatingPoint{ false };

		// Store position for start index
		Position position = m_currentPosition;

		// 0x1F, 0b1010, 0o17: kept as the decimal number they stand for. All 64
		// bits can be given: 0xFFFFFFFFFFFFFFFF is -1 (or the largest u64).
		if (currentCharacter() == '0' && (peek() == 'x' || peek() == 'b' || peek() == 'o')) {
			const char kind = peek();
			const int base = kind == 'x' ? 16 : kind == 'b' ? 2 : 8;
			advance(2);
			uint64_t number = 0;
			bool any = false, fits = true, valid = true;
			while (isAlphanumeric(currentCharacter())) {
				const char c = currentCharacter();
				if (c != '_') {
					int digit = isDigit(c) ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
					          : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 99;
					if (digit >= base) valid = false;
					else {
						fits &= number <= (UINT64_MAX - (uint64_t)digit) / (uint64_t)base;
						number = number * (uint64_t)base + (uint64_t)digit;
						any = true;
					}
				}
				advance();
			}
			position.endIndex = m_currentSourceIndex;
			if (!any || !valid || !fits) {
				const std::string what = kind == 'x' ? "hexadecimal" : kind == 'b' ? "binary" : "octal";
				m_errorHandler->reportError(Error{ !any && valid ? "Expected " + what + " digits after '0" + kind + "'"
					: !valid ? "Invalid digit in " + what + " number" : "Integer literal is out of range", position });
				return Token{ SPECIAL_ERROR, "", position };
			}
			return Token{ TYPE_INTEGER, std::to_string((int64_t)number), position };
		}

		// Make a number from all digits next to eachother in the string.
		// `1_000_000`: an underscore between digits is skipped. `0..n` is a
		// range: its first dot isn't the number's.
		while (isDigit(currentCharacter()) || (currentCharacter() == '.' && peek() != '.')
		       || (currentCharacter() == '_' && isDigit(peek()) && isDigit(m_sourceCode[m_currentSourceIndex - 1]))) {
			if (currentCharacter() == '_') { advance(); continue; }
			if (currentCharacter() == '.') {
				// If there was already a dot in this number, report an unexpected dot error
				if (isFloatingPoint) {
					Position dot = m_currentPosition;
					dot.endIndex = dot.startIndex + 1;
					m_errorHandler->reportError(Error{ "Unexpected '.' in number", dot });
					return Token{ SPECIAL_ERROR, "Unexpected '.'", dot };
				}
				else {
					isFloatingPoint = true;
					numberValue += currentCharacter();
					advance();
				}
			}
			else {
				numberValue += currentCharacter();
				advance();
			}
		}

		// 1e9, 2.5e-3
		if (currentCharacter() == 'e' || currentCharacter() == 'E') {
			const bool sign = peek() == '+' || peek() == '-';
			if (isDigit(peek(sign ? 2 : 1))) {
				isFloatingPoint = true;
				for (int i = 0; i < (sign ? 2 : 1); i++) { numberValue += currentCharacter(); advance(); }
				while (isDigit(currentCharacter())) { numberValue += currentCharacter(); advance(); }
			}
		}

		position.endIndex = m_currentSourceIndex;

		return isFloatingPoint ? Token{ TYPE_FLOAT, numberValue, position } : Token{ TYPE_INTEGER, numberValue, position };
	}

	Token Lexer::makeNameToken() {
		std::string nameString{ "" };

		// Store position for start index
		Position position = m_currentPosition;

		// Make name from all characters next to eachother in the string
		while (isAlphanumeric(currentCharacter())) {
			nameString += currentCharacter();
			advance();
		}

		position.endIndex = m_currentSourceIndex;

		TokenType keywordType = getKeyword(nameString);
		return keywordType == NO_TYPE ? Token{ IDENTIFIER, nameString, position } : Token{ keywordType, nameString, position };
	}

	void Lexer::readEscape(std::string& text) {
		Position escape = m_currentPosition; // the backslash and the character
		escape.endIndex = escape.startIndex + 2;
		advance();
		switch (currentCharacter()) {
			case 'n':  text += '\n'; break;
			case 't':  text += '\t'; break;
			case 'r':  text += '\r'; break;
			case '\\': text += '\\'; break;
			case '"':  text += '"';  break;
			case '\'': text += '\''; break;
			case '0':  text += '\0'; break;
			default:
				m_errorHandler->reportError({"Unknown escape sequence '\\" + std::string(1, currentCharacter()) + "'", escape});
		}
		advance();
	}

	Token Lexer::makeInterpolatedString() {
		Position start = m_currentPosition;
		start.endIndex = start.startIndex + 2;
		advance(2); // $"
		m_tokens.push_back(Token{ INTERPOLATION_START, "$\"", start });

		std::string text;
		Position textStart = m_currentPosition;
		auto unterminated = [&]() {
			Position all = start;
			all.endIndex = m_currentSourceIndex;
			m_errorHandler->reportError({ "Unterminated string", all });
			return Token{ SPECIAL_ERROR, "", all };
		};
		auto pushText = [&]() {
			textStart.endIndex = m_currentSourceIndex;
			m_tokens.push_back(Token{ STRING_LITERAL, text, textStart });
			text.clear();
		};
		while (true) {
			const char c = currentCharacter();
			if (c == '\0' || c == '\n') return unterminated();
			if (c == '"') {
				pushText();
				Position end = m_currentPosition;
				end.endIndex = end.startIndex + 1;
				advance();
				return Token{ INTERPOLATION_END, "\"", end };
			}
			if (c == '\\') { readEscape(text); continue; }
			// `{{` and `}}` are the braces themselves.
			if ((c == '{' || c == '}') && peek() == c) { text += c; advance(2); continue; }
			if (c == '}') {
				Position brace = m_currentPosition;
				brace.endIndex = brace.startIndex + 1;
				m_errorHandler->reportError({ "'}' without a '{' before it; write '}}' for the character", brace });
				advance();
				continue;
			}
			if (c != '{') { text += c; advance(); continue; }

			// A value: ordinary tokens up to its `}` or `:`.
			pushText();
			Position brace = m_currentPosition;
			brace.endIndex = brace.startIndex + 1;
			advance();
			m_tokens.push_back(Token{ INTERPOLATION_VALUE, "{", brace });
			int depth = 0;
			std::string spec;
			Position specStart;
			const uint32_t line = m_currentLine;
			while (true) {
				handleWhitespace();
				const char v = currentCharacter();
				if (v == '\0' || m_currentLine != line) return unterminated();
				if (depth == 0 && v == '}') break;
				if (depth == 0 && v == ':' && peek() != ':') {
					advance();
					specStart = m_currentPosition;
					while (currentCharacter() != '}' && currentCharacter() != '"' && currentCharacter() != '\n'
					       && currentCharacter() != '\0') {
						spec += currentCharacter();
						advance();
					}
					if (currentCharacter() != '}') return unterminated();
					break;
				}
				if (v == ':' && peek() == ':') { // `::`
					m_tokens.push_back(lex());
					m_tokens.push_back(lex());
					continue;
				}
				if (v == '(' || v == '[' || v == '{') depth++;
				if (v == ')' || v == ']' || v == '}') depth--;
				m_tokens.push_back(lex());
			}
			specStart.endIndex = m_currentSourceIndex;
			m_tokens.push_back(Token{ INTERPOLATION_SPEC, spec, specStart });
			advance(); // '}'
			textStart = m_currentPosition;
		}
	}

	Token Lexer::makeStringToken(char character) {
		std::string string{ "" };
		// Store position for start index
		Position position = m_currentPosition;

		advance();
		// Make name from all characters next to eachother in the string
		while (currentCharacter() != character && currentCharacter() != '\0' && currentCharacter() != '\n') {
			if (currentCharacter() == '\\') {
				readEscape(string);
				continue;
			}

			string += currentCharacter();
			advance();
		}

		bool terminated = currentCharacter() == character;
		if (!terminated) {
			// Underline the literal from its opening quote to where it stops.
			Position literal = position;
			literal.endIndex = m_currentSourceIndex;
			m_errorHandler->reportError({ "Unterminated string or character literal", literal });
		}

		// Include the closing quote in the token's range.
		position.endIndex = m_currentSourceIndex + (terminated ? 1 : 0);
		advance();
		return character == '"' ? Token{STRING_LITERAL, string, position} : Token{CHARACTER_LITERAL, string, position};
	}

	bool Lexer::analyze(const std::filesystem::path& filepath) {
		if (!std::filesystem::exists(filepath)) {
			m_errorHandler->reportError(Error("Source file '" + filepath.string() + "' does not exist", {}));
			return false;
		}

		return analyzeText(readFile(filepath), filepath);
	}

	bool Lexer::analyzeText(const std::string& source, const std::filesystem::path& filepath) {
		// Reset every piece of per-file state so the lexer can be reused safely.
		m_currentSourceIndex = -1;
		m_currentCharacter = '\0';
		m_currentLine = 1;
		m_currentPosition = Position{};
		m_currentPosition.line = 1;
		m_currentPosition.sourceFilePath = filepath;
		m_filePath = filepath;
		m_sourceCode = source;
		m_tokens.clear();

		advance();

		// Lex until End of File
		while (currentCharacter() != '\0')
		{
			const size_t first = m_tokens.size();
			Token token = lex();
			const Position& at = token.position;
			// An interpolated string's first token is in the list already.
			if (token.type == INTERPOLATION_END && first < m_tokens.size()) {
				const uint32_t start = m_tokens[first].position.startIndex;
				m_tokens[first].written = m_sourceCode.substr(start, at.endIndex - start);
			} else if (token.type == STRING_LITERAL || token.type == CHARACTER_LITERAL
			           || token.type == TYPE_INTEGER || token.type == TYPE_FLOAT)
				token.written = m_sourceCode.substr(at.startIndex, at.endIndex - at.startIndex);
			m_tokens.push_back(std::move(token));
		}

		// Always terminate the stream with an EOF token so downstream
		// passes (Parser::parse) have a sentinel to stop on. Skip if lex()
		// already pushed one (e.g. EOF inside a trailing comment).
		if (m_tokens.empty() || m_tokens.back().type != SPECIAL_EOF)
			m_tokens.push_back(Token{ SPECIAL_EOF, "EOF", m_currentPosition });

		return !m_errorHandler->hasErrors();
	}
}