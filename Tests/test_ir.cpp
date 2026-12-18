// test_ir.cpp
// Unit tests for the three-address IR produced by Fractal::IRBuilder. Each
// test lexes, parses and analyzes a small program, builds its IR and checks
// the instructions of one function.

#include "test_framework.h"

#include "Analysis/SemanticAnalyzer.h"
#include "Error/Error.h"
#include "IR/IRBuilder.h"
#include "Lexer/Lexer.h"
#include "Parser/Parser.h"
#include "Utilities.h"

#include <algorithm>
#include <filesystem>

namespace {

using Fractal::IR::Op;
using Fractal::IR::ValueKind;

// Builds the IR for `<define> source <!define>`. Returns an empty program if
// any stage reports an error.
Fractal::IR::Program buildIR(const std::string &source, const std::string &name,
                             Fractal::IRBuilderOptions options = {}) {
    auto path = std::filesystem::temp_directory_path() / ("fractal_irtest_" + name + ".frc");
    Fractal::writeFile("<define> " + source + " <!define>", path);

    Fractal::ErrorHandler eh;
    Fractal::Lexer lexer(&eh);
    Fractal::Parser parser(&eh);
    Fractal::SemanticAnalyzer analyzer(&eh);
    Fractal::IR::Program program;
    if (lexer.analyze(path) && parser.parse(lexer.getTokenList())
        && analyzer.analyze(&parser.program())) {
        Fractal::IRBuilder builder(&eh, options);
        program = builder.build(parser.program());
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
    return program;
}

const Fractal::IR::Function *findFunction(const Fractal::IR::Program &p, const std::string &name) {
    for (const auto &f : p.functions)
        if (f.name == name) return &f;
    return nullptr;
}

size_t countOps(const Fractal::IR::Function &f, Op op) {
    return (size_t)std::count_if(f.body.begin(), f.body.end(),
                                 [&](const auto &in) { return in.op == op; });
}

} // namespace

TEST_CASE("ir: arithmetic is one operation per instruction into a fresh temp") {
    auto p = buildIR("fn f(a: i32, b: i32): i32 { return a * b + 1; }", "arith");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    REQUIRE_EQ(f->body.size(), size_t{3}); // mul, add, return
    CHECK(f->body[0].op == Op::Mul);
    CHECK(f->body[1].op == Op::Add);
    CHECK(f->body[1].a == f->body[0].dst);
    CHECK(f->body[2].op == Op::Return);
    // Results never overwrite an operand.
    CHECK(!(f->body[1].dst == f->body[1].a));
    CHECK(!(f->body[1].dst == f->body[1].b));
}

TEST_CASE("ir: parameters and variables are named temps") {
    auto p = buildIR("fn f(n: i32): i32 { let total: i32 = n; return total; }", "names");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    REQUIRE_EQ(f->params.size(), size_t{1});
    CHECK(f->temps[f->params[0].id].name == "n");
    REQUIRE(f->body[0].op == Op::Copy);
    CHECK(f->temps[f->body[0].dst.id].name == "total");
}

TEST_CASE("ir: casts of constants are folded") {
    auto p = buildIR("fn f(): i64 { let x: i64 = 5; return x; }", "fold");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(countOps(*f, Op::SignExtend), size_t{0});
    REQUIRE(f->body[0].op == Op::Copy);
    CHECK(f->body[0].a.isConstant());
    CHECK(f->body[0].a.size == Fractal::Size::QWord);
}

TEST_CASE("ir: widening a variable is an explicit sign extension") {
    auto p = buildIR("fn f(a: i32): i64 { return a; }", "sext");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(countOps(*f, Op::SignExtend), size_t{1});
}

TEST_CASE("ir: a variable is snapshotted before a later side effect changes it") {
    auto p = buildIR("fn f(): i32 { let x: i32 = 1; return x + (x = 5); }", "order");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    // let x = 1; copy x to a temp; x = 5; temp + x
    REQUIRE(f->body.size() >= 4);
    CHECK(f->body[1].op == Op::Copy);
    CHECK(f->temps[f->body[1].dst.id].name.empty());
    CHECK(f->temps[f->body[1].a.id].name == "x");
}

TEST_CASE("ir: and/or short-circuit with conditional jumps") {
    auto p = buildIR("fn f(a: i32, b: i32): i32 { return a and b; }", "and");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(countOps(*f, Op::JumpIfZero), size_t{2});
    auto p2 = buildIR("fn f(a: i32, b: i32): i32 { return a or b; }", "or");
    auto *g = findFunction(p2, "f");
    REQUIRE(g != nullptr);
    CHECK_EQ(countOps(*g, Op::JumpIfNotZero), size_t{2});
}

TEST_CASE("ir: constant index into a local array is a direct stack access") {
    auto p = buildIR("fn f(): i32 { let a: [i32, 3] = [1, 2, 3]; a[2] = 9; return a[1]; }",
                     "direct");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(countOps(*f, Op::Load), size_t{0});
    CHECK_EQ(countOps(*f, Op::Store), size_t{0});
    CHECK_EQ(countOps(*f, Op::AddressOf), size_t{0});
    // The return reads element 1 (byte offset 4) of the array directly.
    const auto &ret = f->body.back();
    REQUIRE(ret.op == Op::Return);
    CHECK(ret.a.kind == ValueKind::StackObject);
    CHECK_EQ(ret.a.offset, int64_t{4});
}

TEST_CASE("ir: variable index computes an address and loads through it") {
    auto p = buildIR("fn f(i: i32): i32 { let a: [i32, 3] = [1, 2, 3]; return a[i]; }",
                     "indexed");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(countOps(*f, Op::AddressOf), size_t{1});
    CHECK_EQ(countOps(*f, Op::Load), size_t{1});
}

TEST_CASE("ir: taking a variable's address marks it address-taken") {
    auto p = buildIR("fn f(): i32 { let x: i32 = 1; let p: (i32) = &x; return @p; }", "addr");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    bool xTaken = false, pTaken = false;
    for (const auto &t : f->temps) {
        if (t.name == "x") xTaken = t.addressTaken;
        if (t.name == "p") pTaken = t.addressTaken;
    }
    CHECK(xTaken);
    CHECK(!pTaken);
}

TEST_CASE("ir: function ending in return gets no extra return") {
    auto p = buildIR("fn f(): i32 { return 1; }", "one_return");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(countOps(*f, Op::Return), size_t{1});
}

TEST_CASE("ir: printer produces a readable listing") {
    auto p = buildIR("fn f(n: i32): i32 { return n + 1; }", "print");
    std::string text = Fractal::IR::toString(p);
    CHECK(text.find("fn f(t0.n") != std::string::npos);
    CHECK(text.find("= t0.n + 1") != std::string::npos);
    CHECK(text.find("return t1") != std::string::npos);
}

TEST_CASE("ir: an array parameter is two IR parameters (pointer, size)") {
    auto p = buildIR("fn f(a: [i32], n: i32): i64 { return a.size; }", "array_param");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    REQUIRE_EQ(f->params.size(), size_t{3});
    CHECK(f->params[0].size == Fractal::Size::QWord);
    CHECK(f->temps[f->params[1].id].name == "a.size");
    // `return a.size` returns the size parameter itself.
    CHECK(f->body.back().op == Op::Return);
    CHECK(f->body.back().a == f->params[1]);
}

TEST_CASE("ir: passing a sized array to [T] passes its address and a constant size") {
    auto p = buildIR("fn g(a: [i32]): i32 { return 0; } "
                     "fn f(): i32 { let x: [i32, 4]; return g(x); }", "array_arg");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    const Fractal::IR::Instruction *call = nullptr;
    for (const auto &in : f->body)
        if (in.op == Op::Call) call = &in;
    REQUIRE(call != nullptr);
    REQUIRE_EQ(call->args.size(), size_t{2});
    CHECK(call->args[1].isConstant());
    CHECK_EQ(call->args[1].constant, int64_t{4});
}

// -- Bounds checks -----------------------------------------------------------

namespace {
size_t boundsChecks(const Fractal::IR::Function &f) {
    return (size_t)std::count_if(f.body.begin(), f.body.end(), [](const auto &in) {
        return in.op == Op::Call && in.label == Fractal::IRBuilder::BoundsErrorHandler;
    });
}
} // namespace

TEST_CASE("ir: a variable array index is checked with one unsigned compare") {
    auto p = buildIR("fn f(i: i32): i32 { let a: [i32, 3] = [1, 2, 3]; return a[i]; }", "bc_var");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{1});
    bool below = false, noReturn = false;
    for (const auto &in : f->body) {
        if (in.op == Op::Compare && in.cond == Fractal::IR::Cond::Below) below = true;
        if (in.op == Op::Call && in.noReturn) noReturn = true;
    }
    CHECK(below);
    CHECK(noReturn);
    // The handler is generated once.
    CHECK(findFunction(p, Fractal::IRBuilder::BoundsErrorHandler) != nullptr);
}

TEST_CASE("ir: no runtime check where it cannot fail or cannot be done") {
    // Constant index into a sized array: checked by the analyzer.
    auto p1 = buildIR("fn f(): i32 { let a: [i32, 3] = [1, 2, 3]; return a[2]; }", "bc_const");
    CHECK_EQ(boundsChecks(*findFunction(p1, "f")), size_t{0});
    CHECK(findFunction(p1, Fractal::IRBuilder::BoundsErrorHandler) == nullptr);
    // Pointers carry no size.
    auto p2 = buildIR("fn f(p: (i32), i: i32): i32 { return p[i]; }", "bc_ptr");
    CHECK_EQ(boundsChecks(*findFunction(p2, "f")), size_t{0});
}

TEST_CASE("ir: a constant index into a [T] parameter is checked at runtime") {
    auto p = buildIR("fn f(a: [i32]): i32 { return a[0]; }", "bc_param_const");
    CHECK_EQ(boundsChecks(*findFunction(p, "f")), size_t{1});
}

TEST_CASE("ir: bounds checks can be turned off") {
    Fractal::IRBuilderOptions options;
    options.boundsChecks = false;
    auto p = buildIR("fn f(a: [i32], i: i32): i32 { return a[i]; }", "bc_off", options);
    CHECK_EQ(boundsChecks(*findFunction(p, "f")), size_t{0});
    CHECK(findFunction(p, Fractal::IRBuilder::BoundsErrorHandler) == nullptr);
}
