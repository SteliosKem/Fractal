// test_main.cpp
// Test runner. Executes every registered TEST_CASE, prints a per-test result,
// and exits with the number of failing tests (0 == all green).
//
//   fractal_tests [--shard I/N] [--filter TEXT]
//
// --shard runs every N-th test starting at the I-th (0-based), in a temp
// folder of its own, so N shards can run at the same time (`ctest -j N`).
// --filter runs only the tests whose name contains TEXT.

#include "test_framework.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <string>

// Points the temp folder (std::filesystem::temp_directory_path) at `dir`.
static void useTempFolder(const std::filesystem::path &dir) {
    std::filesystem::create_directories(dir);
#if defined(_WIN32) || defined(_WIN64)
    _putenv_s("TMP", dir.string().c_str());
#else
    setenv("TMPDIR", dir.string().c_str(), 1);
#endif
}

int main(int argc, char **argv) {
    size_t shard = 0, shards = 1;
    std::string filter;
    for (int i = 1; i < argc; i += 2) {
        const std::string option = argv[i], value = i + 1 < argc ? argv[i + 1] : "";
        if (option == "--filter") {
            filter = value;
        } else if (option == "--shard") {
            size_t slash = value.find('/');
            if (slash != std::string::npos) {
                shard = std::stoul(value.substr(0, slash));
                shards = std::stoul(value.substr(slash + 1));
            }
        } else {
            std::cerr << "Unknown option " << option << "\nUsage: fractal_tests [--shard I/N] [--filter TEXT]\n";
            return 1;
        }
    }
    if (shards == 0 || shard >= shards) {
        std::cerr << "--shard I/N needs 0 <= I < N\n";
        return 1;
    }
    if (shards > 1)
        useTempFolder(std::filesystem::temp_directory_path()
                      / ("fractal_shard_" + std::to_string(shard) + "_of_" + std::to_string(shards)));

    std::vector<tf::TestCase> tests;
    size_t matching = 0;
    for (const auto &tc : tf::registry())
        if (tc.name.find(filter) != std::string::npos && matching++ % shards == shard)
            tests.push_back(tc);
    int passed = 0;
    int failed = 0;

    std::cout << "Running " << tests.size() << " test(s)\n";

    auto runStart = std::chrono::steady_clock::now();

    for (const auto &tc : tests) {
        const int before = tf::currentFailures();
        std::cout << "[ RUN  ] " << tc.name << "\n";

        try {
            tc.fn();
        } catch (const std::exception &e) {
            std::cerr << "  threw std::exception: " << e.what() << "\n";
            ++tf::currentFailures();
        } catch (...) {
            std::cerr << "  threw unknown exception\n";
            ++tf::currentFailures();
        }

        if (tf::currentFailures() > before) {
            std::cout << "[ FAIL ] " << tc.name << "\n";
            ++failed;
        } else {
            std::cout << "[  OK  ] " << tc.name << "\n";
            ++passed;
        }
    }

    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - runStart)
                       .count();

    std::cout << "\n" << passed << " passed, " << failed << " failed, " << elapsed << " ms\n";
    return failed;
}
