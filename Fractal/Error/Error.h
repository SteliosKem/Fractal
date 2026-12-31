// Error.h
// Contains the Error and ErrorHandler Class definitions which are used throughout the project for reporting and outputting errors
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once
#include "Common.h"
#include "Position.h"

namespace Fractal {
	enum class Color {
		Red,
		White,
		Purple,
		LightBlue,
		Default
	};

	enum class Attribute {
		Bold,
		Underlined,
		NotUnderlined,
		Reset
	};

	// A secondary location attached to a diagnostic, e.g. where a name was
	// first defined.
	struct Note {
		std::string message;
		Position position;
	};

	// The compiler stage that reported a diagnostic. Stamped by ErrorHandler
	// (see setStage) so reporting sites do not have to say where they are.
	enum class Stage {
		Build,     // build system: config, missing files, nasm/gcc
		Lexer,
		Parser,
		Analyzer,
		CodeGen
	};
	const char* stageName(Stage stage);

	class Error {
	public:
		Error(const std::string& message, const Position& position) : message{ message }, position{ position } {}
		Error(const std::string& message, const Position& position, std::vector<Note> notes)
			: message{ message }, position{ position }, notes{ std::move(notes) } {}

	public:
		std::string message;
		Position position;
		std::vector<Note> notes{};
		// Extra text that does not fit the one-line message, e.g. the output
		// of a failed assembler or linker run.
		std::string detail{};
		Stage stage{ Stage::Build };
		// Its error code (E0010…; Codes.h), found when it's reported; "" if none.
		std::string code{};
	};

	// A `test "name" { ... }`, and how it went when `Fractal test` ran it.
	struct TestCase {
		std::string name;
		Position position;   // its `test "name"`
		std::string function; // what it is compiled as (`__test_<n>`)
		enum class Status { NotRun, Passed, Failed } status{ Status::NotRun };
		int exitCode{ 0 };
		std::string output{};  // what it printed (stdout and stderr together)
		double milliseconds{ 0 };
	};

	// An `example ...;`, and how it went when `Fractal test` ran it.
	struct ExampleCase {
		std::string text;
		Position position;
		TestCase::Status status{ TestCase::Status::NotRun };
		std::string got{}, expected{}; // for `a == b` that doesn't hold
		std::string output{};      // what it printed, such as a run-time error
		int exitCode{ 0 };         // if it ended the program
	};

	enum class ErrorType {
		Error,
		Warning,
		Hint
	};

	class SymbolIndex;

	class ErrorHandler {
	public:
		ErrorHandler() = default;

		// Collect symbols for editors (--symbols); see SymbolIndex. Null unless enabled.
		void enableSymbols();
		SymbolIndex* symbols() const { return m_symbols.get(); }

		void reportError(const Error& error);
		void reportWarning(const Error& error);
		// Not a problem: what `--performance-notes` found.
		void reportHint(const Error& error);
		// Stage stamped on every diagnostic reported from now on.
		void setStage(Stage stage) { m_stage = stage; }
		void outputErrors() const;
		void outputWarnings() const;
		// Prints "N errors and M warnings generated." (nothing if both are 0).
		void outputSummary() const;
		bool hasErrors() const;
		size_t errorCount() const { return m_errorList.size(); }
		size_t warningCount() const { return m_warningList.size(); }
		const std::vector<Error>& errors() const { return m_errorList; }
		// Adds `note` to every error reported since there were `count`.
		void addNoteToErrorsFrom(size_t count, const Note& note) {
			for (size_t i = count; i < m_errorList.size(); i++) m_errorList[i].notes.push_back(note);
		}
		const std::vector<Error>& warnings() const { return m_warningList; }
		void clearErrors();

		// Every diagnostic as one JSON document, for editors and tools; see
		// "Machine-readable diagnostics" in the README for the format.
		// `output` is the produced executable, or empty if none was produced.
		// With symbols enabled, it also has a "symbols" object.
		std::string toJson(const std::filesystem::path& output = {}) const;

		// The program's tests (`Fractal test`), listed in the JSON as "tests".
		void setTests(std::vector<TestCase> tests) { m_tests = std::move(tests); m_hasTests = true; }
		const std::vector<TestCase>& tests() const { return m_tests; }
		// Its examples, in a test build; "examples" in the JSON.
		void setExamples(std::vector<ExampleCase> examples) { m_examples = std::move(examples); m_hasExamples = true; }
		const std::vector<ExampleCase>& examples() const { return m_examples; }
	private:
		void print(const Error& error, ErrorType type) const;
	private:
		std::vector<Error> m_errorList{};
		std::vector<Error> m_warningList{};
		std::vector<Error> m_hintList{};
		Stage m_stage{ Stage::Build };
		std::shared_ptr<SymbolIndex> m_symbols{};
		std::vector<TestCase> m_tests{};
		bool m_hasTests{ false };
		std::vector<ExampleCase> m_examples{};
		bool m_hasExamples{ false };
	};
}