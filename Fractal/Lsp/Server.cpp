// Server.cpp
// `Fractal lsp`: see Server.h.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include "Lsp/Server.h"
#include "Lexer/Token.h"
#include "Lsp/Keywords.h"

#include <algorithm>
#include <cctype>
#include <iostream>
#include <regex>
#include <sstream>

#include "Sequence/Sequence.h"
#include "Utilities.h"

namespace fs = std::filesystem;

namespace Fractal::Lsp {

namespace {

// JSON-RPC / LSP error codes.
constexpr int METHOD_NOT_FOUND = -32601;
constexpr int INVALID_PARAMS = -32602;
constexpr int REQUEST_FAILED = -32803;

struct Failure {
    int code;
    std::string message;
};

// A path as a map key: absolute and normal (case and slashes don't matter on Windows).
std::string key(const fs::path &path) {
    std::error_code ec;
    fs::path absolute = fs::absolute(path, ec);
    std::string out = (ec ? path : absolute).lexically_normal().generic_string();
#ifdef _WIN32
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return (char)std::tolower(c); });
#endif
    return out;
}

bool inside(const fs::path &path, const fs::path &dir) {
    const fs::path relative = path.lexically_normal().lexically_relative(dir.lexically_normal());
    return !relative.empty() && *relative.begin() != "..";
}

// UTF-16 units in a UTF-8 range (what LSP positions count).
size_t utf16Length(const std::string &text, size_t from, size_t to) {
    size_t units = 0;
    for (size_t i = from; i < to && i < text.size(); i++) {
        const unsigned char c = (unsigned char)text[i];
        if ((c & 0xC0) == 0x80) continue;   // a continuation byte
        units += c >= 0xF0 ? 2 : 1;         // 4-byte sequences are surrogate pairs
    }
    return units;
}

// LSP SymbolKind for a definition's kind (0: not listed).
int symbolKind(const std::string &kind) {
    if (kind == "function" || kind == "test" || kind == "example") return 12;
    if (kind == "method") return 6;
    if (kind == "class") return 5;
    if (kind == "field") return 8;
    if (kind == "enum") return 10;
    if (kind == "enumerator") return 22;
    if (kind == "global") return 13;
    if (kind == "constant") return 14;
    return 0;
}

// How Hover shows a definition, as Fractal.
std::string describe(const json &d) {
    const std::string kind = d.value("kind", "");
    const std::string name = d.value("name", "");
    const std::string type = d.value("type", "");
    const std::string container = d.value("container", "");
    const std::string signature = d.value("signature", "");
    if (kind == "class") return "class " + name + (d.contains("inherits") ? " inherits " + d["inherits"].get<std::string>() : "");
    if (kind == "enum") return "enum " + name;
    if (kind == "test") return "test \"" + name + "\"";
    if (kind == "example") return "example " + name;
    if (kind == "variant") return (container.empty() ? "" : container + ".") + name;
    if (!signature.empty()) {
        const std::string prefix = kind == "file" ? "// the top-level code of " + name + ".frc\nfn " : "fn ";
        return prefix + (container.empty() || kind == "file" ? "" : container + ".") + signature;
    }
    const std::string word = d.value("const", false) || kind == "constant" ? "const " : kind == "field" ? "" : "let ";
    return word + (kind == "field" && !container.empty() ? container + "." : "") + name + (type.empty() ? "" : ": " + type);
}

std::optional<std::string> readMessage(std::istream &in) {
    std::string line;
    size_t length = 0;
    bool headers = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) {
            if (headers) break;
            continue;
        }
        headers = true;
        std::string lower = line;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        if (lower.rfind("content-length:", 0) == 0) length = std::stoul(line.substr(15));
    }
    if (!headers || !in) return std::nullopt;
    std::string body(length, '\0');
    in.read(body.data(), (std::streamsize)length);
    if ((size_t)in.gcount() != length) return std::nullopt;
    return body;
}

} // namespace

fs::path uriToPath(const std::string &uri) {
    std::string rest = uri.rfind("file://", 0) == 0 ? uri.substr(7) : uri;
    std::string decoded;
    for (size_t i = 0; i < rest.size(); i++) {
        if (rest[i] == '%' && i + 2 < rest.size() && std::isxdigit((unsigned char)rest[i + 1]) && std::isxdigit((unsigned char)rest[i + 2])) {
            decoded += (char)std::stoi(rest.substr(i + 1, 2), nullptr, 16);
            i += 2;
        } else {
            decoded += rest[i];
        }
    }
    // file:///C:/x → C:/x
    if (decoded.size() >= 3 && decoded[0] == '/' && std::isalpha((unsigned char)decoded[1]) && decoded[2] == ':')
        decoded.erase(0, 1);
    return fs::path(decoded).lexically_normal();
}

std::string pathToUri(const fs::path &path) {
    const std::string text = path.generic_string();
    std::string out = "file://";
    if (text.empty() || text[0] != '/') out += '/';
    static const char *HEX = "0123456789ABCDEF";
    for (unsigned char c : text) {
        if (std::isalnum(c) || c == '/' || c == '-' || c == '.' || c == '_' || c == '~' || c == ':') out += (char)c;
        else {
            out += '%';
            out += HEX[c >> 4];
            out += HEX[c & 15];
        }
    }
    return out;
}

Server::Server(std::function<void(const json &)> send) : m_send(std::move(send)) {}

bool Server::handle(const json &message) {
    if (!message.is_object() || !message.contains("method")) return true; // a response to us: none expected
    const std::string method = message["method"].get<std::string>();
    const json params = message.value("params", json::object());
    if (method == "exit") return false;
    if (!message.contains("id")) {
        notification(method, params);
        return true;
    }
    json response = {{"jsonrpc", "2.0"}, {"id", message["id"]}};
    try {
        response["result"] = request(method, params);
    } catch (const Failure &f) {
        response["error"] = {{"code", f.code}, {"message", f.message}};
    } catch (const std::exception &e) {
        response["error"] = {{"code", REQUEST_FAILED}, {"message", e.what()}};
    }
    m_send(response);
    return true;
}

json Server::request(const std::string &method, const json &params) {
    if (method == "initialize") {
        if (params.contains("initializationOptions") && params["initializationOptions"].is_object())
            m_singleFileStd = params["initializationOptions"].value("singleFileStd", false);
        return {
            {"capabilities",
             {{"textDocumentSync", {{"openClose", true}, {"change", 1}, {"save", {{"includeText", false}}}}},
              {"definitionProvider", true},
              {"referencesProvider", true},
              {"hoverProvider", true},
              {"documentSymbolProvider", true},
              {"renameProvider", true}}},
            {"serverInfo", {{"name", "Fractal"}}},
        };
    }
    if (method == "shutdown") {
        m_shutdown = true;
        return nullptr;
    }
    if (method == "textDocument/definition") return definition(params);
    if (method == "textDocument/references") return references(params);
    if (method == "textDocument/hover") return hover(params);
    if (method == "textDocument/documentSymbol") return documentSymbols(params);
    if (method == "textDocument/rename") return rename(params);
    throw Failure{METHOD_NOT_FOUND, "Fractal's language server doesn't do " + method};
}

void Server::notification(const std::string &method, const json &params) {
    if (!params.contains("textDocument")) return;
    const std::string uri = params["textDocument"].value("uri", "");
    const fs::path path = uriToPath(uri);
    if (method == "textDocument/didOpen" || method == "textDocument/didChange") {
        Document &doc = m_documents[key(path)];
        doc.uri = uri;
        doc.path = path;
        if (method == "textDocument/didOpen") doc.text = params["textDocument"].value("text", "");
        else if (params.contains("contentChanges") && !params["contentChanges"].empty())
            doc.text = params["contentChanges"].back().value("text", doc.text); // full sync: the whole text
        setFileOverlay(path, doc.text);
        check(path);
    } else if (method == "textDocument/didSave") {
        check(path);
    } else if (method == "textDocument/didClose") {
        m_documents.erase(key(path));
        setFileOverlay(path, std::nullopt);
        if (unitOf(path) == path) {
            // A file on its own: nobody shows its problems now.
            m_send({{"jsonrpc", "2.0"}, {"method", "textDocument/publishDiagnostics"}, {"params", {{"uri", uri}, {"diagnostics", json::array()}}}});
            m_analyses.erase(key(path));
        } else {
            check(path); // the project goes back to the file on disk
        }
    }
}

fs::path Server::unitOf(const fs::path &path) const {
    for (fs::path dir = path.parent_path(); !dir.empty(); dir = dir.parent_path()) {
        const fs::path config = dir / "build_config.json";
        std::error_code ec;
        if (fs::exists(config, ec)) {
            json doc = json::parse(readFile(config), nullptr, false);
            const std::string source = doc.is_object() ? doc.value("SourcePath", "src") : "src";
            return inside(path, dir / source) ? dir : path; // a file next to the config isn't in the project
        }
        if (dir == dir.parent_path()) break;
    }
    return path;
}

bool Server::isLibrary(const fs::path &file, const fs::path &path) const { return key(unitOf(file)) != key(unitOf(path)); }

void Server::check(const fs::path &path) {
    m_texts.clear();
    const fs::path unit = unitOf(path);
    const bool project = unit != path;
    BuildOptions options;
    options.jsonDiagnostics = true;
    options.checkOnly = true;
    options.symbols = true;
    if (!project) options.standardLibrary = m_singleFileStd;

    // The compiler prints its JSON document on stdout: keep it (and anything on stderr) from the client.
    std::ostringstream captured, ignored;
    std::streambuf *out = std::cout.rdbuf(captured.rdbuf());
    std::streambuf *err = std::cerr.rdbuf(ignored.rdbuf());
    try {
        if (project) buildProject(unit, options);
        else buildSingleFile(path, path.parent_path(), options);
    } catch (...) {
    }
    std::cout.rdbuf(out);
    std::cerr.rdbuf(err);

    json doc = json::parse(captured.str(), nullptr, false);
    if (!doc.is_object()) return;
    Analysis &analysis = m_analyses[key(unit)];
    const json symbols = doc.value("symbols", json::object());
    analysis.definitions = symbols.value("definitions", json::array());
    analysis.references = symbols.value("references", json::array());
    analysis.types = symbols.value("types", json::array());

    // Each file's diagnostics; those without a file go on the one checked.
    std::map<std::string, std::pair<fs::path, json>> byFile;
    for (const json &d : doc.value("diagnostics", json::array())) {
        const fs::path file = d["file"].is_string() ? fs::path(d["file"].get<std::string>()) : path;
        json lsp = {
            {"range", d["range"].is_object() ? range(d["range"], file) : json{{"start", {{"line", 0}, {"character", 0}}}, {"end", {{"line", 0}, {"character", 0}}}}},
            {"severity", d.value("severity", "error") == "warning" ? 2 : 1},
            {"source", "fractal"},
            {"message", d.value("message", "")},
        };
        if (d.contains("code")) lsp["code"] = d["code"];
        json related = json::array();
        for (const json &note : d.value("notes", json::array())) {
            if (!note["file"].is_string() || !note["range"].is_object()) continue;
            const fs::path at = note["file"].get<std::string>();
            related.push_back({{"location", {{"uri", uriOf(at)}, {"range", range(note["range"], at)}}}, {"message", note.value("message", "")}});
        }
        if (!related.empty()) lsp["relatedInformation"] = related;
        auto &entry = byFile[key(file)];
        entry.first = file;
        if (entry.second.is_null()) entry.second = json::array();
        entry.second.push_back(lsp);
    }
    std::set<std::string> published;
    for (const auto &[_, entry] : byFile) {
        const std::string uri = uriOf(entry.first);
        published.insert(uri);
        m_send({{"jsonrpc", "2.0"}, {"method", "textDocument/publishDiagnostics"}, {"params", {{"uri", uri}, {"diagnostics", entry.second}}}});
    }
    // The checked file, and files that had problems before, are clear now.
    std::set<std::string> clear = analysis.published;
    clear.insert(uriOf(path));
    for (const std::string &uri : clear) {
        if (published.count(uri)) continue;
        m_send({{"jsonrpc", "2.0"}, {"method", "textDocument/publishDiagnostics"}, {"params", {{"uri", uri}, {"diagnostics", json::array()}}}});
    }
    analysis.published = published;
}

const Server::Analysis *Server::analysisFor(const fs::path &path) {
    const std::string unit = key(unitOf(path));
    if (!m_analyses.count(unit)) check(path);
    auto it = m_analyses.find(unit);
    return it == m_analyses.end() ? nullptr : &it->second;
}

std::string Server::textOf(const fs::path &path) const {
    const std::string k = key(path);
    if (auto doc = m_documents.find(k); doc != m_documents.end()) return doc->second.text;
    auto it = m_texts.find(k);
    if (it == m_texts.end()) {
        std::string text;
        try { text = readFile(path); } catch (...) {}
        it = m_texts.emplace(k, std::move(text)).first;
    }
    return it->second;
}

json Server::position(const fs::path &path, size_t offset) const {
    const std::string text = textOf(path);
    offset = std::min(offset, text.size());
    const size_t lineStart = text.rfind('\n', offset == 0 ? std::string::npos : offset - 1);
    const size_t from = offset == 0 || lineStart == std::string::npos ? 0 : lineStart + 1;
    const size_t line = (size_t)std::count(text.begin(), text.begin() + (std::ptrdiff_t)from, '\n');
    return {{"line", line}, {"character", utf16Length(text, from, offset)}};
}

json Server::range(const json &compilerRange, const fs::path &path) const {
    return {{"start", position(path, compilerRange["start"].value("offset", 0))},
            {"end", position(path, compilerRange["end"].value("offset", 0))}};
}

std::optional<size_t> Server::offsetOf(const fs::path &path, const json &lspPosition) const {
    const std::string text = textOf(path);
    size_t line = lspPosition.value("line", 0);
    const size_t character = lspPosition.value("character", 0);
    size_t at = 0;
    while (line > 0) {
        at = text.find('\n', at);
        if (at == std::string::npos) return std::nullopt;
        at++;
        line--;
    }
    size_t units = 0;
    while (at < text.size() && text[at] != '\n' && units < character) {
        units += utf16Length(text, at, at + 1);
        at++;
        while (at < text.size() && ((unsigned char)text[at] & 0xC0) == 0x80) at++;
    }
    return at;
}

std::string Server::uriOf(const fs::path &path) const {
    if (auto doc = m_documents.find(key(path)); doc != m_documents.end()) return doc->second.uri;
    return pathToUri(path);
}

int Server::symbolAt(const json &params, const Analysis **out) {
    const fs::path path = uriToPath(params["textDocument"].value("uri", ""));
    const Analysis *analysis = analysisFor(path);
    if (out) *out = analysis;
    const auto offset = offsetOf(path, params.value("position", json::object()));
    if (!analysis || !offset) return -1;
    const std::string file = key(path);
    auto covers = [&](const json &entry) {
        if (!entry["file"].is_string() || !entry["range"].is_object()) return false;
        if (key(entry["file"].get<std::string>()) != file) return false;
        const size_t start = entry["range"]["start"].value("offset", 0);
        const size_t end = entry["range"]["end"].value("offset", 0);
        return start <= *offset && *offset <= end; // the end too: the cursor just after a name
    };
    for (const json &r : analysis->references)
        if (covers(r)) return r.value("definition", -1);
    for (const json &d : analysis->definitions)
        if (d.value("kind", "") != "file" && covers(d)) return d.value("id", -1);
    return -1;
}

json Server::location(const json &entry) const {
    const fs::path file = entry["file"].get<std::string>();
    return {{"uri", uriOf(file)}, {"range", range(entry["range"], file)}};
}

json Server::definition(const json &params) {
    const Analysis *analysis = nullptr;
    const int id = symbolAt(params, &analysis);
    if (id < 0 || (size_t)id >= analysis->definitions.size()) return nullptr;
    const json &d = analysis->definitions[(size_t)id];
    if (!d["file"].is_string()) return nullptr; // a C function: nowhere in the sources
    return location(d);
}

std::set<int> Server::sameName(const Analysis &analysis, int id, bool overrides) const {
    // Definitions that share a place, a kind and a name are instances of one generic's.
    auto place = [](const json &d) {
        if (!d["file"].is_string() || !d["range"].is_object()) return std::string();
        return d.value("kind", "") + " " + d.value("name", "") + " " + std::to_string(d["range"]["start"].value("offset", 0))
             + " " + d["file"].get<std::string>();
    };
    std::map<std::string, std::vector<int>> at;
    std::map<int, std::vector<int>> linked;
    for (size_t i = 0; i < analysis.definitions.size(); i++) {
        const json &d = analysis.definitions[i];
        if (const std::string where = place(d); !where.empty()) at[where].push_back((int)i);
        if (const int base = d.value("overrides", -1); overrides && base >= 0) {
            linked[base].push_back((int)i);
            linked[(int)i].push_back(base);
        }
    }
    std::set<int> out;
    std::vector<int> pending{id};
    while (!pending.empty()) {
        const int next = pending.back();
        pending.pop_back();
        if (next < 0 || (size_t)next >= analysis.definitions.size() || !out.insert(next).second) continue;
        for (int other : at[place(analysis.definitions[(size_t)next])]) pending.push_back(other);
        for (int other : linked[next]) pending.push_back(other);
    }
    return out;
}

json Server::references(const json &params) {
    const Analysis *analysis = nullptr;
    const int id = symbolAt(params, &analysis);
    json out = json::array();
    if (id < 0) return out;
    const json &d = analysis->definitions[(size_t)id];
    const bool declaration = params.contains("context") && params["context"].value("includeDeclaration", false);
    if (declaration && d["file"].is_string() && d.value("kind", "") != "file") out.push_back(location(d));
    const std::set<int> ids = sameName(*analysis, id, false);
    for (const json &r : analysis->references)
        if (ids.count(r.value("definition", -1)) && r["file"].is_string()) out.push_back(location(r));
    return out;
}

json Server::hover(const json &params) {
    // A keyword explains itself, also in a file with errors.
    const fs::path path = uriToPath(params["textDocument"].value("uri", ""));
    if (const auto offset = offsetOf(path, params.value("position", json::object()))) {
        if (const auto keyword = keywordAt(textOf(path), *offset)) {
            const KeywordHelp &help = *keyword->help;
            std::string text = "**" + help.title + "**\n\n" + help.what + "\n\n" + help.how;
            if (!help.example.empty()) text += "\n\n```fractal\n" + help.example + "\n```";
            return {{"contents", {{"kind", "markdown"}, {"value", text}}},
                    {"range", {{"start", position(path, keyword->from)}, {"end", position(path, keyword->to)}}}};
        }
    }
    const Analysis *analysis = nullptr;
    const int id = symbolAt(params, &analysis);
    if (id < 0) return nullptr;
    const json &d = analysis->definitions[(size_t)id];
    std::string text = "```fractal\n" + describe(d) + "\n```";
    if (d.contains("doc")) text += "\n\n" + d["doc"].get<std::string>();
    return {{"contents", {{"kind", "markdown"}, {"value", text}}}};
}

json Server::documentSymbols(const json &params) {
    const fs::path path = uriToPath(params["textDocument"].value("uri", ""));
    const Analysis *analysis = analysisFor(path);
    json out = json::array();
    if (!analysis) return out;
    const std::string file = key(path);
    for (const json &d : analysis->definitions) {
        const int kind = symbolKind(d.value("kind", ""));
        if (!kind || !d["file"].is_string() || key(d["file"].get<std::string>()) != file) continue;
        json symbol = {{"name", d.value("name", "")}, {"kind", kind}, {"location", location(d)}};
        if (d.contains("container")) symbol["containerName"] = d["container"];
        out.push_back(symbol);
    }
    return out;
}

json Server::rename(const json &params) {
    const std::string name = params.value("newName", "");
    if (!std::regex_match(name, std::regex("[A-Za-z_][A-Za-z0-9_]*")) || KEYWORD_MAP.count(name))
        throw Failure{INVALID_PARAMS, "'" + name + "' can't be a name: use letters, digits and _, not a keyword"};
    const Analysis *analysis = nullptr;
    const int id = symbolAt(params, &analysis);
    if (id < 0) throw Failure{REQUEST_FAILED, "There's no name here that Fractal knows"};
    const json &d = analysis->definitions[(size_t)id];
    if (d.value("kind", "") == "file")
        throw Failure{REQUEST_FAILED, "'" + d.value("name", "") + "' is the code of " + d.value("name", "") + ".frc: rename the file"};
    if (!d["file"].is_string() || d.value("external", false))
        throw Failure{REQUEST_FAILED, "'" + d.value("name", "") + "' is defined outside the sources (a C function)"};
    json changes = json::object();
    std::set<std::string> seen;
    auto add = [&](const json &entry) {
        const std::string at = key(entry["file"].get<std::string>()) + ":" + std::to_string(entry["range"]["start"].value("offset", 0));
        if (!seen.insert(at).second) return;
        const json place = location(entry);
        changes[place["uri"].get<std::string>()].push_back({{"range", place["range"]}, {"newText", name}});
    };
    // A method and its overrides keep one name: rename them all.
    const fs::path from = uriToPath(params["textDocument"].value("uri", ""));
    const std::set<int> ids = sameName(*analysis, id, true);
    for (int each : ids) {
        const json &definition = analysis->definitions[(size_t)each];
        if (!definition["file"].is_string()) continue;
        if (isLibrary(definition["file"].get<std::string>(), from))
            throw Failure{REQUEST_FAILED, "'" + d.value("name", "") + "' is defined in a library (" + fs::path(definition["file"].get<std::string>()).filename().string() + "), not in this project"};
        add(definition);
    }
    for (const json &r : analysis->references)
        if (ids.count(r.value("definition", -1)) && r["file"].is_string() && !isLibrary(r["file"].get<std::string>(), from)) add(r);
    return {{"changes", changes}};
}

int run(std::istream &in, std::ostream &out) {
    Server server([&](const json &message) {
        const std::string body = message.dump();
        out << "Content-Length: " << body.size() << "\r\n\r\n" << body;
        out.flush();
    });
    while (auto body = readMessage(in)) {
        json message = json::parse(*body, nullptr, false);
        if (message.is_discarded()) {
            const std::string error = json{{"jsonrpc", "2.0"}, {"id", nullptr}, {"error", {{"code", -32700}, {"message", "Not JSON"}}}}.dump();
            out << "Content-Length: " << error.size() << "\r\n\r\n" << error;
            out.flush();
            continue;
        }
        if (!server.handle(message)) return server.exitCode();
    }
    return 1; // the client went away without `exit`
}

} // namespace Fractal::Lsp
