// Harness.h
// `Fractal run file args...` and `Fractal test`: each compiles the program
// with a main program the compiler writes.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once
#include "Common.h"
#include "Error/Error.h"
#include "Parser/Nodes.h"

namespace Fractal {

// True if the file declares C functions itself: it may not work with the
// standard library, which declares the common ones.
bool declaresExternals(const std::filesystem::path& file);

// Runs a program with this one's input and output; returns its exit code.
int runExecutable(const std::filesystem::path& program);

// Changes a parsed program before it is analyzed.
class Harness {
public:
    virtual ~Harness() = default;
    // `files[mainFile]` is the main file; may add another and make it the main one.
    virtual bool prepare(std::vector<ProgramFile>& files, size_t& mainFile, ErrorHandler& errorHandler) = 0;
};

// Calls a file's code with values from the command line, and prints what it
// returns. Files without `expects` run as they are.
class RunHarness : public Harness {
public:
    RunHarness(const std::filesystem::path& file, std::vector<std::string> arguments, const std::filesystem::path& folder)
        : m_file{ file }, m_arguments{ std::move(arguments) }, m_folder{ folder } {}
    bool prepare(std::vector<ProgramFile>& files, size_t& mainFile, ErrorHandler& errorHandler) override;
private:
    bool callText(const std::string& name, const ExpectsClause& expects, std::string& text, ErrorHandler& errorHandler);
    std::filesystem::path m_file;
    std::vector<std::string> m_arguments;
    std::filesystem::path m_folder; // for the source of the generated main program
};

// Runs every `example`. The program's own main code doesn't run.
class TestHarness : public Harness {
public:
    explicit TestHarness(const std::filesystem::path& folder) : m_folder{ folder } {}
    bool prepare(std::vector<ProgramFile>& files, size_t& mainFile, ErrorHandler& errorHandler) override;
    // Runs the examples, starting again after one that ends the program.
    void run(const std::filesystem::path& program);
    // Prints the results (`document`: the build's JSON, printed with them);
    // returns the exit code.
    int report(bool built, const std::string* document) const;
private:
    struct Example {
        std::string text;
        Position position;
        bool ran{ false }, passed{ false };
        std::string got, expected; // for `a == b` that doesn't hold
        std::string output;        // what it printed, such as a run-time error
        int exitCode{ 0 };         // if it ended the program
    };
    std::filesystem::path m_folder;
    std::vector<Example> m_examples;
};

} // namespace Fractal
