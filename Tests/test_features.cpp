// test_features.cpp
// Loops over ranges and values, interpolated strings, function values,
// slices, `?`, defer, contracts, class operators, named and default
// arguments, constants made of constants, units, `Fractal run`,
// `Fractal test` and --performance-notes.
//
// Tests/features/<name>.frc run with and without the optimizer and register
// allocation; each must print <name>.out, which ends in its exit code.

#include "test_framework.h"

#include "Sequence/Sequence.h"
#include "Utilities.h"
#include "json.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#ifndef FRACTAL_TEST_FEATURES_DIR
#define FRACTAL_TEST_FEATURES_DIR "."
#endif

namespace {

namespace fs = std::filesystem;
using nlohmann::json;

bool tools() {
    return std::system("which nasm > /dev/null 2>&1") == 0 && std::system("which gcc > /dev/null 2>&1") == 0;
}

fs::path folder(const std::string &name) {
    fs::path dir = fs::temp_directory_path() / ("fractal_feature_" + name);
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    return dir;
}

// Runs `action`, returning what it writes to std::cout.
template <typename Action>
std::string capture(Action action) {
    std::ostringstream captured;
    std::streambuf *saved = std::cout.rdbuf(captured.rdbuf());
    action();
    std::cout.rdbuf(saved);
    return captured.str();
}

Fractal::BuildOptions options() {
    Fractal::BuildOptions o;
    o.jsonDiagnostics = true;
    o.standardLibrary = true;
    return o;
}

json check(const std::string &source, Fractal::BuildOptions o = options()) {
    fs::path file = folder("check") / "check.frc";
    Fractal::writeFile(source, file);
    o.checkOnly = true;
    return json::parse(capture([&] { Fractal::buildSingleFile(file, file.parent_path(), o); }));
}

std::string program(const std::string &definitions, const std::string &code) {
    return "<define>\n" + definitions + "\n<!define>\n" + code + "\nreturn 0;\n";
}

std::string errorOf(const std::string &definitions, const std::string &code) {
    const json doc = check(program(definitions, code));
    for (const auto &d : doc["diagnostics"])
        if (d["severity"] == "error") return d["message"].get<std::string>();
    return "";
}

std::string read(const fs::path &path) {
    std::ifstream file(path);
    std::stringstream text;
    text << file.rdbuf();
    return text.str();
}

// Builds and runs `file`; its output, then "exit N".
std::string runFile(const fs::path &file, const fs::path &dir, const Fractal::BuildOptions &o) {
    bool ok = false;
    const std::string document = capture([&] { ok = Fractal::buildSingleFile(file, dir, o); });
    if (!ok) return document;
    const fs::path binary = dir / file.stem(), out = dir / "out";
    int raw = std::system(("\"" + binary.string() + "\" > \"" + out.string() + "\" 2>\"" + (dir / "err").string() + "\"").c_str());
    return read(out) + "exit " + std::to_string((raw & 0x7f) ? -1 : (raw >> 8) & 0xff) + "\n";
}

void feature(const std::string &name) {
    if (!tools()) return;
    const fs::path source = fs::path(FRACTAL_TEST_FEATURES_DIR) / (name + ".frc");
    const std::string expected = read(fs::path(FRACTAL_TEST_FEATURES_DIR) / (name + ".out"));
    REQUIRE(!expected.empty());
    for (int variant = 0; variant < 3; variant++) {
        Fractal::BuildOptions o = options();
        o.optimize = variant == 0;
        o.registerAllocation = variant < 2;
        CHECK_EQ(runFile(source, folder(name + std::to_string(variant)), o), expected);
    }
}

void failsWith(const std::string &definitions, const std::string &code, int exitCode, const std::string &message) {
    fs::path dir = folder("fails");
    Fractal::writeFile(program(definitions, code), dir / "fails.frc");
    CHECK_EQ(runFile(dir / "fails.frc", dir, options()), "exit " + std::to_string(exitCode) + "\n");
    CHECK_EQ(read(dir / "err"), message + "\n");
}

struct Rejected {
    const char *definitions;
    const char *code;
    const char *message; // part of the first error
};

void rejects(const std::vector<Rejected> &cases) {
    for (const auto &c : cases) {
        const std::string error = errorOf(c.definitions, c.code);
        if (error.find(c.message) == std::string::npos)
            std::cerr << "    " << c.definitions << " | " << c.code << "\n    got: " << error << "\n    not: " << c.message << "\n";
        CHECK(error.find(c.message) != std::string::npos);
    }
}

} // namespace

TEST_CASE("features: loops, strings, slices, defer, ?, operators, arguments") { feature("syntax"); }
TEST_CASE("features: function values and closures") { feature("functions"); }
TEST_CASE("features: methods with type parameters") { feature("generic_methods"); }
TEST_CASE("features: library functions that take functions") { feature("std_functions"); }
TEST_CASE("features: units") { feature("units"); }
TEST_CASE("features: inheritance with the other features") { feature("inheritance"); }

TEST_CASE("features: failed slices and contracts stop the program") {
    if (!tools()) return;
    failsWith("fn part(a: [i32], n: i64): i64 { return a[1..n].size; }", "let a = [1, 2, 3]; let n = part(a, 5);",
              101, "fails.frc:2:42: slice 1..5 is out of bounds for an array of 3 elements");
    failsWith("fn half(n: i32 where n > 0): i32 { return n / 2; }\nfn zero(k: i32): i32 { let t = k; while t > 0 => t -= 1; return t; }",
              "let n = half(zero(3));", 103, "fails.frc:2:22: 'half' requires n > 0 (for 'n')");
}

TEST_CASE("features: errors in loops, constants and arguments") {
    rejects({
        {"const A: i32 = B; const B: i32 = A;", "", "depends on itself"},
        {"const A: i32 = A;", "", "depends on itself"},
        {"const A: i32 = B; const B: i32 = A;", "let a: [i32, B];", "depends on itself"},
        {"", "for i in 0..3 => { i = 5; }", "Cannot assign to constant 'i'"},
        {"", "for i in 5 => { }", "for a range, write 0..n"},
        {"class C { public x: i32; }", "let c: C; for i in c => { }", "size() and operator []"},
        {"fn g(a: i32, b: i32 = 1) { }", "g(b: 2);", "needs a value for 'a'"},
        {"fn g(a: i32, b: i32 = 1) { }", "g();", "needs a value for 'a'"},
        {"fn g(a: i32, b: i32 = 1) { }", "g(1, c: 3);", "no parameter 'c'"},
        {"fn g(a: i32, b: i32 = 1) { }", "g(a: 1, 2);", "must come before the named ones"},
        {"fn g(a: i32, b: i32 = 1) { }", "g(1, a: 2);", "given twice"},
        {"fn g(a: i32 = 1, b: i32) { }", "", "needs a default too"},
        {"fn g(a: i32 where a > 0) { }", "g(0);", "requires a > 0"},
        {"const N: i32 = 3; const M: i32 = N * 2 + 1; fn g() { let a: [i32, M]; a[7] = 1; }", "", "array of 7 elements"},
        {"", "let a = 0x;", "hexadecimal digits"},
    });
}

TEST_CASE("features: errors in slices, strings, ?, defer and match") {
    rejects({
        {"", "let a = [1, 2, 3]; let b = a[2..5];", "ends at 5"},
        {"", "let a = [1, 2, 3]; let b = a[2..1];", "after its end"},
        {"", "let x = 5; let y = x[1..2];", "Cannot take a slice"},
        {"", "println($\"{1:q}\");", "isn't a format"},
        {"", "println($\"{1 +}\");", "Expected an expression"},
        {"", "println($\"{} }\");", "'}' without a '{'"},
        {"class V { public x: i32; }", "let v: V; println($\"{v}\");", "use its fields"},
        {"fn p(): Option<i32> { return Option.None; }", "let a = p()?;", "main code"},
        {"fn p(): Option<i32> { return Option.None; } fn q(): i32 { return p()?; }", "", "'q' returns 'i32'"},
        {"fn q() { defer { return; } }", "", "can't be used in a 'defer'"},
        {"fn q(x: i32) { if x > 1 => defer q(1); }", "", "directly inside a block"},
        {"enum N { A(i32), B }", "let n = N.A(1); match n { A(x) => println(\"a\"); B(y) => println(\"b\"); }", "carries no value"},
    });
}

TEST_CASE("features: errors with function values, operators and methods") {
    rejects({
        {"", "let f = fn(x) => x * 2;", "Can't tell the type of 'x'"},
        {"", "let k = 1; let f = fn(x: i32) => k += x;", "was copied into this function"},
        {"fn g(f: fn(i32): i32) { }", "g(println);", "must be 'fn(i32): i32'"},
        {"@external\nfn atexit(f: fn()): i32;", "let k = 2; atexit(fn() { println($\"{k}\"); });", "C can't call"},
        {"class D { public destroy() { } }", "let d: D; let f = fn() { let x = &d; };", "can't be copied into this function"},
        {"class V { public x: i32; }", "let v: V; v[0] = 1;", "no 'operator []='"},
        {"class V { public x: i32; }", "let v: V; let w = v + v;", "Cannot use '+'"},
        {"class W { public f<T>(x: T): T { return x; } public f(x: i32) { } }", "", "already defined"},
        {"class W { private f<T>(x: T): T { return x; } }", "let w: W; w.f(3);", "is private"},
        {"class W { public f<T>(): i32 { return 1; } }", "let w: W; w.f();", "Can't tell what 'T' is"},
    });
}

TEST_CASE("features: errors with inheritance and the other features") {
    rejects({
        {"class A { public virtual f<T>(x: T): T { return x; } }", ";", "A method with type parameters can't be 'virtual'"},
        {"class A { public f<T>(x: T): T { return x; } }\nclass B inherits A { public g(): i32 { return super.f(1); } }", ";",
         "has type parameters, so no class can override it"},
        {"class A { public x: i32; public init(x: i32) { this->x = x; } }\nclass B inherits A { public init() { } }", ";", "super.init"},
        {"class A { public init(x: i32 where x > 0) { } }\nclass B inherits A { public init() { super.init(0); } }", ";", "requires x > 0"},
        {"class A { public f(a: i32): i32 { return a; } }\nclass B inherits A { public g(): i32 { return super.f(b: 1); } }", ";",
         "has no parameter 'b'"},
    });
}

TEST_CASE("features: units must match") {
    const std::string values = "let d: f64<m> = 5.0; let t: f64<s> = 2.0; let y = 2.0; ";
    const std::vector<std::pair<std::string, std::string>> cases = {
        {"let x = d + t;", "the units differ"},
        {"let x = d < t;", "the units differ"},
        {"let x = d + y;", "one has no unit"},
        {"d = y;", "Cannot assign"},
        {"let x: f64<s> = d;", "Cannot initialize"},
        {"let x = f64<km>(d);", "doesn't scale"},
        {"d *= d;", "f64<m^2>"},
        {"let x = max(d, t);", "can't be both"},
        {"let x: str<m> = \"a\";", "Only numbers"},
        {"let x: f64<3> = 1.0;", "Expected a unit's name"},
    };
    for (const auto &[code, message] : cases) CHECK(errorOf("", values + code).find(message) != std::string::npos);
    CHECK_EQ(errorOf("", values + "let a: f64<m/s/s> = d / t / t; let b: f64<m/s^2> = a; let c: f64 = d / d;"), "");
}

TEST_CASE("features: Fractal run passes arguments to expects") {
    if (!tools()) return;
    fs::path dir = folder("run");
    Fractal::writeFile("expects(n: i32 where n >= 0, label: str = \"r\", twice: bool = false): i32;\n"
                       "if twice => return n * 2;\nif streq(label, \"r\") => return n;\nreturn 200 + n;\n", dir / "calc.frc");
    // The program writes to the real stdout, so its output goes to a file.
    auto fails = [&](const std::vector<std::string> &arguments) {
        json doc = json::parse(capture([&] { Fractal::runProgram(dir / "calc.frc", arguments, options()); }));
        return doc["errorCount"].get<int>() == 1 ? doc["diagnostics"][0]["message"].get<std::string>() : "";
    };
    CHECK(fails({}).find("Missing a value for 'n'") != std::string::npos);
    CHECK(fails({"x"}).find("isn't a value for 'n'") != std::string::npos);
    CHECK(fails({"--zz", "1"}).find("no parameter 'zz'") != std::string::npos);
    CHECK(fails({"1", "a", "true", "4"}).find("one too many") != std::string::npos);
    CHECK(fails({"-3"}).find("requires n >= 0") != std::string::npos);

    Fractal::writeFile("expects(n: i32, label: str = \"r\");\nlet f = fopen(\"" + (dir / "out").string()
                       + "\", \"w\"); fprintf(f, \"%d %s\", n, label); fclose(f);\n", dir / "save.frc");
    capture([&] { CHECK_EQ(Fractal::runProgram(dir / "save.frc", {"--label", "a \"b\" \\", "4"}, options()), 0); });
    CHECK_EQ(read(dir / "out"), "4 a \"b\" \\");
}

TEST_CASE("features: Fractal test runs the examples") {
    if (!tools()) return;
    fs::path file = folder("examples") / "examples.frc";
    Fractal::writeFile(program("fn sq(x: i64): i64 { return x * x; }\nexample sq(3) == 9;\nexample sq(3) == 10;\n"
                               "fn at(i: i64): i32 { let a = [1, 2]; return a[i]; }\nexample at(4) == 1;\nexample sq(2) > 3;",
                               "println(\"not run\");"), file);
    bool passed = true;
    const json doc = json::parse(capture([&] { passed = Fractal::testFile(file, options()); }));
    CHECK(!passed);
    const json &examples = doc["examples"];
    REQUIRE_EQ(examples.size(), (size_t)4);
    CHECK_EQ(examples[0]["status"].get<std::string>(), "passed");
    CHECK_EQ(examples[1]["status"].get<std::string>(), "failed");
    CHECK_EQ(examples[1]["got"].get<std::string>(), "9");
    CHECK_EQ(examples[1]["expected"].get<std::string>(), "10");
    CHECK_EQ(examples[1]["range"]["start"]["line"].get<int>(), 4);
    CHECK_EQ(examples[2]["exitCode"].get<int>(), 101); // it ended the program; the rest still ran
    CHECK_EQ(examples[3]["status"].get<std::string>(), "passed");
}

TEST_CASE("features: an example is reported as it's written") {
    // Editors run one example by its text, so nothing in it may change.
    fs::path file = folder("written") / "written.frc";
    Fractal::writeFile(program("fn same(a: str, b: str): bool { return a[0] == b[0]; }\n"
                               "example same(\"a\\n\\\"b\", $\"x{1 + 2}\\t{{y}}\") // why\n  or   0xFF == 1_0 ;\n", ""), file);
    Fractal::BuildOptions o = options();
    o.checkOnly = true;
    const json doc = json::parse(capture([&] { Fractal::testFile(file, o); }));
    REQUIRE_EQ(doc["examples"].size(), (size_t)1);
    CHECK_EQ(doc["examples"][0]["text"].get<std::string>(), "same(\"a\\n\\\"b\", $\"x{1 + 2}\\t{{y}}\") or 0xFF == 1_0");
}

TEST_CASE("features: Fractal test runs tests and examples together") {
    if (!tools()) return;
    fs::path file = folder("both") / "both.frc";
    Fractal::writeFile(program("class Base { public virtual id(n: i32 = 1): i32 { return n; } }\n"
                               "class Kid inherits Base { public override id(n: i32 = 1): i32 { return n * 2; } }\n"
                               "@internal\nfn hidden(x: i32 where x > 0): i32 { return x + 1; }\n"
                               "example hidden(1) == 2;\nexample Kid().id() == 2;\n"
                               "test \"kid\" { assert(Kid().id(n: 4) == 8, \"8\"); }\n"
                               "test \"hidden\" { println(\"said\"); assert(hidden(1) == 3, \"wrong\"); }",
                               "println(\"not run\");"), file);
    auto run = [&](const std::string &filter, bool exact, bool check, bool &ok) {
        Fractal::BuildOptions o = options();
        o.testFilter = filter;
        o.exactTest = exact;
        o.checkOnly = check;
        const json doc = json::parse(capture([&] { ok = Fractal::testFile(file, o); }));
        std::string all;
        for (const char *kind : {"tests", "examples"})
            for (const json &one : doc[kind]) all += one["status"].get<std::string>() + " ";
        return all;
    };
    bool ok = true;
    CHECK_EQ(run("", false, false, ok), "passed failed passed passed ");
    CHECK(!ok);
    CHECK_EQ(run("kid", false, false, ok), "passed notRun notRun notRun "); // the case counts
    CHECK(ok);
    CHECK_EQ(run("hidden", false, false, ok), "notRun failed passed notRun ");
    CHECK_EQ(run("hidden(1) == 2", true, false, ok), "notRun notRun passed notRun ");
    CHECK(ok);
    CHECK_EQ(run("", false, true, ok), "notRun notRun notRun notRun ");
    CHECK(ok);

    Fractal::BuildOptions text = options();
    text.jsonDiagnostics = false;
    text.checkOnly = true;
    CHECK_EQ(capture([&] { Fractal::testFile(file, text); }),
             "both.frc:8: test \"kid\"\nboth.frc:9: test \"hidden\"\n"
             "both.frc:6: example hidden(1) == 2\nboth.frc:7: example Kid().id() == 2\n");
}

TEST_CASE("features: symbols list examples and hide the compiler's variables") {
    Fractal::BuildOptions o = options();
    o.symbols = true;
    const json doc = check(program("fn one(): i32 { return 1; }\nexample one() == 1;", "for x in [1, 2][0..2] => println($\"{x}\");"), o);
    bool example = false, loop = false, hidden = false;
    for (const auto &d : doc["symbols"]["definitions"]) {
        const std::string name = d["name"].get<std::string>();
        example |= d["kind"] == "example" && name == "one() == 1";
        loop |= d["kind"] == "local" && name == "x";
        hidden |= name[0] == '$';
    }
    CHECK(example);
    CHECK(loop);
    CHECK(!hidden);
}

TEST_CASE("features: performance notes say what stays in loops") {
    Fractal::BuildOptions o = options();
    o.performanceNotes = true;
    auto notes = [&](const std::string &definitions, const std::string &code) {
        const json doc = check(program(definitions, code), o);
        std::string all;
        for (const auto &d : doc["diagnostics"])
            if (d["severity"] == "hint") all += d["message"].get<std::string>() + "\n";
        return all;
    };
    const std::string sum = "fn sum(a: [i32], b: [i32]): i64 { let t: i64 = 0; for i in 0..b.size => t += ";
    CHECK(notes(sum + "a[i]; return t; }", "let a = [1, 2]; return i32(sum(a, a));").find("nothing shows that 'i' stays below a.size") != std::string::npos);
    CHECK_EQ(notes(sum + "b[i]; return t; }", "let a = [1, 2]; return i32(sum(a, a));"), "");
    CHECK(notes("fn fib(n: i64): i64 { if n < 2 => return n; return fib(n - 1) + fib(n - 2); }",
                "let t: i64 = 0; for i in 0..9 => t += fib(i); return i32(t);").find("'fib' is called on every turn") != std::string::npos);
    CHECK(notes("", "for i in 0..9 => { let s = $\"{i}\"; free(s); }").find("makes a new string") != std::string::npos);
}
