// test_e2e.cpp
// End-to-end compiler tests. Each test invokes Sequence::buildSingleFile to
// compile a .frc program, runs the resulting executable, and asserts on the
// exit code.
//
// These tests shell out to nasm and gcc (via Sequence). If either binary is
// not on PATH, the tests skip with a clear message rather than fail — this
// keeps the suite usable on machines without a full assembler/linker stack.
//
// The path to Tests/programs/ is injected at build time via the
// FRACTAL_TEST_PROGRAMS_DIR macro (see Tests/CMakeLists.txt).

#include "test_framework.h"

#include "Sequence/Sequence.h"

#include <cstdlib>
#include <filesystem>
#include <string>

#ifndef FRACTAL_TEST_PROGRAMS_DIR
#define FRACTAL_TEST_PROGRAMS_DIR "."
#endif

namespace {

// True if the tool is on PATH.
bool toolAvailable(const std::string &tool) {
    return tf::toolOnPath(tool);
}

bool toolchainAvailable() {
    static bool checked = false;
    static bool available = false;
    if (!checked) {
        available = toolAvailable("nasm") && toolAvailable("gcc");
        checked = true;
        if (!available) {
            std::cout << "  [skip reason] nasm and/or gcc not on PATH; "
                         "e2e tests will be skipped.\n";
        }
    }
    return available;
}

// POSIX exit codes from std::system are in the high byte. Extract them so
// tests compare against the raw integer the .frc program returned.
int extractExitCode(int rawStatus) {
#if defined(_WIN32) || defined(_WIN64)
    return rawStatus;
#else
    // WEXITSTATUS shifts the high byte down. If the child died by signal we
    // return a sentinel that won't match any normal exit code.
    if ((rawStatus & 0x7f) != 0) return -1; // killed by signal
    return (rawStatus >> 8) & 0xff;
#endif
}

// Compiles `progName.frc` from the programs directory and runs the resulting
// binary. Returns the exit code, or -2 if compilation itself failed.
int compileAndRun(const std::string &progName, bool registerAllocation = true, bool optimize = true) {
    auto programDir = std::filesystem::path(FRACTAL_TEST_PROGRAMS_DIR);
    auto sourceFile = programDir / (progName + ".frc");

    auto outDir = std::filesystem::temp_directory_path() / ("fractal_e2e_" + progName);
    std::error_code ec;
    std::filesystem::remove_all(outDir, ec);

    Fractal::BuildOptions opts;
    opts.verbose = false;
    opts.keepAsm = false;
    opts.registerAllocation = registerAllocation;
    opts.optimize = optimize;

    if (!Fractal::buildSingleFile(sourceFile, outDir, opts)) {
        return -2;
    }

    auto binary = outDir / progName;
    int raw = tf::shell("\"" + binary.string() + "\"");
    return extractExitCode(raw);
}

} // namespace

TEST_CASE("e2e: return 42") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("return_42"), 42);
}

TEST_CASE("e2e: arithmetic — (2+3)*4-1 == 19") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("arithmetic"), 19);
}

TEST_CASE("e2e: if true branch returns 7") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("if_true"), 7);
}

TEST_CASE("e2e: if/else taking the false branch returns 11") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("if_else_false"), 11);
}

TEST_CASE("e2e: function call add(20, 5) returns 25") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("function_call"), 25);
}

TEST_CASE("e2e: while loop summing 1..10 returns 55") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("while_count"), 55);
}

// Regression for the AddressOf / Dereference codegen pair: `&a` produces
// a pointer through `lea`, `@p` loads through it via an IndirectOperand.
// Validates that the full pipeline (parse → analyze → codegen → emit →
// nasm → gcc → run) handles pointer round-trips end-to-end.
TEST_CASE("e2e: address-of + dereference round-trip returns 13") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("address_deref"), 13);
}

// Regression for the `@p = rhs` store path. Verifies that the store goes
// through the pointer to the pointed-to memory (mutating `a`), not into a
// local copy. If the codegen accidentally treated `@p` as an rvalue location
// the test would return 5 instead of 42.
TEST_CASE("e2e: store through pointer updates original variable") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("assign_through_pointer"), 42);
}

// Storing through an i64 pointer with an i32 rhs. The analyzer's tryCast
// should insert a widening CastExpression so the rhs reaches the deref-store
// path already promoted to i64 — exercising that the codegen's resultSize()
// driven indirect-store handles QWord stores correctly.
TEST_CASE("e2e: store i32 through (i64) pointer widens correctly") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("assign_through_pointer_widen"), 7);
}

// Nested deref-assign: `@@pp = X` should walk the inner Dereference as an
// rvalue (loading the inner pointer) and then store through the resulting
// address. The semantic chain is the same as `*p = X`, just one level
// deeper through pp.
TEST_CASE("e2e: nested deref-assign @@pp = 99 mutates the leaf") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("assign_through_nested_pointer"), 99);
}

// -- Regression tests for the bug-fix pass (one program per fixed bug) ----

TEST_CASE("e2e: nested call arguments keep earlier arguments") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("nested_call_args"), 7);
}

TEST_CASE("e2e: comparing two call results") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("compare_calls"), 1);
}

TEST_CASE("e2e: cast does not resize the source variable") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("cast_keeps_variable"), 1);
}

TEST_CASE("e2e: or treats any non-zero value as true") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("logical_or_nonzero"), 1);
}

TEST_CASE("e2e: logical not") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("logical_not"), 1);
}

TEST_CASE("e2e: 64-bit division") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("div_i64"), 6);
}

TEST_CASE("e2e: 64-bit multiply with a large literal") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("mul_i64_large_literal"), 10);
}

TEST_CASE("e2e: global variables") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("globals"), 12);
}

TEST_CASE("e2e: forward and recursive calls") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("forward_call"), 55);
}

TEST_CASE("e2e: pointer arithmetic") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("pointer_arithmetic"), 8);
}

TEST_CASE("e2e: null pointer") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("null_pointer"), 9);
}

TEST_CASE("e2e: arguments passed on the stack") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("stack_arguments"), 91);
}

TEST_CASE("e2e: printf with an aligned stack") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("printf_aligned"), 2);
}

// -- Arrays and indexing ----------------------------------------------------

TEST_CASE("e2e: local array literal summed in a loop") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("array_sum"), 15);
}

TEST_CASE("e2e: array elements assigned and read back") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("array_assign_elements"), 30);
}

TEST_CASE("e2e: index is a full expression") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("array_index_expression"), 70);
}

TEST_CASE("e2e: array converts to pointer; pointers index") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("array_to_pointer"), 110);
}

TEST_CASE("e2e: two-dimensional array") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("array_2d"), 64);
}

TEST_CASE("e2e: address of an array element") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("array_element_address"), 44);
}

TEST_CASE("e2e: global arrays, initialized and zero-filled") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("array_global"), 13);
}

TEST_CASE("e2e: array of pointers and widened i64 array") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("array_of_pointers"), 17);
}

TEST_CASE("e2e: array literals never truncate wide values") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("array_wide_literal"), 2);
}

// -- Register allocation ----------------------------------------------------

TEST_CASE("e2e: register pressure (spills) and callee-saved registers across calls") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("register_pressure"), 88);
}

// The stack-only path (`--no-regalloc`) must keep producing the same results.
TEST_CASE("e2e: programs give the same results without register allocation") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("nested_call_args", false), 7);
    CHECK_EQ(compileAndRun("forward_call", false), 55);
    CHECK_EQ(compileAndRun("pointer_arithmetic", false), 8);
    CHECK_EQ(compileAndRun("stack_arguments", false), 91);
    CHECK_EQ(compileAndRun("array_to_pointer", false), 110);
    CHECK_EQ(compileAndRun("array_2d", false), 64);
    CHECK_EQ(compileAndRun("globals", false), 12);
    CHECK_EQ(compileAndRun("register_pressure", false), 88);
}

// ... and so must the unoptimized one (`--no-optimize`).
TEST_CASE("e2e: programs give the same results without optimization") {
    if (!toolchainAvailable()) return;
    for (const char *program : {"stack_arguments", "register_pressure", "methods", "objects_by_value",
                                "floats", "generics", "match", "bounds_parameter"})
        CHECK_EQ(compileAndRun(program, true, false), compileAndRun(program));
}

TEST_CASE("e2e: unsigned numbers, large constants, constant divisors, float equality") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("number_edges"), 0);
    CHECK_EQ(compileAndRun("number_edges", true, false), 0);
    CHECK_EQ(compileAndRun("number_edges", false), 0);
}

// Parameters passed on in another order: the argument registers are filled
// as a parallel move, including a cycle (rdi <-> rsi) broken through r10.
TEST_CASE("e2e: arguments passed on in rotated and swapped order") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("argument_shuffle"), 58);
    CHECK_EQ(compileAndRun("argument_shuffle", false), 58);
}

// -- Array parameters ([T] any length, [T, N] fixed) and .size ------------

TEST_CASE("e2e: arrays passed as (pointer, size) parameters") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("array_parameters"), 135);
    CHECK_EQ(compileAndRun("array_parameters", false), 135);
}

TEST_CASE("e2e: constructors and destructors run in order") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("constructors"), 0);
    CHECK_EQ(compileAndRun("constructors", false), 0);
}

// -- Runtime bounds checks (exit code 101 on an out-of-bounds index) ------

TEST_CASE("e2e: out-of-bounds read stops the program") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("bounds_read"), 101);
}

TEST_CASE("e2e: negative index write stops the program") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("bounds_negative_write"), 101);
}

TEST_CASE("e2e: [T] parameter index is checked against its size") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("bounds_parameter"), 101);
    CHECK_EQ(compileAndRun("bounds_parameter", false), 101);
}

TEST_CASE("e2e: a constructor's arguments can change a checked index") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("bounds_constructor"), 101);
}

TEST_CASE("e2e: return; leaves a function without a return type early") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("early_return"), 10);
}

TEST_CASE("e2e: count-down and inclusive-bound loops (checks eliminated)") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("loop_shapes"), 31);
}

TEST_CASE("e2e: class objects, fields and pointers to them") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("classes"), 42);
    CHECK_EQ(compileAndRun("classes", false), 42);
}

TEST_CASE("e2e: inheritance: inherited fields and methods, pointers to ancestors") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("inheritance"), 42);
    CHECK_EQ(compileAndRun("inheritance", false), 42);
}

TEST_CASE("e2e: virtual methods, super, and init / destroy chains") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("virtual_methods"), 42);
    CHECK_EQ(compileAndRun("virtual_methods", false), 42);
    CHECK_EQ(compileAndRun("virtual_edges"), 42);
    CHECK_EQ(compileAndRun("virtual_edges", false), 42);
}

TEST_CASE("e2e: methods on objects, pointers, nested objects and array elements") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("methods"), 42);
    CHECK_EQ(compileAndRun("methods", false), 42);
}

TEST_CASE("e2e: objects by value, field initial values and implicit members") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("objects_by_value"), 42);
    CHECK_EQ(compileAndRun("objects_by_value", false), 42);
}

// The program calls C functions passing and returning structs by value, so
// it is linked with a C file: Fractal's own link step fails (missing
// symbols), but leaves the object file behind.
TEST_CASE("e2e: C functions taking and returning structs by value") {
    if (!toolchainAvailable()) return;
    auto programDir = std::filesystem::path(FRACTAL_TEST_PROGRAMS_DIR);
    auto outDir = std::filesystem::temp_directory_path() / "fractal_e2e_c_structs";
    std::error_code ec;
    std::filesystem::remove_all(outDir, ec);
    Fractal::BuildOptions opts;
    Fractal::buildSingleFile(programDir / "c_structs.frc", outDir, opts);
    auto object = outDir / "c_structs.o";
    REQUIRE(std::filesystem::exists(object));
#ifdef _WIN32
    const std::string cc = "gcc ";
    auto binary = outDir / "c_structs.exe";
#else
    const std::string cc = "arch -x86_64 gcc ";
    auto binary = outDir / "c_structs";
#endif
    std::string link = cc + "\"" + object.string() + "\" \"" + (programDir / "c_structs.c").string()
                     + "\" -o \"" + binary.string() + "\" > " + tf::NOWHERE + " 2>&1";
    REQUIRE(tf::shell(link) == 0);
    CHECK_EQ(extractExitCode(tf::shell("\"" + binary.string() + "\"")), 42);
}

TEST_CASE("e2e: object literals, object equality and array copies") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("object_literals"), 42);
    CHECK_EQ(compileAndRun("object_literals", false), 42);
}

TEST_CASE("e2e: booleans, %, bitwise operators, shifts and compound assignment") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("operators"), 42);
    CHECK_EQ(compileAndRun("operators", false), 42);
}

TEST_CASE("e2e: enums") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("enums"), 42);
    CHECK_EQ(compileAndRun("enums", false), 42);
}

TEST_CASE("e2e: match and casts") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("match"), 42);
    CHECK_EQ(compileAndRun("match", false), 42);
}

TEST_CASE("e2e: enums whose variants carry values") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("enum_values"), 42);
    CHECK_EQ(compileAndRun("enum_values", false), 42);
}

TEST_CASE("e2e: extracting the wrong variant stops the program") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("extract_wrong"), 102);
}

TEST_CASE("e2e: bytes, characters and string bytes") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("bytes"), 42);
    CHECK_EQ(compileAndRun("bytes", false), 42);
}

TEST_CASE("e2e: floats") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("floats"), 42);
    CHECK_EQ(compileAndRun("floats", false), 42);
}

TEST_CASE("e2e: generics") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("generics"), 42);
    CHECK_EQ(compileAndRun("generics", false), 42);
}

// -- Unsigned integers --------------------------------------------------------

TEST_CASE("e2e: u32 and u64 divide, shift, compare and convert as unsigned") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("unsigned"), 13);
    CHECK_EQ(compileAndRun("unsigned", false), 13);
}

// Counting an unsigned index down past 0 wraps to a big number: the check
// must stay, though `i >= 0` holds.
TEST_CASE("e2e: unsigned indexes stay bounds-checked") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("unsigned_index"), 101);
    CHECK_EQ(compileAndRun("narrowed_index"), 101);
}

TEST_CASE("e2e: names that mean something to the assembler") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("reserved_names"), 45);
}

TEST_CASE("e2e: a function with a lot of local data") {
    if (!toolchainAvailable()) return;
    CHECK_EQ(compileAndRun("large_frame"), 42);
    CHECK_EQ(compileAndRun("large_frame", false), 42);
}
