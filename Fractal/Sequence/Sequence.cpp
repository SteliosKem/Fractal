// Sequence.cpp
// Contains Build System related definitions. Sequence is Fractal's build system
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include "Sequence.h"
#include "Harness.h"
#include "Sequence/Packages.h"
#include "Utilities.h"

#include "Analysis/SemanticAnalyzer.h"
#include "CodeEmission/IntelCodeEmission.h"
#include "CodeGeneration/CodeGenerator.h"
#include "Lexer/Lexer.h"
#include "Parser/CombineFiles.h"
#include "Parser/Parser.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#if !defined(_WIN32) && !defined(_WIN64)
#include <sys/wait.h>
#endif

namespace Fractal {

static std::string quote(const std::filesystem::path &p) {
    return "\"" + p.string() + "\"";
}

// Runs `cmd`, capturing what it prints. On failure reports an error whose
// detail is that output; on success the output (e.g. a linker warning) is
// passed through to stderr in text mode and dropped in JSON mode.
// Runs `shellCommand` (stderr should be redirected to stdout) and returns its
// exit code, with what it printed in `output`. `signal` is set (POSIX) if it
// was killed by one. False if it couldn't be started.
static bool capture(const std::string &shellCommand, std::string &output, int &rc,
                    int *signal = nullptr) {
#if defined(_WIN32) || defined(_WIN64)
    FILE *pipe = _popen(shellCommand.c_str(), "r");
#else
    FILE *pipe = popen(shellCommand.c_str(), "r");
#endif
    if (!pipe) return false;
    char buffer[4096];
    while (size_t n = std::fread(buffer, 1, sizeof buffer, pipe))
        output.append(buffer, n);
#if defined(_WIN32) || defined(_WIN64)
    rc = _pclose(pipe);
    (void)signal;
#else
    int status = pclose(pipe);
    rc = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    if (signal) *signal = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
#endif
    return true;
}

static bool runCommand(const std::string &cmd, const std::string &what,
                       ErrorHandler &errorHandler, const BuildOptions &options) {
    std::string output;
    int rc = 0;
    if (!capture(cmd + " 2>&1", output, rc)) {
        errorHandler.reportError({"Could not run " + what + ": " + cmd, Position{}});
        return false;
    }
    if (rc != 0) {
        Error error{what + " failed (exit " + std::to_string(rc) + "): " + cmd, Position{}};
        error.detail = output;
        errorHandler.reportError(error);
        return false;
    }
    if (!options.jsonDiagnostics) std::cerr << output;
    return true;
}

// Whether `--filter` picks the test (or the example) called `name`.
static bool selected(const std::string &name, const BuildOptions &options) {
    if (options.testFilter.empty()) return true;
    return options.exactTest ? name == options.testFilter
                             : name.find(options.testFilter) != std::string::npos;
}

// Runs each selected test in a process of its own (FRACTAL_TEST says which),
// so a test that panics, fails a bounds check or crashes stops only itself.
// Passed: exit code 0. Prints the results unless the output is JSON.
static void runTests(const std::filesystem::path &binary, std::vector<TestCase> &tests,
                     const BuildOptions &options) {
    const bool text = !options.jsonDiagnostics;
    size_t passed = 0, failed = 0;
    for (size_t i = 0; i < tests.size(); i++) {
        TestCase &test = tests[i];
        if (!selected(test.name, options)) continue;
        const std::string number = std::to_string(i);
#if defined(_WIN32) || defined(_WIN64)
        _putenv_s("FRACTAL_TEST", number.c_str());
        // cmd.exe drops the outer quotes and keeps the ones around the path.
        const std::string command = "\"" + quote(binary) + " 2>&1\"";
#else
        setenv("FRACTAL_TEST", number.c_str(), 1);
        const std::string command = quote(binary) + " 2>&1";
#endif
        if (text) std::cout << "test \"" << test.name << "\" ... " << std::flush;
        auto start = std::chrono::steady_clock::now();
        int rc = 0, signal = 0;
        if (!capture(command, test.output, rc, &signal)) {
            rc = -1;
            test.output = "Could not run " + binary.string();
        }
        test.milliseconds = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
        test.exitCode = signal ? 128 + signal : rc;
        test.status = rc == 0 && !signal ? TestCase::Status::Passed : TestCase::Status::Failed;
        if (test.status == TestCase::Status::Passed) {
            passed++;
            if (text) std::cout << "ok\n";
            continue;
        }
        failed++;
        if (!text) continue;
        std::cout << "FAILED (";
        if (signal) std::cout << "killed by signal " << signal;
        else if ((unsigned)rc >= 0xC0000000u)
            // A Windows exception, e.g. 0xC0000005 (access violation).
            std::cout << "crashed, 0x" << std::hex << std::uppercase << (unsigned)rc << std::dec;
        else std::cout << "exit code " << rc;
        std::cout << ")\n";
        // What it printed, indented.
        std::string line;
        for (char c : test.output) {
            if (c == '\r') continue;
            if (c != '\n') { line += c; continue; }
            std::cout << "    " << line << "\n";
            line.clear();
        }
        if (!line.empty()) std::cout << "    " << line << "\n";
    }
#if defined(_WIN32) || defined(_WIN64)
    _putenv_s("FRACTAL_TEST", "");
#else
    unsetenv("FRACTAL_TEST");
#endif
    if (!text) return;
    if (passed + failed) std::cout << "\n" << passed << " passed, " << failed << " failed\n";
}

// Position of byte `offset` in `text`, a file at `path`, for diagnostics
// about files other than the source (e.g. build_config.json).
static Position positionIn(const std::filesystem::path &path, const std::string &text,
                           size_t offset) {
    offset = std::min(offset, text.size());
    Position position;
    position.sourceFilePath = path;
    position.line = 1;
    for (size_t i = 0; i < offset; i++)
        if (text[i] == '\n') { position.line++; position.lineIndexOffset = (uint32_t)i + 1; }
    position.startIndex = (uint32_t)offset;
    position.endIndex = (uint32_t)std::min(offset + 1, text.size());
    return position;
}

void to_json(json &j, const Project &p) {
    j = json{{"Name", p.name},
             {"SourcePath", p.srcPath},
             {"BuildPath", p.outPath},
             {"Architecture", p.architecture},
             {"Std", p.standardLibrary}};
}

void from_json(const json &j, Project &p) {
    j.at("Name").get_to(p.name);
    j.at("SourcePath").get_to(p.srcPath);
    j.at("BuildPath").get_to(p.outPath);
    j.at("Architecture").get_to(p.architecture);
    p.standardLibrary = j.value("Std", false); // optional
}

std::string defaultArchitecture() {
#if defined(_WIN32) || defined(_WIN64)
    return "x86_64-intel-win";
#else
    return "x86_64-intel-mac";
#endif
}

bool createProject(const std::filesystem::path &projectDir, const Project &project) {
    writeFile(json(project).dump(), projectDir / "build_config.json");

    std::string sampleCode = R"(/* Sample Fractal main file. It has the same name as the project.
The code outside <define> and <external> is the program: it runs from the top.
Every other .frc file in this folder is part of the program too; its top-level
code can be called as a function named after the file.
The standard library ("Std": true in build_config.json) provides println,
printf and the rest of std/std.frc and std/c.frc. */

println("Hello from Fractal!");
)";

    std::filesystem::path srcDir = projectDir / project.srcPath;
    std::filesystem::path outDir = projectDir / project.outPath;

    std::filesystem::create_directory(srcDir);
    std::filesystem::create_directory(outDir);

    writeFile(sampleCode, srcDir / (project.name + ".frc"));

    return true;
}

// <name>.debug.json (`-g`): each function's symbol, file and line, and where
// its variables live ([rbp + offset]; `indirect`: the slot holds the
// value's address), plus the globals. Debuggers use it to show variables,
// since the assembly carries no DWARF variable information.
static std::string debugMapJson(const CodeGenerator& codeGenerator, const IntelCodeEmission& emitter,
                                Platform platform) {
    auto symbol = [&](const std::string& name) { return assemblySymbol(name, platform); };
    json functions = json::array();
    for (const DebugFunction& f : codeGenerator.debugFunctions()) {
        json variables = json::array();
        for (const DebugVariable& v : f.variables)
            variables.push_back({{"name", v.name}, {"type", v.type}, {"line", v.line},
                                 {"offset", v.offset}, {"size", v.size}, {"indirect", v.indirect}});
        functions.push_back({{"name", f.name}, {"symbol", symbol(f.name)},
                             {"file", f.file.empty() ? json(nullptr) : json(emitter.debugPath(f.file).lexically_normal().string())},
                             {"line", f.line}, {"variables", variables}});
    }
    json globals = json::array();
    for (const GlobalVariable& g : codeGenerator.ir().globals) {
        if (g.type.empty()) continue;
        int64_t size = g.zeroBytes ? g.zeroBytes : (int64_t)g.values.size() * (int64_t)g.elementSize;
        globals.push_back({{"name", g.name}, {"symbol", symbol(g.name)}, {"type", g.type}, {"size", size}});
    }
    return json{{"version", 1}, {"functions", functions}, {"globals", globals}}.dump(2) + "\n";
}

// Parses an architecture string to a Platform. Returns false on unknown values.
static bool parseArchitecture(const std::string &arch, Platform &platform) {
    if (arch == "x86_64-intel-win") { platform = Platform::Win; return true; }
    if (arch == "x86_64-intel-mac") { platform = Platform::Mac; return true; }
    return false;
}

// Runs the compiler pipeline on the program's source files (sources[0] is
// the main file) and writes <stem>.asm, <stem>.o, and the final native
// executable into outDir. The stem is the main file's name without
// extension. Line markers name files relative to `sourceRoot` (empty: by
// file name). Diagnostics go to `errorHandler`; `produced` is set to the
// executable's path on success.
std::vector<std::filesystem::path> standardLibraryFiles(const BuildOptions &options, std::string &error) {
    std::filesystem::path dir = options.standardLibraryPath;
    if (dir.empty()) {
        if (const char *env = std::getenv("FRACTAL_STD_PATH"); env && *env) dir = env;
#ifdef FRACTAL_STD_DIR
        else dir = FRACTAL_STD_DIR;
#endif
    }
    // c.frc and std.frc, then the library's other files, by name.
    std::vector<std::filesystem::path> files{dir / "c.frc", dir / "std.frc"};
    for (const auto &file : files)
        if (!std::filesystem::exists(file)) {
            error = "The standard library was not found: " + file.string()
                  + " is missing (set FRACTAL_STD_PATH to its folder)";
            return {};
        }
    std::vector<std::filesystem::path> others;
    std::error_code ec;
    for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
        const auto &path = entry.path();
        if (entry.is_regular_file() && path.extension() == ".frc" && path.filename() != "c.frc"
            && path.filename() != "std.frc")
            others.push_back(path);
    }
    std::sort(others.begin(), others.end());
    files.insert(files.end(), others.begin(), others.end());
    return files;
}

static bool compilePipeline(const std::vector<std::filesystem::path> &sources,
                            const std::filesystem::path &sourceRoot,
                            const std::filesystem::path &outDir,
                            Platform platform,
                            const BuildOptions &options,
                            ErrorHandler &errorHandler,
                            std::filesystem::path &produced,
                            const std::vector<std::filesystem::path> &libraries = {},
                            const std::vector<std::filesystem::path> &packages = {},
                            Harness *harness = nullptr) {
    SemanticAnalyzer semanticAnalyzer(&errorHandler);
    CodeGenerator codeGenerator(&errorHandler);
    codeGenerator.setRegisterAllocation(options.registerAllocation && !options.debugInfo);
    codeGenerator.setOptimize(options.optimize && !options.debugInfo);
    codeGenerator.setDebugInfo(options.debugInfo);
    codeGenerator.setBoundsChecks(options.boundsChecks);
    codeGenerator.setContracts(options.contracts);
    if (options.performanceNotes) codeGenerator.setPerformanceNotes({libraries.begin(), libraries.end()});
    codeGenerator.setSourceRoot(sourceRoot);
    IntelCodeEmission emitter{};
    const std::filesystem::path &sourceFile = sources.front();

    // Each file is lexed and parsed on its own, so one broken file does not
    // hide the errors of the others.
    std::vector<ProgramFile> files;
    bool parsed = true;
    std::vector<std::filesystem::path> all = sources;
    all.insert(all.end(), libraries.begin(), libraries.end());
    // Packages are libraries too: definitions only, kept only where used.
    all.insert(all.end(), packages.begin(), packages.end());
    for (size_t i = 0; i < all.size(); i++) {
        const auto &source = all[i];
        const bool library = i >= sources.size();
        Lexer lexer(&errorHandler);
        errorHandler.setStage(Stage::Lexer);
        if (!lexer.analyze(source)) { parsed = false; continue; }
        if (options.verbose && !library) lexer.print();

        Parser parser(&errorHandler);
        errorHandler.setStage(Stage::Parser);
        parsed &= parser.parse(lexer.getTokenList());
        files.push_back(std::move(parser.program()));
        files.back().sourcePath = source;
        files.back().isLibrary = library;
        files.back().isPackage = i >= sources.size() + libraries.size();
    }
    semanticAnalyzer.setLibraryFiles({libraries.begin(), libraries.end()});
    if (!parsed || errorHandler.hasErrors()) return false;

    errorHandler.setStage(Stage::Analyzer);
    ProgramFile program;
    size_t mainFile = 0;
    // A test build's examples become a file of their own.
    TestHarness examples([&](const std::string &text) { return selected(text, options); });
    if (options.runTests) harness = &examples;
    if (harness && !harness->prepare(files, mainFile, errorHandler)) return false;
    const bool combined = combineFiles(files, mainFile, program, &errorHandler, options.runTests);
    errorHandler.setTests(program.tests);
    if (options.runTests) errorHandler.setExamples(examples.examples());
    if (!combined) return false;
    if (!hasMain(program)) {
        Position start;
        start.sourceFilePath = sourceFile;
        start.line = 1;
        errorHandler.reportError(
            {"The program has no code to run: write it outside <define> in '"
                 + sourceFile.filename().string() + "'",
             start});
        return false;
    }
    if (options.verbose)
        for (auto &definition : program.definitions) definition->print();

    if (!semanticAnalyzer.analyze(&program)) return false;

    errorHandler.setStage(Stage::CodeGen);
    const auto &instructions = codeGenerator.generate(program, platform);
    // Unsupported features report errors during codegen; never assemble the
    // incomplete output.
    if (errorHandler.hasErrors()) return false;
    if (options.checkOnly) {
        if (options.verbose)
            std::cout << "Analysis Completed\n\n-- IR --\n" << IR::toString(codeGenerator.ir())
                      << "-- Registers --\n" << codeGenerator.allocationSummary() << '\n';
        if (options.runTests && !options.jsonDiagnostics) { // `test --check`: only list them
            auto list = [&](const std::string &kind, const std::string &name, const std::string &shown, const Position &at) {
                if (selected(name, options))
                    std::cout << at.sourceFilePath.filename().string() << ":" << at.line << ": " << kind << " " << shown << "\n";
            };
            for (const TestCase &t : program.tests) list("test", t.name, "\"" + t.name + "\"", t.position);
            for (const ExampleCase &e : examples.examples()) list("example", e.text, e.text, e.position);
        }
        return true;
    }
    errorHandler.setStage(Stage::Build);
    if (options.verbose) {
        std::cout << "Analysis Completed\n\n-- IR --\n" << IR::toString(codeGenerator.ir())
                  << "-- Registers --\n" << codeGenerator.allocationSummary() << '\n';
        for (const auto& instruction : instructions) instruction->print();
        std::cout << '\n';
    }

    // Line markers name files relative to this folder (a single file: its own).
    std::error_code absError;
    std::filesystem::path absoluteRoot = std::filesystem::absolute(
        sourceRoot.empty() ? sourceFile.parent_path() : sourceRoot, absError);
    if (options.debugInfo) {
        std::vector<std::filesystem::path> notOurs = libraries;
        notOurs.insert(notOurs.end(), packages.begin(), packages.end());
        emitter.setDebugLines(absoluteRoot, notOurs);
    }
    std::string asmOutput = emitter.emit(&codeGenerator.instructions(),
                                         codeGenerator.genObjects(), platform);
    if (options.verbose) std::cout << asmOutput;

    std::filesystem::create_directories(outDir);

    // The tests are a program of their own, beside the real one.
    std::string stem = sourceFile.stem().string() + (options.runTests ? "-tests" : "");
    std::filesystem::path asmPath = outDir / (stem + ".asm");
    std::filesystem::path objPath = outDir / (stem + ".o");

    writeFile(asmOutput, asmPath);
    if (options.debugInfo)
        writeFile(debugMapJson(codeGenerator, emitter, platform), outDir / (stem + ".debug.json"));

    bool ok = false;
    std::filesystem::path binPath = outDir / (platform == Platform::Win ? stem + ".exe" : stem);
    // Windows, -g: the DWARF, as GNU assembler source that gcc assembles and
    // links with the program (see IntelCodeEmission::writeGasDwarf).
    std::filesystem::path dwarfPath = outDir / (stem + ".debug.s");
    const bool dwarf = platform == Platform::Win && !emitter.debugAssembly().empty();
    if (dwarf) writeFile(emitter.debugAssembly(), dwarfPath);
    if (platform == Platform::Win) {
        ok = runCommand("nasm -f win64 " + quote(asmPath) + " -o " + quote(objPath),
                        "Assembler (nasm)", errorHandler, options)
          && runCommand("gcc " + quote(objPath) + (dwarf ? " " + quote(dwarfPath) : "") + " -o "
                            + quote(binPath),
                        "Linker (gcc)", errorHandler, options);
    } else {
        // -g: the compiler writes the DWARF itself (see IntelCodeEmission::writeDwarf).
        ok = runCommand("nasm -f macho64 " + quote(asmPath) + " -o " + quote(objPath),
                        "Assembler (nasm)", errorHandler, options)
          && runCommand("arch -x86_64 gcc " + quote(objPath) + " -o " + quote(binPath),
                        "Linker (gcc)", errorHandler, options);
    }

    if (!options.keepAsm) {
        std::error_code ec;
        std::filesystem::remove(asmPath, ec);
        if (dwarf) std::filesystem::remove(dwarfPath, ec);
    }

    if (ok) produced = binPath;
    if (ok && options.runTests) {
        std::vector<TestCase> tests = program.tests;
        runTests(binPath, tests, options);
        examples.run(binPath);
        if (!options.jsonDiagnostics) {
            examples.report();
            auto ran = [](const auto &t) { return t.status != TestCase::Status::NotRun; };
            if (std::none_of(tests.begin(), tests.end(), ran)
                && std::none_of(examples.examples().begin(), examples.examples().end(), ran))
                std::cout << (tests.empty() && examples.examples().empty() ? "No tests or examples found.\n"
                                                                          : "Nothing matches the filter.\n");
        }
        errorHandler.setTests(std::move(tests));
        errorHandler.setExamples(examples.examples());
    }
    return ok;
}

// Runs `build` with a fresh ErrorHandler, then prints its diagnostics once:
// as text on stderr with a summary line, or as one JSON document on stdout.
// In JSON mode everything else written to stdout (e.g. -v dumps) goes to
// stderr, so stdout holds only the JSON.
template <typename Build>
static bool runBuild(const BuildOptions &options, Build &&build) {
    ErrorHandler errorHandler;
    std::filesystem::path produced;
    if (options.symbols) errorHandler.enableSymbols();

    std::streambuf *savedStdout = nullptr;
    if (options.jsonDiagnostics) savedStdout = std::cout.rdbuf(std::cerr.rdbuf());
    bool ok = build(errorHandler, produced) && !errorHandler.hasErrors();
    auto failed = [](const auto &t) { return t.status == TestCase::Status::Failed; };
    const bool testsPassed = std::none_of(errorHandler.tests().begin(), errorHandler.tests().end(), failed)
        && std::none_of(errorHandler.examples().begin(), errorHandler.examples().end(), failed);
    if (savedStdout) std::cout.rdbuf(savedStdout);

    if (!options.reportPath.empty())
        writeFile(errorHandler.toJson(ok ? produced : std::filesystem::path{}), options.reportPath);
    if (options.jsonDiagnostics) {
        std::cout << errorHandler.toJson(ok ? produced : std::filesystem::path{}) << std::flush;
    } else {
        errorHandler.outputWarnings();
        errorHandler.outputErrors();
        errorHandler.outputSummary();
    }
    return ok && testsPassed;
}

// buildProject(), with the program's path in `output`.
static bool projectBuild(const std::filesystem::path &projectDir, const BuildOptions &options,
                         std::filesystem::path &output) {
    return runBuild(options, [&](ErrorHandler &errorHandler, std::filesystem::path &produced) {
        std::filesystem::path configPath = projectDir / "build_config.json";
        if (!std::filesystem::exists(configPath)) {
            errorHandler.reportError(
                {"There is no build_config.json file in " + projectDir.string(), Position{}});
            return false;
        }

        Project project{};
        std::string config = readFile(configPath);
        json configDoc;
        try {
            configDoc = json::parse(config);
            configDoc.get_to(project);
        } catch (const json::parse_error &e) {
            // Malformed JSON: point at the byte where parsing failed.
            Error error{"Invalid build_config.json: " + std::string(e.what()),
                        positionIn(configPath, config, e.byte > 0 ? e.byte - 1 : 0)};
            errorHandler.reportError(error);
            return false;
        } catch (const json::exception &e) {
            Error error{"Invalid build_config.json: " + std::string(e.what()), Position{}};
            error.detail = "Expected keys: Name, SourcePath, BuildPath, Architecture.";
            errorHandler.reportError(error);
            return false;
        }

        Platform platform;
        if (!parseArchitecture(project.architecture, platform)) {
            Error error{"Invalid architecture '" + project.architecture
                            + "' in build_config.json",
                        Position{}};
            error.detail = "Supported: x86_64-intel-mac, x86_64-intel-win.";
            size_t at = config.find("\"" + project.architecture + "\"");
            if (at != std::string::npos) {
                error.position = positionIn(configPath, config, at);
                error.position.endIndex = (uint32_t)(at + project.architecture.size() + 2);
            }
            errorHandler.reportError(error);
            return false;
        }

        // Every .frc file under SourcePath is part of the program; the one
        // named after the project is the main file.
        std::filesystem::path srcDir = projectDir / project.srcPath;
        std::filesystem::path mainFile = srcDir / (project.name + ".frc");
        if (!std::filesystem::exists(mainFile)) {
            errorHandler.reportError(
                {"The main file " + mainFile.string() + " does not exist", Position{}});
            return false;
        }
        std::vector<std::filesystem::path> others;
        std::error_code ec;
        for (auto it = std::filesystem::recursive_directory_iterator(srcDir, ec);
             !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            if (it->is_regular_file() && it->path().extension() == ".frc"
                && !std::filesystem::equivalent(it->path(), mainFile))
                others.push_back(it->path());
        }
        std::sort(others.begin(), others.end());
        std::vector<std::filesystem::path> sources{ mainFile };
        sources.insert(sources.end(), others.begin(), others.end());

        std::filesystem::path outDir = projectDir / project.outPath / "intermediate";

        std::vector<std::filesystem::path> libraries;
        if (options.standardLibrary.value_or(project.standardLibrary)) {
            std::string error;
            libraries = standardLibraryFiles(options, error);
            if (libraries.empty()) {
                errorHandler.reportError({error, Position{}});
                return false;
            }
        }
        std::string packageError;
        std::vector<std::filesystem::path> packages = packageSources(projectDir, configDoc, packageError);
        if (!packageError.empty()) {
            errorHandler.reportError({packageError, Position{}});
            return false;
        }
        bool ok = compilePipeline(sources, srcDir, outDir, platform, options, errorHandler, produced,
                                  libraries, packages);
        output = produced;
        return ok;
    });
}

bool buildProject(const std::filesystem::path &projectDir, const BuildOptions &options) {
    std::filesystem::path output;
    return projectBuild(projectDir, options, output);
}

static bool fileBuild(const std::filesystem::path &sourceFile, const std::filesystem::path &outDir,
                      const BuildOptions &options, Harness *harness, std::filesystem::path &output) {
    return runBuild(options, [&](ErrorHandler &errorHandler, std::filesystem::path &produced) {
        if (!std::filesystem::exists(sourceFile)) {
            errorHandler.reportError(
                {"Source file does not exist: " + sourceFile.string(), Position{}});
            return false;
        }

        Platform platform;
        parseArchitecture(defaultArchitecture(), platform);

        std::filesystem::path target = outDir.empty()
            ? sourceFile.parent_path()
            : outDir;
        // A file in the current folder has no parent path.
        if (target.empty()) target = ".";

        std::vector<std::filesystem::path> libraries;
        if (options.standardLibrary.value_or(false)) {
            std::string error;
            libraries = standardLibraryFiles(options, error);
            if (libraries.empty()) {
                errorHandler.reportError({error, Position{}});
                return false;
            }
        }
        bool ok = compilePipeline({ sourceFile }, {}, target, platform, options, errorHandler, produced,
                                  libraries, {}, harness);
        output = produced;
        return ok;
    });
}

bool buildSingleFile(const std::filesystem::path &sourceFile,
                     const std::filesystem::path &outDir,
                     const BuildOptions &options) {
    std::filesystem::path output;
    return fileBuild(sourceFile, outDir, options, nullptr, output);
}

// -- Fractal run / Fractal test ------------------------------------------------

namespace {

// A folder for a program that is only built to be run, removed afterwards.
class TemporaryFolder {
public:
    TemporaryFolder() {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        m_path = std::filesystem::temp_directory_path() / ("fractal-run-" + std::to_string(stamp));
        std::filesystem::create_directories(m_path);
    }
    ~TemporaryFolder() {
        std::error_code ec;
        std::filesystem::remove_all(m_path, ec);
    }
    const std::filesystem::path &path() const { return m_path; }
private:
    std::filesystem::path m_path;
};

} // namespace

int runProgram(const std::filesystem::path &sourceFile, const std::vector<std::string> &arguments,
               BuildOptions options) {
    options.checkOnly = false;
    TemporaryFolder folder;
    std::filesystem::path program;
    if (sourceFile.empty()) {
        if (!arguments.empty()) {
            std::cerr << "A project's program takes no arguments; name a file whose 'expects' describes them\n";
            return EXIT_FAILURE;
        }
        if (!projectBuild(std::filesystem::current_path(), options, program)) return EXIT_FAILURE;
    } else {
        if (!options.standardLibrary) options.standardLibrary = !declaresExternals(sourceFile);
        RunHarness harness(sourceFile, arguments, folder.path());
        if (!fileBuild(sourceFile, folder.path(), options, &harness, program)) return EXIT_FAILURE;
    }
    std::cout << std::flush;
    return runExecutable(program);
}

bool testFile(const std::filesystem::path &sourceFile, BuildOptions options) {
    options.runTests = true;
    if (!options.standardLibrary) options.standardLibrary = !declaresExternals(sourceFile);
    TemporaryFolder folder;
    return buildSingleFile(sourceFile, folder.path(), options);
}

} // namespace Fractal
