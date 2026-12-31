// Sequence.h
// Contains Build System related declarations. Sequence is Fractal's build system
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once
#include <optional>
#include "Common.h"
#include "json.hpp"

using json = nlohmann::json;

namespace Fractal {
    class Project {
    public:
        std::string name;
        std::string srcPath;
        std::string outPath;
        std::string architecture;
        // Compile the standard library (std/) with the program.
        bool standardLibrary{ false };
    };

    void to_json(json& j, const Project& p);
    void from_json(const json& j, Project& p);

    struct BuildOptions {
        bool verbose{ false };   // dump tokens, AST, IR, and asm to stdout
        bool keepAsm{ true };    // keep <name>.asm in intermediate/
        bool optimize{ true };           // false: the IR exactly as built
        bool registerAllocation{ true }; // false: every temp in a stack slot
        bool boundsChecks{ true };       // check array indexes at runtime
        bool contracts{ true };          // check `where` conditions at runtime
        // Report what costs time in the program's loops, and why (as
        // warnings-like "hints"); needs `optimize`.
        bool performanceNotes{ false };
        // Print every diagnostic as one JSON document on stdout instead of
        // text on stderr (all other stdout output moves to stderr).
        bool jsonDiagnostics{ false };
        // Stop after code generation: report errors and warnings, but write
        // no files and run neither the assembler nor the linker (editors).
        bool checkOnly{ false };
        // Add every definition, reference and name type to the JSON (implies JSON).
        bool symbols{ false };
        // Debug build (`-g`): every variable in memory (no register
        // allocation), a DWARF line table (nasm -g), and <name>.debug.json
        // saying where each variable lives.
        bool debugInfo{ false };
        // `Fractal test`: build the program's tests and examples (not its
        // code) and run them, each test in its own process; with checkOnly, only check and list them.
        bool runTests{ false };
        // Run only the tests whose name, and the examples whose text, contains
        // this (is this, with exactTest).
        std::string testFilter{};
        bool exactTest{ false };
        // Also write the JSON document to this file (text output stays as it
        // is), e.g. for an editor showing test results while a terminal shows
        // the run.
        std::filesystem::path reportPath{};
        // Compile the standard library with the program: unset follows the
        // project's "Std" setting (off for single files).
        std::optional<bool> standardLibrary{};
        // Where the standard library is; empty: the FRACTAL_STD_PATH
        // environment variable, else the std/ folder the compiler was built with.
        std::filesystem::path standardLibraryPath{};
    };

    // The standard library files (c.frc, std.frc) in `options`' location, or
    // empty with `error` set if they can't be found.
    std::vector<std::filesystem::path> standardLibraryFiles(const BuildOptions& options, std::string& error);

    // Returns a default architecture string for the host machine.
    std::string defaultArchitecture();

    bool createProject(const std::filesystem::path& projectDir, const Project& project);
    bool buildProject(const std::filesystem::path& projectDir,
                      const BuildOptions& options = {});

    // Compile a single .frc file directly to an executable in outDir.
    // If outDir is empty, the executable is placed next to the source.
    bool buildSingleFile(const std::filesystem::path& sourceFile,
                         const std::filesystem::path& outDir,
                         const BuildOptions& options = {});

    // `Fractal run`: builds and runs `sourceFile` (empty: the project in the
    // current folder), passing `arguments` to its `expects`, and prints what
    // its code returns. Returns the program's exit code.
    int runProgram(const std::filesystem::path& sourceFile, const std::vector<std::string>& arguments,
                   BuildOptions options);

    // `Fractal test <file>`: runs the file's tests and examples, built in a
    // temporary folder, with the standard library unless the file declares C
    // functions itself. True if all pass.
    bool testFile(const std::filesystem::path& sourceFile, BuildOptions options);
}