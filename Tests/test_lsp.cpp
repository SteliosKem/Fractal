// test_lsp.cpp
// The language server (Lsp/Server.h): diagnostics as the editor types (its
// unsaved text, not the file on disk), and definition, references, hover,
// document symbols and rename across a project's files.

#include "test_framework.h"

#include "Lexer/Token.h"
#include "Lsp/Keywords.h"
#include "Lsp/Server.h"
#include "Sequence/Sequence.h"
#include "Utilities.h"

#include <algorithm>
#include <filesystem>
#include <sstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using Fractal::Lsp::json;

namespace {

struct Client {
    std::vector<json> sent;
    Fractal::Lsp::Server server{[this](const json &m) { sent.push_back(m); }};
    int next = 1;

    json request(const std::string &method, const json &params) {
        const int id = next++;
        server.handle({{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}});
        for (auto it = sent.rbegin(); it != sent.rend(); ++it)
            if (it->contains("id") && (*it)["id"] == id) return *it;
        return nullptr;
    }
    void notify(const std::string &method, const json &params) {
        server.handle({{"jsonrpc", "2.0"}, {"method", method}, {"params", params}});
    }
    // The last diagnostics published for `uri`, or null if none were.
    json diagnosticsFor(const std::string &uri) const {
        for (auto it = sent.rbegin(); it != sent.rend(); ++it)
            if (it->value("method", "") == "textDocument/publishDiagnostics" && (*it)["params"]["uri"] == uri)
                return (*it)["params"]["diagnostics"];
        return nullptr;
    }
};

json at(const std::string &uri, int line, int character) {
    return {{"textDocument", {{"uri", uri}}}, {"position", {{"line", line}, {"character", character}}}};
}

fs::path freshDir(const std::string &name) {
    fs::path dir = fs::temp_directory_path() / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    return dir;
}

} // namespace

TEST_CASE("lsp: file URIs and paths") {
    CHECK_EQ(Fractal::Lsp::pathToUri("/home/me/a b/x.frc"), std::string("file:///home/me/a%20b/x.frc"));
    CHECK_EQ(Fractal::Lsp::uriToPath("file:///home/me/a%20b/x.frc").generic_string(), std::string("/home/me/a b/x.frc"));
    // VS Code writes the drive's colon as %3A.
    CHECK_EQ(Fractal::Lsp::uriToPath("file:///c%3A/Users/x.frc").generic_string(), std::string("c:/Users/x.frc"));
    CHECK_EQ(Fractal::Lsp::pathToUri("C:/Users/x.frc"), std::string("file:///C:/Users/x.frc"));
}

TEST_CASE("lsp: diagnostics follow the editor's unsaved text") {
    const fs::path dir = freshDir("fractal_lsp_file");
    const fs::path file = dir / "main.frc";
    Fractal::writeFile("return 0;\n", file); // on disk: fine
    Client client;
    const json init = client.request("initialize", {{"capabilities", json::object()}});
    CHECK(init["result"]["capabilities"].value("definitionProvider", false));
    const std::string uri = Fractal::Lsp::pathToUri(file);

    client.notify("textDocument/didOpen", {{"textDocument", {{"uri", uri}, {"languageId", "fractal"}, {"version", 1}, {"text", "let x = missing + 1;\nreturn 0;\n"}}}});
    json found = client.diagnosticsFor(uri);
    REQUIRE(found.is_array());
    REQUIRE_EQ(found.size(), (size_t)1);
    CHECK_EQ(found[0]["code"].get<std::string>(), std::string("E0010"));
    CHECK_EQ(found[0]["severity"].get<int>(), 1);
    CHECK_EQ(found[0]["range"]["start"]["line"].get<int>(), 0);
    CHECK_EQ(found[0]["range"]["start"]["character"].get<int>(), 8);
    CHECK_EQ(found[0]["range"]["end"]["character"].get<int>(), 15);

    client.notify("textDocument/didChange", {{"textDocument", {{"uri", uri}, {"version", 2}}}, {"contentChanges", {{{"text", "let x = 1;\nreturn x;\n"}}}}});
    CHECK(client.diagnosticsFor(uri).empty());

    // Closing it: back to the file on disk, and nothing shown.
    client.notify("textDocument/didClose", {{"textDocument", {{"uri", uri}}}});
    CHECK(client.diagnosticsFor(uri).empty());
    CHECK_EQ(Fractal::readFile(file), std::string("return 0;\n"));

    CHECK(client.request("shutdown", nullptr)["result"].is_null());
    CHECK(!client.server.handle({{"jsonrpc", "2.0"}, {"method", "exit"}}));
    CHECK_EQ(client.server.exitCode(), 0);
}

TEST_CASE("lsp: definition, references, hover, symbols and rename across a project") {
    const fs::path dir = freshDir("fractal_lsp_project");
    fs::create_directories(dir / "src");
    Fractal::writeFile(json{{"Name", "app"}, {"SourcePath", "src"}, {"BuildPath", "build"}, {"Architecture", Fractal::defaultArchitecture()}}.dump(), dir / "build_config.json");
    const std::string square =
        "expects(x: i32): i32;\n"
        "<define>\n"
        "/// Twice n.\n"
        "fn twice(n: i32): i32 {\n"
        "    return n * 2;\n"
        "}\n"
        "<!define>\n"
        "return x * x;\n";
    const std::string app = "let a = twice(2);\nlet b = square(a);\nreturn b;\n";
    Fractal::writeFile(square, dir / "src" / "square.frc");
    Fractal::writeFile(app, dir / "src" / "app.frc");
    const std::string appUri = Fractal::Lsp::pathToUri(dir / "src" / "app.frc");
    const std::string squareUri = Fractal::Lsp::pathToUri(dir / "src" / "square.frc");

    Client client;
    client.request("initialize", {{"capabilities", json::object()}});
    client.notify("textDocument/didOpen", {{"textDocument", {{"uri", appUri}, {"languageId", "fractal"}, {"version", 1}, {"text", app}}}});
    CHECK(client.diagnosticsFor(appUri).empty());

    // `twice` in app.frc is defined in square.frc, at its name.
    const json definition = client.request("textDocument/definition", at(appUri, 0, 10))["result"];
    REQUIRE(definition.is_object());
    CHECK_EQ(definition["uri"].get<std::string>(), squareUri);
    CHECK_EQ(definition["range"]["start"]["line"].get<int>(), 3);
    CHECK_EQ(definition["range"]["start"]["character"].get<int>(), 3);
    CHECK_EQ(definition["range"]["end"]["character"].get<int>(), 8);

    const std::string hover = client.request("textDocument/hover", at(appUri, 0, 10))["result"]["contents"]["value"];
    CHECK(hover.find("fn twice(n: i32): i32") != std::string::npos);
    CHECK(hover.find("Twice n.") != std::string::npos);
    // A keyword explains itself, with its range; not inside a string.
    const json keyword = client.request("textDocument/hover", at(appUri, 2, 2))["result"];
    CHECK(keyword["contents"]["value"].get<std::string>().find("Ends the function") != std::string::npos);
    CHECK_EQ(keyword["range"]["start"]["character"].get<int>(), 0);
    CHECK_EQ(keyword["range"]["end"]["character"].get<int>(), 6);

    const json refs = client.request("textDocument/references", {{"textDocument", {{"uri", appUri}}}, {"position", {{"line", 0}, {"character", 10}}}, {"context", {{"includeDeclaration", true}}}})["result"];
    REQUIRE_EQ(refs.size(), (size_t)2);
    CHECK_EQ(refs[0]["uri"].get<std::string>(), squareUri);
    CHECK_EQ(refs[1]["uri"].get<std::string>(), appUri);

    const json edit = client.request("textDocument/rename", {{"textDocument", {{"uri", appUri}}}, {"position", {{"line", 0}, {"character", 10}}}, {"newName", "double_it"}})["result"];
    CHECK_EQ(edit["changes"][appUri].size(), (size_t)1);
    CHECK_EQ(edit["changes"][squareUri].size(), (size_t)1);
    CHECK_EQ(edit["changes"][appUri][0]["newText"].get<std::string>(), std::string("double_it"));
    // square() is square.frc's code: renaming it is renaming the file.
    const json refused = client.request("textDocument/rename", {{"textDocument", {{"uri", appUri}}}, {"position", {{"line", 1}, {"character", 10}}}, {"newName", "cube"}});
    CHECK(refused.contains("error"));
    CHECK(refused["error"]["message"].get<std::string>().find("rename the file") != std::string::npos);
    CHECK(client.request("textDocument/rename", {{"textDocument", {{"uri", appUri}}}, {"position", {{"line", 0}, {"character", 10}}}, {"newName", "let"}}).contains("error"));

    bool listed = false;
    const json symbols = client.request("textDocument/documentSymbol", {{"textDocument", {{"uri", squareUri}}}});
    for (const json &s : symbols["result"])
        if (s["name"] == "twice" && s["kind"] == 12) listed = true;
    CHECK(listed);

    // An unsaved typo in app.frc: the project check sees it (the disk still says twice).
    client.notify("textDocument/didChange", {{"textDocument", {{"uri", appUri}, {"version", 2}}}, {"contentChanges", {{{"text", "let a = twise(2);\nlet b = square(a);\nreturn b;\n"}}}}});
    const json typo = client.diagnosticsFor(appUri);
    REQUIRE_EQ(typo.size(), (size_t)1);
    CHECK_EQ(typo[0]["code"].get<std::string>(), std::string("E0010"));
    CHECK(client.request("textDocument/formatting", {{"textDocument", {{"uri", appUri}}}})["error"]["code"] == -32601);
}

TEST_CASE("lsp: every keyword of the language has an explanation") {
    for (const auto &[word, type] : Fractal::KEYWORD_MAP) {
        const Fractal::Lsp::KeywordHelp *help = Fractal::Lsp::findKeyword(word);
        if (!help) std::cerr << "    no explanation: " << word << "\n";
        CHECK(help != nullptr);
    }
    auto word = [](const std::string &text, size_t offset) {
        const auto found = Fractal::Lsp::keywordAt(text, offset);
        return found ? text.substr(found->from, found->to - found->from) : std::string();
    };
    CHECK_EQ(word("<define>\n<!define>", 3), std::string("<define>"));
    CHECK_EQ(word("<define>\n<!define>", 13), std::string("<!define>"));
    CHECK_EQ(word("@external fn f();", 4), std::string("external"));
    CHECK_EQ(word("test \"a\" { }", 1), std::string("test"));
    CHECK_EQ(word("let test = 1;", 5), std::string());
    for (const char *w : {"in", "defer", "where", "operator", "example"}) CHECK(Fractal::Lsp::findKeyword(w) != nullptr);
    CHECK_EQ(word("for x in 0..3 => ;", 6), std::string("in"));
    CHECK_EQ(word("let in = 3;", 4), std::string());
    CHECK_EQ(word("defer free(p);", 1), std::string("defer"));
    CHECK_EQ(word("defer = 1;", 1), std::string());
    CHECK_EQ(word("fn f(n: i32 where n > 0) { }", 13), std::string("where"));
    CHECK_EQ(word("f(where, 1);", 3), std::string());
    CHECK_EQ(word("public operator +(o: V): V", 8), std::string("operator"));
    CHECK_EQ(word("operator + 1", 2), std::string());
    CHECK_EQ(word("// note\nexample f(1) == 2;", 9), std::string("example"));
    CHECK_EQ(word("example.size", 2), std::string());
    CHECK_EQ(word("let s = \"a while \\\" if\"; loop", 12), std::string());
    CHECK_EQ(word("let s = \"a while \\\" if\"; loop", 21), std::string());
    CHECK_EQ(word("let s = \"a while \\\" if\"; loop", 28), std::string("loop"));
    CHECK_EQ(word("// if so\nif", 4), std::string());
    CHECK_EQ(word("// if so\nif", 10), std::string("if"));
    CHECK_EQ(word("/* if */ if", 4), std::string());
}

TEST_CASE("lsp: renaming a method covers its overrides and every instance of a generic") {
    const fs::path dir = freshDir("fractal_lsp_overrides");
    const fs::path file = dir / "main.frc";
    const std::string source =
        "<define>\n"                                                                          // 0
        "class A { public virtual f(): i32 { return 1; } }\n"                                 // 1
        "class B inherits A { public override f(): i32 { return super.f() + 1; } }\n"         // 2
        "class C inherits B { public override f(): i32 { return 3; } }\n"                     // 3
        "class Other { public f(): i32 { return 9; } }\n"                                     // 4
        "class Box<T> { public v: T; public get(): T { return v; } }\n"                       // 5
        "enum Color { Red, Green }\n"                                                         // 6
        "<!define>\n"                                                                         // 7
        "let a = A { }; let b = B { }; let c = C { }; let o = Other { };\n"                   // 8
        "let i = Box::<i32> { v: 1 }; let l = Box::<i64> { v: 2 };\n"                         // 9
        "let n: i32 = i.get(); let m: i64 = l.get();\n"                                       // 10
        "return a.f() + b.f() + c.f() + o.f();\n";                                            // 11
    Fractal::writeFile(source, file);
    const std::string uri = Fractal::Lsp::pathToUri(file);
    Client client;
    client.request("initialize", {{"capabilities", json::object()}});
    client.notify("textDocument/didOpen", {{"textDocument", {{"uri", uri}, {"languageId", "fractal"}, {"version", 1}, {"text", source}}}});
    REQUIRE(client.diagnosticsFor(uri).empty());

    // The text after renaming what's at a position.
    auto renamed = [&](int line, int character, const std::string &name) {
        json params = at(uri, line, character);
        params["newName"] = name;
        const json reply = client.request("textDocument/rename", params);
        std::vector<std::string> lines;
        std::istringstream in(source);
        for (std::string l; std::getline(in, l);) lines.push_back(l);
        if (!reply.contains("result")) return reply.dump();
        std::vector<json> edits = reply["result"]["changes"][uri].get<std::vector<json>>();
        std::sort(edits.begin(), edits.end(), [](const json &x, const json &y) { return x["range"]["start"]["character"] > y["range"]["start"]["character"]; });
        for (const json &e : edits) {
            const int from = e["range"]["start"]["character"], to = e["range"]["end"]["character"];
            lines[e["range"]["start"]["line"].get<size_t>()].replace((size_t)from, (size_t)(to - from), name);
        }
        std::string out;
        for (const std::string &l : lines) out += l + "\n";
        return out;
    };
    std::string expected = source;
    auto swap = [&](const std::string &from, const std::string &to) {
        const size_t where = expected.find(from);
        REQUIRE(where != std::string::npos);
        expected.replace(where, from.size(), to);
    };
    swap("virtual f()", "virtual area()");
    swap("override f()", "override area()");
    swap("super.f()", "super.area()");
    swap("override f()", "override area()");
    swap("a.f() + b.f() + c.f()", "a.area() + b.area() + c.area()");
    CHECK_EQ(renamed(1, 25, "area"), expected);   // from the parent's
    CHECK_EQ(renamed(3, 37, "area"), expected);   // from the last child's
    CHECK_EQ(renamed(11, 9, "area"), expected);   // from a call

    expected = source;
    swap("public get()", "public value()");
    swap("i.get()", "i.value()");
    swap("l.get()", "l.value()");
    CHECK_EQ(renamed(10, 15, "value"), expected);
    json params = at(uri, 10, 15);
    params["context"] = {{"includeDeclaration", true}};
    CHECK_EQ(client.request("textDocument/references", params)["result"].size(), (size_t)3);

    bool red = false;
    const json symbols = client.request("textDocument/documentSymbol", {{"textDocument", {{"uri", uri}}}});
    for (const json &s : symbols["result"]) red = red || (s["name"] == "Red" && s["kind"] == 22);
    CHECK(red);
}

TEST_CASE("lsp: renaming a parameter changes the calls that name it") {
    const fs::path file = fs::temp_directory_path() / "fractal_lsp_named.frc";
    const std::string source = "<define>\nfn box(w: i32, height: i32 = 1 where height > 0): i32 { return w * height; }\n<!define>\n"
                               "let height = box(2, height: 3);\nlet b = box(w: height);\n";
    Fractal::writeFile(source, file);
    const std::string uri = Fractal::Lsp::pathToUri(file);
    Client client;
    client.request("initialize", {{"capabilities", json::object()}});
    client.notify("textDocument/didOpen", {{"textDocument", {{"uri", uri}, {"languageId", "fractal"}, {"version", 1}, {"text", source}}}});
    REQUIRE(client.diagnosticsFor(uri).empty());
    json params = at(uri, 1, 16);
    params["newName"] = "tall";
    std::vector<std::pair<int, int>> places;
    const json reply = client.request("textDocument/rename", params);
    for (const json &e : reply["result"]["changes"][uri]) {
        places.emplace_back(e["range"]["start"]["line"], e["range"]["start"]["character"]);
        CHECK_EQ(e["range"]["end"]["character"].get<int>() - places.back().second, 6);
    }
    std::sort(places.begin(), places.end());
    CHECK(places == (std::vector<std::pair<int, int>>{{1, 15}, {1, 37}, {1, 67}, {3, 20}}));
}
