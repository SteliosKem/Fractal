// Sequence.h
// Contains Build System related declarations. Sequence is Fractal's build system
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once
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
    };

    void to_json(json& j, const Project& p);
    void from_json(const json& j, Project& p);

    struct BuildOptions {
        bool verbose{ false };   // dump tokens, AST, IR, and asm to stdout
        bool keepAsm{ true };    // keep <name>.asm in intermediate/
        bool registerAllocation{ true }; // false: every temp in a stack slot
        bool boundsChecks{ true };       // check array indexes at runtime
        // Print every diagnostic as one JSON document on stdout instead of
        // text on stderr (all other stdout output moves to stderr).
        bool jsonDiagnostics{ false };
        // Stop after code generation: report errors and warnings, but write
        // no files and run neither the assembler nor the linker (editors).
        bool checkOnly{ false };
        // Add every definition, reference and name type to the JSON (implies JSON).
        bool symbols{ false };
    };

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
}