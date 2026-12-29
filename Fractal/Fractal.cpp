#include "Fractal.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

class InputParser {
public:
    InputParser(int argc, char **argv) {
        for (int i = 1; i < argc; ++i)
            m_tokens.emplace_back(argv[i]);
    }

    // Returns the value following `option` in argv, or empty string.
    std::string getCmdOption(const std::string &option) const {
        auto it = std::find(m_tokens.begin(), m_tokens.end(), option);
        if (it != m_tokens.end() && ++it != m_tokens.end())
            return *it;
        return {};
    }

    bool cmdOptionExists(const std::string &option) const {
        return std::find(m_tokens.begin(), m_tokens.end(), option) != m_tokens.end();
    }

private:
    std::vector<std::string> m_tokens;
};

// Options followed by a value.
bool takesValue(const std::string &option) {
    return option == "-f" || option == "-o" || option == "--std-path" || option == "--diagnostics-format" || option == "create";
}

void printUsage() {
    std::cout
        << "Fractal Command Usage:\n"
        << "  -h, --help                        Show this help\n"
        << "  -v, --verbose                     Dump tokens, AST, IR, and asm\n"
        << "  --no-optimize                     Compile the code exactly as written (debugging)\n"
        << "  --no-regalloc                     Keep every value in memory (debugging)\n"
        << "  --no-bounds-checks                Don't check array indexes at runtime\n"
        << "  --diagnostics-format <text|json>  How errors and warnings are printed\n"
        << "                                    (json: one document on stdout, for editors)\n"
        << "  --json                            Same as --diagnostics-format json\n"
        << "  --check                           Only report errors and warnings: write\n"
        << "                                    no files, don't assemble or link\n"
        << "  --no-contracts                    Don't check 'where' conditions at runtime\n"
        << "  --performance-notes               Say what costs time in loops, and why\n"
        << "  -g                                Debug build: DWARF line table, every\n"
        << "                                    variable in memory, <name>.debug.json\n"
        << "  --symbols                         Add definitions, references and types\n"
        << "                                    to the JSON output (implies --json)\n"
        << "  --std / --no-std                  Compile with / without the standard library\n"
        << "                                    (default: the project's \"Std\"; off for -f)\n"
        << "  --std-path <dir>                  Where the standard library is\n"
        << "  --std-files                       Print the standard library's files, one per line\n"
        << "  create <project_name>             Create a project in the cwd\n"
        << "  build                             Build the project in the cwd\n"
        << "  run                               Build and run the project in the cwd\n"
        << "  run <file> [args...]              Run a file, with values for its 'expects'\n"
        << "                                    (in order, or as --name value)\n"
        << "  test [file]                       Check every 'example' (--json for editors)\n"
        << "  -f <file>                         Compile a single .frc file\n"
        << "  -f <file> -o <out_dir>            Compile to a custom output dir\n";
}

} // namespace

int main(int argc, char **argv) {
    if (argc < 2) {
        printUsage();
        return EXIT_SUCCESS;
    }

    // `run <file> args...`: what follows the file belongs to the program.
    // Compiler options go before the file.
    std::vector<std::string> programArguments;
    std::string runFile;
    bool running = false;
    for (int i = 1; i < argc && !running; i++) {
        if (std::string(argv[i]) != "run" || (i > 1 && std::string(argv[i - 1])[0] == '-' && takesValue(argv[i - 1]))) continue;
        running = true;
        int k = i + 1;
        while (k < argc && argv[k][0] == '-') k += takesValue(argv[k]) ? 2 : 1;
        if (k < argc) {
            runFile = argv[k];
            programArguments.assign(argv + k + 1, argv + argc);
            argc = k;
        }
    }

    InputParser input(argc, argv);

    if (input.cmdOptionExists("-h") || input.cmdOptionExists("--help")) {
        printUsage();
        return EXIT_SUCCESS;
    }

    Fractal::BuildOptions options;
    options.verbose = input.cmdOptionExists("-v") || input.cmdOptionExists("--verbose");
    options.optimize = !input.cmdOptionExists("--no-optimize");
    options.registerAllocation = !input.cmdOptionExists("--no-regalloc");
    options.boundsChecks = !input.cmdOptionExists("--no-bounds-checks");
    options.contracts = !input.cmdOptionExists("--no-contracts");
    options.performanceNotes = input.cmdOptionExists("--performance-notes");
    options.jsonDiagnostics = input.cmdOptionExists("--json");
    options.checkOnly = input.cmdOptionExists("--check");
    options.symbols = input.cmdOptionExists("--symbols");
    options.debugInfo = input.cmdOptionExists("-g");
    if (input.cmdOptionExists("--std")) options.standardLibrary = true;
    if (input.cmdOptionExists("--no-std")) options.standardLibrary = false;
    if (input.cmdOptionExists("--std-path")) {
        options.standardLibraryPath = input.getCmdOption("--std-path");
        options.standardLibrary = options.standardLibrary.value_or(true);
    }
    if (options.symbols) options.jsonDiagnostics = true;
    if (input.cmdOptionExists("--diagnostics-format")) {
        const std::string format = input.getCmdOption("--diagnostics-format");
        if (format == "json") options.jsonDiagnostics = true;
        else if (format == "text") options.jsonDiagnostics = false;
        else {
            std::cerr << "Unknown diagnostics format '" << format
                      << "'. Use 'text' or 'json'.\n";
            return EXIT_FAILURE;
        }
    }

    // For editors: where the standard library's files are, one per line.
    if (input.cmdOptionExists("--std-files")) {
        std::string error;
        auto files = Fractal::standardLibraryFiles(options, error);
        if (files.empty()) {
            std::cerr << error << "\n";
            return EXIT_FAILURE;
        }
        for (const auto &file : files) std::cout << std::filesystem::absolute(file).string() << "\n";
        return EXIT_SUCCESS;
    }

    if (running) return Fractal::runProgram(runFile, programArguments, options);
    if (input.cmdOptionExists("test")) {
        std::string file = input.getCmdOption("test");
        if (!file.empty() && file[0] == '-') file.clear();
        return Fractal::testProgram(file, options);
    }

    const std::string projectName = input.getCmdOption("create");
    if (!projectName.empty()) {
        Fractal::createProject(
            std::filesystem::current_path(),
            Fractal::Project{projectName, "src", "build", Fractal::defaultArchitecture(), true});
        return EXIT_SUCCESS;
    }

    const std::string sourceFile = input.getCmdOption("-f");
    if (!sourceFile.empty()) {
        const std::string outDir = input.getCmdOption("-o");
        return Fractal::buildSingleFile(sourceFile, outDir, options)
            ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    if (input.cmdOptionExists("build")) {
        return Fractal::buildProject(std::filesystem::current_path(), options)
            ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    std::cout << "Unknown command. Run 'Fractal --help' for usage.\n";
    return EXIT_FAILURE;
}
