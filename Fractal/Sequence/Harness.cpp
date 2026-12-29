// Harness.cpp
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include "Harness.h"
#include "Lexer/Lexer.h"
#include "Parser/Clone.h"
#include "Parser/Parser.h"
#include "Utilities.h"
#include "json.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <set>
#if !defined(_WIN32) && !defined(_WIN64)
#include <sys/wait.h>
#endif

namespace Fractal {

namespace {

std::string quoted(const std::filesystem::path& path) { return "\"" + path.string() + "\""; }

int exitCode(int status) {
#if defined(_WIN32) || defined(_WIN64)
    return status;
#else
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
#endif
}

// Generated code is written to a file, so errors in it can show it.
bool parseText(const std::string& text, const std::filesystem::path& path, ErrorHandler& errorHandler, ProgramFile& out) {
    writeFile(text, path);
    Lexer lexer(&errorHandler);
    if (!lexer.analyze(path)) return false;
    Parser parser(&errorHandler);
    if (!parser.parse(lexer.getTokenList())) return false;
    out = std::move(parser.program());
    out.sourcePath = path;
    return true;
}

// `$"..."` statements of generated code print their text.
void printStrings(StatementList& statements) {
    for (auto& statement : statements)
        if (auto* expression = dynamic_cast<ExpressionStatement*>(statement.get()))
            if (auto* text = dynamic_cast<InterpolatedString*>(expression->expression.get()))
                text->printed = text->lenient = true;
}

FunctionDefinition* functionOf(Definition* definition) {
    if (auto* decorated = dynamic_cast<DecoratedDefinition*>(definition)) return functionOf(decorated->definition.get());
    return dynamic_cast<FunctionDefinition*>(definition);
}

std::string stringLiteral(const std::string& text) {
    std::string result = "\"";
    for (char c : text) {
        if (c == '"' || c == '\\') result += '\\';
        if (c == '\n') result += "\\n";
        else result += c;
    }
    return result + "\"";
}

std::string usage(const std::filesystem::path& file, const ExpectsClause& expects) {
    std::string text = "Fractal run " + file.string();
    for (const auto& p : expects.parameters) {
        const std::string one = p->nameToken.value + ": " + p->type->typeName();
        text += p->defaultValue ? " [" + one + "]" : " <" + one + ">";
    }
    return text;
}

bool isNumber(const std::string& text) {
    if (text.empty()) return false;
    char* end = nullptr;
    std::strtod(text.c_str(), &end);
    return *end == 0;
}

constexpr const char* Start = "@@fractal:start:";
constexpr const char* Pass = "@@fractal:pass:";
constexpr const char* Fail = "@@fractal:fail:";
constexpr const char* And = "@@fractal:and:";
constexpr const char* End = "@@fractal:end";

} // namespace

bool declaresExternals(const std::filesystem::path& file) {
    if (!std::filesystem::exists(file)) return false;
    ErrorHandler ignored;
    Lexer lexer(&ignored);
    if (!lexer.analyze(file)) return false;
    Parser parser(&ignored);
    if (!parser.parse(lexer.getTokenList())) return false;
    for (const auto& definition : parser.program().definitions)
        if (auto* decorated = dynamic_cast<DecoratedDefinition*>(definition.get());
            decorated && decorated->decorator == Decorator::External)
            return true;
    return false;
}

int runExecutable(const std::filesystem::path& program) {
    return exitCode(std::system(quoted(std::filesystem::absolute(program)).c_str()));
}

// -- Fractal run ------------------------------------------------------------------

bool RunHarness::prepare(std::vector<ProgramFile>& files, size_t& mainFile, ErrorHandler& errorHandler) {
    ProgramFile& file = files[mainFile];
    if (!file.expects) {
        if (m_arguments.empty()) return true;
        errorHandler.reportError({ "'" + m_file.filename().string() + "' takes no arguments: it has no 'expects'",
                                   file.codePosition });
        return false;
    }
    const std::string name = m_file.stem().string();
    std::string call;
    if (!callText(name, *file.expects, call, errorHandler)) return false;
    const bool returns = !isFundamental(file.expects->returnType, BasicType::Null);
    ProgramFile generated;
    if (!parseText(returns ? "$\"{" + call + "}\\n\";\n" : call + ";\n", m_folder / "run.frc", errorHandler, generated))
        return false;
    printStrings(generated.statements);
    files.push_back(std::move(generated));
    mainFile = files.size() - 1;
    return true;
}

// `square(5)`: the call, with each argument written the way its type is.
bool RunHarness::callText(const std::string& name, const ExpectsClause& expects, std::string& text,
                          ErrorHandler& errorHandler) {
    auto fail = [&](const std::string& message) {
        Error error{ message, {} };
        error.detail = "Usage: " + usage(m_file, expects);
        errorHandler.reportError(error);
        return false;
    };
    const ParameterList& parameters = expects.parameters;
    std::vector<const std::string*> values(parameters.size(), nullptr);
    size_t position = 0;
    for (size_t i = 0; i < m_arguments.size(); i++) {
        const std::string& argument = m_arguments[i];
        if (argument.rfind("--", 0) == 0 && argument.size() > 2) {
            size_t k = 0;
            while (k < parameters.size() && parameters[k]->nameToken.value != argument.substr(2)) k++;
            if (k == parameters.size()) return fail("'" + name + "' has no parameter '" + argument.substr(2) + "'");
            if (i + 1 == m_arguments.size()) return fail("'" + argument + "' needs a value after it");
            if (values[k]) return fail("'" + parameters[k]->nameToken.value + "' is given twice");
            values[k] = &m_arguments[++i];
            continue;
        }
        while (position < values.size() && values[position]) position++;
        if (position == values.size())
            return fail("'" + name + "' takes " + std::to_string(parameters.size()) + " argument"
                        + (parameters.size() == 1 ? "" : "s") + ", so '" + argument + "' is one too many");
        values[position] = &argument;
    }

    text = name + "(";
    bool first = true;
    for (size_t k = 0; k < parameters.size(); k++) {
        const Parameter& p = *parameters[k];
        const std::string& label = p.nameToken.value;
        if (!values[k]) {
            if (p.defaultValue) continue;
            return fail("Missing a value for '" + label + "' (" + p.type->typeName() + ")");
        }
        const std::string& value = *values[k];
        std::string written;
        const std::string wrong = "'" + value + "' isn't a value for '" + label + "' (" + p.type->typeName() + ")";
        if (isFundamental(p.type, BasicType::String)) {
            written = stringLiteral(value);
        } else if (isFloatType(p.type)) {
            if (!isNumber(value)) return fail(wrong);
            // Fractal's literals have digits on both sides of the point.
            written = value.find_first_of(".eE") == std::string::npos ? value + ".0" : value;
        } else if (isBoolType(p.type)) {
            if (value != "true" && value != "false") return fail(wrong);
            written = value;
        } else if ((bool)isNumType(p.type)) {
            const size_t digits = value.size() > 1 && value[0] == '-' ? 1 : 0;
            if (value.find_first_not_of("0123456789", digits) != std::string::npos || value.size() == digits) return fail(wrong);
            written = value;
        } else if (p.type->typeInfo() == TypeInfo::UserDefined && !value.empty()
                   && std::all_of(value.begin(), value.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; })) {
            written = p.type->typeName() + "." + value; // an enum's value
        } else {
            return fail("'" + label + "' is a '" + p.type->typeName() + "', which can't be given on the command line");
        }
        text += (first ? "" : ", ") + label + ": " + written;
        first = false;
    }
    text += ")";
    return true;
}

// -- Fractal test -----------------------------------------------------------------------

bool TestHarness::prepare(std::vector<ProgramFile>& files, size_t& mainFile, ErrorHandler& errorHandler) {
    // The examples leave their files; each becomes a function below.
    std::vector<ExpressionPtr> expressions;
    std::set<std::string> declared;
    for (auto& file : files) {
        for (auto& definition : file.definitions) {
            if (auto* f = functionOf(definition.get())) declared.insert(f->nameToken.value);
            auto* example = dynamic_cast<ExampleDefinition*>(definition.get());
            if (!example || file.isLibrary) continue;
            m_examples.push_back(Example{ example->text, example->token.position, false, false, {}, {}, {}, 0 });
            expressions.push_back(std::move(example->expression));
            definition = nullptr;
        }
        std::erase_if(file.definitions, [](const DefinitionPtr& d) { return !d; });
    }
    // The program's own main code: only functions named after files stay.
    if (!files[mainFile].expects) files[mainFile].statements.clear();
    std::erase_if(files[mainFile].definitions, [](const DefinitionPtr& d) {
        auto* f = functionOf(d.get());
        return f && f->nameToken.value == "main";
    });

    std::string externals;
    for (const auto& [name, declaration] : { std::pair<std::string, std::string>{ "getenv", "fn getenv(name: str): (null);" },
                                             { "atoi", "fn atoi(text: str): i32;" },
                                             { "fflush", "fn fflush(file: (null)): i32;" } })
        if (!declared.count(name)) externals += declaration + "\n";
    std::string text = "<external>\n" + externals + "<!external>\n<define>\n";
    for (size_t i = 0; i < m_examples.size(); i++) {
        const std::string n = std::to_string(i);
        auto* equal = dynamic_cast<BinaryOperation*>(expressions[i].get());
        const bool compares = equal && equal->operatorToken.type == EQUAL_EQUAL;
        text += "fn example" + n + "() {\n$\"" + Start + n + "\\n\";\nfflush(&null);\nif true => $\"" + Pass + n
            + "\\n\"; else $\"" + Fail + n + ":" + (compares ? std::string("{0}") + And + "{0}" : "") + End + "\\n\";\n"
              "fflush(&null);\n}\n";
    }
    text += "<!define>\nlet from: i32 = 0;\nlet first = getenv(\"FRACTAL_EXAMPLE\");\n"
            "if first != &null => from = atoi(first);\n";
    for (size_t i = 0; i < m_examples.size(); i++)
        text += "if from <= " + std::to_string(i) + " => example" + std::to_string(i) + "();\n";
    ProgramFile generated;
    if (!parseText(text, m_folder / "test.frc", errorHandler, generated)) return false;

    // Put each example's expression in its function (names with a `$` can't
    // clash with the program's).
    size_t next = 0;
    for (auto& definition : generated.definitions) {
        auto* function = dynamic_cast<FunctionDefinition*>(definition.get());
        if (!function) continue;
        ExpressionPtr& expression = expressions[next++];
        function->nameToken.value = "$" + function->nameToken.value;
        auto& body = static_cast<CompoundStatement*>(function->functionBody.get())->statements;
        printStrings(body);
        for (auto& statement : body) {
            auto* test = dynamic_cast<IfStatement*>(statement.get());
            if (!test) continue;
            StatementList branches;
            branches.push_back(std::move(test->ifBody));
            branches.push_back(std::move(test->elseBody));
            printStrings(branches);
            auto* failure = static_cast<InterpolatedString*>(static_cast<ExpressionStatement*>(branches[1].get())->expression.get());
            if (failure->parts.size() == 3) { // `a == b`: show both
                auto* equal = static_cast<BinaryOperation*>(expression.get());
                ExpressionPtr left = cloneExpression(equal->left.get()), right = cloneExpression(equal->right.get());
                if (left && right) {
                    failure->parts[0].value = std::move(left);
                    failure->parts[1].value = std::move(right);
                }
            }
            test->ifBody = std::move(branches[0]);
            test->elseBody = std::move(branches[1]);
            test->condition = std::move(expression);
        }
    }
    for (auto& statement : generated.statements)
        if (auto* test = dynamic_cast<IfStatement*>(statement.get()))
            if (auto* call = dynamic_cast<ExpressionStatement*>(test->ifBody.get()))
                if (auto* c = dynamic_cast<Call*>(call->expression.get())) c->funcToken.value = "$" + c->funcToken.value;
    files.push_back(std::move(generated));
    mainFile = files.size() - 1;
    return true;
}

void TestHarness::run(const std::filesystem::path& program) {
    size_t first = 0;
    while (first < m_examples.size()) {
#if defined(_WIN32) || defined(_WIN64)
        _putenv_s("FRACTAL_EXAMPLE", std::to_string(first).c_str());
        FILE* pipe = _popen((quoted(program) + " 2>&1").c_str(), "r");
#else
        setenv("FRACTAL_EXAMPLE", std::to_string(first).c_str(), 1);
        FILE* pipe = popen((quoted(program) + " 2>&1").c_str(), "r");
#endif
        if (!pipe) return;
        std::string output;
        char buffer[4096];
        while (size_t n = std::fread(buffer, 1, sizeof buffer, pipe)) output.append(buffer, n);
#if defined(_WIN32) || defined(_WIN64)
        const int code = exitCode(_pclose(pipe));
#else
        const int code = exitCode(pclose(pipe));
#endif
        size_t at = output.find(Start);
        size_t last = first;
        bool finished = false;
        while (at != std::string::npos) {
            const size_t line = output.find('\n', at);
            const size_t next = output.find(Start, line);
            last = (size_t)std::atoll(output.c_str() + at + std::string(Start).size());
            if (last >= m_examples.size() || line == std::string::npos) break;
            Example& example = m_examples[last];
            example.ran = true;
            std::string text = output.substr(line + 1, next == std::string::npos ? next : next - line - 1);
            const size_t pass = text.find(Pass), fail = text.find(Fail);
            finished = pass != std::string::npos || fail != std::string::npos;
            example.passed = pass != std::string::npos;
            example.output = text.substr(0, std::min(pass, fail));
            if (!example.passed && fail != std::string::npos) {
                const size_t start = text.find(':', fail + std::string(Fail).size()) + 1;
                const size_t end = text.find(End, start), between = text.find(And, start);
                if (between != std::string::npos && end != std::string::npos) {
                    example.got = text.substr(start, between - start);
                    example.expected = text.substr(between + std::string(And).size(), end - between - std::string(And).size());
                }
            }
            at = next;
        }
        if (finished && last + 1 == m_examples.size() && code == 0) return;
        // The program ended during an example: that one failed.
        Example& example = m_examples[std::min(last, m_examples.size() - 1)];
        if (!finished || code != 0) {
            example.ran = true;
            example.passed = false;
            example.exitCode = code;
        }
        first = last + 1;
    }
}

int TestHarness::report(bool built, const std::string* document) const {
    size_t passed = 0;
    nlohmann::json list = nlohmann::json::array();
    auto lineOf = [](const Position& p) { return p.line; };
    auto columnOf = [](const Position& p) { return p.startIndex >= p.lineIndexOffset ? p.startIndex - p.lineIndexOffset + 1 : 1; };
    for (const Example& example : m_examples) {
        passed += example.passed;
        nlohmann::json one{ { "file", std::filesystem::absolute(example.position.sourceFilePath).string() },
                            { "line", lineOf(example.position) }, { "column", columnOf(example.position) },
                            { "text", example.text }, { "ran", example.ran }, { "passed", example.passed } };
        if (!example.got.empty() || !example.expected.empty()) {
            one["got"] = example.got;
            one["expected"] = example.expected;
        }
        if (!example.output.empty()) one["output"] = example.output;
        if (example.exitCode) one["exitCode"] = example.exitCode;
        list.push_back(one);
        if (document || !built || example.passed) continue;
        std::cout << "FAILED  " << example.position.sourceFilePath.filename().string() << ":" << lineOf(example.position)
                  << ": example " << example.text << "\n";
        if (one.contains("got")) std::cout << "        got " << example.got << ", expected " << example.expected << "\n";
        if (!example.output.empty()) std::cout << "        printed: " << example.output << (example.output.back() == '\n' ? "" : "\n");
        if (example.exitCode) std::cout << "        ended the program (exit code " << example.exitCode << ")\n";
    }
    const bool ok = built && passed == m_examples.size();
    if (document) {
        nlohmann::json all = nlohmann::json::parse(*document);
        all["examples"] = list;
        std::cout << all.dump(2) << "\n";
    } else if (built) {
        if (m_examples.empty()) std::cout << "No examples to check: write `example f(2) == 4;` inside <define>\n";
        else std::cout << passed << " of " << m_examples.size() << " examples hold\n";
    }
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

} // namespace Fractal
