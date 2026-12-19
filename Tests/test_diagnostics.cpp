// test_diagnostics.cpp
// Tests for machine-readable (JSON) diagnostics: runs buildSingleFile /
// buildProject with jsonDiagnostics on, captures stdout, and checks the
// document's shape, locations, notes and stages.

#include "test_framework.h"

#include "Sequence/Sequence.h"
#include "Utilities.h"
#include "json.hpp"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <sstream>

namespace {

namespace fs = std::filesystem;
using nlohmann::json;

fs::path scratchDir(const std::string &name) {
    fs::path dir = fs::temp_directory_path() / ("fractal_diag_" + name);
    fs::create_directories(dir);
    return dir;
}

// Captures everything written to std::cout while `run` executes.
template <typename Run>
std::string captureStdout(Run &&run) {
    std::ostringstream captured;
    std::streambuf *saved = std::cout.rdbuf(captured.rdbuf());
    run();
    std::cout.rdbuf(saved);
    return captured.str();
}

struct JsonBuild {
    bool ok;
    json doc;
    fs::path source;
};

// Writes `source` to a file and compiles it with JSON diagnostics. The
// whole of stdout must be one JSON document.
JsonBuild buildJson(const std::string &source, const std::string &name,
                    bool verbose = false) {
    fs::path dir = scratchDir(name);
    fs::path file = dir / (name + ".frc");
    Fractal::writeFile(source, file);
    Fractal::BuildOptions options;
    options.jsonDiagnostics = true;
    options.verbose = verbose;
    bool ok = false;
    std::string out = captureStdout([&] { ok = Fractal::buildSingleFile(file, dir / "out", options); });
    JsonBuild result{ok, json::parse(out), file};
    return result;
}

bool haveTools() {
    return std::system("which nasm > /dev/null 2>&1") == 0
        && std::system("which gcc > /dev/null 2>&1") == 0;
}

// The text that `range` covers in `source`, checked against line/column.
std::string coveredText(const std::string &source, const json &range) {
    size_t start = range["start"]["offset"].get<size_t>();
    size_t end = range["end"]["offset"].get<size_t>();
    return source.substr(start, end - start);
}

// Byte offset of a 1-based line and column.
size_t offsetOf(const std::string &source, size_t line, size_t column) {
    size_t offset = 0;
    for (size_t l = 1; l < line; l++) offset = source.find('\n', offset) + 1;
    return offset + column - 1;
}

} // namespace

TEST_CASE("diagnostics: JSON document shape for a failed build") {
    std::string src =
        "<define>\n"
        "fn main(): i32 {\n"
        "    return undefinedName;\n"
        "}\n"
        "<!define>\n";
    auto r = buildJson(src, "shape");
    CHECK(!r.ok);
    CHECK_EQ(r.doc["version"].get<int>(), 1);
    CHECK(r.doc["success"] == false);
    CHECK_EQ(r.doc["errorCount"].get<int>(), 1);
    CHECK_EQ(r.doc["warningCount"].get<int>(), 0);
    CHECK(r.doc["output"].is_null());
    REQUIRE(r.doc["diagnostics"].size() == 1);

    const json &d = r.doc["diagnostics"][0];
    CHECK(d["severity"] == "error");
    CHECK(d["stage"] == "analyzer");
    CHECK(d["message"] == "Undefined name 'undefinedName'");
    CHECK(fs::path(d["file"].get<std::string>()).is_absolute());
    CHECK(fs::equivalent(d["file"].get<std::string>(), r.source));
    CHECK_EQ(d["range"]["start"]["line"].get<int>(), 3);
    CHECK_EQ(d["range"]["start"]["column"].get<int>(), 12);
    CHECK_EQ(d["range"]["end"]["line"].get<int>(), 3);
    CHECK_EQ(d["range"]["end"]["column"].get<int>(), 25);  // exclusive
    CHECK(coveredText(src, d["range"]) == "undefinedName");
    CHECK(d["sourceLine"] == "    return undefinedName;");
    CHECK(d["notes"].is_array() && d["notes"].empty());
}

TEST_CASE("diagnostics: line/column agree with offsets for every error") {
    // Errors from the lexer, parser and analyzer at assorted places.
    std::vector<std::string> programs = {
        "<define>\nfn main(): i32 {\n\tlet x: i32 = \"s\";\n\treturn 0;\n}\n<!define>\n",
        "<define>\nfn main(): i32 {\n    let x = $;\n    return 0;\n}\n<!define>\n",
        "<define>\nfn main(): i32 {\n    return 1\n}\n<!define>\n",
        "<define>\nfn a(): i32 { return q; }\nfn b(): i32 { return r; }\nfn main(): i32 { return 0; }\n<!define>\n",
        "<define>\nfn main(): i32 {\n    let a: [i32, 2] = [1, 2];\n    return a[5];\n}\n<!define>\n",
    };
    int index = 0;
    for (const auto &src : programs) {
        auto r = buildJson(src, "agree" + std::to_string(index++));
        CHECK(!r.ok);
        CHECK(!r.doc["diagnostics"].empty());
        for (const auto &d : r.doc["diagnostics"]) {
            REQUIRE(!d["range"].is_null());
            for (const char *edge : {"start", "end"}) {
                const json &p = d["range"][edge];
                CHECK_EQ(offsetOf(src, p["line"].get<size_t>(), p["column"].get<size_t>()),
                         p["offset"].get<size_t>());
            }
            CHECK(d["range"]["start"]["offset"].get<size_t>()
                  <= d["range"]["end"]["offset"].get<size_t>());
        }
    }
}

TEST_CASE("diagnostics: stages name the reporting pass") {
    auto lexer = buildJson("<define>\nfn main(): i32 { return $; }\n<!define>\n", "stage_lexer");
    CHECK(lexer.doc["diagnostics"][0]["stage"] == "lexer");
    auto parser = buildJson("<define>\nfn main(): i32 { return 1 }\n<!define>\n", "stage_parser");
    CHECK(parser.doc["diagnostics"][0]["stage"] == "parser");
    auto analyzer = buildJson("<define>\nfn main(): i32 { return \"s\"; }\n<!define>\n", "stage_an");
    CHECK(analyzer.doc["diagnostics"][0]["stage"] == "analyzer");
}

TEST_CASE("diagnostics: duplicate names carry a note at the first definition") {
    std::string src =
        "<define>\n"
        "let g: i32 = 1;\n"
        "let g: i32 = 2;\n"
        "fn f(a: i32, a: i32): i32 { return a; }\n"
        "fn h(): i32 { let x = 1; let x = 2; return x; }\n"
        "fn f(): i32 { return 0; }\n"
        "fn main(): i32 { return 0; }\n"
        "<!define>\n";
    auto r = buildJson(src, "notes");
    CHECK_EQ(r.doc["errorCount"].get<int>(), 4);
    int withNotes = 0;
    for (const auto &d : r.doc["diagnostics"]) {
        REQUIRE(d["notes"].size() == 1);
        const json &note = d["notes"][0];
        CHECK(note["message"].get<std::string>().find("was first defined here") != std::string::npos);
        // The note points at the same name, earlier in the file.
        CHECK(coveredText(src, note["range"]) == coveredText(src, d["range"]));
        CHECK(note["range"]["start"]["offset"].get<size_t>()
              < d["range"]["start"]["offset"].get<size_t>());
        CHECK(!note["sourceLine"].get<std::string>().empty());
        withNotes++;
    }
    CHECK_EQ(withNotes, 4);
}

TEST_CASE("diagnostics: diagnostics are sorted by position") {
    // b's parameter shadows the global g: a warning between the two errors.
    auto r = buildJson(
        "<define>\nlet g: i32 = 1;\nfn a(): i32 { return q; }\nfn b(g: i32): i32 { return r; }\n"
        "<!define>\nreturn 0;\n",
        "sorted");
    size_t last = 0;
    for (const auto &d : r.doc["diagnostics"]) {
        size_t at = d["range"]["start"]["offset"].get<size_t>();
        CHECK(at >= last);
        last = at;
    }
    CHECK_EQ(r.doc["errorCount"].get<int>(), 2);
    CHECK_EQ(r.doc["warningCount"].get<int>(), 1);
}

TEST_CASE("diagnostics: errors without a location have null file and range") {
    Fractal::BuildOptions options;
    options.jsonDiagnostics = true;
    bool ok = true;
    std::string out = captureStdout([&] {
        ok = Fractal::buildSingleFile("/definitely/not/here.frc", scratchDir("missing"), options);
    });
    CHECK(!ok);
    json doc = json::parse(out);
    REQUIRE(doc["diagnostics"].size() == 1);
    const json &d = doc["diagnostics"][0];
    CHECK(d["stage"] == "build");
    CHECK(d["file"].is_null());
    CHECK(d["range"].is_null());
    CHECK(d["message"].get<std::string>().find("/definitely/not/here.frc") != std::string::npos);
}

TEST_CASE("diagnostics: build_config.json errors point into the config") {
    fs::path dir = scratchDir("config");
    std::string config = "{\"Name\": \"p\",\n \"SourcePath\": src}";
    Fractal::writeFile(config, dir / "build_config.json");
    Fractal::BuildOptions options;
    options.jsonDiagnostics = true;
    std::string out = captureStdout([&] { Fractal::buildProject(dir, options); });
    json doc = json::parse(out);
    REQUIRE(doc["diagnostics"].size() == 1);
    const json &d = doc["diagnostics"][0];
    CHECK(d["stage"] == "build");
    CHECK(fs::path(d["file"].get<std::string>()).filename() == "build_config.json");
    CHECK_EQ(d["range"]["start"]["line"].get<int>(), 2);
    CHECK(d["sourceLine"] == " \"SourcePath\": src}");

    // An unknown architecture underlines its value and lists the valid ones.
    config = "{\"Name\": \"p\", \"SourcePath\": \"src\", \"BuildPath\": \"b\", \"Architecture\": \"arm\"}";
    Fractal::writeFile(config, dir / "build_config.json");
    out = captureStdout([&] { Fractal::buildProject(dir, options); });
    doc = json::parse(out);
    const json &a = doc["diagnostics"][0];
    CHECK(coveredText(config, a["range"]) == "\"arm\"");
    CHECK(a["detail"].get<std::string>().find("x86_64-intel-mac") != std::string::npos);
}

TEST_CASE("diagnostics: successful build reports output and keeps stdout pure JSON") {
    if (!haveTools()) {
        std::cerr << "    (skipped: nasm/gcc not found)\n";
        return;
    }
    // verbose dumps tokens, AST, IR and asm; in JSON mode they go to stderr.
    auto r = buildJson("<define>\nfn main(): i32 { return 3; }\n<!define>\n", "success", true);
    CHECK(r.ok);
    CHECK(r.doc["success"] == true);
    CHECK_EQ(r.doc["errorCount"].get<int>(), 0);
    REQUIRE(r.doc["output"].is_string());
    CHECK(fs::exists(r.doc["output"].get<std::string>()));
    CHECK(r.doc["diagnostics"].empty());
}
