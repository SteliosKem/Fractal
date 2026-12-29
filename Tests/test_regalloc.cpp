// test_regalloc.cpp
// Tests for liveness analysis and register allocation. The main test is a
// property check over every program in Tests/programs: whatever the pool
// size, two temps live at the same time never share a register.

#include "test_framework.h"

#include "Analysis/SemanticAnalyzer.h"
#include "CodeGeneration/RegisterAllocator.h"
#include "Error/Error.h"
#include "IR/IRBuilder.h"
#include "IR/Optimizer.h"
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
                    size_t poolSize, const std::vector<Register> &callerSaved) {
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

    // A value needed after a call must not be in a register the call destroys.
    for (size_t i = 0; i < f.body.size(); i++) {
        if (f.body[i].op != Op::Call) continue;
        for (uint32_t t : liveOut[i]) {
            if (f.body[i].dst.isTemp() && f.body[i].dst.id == t) continue;
            Register r;
            if (regOf(t, r) && std::find(callerSaved.begin(), callerSaved.end(), r) != callerSaved.end())
                report("t" + std::to_string(t) + " is live across a call in a caller-saved register");
        }
    }
    if (a.usedRegisters.size() > poolSize) report("more registers used than in the pool");
    return violations;
}

const std::vector<Register> fullPool{Register::BX, Register::R12, Register::R13,
                                     Register::R14, Register::R15};
const std::vector<Register> callerSavedPool{Register::CX, Register::SI, Register::DI,
                                            Register::R8, Register::R9};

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
        // Callee-saved pools of 1, 2 and 5 registers, each without and with
        // a caller-saved pool of the same size.
        for (size_t poolSize : {size_t{1}, size_t{2}, fullPool.size()}) {
            for (bool withCallerSaved : {false, true}) {
                std::vector<Register> pool(fullPool.begin(), fullPool.begin() + poolSize);
                std::vector<Register> caller;
                if (withCallerSaved)
                    caller.assign(callerSavedPool.begin(), callerSavedPool.begin() + poolSize);
                for (const auto &f : program.functions) {
                    int violations = checkAllocation(
                        f, Fractal::allocateRegisters(f, pool, caller), poolSize, caller);
                    if (violations)
                        std::cerr << "    in " << entry.path().filename() << " with "
                                  << poolSize << " registers\n";
                    CHECK_EQ(violations, 0);
                }
            }
        }
    }
    CHECK(programs > 20);
}

// The same, on what the optimizer makes of the programs, with float registers.
TEST_CASE("regalloc: no conflicts in any optimized program") {
    const std::vector<Register> floats{Register::XMM2, Register::XMM3, Register::XMM4};
    std::vector<Register> callerSaved = callerSavedPool;
    callerSaved.insert(callerSaved.end(), floats.begin(), floats.end()); // calls overwrite them too
    for (const auto &entry : std::filesystem::directory_iterator(FRACTAL_TEST_PROGRAMS_DIR)) {
        if (entry.path().extension() != ".frc") continue;
        auto program = buildFile(entry.path());
        Fractal::IR::optimize(program);
        for (const auto &f : program.functions) {
            auto a = Fractal::allocateRegisters(f, fullPool, callerSavedPool, {}, floats);
            CHECK_EQ(checkAllocation(f, a, fullPool.size(), callerSaved), 0);
        }
    }
}

TEST_CASE("regalloc: floats get SSE registers, except across calls") {
    auto p = buildSource("fn g(x: f64): f64 { return x; } "
                         "fn f(a: f64, b: f64): f64 { let c = a * b; let d = c + a; return d / g(b) - c; }", "floats");
    const Fractal::IR::Function *f = nullptr;
    for (const auto &fn : p.functions)
        if (fn.name == "f") f = &fn;
    REQUIRE(f != nullptr);
    auto a = Fractal::allocateRegisters(*f, fullPool, callerSavedPool, {}, {Register::XMM2, Register::XMM3});
    int floats = 0;
    for (const auto &[t, r] : a.registers) {
        floats += r >= Register::XMM0;
        if (f->temps[t].name == "c") CHECK(r < Register::XMM0); // needed after g()
    }
    CHECK(floats > 0);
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

TEST_CASE("regalloc: values live across a call use callee-saved registers only") {
    auto p = buildSource("fn g(): i32 { return 1; } "
                         "fn f(): i32 { let keep: i32 = 5; let r: i32 = g(); "
                         "let tmp: i32 = r + 1; return keep + tmp; }",
                         "across_call");
    const Fractal::IR::Function *f = nullptr;
    for (const auto &fn : p.functions)
        if (fn.name == "f") f = &fn;
    REQUIRE(f != nullptr);
    auto a = Fractal::allocateRegisters(*f, fullPool, callerSavedPool);
    for (uint32_t t = 0; t < f->temps.size(); t++) {
        auto it = a.registers.find(t);
        if (it == a.registers.end()) continue;
        bool callerSaved = std::find(callerSavedPool.begin(), callerSavedPool.end(), it->second)
                           != callerSavedPool.end();
        if (f->temps[t].name == "keep") CHECK(!callerSaved); // survives g()
        if (f->temps[t].name == "tmp") CHECK(callerSaved);   // after the call: free register
    }
}

TEST_CASE("regalloc: a leaf function needs no callee-saved registers") {
    auto p = buildSource("fn f(a: i32, b: i32): i32 { let c: i32 = a * b; return c + a; }",
                         "leaf");
    REQUIRE_EQ(p.functions.size(), size_t{1});
    auto a = Fractal::allocateRegisters(p.functions[0], fullPool, callerSavedPool);
    CHECK(a.usedRegisters.empty());
    CHECK(!a.registers.empty());
}

TEST_CASE("regalloc: parameters stay in their incoming registers when hinted") {
    auto p = buildSource("fn f(a: i32, b: i32): i32 { return a - b; }", "hints");
    REQUIRE_EQ(p.functions.size(), size_t{1});
    const auto &f = p.functions[0];
    std::unordered_map<uint32_t, Register> hints{{f.params[0].id, Register::DI},
                                                 {f.params[1].id, Register::SI}};
    auto a = Fractal::allocateRegisters(f, fullPool, callerSavedPool, hints);
    CHECK(a.registers.at(f.params[0].id) == Register::DI);
    CHECK(a.registers.at(f.params[1].id) == Register::SI);
}

TEST_CASE("regalloc: a call that never returns does not force callee-saved registers") {
    // `k` is live across the bounds-check failure call, which never returns,
    // so it may still use a caller-saved register.
    auto p = buildSource("fn f(a: [i32], i: i64): i32 { let k: i32 = 7; return a[i] + k; }",
                         "noreturn");
    const Fractal::IR::Function *f = nullptr;
    for (const auto &fn : p.functions)
        if (fn.name == "f") f = &fn;
    REQUIRE(f != nullptr);
    auto live = Fractal::computeLiveness(*f);
    for (size_t i = 0; i < f->body.size(); i++)
        if (f->body[i].op == Op::Call && f->body[i].noReturn) CHECK(live[i].empty());
    auto a = Fractal::allocateRegisters(*f, fullPool, callerSavedPool);
    CHECK(a.usedRegisters.empty());
}
