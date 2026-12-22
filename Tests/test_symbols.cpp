// test_symbols.cpp
// --symbols: the JSON document's "symbols" object (definitions with their
// types, signatures and class layouts; references to them; the types of
// names in expressions), for a two-file project checked with --check.

#include "test_framework.h"

#include "Sequence/Sequence.h"
#include "Utilities.h"
#include "json.hpp"

#include <filesystem>
#include <iostream>
#include <map>
#include <sstream>

namespace {

namespace fs = std::filesystem;
using nlohmann::json;

json symbolsOf(const std::string &name, const std::map<std::string, std::string> &files, bool &ok) {
    fs::path dir = fs::temp_directory_path() / ("fractal_symbols_" + name);
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "src");
    Fractal::writeFile(
        R"({"Name": "app", "SourcePath": "src", "BuildPath": "build", "Architecture": ")"
            + Fractal::defaultArchitecture() + "\"}",
        dir / "build_config.json");
    for (const auto &[path, source] : files) Fractal::writeFile(source, dir / "src" / path);

    Fractal::BuildOptions options;
    options.jsonDiagnostics = true;
    options.checkOnly = true;
    options.symbols = true;
    std::ostringstream captured;
    std::streambuf *saved = std::cout.rdbuf(captured.rdbuf());
    ok = Fractal::buildProject(dir, options);
    std::cout.rdbuf(saved);
    return json::parse(captured.str());
}

const char *APP =
    "<define>\n"                                   // 1
    "class Vec {\n"                                // 2
    "    public x: i32 = 0;\n"                     // 3
    "    private y: i64 = 0;\n"                    // 4
    "    public len(): i64 { return x + y; }\n"    // 5
    "}\n"                                          // 6
    "const LIMIT: i32 = 10;\n"                     // 7
    "<!define>\n"                                  // 8
    "let v = Vec { x: 3 };\n"                      // 9
    "let p: (Vec) = &v;\n"                         // 10
    "return square(v.x) + p->len() + LIMIT;\n";    // 11
const char *SQUARE = "expects(n: i32): i32;\nreturn n * n;\n";

// The definition named `name` (and of `kind`), or null.
const json *definition(const json &symbols, const std::string &kind, const std::string &name) {
    for (const auto &d : symbols["definitions"])
        if (d["kind"] == kind && d["name"] == name) return &d;
    return nullptr;
}

// What the name at (file, line, column) refers to, as "kind name", or "".
std::string referenceAt(const json &symbols, const std::string &file, int line, int column) {
    for (const auto &r : symbols["references"]) {
        if (fs::path(r["file"].get<std::string>()).filename() != file) continue;
        if (r["range"]["start"]["line"] != line || r["range"]["start"]["column"] != column) continue;
        const json &d = symbols["definitions"][r["definition"].get<int>()];
        return d["kind"].get<std::string>() + " " + d["name"].get<std::string>();
    }
    return "";
}

std::string typeAt(const json &symbols, const std::string &file, int line, int column) {
    for (const auto &t : symbols["types"])
        if (fs::path(t["file"].get<std::string>()).filename() == file
            && t["range"]["start"]["line"] == line && t["range"]["start"]["column"] == column)
            return t["type"];
    return "";
}

} // namespace

TEST_CASE("symbols: definitions with types, signatures and layouts") {
    bool ok = false;
    json doc = symbolsOf("definitions", {{"app.frc", APP}, {"square.frc", SQUARE}}, ok);
    REQUIRE(ok);
    REQUIRE(doc.contains("symbols"));
    const json &s = doc["symbols"];

    const json *vec = definition(s, "class", "Vec");
    REQUIRE(vec != nullptr);
    CHECK(fs::path((*vec)["file"].get<std::string>()).filename() == "app.frc");
    CHECK((*vec)["range"]["start"]["line"] == 2);
    CHECK((*vec)["layout"]["size"] == 16);
    CHECK((*vec)["layout"]["alignment"] == 8);
    CHECK((*vec)["layout"]["fields"][1]["name"] == "y");
    CHECK((*vec)["layout"]["fields"][1]["offset"] == 8);

    const json *y = definition(s, "field", "y");
    REQUIRE(y != nullptr);
    CHECK((*y)["container"] == "Vec");
    CHECK((*y)["type"] == "i64");
    CHECK((*y)["private"] == true);

    const json *len = definition(s, "method", "len");
    REQUIRE(len != nullptr);
    CHECK((*len)["signature"] == "len(): i64");
    CHECK((*len)["container"] == "Vec");

    const json *square = definition(s, "file", "square");
    REQUIRE(square != nullptr);
    CHECK((*square)["signature"] == "square(n: i32): i32");
    const json *limit = definition(s, "constant", "LIMIT");
    REQUIRE(limit != nullptr);
    CHECK((*limit)["type"] == "i32");
    const json *v = definition(s, "local", "v");
    REQUIRE(v != nullptr);
    CHECK((*v)["type"] == "Vec"); // inferred from the object literal
    REQUIRE(definition(s, "parameter", "n") != nullptr);
    CHECK(definition(s, "parameter", "this") == nullptr);
}

TEST_CASE("symbols: references across files, members and object literals") {
    bool ok = false;
    json doc = symbolsOf("references", {{"app.frc", APP}, {"square.frc", SQUARE}}, ok);
    REQUIRE(ok);
    const json &s = doc["symbols"];
    CHECK(referenceAt(s, "app.frc", 5, 32) == "field x");      // a member by name in a method
    CHECK(referenceAt(s, "app.frc", 5, 36) == "field y");
    CHECK(referenceAt(s, "app.frc", 9, 9) == "class Vec");     // the object literal's class
    CHECK(referenceAt(s, "app.frc", 9, 15) == "field x");      // ... and its field
    CHECK(referenceAt(s, "app.frc", 11, 8) == "file square");  // another file's code
    CHECK(referenceAt(s, "app.frc", 11, 15) == "local v");
    CHECK(referenceAt(s, "app.frc", 11, 17) == "field x");
    CHECK(referenceAt(s, "app.frc", 11, 25) == "method len");  // through a pointer
    CHECK(referenceAt(s, "app.frc", 11, 33) == "constant LIMIT");
    CHECK(referenceAt(s, "square.frc", 2, 8) == "parameter n");
}

TEST_CASE("symbols: the types of names in expressions") {
    bool ok = false;
    json doc = symbolsOf("types", {{"app.frc", APP}, {"square.frc", SQUARE}}, ok);
    REQUIRE(ok);
    const json &s = doc["symbols"];
    CHECK(typeAt(s, "app.frc", 5, 32) == "i32");   // x inside the method, not `this`
    CHECK(typeAt(s, "app.frc", 11, 8) == "i32");   // square(...) returns i32
    CHECK(typeAt(s, "app.frc", 11, 15) == "Vec");
    CHECK(typeAt(s, "app.frc", 11, 22) == "(Vec)");
    CHECK(typeAt(s, "app.frc", 11, 25) == "i64");
}

TEST_CASE("symbols: still reported for the parts that analyze when there are errors") {
    bool ok = true;
    json doc = symbolsOf("errors", {{"app.frc", "<define>\nfn f(a: i32): i32 { return a; }\n<!define>\nreturn f(1) + nope;\n"}}, ok);
    CHECK(!ok);
    const json &s = doc["symbols"];
    REQUIRE(definition(s, "function", "f") != nullptr);
    CHECK(referenceAt(s, "app.frc", 2, 28) == "parameter a");
}

TEST_CASE("symbols: absent without --symbols") {
    fs::path dir = fs::temp_directory_path() / "fractal_symbols_absent";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    Fractal::writeFile("return 0;\n", dir / "a.frc");
    Fractal::BuildOptions options;
    options.jsonDiagnostics = true;
    options.checkOnly = true;
    std::ostringstream captured;
    std::streambuf *saved = std::cout.rdbuf(captured.rdbuf());
    Fractal::buildSingleFile(dir / "a.frc", dir / "out", options);
    std::cout.rdbuf(saved);
    CHECK(!json::parse(captured.str()).contains("symbols"));
}

TEST_CASE("symbols: class names in type annotations refer to the class") {
    bool ok = false;
    const char *source =
        "<define>\n"                                              // 1
        "class Vec { public x: i32; }\n"                          // 2
        "class Box { public v: Vec; public next: (Box); }\n"      // 3
        "fn make(a: [Vec, 2], p: (Vec)): Vec { return a[0]; }\n"  // 4
        "<!define>\n"                                             // 5
        "let vs: [Vec, 2];\n"                                     // 6
        "let b: Box;\n"                                           // 7
        "return make(vs, &vs[1]).x;\n";                           // 8
    json doc = symbolsOf("annotations", {{"app.frc", source}}, ok);
    REQUIRE(ok);
    const json &s = doc["symbols"];
    CHECK(referenceAt(s, "app.frc", 3, 23) == "class Vec");  // a field's type
    CHECK(referenceAt(s, "app.frc", 3, 42) == "class Box");  // inside a pointer, its own class
    CHECK(referenceAt(s, "app.frc", 4, 13) == "class Vec");  // inside an array parameter
    CHECK(referenceAt(s, "app.frc", 4, 26) == "class Vec");  // a pointer parameter
    CHECK(referenceAt(s, "app.frc", 4, 33) == "class Vec");  // the return type
    CHECK(referenceAt(s, "app.frc", 6, 10) == "class Vec");  // a local array
    CHECK(referenceAt(s, "app.frc", 7, 8) == "class Box");
}

TEST_CASE("symbols: an unknown class in a type is reported where it is written") {
    bool ok = true;
    json doc = symbolsOf("unknown_type", {{"app.frc", "let p: (Nope) = &null;\nreturn 0;\n"}}, ok);
    CHECK(!ok);
    REQUIRE(doc["diagnostics"].size() == 1);
    const json &d = doc["diagnostics"][0];
    CHECK(d["message"] == "Unknown type 'Nope'");
    CHECK(d["range"]["start"]["column"] == 9);
}

TEST_CASE("symbols: enums, their values and references to them") {
    const char *source =
        "<define>\n"                                  // 1
        "enum Color { Red, Green = 5 }\n"             // 2
        "<!define>\n"                                 // 3
        "let c: Color = Color.Green;\n"               // 4
        "return c == Color.Red;\n";                   // 5
    bool ok = false;
    json doc = symbolsOf("enums", {{"app.frc", source}}, ok);
    REQUIRE(ok);
    const json &s = doc["symbols"];
    const json *color = definition(s, "enum", "Color");
    REQUIRE(color != nullptr);
    CHECK((*color)["range"]["start"]["column"] == 6);
    const json *green = definition(s, "enumerator", "Green");
    REQUIRE(green != nullptr);
    CHECK((*green)["container"] == "Color");
    CHECK((*green)["type"] == "Color");
    CHECK((*green)["signature"] == "Green = 5");
    CHECK(referenceAt(s, "app.frc", 4, 8) == "enum Color");        // in a type
    CHECK(referenceAt(s, "app.frc", 4, 16) == "enum Color");       // Color.Green
    CHECK(referenceAt(s, "app.frc", 4, 22) == "enumerator Green");
    CHECK(referenceAt(s, "app.frc", 5, 19) == "enumerator Red");
    CHECK(typeAt(s, "app.frc", 5, 19) == "Color");
}

TEST_CASE("symbols: enum values in constructions, extract and match arms") {
    const char *source =
        "<define>\n"                                    // 1
        "enum Node { Leaf(i32), Empty }\n"              // 2
        "<!define>\n"                                   // 3
        "let n = Node.Leaf(3);\n"                       // 4
        "match n { Leaf => return n.extract(Leaf); Empty => return 0; }\n"; // 5
    bool ok = false;
    json doc = symbolsOf("enum_values", {{"app.frc", source}}, ok);
    REQUIRE(ok);
    const json &s = doc["symbols"];
    CHECK(referenceAt(s, "app.frc", 4, 14) == "enumerator Leaf");
    CHECK(referenceAt(s, "app.frc", 5, 11) == "enumerator Leaf");   // a bare name in an arm
    CHECK(referenceAt(s, "app.frc", 5, 36) == "enumerator Leaf");   // extract(Leaf)
    CHECK(typeAt(s, "app.frc", 5, 28) == "i32");                    // extract's result
}

TEST_CASE("symbols: enums with their layout, and variants with what they carry") {
    bool ok = false;
    const char *source =
        "<define>\n"                                     // 1
        "class P { public x: i64; }\n"                   // 2
        "enum Node { Num(i32), At(P), Empty }\n"         // 3
        "enum Color { Red, Green = 5 }\n"                // 4
        "<!define>\n"                                    // 5
        "let n = Node.Num(3);\n"                         // 6
        "let c = Color.Green;\n"                         // 7
        "match n { Num => return n.extract(Num); else => return 0; }\n";  // 8
    json doc = symbolsOf("enums", {{"app.frc", source}}, ok);
    REQUIRE(ok);
    const json &s = doc["symbols"];
    const json *node = definition(s, "enum", "Node");
    REQUIRE(node != nullptr);
    CHECK((*node)["layout"]["size"] == 16);
    CHECK((*node)["layout"]["fields"][1]["offset"] == 8);
    const json *color = definition(s, "enum", "Color");
    REQUIRE(color != nullptr);
    CHECK((*color)["layout"]["size"] == 4);
    const json *at = definition(s, "enumerator", "At");
    REQUIRE(at != nullptr);
    CHECK((*at)["signature"] == "At(P) = 1");
    const json *green = definition(s, "enumerator", "Green");
    REQUIRE(green != nullptr);
    CHECK((*green)["signature"] == "Green = 5");
    CHECK(referenceAt(s, "app.frc", 7, 15) == "enumerator Green");
    CHECK(referenceAt(s, "app.frc", 8, 11) == "enumerator Num");   // a bare name in a match arm
    CHECK(referenceAt(s, "app.frc", 8, 35) == "enumerator Num");   // extract(Num)
}

TEST_CASE("symbols: a class's parent, and inherited members") {
    bool ok = false;
    const char *source =
        "<define>\n"                                     // 1
        "class P { public x: i64; }\n"                   // 2
        "class C inherits P { }\n"                       // 3
        "<!define>\n"                                    // 4
        "let c: C;\n"                                    // 5
        "return i32(c.x);\n";                            // 6
    json doc = symbolsOf("inherits", {{"app.frc", source}}, ok);
    REQUIRE(ok);
    const json &s = doc["symbols"];
    const json *c = definition(s, "class", "C");
    REQUIRE(c != nullptr);
    CHECK((*c)["inherits"] == "P");
    CHECK((*c)["layout"]["fields"][0]["name"] == "x");
    const json *p = definition(s, "class", "P");
    REQUIRE(p != nullptr);
    CHECK(!p->contains("inherits"));
    CHECK(referenceAt(s, "app.frc", 3, 18) == "class P");  // the parent's name
    CHECK(referenceAt(s, "app.frc", 6, 14) == "field x");  // declared in P
}

TEST_CASE("symbols: /// doc comments above a definition") {
    bool ok = false;
    const char *source =
        "<define>\n"
        "/// A point.\n"
        "///\n"
        "///   Indented.\n"
        "class P {\n"
        "    /// Across.\n"
        "    public x: i64;\n"
        "}\n"
        "// Just a comment.\n"
        "fn plain(a: i64): i64 { return a; }\n"
        "/// Twice.\r\n"
        "fn twice(a: i64): i64 { return a * 2; }\n"
        "<!define>\n"
        "/// Kept.\n"
        "let k = twice(plain(1));\n"
        "return i32(k);\n";
    json doc = symbolsOf("docs", {{"app.frc", source}}, ok);
    REQUIRE(ok);
    const json &s = doc["symbols"];
    const json *p = definition(s, "class", "P");
    REQUIRE(p != nullptr);
    CHECK((*p)["doc"] == "A point.\n\n  Indented.");
    CHECK((*definition(s, "field", "x"))["doc"] == "Across.");
    CHECK(!definition(s, "function", "plain")->contains("doc"));
    CHECK((*definition(s, "function", "twice"))["doc"] == "Twice.");
    CHECK(!definition(s, "parameter", "a")->contains("doc")); // its function's line
    CHECK((*definition(s, "local", "k"))["doc"] == "Kept.");
}

TEST_CASE("symbols: a method names the one it overrides") {
    const char *source =
        "<define>\n"
        "class A { public virtual f(): i32 { return 1; } }\n"
        "class B inherits A { }\n"
        "class C inherits B { public override f(): i32 { return 2; } }\n"
        "<!define>\n"
        "let c = C { };\n"
        "return c.f();\n";
    bool ok = false;
    json doc = symbolsOf("overrides", {{"app.frc", source}}, ok);
    REQUIRE(ok);
    int base = -1, child = -1;
    for (const json &d : doc["symbols"]["definitions"]) {
        if (d["kind"] != "method") continue;
        if (d["container"] == "A") { base = d["id"]; CHECK(!d.contains("overrides")); }
        if (d["container"] == "C") child = d.value("overrides", -2);
    }
    CHECK(base >= 0);
    CHECK_EQ(child, base);
}
