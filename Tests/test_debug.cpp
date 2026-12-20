// test_debug.cpp
// Debug builds (`-g`): `%line` directives naming the absolute source file
// (nasm -g turns them into a DWARF line table), every variable in memory,
// and <name>.debug.json saying where each one lives.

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

const char *SOURCE =
    "<define>\n"                                  // 1
    "class P { public x: i32; public y: i64; }\n" // 2
    "fn sum(n: i32, ps: [P], p: P): i64 {\n"      // 3
    "    let total: i64 = 0;\n"                   // 4
    "    let arr: [i32, 3] = [1, 2, 3];\n"        // 5
    "    total += n + arr[1] + p.x;\n"            // 6
    "    return total + ps.size;\n"               // 7
    "}\n"                                         // 8
    "let counter: i32 = 0;\n"                     // 9
    "<!define>\n"                                 // 10
    "let q = P { x: 4 };\n"                       // 11
    "let qs: [P, 2];\n"                           // 12
    "return i32(sum(3, qs, q));\n";               // 13

struct Built {
    bool ok;
    fs::path dir;
    std::string assembly;
    json map;
};

Built build(bool debug) {
    fs::path dir = fs::temp_directory_path() / (debug ? "fractal_debug_g" : "fractal_debug_plain");
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    Fractal::writeFile(SOURCE, dir / "prog.frc");
    Fractal::BuildOptions options;
    options.jsonDiagnostics = true;
    options.debugInfo = debug;
    std::ostringstream captured;
    std::streambuf *saved = std::cout.rdbuf(captured.rdbuf());
    bool ok = Fractal::buildSingleFile(dir / "prog.frc", dir / "out", options);
    std::cout.rdbuf(saved);
    Built b{ok, dir, "", nullptr};
    if (fs::exists(dir / "out" / "prog.asm")) b.assembly = Fractal::readFile(dir / "out" / "prog.asm");
    if (fs::exists(dir / "out" / "prog.debug.json")) b.map = json::parse(Fractal::readFile(dir / "out" / "prog.debug.json"));
    return b;
}

const json *function(const json &map, const std::string &name) {
    for (const auto &f : map["functions"])
        if (f["name"] == name) return &f;
    return nullptr;
}

const json *variable(const json &f, const std::string &name) {
    for (const auto &v : f["variables"])
        if (v["name"] == name) return &v;
    return nullptr;
}

bool onPath(const std::string &tool) {
#if defined(_WIN32) || defined(_WIN64)
    return std::system(("where " + tool + " > nul 2>&1").c_str()) == 0;
#else
    return std::system(("which " + tool + " > /dev/null 2>&1").c_str()) == 0;
#endif
}

bool toolsAvailable() {
    return onPath("nasm") && onPath("gcc");
}

} // namespace

TEST_CASE("debug: -g writes a DWARF line table with the absolute source path") {
    if (!toolsAvailable()) return;
    Built b = build(true);
    REQUIRE(b.ok);
    std::string dir = fs::absolute(b.dir).lexically_normal().string();
    CHECK(b.assembly.find("; line 6 prog.frc") != std::string::npos); // the markers stay
#if defined(__APPLE__)
    // The compiler's own DWARF (NASM's Mach-O line tables are broken):
    // rows are .text offsets, files are in their real folder.
    CHECK(b.assembly.find("__fractal_line_1 equ $ - $$") != std::string::npos);
    CHECK(b.assembly.find("section __DWARF,__debug_line debug") != std::string::npos);
    CHECK(b.assembly.find("section __DWARF,__debug_info debug") != std::string::npos);
    CHECK(b.assembly.find("%line") == std::string::npos);
    CHECK(b.assembly.find("db `" + dir) != std::string::npos || b.assembly.find("\"" + dir) != std::string::npos);
    // The line table has a terminated sequence per function, and line 6 in prog.frc.
    if (std::system("which dwarfdump > /dev/null 2>&1") == 0) {
        std::string dump = (b.dir / "lines.txt").string();
        std::system(("dwarfdump --debug-line \"" + (b.dir / "out" / "prog.o").string() + "\" > \"" + dump
                     + "\" 2>&1").c_str());
        std::string lines = Fractal::readFile(dump);
        CHECK(lines.find("not terminated") == std::string::npos);
        CHECK(lines.find("end_sequence") != std::string::npos);
        CHECK(lines.find("name: \"prog.frc\"") != std::string::npos);
        CHECK(lines.find("dir_index: 1") != std::string::npos);
    }
#elif defined(_WIN32) || defined(_WIN64)
    // NASM's win64 output has only CodeView: the DWARF is GNU assembler
    // source (prog.debug.s) naming exported row labels, linked by gcc; and
    // .pdata / .xdata, without which debuggers can't unwind our frames.
    CHECK(b.assembly.find("%line") == std::string::npos);
    CHECK(b.assembly.find("global ..@fractal_line_1\n..@fractal_line_1:") != std::string::npos);
    CHECK(b.assembly.find("section .pdata") != std::string::npos);
    CHECK(b.assembly.find("dd sum wrt ..imagebase") != std::string::npos);
    std::string dwarf = Fractal::readFile(b.dir / "out" / "prog.debug.s");
    CHECK(dwarf.find(".section .debug_line") != std::string::npos);
    CHECK(dwarf.find(".secrel32 .Lfractal_abbrev") != std::string::npos);
    CHECK(dwarf.find(".asciz \"prog.frc\"") != std::string::npos);
    CHECK(dwarf.find(".asciz \"sum\"") != std::string::npos); // a subprogram
    // gdb (MinGW's) finds line 6 of prog.frc in the executable.
    if (onPath("gdb")) {
        std::string dump = (b.dir / "lines.txt").string();
        std::system(("gdb -q -batch -ex \"info line prog.frc:6\" \"" + (b.dir / "out" / "prog.exe").string()
                     + "\" > \"" + dump + "\" 2>&1").c_str());
        std::string lines = Fractal::readFile(dump);
        CHECK(lines.find("Line 6 of \"") != std::string::npos);
        CHECK(lines.find("starts at address") != std::string::npos);
    }
#else
    std::string path = fs::absolute(b.dir / "prog.frc").lexically_normal().string();
    CHECK(b.assembly.find("%line 6+0 " + path + "\n") != std::string::npos);
#endif
    Built plain = build(false);
    REQUIRE(plain.ok);
    CHECK(plain.assembly.find("%line") == std::string::npos);
    CHECK(plain.assembly.find("__DWARF") == std::string::npos);
    CHECK(plain.assembly.find("..@fractal_line") == std::string::npos);
    CHECK(plain.assembly.find(".pdata") == std::string::npos);
    CHECK(!fs::exists(plain.dir / "out" / "prog.debug.s"));
    CHECK(!fs::exists(plain.dir / "out" / "prog.debug.json"));
}

TEST_CASE("debug: the variable map says where each variable lives") {
    if (!toolsAvailable()) return;
    Built b = build(true);
    REQUIRE(b.ok);
    REQUIRE(b.map["version"] == 1);
    const json *sum = function(b.map, "sum");
    REQUIRE(sum != nullptr);
    CHECK((*sum)["line"] == 3);
    CHECK(fs::path((*sum)["file"].get<std::string>()).filename() == "prog.frc");
#if defined(__APPLE__)
    CHECK((*sum)["symbol"] == "_sum");
#endif
    const json *n = variable(*sum, "n");
    REQUIRE(n != nullptr);
    CHECK((*n)["type"] == "i32");
    CHECK((*n)["size"] == 4);
    CHECK((*n)["offset"].get<int64_t>() < 0); // below rbp
    const json *total = variable(*sum, "total");
    REQUIRE(total != nullptr);
    CHECK((*total)["line"] == 4);
    CHECK((*total)["type"] == "i64");
    const json *arr = variable(*sum, "arr");
    REQUIRE(arr != nullptr);
    CHECK((*arr)["type"] == "[i32, 3]");
    CHECK((*arr)["size"] == 12);
    // Object and array parameters: the slot holds the address.
    const json *p = variable(*sum, "p");
    REQUIRE(p != nullptr);
    CHECK((*p)["indirect"] == true);
    CHECK((*p)["type"] == "P");
    const json *ps = variable(*sum, "ps");
    REQUIRE(ps != nullptr);
    CHECK((*ps)["indirect"] == true);
    REQUIRE(variable(*sum, "ps.size") != nullptr);

    const json *main = function(b.map, "main");
    REQUIRE(main != nullptr);
    const json *q = variable(*main, "q");
    REQUIRE(q != nullptr);
    CHECK((*q)["type"] == "P");
    CHECK((*q)["size"] == 16);
    bool hasCounter = false;
    for (const auto &g : b.map["globals"]) hasCounter |= g["name"] == "counter" && g["type"] == "i32";
    CHECK(hasCounter);
}

TEST_CASE("debug: a -g program runs like the normal build") {
    if (!toolsAvailable()) return;
    Built b = build(true);
    REQUIRE(b.ok);
    int raw = std::system(("\"" + (b.dir / "out" / "prog").string() + "\"").c_str());
#if defined(_WIN32) || defined(_WIN64)
    CHECK_EQ(raw, 11);
#else
    CHECK_EQ((raw >> 8) & 0xff, 11); // n 3 + arr[1] 2 + p.x 4 + ps.size 2
#endif
}
