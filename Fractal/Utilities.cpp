#include "Utilities.h"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>

namespace Fractal {

namespace {
// Unsaved text by file, for the language server.
std::map<std::string, std::string> &overlays() {
    static std::map<std::string, std::string> map;
    return map;
}

std::string overlayKey(const std::filesystem::path &path) {
    std::error_code ec;
    std::filesystem::path absolute = std::filesystem::absolute(path, ec);
    std::string key = (ec ? path : absolute).lexically_normal().string();
#ifdef _WIN32
    // Windows paths are case-insensitive, and either slash works.
    std::replace(key.begin(), key.end(), '/', '\\');
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return (char)std::tolower(c); });
#endif
    return key;
}

const std::string *overlayFor(const std::filesystem::path &path) {
    if (overlays().empty()) return nullptr;
    auto it = overlays().find(overlayKey(path));
    return it == overlays().end() ? nullptr : &it->second;
}
} // namespace

void setFileOverlay(const std::filesystem::path &path, std::optional<std::string> text) {
    if (text) overlays()[overlayKey(path)] = std::move(*text);
    else overlays().erase(overlayKey(path));
}

std::string readFile(const std::filesystem::path &path) {
    if (const std::string *text = overlayFor(path)) return *text;
    std::ifstream file{path, std::ios::binary};
    if (!file.is_open()) {
        std::cerr << "readFile: cannot open " << path << '\n';
        return {};
    }
    std::ostringstream ss;
    ss << file.rdbuf();
    return ss.str();
}

std::string readLine(const std::filesystem::path &path, uint32_t lineIndex) {
    if (lineIndex == 0) return {};
    if (const std::string *text = overlayFor(path)) {
        std::istringstream lines{*text};
        std::string line;
        for (uint32_t current = 0; current < lineIndex; ++current)
            if (!std::getline(lines, line)) return {};
        if (!line.empty() && line.back() == '\r') line.pop_back();
        return line;
    }

    std::ifstream file{path};
    if (!file.is_open()) return {};

    std::string line;
    for (uint32_t current = 0; current < lineIndex; ++current) {
        if (!std::getline(file, line)) return {};
    }
    return line;
}

void writeFile(const std::string &source, const std::filesystem::path &path) {
    // Binary: the bytes as given. In text mode Windows would turn each \n
    // into \r\n, so what readFile (binary) reads back would differ.
    std::ofstream file{path, std::ios::binary};
    if (!file.is_open()) {
        std::cerr << "writeFile: cannot open " << path << " for writing\n";
        return;
    }
    file << source;
}

bool isDigit(char character) {
    return character >= '0' && character <= '9';
}

bool isLetter(char character) {
    return (character >= 'a' && character <= 'z')
        || (character >= 'A' && character <= 'Z')
        || character == '_';
}

bool isAlphanumeric(char character) {
    return isDigit(character) || isLetter(character);
}

} // namespace Fractal
