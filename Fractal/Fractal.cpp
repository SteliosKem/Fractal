#include "Fractal.h"
#include "Error/Codes.h"
#include "Lsp/Server.h"
#include "Sequence/Packages.h"
#include "json.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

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

    // The argument at `index` among those not starting with '-', or "".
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

// Options followed by a value.
bool takesValue(const std::string &option) {
    return option == "-f" || option == "-o" || option == "--std-path" || option == "--diagnostics-format"
        || option == "--report" || option == "--filter";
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
        << "  --report <file>                   Also write the JSON document to <file>\n"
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
        << "  test [<file> | -f <file>]         Run the tests (test \"name\" { ... }) and examples\n"
        << "                                    (example f(2) == 4;) of the project in the cwd,\n"
        << "                                    or of a file; with --check, only list them\n"
        << "  --filter <text>                   Only the tests and examples containing <text>\n"
        << "  --exact                           With --filter: exactly <text>\n"
        << "  -f <file>                         Compile a single .frc file\n"
        << "  -f <file> -o <out_dir>            Compile to a custom output dir\n"
        << "  explain <code>                    What an error code (E0010, W0001) means\n"
        << "  explain --all                     Every code; with --json as a JSON array\n"
        << "  add <git-url> [--name <n>] [--rev <r>]  Add a package to the project in the cwd\n"
        << "                                    (cloned into packages/, pinned in fractal.lock)\n"
        << "  remove <name>                     Remove a package\n"
        << "  fetch                             Get the project's packages at their locked commits\n"
        << "  packages                          List the project's packages; with --json, for editors\n"
        << "  lsp                               A language server on stdin/stdout (LSP),\n"
        << "                                    for editors\n";
}

// `Fractal explain E0010`, `Fractal explain --all [--json]`.
int explain(const InputParser &input) {
    const bool json = input.cmdOptionExists("--json");
    auto asJson = [](const Fractal::ErrorCode &c) {
        return nlohmann::ordered_json{{"code", c.code}, {"title", c.title}, {"explanation", c.explanation}};
    };
    if (input.cmdOptionExists("--all")) {
        if (json) {
            nlohmann::ordered_json all = nlohmann::ordered_json::array();
            for (const auto &c : Fractal::allErrorCodes()) all.push_back(asJson(c));
            std::cout << all.dump(2) << "\n";
        } else {
            for (const auto &c : Fractal::allErrorCodes()) std::cout << c.code << "  " << c.title << "\n";
        }
        return EXIT_SUCCESS;
    }
    const std::string code = input.positional(1);
    const Fractal::ErrorCode *found = Fractal::findErrorCode(code);
    if (!found) {
        std::cerr << (code.empty() ? "Which code? Like: Fractal explain E0010" : "No error code '" + code + "'")
                  << " (Fractal explain --all lists them)\n";
        return EXIT_FAILURE;
    }
    if (json) std::cout << asJson(*found).dump(2) << "\n";
    else std::cout << found->code << ": " << found->title << "\n\n" << found->explanation << "\n";
    return EXIT_SUCCESS;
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
    int commandAt = 1;
    while (commandAt < argc && argv[commandAt][0] == '-') commandAt += takesValue(argv[commandAt]) ? 2 : 1;
    if (commandAt < argc && std::string(argv[commandAt]) == "run") {
        running = true;
        int k = commandAt + 1;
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
    if (std::string(argv[1]) == "explain") return explain(input);
    // Packages: Fractal add <url> [--name n] [--rev r], remove <name>, fetch.
    const std::string command = argv[1];
    if (command == "add" || command == "remove" || command == "fetch") {
        const std::filesystem::path project = std::filesystem::current_path();
        // The URL or name: the first argument that isn't a flag or a flag's value.
        std::string what;
        for (int i = 2; i < argc && what.empty(); i++) {
            const std::string arg = argv[i];
            if (arg == "--name" || arg == "--rev") i++;
            else if (!arg.empty() && arg[0] != '-') what = arg;
        }
        if (command != "fetch" && what.empty()) {
            std::cerr << (command == "add" ? "Which repository? Like: Fractal add https://github.com/me/vec.git\n"
                                           : "Which package? Like: Fractal remove vec\n");
            return EXIT_FAILURE;
        }
        const bool ok = command == "add"
            ? Fractal::addPackage(project, what, input.getCmdOption("--name"), input.getCmdOption("--rev"), std::cout)
            : command == "remove" ? Fractal::removePackage(project, what, std::cout)
                                  : Fractal::fetchPackages(project, std::cout);
        return ok ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (command == "packages") {
        const auto packages = Fractal::listPackages(std::filesystem::current_path(), std::cerr);
        if (!packages) return EXIT_FAILURE;
        if (input.cmdOptionExists("--json")) {
            std::cout << packages->dump(4, ' ', false, nlohmann::ordered_json::error_handler_t::replace) << "\n";
            return EXIT_SUCCESS;
        }
        if (packages->empty()) std::cout << "The project has no packages (Fractal add <git-url>).\n";
        for (const auto &p : *packages) {
            std::cout << p.value("name", "") << " " << p.value("commit", "").substr(0, 10) << " " << p.value("git", "");
            if (p.contains("rev")) std::cout << " at " << p.value("rev", "");
            if (p.contains("neededBy")) std::cout << " (needed by " << p.value("neededBy", "") << ")";
            if (!p.value("fetched", false)) std::cout << " - not fetched: run 'Fractal fetch'";
            std::cout << "\n";
        }
        return EXIT_SUCCESS;
    }
    if (std::string(argv[1]) == "lsp") {
#ifdef _WIN32
        // Content-Length counts bytes: no \r\n translation.
        _setmode(_fileno(stdin), _O_BINARY);
        _setmode(_fileno(stdout), _O_BINARY);
#endif
        return Fractal::Lsp::run(std::cin, std::cout);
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

    if (running) return Fractal::runProgram(runFile, programArguments, options);
    if (options.runTests) { // `test [options] [<file>] [options]`
        std::string file;
        for (int i = 2; i < argc; i += takesValue(argv[i]) ? 2 : 1) {
            if (argv[i][0] == '-') continue;
            if (!file.empty()) {
                std::cerr << "Fractal test takes one file, so '" << argv[i]
                          << "' is one too many (--filter <text> chooses tests)\n";
                return EXIT_FAILURE;
            }
            file = argv[i];
        }
        if (!file.empty()) return Fractal::testFile(file, options) ? EXIT_SUCCESS : EXIT_FAILURE;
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
