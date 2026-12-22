// test_packages.cpp
// Packages (Sequence/Packages.h): `Fractal add` clones a git repository into
// the project and pins it in fractal.lock; `fetch` brings back the locked
// commit (not the newest); builds compile a package's definitions with the
// program and say when a package isn't fetched; `remove` undoes `add`.
// Uses a local repository, so no network.

#include "test_framework.h"

#include "Sequence/Packages.h"
#include "Sequence/Sequence.h"
#include "Utilities.h"
#include "json.hpp"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <sstream>

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

bool haveGit() {
#ifdef _WIN32
    return std::system("git --version > NUL 2>&1") == 0;
#else
    return std::system("git --version > /dev/null 2>&1") == 0;
#endif
}

bool sh(const std::string &command) {
#ifdef _WIN32
    return std::system((command + " > NUL 2>&1").c_str()) == 0;
#else
    return std::system((command + " > /dev/null 2>&1").c_str()) == 0;
#endif
}

void removeTree(const fs::path &dir) {
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        fs::permissions(it->path(), fs::perms::owner_write, fs::perm_options::add, ec);
    fs::remove_all(dir, ec);
}

std::string gitIn(const fs::path &dir) { return "git -C \"" + dir.string() + "\" -c user.name=t -c user.email=t@example.com "; }

std::string headOf(const fs::path &dir) {
    std::string out;
#ifdef _WIN32
    FILE *pipe = _popen(("git -C \"" + dir.string() + "\" rev-parse HEAD").c_str(), "r");
#else
    FILE *pipe = popen(("git -C \"" + dir.string() + "\" rev-parse HEAD").c_str(), "r");
#endif
    char buffer[128];
    while (fgets(buffer, sizeof buffer, pipe)) out += buffer;
#ifdef _WIN32
    _pclose(pipe);
#else
    pclose(pipe);
#endif
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}

json check(const fs::path &project) {
    Fractal::BuildOptions options;
    options.jsonDiagnostics = true;
    options.checkOnly = true;
    std::ostringstream captured;
    std::streambuf *saved = std::cout.rdbuf(captured.rdbuf());
    Fractal::buildProject(project, options);
    std::cout.rdbuf(saved);
    return json::parse(captured.str());
}

std::string firstMessage(const json &doc) {
    return doc["diagnostics"].empty() ? std::string() : doc["diagnostics"][0]["message"].get<std::string>();
}

} // namespace

TEST_CASE("packages: names from URLs") {
    CHECK_EQ(Fractal::packageNameFromUrl("https://github.com/me/vec-math.git"), std::string("vec-math"));
    CHECK_EQ(Fractal::packageNameFromUrl("git@github.com:me/vec"), std::string("vec"));
    CHECK_EQ(Fractal::packageNameFromUrl("C:\\code\\geometry\\"), std::string("geometry"));
}

TEST_CASE("packages: add, build, fetch the locked commit, remove") {
    if (!haveGit()) {
        std::cerr << "    (skipped: no git)\n";
        return;
    }
    const fs::path root = fs::temp_directory_path() / "fractal_packages";
    removeTree(root);
    const fs::path repo = root / "vec";
    const fs::path project = root / "app";
    fs::create_directories(repo / "src");
    fs::create_directories(project / "src");

    // The package: v1, then a newer commit that renames its function.
    Fractal::writeFile("<define>\n/// Twice n.\nfn twice(n: i64): i64 {\n    return n * 2;\n}\n<!define>\n", repo / "src" / "vec.frc");
    REQUIRE(sh("git init -q \"" + repo.string() + "\""));
    REQUIRE(sh(gitIn(repo) + "add -A"));
    REQUIRE(sh(gitIn(repo) + "commit -q -m v1"));
    REQUIRE(sh(gitIn(repo) + "tag v1"));
    const std::string v1 = headOf(repo);
    Fractal::writeFile("<define>\nfn double_it(n: i64): i64 {\n    return n * 2;\n}\n<!define>\n", repo / "src" / "vec.frc");
    REQUIRE(sh(gitIn(repo) + "commit -q -am v2"));

    Fractal::writeFile(json{{"Name", "app"}, {"SourcePath", "src"}, {"BuildPath", "build"}, {"Architecture", Fractal::defaultArchitecture()}}.dump(), project / "build_config.json");
    Fractal::writeFile("let x: i64 = twice(21);\nreturn 0;\n", project / "src" / "app.frc");

    // Before adding it: twice is unknown.
    CHECK(firstMessage(check(project)).find("twice") != std::string::npos);

    std::ostringstream log;
    REQUIRE(Fractal::addPackage(project, repo.string(), "", "v1", log));
    const json config = json::parse(Fractal::readFile(project / "build_config.json"));
    CHECK_EQ(config["Packages"]["vec"]["git"].get<std::string>(), repo.string());
    CHECK_EQ(config["Packages"]["vec"]["rev"].get<std::string>(), std::string("v1"));
    CHECK_EQ(config["Name"].get<std::string>(), std::string("app")); // the rest is kept
    const json lock = json::parse(Fractal::readFile(project / "fractal.lock"));
    CHECK_EQ(lock["packages"]["vec"]["commit"].get<std::string>(), v1);
    CHECK(fs::exists(project / "packages" / "vec" / "src" / "vec.frc"));

    // The program builds with the package's definitions.
    json built = check(project);
    CHECK(built["success"].get<bool>());

    // Adding it again, or something that isn't a URL: refused.
    CHECK(!Fractal::addPackage(project, repo.string(), "", "", log));
    CHECK(!Fractal::addPackage(project, "--upload-pack=x", "other", "", log));

    // Without its folder, the build says to fetch; fetch brings back v1 (not the newer commit).
    removeTree(project / "packages");
    CHECK(firstMessage(check(project)).find("isn't fetched: run 'Fractal fetch'") != std::string::npos);
    CHECK_EQ(check(project)["diagnostics"][0].value("code", ""), std::string("E0005"));
    REQUIRE(Fractal::fetchPackages(project, log));
    CHECK_EQ(headOf(project / "packages" / "vec"), v1);
    CHECK(check(project)["success"].get<bool>());

    // A package file with top-level code isn't a library.
    Fractal::writeFile("<define>\nfn twice(n: i64): i64 {\n    return n * 2;\n}\n<!define>\nreturn 1;\n", project / "packages" / "vec" / "src" / "vec.frc");
    CHECK_EQ(firstMessage(check(project)), std::string("Package files can only contain definitions"));

    REQUIRE(Fractal::removePackage(project, "vec", log));
    const json after = json::parse(Fractal::readFile(project / "build_config.json"));
    CHECK(!after.contains("Packages"));
    CHECK(json::parse(Fractal::readFile(project / "fractal.lock"))["packages"].empty());
    CHECK(!fs::exists(project / "packages" / "vec"));
    CHECK(!Fractal::removePackage(project, "vec", log));
}

TEST_CASE("packages: a package's own packages") {
    if (!haveGit()) {
        std::cerr << "    (skipped: no git)\n";
        return;
    }
    const fs::path root = fs::temp_directory_path() / "fractal_nested_packages";
    removeTree(root);
    const fs::path project = root / "app";
    fs::create_directories(project / "src");
    auto package = [&](const std::string &name, const std::string &code, const json &packages) {
        const fs::path dir = root / name;
        fs::create_directories(dir / "src");
        Fractal::writeFile("<define>\n" + code + "\n<!define>\n", dir / "src" / (name + "_lib.frc"));
        Fractal::writeFile(json{{"Name", name}, {"SourcePath", "src"}, {"BuildPath", "build"}, {"Packages", packages}}.dump(), dir / "build_config.json");
        return sh("git init -q \"" + dir.string() + "\"") && sh(gitIn(dir) + "add -A") && sh(gitIn(dir) + "commit -q -m v1") && sh(gitIn(dir) + "tag v1");
    };
    auto git = [&](const std::string &name, const std::string &rev = "") {
        json spec = {{"git", (root / name).string()}};
        if (!rev.empty()) spec["rev"] = rev;
        return spec;
    };
    // vec needs base, and base needs vec (a circle is fine); mat needs base at v1.
    REQUIRE(package("base", "fn base_one(): i64 { return 1; }", {{"vec", git("vec")}}));
    REQUIRE(package("vec", "fn vec_two(): i64 { return base_one() + 1; }", {{"base", git("base")}}));
    REQUIRE(package("mat", "fn mat_three(): i64 { return base_one() + 2; }", {{"base", git("base", "v1")}}));
    Fractal::writeFile(json{{"Name", "app"}, {"SourcePath", "src"}, {"BuildPath", "build"}, {"Architecture", Fractal::defaultArchitecture()}}.dump(), project / "build_config.json");
    Fractal::writeFile("let x: i64 = vec_two();\nreturn 0;\n", project / "src" / "app.frc");
    auto config = [&] { return json::parse(Fractal::readFile(project / "build_config.json")); };
    auto lock = [&] { return json::parse(Fractal::readFile(project / "fractal.lock")); };

    std::ostringstream log;
    REQUIRE(Fractal::addPackage(project, (root / "vec").string(), "", "", log));
    CHECK(log.str().find("needed by vec") != std::string::npos);
    CHECK_EQ(config()["Packages"].size(), (size_t)1); // base is vec's, not the project's
    CHECK_EQ(lock()["packages"]["base"]["commit"].get<std::string>(), headOf(root / "base"));
    CHECK_EQ(firstMessage(check(project)), std::string());

    // The list: the project's own first, then what it needs, with their files.
    auto list = Fractal::listPackages(project, log);
    REQUIRE(list.has_value());
    REQUIRE_EQ(list->size(), (size_t)2);
    CHECK_EQ((*list)[0].value("name", ""), std::string("vec"));
    CHECK(!(*list)[0].contains("neededBy"));
    CHECK_EQ((*list)[1].value("neededBy", ""), std::string("vec"));
    CHECK_EQ((*list)[1].value("commit", ""), headOf(root / "base"));
    REQUIRE_EQ((*list)[1]["files"].size(), (size_t)1);
    CHECK_EQ(fs::path((*list)[1]["files"][0].get<std::string>()).filename().string(), std::string("base_lib.frc"));

    // Its folder gone: the build says who needs it, and fetch brings it back.
    removeTree(project / "packages" / "base");
    CHECK((*Fractal::listPackages(project, log))[1]["fetched"] == false);
    CHECK(firstMessage(check(project)).find("Package 'base', which 'vec' needs, isn't fetched") != std::string::npos);
    REQUIRE(Fractal::fetchPackages(project, log));
    CHECK_EQ(firstMessage(check(project)), std::string());

    // mat wants another version of base than vec: refused, and nothing is left of it.
    log.str("");
    CHECK(!Fractal::addPackage(project, (root / "mat").string(), "", "", log));
    CHECK(log.str().find("need different versions of base") != std::string::npos);
    CHECK(!config()["Packages"].contains("mat"));
    CHECK(!lock()["packages"].contains("mat"));
    CHECK(!fs::exists(project / "packages" / "mat"));
    CHECK(fs::exists(project / "packages" / "base"));
    CHECK_EQ(firstMessage(check(project)), std::string());

    // The project's own choice of base settles it.
    REQUIRE(Fractal::addPackage(project, (root / "mat").string(), "other", "", log) == false);
    json chosen = config();
    chosen["Packages"]["base"] = git("base", "v1");
    Fractal::writeFile(chosen.dump(), project / "build_config.json");
    REQUIRE(Fractal::addPackage(project, (root / "mat").string(), "", "", log));

    // Removing takes along only what nothing else needs.
    REQUIRE(Fractal::removePackage(project, "base", log));
    CHECK(fs::exists(project / "packages" / "base"));
    REQUIRE(Fractal::removePackage(project, "mat", log));
    CHECK(fs::exists(project / "packages" / "base"));
    REQUIRE(Fractal::removePackage(project, "vec", log));
    CHECK(!fs::exists(project / "packages" / "base"));
    CHECK(lock()["packages"].empty());
}
