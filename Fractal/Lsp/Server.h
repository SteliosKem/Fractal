// Server.h
// `Fractal lsp`: a Language Server Protocol server, so any editor with an LSP
// client gets Fractal's errors, Go to Definition, Find References, Hover,
// document symbols and Rename. Each change runs the compiler's own check
// (`--check --symbols`, in process, with the editor's unsaved text) and
// answers from what it found.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once
#include <filesystem>
#include <functional>
#include <istream>
#include <map>
#include <optional>
#include <ostream>
#include <set>
#include <string>

#include "json.hpp"

namespace Fractal::Lsp {
    using json = nlohmann::json;

    // `file:///C:/a%20b/x.frc` <-> `C:/a b/x.frc`.
    std::filesystem::path uriToPath(const std::string& uri);
    std::string pathToUri(const std::filesystem::path& path);

    class Server {
    public:
        // `send` gets every message the server sends: responses and notifications.
        explicit Server(std::function<void(const json&)> send);

        // Handle one message from the client; false once it said `exit`.
        bool handle(const json& message);

        // After `exit`: 0 if `shutdown` came first, else 1 (as the protocol says).
        int exitCode() const { return m_shutdown ? 0 : 1; }

    private:
        struct Document {
            std::string uri;
            std::filesystem::path path;
            std::string text;
        };
        // What one check found: a project (by its folder) or a single file.
        struct Analysis {
            json definitions = json::array();
            json references = json::array();
            json types = json::array();
            // Files that got diagnostics (to clear them when they have none).
            std::set<std::string> published;
        };

        json request(const std::string& method, const json& params);
        void notification(const std::string& method, const json& params);

        void check(const std::filesystem::path& path);
        // The unit `path` is checked in: its project's folder, or the file itself.
        std::filesystem::path unitOf(const std::filesystem::path& path) const;
        // Whether `file` is outside the unit of `path`: the standard library's or a package's.
        bool isLibrary(const std::filesystem::path& file, const std::filesystem::path& path) const;
        // The last check of `path`'s unit (checking it first if there's none).
        const Analysis* analysisFor(const std::filesystem::path& path);

        // The text of a file as the compiler saw it (an open document's, else the disk's).
        std::string textOf(const std::filesystem::path& path) const;
        json position(const std::filesystem::path& path, size_t offset) const;
        json range(const json& compilerRange, const std::filesystem::path& path) const;
        std::optional<size_t> offsetOf(const std::filesystem::path& path, const json& lspPosition) const;
        std::string uriOf(const std::filesystem::path& path) const;

        // The definition id of the name at a position, or -1.
        int symbolAt(const json& params, const Analysis** analysis);
        json location(const json& entry) const;
        // The definitions that are the same name in the source as `id`: one
        // for each instance of a generic. With `overrides`, also the methods it
        // overrides and those that override it (they must keep one name).
        std::set<int> sameName(const Analysis& analysis, int id, bool overrides) const;

        json definition(const json& params);
        json references(const json& params);
        json hover(const json& params);
        json documentSymbols(const json& params);
        json rename(const json& params);

        std::function<void(const json&)> m_send;
        std::map<std::string, Document> m_documents;   // by path key
        std::map<std::string, Analysis> m_analyses;    // by unit key
        // Files' text read for positions, until the next check.
        mutable std::map<std::string, std::string> m_texts;
        bool m_shutdown{false};
        bool m_singleFileStd{false};
    };

    // Serve over `in` / `out` (Content-Length framing) until `exit`; the exit code.
    int run(std::istream& in, std::ostream& out);
}
