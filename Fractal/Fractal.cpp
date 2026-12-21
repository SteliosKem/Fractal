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

    // Returns the first positional argument (one not consumed as a flag value
    // and not starting with '-'). Used to pick out subcommands like `create`
    // or `build`.
    std::string positional(size_t index = 0) const {
        size_t seen = 0;
        for (const auto &t : m_tokens) {
            if (!t.empty() && t[0] == '-') continue;
            if (seen == index) return t;
            ++seen;
        }
        return {};
    }

private:
    std::vector<std::string> m_tokens;
};

void printUsage() {
    std::cout
        << "Fractal Command Usage:\n"
        << "  -h, --help                        Show this help\n"
        << "  -v, --verbose                     Dump tokens, AST, IR, and asm\n"
        << "  --no-regalloc                     Keep every value in memory (debugging)\n"
        << "  --no-bounds-checks                Don't check array indexes at runtime\n"
        << "  --diagnostics-format <text|json>  How errors and warnings are printed\n"
        << "                                    (json: one document on stdout, for editors)\n"
        << "  --json                            Same as --diagnostics-format json\n"
        << "  --check                           Only report errors and warnings: write\n"
        << "                                    no files, don't assemble or link\n"
        << "  -g                                Debug build: DWARF line table, every\n"
        << "                                    variable in memory, <name>.debug.json\n"
        << "  --report <file>                   Also write the JSON document to <file>\n"
        << "  --symbols                         Add definitions, references and types\n"
        << "                                    to the JSON output (implies --json)\n"
        << "  --std / --no-std                  Compile with / without the standard library\n"
        << "                                    (default: the project's \"Std\"; off for -f)\n"
        << "  --std-path <dir>                  Where the standard library is\n"
        << "  --std-files                       Print the standard library's files, one per line\n"
        << "  create <project_name>             Create a project in the cwd\n"
        << "  build                             Build the project in the cwd\n"
        << "  test [-f <file>]                  Build the tests (test \"name\" { ... }) of the\n"
        << "                                    project in the cwd, or of a file, and run\n"
        << "                                    each one; with --check, only list them\n"
        << "  --filter <text>                   Only the tests whose name contains <text>\n"
        << "  --exact                           With --filter: the test named <text>\n"
        << "  -f <file>                         Compile a single .frc file\n"
        << "  -f <file> -o <out_dir>            Compile to a custom output dir\n";
}

} // namespace

int main(int argc, char **argv) {
    if (argc < 2) {
        printUsage();
        return EXIT_SUCCESS;
    }

    InputParser input(argc, argv);

    if (input.cmdOptionExists("-h") || input.cmdOptionExists("--help")) {
        printUsage();
        return EXIT_SUCCESS;
    }

    Fractal::BuildOptions options;
    options.verbose = input.cmdOptionExists("-v") || input.cmdOptionExists("--verbose");
    options.registerAllocation = !input.cmdOptionExists("--no-regalloc");
    options.boundsChecks = !input.cmdOptionExists("--no-bounds-checks");
    options.jsonDiagnostics = input.cmdOptionExists("--json");
    options.checkOnly = input.cmdOptionExists("--check");
    options.symbols = input.cmdOptionExists("--symbols");
    options.debugInfo = input.cmdOptionExists("-g");
    // `Fractal test ...`: the first argument only (`-o test` is a folder).
    options.runTests = std::string(argv[1]) == "test";
    options.testFilter = input.getCmdOption("--filter");
    options.exactTest = input.cmdOptionExists("--exact");
    options.reportPath = input.getCmdOption("--report");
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

    const std::string projectName = options.runTests ? "" : input.getCmdOption("create");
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

    if (options.runTests || input.cmdOptionExists("build")) {
        return Fractal::buildProject(std::filesystem::current_path(), options)
            ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    std::cout << "Unknown command. Run 'Fractal --help' for usage.\n";
    return EXIT_FAILURE;
}
