// Harness.h
// `Fractal run file args...` and the examples of `Fractal test`: each compiles
// the program with code the compiler writes.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once
#include "Common.h"
#include "Error/Error.h"
#include "Parser/Nodes.h"

#include <functional>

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

// Runs every `example` of a test build (BuildOptions::runTests): each becomes
// a function, called by the program's `main` (see combineFiles) in a process
// they share, started again after one that ends it.
class TestHarness : public Harness {
public:
    // `selected`: which examples to run, by their text.
    explicit TestHarness(std::function<bool(const std::string&)> selected) : m_selected{ std::move(selected) } {}
    bool prepare(std::vector<ProgramFile>& files, size_t& mainFile, ErrorHandler& errorHandler) override;
    void run(const std::filesystem::path& program);
    // Prints the failures and a count, if there are examples to run.
    void report() const;
    const std::vector<ExampleCase>& examples() const { return m_examples; }
private:
    std::function<bool(const std::string&)> m_selected;
    std::vector<ExampleCase> m_examples;
};

} // namespace Fractal
