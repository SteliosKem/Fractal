// Keywords.h
// What each keyword does, for hover in the language server.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once

#include <cstddef>
#include <optional>
#include <string>

namespace Fractal::Lsp {

struct KeywordHelp {
    std::string title;   // what kind of word it is, e.g. "Loop"
    std::string what;    // what it does
    std::string how;     // the rules worth knowing
    std::string example; // empty for words the language doesn't use yet
};

struct KeywordAt {
    size_t from, to;     // byte range in the text
    const KeywordHelp *help;
};

const KeywordHelp *findKeyword(const std::string &word);

// The keyword (or `<define>` / `<external>` tag) at `offset`, unless it is in
// a comment or string.
std::optional<KeywordAt> keywordAt(const std::string &text, size_t offset);

} // namespace Fractal::Lsp
