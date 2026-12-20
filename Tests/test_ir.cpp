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
using Fractal::Size;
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

// -- Bounds-check elimination ------------------------------------------------

TEST_CASE("ir: bounds-check elimination: while i < a.size with an i64 counter: no check") {
    auto p = buildIR("fn f(a: [i32]): i32 { let t: i32 = 0; let i: i64 = 0; while i < a.size => { t = t + a[i]; i = i + 1; } return t; }", "bce_0");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{0});
}

TEST_CASE("ir: bounds-check elimination: i32 counter over a sized array: no check") {
    auto p = buildIR("fn f(): i32 { let a: [i32, 4] = [1, 2, 3, 4]; let t: i32 = 0; let i: i32 = 0; while i < a.size => { t = t + a[i]; i = i + 1; } return t; }", "bce_1");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{0});
}

TEST_CASE("ir: bounds-check elimination: constant bound within the array's size: no check") {
    auto p = buildIR("fn f(): i32 { let a: [i32, 4] = [1, 2, 3, 4]; let t: i32 = 0; let i: i32 = 0; while i < 4 => { t = t + a[i]; i = i + 1; } return t; }", "bce_2");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{0});
}

TEST_CASE("ir: bounds-check elimination: constant bound larger than the array: checked") {
    auto p = buildIR("fn f(): i32 { let a: [i32, 4] = [1, 2, 3, 4]; let t: i32 = 0; let i: i32 = 0; while i < 5 => { t = t + a[i]; i = i + 1; } return t; }", "bce_3");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{1});
}

TEST_CASE("ir: bounds-check elimination: i32 counter over a [T] parameter could wrap: checked") {
    auto p = buildIR("fn f(a: [i32]): i32 { let t: i32 = 0; let i: i32 = 0; while i < a.size => { t = t + a[i]; i = i + 1; } return t; }", "bce_4");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{1});
}

TEST_CASE("ir: bounds-check elimination: index changed before the access: checked") {
    auto p = buildIR("fn f(a: [i32]): i32 { let t: i32 = 0; let i: i64 = 0; while i < a.size => { i = i + 1; t = t + a[i]; } return t; }", "bce_5");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{1});
}

TEST_CASE("ir: bounds-check elimination: index may be negative (starts at -1): checked") {
    auto p = buildIR("fn f(a: [i32]): i32 { let t: i32 = 0; let i: i64 = -1; while i < a.size => { t = t + a[i]; i = i + 1; } return t; }", "bce_6");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{1});
}

TEST_CASE("ir: bounds-check elimination: index decremented somewhere: checked") {
    auto p = buildIR("fn f(a: [i32]): i32 { let t: i32 = 0; let i: i64 = 0; while i < a.size => { t = t + a[i]; i = i - 1; } return t; }", "bce_7");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{1});
}

TEST_CASE("ir: bounds-check elimination: index is a parameter (may be negative): checked") {
    auto p = buildIR("fn f(a: [i32], i: i64): i32 { if i < a.size => return a[i]; return 0; }", "bce_8");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{1});
}

TEST_CASE("ir: bounds-check elimination: guard on a different array: checked") {
    auto p = buildIR("fn f(a: [i32], b: [i32]): i32 { let i: i64 = 0; if i < b.size => return a[i]; return 0; }", "bce_9");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{1});
}

TEST_CASE("ir: bounds-check elimination: if guard: no check") {
    auto p = buildIR("fn f(a: [i32]): i32 { let i: i64 = 2; if i < a.size => return a[i]; return 0; }", "bce_10");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{0});
}

TEST_CASE("ir: bounds-check elimination: access after the if (not guarded): checked") {
    auto p = buildIR("fn f(a: [i32]): i32 { let i: i64 = 2; if i < a.size => i = 0; return a[i]; }", "bce_11");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{1});
}

TEST_CASE("ir: bounds-check elimination: right side of `and` in the condition: no check") {
    auto p = buildIR("fn f(a: [i32]): i64 { let i: i64 = 0; while i < a.size and a[i] != 0 => { i = i + 1; } return i; }", "bce_12");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{0});
}

TEST_CASE("ir: bounds-check elimination: index whose address is taken: checked") {
    auto p = buildIR("fn f(a: [i32]): i32 { let t: i32 = 0; let i: i64 = 0; let p: (i64) = &i; while i < a.size => { t = t + a[i]; i = i + 1; } return t; }", "bce_13");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{1});
}

TEST_CASE("ir: bounds-check elimination: outer guard, index changed in a nested loop: checked") {
    auto p = buildIR("fn f(a: [i32]): i32 { let t: i32 = 0; let i: i64 = 0; let k: i64 = 0; if i < a.size => { while k < 3 => { t = t + a[i]; i = i + 1; k = k + 1; } } return t; }", "bce_14");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{1});
}

TEST_CASE("ir: bounds-check elimination: nested loops over a 2D array: no checks") {
    auto p = buildIR("fn f(m: [[i32, 3]]): i32 { let t: i32 = 0; let r: i64 = 0; while r < m.size => { let c: i64 = 0; while c < 3 => { t = t + m[r][c]; c = c + 1; } r = r + 1; } return t; }", "bce_15");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{0});
}

TEST_CASE("ir: bounds-check elimination can be turned off") {
    Fractal::IRBuilderOptions options;
    options.eliminateRedundantChecks = false;
    auto p = buildIR("fn f(a: [i32]): i32 { let t: i32 = 0; let i: i64 = 0; "
                     "while i < a.size => { t = t + a[i]; i = i + 1; } return t; }",
                     "bce_off", options);
    CHECK_EQ(boundsChecks(*findFunction(p, "f")), size_t{1});
}

// -- Bounds-check elimination: more loop shapes and soundness ----------------

TEST_CASE("ir: bounds-check elimination: inclusive bound i <= a.size - 1: no check") {
    auto p = buildIR("fn f(a: [i32]): i32 { let t: i32 = 0; let i: i64 = 0; while i <= a.size - 1 => { t = t + a[i]; i = i + 1; } return t; }", "bce2_0");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{0});
}

TEST_CASE("ir: bounds-check elimination: inclusive constant bound within the array: no check") {
    auto p = buildIR("fn f(): i32 { let a: [i32, 4] = [1, 2, 3, 4]; let t: i32 = 0; let i: i32 = 0; while i <= 3 => { t = t + a[i]; i = i + 1; } return t; }", "bce2_1");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{0});
}

TEST_CASE("ir: bounds-check elimination: inclusive constant bound past the array: checked") {
    auto p = buildIR("fn f(): i32 { let a: [i32, 4] = [1, 2, 3, 4]; let t: i32 = 0; let i: i32 = 0; while i <= 4 => { t = t + a[i]; i = i + 1; } return t; }", "bce2_2");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{1});
}

TEST_CASE("ir: bounds-check elimination: counting down from a.size - 1 while i >= 0: no check") {
    auto p = buildIR("fn f(a: [i32]): i32 { let t: i32 = 0; let i: i64 = a.size - 1; while i >= 0 => { t = t + a[i]; i = i - 1; } return t; }", "bce2_3");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{0});
}

TEST_CASE("ir: bounds-check elimination: counting down while i > -1: no check") {
    auto p = buildIR("fn f(a: [i32]): i32 { let t: i32 = 0; let i: i64 = a.size - 1; while i > -1 => { t = t + a[i]; i = i - 1; } return t; }", "bce2_4");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{0});
}

TEST_CASE("ir: bounds-check elimination: i32 counting down from a constant below the size: no check") {
    auto p = buildIR("fn f(): i32 { let a: [i32, 4] = [1, 2, 3, 4]; let t: i32 = 0; let i: i32 = 3; while i >= 0 => { t = t + a[i]; i = i - 1; } return t; }", "bce2_5");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{0});
}

TEST_CASE("ir: bounds-check elimination: counting down from a.size (one too far): checked") {
    auto p = buildIR("fn f(a: [i32]): i32 { let t: i32 = 0; let i: i64 = a.size; while i >= 0 => { t = t + a[i]; i = i - 1; } return t; }", "bce2_6");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{1});
}

TEST_CASE("ir: bounds-check elimination: counting down without a lower guard: checked") {
    auto p = buildIR("fn f(a: [i32]): i32 { let t: i32 = 0; let i: i64 = a.size - 1; while i < a.size => { t = t + a[i]; i = i - 1; } return t; }", "bce2_7");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{1});
}

TEST_CASE("ir: bounds-check elimination: counting down but also incremented: checked") {
    auto p = buildIR("fn f(a: [i32]): i32 { let t: i32 = 0; let i: i64 = a.size - 1; while i >= 0 => { t = t + a[i]; i = i - 1; if t > 100 => i = i + 2; } return t; }", "bce2_8");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{1});
}

TEST_CASE("ir: bounds-check elimination: soundness: i32 counter incremented without a guard can wrap: checked") {
    auto p = buildIR("fn f(): i32 { let a: [i32, 4] = [1, 2, 3, 4]; let i: i32 = 0; let k: i64 = 0; while k < 10 => { i = i + 1; k = k + 1; } if i < 4 => return a[i]; return 0; }", "bce2_9");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{1});
}

TEST_CASE("ir: bounds-check elimination: soundness: the same with an i64 counter cannot wrap: no check") {
    auto p = buildIR("fn f(): i32 { let a: [i32, 4] = [1, 2, 3, 4]; let i: i64 = 0; let k: i64 = 0; while k < 10 => { i = i + 1; k = k + 1; } if i < 4 => return a[i]; return 0; }", "bce2_10");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{0});
}

TEST_CASE("ir: bounds-check elimination: soundness: a later lower guard does not revive a stale upper guard: checked") {
    auto p = buildIR("fn f(a: [i32], i: i64): i32 { if i < a.size => { i = i + 1; if i >= 0 => return a[i]; } return 0; }", "bce2_11");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{1});
}

TEST_CASE("ir: bounds-check elimination: both bounds from guards on a parameter: no check") {
    auto p = buildIR("fn f(a: [i32], i: i64): i32 { if i >= 0 and i < a.size => return a[i]; return 0; }", "bce2_12");
    auto *f = findFunction(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(boundsChecks(*f), size_t{0});
}

// -- Classes ----------------------------------------------------------------

TEST_CASE("ir: fields of a local object are direct stack slots") {
    auto program = buildIR("class P { public x: i32; public y: i64; } "
                           "fn f(): i64 { let p: P; p.x = 1; p.y = 2; return p.y; }", "ir_fields_direct");
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    REQUIRE(f->stackObjects.size() == 1);
    CHECK_EQ(f->stackObjects[0], (int64_t)16);
    CHECK_EQ(countOps(*f, Op::Store), size_t{0});
    CHECK_EQ(countOps(*f, Op::Load), size_t{0});
    bool wroteY = false;
    for (const auto &in : f->body)
        if (in.op == Op::Copy && in.dst.kind == ValueKind::StackObject && in.dst.offset == 8) wroteY = true;
    CHECK(wroteY);
}

TEST_CASE("ir: a chain of fields through a pointer is one addition") {
    auto program = buildIR("class In { public a: i64; public b: i64; } class Out { public x: i64; public in: In; } "
                           "fn f(o: (Out)): i64 { return o->in.b; }", "ir_fields_chain");
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(countOps(*f, Op::Add), size_t{1});
    CHECK_EQ(countOps(*f, Op::Load), size_t{1});
    bool offset16 = false;
    for (const auto &in : f->body)
        if (in.op == Op::Add && in.b.isConstant() && in.b.constant == 16) offset16 = true;
    CHECK(offset16);
}

TEST_CASE("ir: a method call passes the object's address first") {
    auto program = buildIR("class P { public x: i32; public get(): i32 { return this->x; } } "
                           "fn f(): i32 { let p: P; p.x = 4; return p.get(); }", "ir_method_call");
    const auto *get = findFunction(program, "P.get");
    REQUIRE(get != nullptr);
    CHECK_EQ(get->params.size(), size_t{1});
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    bool found = false;
    for (const auto &in : f->body)
        if (in.op == Op::Call && in.label == "P.get") {
            found = true;
            CHECK_EQ(in.args.size(), size_t{1});
        }
    CHECK(found);
    CHECK_EQ(countOps(*f, Op::AddressOf), size_t{1});
}

TEST_CASE("ir: a call returning an object builds it where the caller says") {
    auto program = buildIR("class V { public x: i64; public y: i64; } "
                           "fn make(): V { let v: V; v.x = 1; v.y = 2; return v; } "
                           "fn f(): i64 { let a = make(); return a.y; }", "ir_result_slot");
    const auto *make = findFunction(program, "make");
    REQUIRE(make != nullptr);
    CHECK_EQ(make->params.size(), size_t{1}); // the result's address
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    // `a` itself is passed: one stack object, nothing copied afterwards.
    CHECK_EQ(f->stackObjects.size(), size_t{1});
    CHECK_EQ(countOps(*f, Op::Load), size_t{0});
    CHECK_EQ(countOps(*f, Op::Store), size_t{0});
}

TEST_CASE("ir: small object copies are a load and store per 8 bytes; large ones loop") {
    auto small = buildIR("class V { public x: i64; public y: i64; public z: i32; } "
                         "fn f(): i64 { let a: V; let b = a; return b.x; }", "ir_copy_small");
    const auto *f = findFunction(small, "f");
    REQUIRE(f != nullptr);
    size_t copies = 0;
    for (const auto &in : f->body)
        if (in.op == Op::Copy && in.dst.kind == ValueKind::StackObject) copies++;
    CHECK_EQ(copies, size_t{3}); // 8 + 8 + 4 bytes, straight between stack slots

    auto large = buildIR("class B { public xs: [i64, 40]; } "
                         "fn f(): i64 { let a: B; let b = a; return b.xs[0]; }", "ir_copy_large");
    const auto *g = findFunction(large, "f");
    REQUIRE(g != nullptr);
    CHECK_EQ(countOps(*g, Op::Load), size_t{1});
    CHECK_EQ(countOps(*g, Op::Store), size_t{1});
}

TEST_CASE("ir: an object parameter is the address of a copy made by the caller") {
    auto program = buildIR("class V { public x: i64; } fn g(v: V): i64 { v.x = 5; return v.x; } "
                           "fn f(): i64 { let a: V; a.x = 1; return g(a) + a.x; }", "ir_object_param");
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(f->stackObjects.size(), size_t{2}); // a and its copy
}

TEST_CASE("ir: fields with initial values are set when an object is declared") {
    auto program = buildIR("class V { public x: i64 = 7; public y: i64; public big: i64 = 5000000000; } "
                           "fn f(): i64 { let a: V; return a.x; }", "ir_initial_values");
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    bool storedX = false, storedBig = false;
    for (const auto &in : f->body) {
        if (in.op != Op::Copy) continue;
        if (in.dst.kind == ValueKind::StackObject && in.dst.offset == 0 && in.a.isConstant() && in.a.constant == 7)
            storedX = true;
        if (in.a.isConstant() && in.a.constant == 5000000000) storedBig = true;
    }
    CHECK(storedX);
    CHECK(storedBig);
}

TEST_CASE("ir: an object literal is built straight into its variable") {
    auto program = buildIR("class V { public x: i64; public y: i64 = 3; } "
                           "fn f(k: i64): i64 { let v = V { x: k }; return v.y; }", "ir_literal_in_place");
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(f->stackObjects.size(), size_t{1}); // no temporary, no copy
    CHECK_EQ(countOps(*f, Op::Load), size_t{0});
}

TEST_CASE("ir: == on objects compares each field, not the padding") {
    auto program = buildIR("class V { public x: i32; public y: i64; } "
                           "fn f(): i32 { let a: V; let b: V; return a == b; }", "ir_object_equal");
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    size_t compares = 0;
    for (const auto &in : f->body)
        if (in.op == Op::Compare && in.cond == Fractal::IR::Cond::NotEqual) compares++;
    CHECK_EQ(compares, size_t{2}); // x and y; the 4 padding bytes after x are skipped
}

TEST_CASE("ir: C struct arguments follow System V") {
    auto program = buildIR("class S16 { public a: i64; public b: i64; } class S24 { public a: i64; public b: i64; public c: i64; } "
                           "@external fn big(s: S24): S16; "
                           "fn f(): i64 { let s: S24; let r = big(s); return r.a; }", "ir_c_structs");
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    bool found = false;
    for (const auto &in : f->body) {
        if (in.op != Op::Call || in.label != "big") continue;
        found = true;
        REQUIRE(in.args.size() == 3);            // three 8-byte pieces...
        for (bool onStack : in.argOnStack) CHECK(onStack); // ...copied onto the stack
        CHECK(in.dst);                           // the 16-byte result: rax
        CHECK(in.dst2);                          // and rdx
    }
    CHECK(found);
}

// -- Operators ----------------------------------------------------------------

TEST_CASE("ir: compound assignment to a variable updates it in place") {
    auto program = buildIR("fn f(a: i32): i32 { let x: i32 = a; x += 3; x <<= a; return x; }", "ir_compound_var");
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(countOps(*f, Op::Load), size_t{0});
    CHECK_EQ(countOps(*f, Op::Store), size_t{0});
    CHECK_EQ(countOps(*f, Op::ShiftLeft), size_t{1});
}

TEST_CASE("ir: compound assignment through an address computes it once") {
    auto program = buildIR("fn f(p: (i64), i: i64) { p[i] %= 7; }", "ir_compound_address");
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(countOps(*f, Op::Load), size_t{1});
    CHECK_EQ(countOps(*f, Op::Store), size_t{1});
    CHECK_EQ(countOps(*f, Op::Mul), size_t{1}); // i * 8, once
    CHECK_EQ(countOps(*f, Op::Mod), size_t{1});
}

TEST_CASE("ir: an integer becomes a bool by comparing with zero") {
    auto program = buildIR("fn f(n: i64): bool { return n; }", "ir_int_to_bool");
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    bool found = false;
    for (const auto &in : f->body)
        if (in.op == Op::Compare && in.cond == Fractal::IR::Cond::NotEqual && in.b.isConstant()
            && in.b.constant == 0)
            found = true;
    CHECK(found);
}

TEST_CASE("ir: bounds checks are removed for loops counting with +=") {
    auto program = buildIR("fn f(a: [i32]): i32 { let t: i32 = 0; let i: i64 = 0;"
                           " while i < a.size => { t += a[i]; i += 1; } return t; }", "ir_compound_bce");
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    for (const auto &in : f->body) CHECK(!(in.op == Op::Call && in.label == "__fractal_bounds_error"));
}

TEST_CASE("ir: an enum value is a constant") {
    auto program = buildIR("enum Status { Ok = 200, Missing = 404 } fn f(): i64 { return Status.Missing; }",
                           "ir_enum_constant");
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    bool found = false;
    for (const auto &in : f->body)
        if (in.op == Op::Return && in.a.isConstant() && in.a.constant == 404) found = true;
    CHECK(found);
}

// -- match ----------------------------------------------------------------------

TEST_CASE("ir: match compares the subject once per value, then runs one arm") {
    auto program = buildIR("fn f(n: i32): i32 { let r: i32 = 0; match n { 1, 2 => r = 10; 5 => r = 50; else => r = 99; }"
                           " return r; }", "ir_match");
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    size_t compares = 0;
    for (const auto &in : f->body)
        if (in.op == Op::Compare && in.cond == Fractal::IR::Cond::Equal) compares++;
    CHECK_EQ(compares, size_t{3});
}

TEST_CASE("ir: an assignment in a match arm keeps the bounds check after it") {
    // `i < a.size` holds when the arm starts, but the arm may move i.
    auto program = buildIR("fn f(a: [i32], k: i32): i32 { let i: i64 = 0; let t: i32 = 0;"
                           " if i < a.size => { match k { 1 => i = i + 5; else => ; } t = a[i]; } return t; }",
                           "ir_match_bce");
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    bool checked = false;
    for (const auto &in : f->body)
        if (in.op == Op::Call && in.label == "__fractal_bounds_error") checked = true;
    CHECK(checked);
}

TEST_CASE("ir: an enum value is built in place; extract checks the tag") {
    auto program = buildIR("enum Node { V1(i64), Empty } "
                           "fn f(k: i64): i64 { let a = Node.V1(k); return a.extract(V1); }", "ir_enum_values");
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(f->stackObjects.size(), size_t{1}); // `a` itself, no temporary
    bool checked = false;
    for (const auto &in : f->body)
        if (in.op == Op::Call && in.label == "__fractal_extract_error") checked = true;
    CHECK(checked);
    CHECK(findFunction(program, "__fractal_extract_error") != nullptr);
}

TEST_CASE("ir: a match on an enum with values compares its tag") {
    auto program = buildIR("enum Node { V1(i64), V2(i64), Empty } "
                           "fn f(n: Node): i32 { match n { V1 => return 1; V2 => return 2; Empty => return 3; } }",
                           "ir_match_tag");
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    size_t compares = 0;
    for (const auto &in : f->body)
        if (in.op == Op::Compare) {
            compares++;
            CHECK(in.a.size == Size::DWord); // the 4-byte tag
        }
    CHECK_EQ(compares, size_t{3});
}

// -- Bytes ----------------------------------------------------------------------

TEST_CASE("ir: unsigned values widen with zeros, signed ones with the sign") {
    auto program = buildIR("fn f(a: u8, b: i8): i64 { let x: i64 = a; let y: i64 = b; return x + y; }", "ir_widen");
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(countOps(*f, Op::ZeroExtend), size_t{1});
    CHECK_EQ(countOps(*f, Op::SignExtend), size_t{1});
}

TEST_CASE("ir: indexing a string loads one byte") {
    auto program = buildIR("fn f(s: str, i: i64): u8 { return s[i]; }", "ir_string_index");
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    bool byteLoad = false;
    for (const auto &in : f->body)
        if (in.op == Op::Load && in.dst.size == Size::Byte) byteLoad = true;
    CHECK(byteLoad);
    CHECK_EQ(countOps(*f, Op::Mul), size_t{0}); // 1-byte elements: no scaling
}

// -- Floats -------------------------------------------------------------------

TEST_CASE("ir: float arithmetic, comparisons and conversions have their own operations") {
    auto program = buildIR("fn f(a: f64, n: i32): i64 { let b = a * 2.0 + n; if b > 1.0 => return i64(-b); return 0; }",
                           "ir_floats");
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(countOps(*f, Op::FMul), size_t{1});
    CHECK_EQ(countOps(*f, Op::FAdd), size_t{1});
    CHECK_EQ(countOps(*f, Op::IntToFloat), size_t{1});
    CHECK_EQ(countOps(*f, Op::FCompare), size_t{1});
    CHECK_EQ(countOps(*f, Op::FNegate), size_t{1});
    CHECK_EQ(countOps(*f, Op::FloatToInt), size_t{1});
    CHECK_EQ(countOps(*f, Op::Compare), size_t{0});
}

TEST_CASE("ir: C calls mark float arguments and results") {
    auto program = buildIR("@external fn pow(x: f64, y: f64): f64; @external fn printf(f: str, ...): i32; "
                           "fn f(a: f64): f64 { printf(\"%f %d\", a, 1); return pow(a, 2.0); }", "ir_float_calls");
    const auto *f = findFunction(program, "f");
    REQUIRE(f != nullptr);
    for (const auto &in : f->body) {
        if (in.op != Op::Call) continue;
        if (in.label == "pow") {
            CHECK(in.argFloat == (std::vector<bool>{true, true}));
            CHECK(in.floatResult);
        } else if (in.label == "printf") {
            CHECK(in.argFloat == (std::vector<bool>{false, true, false}));
            CHECK(!in.floatResult);
        }
    }
}

// -- Generics -----------------------------------------------------------------

TEST_CASE("ir: instances are functions named after their types; unused methods are left out") {
    auto program = buildIR("class Box<T> { public value: T; public get(): T { return value; } public twice(): T { return value + value; } }"
                           " fn max<T>(a: T, b: T): T { if a > b => return a; return b; }"
                           " fn f(): i64 { let b: Box<i64>; b.value = 3; return b.get() + max(1, 2) + max(i64(1), 2); }",
                           "ir_generics");
    CHECK(findFunction(program, "Box<i64>.get") != nullptr);
    CHECK(findFunction(program, "Box<i64>.twice") == nullptr); // never called
    CHECK(findFunction(program, "max<i32>") != nullptr);
    CHECK(findFunction(program, "max<i64>") != nullptr);
}
