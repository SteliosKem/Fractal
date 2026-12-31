// Packages.h
// A project's packages: other people's Fractal code from git repositories.
//
//   Fractal add <git-url> [--name <name>] [--rev <tag, branch or commit>]
//   Fractal remove <name>
//   Fractal fetch
//
// build_config.json lists them ("Packages": {"name": {"git": url, "rev": …}}),
// fractal.lock pins each to the commit it was fetched at, and each is cloned
// into <project>/packages/<name> (or "PackagesPath"). A package's .frc files
// (under its own SourcePath, else src/, else its folder) compile with the
// program like the standard library: definitions only, and only what the
// program uses is kept. Building never fetches: a package that isn't there
// is an error that says to run `Fractal fetch`. The packages a package lists
// in its own build_config.json come along, next to it in the same folder and
// lock; the project's choice of a package wins over its packages'.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once
#include <filesystem>
#include <optional>
#include <ostream>
#include <string>
#include <vector>

#include "json.hpp"

namespace Fractal {
    // The name a package gets from its URL: `https://x/y/vec-math.git` → `vec-math`.
    std::string packageNameFromUrl(const std::string& url);

    // Clone `url` (at `rev` if given) into the project's packages, list it in
    // build_config.json and pin it in fractal.lock. Progress and problems go to `log`.
    bool addPackage(const std::filesystem::path& projectDir, const std::string& url, std::string name,
                    const std::string& rev, std::ostream& log);

    // Take a package out of build_config.json and fractal.lock, and delete its
    // clone, along with the packages only it needed.
    bool removePackage(const std::filesystem::path& projectDir, const std::string& name, std::ostream& log);

    // Make the folder of every listed package, and of those they need, match fractal.lock (cloning what's
    // missing); a package not in the lock yet is pinned at what it fetched.
    bool fetchPackages(const std::filesystem::path& projectDir, std::ostream& log);

    // The packages a project uses, its own first, then those they need: name,
    // git, rev (if asked for), commit (if pinned), neededBy (for a package's
    // package), fetched, and its source files. Nothing if there's no project.
    std::optional<nlohmann::ordered_json> listPackages(const std::filesystem::path& projectDir, std::ostream& log);

    // The .frc files of a project's packages, for a build (`config` is its
    // build_config.json). Empty with `error` set if one isn't fetched.
    std::vector<std::filesystem::path> packageSources(const std::filesystem::path& projectDir,
                                                      const nlohmann::json& config, std::string& error);
}
