// test_main.cpp
// Test runner. Executes every registered TEST_CASE, prints a per-test result,
// and exits with the number of failing tests (0 == all green).
// `--shard i/n` runs every n-th test starting at i (from 0), to run the suite
// as n processes at once; give each its own temp folder (TMP / TMPDIR).

#include "test_framework.h"

#include <chrono>
#include <iomanip>
#include <iostream>
#include <cstdio>
#include <string>

int main(int argc, char **argv) {
    unsigned shard = 0, shards = 1;
    if (argc == 3 && std::string(argv[1]) == "--shard") {
        if (std::sscanf(argv[2], "%u/%u", &shard, &shards) != 2 || shard >= shards) {
            std::cerr << "--shard takes i/n, with i from 0 to n - 1\n";
            return 2;
        }
    } else if (argc != 1) {
        std::cerr << "Usage: fractal_tests [--shard i/n]\n";
        return 2;
    }

    auto &tests = tf::registry();
    int passed = 0;
    int failed = 0;

    std::cout << "Running " << tests.size() << " test(s)\n";

    auto runStart = std::chrono::steady_clock::now();

    size_t index = 0;
    for (const auto &tc : tests) {
        if (index++ % shards != shard) continue;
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
