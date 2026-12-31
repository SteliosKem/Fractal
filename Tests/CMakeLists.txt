# Tests/CMakeLists.txt
# Builds the fractal_tests executable, which links against FractalCore.

add_executable(fractal_tests
    test_framework.h
    test_main.cpp
    test_lexer.cpp
    test_parser.cpp
    test_analyzer.cpp
    test_e2e.cpp
    test_ir.cpp
    test_optimizer.cpp
    test_regalloc.cpp
    test_diagnostics.cpp
    test_files.cpp
    test_lines.cpp
    test_symbols.cpp
    test_debug.cpp
    test_std.cpp
    test_features.cpp
    test_tests.cpp
    test_codes.cpp
    test_lsp.cpp
    test_packages.cpp
)

target_link_libraries(fractal_tests PRIVATE FractalCore)
target_include_directories(fractal_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

# Inject the absolute path to the .frc programs so e2e tests can locate them
# regardless of where CTest is invoked from.
target_compile_definitions(fractal_tests PRIVATE
    FRACTAL_TEST_PROGRAMS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/programs"
    FRACTAL_TEST_FEATURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/features"
)

set_property(TARGET fractal_tests PROPERTY CXX_STANDARD 20)
set_property(TARGET fractal_tests PROPERTY CXX_STANDARD_REQUIRED ON)

# The suite in independent parts, each with its own temp folder: `ctest -j 6`.
set(FRACTAL_TEST_SHARDS 6)
math(EXPR FRACTAL_LAST_SHARD "${FRACTAL_TEST_SHARDS} - 1")
foreach(shard RANGE ${FRACTAL_LAST_SHARD})
    add_test(NAME fractal_tests_${shard}
             COMMAND fractal_tests --shard ${shard}/${FRACTAL_TEST_SHARDS})
endforeach()
