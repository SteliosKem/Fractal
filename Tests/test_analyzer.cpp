// test_analyzer.cpp
// Unit tests for Fractal::SemanticAnalyzer. Each test lexes + parses a small
// source and runs semantic analysis, then asserts on the error/warning state.

#include <cstring>
#include <map>
#include "test_framework.h"

#include "Analysis/SemanticAnalyzer.h"
#include "Error/Error.h"
#include "Lexer/Lexer.h"
#include "Parser/CombineFiles.h"
#include "Parser/Parser.h"
#include "Utilities.h"

#include <filesystem>

namespace {

struct AnalyzeResult {
    bool parseOk;
    bool analyzeOk;
    Fractal::ErrorHandler eh;
    Fractal::ProgramFile program; // copy; analyzer only needs the pointer
};

// Runs lex + parse + analyze on `source`. Returns parse/analyze success flags
// and the error handler so tests can inspect reported errors.
std::shared_ptr<AnalyzeResult> analyze(const std::string &source,
                                       const std::string &name = "anon") {
    auto r = std::make_shared<AnalyzeResult>();
    auto path = std::filesystem::temp_directory_path() / ("fractal_anatest_" + name + ".frc");
    Fractal::writeFile(source, path);

    Fractal::Lexer lexer(&r->eh);
    if (!lexer.analyze(path)) {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        r->parseOk = false;
        r->analyzeOk = false;
        return r;
    }

    Fractal::Parser parser(&r->eh);
    r->parseOk = parser.parse(lexer.getTokenList());
    if (!r->parseOk) {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        r->analyzeOk = false;
        return r;
    }

    // As in the compiler: the file's top-level code becomes `main`.
    std::vector<Fractal::ProgramFile> files;
    files.push_back(std::move(parser.program()));
    files.back().sourcePath = path;
    if (!Fractal::combineFiles(files, 0, r->program, &r->eh)) {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        r->analyzeOk = false;
        return r;
    }
    Fractal::SemanticAnalyzer sema(&r->eh);
    r->analyzeOk = sema.analyze(&r->program);

    std::error_code ec;
    std::filesystem::remove(path, ec);
    return r;
}

std::string firstError(const AnalyzeResult &r) {
    return r.eh.errors().empty() ? "" : r.eh.errors()[0].message;
}

} // namespace

TEST_CASE("analyzer: simple valid function passes") {
    auto r = analyze("<define> fn main(): i32 { return 1; } <!define>", "ok_simple");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
    CHECK(!r->eh.hasErrors());
}

TEST_CASE("analyzer: arithmetic with consistent types passes") {
    auto r = analyze(
        "<define> fn main(): i32 { let x: i32 = 1 + 2 * 3; return x; } <!define>",
        "arith");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: undefined identifier reports an error") {
    auto r = analyze("<define> fn main(): i32 { return missing; } <!define>", "undef");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
    CHECK(r->eh.hasErrors());
}

TEST_CASE("analyzer: duplicate function definition reports an error") {
    auto r = analyze(
        "<define> fn dup(): i32 { return 1; } fn dup(): i32 { return 2; } <!define>",
        "dup_fn");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
    CHECK(r->eh.hasErrors());
}

TEST_CASE("analyzer: call with wrong argument count reports an error") {
    auto r = analyze(
        "<define> fn add(a: i32, b: i32): i32 { return a + b; }\n"
        "fn main(): i32 { return add(1); } <!define>",
        "argcount");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
    CHECK(r->eh.hasErrors());
}

TEST_CASE("analyzer: break outside loop reports an error") {
    auto r = analyze("<define> fn main(): i32 { break; return 0; } <!define>", "break_out");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
    CHECK(r->eh.hasErrors());
}

TEST_CASE("analyzer: continue outside loop reports an error") {
    auto r = analyze("<define> fn main(): i32 { continue; return 0; } <!define>", "cont_out");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
    CHECK(r->eh.hasErrors());
}

// Top-level code is the body of `main`, so `return` there sets the exit code.
TEST_CASE("analyzer: return in top-level code returns from main") {
    auto r = analyze("return 1;", "ret_out");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
    CHECK(!r->eh.hasErrors());
}

TEST_CASE("analyzer: while inside function with break is OK") {
    auto r = analyze(
        "<define> fn main(): i32 { while 1 == 1 => { break; } return 0; } <!define>",
        "while_break");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: function call with matching argument types passes") {
    auto r = analyze(
        "<define>\n"
        "fn add(a: i32, b: i32): i32 { return a + b; }\n"
        "fn main(): i32 { return add(1, 2); }\n"
        "<!define>",
        "call_ok");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: integer literal infers as I32") {
    auto r = analyze(
        "<define> fn main(): i32 { let x: i32 = 5; return x; } <!define>",
        "int_infer");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
    // The variable's resolved type lives on the AST after analyze; just
    // confirm no errors were reported, which is the user-visible behaviour.
    CHECK(!r->eh.hasErrors());
}

// Smoke regression for critical bug #6: the assignment type-check used to be
// a self-cast (right side cast to its own type), so a type-mismatched
// assignment was silently accepted. With the fix in place, an i64-valued
// expression assigned to an i32 lvalue should pass via widening (i32→i64) and
// the reverse should also be allowed by the existing num-promotion rules.
// Here we just confirm the call site is exercised and produces no spurious
// error on a self-consistent assignment.
TEST_CASE("analyzer: assignment to same-typed variable analyzes cleanly") {
    auto r = analyze(
        "<define> fn main(): i32 { let x: i32 = 0; x = 5; return x; } <!define>",
        "assign_ok");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
    CHECK(!r->eh.hasErrors());
}

// -- Regression tests for the semantic rules added with the bug-fix pass ----

TEST_CASE("analyzer: const variable cannot be assigned") {
    auto r = analyze("<define> fn main(): i32 { const x: i32 = 1; x = 2; return x; } <!define>", "rule_0");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: const variable must be initialized") {
    auto r = analyze("<define> fn main(): i32 { const x: i32; return 0; } <!define>", "rule_1");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: assigning to a call result is an error") {
    auto r = analyze("<define> fn f(): i32 { return 1; } fn main(): i32 { f() = 3; return 0; } <!define>", "rule_2");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: missing return on some path is an error") {
    auto r = analyze("<define> fn f(x: i32): i32 { if x > 0 => return 1; } fn main(): i32 { return f(1); } <!define>", "rule_3");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: if/else returning on both paths is OK") {
    auto r = analyze("<define> fn f(x: i32): i32 { if x > 0 => return 1; else return 2; } fn main(): i32 { return f(1); } <!define>", "rule_4");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: loop without break counts as returning") {
    auto r = analyze("<define> fn main(): i32 { let i: i32 = 0; loop { i = i + 1; if i == 5 => return i; } } <!define>", "rule_5");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: loop with break does not count as returning") {
    auto r = analyze("<define> fn main(): i32 { loop { break; } } <!define>", "rule_6");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: function may be called before its definition") {
    auto r = analyze("<define> fn main(): i32 { return later(); } fn later(): i32 { return 5; } <!define>", "rule_7");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: unknown type name is an error") {
    auto r = analyze("<define> fn main(): i32 { let x: Foo; return 0; } <!define>", "rule_8");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: class name is a known type") {
    auto r = analyze("<define> class Foo { } fn main(): i32 { let p: (Foo) = &null; return 0; } <!define>", "rule_9");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: pointer + integer is allowed") {
    auto r = analyze("<define> fn main(): i32 { let a: i32 = 1; let p: (i32) = &a; let q: (i32) = p + 1; return 0; } <!define>", "rule_10");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: pointer + pointer is an error") {
    auto r = analyze("<define> fn main(): i32 { let a: i32 = 1; let p: (i32) = &a; let q: (i32) = p + p; return 0; } <!define>", "rule_11");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: pointer - pointer gives i64") {
    auto r = analyze("<define> fn main(): i32 { let a: i32 = 1; let p: (i32) = &a; let d: i64 = p - p; return 0; } <!define>", "rule_12");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: pointers of different types cannot be compared") {
    auto r = analyze("<define> fn main(): i32 { let a: i32 = 1; let b: i64 = 2; let p: (i32) = &a; let q: (i64) = &b; if p == q => return 1; return 0; } <!define>", "rule_13");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: null pointer converts to any pointer") {
    auto r = analyze("<define> fn main(): i32 { let p: (i64) = &null; if p == &null => return 1; return 0; } <!define>", "rule_14");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: string arithmetic is an error") {
    auto r = analyze("<define> fn main(): i32 { let s: str = \"a\" + \"b\"; return 0; } <!define>", "rule_15");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: string condition is an error") {
    auto r = analyze("<define> fn main(): i32 { if \"s\" => return 1; return 0; } <!define>", "rule_16");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: unary minus on a string is an error") {
    auto r = analyze("<define> fn main(): i32 { let s: str = \"x\"; let t: str = -s; return 0; } <!define>", "rule_17");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: global initializer must be constant") {
    auto r = analyze("<define> fn f(): i32 { return 1; } let g: i32 = f(); fn main(): i32 { return g; } <!define>", "rule_18");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: global with constant initializer is OK") {
    auto r = analyze("<define> let g: i32 = -3; fn main(): i32 { return g; } <!define>", "rule_19");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: external variable cannot have an initializer") {
    auto r = analyze("<define> @external let errno: i32 = 1; fn main(): i32 { return 0; } <!define>", "rule_20");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: top-level code becomes main") {
    auto r = analyze("let x: i32 = 1; return x;", "toplevel_main");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
    CHECK_EQ(r->eh.warningCount(), (size_t)0);
    REQUIRE(r->program.definitions.size() == 1);
    CHECK(r->program.definitions[0]->getName() == "main");
}

TEST_CASE("analyzer: top-level main may use return; and fall off its end") {
    auto r = analyze("let x: i32 = 1; if x == 1 => return; x = 2;", "toplevel_bare");
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: top-level main must return an integer") {
    auto r = analyze("return \"s\";", "toplevel_str");
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: top-level code and fn main cannot both exist") {
    auto r = analyze("<define> fn main(): i32 { return 0; } <!define> return 1;", "two_mains");
    CHECK(!r->analyzeOk);
    REQUIRE(r->eh.errorCount() == 1);
    const auto &error = r->eh.errors()[0];
    CHECK(error.message.find("'main' is already the top-level code") != std::string::npos);
    REQUIRE(error.notes.size() == 1);
    CHECK_EQ(error.notes[0].position.line, (uint32_t)1);
}

TEST_CASE("analyzer: a class defined twice is an error pointing at the first") {
    auto r = analyze("<define>\nclass A { public x: i32; }\nclass A { public y: i32; }\n<!define>\nreturn 0;",
                     "dup_class");
    CHECK(!r->analyzeOk);
    REQUIRE(r->eh.errorCount() == 1);
    const auto &error = r->eh.errors()[0];
    CHECK(error.message == "Class 'A' is already defined");
    CHECK_EQ(error.position.line, (uint32_t)3);
    REQUIRE(error.notes.size() == 1);
    CHECK_EQ(error.notes[0].position.line, (uint32_t)2);
}

TEST_CASE("analyzer: a function cannot share its name with a class, in either order") {
    for (const char *src : {
             "<define>\nclass A { public x: i32; }\nfn A(): i32 { return 1; }\n<!define>\nreturn 0;",
             "<define>\nfn A(): i32 { return 1; }\nclass A { public x: i32; }\n<!define>\nreturn 0;"}) {
        auto r = analyze(src, "class_fn_clash");
        CHECK(!r->analyzeOk);
        REQUIRE(r->eh.errorCount() == 1);
        const auto &error = r->eh.errors()[0];
        CHECK(error.message == "Function 'A' has the same name as a class");
        REQUIRE(error.notes.size() == 1);
        CHECK(error.notes[0].message == "Class 'A' is defined here");
    }
}

TEST_CASE("analyzer: an external function cannot share its name with a class") {
    auto r = analyze("<define>\nclass puts { public x: i32; }\n<!define>\n"
                     "<external>\nfn puts(s: str): i32;\n<!external>\nreturn 0;",
                     "class_external_clash");
    CHECK(!r->analyzeOk);
    CHECK(r->eh.errors()[0].message == "Function 'puts' has the same name as a class");
}

TEST_CASE("analyzer: a global variable cannot share its name with a class") {
    auto r = analyze("<define>\nconst A: i32 = 1;\nclass A { public x: i32; }\n<!define>\nreturn 0;",
                     "class_global_clash");
    CHECK(!r->analyzeOk);
    REQUIRE(r->eh.errorCount() == 1);
    CHECK(r->eh.errors()[0].message == "Global variable 'A' has the same name as a class");
}

TEST_CASE("analyzer: distinct class names are accepted") {
    auto r = analyze("<define>\nclass A { public x: i32; }\nclass B { public x: (A); }\n<!define>\nreturn 0;",
                     "distinct_classes");
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: the main file cannot have expects") {
    auto r = analyze("expects(a: i32); return a;", "main_expects");
    CHECK(!r->analyzeOk);
    CHECK(r->eh.errors()[0].message.find("cannot have 'expects'") != std::string::npos);
}

// -- Diagnostics: locations and recovery -----------------------------------

// Every diagnostic produced for a source file must point into that file.
// Each program below triggers a different error message.
TEST_CASE("analyzer: every error from a source file has a location") {
    const char *programs[] = {
        "fn main(): i32 { let a = [1, \"x\"]; return 0; }",
        "fn main(): i32 { let s: str = \"a\"; return s * 2; }",
        "fn main(): i32 { let s: str = \"a\"; let t: str = -s; return 0; }",
        "fn main(): i32 { return missing + 1; }",
        "fn main(): i32 { let x: i32 = 1; return x(); }",
        "fn f(a: i32): i32 { return a; } fn main(): i32 { return f(1, 2); }",
        "fn f(a: i32): i32 { return a; } fn main(): i32 { return f(\"s\"); }",
        "fn main(): i32 { 1 = 2; return 0; }",
        "fn main(): i32 { let x: i32 = 0; x = \"s\"; return 0; }",
        "fn main(): i32 { let x: i32 = 0; x.y = 1; return 0; }",
        "fn main(): i32 { let x: i32 = 0; return @x; }",
        "fn main(): i32 { let p: (i32) = &(1 + 2); return 0; }",
        "fn main(): i32 { let x: i32 = 0; return x[0]; }",
        "fn main(): i32 { break; return 0; }",
        "fn main(): i32 { return \"s\"; }",
        "fn f(a: i32, a: i32): i32 { return a; } fn main(): i32 { return 0; }",
        "fn f(): i32 { return 1; } fn f(): i32 { return 2; } fn main(): i32 { return 0; }",
        "fn main(): i32 { let x: i32 = \"s\"; return 0; }",
        "fn main(): i32 { let x: i32 = 1; let x: i32 = 2; return 0; }",
        "let g: i32 = 1; let g: i32 = 2; fn main(): i32 { return 0; }",
        "fn main(): i32 { while \"s\" => { } return 0; }",
        "fn main(): i32 { let a: i32 = 1; let p: (i32) = &a; if p == 1 => return 1; return 0; }",
        "fn main(): i32 { const x: i32 = 1; x = 2; return x; }",
        "fn f(): i32 { } fn main(): i32 { return 0; }",
        "fn main(): i32 { let x: Foo; return 0; }",
        "fn main(): i32 { let a: i32 = 1; let p: (i32) = &a; let q = p * 2; return 0; }",
        "fn f(): i32 { return 1; } let g: i32 = f(); fn main(): i32 { return g; }",
        "fn main(): i32 { let x; return 0; }",
        "fn main(): i32 { if 1 return 1; return 0; }",
        "fn main(): i32 { return 1.2.3; }",
    };
    int index = 0;
    for (const char *program : programs) {
        auto r = analyze(std::string("<define> ") + program + " <!define>",
                         "located_" + std::to_string(index++));
        CHECK(r->eh.hasErrors());
        for (const auto &error : r->eh.errors()) {
            if (error.position.sourceFilePath.empty())
                std::cerr << "    no location: " << error.message << "\n";
            CHECK(!error.position.sourceFilePath.empty());
            CHECK(error.position.line > 0);
        }
    }
}

TEST_CASE("analyzer: keeps going after an error and reports each broken function") {
    auto r = analyze(
        "<define>\n"
        "let g: i32 = \"bad\";\n"
        "fn a(): i32 { return missing; }\n"
        "fn b(): i32 { return g + \"s\"; }\n"
        "fn main(): i32 { let x: i32 = 1; return x; }\n"
        "<!define>",
        "recover_multi");
    CHECK(!r->analyzeOk);
    // One error per broken definition; using the broken global `g` in b()
    // must not add an "Undefined name 'g'" follow-up error.
    CHECK_EQ(r->eh.errorCount(), size_t{3});
}

TEST_CASE("analyzer: argument type error points at the argument") {
    std::string src = "<define> fn f(a: i32): i32 { return a; } "
                      "fn main(): i32 { return f(\"s\"); } <!define>";
    auto r = analyze(src, "arg_pos");
    REQUIRE_EQ(r->eh.errorCount(), size_t{1});
    CHECK_EQ(r->eh.errors()[0].position.startIndex, (uint32_t)src.find("\"s\""));
}

TEST_CASE("analyzer: type names in messages match the source syntax") {
    auto r = analyze("<define> fn main(): i32 { let x: i32 = \"s\"; return 0; } <!define>",
                     "type_names");
    REQUIRE_EQ(r->eh.errorCount(), size_t{1});
    CHECK(r->eh.errors()[0].message.find("'str'") != std::string::npos);
}

// -- Arrays and indexing ----------------------------------------------------

TEST_CASE("analyzer: array: constant index out of bounds") {
    auto r = analyze("<define> fn main(): i32 { let a: [i32, 3] = [1, 2, 3]; return a[3]; } <!define>", "array_rule_0");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: array: negative constant index") {
    auto r = analyze("<define> fn main(): i32 { let a: [i32, 3] = [1, 2, 3]; return a[-1]; } <!define>", "array_rule_1");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: array: index must be an integer") {
    auto r = analyze("<define> fn main(): i32 { let a: [i32, 3] = [1, 2, 3]; return a[\"x\"]; } <!define>", "array_rule_2");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: array: only arrays and pointers can be indexed") {
    auto r = analyze("<define> fn main(): i32 { let x: i32 = 1; return x[0]; } <!define>", "array_rule_3");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: array: pointer can be indexed") {
    auto r = analyze("<define> fn main(): i32 { let a: i32 = 1; let p: (i32) = &a; return p[0]; } <!define>", "array_rule_4");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: array: copied when its size is known") {
    CHECK(analyze("let a: [i32, 2] = [1, 2]; let b = a; return b[0];", "array_rule_5")->analyzeOk);
    CHECK(analyze("let a: [i32, 2] = [1, 2]; let b: [i32, 2] = [3, 4]; a = b; a = [5, 6]; return 0;",
                  "array_rule_6")->analyzeOk);
    CHECK(firstError(*analyze("let a: [i32, 2] = [1, 2]; let b: [i32, 3] = [3, 4, 5]; a = b; return 0;",
                              "array_assign_sizes")) == "Cannot assign expression of type '[i32, 3]' to variable of type '[i32, 2]'");
    CHECK(!analyze("let a: [i32, 2] = [1, 2]; a = [1, 2, 3]; return 0;", "array_assign_literal_size")->analyzeOk);
    auto runtime = analyze("<define>\nfn f(a: [i32]): i32 { let b = a; return 0; }\n<!define>\nreturn 0;",
                           "array_copy_runtime_size");
    CHECK(firstError(*runtime).find("only known at run time") != std::string::npos);
    auto assignRuntime = analyze("<define>\nfn f(a: [i32], b: [i32, 2]) { b = a; }\n<!define>\nreturn 0;",
                                 "array_assign_runtime_size");
    CHECK(firstError(*assignRuntime).find("only known at run time") != std::string::npos);
}

TEST_CASE("analyzer: array: literal size must match") {
    auto r = analyze("<define> fn main(): i32 { let a: [i32, 3] = [1, 2]; return 0; } <!define>", "array_rule_7");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: array: element type must convert") {
    auto r = analyze("<define> fn main(): i32 { let a: [i32, 2] = [1, \"x\"]; return 0; } <!define>", "array_rule_8");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: array: inferred literal needs one element type") {
    auto r = analyze("<define> fn main(): i32 { let a = [1, \"x\"]; return 0; } <!define>", "array_rule_9");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: array: parameters can be arrays") {
    auto r = analyze("<define> fn f(a: [i32, 3]): i32 { return 0; } fn main(): i32 { return 0; } <!define>", "array_rule_10");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: array: functions cannot return arrays") {
    auto r = analyze("<define> fn f(): [i32, 3] { return 0; } fn main(): i32 { return 0; } <!define>", "array_rule_11");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: array: unsized array needs an initializer") {
    auto r = analyze("<define> fn main(): i32 { let a: [i32]; return 0; } <!define>", "array_rule_12");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: array: unsized array takes the literal's size") {
    auto r = analyze("<define> fn main(): i32 { let a: [i32] = [4, 5, 6]; return a[2]; } <!define>", "array_rule_13");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: array: literal outside an initializer") {
    // As a whole call argument it's allowed (built for the call)...
    auto r = analyze("<define> fn f(p: (i32)): i32 { return 0; } fn main(): i32 { return f([1, 2]); } <!define>", "array_rule_14");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
    // ...but not inside other expressions.
    auto inside = analyze("<define> fn main(): i32 { let n = 1 + [1, 2]; return 0; } <!define>", "array_rule_14b");
    CHECK(!inside->analyzeOk);
}

TEST_CASE("analyzer: array: converts to a pointer to its element type") {
    auto r = analyze("<define> fn f(p: (i32)): i32 { return p[0]; } fn main(): i32 { let a: [i32, 2] = [1, 2]; return f(a); } <!define>", "array_rule_15");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: array: does not convert to a different pointer type") {
    auto r = analyze("<define> fn f(p: (i64)): i32 { return 0; } fn main(): i32 { let a: [i32, 2] = [1, 2]; return f(a); } <!define>", "array_rule_16");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: array: global initializer must be constant") {
    auto r = analyze("<define> fn g(): i32 { return 1; } let a: [i32, 2] = [1, g()]; fn main(): i32 { return 0; } <!define>", "array_rule_17");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: array: rows of a 2D array must be literals") {
    auto r = analyze("<define> fn main(): i32 { let m: [[i32, 2], 2] = [1, 2]; return 0; } <!define>", "array_rule_18");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: a rejected array parameter is reported once") {
    auto r = analyze("<define> fn f(a: [[i32]]): i32 { return 0; } fn main(): i32 { return 0; } <!define>",
                     "array_param_once");
    CHECK_EQ(r->eh.errorCount(), size_t{1});
}

// -- Array parameters and .size --------------------------------------------

TEST_CASE("analyzer: array parameter: any length passes to [T]") {
    auto r = analyze("<define> fn f(a: [i32]): i64 { return a.size; } fn main(): i32 { let x: [i32, 2] = [1, 2]; let y: [i32, 5]; let n: i64 = f(x) + f(y); return 0; } <!define>", "array_param_0");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: array parameter: element type must match") {
    auto r = analyze("<define> fn f(a: [i64]): i32 { return 0; } fn main(): i32 { let x: [i32, 2] = [1, 2]; return f(x); } <!define>", "array_param_1");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: array parameter: [T, N] needs exactly N elements") {
    auto r = analyze("<define> fn f(a: [i32, 3]): i32 { return 0; } fn main(): i32 { let x: [i32, 4] = [1, 2, 3, 4]; return f(x); } <!define>", "array_param_2");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: array parameter: [T] does not pass to [T, N]") {
    auto r = analyze("<define> fn g(a: [i32, 3]): i32 { return 0; } fn f(a: [i32]): i32 { return g(a); } fn main(): i32 { return 0; } <!define>", "array_param_3");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: array parameter: [T] passes on to [T]") {
    auto r = analyze("<define> fn g(a: [i32]): i32 { return a[0]; } fn f(a: [i32]): i32 { return g(a); } fn main(): i32 { return 0; } <!define>", "array_param_4");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: array parameter: converts to a pointer") {
    auto r = analyze("<define> fn f(a: [i32]): i32 { let p: (i32) = a; return @p; } fn main(): i32 { return 0; } <!define>", "array_param_5");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: array parameter: cannot take its address") {
    auto r = analyze("<define> fn f(a: [i32]): i32 { let p: ([i32]) = &a; return 0; } fn main(): i32 { return 0; } <!define>", "array_param_6");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: array parameter: element address is fine") {
    auto r = analyze("<define> fn f(a: [i32]): i32 { let p: (i32) = &a[1]; return @p; } fn main(): i32 { return 0; } <!define>", "array_param_7");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: array parameter: cannot be assigned whole") {
    auto r = analyze("<define> fn f(a: [i32], b: [i32]): i32 { a = b; return 0; } fn main(): i32 { return 0; } <!define>", "array_param_8");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: array parameter: constant index checked for [T, N]") {
    auto r = analyze("<define> fn f(a: [i32, 3]): i32 { return a[3]; } fn main(): i32 { return 0; } <!define>", "array_param_9");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: array size: .size works on local arrays") {
    auto r = analyze("<define> fn main(): i32 { let a: [i32, 3] = [1, 2, 3]; let n: i64 = a.size; return 0; } <!define>", "array_param_10");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: array size: is read-only") {
    auto r = analyze("<define> fn main(): i32 { let a: [i32, 3] = [1, 2, 3]; a.size = 4; return 0; } <!define>", "array_param_11");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: array size: arrays have no other members") {
    auto r = analyze("<define> fn main(): i32 { let a: [i32, 3] = [1, 2, 3]; let n: i64 = a.length; return 0; } <!define>", "array_param_12");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: array size: not available on pointers") {
    auto r = analyze("<define> fn main(): i32 { let x: i32 = 1; let p: (i32) = &x; let n: i64 = p.size; return 0; } <!define>", "array_param_13");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: array parameter: inner arrays need a size") {
    auto r = analyze("<define> fn f(m: [[i32]]): i32 { return 0; } fn main(): i32 { return 0; } <!define>", "array_param_14");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: array parameter: functions still cannot return arrays") {
    auto r = analyze("<define> fn f(a: [i32]): [i32] { return a; } fn main(): i32 { return 0; } <!define>", "array_param_15");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

// -- return; -----------------------------------------------------------------

TEST_CASE("analyzer: return: `return;` in a function without a return type") {
    auto r = analyze("<define> fn f(x: i32) { if x < 0 => return; } fn main(): i32 { f(1); return 0; } <!define>", "return_rule_0");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: return: `return;` in a function with a return type") {
    auto r = analyze("<define> fn f(): i32 { return; } fn main(): i32 { return f(); } <!define>", "return_rule_1");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: return: a value from a function without a return type") {
    auto r = analyze("<define> fn f() { return 5; } fn main(): i32 { f(); return 0; } <!define>", "return_rule_2");
    CHECK(r->parseOk);
    CHECK(!r->analyzeOk);
}

TEST_CASE("analyzer: return: `return;` in main without a return type") {
    auto r = analyze("<define> fn main() { return; } <!define>", "return_rule_3");
    CHECK(r->parseOk);
    CHECK(r->analyzeOk);
}

// -- Classes: layouts and fields ------------------------------------------

namespace {
const Fractal::StructLayout *layoutOf(const AnalyzeResult &r, const std::string &name) {
    for (const auto &definition : r.program.definitions)
        if (auto *cls = dynamic_cast<Fractal::ClassDefinition *>(definition.get()))
            if (cls->className == name) return &cls->layout;
    return nullptr;
}

} // namespace

TEST_CASE("analyzer: class layout aligns each field like C") {
    auto r = analyze("<define>\nclass S { public a: i32; public b: i64; public c: i32; }\n"
                     "class T { public s: S; public xs: [i32, 3]; public p: (T); }\n<!define>\nreturn 0;",
                     "layout_basic");
    REQUIRE(r->analyzeOk);
    const auto *s = layoutOf(*r, "S");
    REQUIRE(s != nullptr);
    REQUIRE(s->fields.size() == 3);
    CHECK_EQ(s->fields[0].offset, (int64_t)0);
    CHECK_EQ(s->fields[1].offset, (int64_t)8);
    CHECK_EQ(s->fields[2].offset, (int64_t)16);
    CHECK_EQ(s->size, (int64_t)24);
    CHECK_EQ(s->alignment, (int64_t)8);
    const auto *t = layoutOf(*r, "T");
    REQUIRE(t != nullptr);
    CHECK_EQ(t->fields[1].offset, (int64_t)24); // after S (24 bytes)
    CHECK_EQ(t->fields[2].offset, (int64_t)40); // 12 bytes of i32s, then 8-aligned
    CHECK_EQ(t->size, (int64_t)48);
}

TEST_CASE("analyzer: a class of only i32 fields is 4-aligned") {
    auto r = analyze("<define>\nclass V { public x: i32; public y: i32; public z: i32; }\n<!define>\nreturn 0;",
                     "layout_i32");
    REQUIRE(r->analyzeOk);
    const auto *v = layoutOf(*r, "V");
    REQUIRE(v != nullptr);
    CHECK_EQ(v->size, (int64_t)12);
    CHECK_EQ(v->alignment, (int64_t)4);
}

TEST_CASE("analyzer: layouts do not depend on definition order") {
    auto r = analyze("<define>\nclass Outer { public x: i32; public in: Inner; }\n"
                     "class Inner { public a: i64; }\n<!define>\nreturn 0;",
                     "layout_order");
    REQUIRE(r->analyzeOk);
    const auto *outer = layoutOf(*r, "Outer");
    CHECK_EQ(outer->fields[1].offset, (int64_t)8);
    CHECK_EQ(outer->size, (int64_t)16);
}

TEST_CASE("analyzer: a class cannot contain itself, directly or through another") {
    auto direct = analyze("<define>\nclass A { public a: A; }\n<!define>\nreturn 0;", "self_direct");
    CHECK(!direct->analyzeOk);
    CHECK(firstError(*direct).find("cannot contain itself") != std::string::npos);
    auto mutual = analyze("<define>\nclass A { public b: B; }\nclass B { public a: [A, 2]; }\n<!define>\nreturn 0;",
                          "self_mutual");
    CHECK(!mutual->analyzeOk);
    REQUIRE(mutual->eh.errorCount() == 1);
    auto pointer = analyze("<define>\nclass A { public next: (A); }\n<!define>\nreturn 0;", "self_pointer");
    CHECK(pointer->analyzeOk);
}

TEST_CASE("analyzer: bad fields are reported") {
    auto dup = analyze("<define>\nclass A { public x: i32; public x: i64; }\n<!define>\nreturn 0;", "field_dup");
    CHECK(firstError(*dup) == "Field 'x' is already defined in class 'A'");
    REQUIRE(dup->eh.errors()[0].notes.size() == 1);
    auto unknown = analyze("<define>\nclass A { public x: Nope; }\n<!define>\nreturn 0;", "field_unknown");
    CHECK(firstError(*unknown) == "Unknown type 'Nope'");
    auto open = analyze("<define>\nclass A { public xs: [i32]; }\n<!define>\nreturn 0;", "field_open_array");
    CHECK(firstError(*open).find("needs a size") != std::string::npos);
}

TEST_CASE("analyzer: field access types and errors") {
    const std::string classes = "<define>\nclass P { public x: i32; public y: i64; private id: i32; }\n<!define>\n";
    CHECK(analyze(classes + "let p: P; p.x = 1; let q: (P) = &p; let y: i64 = q->y; return p.x;", "field_ok")->analyzeOk);
    CHECK(firstError(*analyze(classes + "let p: P; return p.z;", "field_missing")) == "Class 'P' has no field 'z'");
    CHECK(firstError(*analyze(classes + "let p: P; return p.id;", "field_private"))
          == "Field 'id' of class 'P' is private; only its methods can use it");
    CHECK(firstError(*analyze(classes + "let p: P; let q: (P) = &p; return q.x;", "dot_on_pointer"))
          .find("use '->'") != std::string::npos);
    CHECK(firstError(*analyze(classes + "let p: P; return p->x;", "arrow_on_object"))
          .find("use '.'") != std::string::npos);
    CHECK(firstError(*analyze(classes + "let n: i32 = 1; return n.x;", "field_of_int")) == "Type 'i32' has no members");
    CHECK(analyze(classes + "let p: P; let px: (i32) = &p.x; @px = 2; return p.x;", "field_address")->analyzeOk);
}

TEST_CASE("analyzer: objects are copied, assigned, passed and returned by value") {
    const std::string classes = "<define>\nclass P { public x: i32; }\nclass Q { public x: i32; }\n";
    CHECK(analyze(classes + "<!define>\nlet p: P; let q = p; return q.x;", "copy_infer")->analyzeOk);
    CHECK(analyze(classes + "<!define>\nlet p: P; let q: P = p; return 0;", "copy_typed")->analyzeOk);
    CHECK(analyze(classes + "<!define>\nlet p: P; let q: P; q = p; return 0;", "assign_whole")->analyzeOk);
    CHECK(analyze(classes + "fn f(p: P): i32 { return p.x; }\nfn g(): P { let r: P; return r; }\n"
                            "<!define>\nreturn f(g()) + g().x;", "by_value")->analyzeOk);
    CHECK(firstError(*analyze(classes + "<!define>\nlet p: P; let q: Q = p; return 0;", "copy_other_class"))
          == "Cannot initialize 'q' of type 'Q' with a value of type 'P'");
    CHECK(firstError(*analyze(classes + "fn g(): P { let r: Q; return r; }\n<!define>\nreturn 0;", "return_other_class"))
          .find("'Q'") != std::string::npos);
    CHECK(analyze(classes + "fn f(ps: [P]): i32 { return ps[0].x; }\n<!define>\nlet a: [P, 2]; return f(a);",
                  "array_of_objects_param")->analyzeOk);
}

TEST_CASE("analyzer: external functions take and return objects with integer fields") {
    const std::string classes = "<define>\nclass P { public x: i32; }\nclass F { public x: f64; }\n<!define>\n";
    CHECK(analyze(classes + "<external>\nfn f(p: P): P;\n<!external>\nreturn 0;", "external_object")->analyzeOk);
    auto param = analyze(classes + "<external>\nfn f(p: F): i32;\n<!external>\nreturn 0;", "external_float_param");
    CHECK(firstError(*param).find("cannot take an object with floating-point fields") != std::string::npos);
    auto result = analyze(classes + "<external>\nfn f(): F;\n<!external>\nreturn 0;", "external_float_return");
    CHECK(firstError(*result).find("cannot return an object with floating-point fields") != std::string::npos);
}

TEST_CASE("analyzer: the address of an array's .size cannot be taken") {
    auto r = analyze("let a: [i32, 2]; let p = &a.size; return 0;", "address_of_size");
    CHECK(!r->analyzeOk);
    CHECK(firstError(*r).find("'.size'") != std::string::npos);
}

// -- Classes: methods -------------------------------------------------------

namespace {
const std::string counter =
    "<define>\n"
    "class C {\n"
    "    private n: i64;\n"
    "    public add(k: i64): i64 { this->n = this->n + k; return this->bump(); }\n"
    "    private bump(): i64 { return this->n; }\n"
    "    public same(o: (C)): i32 { return this->n == o->n; }\n"
    "}\n"
    "<!define>\n";
} // namespace

TEST_CASE("analyzer: methods are functions Class.method with a hidden this") {
    auto r = analyze(counter + "let c: C; let p: (C) = &c; c.add(1); return p->add(2);", "method_ok");
    REQUIRE(r->analyzeOk);
    const auto *layout = layoutOf(*r, "C");
    REQUIRE(layout != nullptr);
    REQUIRE(layout->methods.size() == 3);
    CHECK(layout->methods[0].symbol == "C.add");
    CHECK(layout->methods[1].isPrivate);
    for (const auto &definition : r->program.definitions)
        if (auto *cls = dynamic_cast<Fractal::ClassDefinition *>(definition.get())) {
            auto *add = dynamic_cast<Fractal::FunctionDefinition *>(cls->definitions[1].first.get());
            REQUIRE(add != nullptr);
            CHECK(add->nameToken.value == "C.add");
            CHECK(add->methodName == "add");
            REQUIRE(add->parameterList.size() == 2); // this, k
            CHECK(add->parameterList[0]->type->typeName() == "(C)");
        }
}

TEST_CASE("analyzer: private members are usable only from the class's methods") {
    CHECK(analyze(counter + "let c: C; return c.add(1);", "private_inside")->analyzeOk);
    CHECK(firstError(*analyze(counter + "let c: C; return c.bump();", "private_method"))
          == "Method 'bump' of class 'C' is private; only its methods can call it");
    CHECK(firstError(*analyze(counter + "let c: C; return c.n;", "private_field_outside"))
          .find("is private") != std::string::npos);
}

TEST_CASE("analyzer: method call errors name the method, not its function") {
    CHECK(firstError(*analyze(counter + "let c: C; return c.add(1, 2);", "method_arity"))
          == "'C.add' expects 1 argument, but got 2");
    CHECK(firstError(*analyze(counter + "let c: C; return c.add(\"s\");", "method_arg_type"))
          == "Argument 1 of 'C.add' must be 'i64', got 'str'");
    CHECK(firstError(*analyze(counter + "let c: C; return c.nope();", "method_missing"))
          == "Class 'C' has no method 'nope'");
    CHECK(firstError(*analyze(counter + "let c: C; return c.n();", "field_called"))
          .find("is a field of class 'C', not a method") != std::string::npos);
    CHECK(firstError(*analyze(counter + "let c: C; let p: (C) = &c; return p.add(1);", "method_dot_pointer"))
          .find("use '->'") != std::string::npos);
    CHECK(firstError(*analyze(counter + "let c: C; c.add(1) = 2; return 0;", "assign_method_call"))
          == "Cannot assign to the result of a method call");
}

TEST_CASE("analyzer: this inside and outside methods") {
    CHECK(firstError(*analyze("return this->x;", "this_outside")) == "'this' can only be used inside a method");
    auto reassign = analyze("<define>\nclass A { public f() { this = &null; } }\n<!define>\nreturn 0;", "this_const");
    CHECK(firstError(*reassign) == "Cannot assign to constant 'this'");
    auto noReturn = analyze("<define>\nclass A { public f(): i32 { } }\n<!define>\nreturn 0;", "method_no_return");
    CHECK(firstError(*noReturn) == "Method 'f' of class 'A' does not return a value on every path");
}

TEST_CASE("analyzer: members share one namespace per class") {
    auto r = analyze("<define>\nclass A { public x: i32; public x(): i32 { return 1; } }\n<!define>\nreturn 0;",
                     "member_clash");
    CHECK(!r->analyzeOk);
    REQUIRE(r->eh.errorCount() == 1);
    CHECK(firstError(*r) == "'x' is already defined in class 'A'");
    auto twice = analyze("<define>\nclass A { public f() { } public f() { } }\n<!define>\nreturn 0;", "method_twice");
    REQUIRE(twice->eh.errorCount() == 1);
}

TEST_CASE("analyzer: a method may share its name with a function or another class's method") {
    auto r = analyze("<define>\nfn get(): i32 { return 1; }\n"
                     "class A { public get(): i32 { return 2; } }\nclass B { public get(): i32 { return 3; } }\n"
                     "<!define>\nlet a: A; let b: B; return get() + a.get() + b.get();",
                     "method_names");
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: inside a method, a member's name alone means this->member") {
    auto r = analyze("<define>\nclass A {\n    public x: i32;\n    private y: i32;\n"
                     "    public f(): i32 { x = 2; y = x + 1; return g() + y; }\n"
                     "    private g(): i32 { return x; }\n}\n<!define>\nreturn 0;",
                     "implicit_this");
    CHECK(r->analyzeOk);
}

TEST_CASE("analyzer: locals and parameters hide members; members hide globals") {
    // `x` is the parameter; `this->x` is still the field.
    CHECK(analyze("<define>\nclass A { public x: i64; public set(x: i32) { this->x = x; } }\n<!define>\nreturn 0;",
                  "param_hides_field")->analyzeOk);
    // The global constant x is hidden by the field x, which can be assigned.
    CHECK(analyze("<define>\nconst x: i32 = 1;\nfn g(): i32 { return 1; }\n"
                  "class A { public x: i32; public g(): (A) { return this; } public f() { x = 5; let a: (A) = g(); } }\n"
                  "<!define>\nreturn x;",
                  "field_hides_global")->analyzeOk);
    // Outside methods nothing changes.
    CHECK(firstError(*analyze("<define>\nclass A { public x: i32; }\n<!define>\nreturn x;", "no_implicit_outside"))
          == "Undefined name 'x'");
}

TEST_CASE("analyzer: a child's layout starts with its parent's, padding included") {
    // The child is defined first: layouts don't depend on order.
    auto r = analyze("<define>\nclass C inherits P { public c: i32 = 3; }\n"
                     "class P { public a: i64 = 1; private b: i32 = 2; }\n<!define>\nreturn 0;",
                     "inherit_layout");
    REQUIRE(r->analyzeOk);
    const auto *p = layoutOf(*r, "P");
    const auto *c = layoutOf(*r, "C");
    REQUIRE(p != nullptr);
    REQUIRE(c != nullptr);
    CHECK(c->parent == p);
    CHECK(p->parent == nullptr);
    REQUIRE_EQ(c->fields.size(), size_t{3});
    CHECK(c->fields[0].name == "a");
    CHECK_EQ(c->fields[1].offset, (int64_t)8);
    CHECK(c->fields[1].owner == "P");
    CHECK(c->fields[1].isPrivate);
    CHECK_EQ(c->fields[2].offset, (int64_t)16); // after all 16 bytes of P
    CHECK(c->fields[2].owner == "C");
    CHECK_EQ(c->size, (int64_t)24);
    CHECK_EQ(c->alignment, (int64_t)8);
    // Inherited fields keep the parent's initial values.
    REQUIRE_EQ(c->fields[1].initial.size(), size_t{1});
    CHECK_EQ(c->fields[1].initial[0], (int64_t)2);
    CHECK_EQ(c->fields[2].initial[0], (int64_t)3);
}

TEST_CASE("analyzer: a child has its ancestors' fields and methods") {
    const std::string classes =
        "<define>\nclass A { public x: i64 = 0; public getX(): i64 { return x; } }\n"
        "class B inherits A { public y: i64 = 0; public sum(): i64 { return x + getX() + y; } }\n"
        "class C inherits B { public all(): i64 { return this->sum() + x; } }\n"
        "fn takeA(a: (A)): i64 { return a->x; }\n<!define>\n";
    CHECK(analyze(classes + "let c: C; c.x = 1; c.y = 2; return i32(c.getX() + c.sum() + c.all());",
                  "inherit_members")->analyzeOk);
    CHECK(analyze(classes + "let c = C { x: 1, y: 2 }; let p: (C) = &c; return i32(p->getX());",
                  "inherit_literal")->analyzeOk);
    // A pointer converts to a pointer to any ancestor, in arguments and lets.
    CHECK(analyze(classes + "let c: C; let a: (A) = &c; let b: (B) = &c; a = b; return i32(takeA(&c));",
                  "inherit_upcast")->analyzeOk);
    // Not the other way, and objects don't convert at all.
    CHECK(firstError(*analyze(classes + "let a: A; let c: (C) = &a; return 0;", "inherit_downcast"))
              .find("(C)") != std::string::npos);
    CHECK(!analyze(classes + "let c: C; let a: A = c; return 0;", "inherit_slice")->analyzeOk);
    // A parent doesn't get its children's members.
    CHECK(firstError(*analyze(classes + "let a: A; return i32(a.y);", "inherit_not_down"))
          == "Class 'A' has no field 'y'");
    CHECK(firstError(*analyze(classes + "let b: B; return i32(b.all());", "inherit_not_down_method"))
          == "Class 'B' has no method 'all'");
}

TEST_CASE("analyzer: private members stay private to the class that declares them") {
    const std::string parent =
        "<define>\nclass P { private n: i64 = 0; private bump() { n = n + 1; } public get(): i64 { bump(); return n; } }\n";
    CHECK(analyze(parent + "class C inherits P { public twice(): i64 { return get() + get(); } }\n<!define>\n"
                           "let c: C; return i32(c.twice() + c.get());",
                  "inherit_private_ok")->analyzeOk);
    CHECK(firstError(*analyze(parent + "class C inherits P { public peek(): i64 { return n; } }\n<!define>\nreturn 0;",
                              "inherit_private_field"))
          == "Field 'n' of class 'P' is private; only its methods can use it");
    CHECK(firstError(*analyze(parent + "class C inherits P { public go() { bump(); } }\n<!define>\nreturn 0;",
                              "inherit_private_method"))
          == "Method 'bump' of class 'P' is private; only its methods can call it");
    CHECK(firstError(*analyze(parent + "class C inherits P { }\n<!define>\nlet c = C { n: 1 }; return 0;",
                              "inherit_private_literal"))
          == "Field 'n' of class 'P' is private; only its methods can use it");
}

TEST_CASE("analyzer: inherited members can't be redefined") {
    auto field = analyze("<define>\nclass P { public x: i32; }\nclass C inherits P { public x: i64; }\n<!define>\nreturn 0;",
                         "inherit_redefine_field");
    CHECK(firstError(*field)
          == "'x' is already a member of class 'P', which 'C' inherits from; members can't be redefined");
    REQUIRE(field->eh.errors().size() == 1);
    CHECK(field->eh.errors()[0].notes.size() == 1);
    auto method = analyze("<define>\nclass P { public f(): i32 { return 1; } }\nclass Q inherits P { }\n"
                          "class C inherits Q { public f(): i32 { return 2; } }\n<!define>\nreturn 0;",
                          "inherit_redefine_method");
    CHECK(firstError(*method)
          == "'f' is already a member of class 'P', which 'C' inherits from; members can't be redefined "
             "(only virtual methods can be overridden)");
    auto virtualMethod = analyze("<define>\nclass P { public virtual f(): i32 { return 1; } }\n"
                                 "class C inherits P { public f(): i32 { return 2; } }\n<!define>\nreturn 0;",
                                 "inherit_redefine_virtual");
    CHECK(firstError(*virtualMethod)
          == "'f' is already a member of class 'P', which 'C' inherits from; mark it 'override' to replace it");
    auto fieldAsMethod = analyze("<define>\nclass P { public f: i32; }\n"
                                 "class C inherits P { public override f(): i32 { return 2; } }\n<!define>\nreturn 0;",
                                 "inherit_override_field");
    CHECK(firstError(*fieldAsMethod)
          == "'f' is already a member of class 'P', which 'C' inherits from; members can't be redefined");
}

TEST_CASE("analyzer: a vtable pointer goes where the first virtual method appears") {
    auto r = analyze("<define>\nclass A { public a: i32 = 1; }\n"
                     "class B inherits A { public b: i32 = 2; public virtual f(): i32 { return b; } }\n"
                     "class C inherits B { public override f(): i32 { return 3; } public virtual g() { } }\n"
                     "<!define>\nreturn 0;",
                     "vtable_layout");
    REQUIRE(r->analyzeOk);
    const auto *a = layoutOf(*r, "A");
    const auto *b = layoutOf(*r, "B");
    const auto *c = layoutOf(*r, "C");
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    REQUIRE(c != nullptr);
    CHECK_EQ(a->vtableOffset, (int64_t)-1);
    CHECK(a->vtableSymbol.empty());
    // B: A's 4 bytes, the vtable pointer at 8, then b.
    CHECK_EQ(b->vtableOffset, (int64_t)8);
    REQUIRE_EQ(b->fields.size(), size_t{3});
    CHECK(b->fields[1].name == "$vtable");
    CHECK(b->fields[1].initialSymbol == "B.$vtable");
    CHECK_EQ(b->fields[2].offset, (int64_t)16);
    CHECK_EQ(b->size, (int64_t)24);
    REQUIRE_EQ(b->vtable.size(), size_t{1});
    CHECK(b->vtable[0] == "B.f");
    // C: the same pointer (now to C's vtable); f replaced, g added.
    CHECK_EQ(c->vtableOffset, (int64_t)8);
    CHECK(c->fields[1].initialSymbol == "C.$vtable");
    REQUIRE_EQ(c->vtable.size(), size_t{2});
    CHECK(c->vtable[0] == "C.f");
    CHECK(c->vtable[1] == "C.g");
    CHECK_EQ(c->findMethod("f")->slot, 0);
    CHECK(c->findMethod("f")->owner == "C");
    CHECK_EQ(c->size, (int64_t)24);
}

TEST_CASE("analyzer: overriding rules") {
    const std::string parent =
        "<define>\nclass P { public virtual f(x: i64): i64 { return x; } public g(): i32 { return 0; }\n"
        "private virtual h() { } }\n";
    CHECK(analyze(parent + "class C inherits P { public override f(x: i64): i64 { return x + 1; } "
                           "private override h() { } }\n<!define>\nreturn 0;",
                  "override_ok")->analyzeOk);
    CHECK(firstError(*analyze(parent + "class C inherits P { public override g(): i32 { return 1; } }\n"
                                       "<!define>\nreturn 0;",
                              "override_not_virtual"))
          == "'P.g' isn't virtual, so 'C' can't override it (mark it 'virtual' in 'P')");
    CHECK(firstError(*analyze(parent + "class C inherits P { public override k() { } }\n<!define>\nreturn 0;",
                              "override_nothing"))
          == "'k' is marked 'override', but 'C' inherits no method 'k'");
    CHECK(firstError(*analyze("<define>\nclass C { public override k() { } }\n<!define>\nreturn 0;",
                              "override_no_parent"))
          == "'k' is marked 'override', but 'C' inherits no method 'k'");
    auto params = analyze(parent + "class C inherits P { public override f(x: i32): i64 { return 1; } }\n"
                                   "<!define>\nreturn 0;",
                          "override_params");
    CHECK(firstError(*params)
          == "'f' must take the same parameters and return the same type as 'P.f', which it overrides");
    REQUIRE(!params->eh.errors().empty());
    CHECK(params->eh.errors()[0].notes.size() == 1);
    CHECK(firstError(*analyze(parent + "class C inherits P { public override f(x: i64): i32 { return 1; } }\n"
                                       "<!define>\nreturn 0;",
                              "override_return"))
          == "'f' must take the same parameters and return the same type as 'P.f', which it overrides");
    CHECK(firstError(*analyze(parent + "class C inherits P { public override h() { } }\n<!define>\nreturn 0;",
                              "override_access"))
          == "'h' must be private, like 'P.h', which it overrides");
    CHECK(firstError(*analyze("<define>\nclass C { public virtual init() { } }\n<!define>\nreturn 0;",
                              "virtual_init"))
          == "init() can't be 'virtual'; a parent's init() runs by itself (or through super.init(...))");
    auto field = analyze("<define>\nclass C { public virtual x: i32; }\n<!define>\nreturn 0;", "virtual_field");
    CHECK(!field->parseOk);
    CHECK(firstError(*field) == "Only methods can be 'virtual'");
    // An override in a generic child, of a generic parent.
    CHECK(analyze("<define>\nclass Box<T> { public v: T; public virtual get(): T { return v; } }\n"
                  "class Twice<T> inherits Box<T> { public override get(): T { return v + v; } }\n<!define>\n"
                  "let t: Twice<i64>; let b: (Box<i64>) = &t; return i32(b->get());",
                  "override_generic")->analyzeOk);
    CHECK(firstError(*analyze("<define>\nclass Box<T> { public v: T; public virtual get(): T { return v; } }\n"
                              "class Bad inherits Box<i64> { public override get(): i32 { return 1; } }\n<!define>\n"
                              "return 0;",
                              "override_generic_bad"))
          == "'get' must take the same parameters and return the same type as 'Box<i64>.get', which it overrides");
}

TEST_CASE("analyzer: super calls the parent's version of a method") {
    const std::string parent =
        "<define>\nclass P { public virtual f(): i64 { return 1; } private p() { } public n: i32; }\n";
    CHECK(analyze(parent + "class C inherits P { public override f(): i64 { return super.f() + 1; } }\n"
                           "<!define>\nreturn 0;",
                  "super_ok")->analyzeOk);
    CHECK(firstError(*analyze(parent + "<!define>\nreturn i32(super.f());", "super_outside"))
          == "'super' can only be used in the methods of a class that inherits from another");
    CHECK(firstError(*analyze("<define>\nclass A { public f(): i64 { return super.f(); } }\n<!define>\nreturn 0;",
                              "super_no_parent"))
          == "'super' can only be used in the methods of a class that inherits from another");
    CHECK(firstError(*analyze(parent + "class C inherits P { public g(): (P) { return super; } }\n<!define>\nreturn 0;",
                              "super_alone"))
          == "'super' only calls the parent's methods: super.method(...)");
    CHECK(firstError(*analyze(parent + "class C inherits P { public g(): i32 { return super.n; } }\n<!define>\nreturn 0;",
                              "super_field"))
          == "'super' only calls the parent's methods: super.method(...)");
    CHECK(firstError(*analyze(parent + "class C inherits P { public g() { super.q(); } }\n<!define>\nreturn 0;",
                              "super_missing"))
          == "Class 'P' has no method 'q'");
    CHECK(firstError(*analyze(parent + "class C inherits P { public g() { super.p(); } }\n<!define>\nreturn 0;",
                              "super_private"))
          == "Method 'p' of class 'P' is private; only its methods can call it");
    CHECK(firstError(*analyze(parent + "class C inherits P { public g() { super.init(); } }\n<!define>\nreturn 0;",
                              "super_no_init"))
          == "Class 'P' has no init() to call");
}

TEST_CASE("analyzer: init() and destroy() chain through parents") {
    const std::string withArgs =
        "<define>\nclass P { public x: i64; public init(x: i64) { this->x = x; } public destroy() { } }\n";
    // A child without init() is made with its parent's.
    CHECK(analyze(withArgs + "class C inherits P { }\n<!define>\nlet c = C(3); return i32(c.x);",
                  "chain_inherited_init")->analyzeOk);
    // ... which needs its arguments.
    CHECK(!analyze(withArgs + "class C inherits P { }\n<!define>\nlet c: C; return 0;",
                   "chain_inherited_init_args")->analyzeOk);
    // Its own init() must start with super.init(...) when the parent's takes arguments.
    CHECK(analyze(withArgs + "class C inherits P { public y: i64; public init(v: i64) { super.init(v); y = v; } }\n"
                             "<!define>\nlet c = C(3); return i32(c.x + c.y);",
                  "chain_super_init")->analyzeOk);
    auto missing = analyze(withArgs + "class C inherits P { public init(v: i64) { } }\n<!define>\nreturn 0;",
                           "chain_missing_super_init");
    CHECK(firstError(*missing) == "init() of class 'C' must start with super.init(...): 'P.init' takes arguments");
    CHECK(firstError(*analyze(withArgs + "class C inherits P { public init(v: i64) { let y = v; super.init(v); } }\n"
                                         "<!define>\nreturn 0;",
                              "chain_late_super_init"))
          == "init() of class 'C' must start with super.init(...): 'P.init' takes arguments");
    CHECK(firstError(*analyze(withArgs + "class C inherits P { public init(v: i64) { super.init(v); super.init(v); } }\n"
                                         "<!define>\nreturn 0;",
                              "chain_twice_super_init"))
          == "super.init(...) can only be the first statement of init()");
    CHECK(firstError(*analyze(withArgs + "class C inherits P { public init() { super.init(1); } public f() { super.init(2); } }\n"
                                         "<!define>\nreturn 0;",
                              "chain_super_init_elsewhere"))
          == "super.init(...) can only be the first statement of init()");
    CHECK(firstError(*analyze(withArgs + "class C inherits P { public init() { super.init(\"s\"); } }\n<!define>\nreturn 0;",
                              "chain_super_init_args"))
          .find("Argument 1 of 'P.init' must be 'i64'") == 0);
    CHECK(firstError(*analyze(withArgs + "class C inherits P { public destroy() { super.destroy(); } }\n"
                                         "<!define>\nreturn 0;",
                              "chain_super_destroy"))
          == "A parent's destroy() runs by itself after the child's; it isn't called with super");
    // A parent's init() without arguments runs by itself.
    CHECK(analyze("<define>\nclass P { public init() { } }\nclass C inherits P { public init() { } }\n<!define>\n"
                  "let c: C; return 0;",
                  "chain_implicit_init")->analyzeOk);
    // A child of a class with destroy() isn't copied either.
    CHECK(!analyze(withArgs + "class C inherits P { }\n<!define>\nlet c = C(1); let d = c; return 0;",
                   "chain_destroy_no_copy")->analyzeOk);
    // A private init() of the parent: only its methods make children.
    CHECK(firstError(*analyze("<define>\nclass P { private init() { } }\nclass C inherits P { }\n<!define>\n"
                              "let c = C(); return 0;",
                              "chain_private_init"))
          == "init() of class 'P' is private; only its methods can make a 'C'");
    // The destroy chain: the child's own, then its ancestors'.
    auto r = analyze("<define>\nclass A { public destroy() { } }\nclass B inherits A { }\n"
                     "class C inherits B { public destroy() { } }\n<!define>\nreturn 0;",
                     "chain_destroy_layout");
    REQUIRE(r->analyzeOk);
    const auto *c = layoutOf(*r, "C");
    REQUIRE(c != nullptr);
    REQUIRE_EQ(c->destroyChain.size(), size_t{2});
    CHECK(c->destroyChain[0] == "C.destroy");
    CHECK(c->destroyChain[1] == "A.destroy");
    const auto *b = layoutOf(*r, "B");
    REQUIRE_EQ(b->destroyChain.size(), size_t{1});
    CHECK(b->destroyChain[0] == "A.destroy");
}

TEST_CASE("analyzer: what a class can't inherit from") {
    CHECK(firstError(*analyze("<define>\nclass C inherits Nope { }\n<!define>\nreturn 0;", "inherit_unknown"))
          == "Unknown type 'Nope'");
    CHECK(firstError(*analyze("<define>\nclass C inherits C { }\n<!define>\nreturn 0;", "inherit_self"))
          == "Class 'C' cannot inherit from itself");
    auto cycle = analyze("<define>\nclass A inherits B { }\nclass B inherits A { }\n<!define>\nreturn 0;",
                         "inherit_cycle");
    CHECK(!cycle->analyzeOk);
    CHECK(firstError(*cycle).find("inherits from itself through") != std::string::npos);
    CHECK(firstError(*analyze("<define>\nenum E { X, Y }\nclass C inherits E { }\n<!define>\nreturn 0;",
                              "inherit_enum"))
          == "'E' is not a class; 'C' can only inherit from a class");
    // A child may have its own init() and destroy().
    CHECK(analyze("<define>\nclass P { public x: i32; }\n"
                  "class C inherits P { public init(v: i32) { x = v; } public destroy() { } }\n"
                  "<!define>\nlet c = C(4); return c.x;",
                  "inherit_child_init")->analyzeOk);
    auto noName = analyze("<define>\nclass C inherits { }\n<!define>\nreturn 0;", "inherit_no_name");
    CHECK(!noName->parseOk);
    CHECK(firstError(*noName).find("Expected the parent class's name after 'inherits'") != std::string::npos);
}

TEST_CASE("analyzer: inheriting from and by generic classes") {
    const std::string box =
        "<define>\nclass Box<T> { public value: T; public get(): T { return value; } }\n";
    CHECK(analyze(box + "class IntBox inherits Box<i32> { public twice(): i32 { return get() * 2; } }\n<!define>\n"
                        "let b: IntBox; b.value = 4; let p: (Box<i32>) = &b; return b.twice() + p->get();",
                  "inherit_from_generic")->analyzeOk);
    CHECK(analyze(box + "class Named<T> inherits Box<T> { public id: i64; }\n<!define>\n"
                        "let n: Named<i64>; n.value = 3; return i32(n.get() + n.id);",
                  "inherit_generic_child")->analyzeOk);
}

TEST_CASE("analyzer: field initial values are checked constants") {
    auto r = analyze("<define>\nclass A { public x: i32 = 3; public p: (A) = &null; public xs: [i64, 3] = [1, -2, 3]; }\n"
                     "<!define>\nreturn 0;", "field_initial");
    REQUIRE(r->analyzeOk);
    const auto *a = layoutOf(*r, "A");
    REQUIRE(a != nullptr);
    CHECK(a->fields[0].initial == std::vector<int64_t>{3});
    CHECK(a->fields[1].initial == std::vector<int64_t>{0});
    CHECK(a->fields[2].initial == (std::vector<int64_t>{1, -2, 3}));

    const std::string pre = "<define>\nfn f(): i32 { return 1; }\nclass B { public b: i32; }\n";
    CHECK(firstError(*analyze(pre + "class A { public x: i32 = f(); }\n<!define>\nreturn 0;", "field_initial_call"))
          == "The initial value of field 'x' must be an integer constant");
    CHECK(firstError(*analyze(pre + "class A { public x: i32 = \"s\"; }\n<!define>\nreturn 0;", "field_initial_type"))
          == "Cannot initialize field 'x' of type 'i32' with a value of type 'str'");
    CHECK(firstError(*analyze(pre + "class A { public x: B = 1; }\n<!define>\nreturn 0;", "field_initial_object"))
          .find("cannot have an initial value") != std::string::npos);
    CHECK(!analyze(pre + "class A { public xs: [i32, 3] = [1, 2]; }\n<!define>\nreturn 0;", "field_initial_length")
               ->analyzeOk);
    CHECK(firstError(*analyze(pre + "class A { public x: i32 = [1]; }\n<!define>\nreturn 0;", "field_initial_literal"))
          .find("with an array literal") != std::string::npos);
}

// -- Object literals and equality -------------------------------------------

TEST_CASE("analyzer: object literals check their fields") {
    const std::string classes = "<define>\nclass V { public x: i32; public y: i64 = 2; private id: i32;"
                                " public f(): V { return V { id: 1 }; } }\nclass W { public v: V; public xs: [i32, 2]; }\n<!define>\n";
    CHECK(analyze(classes + "let a = V { x: 1 }; let b = W { v: a, xs: [1, 2] }; let c = W { v: V { y: 3 } };"
                            " return a.x + V { }.x;", "literal_ok")->analyzeOk);
    CHECK(firstError(*analyze(classes + "let a = Nope { x: 1 }; return 0;", "literal_unknown_class"))
          == "Unknown class 'Nope'");
    CHECK(firstError(*analyze(classes + "let a = V { z: 1 }; return 0;", "literal_unknown_field"))
          == "Class 'V' has no field 'z'");
    CHECK(firstError(*analyze(classes + "let a = V { f: 1 }; return 0;", "literal_method"))
          == "'f' is a method of class 'V', not a field");
    CHECK(firstError(*analyze(classes + "let a = V { id: 1 }; return 0;", "literal_private"))
          .find("is private") != std::string::npos);
    CHECK(firstError(*analyze(classes + "let a = V { x: 1, x: 2 }; return 0;", "literal_twice"))
          == "Field 'x' is given twice");
    CHECK(firstError(*analyze(classes + "let a = V { x: \"s\" }; return 0;", "literal_type"))
          == "Field 'x' of class 'V' is 'i32', got 'str'");
    CHECK(!analyze(classes + "let a = W { xs: [1, 2, 3] }; return 0;", "literal_array_size")->analyzeOk);
    CHECK(firstError(*analyze(classes + "let a = V { x: [1] }; return 0;", "literal_array_scalar"))
          .find("cannot take an array literal") != std::string::npos);
}

TEST_CASE("analyzer: globals take constant object literals") {
    const std::string classes = "<define>\nclass V { public x: i32; public y: i64 = 2; }\n";
    auto r = analyze(classes + "let g = V { x: 5 };\nlet gs: [V, 2] = [V { x: 1 }, V { y: 7 }];\n<!define>\nreturn 0;",
                     "literal_global");
    REQUIRE(r->analyzeOk);
    CHECK(firstError(*analyze(classes + "fn f(): i32 { return 1; }\nlet g = V { x: f() };\n<!define>\nreturn 0;",
                              "literal_global_not_constant"))
          .find("must be initialized with an integer constant") != std::string::npos);
}

TEST_CASE("analyzer: objects compare with == and != only, same class only") {
    const std::string classes = "<define>\nclass V { public x: i32; }\nclass W { public x: i32; }\n<!define>\nlet a: V; let b: V; let w: W;\n";
    CHECK(analyze(classes + "return (a == b) + (a != V { x: 1 });", "object_equal")->analyzeOk);
    CHECK(firstError(*analyze(classes + "return a < b;", "object_less")) == "Cannot use '<' between 'V' and 'V'");
    CHECK(firstError(*analyze(classes + "return a == w;", "object_other_class")) == "Cannot use '==' between 'V' and 'W'");
    CHECK(firstError(*analyze(classes + "return a + b;", "object_plus")) == "Cannot use '+' between 'V' and 'V'");
}

// -- Booleans, bitwise operators, %, compound assignment ---------------------

namespace {
// The type of `let x = <expr>;`, the first statement of the main file.
std::string typeOf(const std::string &expr, const std::string &name) {
    auto r = analyze("let a: i32 = 1; let w: i64 = 2; let p: (i32) = &a; let x = " + expr + "; return 0;", name);
    if (!r->analyzeOk) return "error: " + firstError(*r);
    for (const auto &definition : r->program.definitions)
        if (auto *main = dynamic_cast<Fractal::FunctionDefinition *>(definition.get())) {
            auto *body = dynamic_cast<Fractal::CompoundStatement *>(main->functionBody.get());
            if (!body) continue;
            for (auto &statement : body->statements)
                if (auto *let = dynamic_cast<Fractal::VariableDefinition *>(statement.get());
                    let && let->nameToken.value.rfind("x", 0) == 0)
                    return let->variableType->typeName();
        }
    return "?";
}
} // namespace

TEST_CASE("analyzer: comparisons and logic produce bool") {
    CHECK(typeOf("true", "bool_literal") == "bool");
    CHECK(typeOf("a < 2", "bool_compare") == "bool");
    CHECK(typeOf("p == &null", "bool_pointer_compare") == "bool");
    CHECK(typeOf("a < 2 and w > 1", "bool_and") == "bool");
    CHECK(typeOf("!a", "bool_not") == "bool");
    CHECK(typeOf("true & false", "bool_and_bits") == "bool");
    CHECK(typeOf("true != (a > 0)", "bool_equal") == "bool");
}

TEST_CASE("analyzer: bools are 0 and 1 as integers") {
    CHECK(typeOf("true + 1", "bool_plus") == "i32");
    CHECK(typeOf("(a < 2) + w", "bool_plus_i64") == "i64");
    CHECK(typeOf("-true", "bool_negate") == "i32");
    CHECK(typeOf("true < false", "bool_less") == "bool");
    CHECK(typeOf("true & 1", "bool_and_int") == "i32");
    // Integers and pointers convert to bool (true when not zero).
    CHECK(analyze("let b: bool = 5; let c: bool = &null; let n: i64 = b; return b;", "bool_convert")->analyzeOk);
    CHECK(analyze("<define>\nfn f(b: bool): i32 { if b => return 1; return 0; }\n<!define>\nreturn f(3 > 2) + f(7);",
                  "bool_param")->analyzeOk);
}

TEST_CASE("analyzer: bitwise operators, shifts and % work on integers") {
    CHECK(typeOf("a & w", "bits_widen") == "i64");
    CHECK(typeOf("a | 3", "bits_or") == "i32");
    CHECK(typeOf("w % a", "mod_widen") == "i64");
    CHECK(typeOf("a << w", "shift_left_type") == "i32"); // the left side's type
    CHECK(typeOf("w >> a", "shift_right_type") == "i64");
    CHECK(typeOf("p % 2", "mod_pointer").rfind("error: ", 0) == 0);
    CHECK(typeOf("p & 1", "and_pointer").rfind("error: ", 0) == 0);
    CHECK(typeOf("\"s\" | 1", "or_string") == "error: Cannot use '|' between 'str' and 'i32'");
}

TEST_CASE("analyzer: compound assignment") {
    CHECK(analyze("let a: i32 = 1; a += 2; a <<= 1; a %= 3; let w: i64 = 9; a += w; let p: (i32) = &a; p += 1; p -= 1;"
                  " let b = true; b &= a > 0; b |= false; return a;", "compound_ok")->analyzeOk);
    CHECK(firstError(*analyze("let p: (i32) = &null; p *= 2; return 0;", "compound_pointer_mul"))
          .find("Invalid pointer arithmetic") != std::string::npos);
    CHECK(firstError(*analyze("let s: str = \"s\"; s += 1; return 0;", "compound_string"))
          == "Cannot use '+' between 'str' and 'i32'");
    CHECK(firstError(*analyze("<define>\nconst K: i32 = 1;\n<!define>\nK += 1; return 0;", "compound_const"))
          == "Cannot assign to constant 'K'");
    CHECK(firstError(*analyze("let a: [i32, 2]; a.size += 1; return 0;", "compound_size"))
          == "An array's size cannot be assigned");
    CHECK(firstError(*analyze("<define>\nclass V { public x: i32; }\n<!define>\nlet v: V; v += 1; return 0;",
                              "compound_object"))
          == "Cannot use '+' between 'V' and 'i32'");
    CHECK(firstError(*analyze("let p: (i32) = &null; let q: (i32) = &null; p -= q; return 0;", "compound_pointer_diff"))
          == "Cannot use '-=' on '(i32)': the result is 'i64'");
}

TEST_CASE("analyzer: global constants fold operators") {
    auto r = analyze("<define>\nconst A: i32 = 1 << 4 | 3;\nconst B: bool = (6 & 4) != 0;\nconst C: i64 = -17 % 5;\n"
                     "const D: bool = 2;\n<!define>\nreturn 0;", "fold_globals");
    REQUIRE(r->analyzeOk);
    std::map<std::string, int64_t> values;
    for (const auto &definition : r->program.definitions)
        if (auto *v = dynamic_cast<Fractal::VariableDefinition *>(definition.get()))
            values[v->nameToken.value] = v->constantValue;
    CHECK_EQ(values["A"], (int64_t)19);
    CHECK_EQ(values["B"], (int64_t)1);
    CHECK_EQ(values["C"], (int64_t)-2);
    CHECK_EQ(values["D"], (int64_t)1); // normalized to true
    CHECK(firstError(*analyze("<define>\nconst Z: i32 = 1 / 0;\n<!define>\nreturn 0;", "fold_div_zero"))
          .find("must be initialized with an integer constant") != std::string::npos);
}

// -- Enums ----------------------------------------------------------------------

TEST_CASE("analyzer: enum values count up from 0 or from the last given value") {
    auto r = analyze("<define>\nenum S { A, B, C = 10, D, E = -1 << 3, F }\n<!define>\nreturn 0;", "enum_values");
    REQUIRE(r->analyzeOk);
    const Fractal::EnumDefinition *e = nullptr;
    for (const auto &definition : r->program.definitions)
        if (auto *d = dynamic_cast<Fractal::EnumDefinition *>(definition.get())) e = d;
    REQUIRE(e != nullptr);
    const std::vector<std::pair<std::string, int64_t>> expected{
        {"A", 0}, {"B", 1}, {"C", 10}, {"D", 11}, {"E", -8}, {"F", -7}};
    CHECK(e->info.values == expected);
}

TEST_CASE("analyzer: enum values are typed by their enum") {
    const std::string pre = "<define>\nenum Color { Red, Green }\nenum Size { Small }\n<!define>\n";
    CHECK(analyze(pre + "let c = Color.Red; let d: Color = c; let ok: bool = c != Color.Green and c < d;"
                        " let n: i64 = c; let a: [i32, 2]; a[Color.Green] = 1; return c;", "enum_ok")->analyzeOk);
    CHECK(firstError(*analyze(pre + "return Color.Purple;", "enum_missing")) == "Enum 'Color' has no value 'Purple'");
    CHECK(firstError(*analyze(pre + "let c = Color.Red; return c + 1;", "enum_plus"))
          == "Cannot use '+' between 'Color' and 'i32'");
    CHECK(firstError(*analyze(pre + "return Color.Red == Size.Small;", "enum_other"))
          == "Cannot use '==' between 'Color' and 'Size'");
    CHECK(firstError(*analyze(pre + "let c: Color = 1; return 0;", "enum_from_int"))
          == "Cannot initialize 'c' of type 'Color' with a value of type 'i32'");
    CHECK(firstError(*analyze(pre + "Color.Red = 1; return 0;", "enum_assign")) == "Cannot assign to an enum value");
    CHECK(firstError(*analyze(pre + "let c = Color->Red; return 0;", "enum_arrow"))
          == "Write an enum's values as 'Color.Value'");
    CHECK(firstError(*analyze(pre + "if Color.Red => return 1; return 0;", "enum_condition"))
          .find("got 'Color'") != std::string::npos);
}

TEST_CASE("analyzer: enums in classes, globals and functions") {
    auto r = analyze("<define>\nenum Mode { Off, On }\nclass Lamp { public mode: Mode = Mode.On;"
                     " public on(): bool { return mode == Mode.On; } }\nlet g: Mode = Mode.On;\n"
                     "fn flip(m: Mode): Mode { if m == Mode.On => return Mode.Off; return Mode.On; }\n<!define>\n"
                     "let l = Lamp { mode: flip(g) }; return l.on();", "enum_uses");
    REQUIRE(r->analyzeOk);
    for (const auto &definition : r->program.definitions)
        if (auto *v = dynamic_cast<Fractal::VariableDefinition *>(definition.get()))
            CHECK_EQ(v->constantValue, (int64_t)1);
}

TEST_CASE("analyzer: enum definition errors") {
    CHECK(firstError(*analyze("<define>\nenum E { A, A }\n<!define>\nreturn 0;", "enum_dup_value"))
          == "'A' is already a value of enum 'E'");
    CHECK(firstError(*analyze("<define>\nenum E { A = 3000000000 }\n<!define>\nreturn 0;", "enum_too_big"))
          == "The value of 'E.A' does not fit in 32 bits");
    CHECK(firstError(*analyze("<define>\nfn f(): i32 { return 1; }\nenum E { A = f() }\n<!define>\nreturn 0;",
                              "enum_not_constant"))
          == "The value of 'E.A' must be an integer constant");
    CHECK(firstError(*analyze("<define>\nenum E { A }\nenum E { B }\n<!define>\nreturn 0;", "enum_twice"))
          == "Enum 'E' is already defined");
    CHECK(firstError(*analyze("<define>\nclass E { }\nenum E { B }\n<!define>\nreturn 0;", "enum_class"))
          == "Enum 'E' has the same name as a class");
    CHECK(firstError(*analyze("<define>\nenum E { B }\nfn E() { }\n<!define>\nreturn 0;", "enum_function"))
          == "Function 'E' has the same name as an enum");
}

// -- Casts ----------------------------------------------------------------------

TEST_CASE("analyzer: explicit casts") {
    const std::string pre = "<define>\nenum Color { Red, Green }\nenum Size { S }\n<!define>\n"
                            "let n: i32 = 1; let w: i64 = 2; let p: (i32) = &n; let c = Color.Red;\n";
    CHECK(analyze(pre + "let a = i32(w); let b = i64(n); let t = bool(w); let u = bool(p); let v = i32(t);"
                        " let x = i64(p); let y = i32(c); let z = Color(n); let q = Color(c); return a;",
                  "cast_ok")->analyzeOk);
    CHECK(typeOf("i32(w)", "cast_type_i32") == "i32");
    CHECK(typeOf("bool(a)", "cast_type_bool") == "bool");
    CHECK(firstError(*analyze(pre + "return i32(\"s\");", "cast_string")) == "Cannot convert 'str' to 'i32'");
    CHECK(firstError(*analyze(pre + "return i32(p);", "cast_pointer_narrow")) == "Cannot convert '(i32)' to 'i32'");
    CHECK(firstError(*analyze(pre + "let s = Size(c); return 0;", "cast_enum_enum")) == "Cannot convert 'Color' to 'Size'");
    CHECK(firstError(*analyze(pre + "return Color(1, 2);", "cast_enum_two")) == "'Color(...)' converts one value, got 2");
}

TEST_CASE("analyzer: constant casts fold") {
    auto r = analyze("<define>\nenum Color { Red, Green, Blue }\nconst A: i32 = i32(5000000000);\n"
                     "const B: bool = bool(7);\nconst C: Color = Color(2);\n<!define>\nreturn 0;", "cast_fold");
    REQUIRE(r->analyzeOk);
    std::map<std::string, int64_t> values;
    for (const auto &definition : r->program.definitions)
        if (auto *v = dynamic_cast<Fractal::VariableDefinition *>(definition.get()))
            values[v->nameToken.value] = v->constantValue;
    CHECK_EQ(values["A"], (int64_t)705032704);
    CHECK_EQ(values["B"], (int64_t)1);
    CHECK_EQ(values["C"], (int64_t)2);
}

// -- match ----------------------------------------------------------------------

TEST_CASE("analyzer: match values are constants of the subject's type") {
    const std::string pre = "<define>\nenum Color { Red, Green }\nenum Size { S }\n<!define>\n"
                            "let c = Color.Red; let n: i32 = 1; let w: i64 = 2; let k: i32 = 2; let b = true;\n";
    CHECK(analyze(pre + "match c { Color.Red => n = 2; Color.Green => ; } match w { 1, 2 => ; -3 => ; else => ; }"
                        " match b { true => ; false => ; } match n { 1 << 2 => ; } return n;", "match_ok")->analyzeOk);
    CHECK(firstError(*analyze(pre + "match c { Size.S => ; } return 0;", "match_other_enum"))
          == "Expected a value of type 'Color', got 'Size'");
    CHECK(firstError(*analyze(pre + "match n { Color.Red => ; } return 0;", "match_enum_in_int"))
          == "Expected a value of type 'i32', got 'Color'");
    CHECK(firstError(*analyze(pre + "match n { k => ; } return 0;", "match_variable")) == "Match values must be constants");
    CHECK(firstError(*analyze(pre + "match n { 1 => ; 2, 1 => ; } return 0;", "match_twice")) == "This value is already matched");
    CHECK(firstError(*analyze(pre + "match n { else => ; 1 => ; } return 0;", "match_else_first"))
          == "'else' must be the last arm of a match");
    CHECK(firstError(*analyze(pre + "match \"s\" { else => ; } return 0;", "match_string"))
          == "Can only match integers, bools and enums, got 'str'");
}

TEST_CASE("analyzer: a match on an enum warns about values it leaves out") {
    auto r = analyze("<define>\nenum Color { Red, Green, Blue }\n<!define>\nlet c = Color.Red;\n"
                     "match c { Color.Green => ; }\nmatch c { Color.Red => ; else => ; }\nreturn 0;", "match_missing");
    CHECK(r->analyzeOk);
    REQUIRE(r->eh.warnings().size() == 1);
    CHECK(r->eh.warnings()[0].message == "This match doesn't handle Color.Red, Color.Blue; add arms or an 'else'");
}

TEST_CASE("analyzer: a match returns on every path only when it covers every value") {
    const std::string pre = "<define>\nenum Color { Red, Green }\n";
    CHECK(analyze(pre + "fn f(c: Color): i32 { match c { Color.Red => return 1; Color.Green => return 2; } }\n"
                        "fn g(n: i32): i32 { match n { 1 => return 1; else => return 2; } }\n"
                        "fn h(b: bool): i32 { match b { true => return 1; false => return 0; } }\n<!define>\nreturn 0;",
                  "match_returns")->analyzeOk);
    CHECK(firstError(*analyze(pre + "fn f(n: i32): i32 { match n { 1 => return 1; 2 => return 2; } }\n<!define>\nreturn 0;",
                              "match_not_all"))
          == "Function 'f' does not return a value on every path");
    CHECK(firstError(*analyze(pre + "fn f(c: Color): i32 { match c { Color.Red => return 1; Color.Green => ; } }\n"
                                    "<!define>\nreturn 0;", "match_arm_falls"))
          == "Function 'f' does not return a value on every path");
}

TEST_CASE("analyzer: break in a match arm leaves the enclosing loop") {
    CHECK(analyze("let i: i32 = 0; loop { match i { 3 => break; else => i += 1; } } return i;", "match_break")->analyzeOk);
    CHECK(firstError(*analyze("let i: i32 = 0; match i { 3 => break; } return 0;", "match_break_outside"))
          .find("break") != std::string::npos);
}

// -- Enums whose variants carry values ------------------------------------------

TEST_CASE("analyzer: an enum with values is laid out as a tag and the largest value") {
    auto r = analyze("<define>\nclass P { public x: i64; public y: i64; }\n"
                     "enum Node { Small(i32), Big(P), Empty }\nenum Tiny { A(i32), B }\n<!define>\nreturn 0;",
                     "enum_layout");
    REQUIRE(r->analyzeOk);
    for (const auto &definition : r->program.definitions) {
        auto *e = dynamic_cast<Fractal::EnumDefinition *>(definition.get());
        if (!e) continue;
        if (e->nameToken.value == "Node") {
            CHECK(e->info.hasPayloads);
            CHECK_EQ(e->info.payloadOffset, (int64_t)8); // after the tag, 8-aligned for P
            CHECK_EQ(e->layout.size, (int64_t)24);
            CHECK_EQ(e->layout.alignment, (int64_t)8);
        } else {
            CHECK_EQ(e->info.payloadOffset, (int64_t)4);
            CHECK_EQ(e->layout.size, (int64_t)8);
        }
    }
}

TEST_CASE("analyzer: making and reading enum values") {
    const std::string pre = "<define>\nenum Node { V1(i32), V2(str), Empty }\nenum Color { Red }\n<!define>\n"
                            "let a = Node.V1(1);\n";
    CHECK(analyze(pre + "let b: Node = Node.V2(\"s\"); let c = Node.Empty; let n: i32 = a.extract(V1);"
                        " let s: str = b.extract(Node.V2); a = c; return n;", "enum_value_ok")->analyzeOk);
    CHECK(firstError(*analyze(pre + "let b = Node.V1; return 0;", "enum_value_missing"))
          == "'Node.V1' carries a value of type 'i32': write Node.V1(value)");
    CHECK(firstError(*analyze(pre + "let b = Node.Empty(3); return 0;", "enum_value_extra")) == "'Node.Empty' carries no value");
    CHECK(firstError(*analyze(pre + "let b = Node.V1(\"s\"); return 0;", "enum_value_type"))
          == "'Node.V1' carries a value of type 'i32', got 'str'");
    CHECK(firstError(*analyze(pre + "let x = a.extract(Empty); return 0;", "extract_empty"))
          == "'Node.Empty' carries no value to extract");
    CHECK(firstError(*analyze(pre + "let x = a.extract(Red); return 0;", "extract_other"))
          == "Expected a variant of 'Node' to extract");
    CHECK(firstError(*analyze(pre + "let x = a.V1; return 0;", "enum_value_field"))
          == "Read the value of a 'Node' with match and '.extract(Variant)'");
    CHECK(firstError(*analyze(pre + "let c = Color.Red(1); return 0;", "plain_enum_value"))
          == "'Color.Red' carries no value");
    CHECK(firstError(*analyze(pre + "let e = a == a; return 0;", "enum_value_equal"))
          .find("can't be compared") != std::string::npos);
}

TEST_CASE("analyzer: match arms name enum values without the enum's name") {
    const std::string pre = "<define>\nenum Node { V1(i32), V2(str), Empty }\nenum Color { Red, Green }\n<!define>\n"
                            "let a = Node.V1(1); let c = Color.Red;\n";
    auto ok = analyze(pre + "match a { V1 => ; Node.V2 => ; Empty => ; }\nmatch c { Red => ; Color.Green => ; }\nreturn 0;",
                      "match_bare_names");
    CHECK(ok->analyzeOk);
    CHECK(ok->eh.warnings().empty());
    CHECK(firstError(*analyze(pre + "match a { V1 => ; Red => ; } return 0;", "match_wrong_variant"))
          == "Expected a variant of 'Node'");
    CHECK(firstError(*analyze(pre + "match a { V1 => ; Node.V1 => ; } return 0;", "match_variant_twice"))
          == "This value is already matched");
    auto missing = analyze(pre + "match a { V1 => ; }\nreturn 0;", "match_variant_missing");
    REQUIRE(missing->eh.warnings().size() == 1);
    CHECK(missing->eh.warnings()[0].message == "This match doesn't handle Node.V2, Node.Empty; add arms or an 'else'");
}

TEST_CASE("analyzer: enum value definition errors") {
    CHECK(firstError(*analyze("<define>\nenum E { A(E) }\n<!define>\nreturn 0;", "enum_self"))
          == "Enum 'E' cannot contain itself through 'A'; carry a pointer '(E)' instead");
    CHECK(analyze("<define>\nenum List { Cons((List)), Nil }\n<!define>\nreturn 0;", "enum_pointer_self")->analyzeOk);
    CHECK(firstError(*analyze("<define>\nclass C { public e: G; }\nenum G { X(C) }\n<!define>\nreturn 0;",
                              "enum_class_cycle")).find("cannot contain itself") != std::string::npos);
    CHECK(firstError(*analyze("<define>\nenum F { B([i32]) }\n<!define>\nreturn 0;", "enum_open_array"))
          == "'F.B' cannot carry a '[i32]'");
    CHECK(firstError(*analyze("<define>\nenum N { A(i32) }\n<!define>\n<external>\nfn f(n: N);\n<!external>\nreturn 0;",
                              "enum_external")).find("cannot take an enum with values") != std::string::npos);
}

// -- Bytes: i8 / u8 / i16 / u16, characters, string bytes ---------------------

TEST_CASE("analyzer: small integers have their real sizes and work as i32") {
    CHECK(typeOf("u8(1)", "byte_type") == "u8");
    CHECK(typeOf("'a'", "char_type") == "u8");
    CHECK(typeOf("'a' + 1", "byte_promote") == "i32");
    CHECK(typeOf("u8(1) + u8(2)", "byte_plus_byte") == "i32");
    CHECK(typeOf("i16(1) * w", "word_times_i64") == "i64");
    CHECK(typeOf("-u8(1)", "byte_negate") == "i32");
    CHECK(typeOf("\"text\"[1]", "string_index") == "u8");
    auto r = analyze("<define>\nclass H { public a: u8; public b: i16; public c: i32; public d: u8; }\n<!define>\nreturn 0;",
                     "byte_layout");
    REQUIRE(r->analyzeOk);
    const auto *h = layoutOf(*r, "H");
    REQUIRE(h != nullptr);
    CHECK_EQ(h->fields[1].offset, (int64_t)2);
    CHECK_EQ(h->fields[2].offset, (int64_t)4);
    CHECK_EQ(h->fields[3].offset, (int64_t)8);
    CHECK_EQ(h->size, (int64_t)12);
}

TEST_CASE("analyzer: character literals and string bytes") {
    CHECK(analyze("let c: u8 = 'x'; let n: i32 = '\\n'; let s: str = \"abc\"; s[0] = 'z'; let b = s[1] == 'b';"
                  " return c;", "char_ok")->analyzeOk);
    CHECK(firstError(*analyze("let c = 'ab'; return 0;", "char_two")) == "A character literal holds one byte; use \"...\" for a string");
    CHECK(firstError(*analyze("let c = ''; return 0;", "char_empty")) == "A character literal needs one character");
}

TEST_CASE("analyzer: strings and byte pointers convert into each other") {
    CHECK(analyze("let s: str = \"abc\"; let p: (u8) = s; let t: str = p + 1; let a: [u8, 3] = ['h', 'i', 0];"
                  " let u: str = a; return 0;", "str_bytes")->analyzeOk);
    CHECK(!analyze("let s: str = \"abc\"; let p: (i32) = s; return 0;", "str_not_i32_pointer")->analyzeOk);
}

TEST_CASE("analyzer: constant conversions wrap to small sizes") {
    auto r = analyze("<define>\nconst A: i32 = u8(300);\nconst B: i32 = i8(200);\nconst C: i64 = u16(-1);\n"
                     "const D: u8 = 'A';\n<!define>\nreturn 0;", "byte_fold");
    REQUIRE(r->analyzeOk);
    std::map<std::string, int64_t> values;
    for (const auto &definition : r->program.definitions)
        if (auto *v = dynamic_cast<Fractal::VariableDefinition *>(definition.get()))
            values[v->nameToken.value] = v->constantValue;
    CHECK_EQ(values["A"], (int64_t)44);
    CHECK_EQ(values["B"], (int64_t)-56);
    CHECK_EQ(values["C"], (int64_t)65535);
    CHECK_EQ(values["D"], (int64_t)65);
}

TEST_CASE("analyzer: C functions don't take objects whose size isn't a multiple of 4") {
    auto r = analyze("<define>\nclass B { public a: u8; }\n<!define>\n<external>\nfn f(b: B);\n<!external>\nreturn 0;",
                     "c_odd_object");
    CHECK(firstError(*r).find("aren't supported yet") != std::string::npos);
}

// -- Floats -------------------------------------------------------------------

TEST_CASE("analyzer: float types and arithmetic") {
    CHECK(typeOf("1.5", "float_literal") == "f64");
    CHECK(typeOf("1.5 * a", "float_times_int") == "f64");
    CHECK(typeOf("f32(1.5) + 1", "f32_plus_int") == "f32");
    CHECK(typeOf("f32(1.5) + 1.0", "f32_plus_f64") == "f64");
    CHECK(typeOf("1.5 < 2", "float_compare") == "bool");
    CHECK(typeOf("-1.5", "float_negate") == "f64");
    CHECK(typeOf("i64(2.7)", "float_to_int") == "i64");
    CHECK(analyze("let x: f64 = 1; let y: f32 = 2.5; let z: f64 = y; x += 0.5; x /= 2; let i = i32(x); return i;",
                  "float_ok")->analyzeOk);
}

TEST_CASE("analyzer: what floats can't do") {
    CHECK(firstError(*analyze("let x = 1.5; let i: i32 = x; return 0;", "float_to_int_implicit"))
          == "Cannot initialize 'i' of type 'i32' with a value of type 'f64'");
    CHECK(firstError(*analyze("let x = 1.5; return x % 2;", "float_mod")) == "Cannot use '%' between 'f64' and 'i32'");
    CHECK(firstError(*analyze("let x = 1.5; return x & 1;", "float_and")) == "Cannot use '&' between 'f64' and 'i32'");
    CHECK(firstError(*analyze("let x = 1.5; if x => return 1; return 0;", "float_condition"))
          .find("got 'f64'") != std::string::npos);
    CHECK(firstError(*analyze("let n: i32 = 1; n += 0.5; return n;", "float_compound_int"))
          == "Cannot use '+=' on 'i32': the result is 'f64'");
    CHECK(firstError(*analyze("let x = 1.5; return ~x;", "float_not")) == "Cannot apply '~' to type 'f64'");
}

TEST_CASE("analyzer: float constants fold") {
    auto r = analyze("<define>\nconst A: f64 = 1.5 * 2.0 + 1;\nconst B: f32 = f32(0.5);\nconst C: i32 = i32(-7.9);\n"
                     "const D: bool = 1.5 < 2.0;\n<!define>\nreturn 0;", "float_fold");
    REQUIRE(r->analyzeOk);
    std::map<std::string, int64_t> values;
    for (const auto &definition : r->program.definitions)
        if (auto *v = dynamic_cast<Fractal::VariableDefinition *>(definition.get()))
            values[v->nameToken.value] = v->constantValue;
    double a;
    int64_t bits = values["A"];
    std::memcpy(&a, &bits, 8);
    CHECK(a == 4.0);
    uint32_t halfBits = (uint32_t)values["B"];
    float half;
    std::memcpy(&half, &halfBits, 4);
    CHECK(half == 0.5f);
    CHECK_EQ(values["C"], (int64_t)-7);
    CHECK_EQ(values["D"], (int64_t)1);
}

// -- Generics -----------------------------------------------------------------

namespace {
const std::string generics =
    "<define>\n"
    "class Box<T> { public value: T; public twice(): T { return value + value; } }\n"
    "enum Option<T> { Some(T), None }\n"
    "fn max<T>(a: T, b: T): T { if a > b => return a; return b; }\n"
    "fn zero<T>(): T { return T(0); }\n"
    "class P { public x: i32; }\n"
    "<!define>\n";
} // namespace

TEST_CASE("analyzer: generic instances are made once per type") {
    auto r = analyze(generics + "let a: Box<i32>; let b: Box<i32>; let c: Box<f64>; a.value = 1; return a.value;",
                     "generic_instances");
    REQUIRE(r->analyzeOk);
    size_t boxes = 0;
    for (const auto &definition : r->program.definitions)
        if (auto *cls = dynamic_cast<Fractal::ClassDefinition *>(definition.get()))
            if (cls->className.rfind("Box<", 0) == 0) boxes++;
    CHECK_EQ(boxes, size_t{2}); // Box<i32> and Box<f64>
}

// The type of `let x = <expr>;` after the generic definitions above.
std::string genericTypeOf(const std::string &expr, const std::string &name) {
    auto r = analyze(generics + "let w: i64 = 2; let x = " + expr + "; return 0;", name);
    if (!r->analyzeOk) return "error: " + firstError(*r);
    for (const auto &definition : r->program.definitions)
        if (auto *main = dynamic_cast<Fractal::FunctionDefinition *>(definition.get());
            main && main->nameToken.value == "main")
            if (auto *body = dynamic_cast<Fractal::CompoundStatement *>(main->functionBody.get()))
                for (auto &statement : body->statements)
                    if (auto *let = dynamic_cast<Fractal::VariableDefinition *>(statement.get());
                        let && let->nameToken.value.rfind("x", 0) == 0)
                        return let->variableType->typeName();
    return "?";
}

TEST_CASE("analyzer: type arguments are inferred, given or expected") {
    CHECK(genericTypeOf("max(3, 9)", "infer_i32") == "i32");
    CHECK(genericTypeOf("max(3, w)", "infer_widen") == "i64");
    CHECK(genericTypeOf("max(2, 1.5)", "infer_float") == "f64");
    CHECK(genericTypeOf("max::<i64>(3, 9)", "explicit_call") == "i64");
    CHECK(genericTypeOf("Box::<str> { value: \"s\" }", "explicit_object") == "Box<str>");
    CHECK(analyze(generics + "let o = Option.Some(5); let n: Option<i64> = Option.None; let e = Option::<str>.None;"
                             " let z = zero::<f64>(); return 0;", "generic_enum_values")->analyzeOk);
    // Where a value goes decides its type before the value does: the 5 converts.
    CHECK(genericTypeOf("Option.Some(5)", "enum_from_value") == "Option<i32>");
    CHECK(analyze(generics + "let n: Option<i64> = Option.Some(5); n = Option.Some(6); return 0;", "enum_expected_let")
              ->analyzeOk);
    CHECK(analyze(generics + "<define>\nfn f(): Option<f64> { return Option.Some(2); }\n<!define>\nreturn 0;",
                  "enum_expected_return")
              ->analyzeOk);
    CHECK(firstError(*analyze(generics + "let n: Option<i64> = Option.Some(\"s\"); return 0;", "enum_expected_wrong"))
          == "'Option<i64>.Some' carries a value of type 'i64', got 'str'");
}

TEST_CASE("analyzer: generic errors") {
    CHECK(firstError(*analyze(generics + "let b: Box; return 0;", "generic_missing")) == "'Box' is generic: write Box<T>");
    CHECK(firstError(*analyze(generics + "let b: Box<i32, i64>; return 0;", "generic_count"))
          == "'Box' takes 1 type argument (T), got 2");
    CHECK(firstError(*analyze(generics + "let b: P<i32>; return 0;", "not_generic"))
          == "'P' is not generic: it takes no type arguments");
    CHECK(firstError(*analyze(generics + "let q: Nope<i32>; return 0;", "generic_unknown_type")) == "Unknown type 'Nope'");
    CHECK(firstError(*analyze(generics + "let o = Option.None; return 0;", "generic_enum_unknown"))
          .find("Can't tell what 'T' is here; write Option::<T>.None") == 0);
    CHECK(firstError(*analyze(generics + "let z = zero(); return 0;", "generic_call_unknown"))
          .find("Can't tell what 'T' is in this call of 'zero'") == 0);
    CHECK(firstError(*analyze(generics + "let m = max(1, \"s\"); return 0;", "generic_conflict"))
          == "'T' of 'max' can't be both 'i32' and 'str'; write max::<...> with the types");
}

TEST_CASE("analyzer: errors inside an instance say which instance") {
    auto r = analyze(generics + "let p: P; let q: P; let m = max(p, q); return 0;", "generic_body_error");
    CHECK(!r->analyzeOk);
    REQUIRE(!r->eh.errors().empty());
    const auto &error = r->eh.errors()[0];
    CHECK(error.message == "Cannot use '>' between 'P' and 'P'");
    REQUIRE(error.notes.size() == 1);
    CHECK(error.notes[0].message == "In 'max<P>', made here");
}

TEST_CASE("analyzer: a generic class's methods are checked only when called") {
    CHECK(analyze(generics + "let b: Box<P>; b.value.x = 1; return b.value.x;", "lazy_unused")->analyzeOk);
    auto used = analyze(generics + "let b: Box<P>; let t = b.twice(); return 0;", "lazy_used");
    CHECK(firstError(*used) == "Cannot use '+' between 'P' and 'P'");
}

// -- Constructors and destructors --------------------------------------------

TEST_CASE("analyzer: init() and destroy() rules") {
    const std::string R =
        "<define>\nclass R { public id: i32; public init(id: i32) { this->id = id; } public destroy() { } }\n"
        "class P { public x: i32; }\nclass Z { public init() { } }\n";
    auto ok = [&](const std::string &defs, const std::string &body) {
        return analyze(R + defs + "<!define>\n" + body + "\nreturn 0;\n")->analyzeOk;
    };
    auto error = [&](const std::string &defs, const std::string &body) {
        return firstError(*analyze(R + defs + "<!define>\n" + body + "\nreturn 0;\n"));
    };
    auto has = [](const std::string &message, const std::string &part) {
        return message.find(part) != std::string::npos;
    };
    CHECK(ok("", "let r = R(1); let p = P(); let z: Z; let w = Z();"));
    CHECK(has(error("", "let r = R();"), "expects 1 argument"));
    CHECK(has(error("", "let r: R;"), "expects 1 argument"));            // no arguments given
    CHECK(has(error("", "let p = P(1);"), "has no init()"));
    CHECK(has(error("", "let r = R(1); let s = r;"), "can't be copied"));
    CHECK(has(error("", "let r = R(1); r = R(2);"), "can't be assigned"));
    CHECK(has(error("", "let r = R(1); r.destroy();"), "isn't called directly"));
    CHECK(has(error("", "let r = R(1); r.init(2);"), "isn't called directly"));
    CHECK(has(error("", "R(1);"), "must be stored in a variable"));
    CHECK(has(error("", "let i = R(1).id;"), "must be stored in a variable"));
    CHECK(has(error("fn f(r: R) { }\n", ""), "Parameter 'r' cannot hold a 'R' by value"));
    CHECK(ok("fn f(r: (R)) { }\n", "let r = R(1); f(&r);"));
    CHECK(has(error("class Q { public r: R; }\n", ""), "Field 'r' of class 'Q' cannot hold"));
    CHECK(has(error("let g: R;\n", ""), "Global variable 'g' cannot hold"));
    CHECK(has(error("", "let rs: [R, 2];"), "Array 'rs' cannot hold"));
    CHECK(ok("fn make(): R { let r = R(1); return r; }\nfn fresh(): R { return R(2); }\n", "let a = make(); let b = fresh();"));
    CHECK(has(error("class S { public r: (R); public init() { } public destroy(): i32 { return 0; } }\n", ""),
              "destroy() can't return a value"));
    CHECK(has(error("class S { public destroy(x: i32) { } }\n", ""), "destroy() takes no parameters"));
    CHECK(has(error("class S { private init() { } }\n", "let s = S();"), "is private"));
    // Generic classes: the type is given, or expected.
    const std::string box = "class B<T> { public v: T; public init(v: T) { this->v = v; } public destroy() { } }\n";
    CHECK(ok(box, "let a = B::<i64>(1); let b: B<f64> = B(2.5); let c: B<i32>;") == false); // c needs an argument
    CHECK(ok(box, "let a = B::<i64>(1); let b: B<f64> = B(2.5);"));
    // Or taken from init()'s arguments: B(1) is a B<i32>, B(&n) a B<(i64)>.
    CHECK(ok(box, "let a = B(1); let n: i64 = 2; let p = B(&n); let x: i32 = a.v; let y: (i64) = p.v;"));
    CHECK(ok("class Two<A, C> { public a: A; public c: C; public init(a: A, c: C) { this->a = a; this->c = c; } }\n",
             "let t = Two(1, 2.5); let d: f64 = t.c;"));
    CHECK(has(error("class E<T> { public x: i32; public init() { } }\n", "let e = E();"),
              "Can't tell what 'T' is from the arguments of 'E(...)'"));
}

TEST_CASE("analyzer: between equal sizes the unsigned type wins") {
    auto ok = [](const std::string &code) {
        return analyze("<define>\nfn f(u: u32, i: i32, w: u64, l: i64, x: f64) { " + code + " }\n<!define>\nreturn 0;\n",
                       "unsigned")->analyzeOk;
    };
    // An (T) pointer only takes the address of exactly a T.
    CHECK(ok("let r = u + i; let p: (u32) = &r;"));
    CHECK(ok("let r = i + u; let p: (u32) = &r;"));
    CHECK(ok("let r = l * w; let p: (u64) = &r;"));
    CHECK(ok("let r = u + l; let p: (i64) = &r;")); // the wider type still wins
    CHECK(!ok("let r = u + i; let p: (i32) = &r;"));
}

// Used to call itself forever.
TEST_CASE("analyzer: a float comparison inside an array index") {
    CHECK(analyze("<define>\nfn f(x: f64): i32 { let a = [1, 2]; return a[i32(x < 1.0)]; }\n<!define>\nreturn 0;\n",
                  "float_index")->analyzeOk);
}
