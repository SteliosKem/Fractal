// AnalyzerFeatures.cpp
// The parts of the SemanticAnalyzer that turn richer syntax into the simpler
// forms the rest of the compiler knows: constants by name, named and default
// arguments, contracts, `for`, bindings in `match`, class operators, slices,
// `?`, interpolated strings and function values.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include <algorithm>
#include <bit>
#include <cmath>
#include "AnalyzerHelpers.h"
#include "Parser/Clone.h"
#include "SemanticAnalyzer.h"

namespace Fractal {

namespace {

ExpressionPtr nameOf(const std::string& name, const Position& at) {
    return std::make_unique<Identifier>(Token{IDENTIFIER, name, at});
}

ExpressionPtr integer(int64_t value, const Position& at, BasicType type = BasicType::I64) {
    auto literal = std::make_unique<IntegerLiteral>(value, at);
    literal->expressionType = fundamental(type);
    literal->analyzed = true;
    return literal;
}

// A parameter's name as written (the analyzer renames "n" to "n.3").
std::string sourceName(const std::string& name) { return name.substr(0, name.find('.')); }

template <typename T>
struct Restore { // puts a member back when a scope ends
    T& target;
    T saved;
    explicit Restore(T& target) : target{ target }, saved{ target } {}
    ~Restore() { target = std::move(saved); }
};

const EnumInfo* carryingEnum(const TypePtr& type) {
    const StructLayout* layout = structLayout(type);
    return layout ? layout->enumInfo : nullptr;
}

// Anything a function value can't pass to (or get from) C: floats travel in
// other registers, and objects and arrays follow other rules.
bool plainForC(const TypePtr& type) { return !isFloatType(type) && !isAggregateType(type); }

} // namespace

// -- Constants ----------------------------------------------------------------

ExpressionPtr SemanticAnalyzer::constantLiteral(const TypePtr& type, int64_t value, const Position& at) {
    ExpressionPtr literal;
    if (isFloatType(type)) {
        const bool narrow = isFundamental(type, BasicType::F32);
        const double number = narrow ? (double)std::bit_cast<float>((uint32_t)value) : std::bit_cast<double>(value);
        literal = std::make_unique<FloatLiteral>(number, at);
        literal->expressionType = narrow ? fundamental(BasicType::F64) : type;
        literal->analyzed = true;
        if (narrow) cast(&literal, type);
    } else if (isPointerType(type)) {
        literal = std::make_unique<NullPointer>(at);
        literal->expressionType = type;
    } else {
        auto number = std::make_unique<IntegerLiteral>(value, at);
        number->isBoolean = isBoolType(type);
        number->expressionType = type;
        literal = std::move(number);
    }
    literal->analyzed = true;
    return literal;
}

// Checks a global constant where it is first used, so constants can be used
// before their definition (and by array sizes and enum values, which are
// needed before anything else is checked). False if there's no such
// constant; its errors are reported at its definition.
bool SemanticAnalyzer::declareConstant(const std::string& name, const Position& at) {
    auto it = m_constants.find(name);
    if (it == m_constants.end() || m_globalTable.count(name)) return false;
    if (m_checkedConstants.count(it->second) && !m_constantsInProgress.count(name)) return false;
    if (!m_constantsInProgress.insert(name).second) {
        m_errorHandler->reportError({"The value of constant '" + name + "' depends on itself", at});
        m_ok = false;
        return true;
    }
    Restore locals(m_localStack);
    Restore currentClass(m_currentClass);
    Restore expected(m_expectedType);
    Restore owned(m_ownedTarget);
    Restore lambda(m_lambda);
    Restore function(m_currentFunction);
    Restore saveMode(m_saveMode);
    Restore keepName(m_keepName);
    m_localStack.clear();
    m_currentClass = nullptr;
    m_expectedType = nullptr;
    m_lambda = nullptr;
    m_currentFunction = nullptr;
    m_saveMode = m_keepName = false;
    it->second->accept(*this);
    m_constantsInProgress.erase(name);
    return true;
}

bool SemanticAnalyzer::constantNamed(const std::string& name, int64_t& out) {
    if (!m_globalTable.count(name)) {
        Restore ok(m_ok);
        m_ok = true;
        if (!declareConstant(name, {}) || !m_ok) return false;
    }
    const SymbolEntry& entry = m_globalTable[name];
    if (!entry.constant || !(bool)isNumType(entry.type)) return false;
    out = *entry.constant;
    return true;
}

// Folds an expression that hasn't been checked yet, made of literals, names of
// constants and values of enums.
bool SemanticAnalyzer::foldNamed(Expression* e, int64_t& out) {
    bool known = true;
    ExpressionPtr copy = cloneExpression(e, [&](const Expression& node) -> ExpressionPtr {
        if (auto* access = dynamic_cast<const MemberAccess*>(&node)) {
            auto* left = dynamic_cast<const Identifier*>(access->left.get());
            auto* right = dynamic_cast<const Identifier*>(access->right.get());
            auto found = left ? m_enums.find(left->idToken.value) : m_enums.end();
            if (found != m_enums.end() && right)
                if (auto* value = found->second->info.find(right->idToken.value))
                    return integer(value->second, right->idToken.position, BasicType::I32);
            known = false;
        } else if (auto* id = dynamic_cast<const Identifier*>(&node)) {
            int64_t value = 0;
            if (known && constantNamed(id->idToken.value, value))
                return constantLiteral(m_globalTable[id->idToken.value].type, value, id->idToken.position);
            known = false;
        } else if (dynamic_cast<const Call*>(&node) || dynamic_cast<const StringLiteral*>(&node)) {
            known = false;
        }
        return nullptr;
    });
    if (!known || !copy) return false;
    ErrorHandler quiet; // the caller reports
    Restore handler(m_errorHandler);
    Restore ok(m_ok);
    m_errorHandler = &quiet;
    m_ok = true;
    analyze(copy);
    return m_ok && (bool)isNumType(copy->expressionType) && evalConstant(copy.get(), out);
}

// -- Named and default arguments ------------------------------------------------

bool SemanticAnalyzer::arrangeArguments(ArgumentList& arguments, const ParameterList& parameters, size_t skip,
                                        const std::string& callee, const Position& at) {
    const size_t count = parameters.size() - std::min(skip, parameters.size());
    auto parameter = [&](size_t i) -> const Parameter& { return *parameters[skip + i]; };
    auto fail = [&](const std::string& message, const Position& where) {
        m_errorHandler->reportError({message, where});
        return false;
    };
    const bool named = std::any_of(arguments.begin(), arguments.end(), [](const auto& a) { return !a->name.empty(); });
    if (!named) {
        if (arguments.size() >= count) return true;
        // Too few, and no defaults: compareArgsToParams() says how many.
        const bool defaults = std::any_of(parameters.begin(), parameters.end(), [](const auto& p) { return p->defaultValue != nullptr; });
        for (size_t i = arguments.size(); i < count; i++)
            if (!parameter(i).defaultValue && !defaults) return true;
    }

    ArgumentList arranged(count);
    bool sawName = false;
    for (size_t i = 0; i < arguments.size(); i++) {
        ArgumentPtr& argument = arguments[i];
        if (argument->name.empty()) {
            if (sawName) return fail("Arguments without a name must come before the named ones", argument->position);
            if (i >= count) { arranged.push_back(std::move(argument)); continue; }
            arranged[i] = std::move(argument);
            continue;
        }
        sawName = true;
        size_t target = 0;
        while (target < count && sourceName(parameter(target).nameToken.value) != argument->name) target++;
        if (target == count) return fail("'" + callee + "' has no parameter '" + argument->name + "'", argument->position);
        if (arranged[target])
            return fail("Argument '" + argument->name + "' of '" + callee + "' is given twice", argument->position);
        if (SymbolIndex* symbols = index()) symbols->referToParameter(argument->position, parameter(target).nameToken.position);
        arranged[target] = std::move(argument);
    }
    for (size_t i = 0; i < count; i++) {
        if (arranged[i]) continue;
        const Parameter& p = parameter(i);
        const std::string name = sourceName(p.nameToken.value);
        if (!p.defaultValue) return fail("'" + callee + "' needs a value for '" + name + "'", at);
        ExpressionPtr value = cloneExpression(p.defaultValue.get());
        if (!value) return false; // reported at the definition
        // In a template the type may still be a parameter's name.
        const bool resolved = !isStructType(p.type) || structLayout(p.type);
        analyzeGlobally(value, resolved ? p.type : nullptr);
        if (!m_ok) return false;
        arranged[i] = std::make_unique<Argument>("", std::move(value));
        arranged[i]->position = at;
    }
    arguments = std::move(arranged);
    return true;
}

void SemanticAnalyzer::analyzeGlobally(ExpressionPtr& e, const TypePtr& expected) {
    Restore locals(m_localStack);
    Restore currentClass(m_currentClass);
    Restore lambda(m_lambda);
    Restore function(m_currentFunction);
    Restore owned(m_ownedTarget);
    m_localStack.clear();
    m_currentClass = nullptr;
    m_lambda = nullptr;
    m_currentFunction = nullptr;
    m_ownedTarget = nullptr;
    analyzeArgument(e, expected);
}

void SemanticAnalyzer::checkDefaults(FunctionDefinition& node) {
    const Parameter* withDefault = nullptr;
    for (const auto& p : node.parameterList) {
        const std::string name = sourceName(p->nameToken.value);
        if (!p->defaultValue) {
            if (!withDefault) continue;
            m_errorHandler->reportError({"Parameter '" + name + "' needs a default too, since '"
                                             + sourceName(withDefault->nameToken.value) + "' before it has one",
                                         p->nameToken.position});
            m_ok = false;
            return;
        }
        withDefault = p.get();
        ExpressionPtr value = cloneExpression(p->defaultValue.get());
        if (!value) {
            m_errorHandler->reportError({"A default can't contain a function; name one defined with 'fn'",
                                         p->nameToken.position});
            m_ok = false;
            return;
        }
        // Checked as a call would: an argument of one parameter.
        analyzeGlobally(value, p->type);
        if (!m_ok) return;
        Position at = exprPosition(value.get());
        bool fits = true;
        if (auto* literal = dynamic_cast<ArrayList*>(value.get()); literal && isArrayType(p->type)) {
            if (!checkArrayLiteral(*literal, p->type, name)) return;
        } else if (!dynamic_cast<ArrayList*>(value.get())) {
            fits = tryCast(&value, p->type);
        }
        if (!fits) {
            m_errorHandler->reportError({"The default of '" + name + "' must be '" + p->type->typeName() + "', got '"
                                             + value->expressionType->typeName() + "'",
                                         at});
            m_ok = false;
            return;
        }
    }
}

// -- Contracts ------------------------------------------------------------------

// Each `where` becomes a check at the start of the function.
void SemanticAnalyzer::addContracts(FunctionDefinition& node) {
    auto* body = dynamic_cast<CompoundStatement*>(node.functionBody.get());
    if (!body || m_saveMode) return;
    StatementList checks;
    for (const auto& p : node.parameterList) {
        if (!p->contract) continue;
        ExpressionPtr condition = cloneExpression(p->contract.get());
        if (!condition) {
            m_errorHandler->reportError({"A 'where' condition can't contain a function", p->contractPosition});
            m_ok = false;
            return;
        }
        std::string what = node.methodOf.empty() ? node.nameToken.value : node.methodOf + "." + node.methodName;
        checks.push_back(std::make_unique<ContractStatement>(
            std::move(condition),
            "'" + what + "' requires " + p->contractText + " (for '" + sourceName(p->nameToken.value) + "')",
            p->contractPosition));
        checks.back()->line = p->contractPosition.line;
    }
    body->statements.insert(body->statements.begin(), std::make_move_iterator(checks.begin()),
                            std::make_move_iterator(checks.end()));
}

void SemanticAnalyzer::visit(ContractStatement& node) {
    analyze(node.condition);
    if (m_ok && !checkCondition(node.condition.get(), m_errorHandler)) m_ok = false;
}

// A contract that only depends on constant arguments is decided here.
bool SemanticAnalyzer::checkContracts(Call& call, const FunctionDefinition& callee, size_t hidden, const std::string& name) {
    const ParameterList& parameters = callee.parameterList;
    if (parameters.size() < call.argumentList.size()) return true;
    const size_t offset = parameters.size() - call.argumentList.size(); // a constructor's `this`
    auto argumentOf = [&](const std::string& parameterName) -> Expression* {
        for (size_t i = offset; i < parameters.size(); i++)
            if (sourceName(parameters[i]->nameToken.value) == parameterName) return call.argumentList[i - offset]->expression.get();
        return nullptr;
    };
    for (size_t i = offset; i < parameters.size(); i++) {
        const Parameter& p = *parameters[i];
        if (!p.contract) continue;
        bool known = true;
        ExpressionPtr condition = cloneExpression(p.contract.get(), [&](const Expression& node) -> ExpressionPtr {
            if (auto* access = dynamic_cast<const MemberAccess*>(&node)) { // values.size
                auto* id = dynamic_cast<const Identifier*>(access->left.get());
                auto* member = dynamic_cast<const Identifier*>(access->right.get());
                Expression* argument = id ? argumentOf(id->idToken.value) : nullptr;
                if (argument && member && member->idToken.value == "size" && isArrayType(argument->expressionType))
                    if (size_t size = std::static_pointer_cast<const ArrayType>(argument->expressionType)->size)
                        return integer((int64_t)size, id->idToken.position);
            } else if (auto* id = dynamic_cast<const Identifier*>(&node)) {
                Expression* argument = argumentOf(id->idToken.value);
                if (!argument) return nullptr; // a global name
                int64_t value = 0;
                const TypePtr& type = argument->expressionType;
                if ((isArithmeticType(type) || isBoolType(type) || isEnumType(type) || isPointerType(type))
                    && evalConstant(argument, value))
                    return constantLiteral(type, value, id->idToken.position);
                known = false;
            }
            return nullptr;
        });
        if (!known || !condition) continue;
        int64_t holds = 1;
        {
            ErrorHandler quiet; // a wrong condition is reported at the function
            Restore handler(m_errorHandler);
            Restore ok(m_ok);
            m_errorHandler = &quiet;
            m_ok = true;
            analyzeGlobally(condition, nullptr);
            if (!m_ok || !evalConstant(condition.get(), holds)) continue;
        }
        if (holds) continue;
        const std::string parameterName = sourceName(p.nameToken.value);
        std::string got;
        int64_t value = 0;
        Expression* argument = argumentOf(parameterName);
        if ((bool)isNumType(argument->expressionType) && evalConstant(argument, value))
            got = ", but '" + parameterName + "' is " + std::to_string(value) + " here";
        Position at = exprPosition(argument);
        m_errorHandler->reportError({"'" + name + "' requires " + p.contractText
                                         + (got.empty() ? ", which this call breaks" : got),
                                     at.sourceFilePath.empty() ? call.funcToken.position : at,
                                     {{"'" + parameterName + "' has this condition", p.contractPosition}}});
        return false;
    }
    (void)hidden;
    return true;
}

// -- Loops ------------------------------------------------------------------------

void SemanticAnalyzer::declareLocal(VariableDefinition& node) {
    const std::string name = node.nameToken.value;
    if (findNameLocal(node.nameToken) > -1) {
        m_errorHandler->reportError({"Variable '" + name + "' is already defined in local scope", node.nameToken.position,
                                     firstDefinedHere(name, m_localStack[findNameLocal(node.nameToken)])});
        m_ok = false;
        return;
    }
    node.nameToken.value = createUnique(name); // two loops may use the same name
    SymbolEntry entry{node.nameToken.value, node.variableType, node.isConst, false, node.nameToken.position};
    entry.isVariable = true;
    if (name[0] != '$') {
        SymbolDefinition symbol{"local", name, node.variableType->typeName()};
        symbol.isConst = node.isConst;
        symbol.position = node.nameToken.position;
        entry.symbolId = record("", symbol);
    }
    topScope()[name] = entry;
}

// `let $prefix.N = value;`, and `use`, its name as an expression.
StatementPtr SemanticAnalyzer::hiddenVariable(const std::string& prefix, ExpressionPtr value, ExpressionPtr& use) {
    const std::string name = createUnique("$" + prefix);
    const Position at = exprPosition(value.get());
    auto variable = std::make_unique<VariableDefinition>(Token{IDENTIFIER, name, at}, fundamental(BasicType::None),
                                                         std::move(value), false, false);
    variable->accept(*this);
    if (!m_ok) return nullptr;
    use = nameOf(name, at);
    analyze(use);
    return variable;
}

void SemanticAnalyzer::visit(ForStatement& node) {
    pushScope();
    if (node.to) loopOverRange(node);
    else loopOverElements(node);
    popScope();
}

// `x = x + 1` for a loop's variable, which its body can't assign.
static ExpressionPtr assignment(const std::string& name, const TypePtr& type, ExpressionPtr value, const Position& at) {
    ExpressionPtr target = nameOf(name, at);
    target->expressionType = type;
    target->analyzed = true;
    auto assign = std::make_unique<Assignment>(std::move(target), Token{EQUAL, "=", at}, std::move(value));
    assign->expressionType = type;
    assign->analyzed = true;
    return assign;
}

StatementPtr SemanticAnalyzer::increment(const VariableDefinition& variable) {
    const Position& at = variable.nameToken.position;
    ExpressionPtr current = nameOf(variable.nameToken.value, at);
    current->expressionType = variable.variableType;
    current->analyzed = true;
    ExpressionPtr next = std::make_unique<BinaryOperation>(std::move(current), Token{PLUS, "+", at}, integer(1, at, BasicType::I32));
    analyze(next);
    tryCast(&next, variable.variableType);
    return std::make_unique<ExpressionStatement>(assignment(variable.nameToken.value, variable.variableType, std::move(next), at), at);
}

// True for a loop's end that can't change while it runs: a constant, or an
// array's size (minus a constant), which bounds checks can be removed with.
static bool fixedEnd(Expression* e) {
    int64_t value = 0;
    if (evalConstant(e, value)) return true;
    if (auto* conversion = dynamic_cast<CastExpression*>(e)) return fixedEnd(conversion->expr.get());
    if (auto* op = dynamic_cast<BinaryOperation*>(e))
        return op->operatorToken.type == MINUS && fixedEnd(op->left.get()) && evalConstant(op->right.get(), value);
    auto* member = dynamic_cast<MemberAccess*>(e);
    return member && isArrayType(member->left->expressionType) && dynamic_cast<Identifier*>(member->left.get());
}

// `for i in from..to`:
//     let i = from; let $end = to;
//     while i < $end => { body } step { i = i + 1 }
// and for `..=`, which must not count past the type's largest value:
//     while i <= $end => { body } step { if i == $end => break; i = i + 1 }
void SemanticAnalyzer::loopOverRange(ForStatement& node) {
    const Position at = node.name.position;
    analyze(node.from);
    analyze(node.to);
    if (!m_ok) return;
    for (ExpressionPtr* end : {&node.from, &node.to})
        if (!(bool)isNumType((*end)->expressionType)) {
            m_errorHandler->reportError({"A loop's range goes over integers, got '" + (*end)->expressionType->typeName() + "'",
                                         exprPosition(end->get())});
            m_ok = false;
            return;
        }
    handleTypeConversion(&node.from, &node.to);

    StatementList statements;
    auto variable = std::make_unique<VariableDefinition>(node.name, node.from->expressionType, std::move(node.from), true, false);
    variable->line = node.line;
    declareLocal(*variable);
    if (!m_ok) return;
    const VariableDefinition& i = *variable;
    statements.push_back(std::move(variable));

    // The end is only evaluated once.
    std::string endName;
    int64_t endConstant = 0;
    const TypePtr type = i.variableType;
    ExpressionPtr end;
    const bool constantEnd = evalConstant(node.to.get(), endConstant);
    if (fixedEnd(node.to.get())) {
        end = std::move(node.to);
    } else {
        StatementPtr hidden = hiddenVariable("end", std::move(node.to), end);
        if (!m_ok) return;
        endName = static_cast<Identifier*>(end.get())->idToken.value;
        statements.push_back(std::move(hidden));
    }
    auto current = [&]() {
        ExpressionPtr use = nameOf(i.nameToken.value, at);
        use->expressionType = type;
        use->analyzed = true;
        return use;
    };

    auto step = std::make_unique<CompoundStatement>(StatementList{});
    if (node.inclusive) {
        ExpressionPtr last;
        if (constantEnd) {
            last = constantLiteral(type, endConstant, at);
        } else if (!endName.empty()) {
            last = nameOf(endName, at);
            last->expressionType = type;
            last->analyzed = true;
        }
        if (last) {
            ExpressionPtr done = std::make_unique<BinaryOperation>(current(), Token{EQUAL_EQUAL, "==", at}, std::move(last));
            analyze(done);
            step->statements.push_back(std::make_unique<IfStatement>(
                std::move(done), std::make_unique<BreakStatement>(Token{BREAK, "break", at}), nullptr));
        } // an array's size is far below the type's largest value
    }
    step->statements.push_back(increment(i));

    Token compare = node.inclusive ? Token{LESS_EQUAL, "<=", at} : Token{LESS, "<", at};
    ExpressionPtr condition = std::make_unique<BinaryOperation>(current(), compare, std::move(end));
    analyze(condition);
    m_loopStack.push_back(m_loopIndex++);
    analyze(node.body);
    m_loopStack.pop_back();
    if (!m_ok) return;
    auto loop = std::make_unique<WhileStatement>(std::move(condition), std::move(node.body));
    loop->line = node.line;
    loop->step = std::move(step);
    statements.push_back(std::move(loop));
    node.lowered = std::make_unique<CompoundStatement>(std::move(statements));
}

// `for x in values`: an array, slice, string, or an object with size() and
// `operator []`. x is a copy of each element.
//     let $i = 0;
//     while $i < values.size => { let x = values[$i]; body } step { $i = $i + 1 }
void SemanticAnalyzer::loopOverElements(ForStatement& node) {
    const Position at = exprPosition(node.from.get());
    StatementList statements;
    ExpressionPtr items;
    if (dynamic_cast<ArrayList*>(node.from.get()) || dynamic_cast<LambdaExpression*>(node.from.get())) {
        StatementPtr hidden = hiddenVariable("items", std::move(node.from), items);
        if (!m_ok) return;
        statements.push_back(std::move(hidden));
    } else {
        // A new object belongs to the loop.
        Restore owned(m_ownedTarget);
        m_ownedTarget = node.from.get();
        analyze(node.from);
        if (!m_ok) return;
        items = std::move(node.from);
    }

    const TypePtr type = items->expressionType;
    const TypePtr pointee = isPointerType(type) ? std::static_pointer_cast<const PointerType>(type)->pointingType : nullptr;
    const StructLayout* layout = structLayout(pointee ? pointee : type);
    const bool text = isFundamental(type, BasicType::String);
    auto hide = [&](const std::string& prefix) {
        if (!m_ok) return;
        ExpressionPtr use;
        StatementPtr hidden = hiddenVariable(prefix, std::move(items), use);
        if (!m_ok) return;
        statements.push_back(std::move(hidden));
        items = std::move(use);
    };
    if (isArrayType(type)) {
        // Anything but a plain array's name: a view of it, found once.
        if (!dynamic_cast<Identifier*>(items.get())) {
            if (!dynamic_cast<SliceExpression*>(items.get())) {
                items = std::make_unique<SliceExpression>(std::move(items), Token{LEFT_BRACKET, "[", at}, nullptr, nullptr, false);
                analyze(items);
            }
            hide("items");
        }
    } else if (text) {
        hide("text"); // the loop's body may change the variable
    } else if (layout && !layout->enumInfo && layout->findMethod("size") && layout->findMethod("operator[]")) {
        const bool stored = dynamic_cast<Identifier*>(items.get()) || dynamic_cast<MemberAccess*>(items.get())
                         || dynamic_cast<IndexExpression*>(items.get());
        if (stored && !pointee) {
            items = std::make_unique<AddressOfExpression>(std::move(items), at);
            items->expressionType = std::make_shared<PointerType>(type);
            items->analyzed = true;
        }
        hide("items");
    } else {
        std::string why = pointee ? "; a pointer doesn't know how many elements it has: loop over p[0..n]"
                        : layout && !layout->enumInfo ? "; it needs the methods size() and operator [](index: i64)"
                        : (bool)isNumType(type) ? "; for a range, write 0..n" : "";
        m_errorHandler->reportError({"Cannot loop over a value of type '" + type->typeName() + "'" + why, at});
        m_ok = false;
    }
    if (!m_ok) return;

    auto use = [&]() -> ExpressionPtr {
        ExpressionPtr copy = nameOf(static_cast<Identifier*>(items.get())->idToken.value, at);
        copy->expressionType = items->expressionType;
        copy->analyzed = true;
        return copy;
    };
    // The object itself, when `items` points at it.
    auto object = [&]() -> ExpressionPtr {
        if (!isPointerType(items->expressionType)) return use();
        ExpressionPtr value = std::make_unique<DereferenceExpression>(use(), at);
        analyze(value);
        return value;
    };

    Token indexName = node.indexName;
    if (indexName.value.empty()) indexName = Token{IDENTIFIER, createUnique("$i"), at};
    auto index = std::make_unique<VariableDefinition>(indexName, fundamental(BasicType::I64), integer(0, at), true, false);
    declareLocal(*index);
    if (!m_ok) return;
    const VariableDefinition& i = *index;
    statements.push_back(std::move(index));
    auto position = [&]() {
        ExpressionPtr current = nameOf(i.nameToken.value, at);
        current->expressionType = i.variableType;
        current->analyzed = true;
        return current;
    };
    auto element = [&]() {
        ExpressionPtr value = std::make_unique<IndexExpression>(layout ? object() : use(), Token{LEFT_BRACKET, "[", at}, position());
        analyze(value);
        if (auto* access = dynamic_cast<IndexExpression*>(value.get()); access && m_ok) access->provenInBounds = true;
        return value;
    };

    ExpressionPtr condition;
    if (text) {
        condition = std::make_unique<BinaryOperation>(element(), Token{BANG_EQUAL, "!=", at}, integer(0, at, BasicType::I32));
    } else {
        ExpressionPtr size;
        Token sizeToken{IDENTIFIER, "size", at};
        if (layout) size = std::make_unique<MemberAccess>(object(), Token{DOT, ".", at}, std::make_unique<Call>(sizeToken, ArgumentList{}));
        else size = std::make_unique<MemberAccess>(use(), Token{DOT, ".", at}, std::make_unique<Identifier>(sizeToken));
        condition = std::make_unique<BinaryOperation>(position(), Token{LESS, "<", at}, std::move(size));
    }
    analyze(condition);
    ExpressionPtr value = element();
    if (!m_ok) return;

    pushScope();
    const TypePtr elementType = value->expressionType;
    auto variable = std::make_unique<VariableDefinition>(node.name, elementType, std::move(value), true, false);
    variable->line = node.line;
    declareLocal(*variable);
    m_loopStack.push_back(m_loopIndex++);
    analyze(node.body);
    m_loopStack.pop_back();
    popScope();
    if (!m_ok) return;

    StatementList body;
    body.push_back(std::move(variable));
    body.push_back(std::move(node.body));
    auto loop = std::make_unique<WhileStatement>(std::move(condition), std::make_unique<CompoundStatement>(std::move(body)));
    loop->line = node.line;
    loop->step = increment(i);
    statements.push_back(std::move(loop));
    node.lowered = std::make_unique<CompoundStatement>(std::move(statements));
}

void SemanticAnalyzer::visit(DeferStatement& node) {
    if (!m_deferAllowed || m_inDefer) {
        m_errorHandler->reportError({m_inDefer ? "A 'defer' can't be inside another one"
                                               : "'defer' must be directly inside a block { ... }, whose end it runs at",
                                     node.token.position});
        m_ok = false;
        return;
    }
    Restore loops(m_loopStack); // `break` can't leave it
    m_loopStack.clear();
    m_inDefer = true;
    pushScope();
    analyze(node.body);
    popScope();
    m_inDefer = false;
}

// -- What a variant carries, in match ---------------------------------------------

Call* SemanticAnalyzer::variantCall(ExpressionPtr& value) {
    if (auto* call = dynamic_cast<Call*>(value.get())) return call->callee ? nullptr : call;
    auto* access = dynamic_cast<MemberAccess*>(value.get());
    return access ? dynamic_cast<Call*>(access->right.get()) : nullptr;
}

// `Some(x) =>`: the arm's value becomes the variant's name, and x a variable
// holding what it carries.
bool SemanticAnalyzer::bindVariant(MatchStatement& node, MatchArm& arm, ExpressionPtr& value, Call& call, const EnumInfo& info) {
    (void)node;
    const Token variantName = call.funcToken;
    auto fail = [&](const std::string& message, const Position& at) {
        m_errorHandler->reportError({message, at});
        return false;
    };
    const int64_t variant = info.indexOf(variantName.value);
    if (variant < 0) return fail("Enum '" + info.name + "' has no value '" + variantName.value + "'", variantName.position);
    const TypePtr payload = info.payloads[(size_t)variant];
    if (!payload) return fail("'" + info.name + "." + variantName.value + "' carries no value to name", variantName.position);
    auto* name = call.argumentList.size() == 1 ? dynamic_cast<Identifier*>(call.argumentList[0]->expression.get()) : nullptr;
    if (!name || !call.argumentList[0]->name.empty())
        return fail("Write a name for the value '" + variantName.value + "' carries, like " + variantName.value + "(value)",
                    variantName.position);
    if (arm.values.size() != 1)
        return fail("An arm that names a variant's value can only match that variant", variantName.position);
    if (name->idToken.value != "_")
        arm.binding = std::make_unique<VariableDefinition>(name->idToken, payload, nullptr, true, false);
    ExpressionPtr plain = std::make_unique<Identifier>(variantName);
    if (auto* access = dynamic_cast<MemberAccess*>(value.get())) access->right = std::move(plain);
    else value = std::move(plain);
    return true;
}

// -- Class operators ----------------------------------------------------------------

bool SemanticAnalyzer::hasOperator(const TypePtr& type, const std::string& name) const {
    const StructLayout* layout = structLayout(type);
    return layout && !layout->enumInfo && layout->findMethod(name);
}

// `self`: the expression this replaces (it may be where a new object goes).
void SemanticAnalyzer::callOperator(const Expression* self, ExpressionPtr object, const std::string& name, const Token& at,
                                    std::vector<ExpressionPtr> arguments) {
    ArgumentList list;
    for (auto& argument : arguments) {
        const Position position = exprPosition(argument.get());
        list.push_back(std::make_unique<Argument>("", std::move(argument)));
        list.back()->position = position;
    }
    const StructLayout& layout = *structLayout(object->expressionType);
    MemberAccess access(std::move(object), Token{DOT, ".", at.position},
                        std::make_unique<Call>(Token{IDENTIFIER, name, at.position}, std::move(list)));
    Restore owned(m_ownedTarget);
    if (self == m_ownedTarget) m_ownedTarget = &access;
    analyzeMethodCall(access, layout);
}

// -- Slices -------------------------------------------------------------------------

void SemanticAnalyzer::visit(SliceExpression& node) {
    analyze(node.base);
    analyze(node.from);
    analyze(node.to);
    if (!m_ok) return;
    const TypePtr base = node.base->expressionType;
    TypePtr element;
    if (isArrayType(base)) element = std::static_pointer_cast<const ArrayType>(base)->arrayType;
    else if (isFundamental(base, BasicType::String)) element = fundamental(BasicType::U8);
    else if (isPointerType(base)) element = std::static_pointer_cast<const PointerType>(base)->pointingType;
    if (!element || isFundamental(element, BasicType::Null)) {
        m_errorHandler->reportError({"Cannot take a slice of a '" + base->typeName() + "'; only of arrays, pointers and strings",
                                     node.bracketToken.position});
        m_ok = false;
        return;
    }
    if (!node.to && !isArrayType(base)) {
        m_errorHandler->reportError({"A slice of a '" + base->typeName() + "' needs an end, like p[0..n]: its size isn't known",
                                     node.bracketToken.position});
        m_ok = false;
        return;
    }
    for (ExpressionPtr* end : {&node.from, &node.to}) {
        if (!*end) continue;
        if (!(bool)isNumType((*end)->expressionType)) {
            m_errorHandler->reportError({"A slice's ends must be integers, got '" + (*end)->expressionType->typeName() + "'",
                                         exprPosition(end->get())});
            m_ok = false;
            return;
        }
        if (!isFundamental((*end)->expressionType, BasicType::I64)) cast(end, fundamental(BasicType::I64));
    }
    // Ends that are out of range whatever happens.
    int64_t from = 0, to = 0;
    const bool knownFrom = !node.from || evalConstant(node.from.get(), from);
    const bool knownTo = node.to && evalConstant(node.to.get(), to);
    if (knownTo && node.inclusive) to++;
    const int64_t size = isArrayType(base) ? (int64_t)std::static_pointer_cast<const ArrayType>(base)->size : 0;
    std::string problem;
    if (knownFrom && from < 0) problem = "starts at " + std::to_string(from);
    else if (knownFrom && knownTo && from > to) problem = "starts at " + std::to_string(from) + ", after its end " + std::to_string(to);
    else if (size && knownTo && to > size) problem = "ends at " + std::to_string(to) + ", but the array has " + std::to_string(size) + " elements";
    else if (size && knownFrom && from > size) problem = "starts at " + std::to_string(from) + ", but the array has " + std::to_string(size) + " elements";
    if (!problem.empty()) {
        m_errorHandler->reportError({"This slice " + problem, node.bracketToken.position});
        m_ok = false;
        return;
    }
    node.expressionType = std::make_shared<ArrayType>(element, 0);
}

// -- `value?` -------------------------------------------------------------------------

void SemanticAnalyzer::visit(TryExpression& node) {
    analyze(node.expr);
    if (!m_ok) return;
    auto fail = [&](const std::string& message) {
        m_errorHandler->reportError({message, node.token.position});
        m_ok = false;
    };
    const TypePtr type = node.expr->expressionType;
    const EnumInfo* info = carryingEnum(type);
    const bool option = info && info->indexOf("Some") >= 0 && info->indexOf("None") >= 0;
    const bool result = info && info->indexOf("Ok") >= 0 && info->indexOf("Err") >= 0;
    if ((!option && !result) || info->values.size() != 2)
        return fail("'?' works on an Option (Some / None) or a Result (Ok / Err), got '" + type->typeName() + "'");
    node.info = info;
    node.success = (size_t)info->indexOf(option ? "Some" : "Ok");
    node.failure = (size_t)info->indexOf(option ? "None" : "Err");
    if (!info->payloads[node.success])
        return fail("'" + type->typeName() + "' carries no value for '?' to give");
    if (m_inDefer) return fail("'?' can't be used in a 'defer': it may return from the function");
    if (!m_currentFunction || m_inTopLevelMain)
        return fail(std::string("'?' returns from the function on ") + (option ? "None" : "Err")
                    + ", so it can't be used in the program's main code; use match");
    if (m_inferReturn) return fail("Give this function a return type to use '?' in it");
    const TypePtr& returnType = m_currentFunction->returnType;
    const EnumInfo* returned = carryingEnum(returnType);
    const int64_t failure = returned ? returned->indexOf(option ? "None" : "Err") : -1;
    if (failure < 0)
        return fail(std::string("'?' returns ") + (option ? "None" : "the Err") + " to the caller, but "
                    + (m_lambda ? "this function" : "'" + m_functionNode->nameToken.value + "'") + " returns '" + returnType->typeName() + "'");
    const TypePtr &error = info->payloads[node.failure], &returnError = returned->payloads[(size_t)failure];
    if ((error || returnError) && !sameType(error, returnError))
        return fail("'?' would return an error of type '" + (error ? error->typeName() : "nothing") + "', but "
                    + (m_lambda ? "this function" : "'" + m_functionNode->nameToken.value + "'") + " returns '" + returnType->typeName() + "'");
    node.returnInfo = returned;
    node.returnFailure = (size_t)failure;
    node.expressionType = info->payloads[node.success];
    typeAt(node.token.position, node.expressionType);
}

// -- `$"x = {x}"` -----------------------------------------------------------------------

void SemanticAnalyzer::visit(InterpolatedString& node) {
    for (InterpolatedPart& part : node.parts) {
        if (!part.value) continue;
        analyze(part.value);
        if (!m_ok) return;
        const Position at = exprPosition(part.value.get());
        auto fail = [&](const std::string& message, const Position& where) {
            m_errorHandler->reportError({message, where.sourceFilePath.empty() ? node.position : where});
            m_ok = false;
        };
        // [<] [0] [width] [.precision] [letter]
        const std::string& spec = part.spec;
        size_t k = 0;
        std::string flags, width, precision;
        char letter = 0;
        if (k < spec.size() && (spec[k] == '<' || spec[k] == '>')) { if (spec[k] == '<') flags = "-"; k++; }
        if (k < spec.size() && spec[k] == '0' && flags.empty()) { flags = "0"; k++; }
        while (k < spec.size() && std::isdigit((unsigned char)spec[k])) width += spec[k++];
        if (k < spec.size() && spec[k] == '.') {
            precision = ".";
            k++;
            while (k < spec.size() && std::isdigit((unsigned char)spec[k])) precision += spec[k++];
        }
        if (k < spec.size()) letter = spec[k++];
        const std::string form = "'" + spec + "' isn't a format: write {value:width.decimals}, with '<' first to align "
                                 "left or 0 to fill with zeros, and x, c, e or d after";
        if (k != spec.size() || precision == "." || width.size() > 4 || precision.size() > 4
            || (letter && std::string("xXcdefgs").find(letter) == std::string::npos))
            return fail(form, part.specPosition);

        // An array of bytes is a string; an enum's number needs `:d`.
        if (isArrayType(part.value->expressionType)) tryCast(&part.value, fundamental(BasicType::String));
        if (isEnumType(part.value->expressionType) && letter == 'd') cast(&part.value, fundamental(BasicType::I32));
        if (isFundamental(part.value->expressionType, BasicType::F32)) cast(&part.value, fundamental(BasicType::F64));
        const bool isUnsigned = isUnsignedType(part.value->expressionType);
        promoteSmall(&part.value);
        const TypePtr type = part.value->expressionType;

        std::string allowed, end;
        if (isFloatType(type)) {
            allowed = "efg";
            end = std::string(1, letter ? letter : precision.empty() ? 'g' : 'f');
        } else if ((bool)isNumType(type)) {
            allowed = "xXcd";
            if (!precision.empty()) return fail("An integer has no decimals to show", part.specPosition);
            const std::string wide = typeSize(type) == Size::QWord ? "ll" : "";
            if (letter == 'c') { cast(&part.value, fundamental(BasicType::I32)); end = "c"; }
            else end = wide + (letter == 'x' || letter == 'X' ? letter : isUnsigned ? 'u' : 'd');
        } else if (isBoolType(type) || isEnumType(type) || isFundamental(type, BasicType::String)) {
            allowed = "s"; // a bool and an enum value by name
            end = "s";
        } else if (isPointerType(type)) {
            end = "p";
        } else if (node.lenient) {
            if (carryingEnum(type)) {
                end = "s"; // the variant's name
            } else {
                part.text += "a " + type->typeName();
                part.value = nullptr;
                part.conversion.clear();
                continue;
            }
        } else {
            return fail("A '" + type->typeName() + "' can't be put in a string; use its "
                            + (isStructType(type) && !carryingEnum(type) ? "fields" : "parts"), at);
        }
        if (letter && allowed.find(letter) == std::string::npos)
            return fail("'" + std::string(1, letter) + "' doesn't fit a value of type '" + type->typeName() + "'", part.specPosition);
        if (end == "s" && flags == "0") flags.clear();
        part.conversion = "%" + flags + width + precision + end;
    }
    node.expressionType = fundamental(BasicType::String);
}

// Library and C functions that only read a string they're given.
void SemanticAnalyzer::freeTemporaries(Call& call, const std::string& symbol) {
    static const std::set<std::string> readers = {
        "print", "println", "eprint", "eprintln", "printf", "fprintf", "dprintf", "puts", "fputs", "strlen", "strcmp",
        "strncmp", "atoi", "atof", "streq", "startsWith", "endsWith", "contains", "countOf", "indexOf", "lastIndexOf",
        "parseInt", "parseFloat", "tryParseInt", "tryParseFloat", "toUpper", "toLower", "concat", "repeat", "writeFile",
        "appendFile", "deleteFile", "fileExists", "readFile", "prompt", "panic", "assert",
        "StringBuilder.append", "StringBuilder.appendLine", "StringBuilder.appendRepeated", "StrList.pushCopy"};
    if (!readers.count(symbol)) return;
    const bool known = m_externalFunctions.count(symbol) > 0
        || (m_globalTable.count(symbol) && m_libraryFiles.count(m_globalTable[symbol].position.sourceFilePath));
    if (!known) return; // the program's own function of that name
    for (auto& argument : call.argumentList)
        if (auto* text = dynamic_cast<InterpolatedString*>(argument->expression.get())) text->temporary = true;
}

// -- Function values -----------------------------------------------------------------------

void SemanticAnalyzer::callValue(Call& node, const std::string& name) {
    {
        Restore expected(m_expectedType);
        m_expectedType = nullptr;
        analyze(node.callee);
    }
    if (!m_ok) return;
    if (!isFunctionType(node.callee->expressionType)) {
        m_errorHandler->reportError({"A value of type '" + node.callee->expressionType->typeName() + "' can't be called",
                                     node.funcToken.position});
        m_ok = false;
        return;
    }
    auto type = std::static_pointer_cast<const FunctionType>(node.callee->expressionType);
    for (size_t i = 0; i < node.argumentList.size(); i++) {
        if (!node.argumentList[i]->name.empty()) {
            m_errorHandler->reportError({"A function value's arguments can't be named: only its types are known",
                                         node.argumentList[i]->position});
            m_ok = false;
            return;
        }
        analyzeArgument(node.argumentList[i]->expression, i < type->parameterTypes.size() ? type->parameterTypes[i] : nullptr);
        if (!m_ok) return;
    }
    node.calleeType = type;
    node.expressionType = type->returnType;
    checkNotTemporary(&node, type->returnType, node.funcToken.position);
    if (!m_ok || !compareArgsToParams(type->parameterTypes, node, 0, name)) m_ok = false;
}

TypePtr SemanticAnalyzer::substitute(const GenericDefinition& g, const TypePtr& pattern,
                                     const std::map<std::string, TypePtr>& bound) const {
    if (!pattern) return nullptr;
    const TypePtr unknown = fundamental(BasicType::None);
    switch (pattern->typeInfo()) {
    case TypeInfo::UserDefined: {
        auto user = std::static_pointer_cast<const UserDefinedType>(pattern);
        if (auto it = bound.find(user->name); it != bound.end() && user->typeArgs.empty()) return it->second;
        for (const Token& p : g.parameters)
            if (p.value == user->name) return unknown;
        if (user->typeArgs.empty()) return pattern;
        std::vector<TypePtr> arguments;
        for (const auto& argument : user->typeArgs) {
            arguments.push_back(substitute(g, argument, bound));
            if (isFundamental(arguments.back(), BasicType::None)) return unknown;
        }
        return std::make_shared<UserDefinedType>(user->name, nullptr, user->position, arguments);
    }
    case TypeInfo::Pointer: {
        TypePtr inner = substitute(g, std::static_pointer_cast<const PointerType>(pattern)->pointingType, bound);
        return isFundamental(inner, BasicType::None) ? unknown : std::make_shared<PointerType>(inner);
    }
    case TypeInfo::Array: {
        auto array = std::static_pointer_cast<const ArrayType>(pattern);
        TypePtr inner = substitute(g, array->arrayType, bound);
        return isFundamental(inner, BasicType::None) ? unknown : std::make_shared<ArrayType>(inner, array->size, array->sizeName);
    }
    case TypeInfo::Function: {
        auto function = std::static_pointer_cast<const FunctionType>(pattern);
        std::vector<TypePtr> parameters;
        for (const auto& p : function->parameterTypes) parameters.push_back(substitute(g, p, bound));
        return std::make_shared<FunctionType>(substitute(g, function->returnType, bound), parameters);
    }
    default: return pattern;
    }
}

bool SemanticAnalyzer::genericFunctionValue(Identifier& node, GenericDefinition& g) {
    std::vector<TypePtr> arguments = node.typeArgs;
    if (arguments.empty() && isFunctionType(m_expectedType)) {
        auto* fn = static_cast<FunctionDefinition*>(g.templateDefinition.get());
        std::vector<TypePtr> types;
        for (const auto& p : fn->parameterList) types.push_back(p->type);
        std::map<std::string, TypePtr> bound;
        if (!unify(g, std::make_shared<FunctionType>(fn->returnType, types), m_expectedType, bound, node.idToken.position))
            return false;
        for (const Token& p : g.parameters)
            if (auto it = bound.find(p.value); it != bound.end() && !isFundamental(it->second, BasicType::None))
                arguments.push_back(it->second);
    }
    if (arguments.size() != g.parameters.size() && node.typeArgs.empty()) {
        m_errorHandler->reportError({"'" + node.idToken.value + "' is generic: write " + node.idToken.value + "::<"
                                         + parameterList(g) + "> with the types",
                                     node.idToken.position});
        return false;
    }
    Definition* instance = instantiate(g, arguments, node.idToken.position);
    if (!instance) return false;
    node.idToken.value = instance->getName();
    node.typeArgs.clear();
    return true;
}

bool SemanticAnalyzer::passCodeAddress(ExpressionPtr& argument) {
    if (auto* conversion = dynamic_cast<CastExpression*>(argument.get()))
        if (dynamic_cast<NullPointer*>(conversion->expr.get())) return true;
    auto* name = dynamic_cast<Identifier*>(argument.get());
    auto* lambda = dynamic_cast<LambdaExpression*>(argument.get());
    const Position at = exprPosition(argument.get());
    auto fail = [&](const std::string& message) {
        m_errorHandler->reportError({message, at});
        return false;
    };
    if (!(name && name->isFunction) && !(lambda && lambda->captures.empty()))
        return fail(lambda ? "C can't call a function that uses variables from around it ('" + sourceName(lambda->captures[0].outerName)
                                 + "'); pass them another way"
                           : "C functions take a function's name here (or a function written in place), not a variable holding one");
    auto type = std::static_pointer_cast<const FunctionType>(argument->expressionType);
    bool plain = plainForC(type->returnType);
    for (const auto& p : type->parameterTypes) plain &= plainForC(p);
    if (!plain) return fail("C can only call functions with integers, pointers and strings, not a '" + type->typeName() + "'");
    if (name) name->codeAddress = true;
    else lambda->codeAddress = true;
    return true;
}

// Finds `name` in the functions around the current lambda and copies it in:
// it becomes a constant of the lambda's own. True if there is one.
bool SemanticAnalyzer::captureLocal(const std::string& name) {
    if (!m_lambda || m_localStack.empty()) return false;
    LambdaContext& context = *m_lambda;
    auto find = [&]() -> const SymbolEntry* {
        for (size_t i = context.scopes.size(); i-- > 0;)
            if (auto it = context.scopes[i].find(name); it != context.scopes[i].end()) return &it->second;
        return nullptr;
    };
    const SymbolEntry* outer = find();
    if (!outer) { // further out: captured by the lambda around this one first
        std::swap(m_localStack, context.scopes);
        m_lambda = context.outer;
        const bool found = captureLocal(name);
        m_lambda = &context;
        std::swap(m_localStack, context.scopes);
        if (!found) return false;
        outer = find();
    }
    SymbolEntry entry = *outer;
    if (!entry.constant || m_keepName) {
        if (hasDestroy(entry.type) || (isArrayType(entry.type) && std::static_pointer_cast<const ArrayType>(entry.type)->size == 0)) {
            m_errorHandler->reportError({"'" + name + "' is a '" + entry.type->typeName() + "', which can't be copied into this function; "
                                             "take a pointer first and use that",
                                         entry.position});
            m_ok = false;
        }
        entry.name = createUnique(name);
        entry.isConst = true;
        entry.isCaptured = true;
        entry.isArrayParameter = isArrayType(entry.type);
        context.captures.push_back({outer->name, entry.name, entry.type});
    }
    m_localStack[0][name] = entry;
    return true;
}

void SemanticAnalyzer::visit(LambdaExpression& node) {
    auto expected = isFunctionType(m_expectedType) ? std::static_pointer_cast<const FunctionType>(m_expectedType) : nullptr;
    if (expected && expected->parameterTypes.size() != node.parameters.size()) expected = nullptr;
    std::vector<TypePtr> types;
    for (size_t i = 0; i < node.parameters.size(); i++) {
        Parameter& p = *node.parameters[i];
        if (!p.type && expected && !isFundamental(expected->parameterTypes[i], BasicType::None)) p.type = expected->parameterTypes[i];
        if (!p.type) {
            m_errorHandler->reportError({"Can't tell the type of '" + p.nameToken.value + "' here; write " + p.nameToken.value + ": type",
                                         p.nameToken.position});
            m_ok = false;
            return;
        }
        if (p.defaultValue || p.contract) {
            m_errorHandler->reportError({"Only functions defined with a name can have defaults and conditions", p.nameToken.position});
            m_ok = false;
            return;
        }
        if (!validateType(p.type, p.nameToken.position)) { m_ok = false; return; }
        if (destroyedByValue(p.type, "Parameter '" + p.nameToken.value + "'", p.nameToken.position)) return;
        types.push_back(p.type);
    }
    TypePtr returnType = node.returnType;
    if (!returnType && expected && !isFundamental(expected->returnType, BasicType::None)) returnType = expected->returnType;
    if (!validateType(returnType, node.token.position)) { m_ok = false; return; }

    auto function = std::make_unique<FunctionDefinition>(node.token, std::move(node.parameters), returnType, nullptr);
    function->nameToken.value = (m_functionNode ? m_functionNode->nameToken.value : "") + ".fn" + std::to_string(m_lambdaIndex++);
    function->line = node.token.position.line;
    function->fromLibrary = m_functionNode && m_functionNode->fromLibrary;
    if (node.value) {
        const Position at = exprPosition(node.value.get());
        StatementList statements;
        if (isFundamental(returnType, BasicType::Null))
            statements.push_back(std::make_unique<ExpressionStatement>(std::move(node.value), at));
        else
            statements.push_back(std::make_unique<ReturnStatement>(std::move(node.value), Token{RETURN, "return", at}));
        statements.back()->line = at.line;
        function->functionBody = std::make_unique<CompoundStatement>(std::move(statements));
    } else {
        function->functionBody = std::move(node.body);
    }

    LambdaContext context;
    {
        Restore currentFunction(m_currentFunction);
        Restore label(m_currentFunctionLabel);
        Restore inFile(m_inFileCode);
        Restore inMain(m_inTopLevelMain);
        Restore inferring(m_inferReturn);
        Restore inDefer(m_inDefer);
        Restore loops(m_loopStack);
        Restore expectedType(m_expectedType);
        Restore owned(m_ownedTarget);
        Restore literals(m_allowArrayLiteral);
        Restore outerLambda(m_lambda);
        context.outer = m_lambda;
        context.scopes = std::move(m_localStack);
        m_lambda = &context;
        m_localStack = { {} };
        m_loopStack.clear();
        m_inFileCode = m_inTopLevelMain = m_inDefer = m_allowArrayLiteral = false;
        m_expectedType = nullptr;
        m_ownedTarget = nullptr;
        m_inferReturn = !returnType;
        m_currentFunction = std::make_shared<FunctionType>(returnType ? returnType : fundamental(BasicType::None), types);
        m_currentFunctionLabel = "This function";
        if (!analyzeParameters(function->parameterList)) m_ok = false;
        analyze(function->functionBody);
        returnType = m_currentFunction->returnType;
        if (isFundamental(returnType, BasicType::None)) returnType = fundamental(BasicType::Null);
        if (m_ok && !isFundamental(returnType, BasicType::Null) && !alwaysReturns(function->functionBody.get())) {
            m_errorHandler->reportError({"This function does not return a value on every path", node.token.position});
            m_ok = false;
        }
        m_localStack = std::move(context.scopes);
    }
    if (!m_ok) return;
    function->returnType = returnType;
    function->analyzed = true;

    // The record: the code's address, then each captured value.
    int64_t offset = 8;
    for (Capture& capture : context.captures) {
        const int64_t alignment = typeAlignment(capture.type);
        capture.offset = (offset + alignment - 1) / alignment * alignment;
        offset = capture.offset + typeByteSize(capture.type);
    }
    node.recordSize = (offset + 7) / 8 * 8;
    node.captures = context.captures;
    function->captures = std::move(context.captures);
    node.functionName = function->nameToken.value;
    m_instances.push_back(std::move(function));
    node.expressionType = std::make_shared<FunctionType>(returnType, types);
}

// -- Examples ---------------------------------------------------------------------------------

void SemanticAnalyzer::visit(ExampleDefinition& node) {
    SymbolDefinition symbol{"example", node.text};
    symbol.position = node.token.position;
    record("", symbol);
    m_localStack.clear();
    pushScope();
    analyze(node.expression);
    if (m_ok && !checkCondition(node.expression.get(), m_errorHandler)) m_ok = false;
    popScope();
}

} // namespace Fractal
