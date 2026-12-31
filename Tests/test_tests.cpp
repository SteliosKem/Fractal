// test_tests.cpp
// `test "name" { ... }` and `Fractal test`: parsing, naming, the JSON list,
// and (with nasm and gcc) building and running each test on its own.

#include "test_framework.h"

#include "Lexer/Lexer.h"
#include "Parser/CombineFiles.h"
#include "Parser/Parser.h"
#include "Sequence/Sequence.h"
#include "Utilities.h"
#include "json.hpp"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>

namespace {

namespace fs = std::filesystem;
using nlohmann::json;

bool tools() {
#if defined(_WIN32) || defined(_WIN64)
    return std::system("where nasm > NUL 2>&1") == 0 && std::system("where gcc > NUL 2>&1") == 0;
#else
    return std::system("which nasm > /dev/null 2>&1") == 0
        && std::system("which gcc > /dev/null 2>&1") == 0;
#endif
}

struct Parsed {
    bool ok;
    Fractal::ProgramFile program;
    std::vector<Fractal::Error> errors;
};

Parsed parse(const std::string &source) {
    Fractal::ErrorHandler errors;
    Fractal::Lexer lexer(&errors);
    lexer.analyzeText(source, "tests.frc");
    Fractal::Parser parser(&errors);
    bool ok = parser.parse(lexer.getTokenList());
    return { ok, std::move(parser.program()), errors.errors() };
}

Fractal::FunctionDefinition *function(const Fractal::ProgramFile &program, size_t index) {
    return dynamic_cast<Fractal::FunctionDefinition *>(program.definitions.at(index).get());
}

struct Run {
    bool ok;
    json doc;
    fs::path dir;
};

// Writes `source` as <name>.frc and runs `Fractal test -f` on it (with the
// standard library, for assert and panic), or just builds it.
Run build(const std::string &name, const std::string &source, bool runTests = true,
          bool checkOnly = false, const std::string &filter = "", bool exact = false) {
    fs::path dir = fs::temp_directory_path() / ("fractal_tests_" + name);
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    fs::path file = dir / (name + ".frc");
    Fractal::writeFile(source, file);

    Fractal::BuildOptions options;
    options.jsonDiagnostics = true;
    options.standardLibrary = true;
    options.runTests = runTests;
    options.checkOnly = checkOnly;
    options.testFilter = filter;
    options.exactTest = exact;
    std::ostringstream captured;
    std::streambuf *saved = std::cout.rdbuf(captured.rdbuf());
    bool ok = Fractal::buildSingleFile(file, dir, options);
    std::cout.rdbuf(saved);
    Run run{ ok, json::parse(captured.str()), dir };
    for (const auto &d : run.doc["diagnostics"])
        if (d["severity"] == "error") std::cerr << "    " << d["message"].get<std::string>() << "\n";
    return run;
}

const json *test(const json &doc, const std::string &name) {
    for (const auto &t : doc["tests"])
        if (t["name"] == name) return &t;
    return nullptr;
}

int exitCodeOf(const fs::path &binary) {
    int raw = std::system(("\"" + binary.string() + "\"").c_str());
#if defined(_WIN32) || defined(_WIN64)
    return raw;
#else
    return (raw & 0x7f) != 0 ? -1 : (raw >> 8) & 0xff;
#endif
}

const char *Program = R"(<define>
fn add(a: i64, b: i64): i64 {
    return a + b;
}

test "adds" {
    assert(add(2, 3) == 5, "2 + 3");
}

test "adds wrong" {
    println("checking");
    assert(add(2, 2) == 5, "2 + 2 is not 5");
}

test "reads past the end" {
    let a: [i32, 2] = [1, 2];
    let i = 2;
    let x = a[i];
}

test "returns early" {
    if add(1, 1) == 2 => return;
    panic("not reached");
}
<!define>

println("the program");
return 7;
)";

} // namespace

// -- Parsing ------------------------------------------------------------------

TEST_CASE("tests: a test is a function with its name") {
    auto r = parse("<define>\ntest \"adds numbers\" {\n    let x = 1;\n}\n<!define>\n");
    REQUIRE(r.ok);
    REQUIRE_EQ(r.program.definitions.size(), size_t{1});
    auto *f = function(r.program, 0);
    REQUIRE(f != nullptr);
    CHECK_EQ(f->testName, std::string("adds numbers"));
    CHECK_EQ(f->parameterList.size(), size_t{0});
    // Errors about the whole test point at `test "adds numbers"`.
    CHECK_EQ(f->nameToken.position.line, uint32_t{2});
    CHECK_EQ(f->nameToken.position.endIndex - f->nameToken.position.startIndex,
             (uint32_t)std::string("test \"adds numbers\"").size());
}

TEST_CASE("tests: 'test' is still a name everywhere else") {
    auto r = parse("<define>\nlet test: i32 = 1;\nfn test2(test: i32): i32 { return test; }\n<!define>\n"
                   "let x = test;\n");
    CHECK(r.ok);
    CHECK_EQ(r.program.definitions.size(), size_t{2});
}

TEST_CASE("tests: a test needs a body") {
    auto r = parse("<define>\ntest \"no body\";\n<!define>\n");
    CHECK(!r.ok);
    REQUIRE(!r.errors.empty());
    CHECK(r.errors[0].message.find("Expected '{'") != std::string::npos);
}

// -- Naming and leaving tests out ---------------------------------------------

TEST_CASE("tests: combineFiles names the tests and leaves them out of programs") {
    auto a = parse("<define>\ntest \"one\" { }\ntest \"two\" { }\n<!define>\nreturn 0;\n");
    auto b = parse("<define>\ntest \"three\" { }\n<!define>\n");
    std::vector<Fractal::ProgramFile> files;
    files.push_back(std::move(a.program));
    files.back().sourcePath = "app.frc";
    files.push_back(std::move(b.program));
    files.back().sourcePath = "other.frc";
    Fractal::ErrorHandler errors;
    Fractal::ProgramFile out;
    REQUIRE(Fractal::combineFiles(files, 0, out, &errors));
    REQUIRE_EQ(out.tests.size(), size_t{3});
    CHECK_EQ(out.tests[0].name, std::string("one"));
    CHECK_EQ(out.tests[2].name, std::string("three"));
    CHECK_EQ(out.tests[2].function, std::string("__test_2"));
    for (auto &definition : out.definitions)
        if (auto *f = dynamic_cast<Fractal::FunctionDefinition *>(definition.get());
            f && !f->testName.empty())
            CHECK(f->fromLibrary); // dropped, as nothing calls it
    CHECK(Fractal::hasMain(out));
}

TEST_CASE("tests: two tests with one name are a warning") {
    auto a = parse("<define>\ntest \"same\" { }\ntest \"same\" { }\n<!define>\n");
    std::vector<Fractal::ProgramFile> files;
    files.push_back(std::move(a.program));
    files.back().sourcePath = "app.frc";
    Fractal::ErrorHandler errors;
    Fractal::ProgramFile out;
    CHECK(Fractal::combineFiles(files, 0, out, &errors));
    REQUIRE_EQ(errors.warnings().size(), size_t{1});
    CHECK(errors.warnings()[0].message.find("already a test named 'same'") != std::string::npos);
    CHECK_EQ(errors.warnings()[0].notes.size(), size_t{1});
}

TEST_CASE("tests: running tests, main runs the one FRACTAL_TEST names") {
    auto a = parse("<define>\nfn main(): i32 { return 1; }\ntest \"t\" { }\n<!define>\n");
    std::vector<Fractal::ProgramFile> files;
    files.push_back(std::move(a.program));
    files.back().sourcePath = "app.frc";
    Fractal::ErrorHandler errors;
    Fractal::ProgramFile out;
    REQUIRE(Fractal::combineFiles(files, 0, out, &errors, true));
    int mains = 0;
    bool testKept = false;
    for (auto &definition : out.definitions)
        if (auto *f = dynamic_cast<Fractal::FunctionDefinition *>(definition.get())) {
            if (f->nameToken.value == "main") mains++;
            if (f->nameToken.value == "__test_0") testKept = !f->fromLibrary;
        }
    CHECK_EQ(mains, 1); // the program's own main is set aside
    CHECK(testKept);
}

// -- Checking and listing ------------------------------------------------------

TEST_CASE("tests: the JSON lists every test where it is") {
    auto run = build("list", Program, false, true);
    CHECK(run.ok);
    REQUIRE(run.doc.contains("tests"));
    REQUIRE_EQ(run.doc["tests"].size(), size_t{4});
    const json *t = test(run.doc, "adds wrong");
    REQUIRE(t != nullptr);
    CHECK_EQ((*t)["status"].get<std::string>(), std::string("notRun"));
    CHECK_EQ((*t)["range"]["start"]["line"].get<int>(), 10);
    CHECK_EQ((*t)["range"]["start"]["column"].get<int>(), 1);
    CHECK(!t->contains("exitCode"));
}

TEST_CASE("tests: errors inside a test name the test") {
    auto run = build("error", "<define>\ntest \"bad\" {\n    return 5;\n}\n<!define>\n", true, true);
    CHECK(!run.ok);
    REQUIRE(!run.doc["diagnostics"].empty());
    std::string message = run.doc["diagnostics"][0]["message"];
    CHECK(message.find("Test 'bad'") != std::string::npos);
    CHECK(message.find("give it a return type") == std::string::npos);
}

// -- Running ---------------------------------------------------------------------

TEST_CASE("tests: each test runs on its own and reports how it went") {
    if (!tools()) { std::cout << "    (skipped: nasm/gcc not found)\n"; return; }
    auto run = build("run", Program);
    CHECK(!run.ok); // two tests fail
    CHECK(run.doc["success"].get<bool>()); // but it compiled
    REQUIRE_EQ(run.doc["tests"].size(), size_t{4});

    const json *adds = test(run.doc, "adds");
    REQUIRE(adds != nullptr);
    CHECK_EQ((*adds)["status"].get<std::string>(), std::string("passed"));
    CHECK_EQ((*adds)["exitCode"].get<int>(), 0);

    const json *wrong = test(run.doc, "adds wrong");
    REQUIRE(wrong != nullptr);
    CHECK_EQ((*wrong)["status"].get<std::string>(), std::string("failed"));
    CHECK_EQ((*wrong)["exitCode"].get<int>(), 1);
    std::string output = (*wrong)["output"];
    CHECK(output.find("checking") != std::string::npos);
    CHECK(output.find("panic: 2 + 2 is not 5") != std::string::npos);
    // The main file's code doesn't run.
    CHECK(output.find("the program") == std::string::npos);

    const json *bounds = test(run.doc, "reads past the end");
    REQUIRE(bounds != nullptr);
    CHECK_EQ((*bounds)["exitCode"].get<int>(), 101);

    CHECK_EQ((*test(run.doc, "returns early"))["status"].get<std::string>(), std::string("passed"));

    // The tests are a program of their own; the real one still builds and runs.
    CHECK(fs::exists(run.dir / ("run-tests" + std::string(fs::path(run.doc["output"].get<std::string>()).extension().string()))));
    auto program = build("run", Program, false);
    REQUIRE(program.ok);
    CHECK(!program.doc["tests"].empty());
    CHECK_EQ(exitCodeOf(program.doc["output"].get<std::string>()), 7);
}

TEST_CASE("tests: a filter picks the tests to run") {
    if (!tools()) { std::cout << "    (skipped: nasm/gcc not found)\n"; return; }
    auto some = build("filter", Program, true, false, "adds");
    CHECK(!some.ok);
    CHECK_EQ((*test(some.doc, "adds"))["status"].get<std::string>(), std::string("passed"));
    CHECK_EQ((*test(some.doc, "adds wrong"))["status"].get<std::string>(), std::string("failed"));
    CHECK_EQ((*test(some.doc, "returns early"))["status"].get<std::string>(), std::string("notRun"));

    auto one = build("filter", Program, true, false, "adds", true);
    CHECK(one.ok);
    CHECK_EQ((*test(one.doc, "adds"))["status"].get<std::string>(), std::string("passed"));
    CHECK_EQ((*test(one.doc, "adds wrong"))["status"].get<std::string>(), std::string("notRun"));
}
