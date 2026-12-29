// test_lines.cpp
// Source line markers: every IR instruction records the line of the
// statement it came from, and the IR listing and the assembly show
// `; line N` wherever the line changes (for tools like Fractal Editor's
// Compiler Explorer).

#include "test_framework.h"

#include "Analysis/SemanticAnalyzer.h"
#include "CodeEmission/IntelCodeEmission.h"
#include "CodeGeneration/CodeGenerator.h"
#include "Error/Error.h"
#include "IR/IR.h"
#include "Lexer/Lexer.h"
#include "Parser/CombineFiles.h"
#include "Parser/Parser.h"
#include "Utilities.h"

#include <algorithm>
#include <filesystem>
#include <sstream>
#include <vector>

namespace {

// Line 1 is <define>, so the function starts on line 2.
const char* SOURCE =
    "<define>\n"                       // 1
    "fn sum(n: i32): i32 {\n"          // 2
    "    let total: i32 = 0;\n"        // 3
    "    let i: i32 = 0;\n"            // 4
    "    while i < n => {\n"           // 5
    "        total = total + i;\n"     // 6
    "        i = i + 1;\n"             // 7
    "    }\n"                          // 8
    "    return total;\n"              // 9
    "}\n"                              // 10
    "fn main(): i32 {\n"               // 11
    "    if sum(4) != 6 =>\n"          // 12
    "        return 1;\n"              // 13
    "    return 0;\n"                  // 14
    "}\n"                              // 15
    "<!define>\n";

struct Compiled {
    std::string ir;
    std::string assembly;
    Fractal::IR::Program program;
};

Compiled compile(const std::string& source) {
    auto path = std::filesystem::temp_directory_path() / "fractal_lines_test.frc";
    Fractal::writeFile(source, path);
    Fractal::ErrorHandler eh;
    Fractal::Lexer lexer(&eh);
    Fractal::Parser parser(&eh);
    Fractal::SemanticAnalyzer analyzer(&eh);
    Compiled out;
    if (lexer.analyze(path) && parser.parse(lexer.getTokenList()) && analyzer.analyze(&parser.program())) {
        Fractal::CodeGenerator generator(&eh);
    generator.setOptimize(false); // the listing as the IRBuilder made it
        generator.generate(parser.program(), Fractal::Platform::Mac);
        out.program = generator.ir();
        out.ir = Fractal::IR::toString(out.program);
        Fractal::IntelCodeEmission emitter{};
        out.assembly = emitter.emit(&generator.instructions(), generator.genObjects(), Fractal::Platform::Mac);
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
    return out;
}

// The `; line N` numbers in `text`, in order.
std::vector<int> markers(const std::string& text) {
    std::vector<int> lines;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        size_t at = line.find("; line ");
        if (at != std::string::npos) lines.push_back(std::stoi(line.substr(at + 7)));
    }
    return lines;
}

const Fractal::IR::Function* find(const Fractal::IR::Program& p, const std::string& name) {
    for (const auto& f : p.functions)
        if (f.name == name) return &f;
    return nullptr;
}

} // namespace

TEST_CASE("lines: IR instructions carry their statement's line") {
    Compiled c = compile(SOURCE);
    const auto* sum = find(c.program, "sum");
    REQUIRE(sum != nullptr);
    CHECK_EQ(sum->line, 2u);
    for (const auto& in : sum->body) {
        CHECK(in.line >= 3);
        CHECK(in.line <= 9);
    }
    // The loop's closing jump belongs to the `while`, not its last statement.
    bool sawJumpBack = false;
    for (const auto& in : sum->body)
        if (in.op == Fractal::IR::Op::Jump) {
            CHECK_EQ(in.line, 5u);
            sawJumpBack = true;
        }
    CHECK(sawJumpBack);
}

TEST_CASE("lines: the IR listing marks each change of line") {
    Compiled c = compile(SOURCE);
    // sum: 3, 4, 5 (condition), 6, 7, 5 (jump back), 9;
    // main: 12 (condition), 13, 12 (the if's end label), 14.
    const std::vector<int> expected{3, 4, 5, 6, 7, 5, 9, 12, 13, 12, 14};
    CHECK(markers(c.ir) == expected);
}

TEST_CASE("lines: the assembly marks each function and each change of line") {
    Compiled c = compile(SOURCE);
    // Each function's own line comes right after its label (the prologue).
    CHECK(c.assembly.find("_sum:\n    ; line 2 fractal_lines_test.frc\n") != std::string::npos);
    CHECK(c.assembly.find("_main:\n    ; line 11 fractal_lines_test.frc\n") != std::string::npos);
    const std::vector<int> expected{2, 3, 4, 5, 6, 7, 5, 9, 11, 12, 13, 12, 14};
    CHECK(markers(c.assembly) == expected);
}

TEST_CASE("lines: generated code (the bounds-check handler) has no markers") {
    Compiled c = compile("<define>\nfn main(): i32 {\n    let a = [1, 2];\n    let i: i32 = 2;\n    return a[i];\n}\n<!define>\n");
    size_t handler = c.assembly.find("__fractal_bounds_error:");
    REQUIRE(handler != std::string::npos);
    size_t next = c.assembly.find("global", handler);
    std::string body = c.assembly.substr(handler, next == std::string::npos ? std::string::npos : next - handler);
    CHECK(body.find("; line") == std::string::npos);
}

namespace {

// (line, file) of every `; line N file` marker in `text`, in order.
std::vector<std::pair<int, std::string>> markersWithFiles(const std::string& text) {
    std::vector<std::pair<int, std::string>> found;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        size_t at = line.find("; line ");
        if (at == std::string::npos) continue;
        std::istringstream marker(line.substr(at + 7));
        int number = 0;
        std::string file;
        marker >> number;
        std::getline(marker >> std::ws, file);
        found.emplace_back(number, file);
    }
    return found;
}

} // namespace

TEST_CASE("lines: markers name the file (single file: its name)") {
    Compiled c = compile(SOURCE);
    for (const auto& text : {c.ir, c.assembly}) {
        auto found = markersWithFiles(text);
        CHECK(!found.empty());
        for (const auto& [line, file] : found) CHECK(file == "fractal_lines_test.frc");
    }
}

TEST_CASE("lines: markers name each file relative to the source folder") {
    namespace fs = std::filesystem;
    fs::path src = fs::temp_directory_path() / "fractal_lines_project" / "src";
    std::error_code ec;
    fs::remove_all(src.parent_path(), ec);
    fs::create_directories(src / "lib");
    Fractal::writeFile("let x: i32 = square(3);\n"          // 1
                       "return triple(x);\n",               // 2
                       src / "app.frc");
    Fractal::writeFile("expects(n: i32): i32;\n"            // 1
                       "return n * n;\n",                   // 2
                       src / "square.frc");
    Fractal::writeFile("<define>\n"                         // 1
                       "fn triple(v: i32): i32 {\n"         // 2
                       "    return 3 * v;\n"                // 3
                       "}\n<!define>\n",
                       src / "lib" / "math.frc");

    Fractal::ErrorHandler eh;
    std::vector<Fractal::ProgramFile> files;
    for (const fs::path& path : {src / "app.frc", src / "square.frc", src / "lib" / "math.frc"}) {
        Fractal::Lexer lexer(&eh);
        Fractal::Parser parser(&eh);
        REQUIRE(lexer.analyze(path));
        REQUIRE(parser.parse(lexer.getTokenList()));
        files.push_back(std::move(parser.program()));
        files.back().sourcePath = path;
    }
    Fractal::ProgramFile program;
    REQUIRE(Fractal::combineFiles(files, 0, program, &eh));
    Fractal::SemanticAnalyzer analyzer(&eh);
    REQUIRE(analyzer.analyze(&program));
    Fractal::CodeGenerator generator(&eh);
    generator.setOptimize(false); // the listing as the IRBuilder made it
    generator.setSourceRoot(src);
    generator.generate(program, Fractal::Platform::Mac);
    Fractal::IntelCodeEmission emitter{};
    std::string assembly = emitter.emit(&generator.instructions(), generator.genObjects(),
                                        Fractal::Platform::Mac);

    // The function labels' markers: each function's file and first line.
    CHECK(assembly.find("_triple:\n    ; line 2 lib/math.frc\n") != std::string::npos);
    CHECK(assembly.find("_square:\n    ; line 1 square.frc\n") != std::string::npos);
    CHECK(assembly.find("_main:\n    ; line 1 app.frc\n") != std::string::npos);

    // Every marker in the IR names the file of its function.
    std::string ir = Fractal::IR::toString(generator.ir());
    const std::vector<std::pair<int, std::string>> expected{
        {3, "lib/math.frc"}, {2, "square.frc"}, {2, "app.frc"}};
    std::vector<std::pair<int, std::string>> found = markersWithFiles(ir);
    for (const auto& marker : expected)
        CHECK(std::find(found.begin(), found.end(), marker) != found.end());
    for (const auto& [line, file] : found)
        CHECK(file == "lib/math.frc" || file == "square.frc" || file == "app.frc");
    fs::remove_all(src.parent_path(), ec);
}

TEST_CASE("lines: a method is marked with the line it is defined on") {
    Compiled c = compile("<define>\n"                                   // 1
                         "class P {\n"                                  // 2
                         "    public x: i32;\n"                         // 3
                         "    public get(): i32 {\n"                    // 4
                         "        return this->x;\n"                    // 5
                         "    }\n"                                      // 6
                         "}\n"                                          // 7
                         "<!define>\n");
    const auto* get = find(c.program, "P.get");
    REQUIRE(get != nullptr);
    CHECK_EQ(get->line, 4u);
    CHECK(c.assembly.find("_P.get:\n    ; line 4 fractal_lines_test.frc\n") != std::string::npos);
}
