// test_files.cpp
// Programs made of several files: each test writes a project (build_config
// plus sources), builds it with buildProject and JSON diagnostics, and runs
// the result or inspects the reported errors.

#include "test_framework.h"

#include "Sequence/Sequence.h"
#include "Utilities.h"
#include "json.hpp"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <sstream>

namespace {

namespace fs = std::filesystem;
using nlohmann::json;

struct ProjectBuild {
    bool ok;
    json doc;
    fs::path dir;
    int exitCode{ -2 };  // -2: not run
};

bool toolsAvailable() {
    static const bool available = tf::toolOnPath("nasm") && tf::toolOnPath("gcc");
    return available;
}

// Writes a project named "app" whose sources are `files` (paths relative to
// src/; "app.frc" is the main file), builds it, and runs it if it built.
ProjectBuild buildProject(const std::string &name, const std::map<std::string, std::string> &files,
                          bool checkOnly = false) {
    fs::path dir = fs::temp_directory_path() / ("fractal_files_" + name);
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "src");
    Fractal::writeFile(
        R"({"Name": "app", "SourcePath": "src", "BuildPath": "build", "Architecture": ")"
            + Fractal::defaultArchitecture() + "\"}",
        dir / "build_config.json");
    for (const auto &[path, source] : files) {
        fs::create_directories((dir / "src" / path).parent_path());
        Fractal::writeFile(source, dir / "src" / path);
    }

    Fractal::BuildOptions options;
    options.jsonDiagnostics = true;
    options.checkOnly = checkOnly;
    std::ostringstream captured;
    std::streambuf *saved = std::cout.rdbuf(captured.rdbuf());
    bool ok = Fractal::buildProject(dir, options);
    std::cout.rdbuf(saved);

    ProjectBuild result{ ok, json::parse(captured.str()), dir };
    if (ok && !checkOnly) {
        int raw = tf::shell("\"" + result.doc["output"].get<std::string>() + "\"");
#if defined(_WIN32) || defined(_WIN64)
        result.exitCode = raw;
#else
        result.exitCode = (raw & 0x7f) != 0 ? -1 : (raw >> 8) & 0xff;
#endif
    } else {
        for (const auto &d : result.doc["diagnostics"])
            std::cerr << "    " << d["message"].get<std::string>() << "\n";
    }
    return result;
}

// The first diagnostic whose message contains `text`, or null.
const json *findDiagnostic(const json &doc, const std::string &text) {
    for (const auto &d : doc["diagnostics"])
        if (d["message"].get<std::string>().find(text) != std::string::npos) return &d;
    return nullptr;
}

std::string fileOf(const json &diagnostic) {
    return fs::path(diagnostic["file"].get<std::string>()).filename().string();
}

} // namespace

// -- Running programs -------------------------------------------------------

TEST_CASE("files: the main file's top-level code is main") {
    if (!toolsAvailable()) return;
    auto r = buildProject("main_code", {{"app.frc", "let x: i32 = 40;\nreturn x + 2;\n"}});
    CHECK(r.ok);
    CHECK_EQ(r.exitCode, 42);
}

TEST_CASE("files: falling off the end or `return;` exits with 0") {
    if (!toolsAvailable()) return;
    auto end = buildProject("main_end", {{"app.frc", "let x: i32 = 1;\nx = x + 1;\n"}});
    CHECK_EQ(end.exitCode, 0);
    auto bare = buildProject("main_bare",
                             {{"app.frc", "let x: i32 = 1;\nif x == 1 => return;\nreturn 5;\n"}});
    CHECK_EQ(bare.exitCode, 0);
}

TEST_CASE("files: a file's code is a function named after the file") {
    if (!toolsAvailable()) return;
    auto r = buildProject("file_function", {
        {"app.frc", "return square(7) - 9;\n"},
        {"square.frc", "expects(x: i32): i32;\nreturn x * x;\n"},
    });
    CHECK(r.ok);
    CHECK_EQ(r.exitCode, 40);
}

TEST_CASE("files: definitions are shared between all files without imports") {
    if (!toolsAvailable()) return;
    auto r = buildProject("shared", {
        {"app.frc",
         "let a: [i32, 4] = [1, 2, 3, 4];\n"
         "let total: i64 = sum(a);\n"          // file function with an array parameter
         "bump(&total);\n"                     // file function without a return value
         "return triple(total) + OFFSET;\n"},  // fn and const from another file
        {"sum.frc",
         "expects(values: [i32]): i64;\n"
         "let s: i64 = 0;\nlet i: i64 = 0;\n"
         "while i < values.size => { s = s + values[i]; i = i + 1; }\n"
         "return s;\n"},
        {"bump.frc", "expects(p: (i64));\nif @p > 100 => return;\n@p = @p + 1;\n"},
        {"lib/math.frc",  // a definitions-only file in a subfolder
         "<define>\nconst OFFSET: i64 = 2;\nfn triple(x: i64): i64 { return 3 * x; }\n<!define>\n"},
    });
    CHECK(r.ok);
    CHECK_EQ(r.exitCode, 35);  // 3 * (10 + 1) + 2
}

TEST_CASE("files: file functions call each other and are called before definition order") {
    if (!toolsAvailable()) return;
    auto r = buildProject("chain", {
        {"app.frc", "return outer(3);\n"},
        {"outer.frc", "expects(n: i32): i32;\nreturn inner(n) + 1;\n"},
        {"inner.frc", "expects(n: i32): i32;\nif n == 0 => return 0;\nreturn outer(n - 1) * 2;\n"},
    });
    CHECK(r.ok);
    CHECK_EQ(r.exitCode, 15);  // outer(0)=1, outer(1)=3, outer(2)=7, outer(3)=15
}

TEST_CASE("files: <external> declares C functions for every file") {
    if (!toolsAvailable()) return;
    auto r = buildProject("external_header", {
        {"app.frc", "return distance(-5, 4);\n"},
        {"distance.frc", "expects(a: i32, b: i32): i32;\nreturn abs(a - b);\n"},
        {"c.frc", "<external>\nfn abs(x: i32): i32;\n<!external>\n"},
    });
    CHECK(r.ok);
    CHECK_EQ(r.exitCode, 9);
}

TEST_CASE("files: an old-style fn main still works") {
    if (!toolsAvailable()) return;
    auto r = buildProject("old_main", {
        {"app.frc", "<define>\nfn main(): i32 { return helper(); }\n<!define>\n"},
        {"helper.frc", "expects(): i32;\nreturn 6;\n"},
    });
    CHECK(r.ok);
    CHECK_EQ(r.exitCode, 6);
}

// -- Errors -------------------------------------------------------------------

TEST_CASE("files: errors in several files are all reported, each in its file") {
    auto r = buildProject("errors_two_files", {
        {"app.frc", "return 0\n"},              // parser error
        {"broken.frc", "let x = 1 $ 2;\n"},     // lexer error
    });
    CHECK(!r.ok);
    const json *parser = findDiagnostic(r.doc, "Expected ';'");
    const json *lexer = nullptr;
    for (const auto &d : r.doc["diagnostics"])
        if (d["stage"] == "lexer") lexer = &d;
    REQUIRE(parser != nullptr);
    REQUIRE(lexer != nullptr);
    CHECK(fileOf(*parser) == "app.frc");
    CHECK(fileOf(*lexer) == "broken.frc");
}

TEST_CASE("files: wrong arguments to a file function") {
    auto r = buildProject("errors_args", {
        {"app.frc", "return square(\"x\");\n"},
        {"square.frc", "expects(x: i32): i32;\nreturn x * x;\n"},
    });
    CHECK(!r.ok);
    CHECK(findDiagnostic(r.doc, "Argument 1 of 'square'") != nullptr);
}

TEST_CASE("files: a file with a return type must return on every path") {
    auto r = buildProject("errors_paths", {
        {"app.frc", "return f(1);\n"},
        {"f.frc", "expects(x: i32): i32;\nif x > 0 => return 1;\n"},
    });
    CHECK(!r.ok);
    const json *d = findDiagnostic(r.doc, "The code of 'f.frc' does not return a value");
    REQUIRE(d != nullptr);
    CHECK(fileOf(*d) == "f.frc");
    CHECK_EQ((*d)["range"]["start"]["line"].get<int>(), 1);  // at its expects
}

TEST_CASE("files: a file without a return type cannot return a value") {
    auto r = buildProject("errors_no_type", {
        {"app.frc", "g();\n"},
        {"g.frc", "return 3;\n"},
    });
    CHECK(!r.ok);
    CHECK(findDiagnostic(r.doc, "The code of 'g.frc' has no return type") != nullptr);
}

TEST_CASE("files: a file name that is not an identifier cannot be called") {
    auto r = buildProject("errors_name", {
        {"app.frc", "return 0;\n"},
        {"my-file.frc", "let x = 1;\n"},
    });
    CHECK(!r.ok);
    const json *d = findDiagnostic(r.doc, "'my-file' is not a valid function name");
    REQUIRE(d != nullptr);
    CHECK(fileOf(*d) == "my-file.frc");
}

TEST_CASE("files: two files with the same name in different folders") {
    auto r = buildProject("errors_same_name", {
        {"app.frc", "return 0;\n"},
        {"a/util.frc", "let x = 1;\n"},
        {"b/util.frc", "let y = 2;\n"},
    });
    CHECK(!r.ok);
    const json *d = findDiagnostic(r.doc, "Function 'util' is already defined");
    REQUIRE(d != nullptr);
    REQUIRE((*d)["notes"].size() == 1);
    CHECK((*d)["notes"][0]["file"] != (*d)["file"]);
}

TEST_CASE("files: a name defined in two files points at both") {
    auto r = buildProject("errors_duplicate", {
        {"app.frc", "<define>\nfn helper(): i32 { return 1; }\n<!define>\nreturn helper();\n"},
        {"other.frc", "<define>\nfn helper(): i32 { return 2; }\n<!define>\n"},
    });
    CHECK(!r.ok);
    const json *d = findDiagnostic(r.doc, "Function 'helper' is already defined");
    REQUIRE(d != nullptr);
    CHECK(fileOf(*d) == "other.frc");
    CHECK(fileOf((*d)["notes"][0]) == "app.frc");
}

TEST_CASE("files: a class defined in two files points at both") {
    auto r = buildProject("errors_duplicate_class", {
        {"app.frc", "<define>\nclass Point { public x: i32; }\n<!define>\nreturn 0;\n"},
        {"shapes.frc", "<define>\nclass Point { public y: i32; }\n<!define>\n"},
    });
    CHECK(!r.ok);
    const json *d = findDiagnostic(r.doc, "Class 'Point' is already defined");
    REQUIRE(d != nullptr);
    CHECK(fileOf(*d) == "shapes.frc");
    REQUIRE((*d)["notes"].size() == 1);
    CHECK(fileOf((*d)["notes"][0]) == "app.frc");
}

TEST_CASE("files: a file named like a class clashes with it") {
    auto r = buildProject("errors_file_class", {
        {"app.frc", "<define>\nclass shape { public x: i32; }\n<!define>\nreturn 0;\n"},
        {"shape.frc", "let y = 2;\n"},
    });
    CHECK(!r.ok);
    const json *d = findDiagnostic(r.doc, "Function 'shape' has the same name as a class");
    REQUIRE(d != nullptr);
    CHECK(fileOf((*d)["notes"][0]) == "app.frc");
}

TEST_CASE("files: a class defined in one file is used in another") {
    auto r = buildProject("class_across_files", {
        {"app.frc", "let v: Vec;\nv.x = 3;\nv.y = 4;\nreturn norm2(&v);\n"},
        {"vec.frc", "<define>\nclass Vec { public x: i32; public y: i32; }\n<!define>\n"},
        {"norm2.frc", "expects(v: (Vec)): i32;\nreturn v->x * v->x + v->y * v->y;\n"},
    });
    REQUIRE(r.ok);
    CHECK_EQ(r.exitCode, 25);
}

TEST_CASE("files: a method defined in one file is called from another") {
    auto r = buildProject("method_across_files", {
        {"app.frc", "let v: Vec;\nv.x = 3;\nv.y = 4;\nreturn v.norm2() + scaled(&v);\n"},
        {"vec.frc", "<define>\nclass Vec {\n    public x: i32;\n    public y: i32;\n"
                    "    public norm2(): i32 { return this->x * this->x + this->y * this->y; }\n}\n<!define>\n"},
        {"scaled.frc", "expects(v: (Vec)): i32;\nreturn 2 * v->norm2();\n"},
    });
    REQUIRE(r.ok);
    CHECK_EQ(r.exitCode, 75);
}

TEST_CASE("files: a file's code can take and return objects by value") {
    auto r = buildProject("objects_across_files", {
        {"app.frc", "let v: Vec;\nlet w = double(v);\nreturn w.x + w.y + v.x;\n"},
        {"vec.frc", "<define>\nclass Vec {\n    public x: i32 = 2;\n    public y: i32 = 10;\n}\n<!define>\n"},
        {"double.frc", "expects(v: Vec): Vec;\nv.x = v.x * 2;\nv.y = v.y * 2;\nreturn v;\n"},
    });
    REQUIRE(r.ok);
    CHECK_EQ(r.exitCode, 26); // 4 + 20 + 2: the caller's v is unchanged
}

TEST_CASE("files: a generic defined in one file is used in another") {
    auto r = buildProject("generic_across_files", {
        {"app.frc", "let b: Box<i64>;\nb.value = 20;\nreturn twice(b.value) + largest(1, 2);\n"},
        {"box.frc", "<define>\nclass Box<T> { public value: T; }\nfn largest<T>(a: T, b: T): T { if a > b => return a; return b; }\n<!define>\n"},
        {"twice.frc", "expects(n: i64): i64;\nlet b = Box::<i64> { value: n };\nreturn b.value * 2;\n"},
    });
    REQUIRE(r.ok);
    CHECK_EQ(r.exitCode, 42);
}

TEST_CASE("files: a program without code to run") {
    auto r = buildProject("errors_no_main", {
        {"app.frc", "<define>\nfn f(): i32 { return 1; }\n<!define>\n"},
    });
    CHECK(!r.ok);
    const json *d = findDiagnostic(r.doc, "The program has no code to run");
    REQUIRE(d != nullptr);
    CHECK(fileOf(*d) == "app.frc");
}

TEST_CASE("files: the main file must exist") {
    auto r = buildProject("errors_no_main_file", {{"other.frc", "return 0;\n"}});
    CHECK(!r.ok);
    CHECK(findDiagnostic(r.doc, "app.frc does not exist") != nullptr);
}

TEST_CASE("files: --check reports errors without writing or linking anything") {
    auto ok = buildProject("check_only_ok", {
        {"app.frc", "return square(7) - 49;\n"},
        {"square.frc", "expects(x: i32): i32;\nreturn x * x;\n"},
    }, true);
    CHECK(ok.ok);
    CHECK(ok.doc["output"].is_null());
    CHECK(!fs::exists(ok.dir / "build"));

    auto bad = buildProject("check_only_errors", {
        {"app.frc", "return square(7);\n"},
        {"square.frc", "expects(x: i32): i32;\nreturn y;\n"},
    }, true);
    CHECK(!bad.ok);
    const json *d = findDiagnostic(bad.doc, "Undefined name 'y'");
    REQUIRE(d != nullptr);
    CHECK(fileOf(*d) == "square.frc");
    CHECK(!fs::exists(bad.dir / "build"));
}

// -- @internal --------------------------------------------------------------

TEST_CASE("files: @internal definitions can only be used in their own file") {
    const std::string shapes =
        "<define>\n"
        "@internal const SECRET: i32 = 5;\n"
        "@internal fn helper(): i32 { return SECRET + 1; }\n"
        "@internal class Hidden { public x: i32 = 2; }\n"
        "@internal enum Mode { A, B }\n"
        "@internal class Pair<T> { public a: T; }\n"
        "@internal fn pick<T>(a: T): T { return a; }\n"
        "class Box<T> { public value: T; public twice(): T { return pick(value) + value; } }\n"
        "fn open(): i32 { let h: Hidden; let p: Pair<i32>; p.a = 1; let b: Box<Hidden>;\n"
        "    if Mode.B == Mode.A => return 0; return helper() + h.x + p.a; }\n"
        "fn make(): (Hidden) { return &null; }\n"
        "<!define>\n";
    // Using what the file shares is fine, also when that uses internal ones
    // (a generic class's code belongs to the file it's written in).
    const std::string fine = "let b: Box<i32>;\nb.value = 3;\nlet p = make();\nreturn open() + b.twice();\n";
    if (toolsAvailable()) {
        auto ok = buildProject("internal_ok", {{"app.frc", fine}, {"shapes.frc", shapes}});
        CHECK(ok.ok);
        CHECK_EQ(ok.exitCode, 15);
    }
    // A local or a member with the same name isn't the other file's.
    CHECK(buildProject("internal_local", {{"app.frc", "<define>\nclass K { public helper(): i32 { return 1; } public f(): i32 { return helper(); } }\n<!define>\nlet SECRET = 4;\nlet k: K;\nreturn SECRET + k.f();\n"}, {"shapes.frc", shapes}}, true).ok);

    const std::pair<std::string, std::string> uses[] = {
        {"let x = helper();\n", "helper"},
        {"let x = SECRET;\n", "SECRET"},
        {"let x: Hidden;\n", "Hidden"},
        {"let x: (Hidden) = &null;\n", "Hidden"},
        {"let x = Hidden { x: 1 };\n", "Hidden"},
        {"let x = Hidden();\n", "Hidden"},
        {"let x = Mode.A;\n", "Mode"},
        {"let x = Mode(1);\n", "Mode"},
        {"let x: Pair<i32>;\n", "Pair"},
        {"let x = Pair::<i32> { a: 1 };\n", "Pair"},
        {"let x = pick(3);\n", "pick"},
        {"let x: Box<Hidden>;\n", "Hidden"},
        {"<define>\nclass Kid inherits Hidden { }\n<!define>\nlet x = 1;\n", "Hidden"},
    };
    for (const auto &[code, name] : uses) {
        auto r = buildProject("internal_use", {{"app.frc", code}, {"shapes.frc", shapes}}, true);
        CHECK(!r.ok);
        const json *d = findDiagnostic(r.doc, "'" + name + "' is internal to 'shapes.frc'");
        if (!d) std::cerr << "    not reported: " << code;
        REQUIRE(d != nullptr);
        CHECK_EQ(fileOf(*d), std::string("app.frc"));
        CHECK_EQ((*d)["code"].get<std::string>(), std::string("E0013"));
    }
}
