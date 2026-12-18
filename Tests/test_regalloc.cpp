// test_regalloc.cpp
// Tests for liveness analysis and register allocation. The main test is a
// property check over every program in Tests/programs: whatever the pool
// size, two temps live at the same time never share a register.

#include "test_framework.h"

#include "Analysis/SemanticAnalyzer.h"
#include "CodeGeneration/RegisterAllocator.h"
#include "Error/Error.h"
#include "IR/IRBuilder.h"
#include "Lexer/Lexer.h"
#include "Parser/Parser.h"
#include "Utilities.h"

#include <algorithm>
#include <filesystem>

#ifndef FRACTAL_TEST_PROGRAMS_DIR
#define FRACTAL_TEST_PROGRAMS_DIR "."
#endif

namespace {

using Fractal::Register;
using Fractal::IR::Op;

Fractal::IR::Program buildFile(const std::filesystem::path &path) {
    Fractal::ErrorHandler eh;
    Fractal::Lexer lexer(&eh);
    Fractal::Parser parser(&eh);
    Fractal::SemanticAnalyzer analyzer(&eh);
    if (!lexer.analyze(path) || !parser.parse(lexer.getTokenList())
        || !analyzer.analyze(&parser.program()))
        return {};
    Fractal::IRBuilder builder(&eh);
    return builder.build(parser.program());
}

Fractal::IR::Program buildSource(const std::string &source, const std::string &name) {
    auto path = std::filesystem::temp_directory_path() / ("fractal_ratest_" + name + ".frc");
    Fractal::writeFile("<define> " + source + " <!define>", path);
    auto program = buildFile(path);
    std::error_code ec;
    std::filesystem::remove(path, ec);
    return program;
}

bool contains(const std::vector<uint32_t> &v, uint32_t t) {
    return std::find(v.begin(), v.end(), t) != v.end();
}

// Checks every constraint the CodeGenerator relies on. Returns the number of
// violations (and prints them).
int checkAllocation(const Fractal::IR::Function &f, const Fractal::RegisterAllocation &a,
                    size_t poolSize) {
    int violations = 0;
    auto regOf = [&](uint32_t t, Register &r) {
        auto it = a.registers.find(t);
        if (it == a.registers.end()) return false;
        r = it->second;
        return true;
    };
    auto report = [&](const std::string &what) {
        std::cerr << "    " << f.name << ": " << what << "\n";
        violations++;
    };

    auto liveOut = Fractal::computeLiveness(f);
    for (size_t i = 0; i < f.body.size(); i++) {
        const auto &in = f.body[i];
        if (in.op == Op::Store || !in.dst.isTemp()) continue;
        Register rd;
        if (!regOf(in.dst.id, rd)) continue;
        for (uint32_t t : liveOut[i]) {
            if (t == in.dst.id) continue;
            if (in.op == Op::Copy && in.a.isTemp() && in.a.id == t) continue;
            Register rt;
            if (regOf(t, rt) && rt == rd)
                report("t" + std::to_string(in.dst.id) + " and live t" + std::to_string(t)
                       + " share a register at instruction " + std::to_string(i));
        }
        bool binary = in.op == Op::Add || in.op == Op::Sub || in.op == Op::Mul
                   || in.op == Op::Div || in.op == Op::Compare;
        Register rb;
        if (binary && in.b.isTemp() && regOf(in.b.id, rb) && rb == rd)
            report("dst and b share a register at instruction " + std::to_string(i));
    }
    for (const auto &[t, r] : a.registers)
        if (f.temps[t].addressTaken) report("address-taken t" + std::to_string(t) + " in a register");
    if (a.usedRegisters.size() > poolSize) report("more registers used than in the pool");
    return violations;
}

const std::vector<Register> fullPool{Register::BX, Register::R12, Register::R13,
                                     Register::R14, Register::R15};

} // namespace

TEST_CASE("regalloc: liveness of straight-line code") {
    auto p = buildSource("fn f(a: i32, b: i32): i32 { let t: i32 = a + b; return t * 2; }",
                         "liveness");
    REQUIRE_EQ(p.functions.size(), size_t{1});
    const auto &f = p.functions[0];
    auto live = Fractal::computeLiveness(f);
    // body: tmp = a + b; t = tmp; tmp2 = t * 2; return tmp2
    REQUIRE(f.body.size() >= 4);
    uint32_t a = f.params[0].id, b = f.params[1].id;
    CHECK(!contains(live[0], a));            // a and b die at the add
    CHECK(!contains(live[0], b));
    CHECK(contains(live[0], f.body[0].dst.id));
    CHECK(live.back().empty());              // nothing is live after return
}

TEST_CASE("regalloc: liveness flows around loops") {
    auto p = buildSource("fn f(n: i32): i32 { let i: i32 = 0; while i < n => { i = i + 1; } "
                         "return i; }",
                         "loop_live");
    REQUIRE_EQ(p.functions.size(), size_t{1});
    const auto &f = p.functions[0];
    auto live = Fractal::computeLiveness(f);
    // n is read by the loop condition on every iteration, so it is live at
    // the back edge (the `goto` before the exit label).
    uint32_t n = f.params[0].id;
    size_t backEdge = 0;
    for (size_t i = 0; i < f.body.size(); i++)
        if (f.body[i].op == Op::Jump) backEdge = i;
    CHECK(contains(live[backEdge], n));
}

TEST_CASE("regalloc: allocations are valid for every test program and pool size") {
    int programs = 0;
    for (const auto &entry : std::filesystem::directory_iterator(FRACTAL_TEST_PROGRAMS_DIR)) {
        if (entry.path().extension() != ".frc") continue;
        auto program = buildFile(entry.path());
        programs++;
        for (size_t poolSize : {size_t{1}, size_t{2}, fullPool.size()}) {
            std::vector<Register> pool(fullPool.begin(), fullPool.begin() + poolSize);
            for (const auto &f : program.functions) {
                int violations = checkAllocation(f, Fractal::allocateRegisters(f, pool), poolSize);
                if (violations)
                    std::cerr << "    in " << entry.path().filename() << " with "
                              << poolSize << " registers\n";
                CHECK_EQ(violations, 0);
            }
        }
    }
    CHECK(programs > 20);
}

TEST_CASE("regalloc: loop variables are preferred over straight-line temps") {
    // With a single register, the loop counter (used every iteration) must
    // win over the values used once before the loop.
    auto p = buildSource("fn f(): i32 { let a: i32 = 1; let b: i32 = 2; let c: i32 = a + b; "
                         "let i: i32 = 0; while i < 100 => { i = i + 1; } return c + i; }",
                         "priority");
    REQUIRE_EQ(p.functions.size(), size_t{1});
    const auto &f = p.functions[0];
    auto a = Fractal::allocateRegisters(f, {Register::BX});
    uint32_t counter = 0;
    for (uint32_t t = 0; t < f.temps.size(); t++)
        if (f.temps[t].name == "i") counter = t;
    CHECK(a.registers.count(counter) == 1);
}

TEST_CASE("regalloc: address-taken variables stay in memory") {
    auto p = buildSource("fn f(): i32 { let x: i32 = 1; let p: (i32) = &x; @p = 5; return x; }",
                         "addr_taken");
    REQUIRE_EQ(p.functions.size(), size_t{1});
    const auto &f = p.functions[0];
    auto a = Fractal::allocateRegisters(f, fullPool);
    for (uint32_t t = 0; t < f.temps.size(); t++)
        if (f.temps[t].name == "x") CHECK(a.registers.count(t) == 0);
}
