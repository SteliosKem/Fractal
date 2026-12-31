// Error.cpp
// Contains the Error related method implementations
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include "Error.h"
#include <iostream>
#include "Utilities.h"
#include <stdlib.h>
#include <algorithm>
#include <cstdio>
#include <map>
#include <set>
#include "json.hpp"
#include "Analysis/SymbolIndex.h"
#include "Error/Codes.h"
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

	const char* stageName(Stage stage) {
		switch (stage) {
		case Stage::Build:    return "build";
		case Stage::Lexer:    return "lexer";
		case Stage::Parser:   return "parser";
		case Stage::Analyzer: return "analyzer";
		case Stage::CodeGen:  return "codegen";
		}
		return "build";
	}

	void ErrorHandler::reportError(const Error& error) {
		m_errorList.push_back(error);
		Error& added = m_errorList.back();
		added.stage = m_stage;
		if (added.code.empty())
			if (const ErrorCode* code = errorCodeFor(added.message, m_stage, false)) added.code = code->code;
	}

	void ErrorHandler::reportWarning(const Error& error) {
		m_warningList.push_back(error);
		Error& added = m_warningList.back();
		added.stage = m_stage;
		if (added.code.empty())
			if (const ErrorCode* code = errorCodeFor(added.message, m_stage, true)) added.code = code->code;
	}

	void ErrorHandler::reportHint(const Error& error) {
		m_hintList.push_back(error);
		m_hintList.back().stage = m_stage;
	}

	void ErrorHandler::outputErrors() const {
		for (const auto& error : m_errorList)
			print(error, ErrorType::Error);
	}

	void ErrorHandler::outputWarnings() const {
		for (const auto& warning : m_warningList)
			print(warning, ErrorType::Warning);
		for (const auto& hint : m_hintList)
			print(hint, ErrorType::Hint);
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
		bool coded = false;
		for (const auto& e : m_errorList) coded = coded || !e.code.empty();
		for (const auto& w : m_warningList) coded = coded || !w.code.empty();
		if (coded) std::cerr << "For what a code means, run: Fractal explain <code>\n";
	}

	bool ErrorHandler::hasErrors() const {
		return !m_errorList.empty();
	}

	void ErrorHandler::clearErrors() {
		m_errorList.clear();
		m_warningList.clear();
		m_hintList.clear();
	}

	// Output format (file:line:column is 1-based, so editors can jump to it):
	//
	//   Error: Undefined name 'missing'
	//   test.frc:2:25:  return missing + 1;
	//                          ^~~~~~~
	//
	// Notes follow their diagnostic in the same shape, headed "Note:"; a
	// detail (e.g. linker output) follows indented.
	static void printSnippet(std::ostream& out, const Position& pos, const std::string& _color);

	void ErrorHandler::print(const Error& error, ErrorType type) const {
		std::ostream& out = std::cerr;

		std::string _color = type == ErrorType::Error ? color(Color::Red) : color(Color::LightBlue);
		out << _color << attribute(Attribute::Underlined)
			<< (type == ErrorType::Error ? "Error" : type == ErrorType::Warning ? "Warning" : "Performance")
			<< (error.code.empty() ? "" : "[" + error.code + "]")
			<< attribute(Attribute::NotUnderlined) << ": " << attribute(Attribute::Reset);
		out << color(Color::White) << error.message << attribute(Attribute::Reset) << '\n';
		printSnippet(out, error.position, _color);

		for (const Note& note : error.notes) {
			out << color(Color::Purple) << "Note: " << attribute(Attribute::Reset)
				<< note.message << '\n';
			printSnippet(out, note.position, color(Color::Purple));
		}

		if (!error.detail.empty()) {
			std::string line;
			for (char c : error.detail) {
				if (c != '\n') { line += c; continue; }
				out << "    " << line << '\n';
				line.clear();
			}
			if (!line.empty()) out << "    " << line << '\n';
		}
	}

	static void printSnippet(std::ostream& out, const Position& pos, const std::string& _color) {
		// Messages that are not tied to a source location have nothing to underline.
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

namespace Fractal {
	namespace {
		// Line and column (both 1-based) of a byte offset in `text`.
		struct LineColumn { uint32_t line; uint32_t column; };

		LineColumn lineColumnAt(const std::string& text, size_t offset) {
			uint32_t line = 1;
			size_t lineStart = 0;
			for (size_t i = 0; i < offset; i++)
				if (text[i] == '\n') { line++; lineStart = i + 1; }
			return { line, (uint32_t)(offset - lineStart + 1) };
		}

		// The whole line containing `offset`, without its line ending.
		std::string lineAt(const std::string& text, size_t offset) {
			size_t begin = 0;
			for (size_t i = 0; i < offset; i++)
				if (text[i] == '\n') begin = i + 1;
			size_t end = text.find('\n', begin);
			std::string line = text.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
			if (!line.empty() && line.back() == '\r') line.pop_back();
			return line;
		}

		class JsonWriter {
		public:
			// {"file", "range", "sourceLine"} for a position; nulls if it has none.
			void addLocation(nlohmann::ordered_json& j, const Position& pos) {
				if (pos.sourceFilePath.empty()) {
					j["file"] = nullptr;
					j["range"] = nullptr;
					return;
				}
				std::error_code ec;
				std::filesystem::path absolute = std::filesystem::absolute(pos.sourceFilePath, ec);
				j["file"] = (ec ? pos.sourceFilePath : absolute).lexically_normal().string();

				const std::string& text = source(pos.sourceFilePath);
				size_t start = std::min<size_t>(pos.startIndex, text.size());
				size_t end = std::min<size_t>(std::max(pos.endIndex, pos.startIndex), text.size());
				LineColumn s = lineColumnAt(text, start);
				LineColumn e = lineColumnAt(text, end);
				j["range"] = {
					{"start", {{"line", s.line}, {"column", s.column}, {"offset", start}}},
					{"end", {{"line", e.line}, {"column", e.column}, {"offset", end}}},
				};
				j["sourceLine"] = lineAt(text, start);
			}

			nlohmann::ordered_json diagnostic(const Error& error, const char* severity) {
				nlohmann::ordered_json j;
				j["severity"] = severity;
				j["stage"] = stageName(error.stage);
				j["message"] = error.message;
				if (!error.code.empty()) j["code"] = error.code;
				addLocation(j, error.position);
				nlohmann::ordered_json notes = nlohmann::ordered_json::array();
				for (const Note& note : error.notes) {
					nlohmann::ordered_json n;
					n["message"] = note.message;
					addLocation(n, note.position);
					notes.push_back(n);
				}
				j["notes"] = notes;
				if (!error.detail.empty()) j["detail"] = error.detail;
				return j;
			}

			// {"file", "range"} for a symbol's position (no source line: there
			// are many). Line starts are computed once per file.
			void addRange(nlohmann::ordered_json& j, const Position& pos) {
				Lines& lines = linesOf(pos.sourceFilePath);
				j["file"] = lines.file;
				size_t start = std::min<size_t>(pos.startIndex, lines.size);
				size_t end = std::min<size_t>(std::max(pos.endIndex, pos.startIndex), lines.size);
				auto at = [&](size_t offset) {
					auto it = std::upper_bound(lines.starts.begin(), lines.starts.end(), offset);
					size_t line = (size_t)(it - lines.starts.begin());
					return nlohmann::ordered_json{
						{"line", line}, {"column", offset - lines.starts[line - 1] + 1}, {"offset", offset}};
				};
				j["range"] = { {"start", at(start)}, {"end", at(end)} };
			}

			// The documentation of the definition at `pos`: the `///` lines right
			// above its line (one space after `///` dropped), or "".
			std::string docAbove(const Position& pos) {
				Lines& lines = linesOf(pos.sourceFilePath);
				const std::string& text = source(pos.sourceFilePath);
				size_t offset = std::min<size_t>(pos.startIndex, lines.size);
				size_t line = (size_t)(std::upper_bound(lines.starts.begin(), lines.starts.end(), offset) - lines.starts.begin()); // 1-based
				std::vector<std::string> doc;
				for (size_t l = line - 1; l >= 1; l--) {
					size_t begin = lines.starts[l - 1];
					size_t end = l < lines.starts.size() ? lines.starts[l] : text.size();
					std::string content = text.substr(begin, end - begin);
					while (!content.empty() && (content.back() == '\n' || content.back() == '\r')) content.pop_back();
					size_t first = content.find_first_not_of(" \t");
					if (first == std::string::npos || content.compare(first, 3, "///") != 0) break;
					std::string part = content.substr(first + 3);
					if (!part.empty() && part[0] == ' ') part.erase(0, 1);
					doc.push_back(part);
				}
				std::string out;
				for (auto it = doc.rbegin(); it != doc.rend(); ++it) {
					if (it != doc.rbegin()) out += "\n";
					out += *it;
				}
				return out;
			}

		private:
			struct Lines {
				std::string file;
				std::vector<size_t> starts;
				size_t size{ 0 };
			};
			Lines& linesOf(const std::filesystem::path& path) {
				auto it = m_lines.find(path.string());
				if (it != m_lines.end()) return it->second;
				Lines lines;
				std::error_code ec;
				std::filesystem::path absolute = std::filesystem::absolute(path, ec);
				lines.file = (ec ? path : absolute).lexically_normal().string();
				const std::string& text = source(path);
				lines.size = text.size();
				lines.starts.push_back(0);
				for (size_t i = 0; i < text.size(); i++)
					if (text[i] == '\n') lines.starts.push_back(i + 1);
				return m_lines.emplace(path.string(), std::move(lines)).first->second;
			}
			std::map<std::string, Lines> m_lines;

			// Files are read once each; a file that cannot be read gives "".
			const std::string& source(const std::filesystem::path& path) {
				auto it = m_sources.find(path.string());
				if (it != m_sources.end()) return it->second;
				std::string text;
				try { text = readFile(path); } catch (...) {}
				return m_sources.emplace(path.string(), std::move(text)).first->second;
			}

			std::map<std::string, std::string> m_sources;
		};
	}

	void ErrorHandler::enableSymbols() {
		if (!m_symbols) m_symbols = std::make_shared<SymbolIndex>();
	}

	namespace {
		// The "symbols" object: definitions (by id), references to them, and
		// the types of names in expressions. Repeats (a node analyzed twice)
		// are left out.
		nlohmann::ordered_json symbolsJson(JsonWriter& writer, const SymbolIndex& index) {
			nlohmann::ordered_json definitions = nlohmann::ordered_json::array();
			int id = 0;
			for (const SymbolDefinition& d : index.definitions()) {
				nlohmann::ordered_json j;
				j["id"] = id++;
				j["kind"] = d.kind;
				j["name"] = d.name;
				if (!d.type.empty()) j["type"] = d.type;
				if (!d.signature.empty()) j["signature"] = d.signature;
				if (!d.container.empty()) j["container"] = d.container;
				if (!d.inherits.empty()) j["inherits"] = d.inherits;
				if (d.overrides >= 0) j["overrides"] = d.overrides;
				if (d.isPrivate) j["private"] = true;
				if (d.external) j["external"] = true;
				if (d.isConst) j["const"] = true;
				if (d.position.sourceFilePath.empty()) {
					j["file"] = nullptr;
					j["range"] = nullptr;
				} else {
					writer.addRange(j, d.position);
					// Parameters share their function's line: its comment isn't theirs.
					if (d.kind != "parameter" && d.kind != "file") {
						std::string doc = writer.docAbove(d.position);
						if (!doc.empty()) j["doc"] = doc;
					}
				}
				if (d.hasLayout) {
					nlohmann::ordered_json fields = nlohmann::ordered_json::array();
					for (const SymbolField& f : d.fields)
						fields.push_back({{"name", f.name}, {"type", f.type}, {"offset", f.offset}, {"size", f.size}});
					j["layout"] = {{"size", d.size}, {"alignment", d.alignment}, {"fields", fields}};
				}
				definitions.push_back(j);
			}

			auto key = [](const Position& p) { return p.sourceFilePath.string() + ":" + std::to_string(p.startIndex); };
			nlohmann::ordered_json references = nlohmann::ordered_json::array();
			std::set<std::string> seen;
			for (const SymbolReference& r : index.references()) {
				if (!seen.insert(key(r.position)).second) continue;
				nlohmann::ordered_json j;
				writer.addRange(j, r.position);
				j["definition"] = r.definition;
				references.push_back(j);
			}
			// For types the last one wins: a member used by name inside a method
			// is first seen as `this`, then as the member.
			std::vector<const ExpressionTypeEntry*> kept;
			seen.clear();
			const auto& all = index.types();
			for (auto it = all.rbegin(); it != all.rend(); ++it)
				if (seen.insert(key(it->position)).second) kept.push_back(&*it);
			nlohmann::ordered_json types = nlohmann::ordered_json::array();
			for (auto it = kept.rbegin(); it != kept.rend(); ++it) {
				nlohmann::ordered_json j;
				writer.addRange(j, (*it)->position);
				j["type"] = (*it)->type;
				types.push_back(j);
			}
			return {{"definitions", definitions}, {"references", references}, {"types", types}};
		}
	}

	std::string ErrorHandler::toJson(const std::filesystem::path& output) const {
		JsonWriter writer;
		struct Entry { const Error* error; const char* severity; };
		std::vector<Entry> entries;
		for (const Error& e : m_errorList) entries.push_back({ &e, "error" });
		for (const Error& w : m_warningList) entries.push_back({ &w, "warning" });
		for (const Error& h : m_hintList) entries.push_back({ &h, "hint" });
		// Source order: diagnostics without a file first, then by file and offset.
		std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
			const Position& pa = a.error->position;
			const Position& pb = b.error->position;
			if (pa.sourceFilePath.empty() != pb.sourceFilePath.empty())
				return pa.sourceFilePath.empty();
			if (pa.sourceFilePath != pb.sourceFilePath) return pa.sourceFilePath < pb.sourceFilePath;
			return pa.startIndex < pb.startIndex;
		});

		nlohmann::ordered_json diagnostics = nlohmann::ordered_json::array();
		for (const Entry& entry : entries)
			diagnostics.push_back(writer.diagnostic(*entry.error, entry.severity));

		nlohmann::ordered_json root;
		root["version"] = 1;
		root["success"] = m_errorList.empty();
		root["errorCount"] = m_errorList.size();
		root["warningCount"] = m_warningList.size();
		root["output"] = output.empty() ? nlohmann::ordered_json(nullptr) : nlohmann::ordered_json(output.string());
		root["diagnostics"] = diagnostics;
		if (m_symbols) root["symbols"] = symbolsJson(writer, *m_symbols);
		if (m_hasTests) {
			nlohmann::ordered_json tests = nlohmann::ordered_json::array();
			for (const TestCase& test : m_tests) {
				nlohmann::ordered_json j;
				j["name"] = test.name;
				writer.addRange(j, test.position);
				j["status"] = test.status == TestCase::Status::Passed ? "passed"
				            : test.status == TestCase::Status::Failed ? "failed" : "notRun";
				if (test.status != TestCase::Status::NotRun) {
					j["exitCode"] = test.exitCode;
					j["milliseconds"] = test.milliseconds;
					j["output"] = test.output;
				}
				tests.push_back(j);
			}
			root["tests"] = tests;
		}
		if (m_hasExamples) {
			nlohmann::ordered_json examples = nlohmann::ordered_json::array();
			for (const ExampleCase& example : m_examples) {
				nlohmann::ordered_json j;
				j["text"] = example.text;
				writer.addRange(j, example.position);
				j["status"] = example.status == TestCase::Status::Passed ? "passed"
				            : example.status == TestCase::Status::Failed ? "failed" : "notRun";
				if (!example.got.empty() || !example.expected.empty()) {
					j["got"] = example.got;
					j["expected"] = example.expected;
				}
				if (!example.output.empty()) j["output"] = example.output;
				if (example.exitCode) j["exitCode"] = example.exitCode;
				examples.push_back(j);
			}
			root["examples"] = examples;
		}
		// Invalid UTF-8 (e.g. in a quoted source token) must not throw.
		return root.dump(2, ' ', false, nlohmann::ordered_json::error_handler_t::replace) + "\n";
	}
}
