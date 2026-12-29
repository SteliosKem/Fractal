// test_parser.cpp
// Unit tests for Fractal::Parser. Each test lexes a small source into tokens,
// runs the parser, and inspects the resulting AST shape.

#include "test_framework.h"

#include "Error/Error.h"
#include "Lexer/Lexer.h"
#include "Parser/Parser.h"
#include "Utilities.h"

#include <filesystem>

namespace {

// Lex `source` into a token list. Tests assume no lex errors; if a parse test
// needs a malformed source, use lexExpectError() instead.
Fractal::TokenList lexSource(const std::string &source, const std::string &name,
                             Fractal::ErrorHandler &eh) {
    auto path = std::filesystem::temp_directory_path() / ("fractal_parsetest_" + name + ".frc");
    Fractal::writeFile(source, path);
    Fractal::Lexer lexer(&eh);
    lexer.analyze(path);
    auto tokens = lexer.getTokenList();
    std::error_code ec;
    std::filesystem::remove(path, ec);
    return tokens;
}

// Convenience: run a full lex+parse and return the populated ProgramFile.
// The ProgramFile owns unique_ptr<AST> trees, so ParseResult must be
// move-only — we never need to copy it in a test.
struct ParseResult {
    bool ok;
    Fractal::ProgramFile program;
    size_t errorCount;
    std::vector<Fractal::Error> errors;
};

ParseResult parse(const std::string &source, const std::string &name = "anon") {
    Fractal::ErrorHandler eh;
    auto tokens = lexSource(source, name, eh);
    Fractal::Parser parser(&eh);
    bool ok = parser.parse(tokens);
    return ParseResult{ok, std::move(parser.program()), eh.errorCount(), eh.errors()};
}

// Test-only cast helper: with unique_ptr AST nodes we can no longer use
// std::static_pointer_cast, so the equivalent is a raw downcast on .get().
template <class T, class U>
T *as(const std::unique_ptr<U> &p) {
    return static_cast<T *>(p.get());
}

} // namespace

TEST_CASE("parser: empty source produces empty program") {
    auto r = parse("", "empty");
    CHECK(r.ok);
    CHECK_EQ(r.program.statements.size(), size_t{0});
    CHECK_EQ(r.program.definitions.size(), size_t{0});
}

TEST_CASE("parser: function definition inside <define> block") {
    auto r = parse("<define> fn foo(): i32 { return 1; } <!define>", "fn_simple");
    CHECK(r.ok);
    REQUIRE_EQ(r.program.definitions.size(), size_t{1});
    auto &def = r.program.definitions[0];
    CHECK(dynamic_cast<Fractal::FunctionDefinition*>(def.get()) != nullptr);
    auto fn = as<Fractal::FunctionDefinition>(def);
    CHECK_EQ(fn->nameToken.value, std::string("foo"));
    CHECK_EQ(fn->parameterList.size(), size_t{0});
}

TEST_CASE("parser: function with parameters") {
    auto r = parse("<define> fn add(a: i32, b: i32): i32 { return a + b; } <!define>", "fn_params");
    CHECK(r.ok);
    REQUIRE_EQ(r.program.definitions.size(), size_t{1});
    auto fn = as<Fractal::FunctionDefinition>(r.program.definitions[0]);
    REQUIRE_EQ(fn->parameterList.size(), size_t{2});
    CHECK_EQ(fn->parameterList[0]->nameToken.value, std::string("a"));
    CHECK_EQ(fn->parameterList[1]->nameToken.value, std::string("b"));
}

TEST_CASE("parser: top-level statements outside <define> are program statements") {
    auto r = parse("let x: i32 = 5;", "top_let");
    CHECK(r.ok);
    REQUIRE_EQ(r.program.statements.size(), size_t{1});
    CHECK(dynamic_cast<Fractal::VariableDefinition*>(r.program.statements[0].get()) != nullptr);
}

TEST_CASE("parser: const variable") {
    auto r = parse("const PI: i32 = 3;", "const");
    CHECK(r.ok);
    REQUIRE_EQ(r.program.statements.size(), size_t{1});
    auto var = as<Fractal::VariableDefinition>(r.program.statements[0]);
    CHECK(var->isConst);
    CHECK_EQ(var->nameToken.value, std::string("PI"));
}

TEST_CASE("parser: binary precedence — a + b * c groups as a + (b * c)") {
    auto r = parse("let x: i32 = 1 + 2 * 3;", "prec");
    CHECK(r.ok);
    REQUIRE_EQ(r.program.statements.size(), size_t{1});
    auto var = as<Fractal::VariableDefinition>(r.program.statements[0]);
    REQUIRE(var->initializer != nullptr);
    REQUIRE(dynamic_cast<Fractal::BinaryOperation*>(var->initializer.get()) != nullptr);
    auto top = as<Fractal::BinaryOperation>(var->initializer);
    // Top operator is + (lower precedence), right side is the * subtree.
    CHECK_EQ((int)top->operatorToken.type, (int)Fractal::PLUS);
    REQUIRE(dynamic_cast<Fractal::BinaryOperation*>(top->right.get()) != nullptr);
    auto rhs = as<Fractal::BinaryOperation>(top->right);
    CHECK_EQ((int)rhs->operatorToken.type, (int)Fractal::STAR);
}

TEST_CASE("parser: function call expression") {
    auto r = parse("foo(1, 2, 3);", "call");
    CHECK(r.ok);
    REQUIRE_EQ(r.program.statements.size(), size_t{1});
    auto stmt = as<Fractal::ExpressionStatement>(r.program.statements[0]);
    REQUIRE(dynamic_cast<Fractal::Call*>(stmt->expression.get()) != nullptr);
    auto call = as<Fractal::Call>(stmt->expression);
    CHECK_EQ(call->funcToken.value, std::string("foo"));
    CHECK_EQ(call->argumentList.size(), size_t{3});
}

TEST_CASE("parser: if/else statement") {
    auto r = parse("if 1 == 1 => { let x: i32 = 1; } else { let y: i32 = 2; }", "if_else");
    CHECK(r.ok);
    REQUIRE_EQ(r.program.statements.size(), size_t{1});
    REQUIRE(dynamic_cast<Fractal::IfStatement*>(r.program.statements[0].get()) != nullptr);
    auto ifs = as<Fractal::IfStatement>(r.program.statements[0]);
    CHECK(ifs->condition != nullptr);
    CHECK(ifs->ifBody != nullptr);
    CHECK(ifs->elseBody != nullptr);
}

TEST_CASE("parser: while statement") {
    auto r = parse("while 1 < 5 => { break; }", "while");
    CHECK(r.ok);
    REQUIRE_EQ(r.program.statements.size(), size_t{1});
    CHECK(dynamic_cast<Fractal::WhileStatement*>(r.program.statements[0].get()) != nullptr);
}

TEST_CASE("parser: missing semicolon reports an error") {
    auto r = parse("let x: i32 = 1", "missing_semi");
    CHECK(!r.ok);
}

TEST_CASE("parser: <define> block accepts multiple definitions") {
    auto src =
        "<define>\n"
        "fn a(): i32 { return 1; }\n"
        "fn b(): i32 { return 2; }\n"
        "<!define>\n";
    auto r = parse(src, "multi_def");
    CHECK(r.ok);
    CHECK_EQ(r.program.definitions.size(), size_t{2});
}

// Panic-mode recovery: after an error the parser skips to the next statement
// and keeps going, so independent errors in one file are all reported.
TEST_CASE("parser: recovers after an error and reports later errors too") {
    auto r = parse(
        "<define>\n"
        "fn a(): i32 { let x: i32 = ; return 1; }\n"
        "fn b(): i32 { return 2 }\n"
        "fn main(): i32 { return 0; }\n"
        "<!define>",
        "recover");
    CHECK(!r.ok);
    CHECK_EQ(r.errorCount, size_t{2});
}

TEST_CASE("parser: integer literal too large for 64 bits is an error, not a crash") {
    auto r = parse("<define> fn main(): i32 { return 99999999999999999999; } <!define>",
                   "huge_literal");
    CHECK(!r.ok);
}

TEST_CASE("parser: array size must be an integer or a name") {
    auto r = parse("<define> fn main(): i32 { let a: [i32, 1.5]; return 0; } <!define>",
                   "array_size");
    CHECK(!r.ok);
}

// -- Diagnostics: messages and locations -----------------------------------

TEST_CASE("parser: 'expected an expression' points at the offending token") {
    std::string src = "<define> fn main(): i32 { return 1 + ; } <!define>";
    auto r = parse(src, "expr_pos");
    REQUIRE_EQ(r.errors.size(), size_t{1});
    CHECK(r.errors[0].message.find("found ';'") != std::string::npos);
    CHECK_EQ(r.errors[0].position.startIndex, (uint32_t)src.find(';'));
}

TEST_CASE("parser: missing '}' is reported as such, once") {
    auto r = parse("<define>\nfn main(): i32 {\n    return 0;\n<!define>", "missing_brace");
    REQUIRE_EQ(r.errors.size(), size_t{1});
    CHECK(r.errors[0].message.find("to close the block opened on line 2") != std::string::npos);
    CHECK(r.errors[0].message.find("'<!define>'") != std::string::npos);
}

TEST_CASE("parser: missing ';' points just after the previous token") {
    std::string src = "<define>\nfn main(): i32 {\n    let x: i32 = 1\n    return x;\n}\n<!define>";
    auto r = parse(src, "missing_semi_pos");
    REQUIRE_EQ(r.errors.size(), size_t{1});
    CHECK_EQ(r.errors[0].position.line, uint32_t{3});
    CHECK_EQ(r.errors[0].position.startIndex, (uint32_t)(src.find("= 1") + 3));
}

TEST_CASE("parser: a definition outside <define> gives one clear error") {
    auto r = parse("fn main(): i32 { return 0; }", "fn_outside");
    REQUIRE_EQ(r.errors.size(), size_t{1});
    CHECK(r.errors[0].message.find("must be inside <define>") != std::string::npos);
}

TEST_CASE("parser: unknown decorator does not cascade") {
    auto r = parse("<define> @foo fn f(): i32 { return 0; } fn main(): i32 { return 0; } <!define>",
                   "bad_decorator");
    CHECK_EQ(r.errors.size(), size_t{1});
}

TEST_CASE("parser: the index is a full expression (a[i + 1])") {
    auto r = parse("<define> fn main(): i32 { return a[i + 1]; } <!define>", "index_expr");
    CHECK(r.ok);
}

TEST_CASE("parser: `return;` without a value parses") {
    auto r = parse("<define> fn f() { return; } <!define>", "bare_return");
    CHECK(r.ok);
}

// -- Files: expects and <external> --------------------------------------------

TEST_CASE("parser: expects records parameters and return type") {
    auto r = parse("expects(a: i32, b: (i64)): i64;\nreturn a;", "expects_ok");
    CHECK(r.ok);
    REQUIRE(r.program.expects != nullptr);
    REQUIRE(r.program.expects->parameters.size() == 2);
    CHECK(r.program.expects->parameters[0]->nameToken.value == "a");
    CHECK(r.program.expects->parameters[1]->nameToken.value == "b");
    CHECK(r.program.expects->returnType->typeName() == "i64");
    CHECK_EQ(r.program.statements.size(), size_t{1});
    CHECK_EQ(r.program.codePosition.line, (uint32_t)1);
}

TEST_CASE("parser: expects without a return type returns nothing") {
    auto r = parse("expects();", "expects_empty");
    CHECK(r.ok);
    REQUIRE(r.program.expects != nullptr);
    CHECK(r.program.expects->parameters.empty());
    CHECK(r.program.expects->returnType->typeName() == "null");
}

TEST_CASE("parser: expects may follow definitions but not code") {
    auto ok = parse("<define> fn f(): i32 { return 1; } <!define>\nexpects(a: i32);\nreturn;",
                    "expects_after_define");
    CHECK(ok.ok);
    auto late = parse("let x = 1;\nexpects(a: i32);", "expects_late");
    CHECK(!late.ok);
    CHECK(late.errors[0].message.find("must come before") != std::string::npos);
    auto twice = parse("expects(a: i32);\nexpects(b: i32);", "expects_twice");
    CHECK(!twice.ok);
    CHECK(twice.errors[0].message.find("only have one 'expects'") != std::string::npos);
}

TEST_CASE("parser: expects is rejected inside blocks and functions") {
    auto block = parse("if 1 => { expects(a: i32); }", "expects_block");
    CHECK(!block.ok);
    CHECK(block.errors[0].message.find("top-level code") != std::string::npos);
    auto fn = parse("<define> fn f() { expects(a: i32); } <!define>", "expects_fn");
    CHECK(!fn.ok);
}

TEST_CASE("parser: <external> marks every declaration external") {
    auto r = parse("<external>\nfn puts(s: str): i32;\nfn abs(x: i32): i32;\n<!external>",
                   "external_ok");
    CHECK(r.ok);
    REQUIRE(r.program.definitions.size() == 2);
    for (auto &definition : r.program.definitions) {
        auto *decorated = dynamic_cast<Fractal::DecoratedDefinition *>(definition.get());
        REQUIRE(decorated != nullptr);
        CHECK(decorated->decorator == Fractal::Decorator::External);
    }
}

TEST_CASE("parser: <external> keeps an explicit @external and rejects bodies") {
    auto explicitDecorator = parse("<external> @external fn abs(x: i32): i32; <!external>",
                                   "external_explicit");
    CHECK(explicitDecorator.ok);
    auto body = parse("<external> fn f(): i32 { return 1; } <!external>", "external_body");
    CHECK(!body.ok);
    CHECK(body.errors[0].message.find("instead of a body") != std::string::npos);
    auto internal = parse("<external> @internal fn f(): i32; <!external>", "external_internal");
    CHECK(!internal.ok);
    auto cls = parse("<external> class C { } <!external>", "external_class");
    CHECK(!cls.ok);
}

TEST_CASE("parser: sections must be closed by their own marker") {
    auto r = parse("<external> fn abs(x: i32): i32; <!define>", "external_mismatch");
    CHECK(!r.ok);
    CHECK(r.errors[0].message.find("'<!external>'") != std::string::npos);
}

// -- Classes ----------------------------------------------------------------

TEST_CASE("parser: class fields and methods are written without let / fn") {
    auto r = parse("<define> class P { public x: i32; private y: (P); public len(a: i32): i32 { return a; } } <!define>",
                   "class_members");
    CHECK(r.ok);
    REQUIRE(r.program.definitions.size() == 1);
    auto *cls = dynamic_cast<Fractal::ClassDefinition *>(r.program.definitions[0].get());
    REQUIRE(cls != nullptr);
    REQUIRE(cls->definitions.size() == 3);
    auto *x = dynamic_cast<Fractal::VariableDefinition *>(cls->definitions[0].first.get());
    REQUIRE(x != nullptr);
    CHECK(x->nameToken.value == "x");
    CHECK(cls->definitions[0].second == Fractal::ClassDecoration::Public);
    CHECK(cls->definitions[1].second == Fractal::ClassDecoration::Private);
    auto *len = dynamic_cast<Fractal::FunctionDefinition *>(cls->definitions[2].first.get());
    REQUIRE(len != nullptr);
    CHECK(len->nameToken.value == "len");
    CHECK_EQ(len->parameterList.size(), size_t{1});
}

TEST_CASE("parser: let / fn in a class point to the new syntax") {
    auto field = parse("<define> class P { public let x: i32; } <!define>", "class_old_field");
    CHECK(!field.ok);
    REQUIRE(field.errorCount == 1);
    CHECK(field.errors[0].message.find("without 'let'") != std::string::npos);
    auto method = parse("<define> class P { private fn f() { } } <!define>", "class_old_method");
    CHECK(!method.ok);
    REQUIRE(method.errorCount == 1);
    CHECK(method.errors[0].message.find("without 'fn'") != std::string::npos);
}

TEST_CASE("parser: fields can have initial values") {
    auto r = parse("<define> class P { public x: i32 = 3; public xs: [i32, 2] = [1, 2]; } <!define>",
                   "class_field_init");
    CHECK(r.ok);
    auto *cls = dynamic_cast<Fractal::ClassDefinition *>(r.program.definitions[0].get());
    REQUIRE(cls != nullptr);
    auto *x = dynamic_cast<Fractal::VariableDefinition *>(cls->definitions[0].first.get());
    REQUIRE(x != nullptr);
    CHECK(x->initializer != nullptr);
}

TEST_CASE("parser: this is an expression") {
    auto r = parse("<define> class P { public x: i32; public f(): i32 { return this->x; } } <!define>", "this_expr");
    CHECK(r.ok);
}

TEST_CASE("parser: object literals") {
    auto r = parse("let v = Vec { x: 1, y: f(2) }; let e = Vec { }; let w = Vec {x: 1,};", "object_literal");
    CHECK(r.ok);
    REQUIRE(r.program.statements.size() == 3);
    auto *let = dynamic_cast<Fractal::VariableDefinition *>(r.program.statements[0].get());
    REQUIRE(let != nullptr);
    auto *literal = dynamic_cast<Fractal::ObjectLiteral *>(let->initializer.get());
    REQUIRE(literal != nullptr);
    CHECK(literal->classToken.value == "Vec");
    REQUIRE(literal->fields.size() == 2);
    CHECK(literal->fields[1].name.value == "y");
}

TEST_CASE("parser: a name before a block is not an object literal") {
    // `x {` without `field:` after it stays a name (here: a syntax error
    // about the missing `=>`, not about an object literal).
    auto r = parse("if x { y = 1; }", "not_object_literal");
    CHECK(!r.ok);
    CHECK(r.errors[0].message.find("object") == std::string::npos);
}

// -- Operators ----------------------------------------------------------------

namespace {
// The binary operation at the top of `let x = <expr>;`.
Fractal::BinaryOperation *topBinary(ParseResult &r) {
    auto *let = dynamic_cast<Fractal::VariableDefinition *>(r.program.statements[0].get());
    return let ? dynamic_cast<Fractal::BinaryOperation *>(let->initializer.get()) : nullptr;
}
} // namespace

TEST_CASE("parser: bitwise operators bind tighter than comparisons") {
    auto r = parse("let x = a & 1 == 0;", "prec_and_eq");
    REQUIRE(r.ok);
    auto *top = topBinary(r);
    REQUIRE(top != nullptr);
    CHECK_EQ((int)top->operatorToken.type, (int)Fractal::EQUAL_EQUAL); // (a & 1) == 0
}

TEST_CASE("parser: precedence of | ^ & << + *") {
    // a | b ^ c & d << e + f * g  ==  a | (b ^ (c & (d << (e + (f * g)))))
    auto r = parse("let x = a | b ^ c & d << e + f * g;", "prec_chain");
    REQUIRE(r.ok);
    auto *op = topBinary(r);
    const Fractal::TokenType order[] = {Fractal::PIPE, Fractal::CAP, Fractal::AMPERSAND,
                                        Fractal::LESS_LESS, Fractal::PLUS, Fractal::STAR};
    for (auto expected : order) {
        REQUIRE(op != nullptr);
        CHECK_EQ((int)op->operatorToken.type, (int)expected);
        op = dynamic_cast<Fractal::BinaryOperation *>(op->right.get());
    }
}

TEST_CASE("parser: % binds like * and /") {
    auto r = parse("let x = a + b % c;", "prec_mod");
    REQUIRE(r.ok);
    auto *top = topBinary(r);
    REQUIRE(top != nullptr);
    CHECK_EQ((int)top->operatorToken.type, (int)Fractal::PLUS);
}

TEST_CASE("parser: true, false and compound assignment") {
    auto r = parse("let b = true; x <<= 2; a[i] %= 3;", "bool_compound");
    REQUIRE(r.ok);
    auto *let = dynamic_cast<Fractal::VariableDefinition *>(r.program.statements[0].get());
    REQUIRE(let != nullptr);
    auto *literal = dynamic_cast<Fractal::IntegerLiteral *>(let->initializer.get());
    REQUIRE(literal != nullptr);
    CHECK(literal->isBoolean);
    CHECK_EQ(literal->value, (int64_t)1);
    auto *statement = dynamic_cast<Fractal::ExpressionStatement *>(r.program.statements[1].get());
    REQUIRE(statement != nullptr);
    auto *assign = dynamic_cast<Fractal::Assignment *>(statement->expression.get());
    REQUIRE(assign != nullptr);
    CHECK(assign->isCompound());
    CHECK_EQ((int)assign->operatorToken.type, (int)Fractal::LESS_LESS_EQUAL);
}

// -- Enums ----------------------------------------------------------------------

TEST_CASE("parser: enums with and without values") {
    auto r = parse("<define> enum Color { Red, Green = 5, Blue, } enum One { A } <!define>", "enum_parse");
    REQUIRE(r.ok);
    REQUIRE(r.program.definitions.size() == 2);
    auto *color = dynamic_cast<Fractal::EnumDefinition *>(r.program.definitions[0].get());
    REQUIRE(color != nullptr);
    CHECK(color->nameToken.value == "Color");
    REQUIRE(color->members.size() == 3);
    CHECK(color->members[0].value == nullptr);
    CHECK(color->members[1].value != nullptr);
    CHECK(color->members[2].name.value == "Blue");
}

TEST_CASE("parser: enum errors don't end the definitions") {
    auto r = parse("<define>\nenum E { A B, C }\nenum F { }\nenum G { 3 }\nfn f(): i32 { return 1; }\n<!define>",
                   "enum_errors");
    CHECK(!r.ok);
    REQUIRE(r.errorCount == 3);
    CHECK(r.errors[0].message == "Expected ',' or '}' after enum value 'A', found 'B'");
    CHECK(r.errors[1].message == "Enum 'F' needs at least one value");
    CHECK(r.errors[2].message == "Expected an enum value name, found '3'");
    // The function after the enums was still read.
    bool sawFunction = false;
    for (auto &definition : r.program.definitions)
        if (dynamic_cast<Fractal::FunctionDefinition *>(definition.get())) sawFunction = true;
    CHECK(sawFunction);
}

TEST_CASE("parser: enums can't be external") {
    auto r = parse("<external> enum E { A } <!external>", "enum_external");
    CHECK(!r.ok);
    CHECK(r.errors[0].message.find("Enums cannot be external") != std::string::npos);
}

// -- Casts ----------------------------------------------------------------------

TEST_CASE("parser: type(expr) is an explicit cast") {
    auto r = parse("let x = i32(a + 1); let b = bool(n); let c = Color(2);", "cast_parse");
    REQUIRE(r.ok);
    auto *let = dynamic_cast<Fractal::VariableDefinition *>(r.program.statements[0].get());
    REQUIRE(let != nullptr);
    auto *cast = dynamic_cast<Fractal::CastExpression *>(let->initializer.get());
    REQUIRE(cast != nullptr);
    CHECK(cast->isExplicit);
    CHECK(cast->target->typeName() == "i32");
    // An enum's conversion looks like a call; the analyzer turns it into a cast.
    auto *enumLet = dynamic_cast<Fractal::VariableDefinition *>(r.program.statements[2].get());
    CHECK(dynamic_cast<Fractal::Call *>(enumLet->initializer.get()) != nullptr);
    auto bare = parse("let x = i32 + 1;", "cast_bare");
    CHECK(!bare.ok);
    CHECK(bare.errors[0].message.find("Expected '(' after 'i32'") != std::string::npos);
}

// -- match ----------------------------------------------------------------------

TEST_CASE("parser: match arms, several values per arm, else and a trailing ;") {
    auto r = parse("match x { 1 => ; 2, 3 => { y = 1; } else => y = 2; };", "match_parse");
    REQUIRE(r.ok);
    REQUIRE(r.program.statements.size() == 1);
    auto *m = dynamic_cast<Fractal::MatchStatement *>(r.program.statements[0].get());
    REQUIRE(m != nullptr);
    REQUIRE(m->arms.size() == 3);
    CHECK(m->arms[0].values.size() == 1);
    CHECK(dynamic_cast<Fractal::NullStatement *>(m->arms[0].body.get()) != nullptr);
    CHECK(m->arms[1].values.size() == 2);
    CHECK(m->arms[2].isElse);
}

TEST_CASE("parser: a match subject followed by { is not an object literal") {
    auto r = parse("match v { a => ; }", "match_not_literal");
    REQUIRE(r.ok);
    auto *m = dynamic_cast<Fractal::MatchStatement *>(r.program.statements[0].get());
    REQUIRE(m != nullptr);
    CHECK(dynamic_cast<Fractal::Identifier *>(m->subject.get()) != nullptr);
}

TEST_CASE("parser: match errors") {
    auto empty = parse("match x { }", "match_empty");
    CHECK(!empty.ok);
    CHECK(empty.errors[0].message == "A match needs at least one arm");
    auto missing = parse("match x { 1 => ; 2 => }\nreturn 0;", "match_missing_body");
    CHECK(!missing.ok);
    REQUIRE(missing.errorCount == 1);
    CHECK(missing.errors[0].message == "Expected a statement after '=>'; write ';' for an arm that does nothing");
}

TEST_CASE("parser: enum variants can carry a value's type") {
    auto r = parse("<define> enum Node { Leaf(i32), Text(str), Pair((Node)), Empty } <!define>", "enum_payloads");
    REQUIRE(r.ok);
    auto *node = dynamic_cast<Fractal::EnumDefinition *>(r.program.definitions[0].get());
    REQUIRE(node != nullptr);
    REQUIRE(node->members.size() == 4);
    REQUIRE(node->members[0].payload != nullptr);
    CHECK(node->members[0].payload->typeName() == "i32");
    CHECK(node->members[2].payload->typeName() == "(Node)");
    CHECK(node->members[3].payload == nullptr);
}

TEST_CASE("parser: ... ends a C function's parameters") {
    auto r = parse("<external> fn printf(format: str, ...): i32; <!external>", "variadic_parse");
    REQUIRE(r.ok);
    auto *decorated = dynamic_cast<Fractal::DecoratedDefinition *>(r.program.definitions[0].get());
    REQUIRE(decorated != nullptr);
    auto *f = dynamic_cast<Fractal::FunctionDefinition *>(decorated->definition.get());
    REQUIRE(f != nullptr);
    CHECK(f->variadic);
    CHECK_EQ(f->parameterList.size(), size_t{1});
    auto notLast = parse("<external> fn f(..., a: i32); <!external>", "variadic_not_last");
    CHECK(!notLast.ok);
    CHECK(notLast.errors[0].message == "'...' must be the last parameter");
}

// -- Generics -----------------------------------------------------------------

TEST_CASE("parser: generic definitions are templates") {
    auto r = parse("<define> class Box<T> { public value: T; } enum Option<T> { Some(T), None }"
                   " fn max<T>(a: T, b: T): T { return a; } <!define>", "generic_defs");
    REQUIRE(r.ok);
    REQUIRE(r.program.definitions.size() == 3);
    auto *box = dynamic_cast<Fractal::GenericDefinition *>(r.program.definitions[0].get());
    REQUIRE(box != nullptr);
    CHECK(box->kind == Fractal::GenericDefinition::Kind::Class);
    CHECK(box->nameToken.value == "Box");
    REQUIRE(box->parameters.size() == 1);
    CHECK(box->parameters[0].value == "T");
    CHECK(box->tokens.back().type == Fractal::SPECIAL_EOF);
    auto *max = dynamic_cast<Fractal::GenericDefinition *>(r.program.definitions[2].get());
    REQUIRE(max != nullptr);
    CHECK(max->kind == Fractal::GenericDefinition::Kind::Function);
}

TEST_CASE("parser: type arguments in types and expressions, and >> closing two lists") {
    auto r = parse("let a: Box<Box<i64>>; let b = max::<i64>(1, 2); let c = Box::<i32> { value: 1 };"
                   " let d = Option::<str>.None;", "generic_args");
    REQUIRE(r.ok);
    auto *a = dynamic_cast<Fractal::VariableDefinition *>(r.program.statements[0].get());
    REQUIRE(a != nullptr);
    CHECK(a->variableType->typeName() == "Box<Box<i64>>");
    auto *b = dynamic_cast<Fractal::VariableDefinition *>(r.program.statements[1].get());
    auto *call = dynamic_cast<Fractal::Call *>(b->initializer.get());
    REQUIRE(call != nullptr);
    REQUIRE(call->typeArgs.size() == 1);
    auto *c = dynamic_cast<Fractal::VariableDefinition *>(r.program.statements[2].get());
    auto *object = dynamic_cast<Fractal::ObjectLiteral *>(c->initializer.get());
    REQUIRE(object != nullptr);
    CHECK(object->typeArgs.size() == 1);
}

TEST_CASE("parser: a method with its own type parameters is a template") {
    auto r = parse("<define> class C { public f<T>(x: T) { } } <!define>", "generic_method");
    REQUIRE(r.ok);
    auto *c = dynamic_cast<Fractal::ClassDefinition *>(r.program.definitions[0].get());
    REQUIRE(c != nullptr);
    REQUIRE(c->definitions.size() == (size_t)1);
    auto *g = dynamic_cast<Fractal::GenericDefinition *>(c->definitions[0].first.get());
    REQUIRE(g != nullptr);
    CHECK_EQ(g->nameToken.value, "f");
    CHECK_EQ(g->parameters.size(), (size_t)1);
}
