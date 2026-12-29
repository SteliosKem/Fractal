// test_optimizer.cpp
// Tests for the IR optimizer: each optimization on a small function, and a
// structural check of the optimized IR of every program in Tests/programs.
// (test_e2e.cpp runs programs with and without it.)

#include "test_framework.h"

#include "Analysis/SemanticAnalyzer.h"
#include "Error/Error.h"
#include "IR/Flow.h"
#include "IR/IRBuilder.h"
#include "IR/Optimizer.h"
#include "Lexer/Lexer.h"
#include "Parser/CombineFiles.h"
#include "Parser/Parser.h"
#include "Utilities.h"

#include <filesystem>
#include <set>

#ifndef FRACTAL_TEST_PROGRAMS_DIR
#define FRACTAL_TEST_PROGRAMS_DIR "."
#endif

namespace {

using namespace Fractal::IR;

Program optimizeFile(const std::filesystem::path &path) {
    Fractal::ErrorHandler eh;
    Fractal::Lexer lexer(&eh);
    Fractal::Parser parser(&eh);
    if (!lexer.analyze(path) || !parser.parse(lexer.getTokenList())) return {};
    std::vector<Fractal::ProgramFile> files;
    files.push_back(std::move(parser.program()));
    files.back().sourcePath = path;
    Fractal::ProgramFile program;
    Fractal::SemanticAnalyzer analyzer(&eh);
    if (!Fractal::combineFiles(files, 0, program, &eh) || !analyzer.analyze(&program)) return {};
    Fractal::IRBuilder builder(&eh);
    Program ir = builder.build(program);
    optimize(ir);
    return ir;
}

// The optimized IR of `definitions` (without a main, so nothing is dropped).
Program optimized(const std::string &definitions) {
    auto path = std::filesystem::temp_directory_path() / "fractal_opttest.frc";
    Fractal::writeFile("<define>\n" + definitions + "\n<!define>\n", path);
    Program program = optimizeFile(path);
    std::error_code ec;
    std::filesystem::remove(path, ec);
    return program;
}

const Function *find(const Program &p, const std::string &name) {
    for (const auto &f : p.functions)
        if (f.name == name) return &f;
    return nullptr;
}

int count(const Function &f, Op op) {
    int n = 0;
    for (const auto &in : f.body) n += in.op == op;
    return n;
}

// The function is just `return <value>`.
bool returnsConstant(const Function *f, int64_t value) {
    return f && f->body.size() == 1 && f->body[0].op == Op::Return && f->body[0].a.isConstant()
        && f->body[0].a.constant == value;
}

// Instructions inside a loop (between a label and a jump back to it).
std::vector<Instruction> loopBody(const Function &f) {
    for (size_t j = 0; j < f.body.size(); j++)
        for (size_t i = 0; i < j; i++)
            if ((f.body[j].op == Op::Jump || isBranch(f.body[j].op)) && f.body[i].op == Op::Label
                && f.body[i].label == f.body[j].label)
                return {f.body.begin() + (long)i, f.body.begin() + (long)j + 1};
    return {};
}

} // namespace

TEST_CASE("optimizer: every program's IR stays well formed") {
    int functions = 0;
    for (const auto &entry : std::filesystem::directory_iterator(FRACTAL_TEST_PROGRAMS_DIR)) {
        if (entry.path().extension() != ".frc") continue;
        Program program = optimizeFile(entry.path());
        for (const auto &f : program.functions) {
            functions++;
            std::set<std::string> labels, targets;
            bool ok = !f.body.empty() && endsPath(f.body.back());
            auto check = [&](const Value &v) {
                if (v.isTemp()) ok = ok && v.id < f.temps.size() && v.size == f.temps[v.id].size;
                if (v.kind == ValueKind::StackObject)
                    ok = ok && v.id < f.stackObjects.size() && v.offset >= 0
                      && v.offset + (int64_t)v.size <= f.stackObjects[v.id];
            };
            for (const auto &in : f.body) {
                if (in.op == Op::Label) ok = ok && labels.insert(in.label).second;
                if (in.op == Op::Jump || isBranch(in.op)) targets.insert(in.label);
                forEachRead(in, check);
                check(in.dst);
                check(in.dst2);
                if (in.op == Op::Copy) ok = ok && in.a.size == in.dst.size;
                ok = ok && (in.scale == 1 || in.scale == 2 || in.scale == 4 || in.scale == 8);
            }
            for (const auto &target : targets) ok = ok && labels.count(target);
            if (!ok) std::cerr << "    " << entry.path().filename() << ": " << f.name << "\n";
            CHECK(ok);
        }
    }
    CHECK(functions > 50);
}

TEST_CASE("optimizer: constants fold through variables, branches and calls") {
    auto p = optimized("const N: i32 = 6;\n"
                       "fn square(x: i32): i32 { return x * x; }\n"
                       "fn f(): i32 { let a = N + 1; if a > 10 => return 1; return square(a) - a % 4; }\n"
                       "fn g(): i32 { let i = 0; if 1.5 * 2.0 == 3.0 and !(i > 0) => return i32(u8(300)); return 0; }");
    CHECK(returnsConstant(find(p, "f"), 46));
    CHECK(returnsConstant(find(p, "g"), 44));
}

TEST_CASE("optimizer: unsigned constants fold as unsigned") {
    auto p = optimized("fn f(): i32 { let a: u32 = u32(4000000000); return i32(a / 2 > a >> 2) + i32(a % 7); }");
    CHECK(returnsConstant(find(p, "f"), 1 + (int)(4000000000u % 7)));
}

TEST_CASE("optimizer: repeated computations and loads happen once") {
    auto p = optimized("fn f(p: (i32), a: i32, b: i32): i32 { return (a * b + @p) - (b * a - @p); }");
    const Function *f = find(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(count(*f, Op::Mul), 1);
    CHECK_EQ(count(*f, Op::Load), 1);
}

TEST_CASE("optimizer: a store through a pointer is seen by later loads") {
    auto p = optimized("fn f(p: (i32), q: (i32)): i32 { let a = @p; @q = 5; return a + @p; }\n"
                       "fn g(p: (i32)): i32 { @p = 5; return @p; }");
    CHECK_EQ(count(*find(p, "f"), Op::Load), 2); // q may be p
    CHECK_EQ(count(*find(p, "g"), Op::Load), 0);
}

TEST_CASE("optimizer: small objects and their methods dissolve into registers") {
    auto p = optimized("class V { public x: f64; public y: f64;\n"
                       "  public dot(o: V): f64 { return x * o.x + y * o.y; } }\n"
                       "fn add(a: V, b: V): V { return V { x: a.x + b.x, y: a.y + b.y }; }\n"
                       "fn f(a: f64, b: f64): f64 { let v = V { x: a, y: b }; return add(v, v).dot(v); }");
    const Function *f = find(p, "f");
    REQUIRE(f != nullptr);
    CHECK_EQ(count(*f, Op::Call) + count(*f, Op::Load) + count(*f, Op::Store) + count(*f, Op::AddressOf), 0);
    for (const auto &in : f->body) CHECK(in.dst.kind != ValueKind::StackObject);
}

TEST_CASE("optimizer: a loop tests at the bottom and computes invariants before it") {
    auto p = optimized("fn f(a: (i32), n: i32, k: i32): i32 { let s = 0; let i = 0;\n"
                       "  while i < n => { s += a[i] * (k * k + 1); i += 1; } return s; }");
    const Function *f = find(p, "f");
    REQUIRE(f != nullptr);
    auto loop = loopBody(*f);
    REQUIRE(!loop.empty());
    CHECK(isBranch(loop.back().op));
    int multiplications = 0, jumps = 0;
    for (const auto &in : loop) {
        multiplications += in.op == Op::Mul;
        jumps += in.op == Op::Jump || isBranch(in.op);
        if (in.op == Op::Load) CHECK_EQ(in.scale, int64_t{4}); // a + i * 4
    }
    CHECK_EQ(multiplications, 1); // k * k moved out
    CHECK_EQ(jumps, 1);
}

TEST_CASE("optimizer: a division in a loop stays where it is guarded") {
    auto p = optimized("fn f(n: i32, a: i32, b: i32): i32 { let s = 0; let i = 0;\n"
                       "  while i < n => { if b != 0 => s += a / b; i += 1; } return s; }");
    auto loop = loopBody(*find(p, "f"));
    int divisions = 0;
    for (const auto &in : loop) divisions += in.op == Op::Div;
    CHECK_EQ(divisions, 1);
}

TEST_CASE("optimizer: tail recursion becomes a loop") {
    auto p = optimized("fn gcd(a: i32, b: i32): i32 { if b == 0 => return a; return gcd(b, a % b); }\n"
                       "fn fact(n: i32): i32 { if n < 2 => return 1; return n * fact(n - 1); }\n"
                       "fn keeps(n: i32): i32 { let x = n; let p = &x; if n == 0 => return @p; return keeps(n - 1); }");
    CHECK_EQ(count(*find(p, "gcd"), Op::Call), 0);
    CHECK_EQ(count(*find(p, "fact"), Op::Call), 1); // multiplies afterwards
}

TEST_CASE("optimizer: division by powers of two") {
    auto p = optimized("fn f(a: u32): u32 { return a / 8 + a % 16; }\n"
                       "fn even(a: i32): bool { return a % 2 == 0; }");
    const Function *f = find(p, "f");
    CHECK_EQ(count(*f, Op::UDiv) + count(*f, Op::UMod), 0);
    CHECK_EQ(count(*f, Op::UShiftRight) + count(*f, Op::BitAnd), 2);
    CHECK_EQ(count(*find(p, "even"), Op::Mod), 0);
}

TEST_CASE("optimizer: a failed bounds check is out of the way") {
    auto p = optimized("fn f(a: [i32], i: i64): i32 { return a[i] + a[i]; }");
    const Function *f = find(p, "f");
    REQUIRE(f != nullptr);
    int checks = 0, returned = -1, handler = -1;
    for (size_t i = 0; i < f->body.size(); i++) {
        checks += isBranch(f->body[i].op);
        if (f->body[i].op == Op::Return) returned = (int)i;
        if (f->body[i].op == Op::Call) handler = (int)i;
    }
    CHECK_EQ(checks, 1); // the second access can't fail
    CHECK(returned >= 0 && handler > returned);
}

TEST_CASE("optimizer: without a use, only calls and stores remain") {
    auto p = optimized("let g: i32 = 0;\nfn h(): i32 { g += 1; return g; }\n"
                       "fn f(a: i32): i32 { let x = a * 3; let y: [i32, 4]; y[1] = x; h(); return 7; }");
    const Function *f = find(p, "f");
    REQUIRE(f != nullptr);
    for (const auto &in : f->body)
        CHECK(in.op == Op::Return || in.a.kind == ValueKind::Global || in.dst.kind == ValueKind::Global
              || in.op == Op::Add);
}
