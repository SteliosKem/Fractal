// Packages.cpp
// `Fractal add`, `remove` and `fetch`: see Packages.h.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include "Sequence/Packages.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <regex>
#include <set>

#include "Utilities.h"

namespace fs = std::filesystem;
using ordered = nlohmann::ordered_json;

namespace Fractal {

namespace {

#ifdef _WIN32
#define popen _popen
#define pclose _pclose
#endif

// Run git with `args`; its output (stdout and stderr) in `output`. False if it failed.
bool git(const std::vector<std::string> &args, std::string &output) {
    std::string command = "git";
    for (const std::string &arg : args) {
        // Arguments come from the command line and build_config.json: nothing
        // that could end the quoting or reach the shell.
        if (arg.find_first_of("\"'\n\r`$%") != std::string::npos) {
            output = "Not a usable argument for git: " + arg;
            return false;
        }
#ifdef _WIN32
        command += " \"" + arg + "\"";
#else
        command += " '" + arg + "'";
#endif
    }
    command += " 2>&1";
    // Never wait for a password: a private repository fails instead.
#ifdef _WIN32
    _putenv_s("GIT_TERMINAL_PROMPT", "0");
#else
    setenv("GIT_TERMINAL_PROMPT", "0", 1);
#endif
    FILE *pipe = popen(command.c_str(), "r");
    if (!pipe) {
        output = "Couldn't run git (is it installed?)";
        return false;
    }
    output.clear();
    char buffer[4096];
    while (size_t n = fread(buffer, 1, sizeof buffer, pipe)) output.append(buffer, n);
    const int status = pclose(pipe);
    while (!output.empty() && (output.back() == '\n' || output.back() == '\r')) output.pop_back();
    return status == 0;
}

// Delete a clone: git's object files are read-only, which stops a delete on Windows.
void removeTree(const fs::path &dir) {
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        fs::permissions(it->path(), fs::perms::owner_write, fs::perm_options::add, ec);
    fs::remove_all(dir, ec);
}

bool validName(const std::string &name) {
    return std::regex_match(name, std::regex("[A-Za-z0-9_][A-Za-z0-9_.-]*")) && name != "." && name != "..";
}

// Not an option (`-x`) and nothing git would take as one.
bool validRef(const std::string &text) { return !text.empty() && text[0] != '-'; }

std::optional<ordered> readJson(const fs::path &path, std::ostream &log) {
    std::error_code ec;
    if (!fs::exists(path, ec)) return std::nullopt;
    ordered doc = ordered::parse(readFile(path), nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) {
        log << path.string() << " isn't valid JSON.\n";
        return std::nullopt;
    }
    return doc;
}

void writeJson(const ordered &doc, const fs::path &path) { writeFile(doc.dump(4) + "\n", path); }

fs::path packagesDir(const fs::path &projectDir, const nlohmann::json &config) {
    const std::string dir = config.is_object() && config.contains("PackagesPath") && config["PackagesPath"].is_string()
        ? config["PackagesPath"].get<std::string>()
        : "packages";
    return projectDir / dir;
}

std::optional<std::string> head(const fs::path &dir) {
    std::string out;
    if (!git({"-C", dir.string(), "rev-parse", "HEAD"}, out)) return std::nullopt;
    return out;
}

// Clone `url` into `dir` (if it isn't there) and check out `rev` (if given).
bool checkout(const std::string &name, const std::string &url, const fs::path &dir, const std::string &rev, std::ostream &log) {
    std::string out;
    std::error_code ec;
    if (!fs::exists(dir / ".git", ec)) {
        fs::create_directories(dir.parent_path(), ec);
        if (!git({"clone", "--quiet", "--", url, dir.string()}, out)) {
            log << "Couldn't clone " << name << " from " << url << ":\n" << out << "\n";
            removeTree(dir);
            return false;
        }
    }
    if (rev.empty()) return true;
    if (git({"-C", dir.string(), "checkout", "--quiet", rev, "--"}, out)) return true;
    // A commit the clone doesn't have yet: fetch, then try again.
    git({"-C", dir.string(), "fetch", "--quiet", "--tags", "origin"}, out);
    if (git({"-C", dir.string(), "checkout", "--quiet", rev, "--"}, out)) return true;
    log << "Couldn't check out " << rev << " of " << name << ":\n" << out << "\n";
    return false;
}

} // namespace

std::string packageNameFromUrl(const std::string &url) {
    std::string name = url;
    while (!name.empty() && (name.back() == '/' || name.back() == '\\')) name.pop_back();
    const size_t slash = name.find_last_of("/\\:");
    if (slash != std::string::npos) name = name.substr(slash + 1);
    if (name.size() > 4 && name.compare(name.size() - 4, 4, ".git") == 0) name.resize(name.size() - 4);
    return name;
}

bool addPackage(const fs::path &projectDir, const std::string &url, std::string name, const std::string &rev, std::ostream &log) {
    const fs::path configPath = projectDir / "build_config.json";
    auto config = readJson(configPath, log);
    if (!config) {
        log << "There is no build_config.json in " << projectDir.string() << ": packages belong to a project.\n";
        return false;
    }
    if (!validRef(url)) {
        log << "'" << url << "' isn't a git URL.\n";
        return false;
    }
    if (name.empty()) name = packageNameFromUrl(url);
    if (!validName(name)) {
        log << "'" << name << "' can't be a package's name (letters, digits, _, - and .); give one with --name.\n";
        return false;
    }
    if (!rev.empty() && !validRef(rev)) {
        log << "'" << rev << "' isn't a tag, branch or commit.\n";
        return false;
    }
    if ((*config)["Packages"].is_object() && (*config)["Packages"].contains(name)) {
        log << "The project already has a package named " << name << " (Fractal remove " << name << " first).\n";
        return false;
    }
    const fs::path dir = packagesDir(projectDir, *config) / name;
    std::error_code ec;
    if (fs::exists(dir, ec)) {
        log << dir.string() << " already exists.\n";
        return false;
    }
    if (!checkout(name, url, dir, rev, log)) return false;
    const auto commit = head(dir);
    if (!commit) {
        log << "Couldn't read the commit of " << name << ".\n";
        return false;
    }

    ordered spec = {{"git", url}};
    if (!rev.empty()) spec["rev"] = rev;
    if (!(*config)["Packages"].is_object()) (*config)["Packages"] = ordered::object();
    (*config)["Packages"][name] = spec;
    writeJson(*config, configPath);

    const fs::path lockPath = projectDir / "fractal.lock";
    ordered lock = readJson(lockPath, log).value_or(ordered{{"version", 1}, {"packages", ordered::object()}});
    lock["packages"][name] = {{"git", url}, {"commit", *commit}};
    writeJson(lock, lockPath);
    log << "Added " << name << " (" << commit->substr(0, 10) << ") from " << url << ".\n";
    return true;
}

bool removePackage(const fs::path &projectDir, const std::string &name, std::ostream &log) {
    const fs::path configPath = projectDir / "build_config.json";
    auto config = readJson(configPath, log);
    if (!config || !(*config)["Packages"].is_object() || !(*config)["Packages"].contains(name)) {
        log << "The project has no package named " << name << ".\n";
        return false;
    }
    (*config)["Packages"].erase(name);
    if ((*config)["Packages"].empty()) config->erase("Packages");
    writeJson(*config, configPath);
    const fs::path lockPath = projectDir / "fractal.lock";
    if (auto lock = readJson(lockPath, log); lock && (*lock)["packages"].is_object()) {
        (*lock)["packages"].erase(name);
        writeJson(*lock, lockPath);
    }
    // Only a folder that is a package's name inside the packages folder.
    if (validName(name)) {
        removeTree(packagesDir(projectDir, *config) / name);
    }
    log << "Removed " << name << ".\n";
    return true;
}

bool fetchPackages(const fs::path &projectDir, std::ostream &log) {
    const fs::path configPath = projectDir / "build_config.json";
    auto config = readJson(configPath, log);
    if (!config) {
        log << "There is no build_config.json in " << projectDir.string() << ".\n";
        return false;
    }
    const fs::path lockPath = projectDir / "fractal.lock";
    ordered lock = readJson(lockPath, log).value_or(ordered{{"version", 1}, {"packages", ordered::object()}});
    if (!lock["packages"].is_object()) lock["packages"] = ordered::object();
    const ordered packages = (*config)["Packages"].is_object() ? (*config)["Packages"] : ordered::object();
    bool ok = true;
    std::set<std::string> listed;
    for (const auto &[name, spec] : packages.items()) {
        listed.insert(name);
        const std::string url = spec.is_object() ? spec.value("git", "") : "";
        const std::string rev = spec.is_object() ? spec.value("rev", "") : "";
        if (!validName(name) || !validRef(url) || (!rev.empty() && !validRef(rev))) {
            log << "Package " << name << " in build_config.json needs a \"git\" URL (and maybe a \"rev\").\n";
            ok = false;
            continue;
        }
        // The lock's commit, if it's for this URL; else the rev asked for (then pinned).
        const ordered &locked = lock["packages"].contains(name) ? lock["packages"][name] : ordered();
        const std::string commit = locked.is_object() && locked.value("git", "") == url ? locked.value("commit", "") : "";
        const fs::path dir = packagesDir(projectDir, *config) / name;
        if (!checkout(name, url, dir, commit.empty() ? rev : commit, log)) {
            ok = false;
            continue;
        }
        const auto now = head(dir);
        if (!now) {
            ok = false;
            continue;
        }
        if (commit.empty()) log << "Pinned " << name << " at " << now->substr(0, 10) << ".\n";
        lock["packages"][name] = {{"git", url}, {"commit", *now}};
        log << name << " " << now->substr(0, 10) << "\n";
    }
    std::vector<std::string> stale;
    for (const auto &[name, _] : lock["packages"].items())
        if (!listed.count(name)) stale.push_back(name);
    for (const std::string &name : stale) lock["packages"].erase(name);
    writeJson(lock, lockPath);
    return ok;
}

std::vector<fs::path> packageSources(const fs::path &projectDir, const nlohmann::json &config, std::string &error) {
    std::vector<fs::path> out;
    if (!config.is_object() || !config.contains("Packages") || !config["Packages"].is_object()) return out;
    for (const auto &[name, _] : config["Packages"].items()) {
        const fs::path dir = packagesDir(projectDir, config) / name;
        std::error_code ec;
        if (!validName(name) || !fs::is_directory(dir, ec)) {
            error = "Package '" + name + "' isn't fetched: run 'Fractal fetch' in " + projectDir.string();
            return {};
        }
        // Its sources: its own SourcePath, else src/, else the folder. A
        // package that is a project leaves out its main file (its own program).
        fs::path sources = dir;
        std::string mainName;
        const bool isProject = fs::exists(dir / "build_config.json", ec);
        const nlohmann::json own = isProject ? nlohmann::json::parse(readFile(dir / "build_config.json"), nullptr, false) : nlohmann::json();
        if (isProject && own.is_object()) {
            sources = dir / own.value("SourcePath", "src");
            mainName = own.value("Name", "");
        } else if (fs::is_directory(dir / "src", ec)) {
            sources = dir / "src";
        }
        std::vector<fs::path> files;
        for (auto it = fs::recursive_directory_iterator(sources, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            const std::string leaf = it->path().filename().string();
            if (it->is_directory() && (leaf == ".git" || leaf == "packages" || leaf == "build")) {
                it.disable_recursion_pending();
                continue;
            }
            if (it->is_regular_file() && it->path().extension() == ".frc" && it->path().stem() != mainName)
                files.push_back(it->path());
        }
        std::sort(files.begin(), files.end());
        out.insert(out.end(), files.begin(), files.end());
    }
    return out;
}

} // namespace Fractal
