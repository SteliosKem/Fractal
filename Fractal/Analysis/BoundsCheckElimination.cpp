// BoundsCheckElimination.cpp
// See BoundsCheckElimination.h for the rules.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include "BoundsCheckElimination.h"

#include <climits>
#include <functional>
#include <map>
#include <optional>
#include <vector>

namespace Fractal {

namespace {

// -- Expression helpers -------------------------------------------------------

Expression* stripCasts(Expression* e) {
    while (auto* cast = dynamic_cast<CastExpression*>(e)) e = cast->expr.get();
    return e;
}

std::optional<int64_t> constantOf(Expression* e) {
    if (auto* literal = dynamic_cast<IntegerLiteral*>(stripCasts(e))) return literal->value;
    return std::nullopt;
}

std::string nameOf(Expression* e) {
    if (auto* id = dynamic_cast<Identifier*>(stripCasts(e))) return id->idToken.value;
    return "";
}

// Direct subexpressions of `e`.
std::vector<Expression*> children(Expression* e) {
    if (auto* n = dynamic_cast<BinaryOperation*>(e)) return {n->left.get(), n->right.get()};
    if (auto* n = dynamic_cast<UnaryOperation*>(e)) return {n->expression.get()};
    if (auto* n = dynamic_cast<Assignment*>(e)) return {n->left.get(), n->right.get()};
    if (auto* n = dynamic_cast<CastExpression*>(e)) return {n->expr.get()};
    if (auto* n = dynamic_cast<DereferenceExpression*>(e)) return {n->expr.get()};
    if (auto* n = dynamic_cast<AddressOfExpression*>(e)) return {n->expr.get()};
    if (auto* n = dynamic_cast<IndexExpression*>(e)) return {n->expr.get(), n->index.get()};
    if (auto* n = dynamic_cast<MemberAccess*>(e)) return {n->left.get(), n->right.get()};
    if (auto* n = dynamic_cast<Call*>(e)) {
        std::vector<Expression*> args;
        for (auto& arg : n->argumentList) args.push_back(arg->expression.get());
        return args;
    }
    if (auto* n = dynamic_cast<ArrayList*>(e)) {
        std::vector<Expression*> elements;
        for (auto& element : n->elements) elements.push_back(element.expression.get());
        return elements;
    }
    return {};
}

void forEachExpression(Expression* e, const std::function<void(Expression*)>& f) {
    if (!e) return;
    f(e);
    for (Expression* child : children(e)) forEachExpression(child, f);
}

// Every expression in `s` and its nested statements; `def` sees definitions.
void forEachInStatement(Statement* s, const std::function<void(Expression*)>& f,
                        const std::function<void(VariableDefinition&)>& def) {
    if (!s) return;
    if (auto* n = dynamic_cast<CompoundStatement*>(s)) {
        for (auto& child : n->statements) forEachInStatement(child.get(), f, def);
    } else if (auto* n = dynamic_cast<IfStatement*>(s)) {
        forEachExpression(n->condition.get(), f);
        forEachInStatement(n->ifBody.get(), f, def);
        forEachInStatement(n->elseBody.get(), f, def);
    } else if (auto* n = dynamic_cast<WhileStatement*>(s)) {
        forEachExpression(n->condition.get(), f);
        forEachInStatement(n->loopBody.get(), f, def);
    } else if (auto* n = dynamic_cast<LoopStatement*>(s)) {
        forEachInStatement(n->loopBody.get(), f, def);
    } else if (auto* n = dynamic_cast<ExpressionStatement*>(s)) {
        forEachExpression(n->expression.get(), f);
    } else if (auto* n = dynamic_cast<ReturnStatement*>(s)) {
        forEachExpression(n->expression.get(), f);
    } else if (auto* n = dynamic_cast<VariableDefinition*>(s)) {
        def(*n);
        forEachExpression(n->initializer.get(), f);
    }
}

// Names of variables assigned (or defined) anywhere in an expression/statement.
std::set<std::string> assignedIn(Expression* e) {
    std::set<std::string> names;
    forEachExpression(e, [&](Expression* x) {
        if (auto* a = dynamic_cast<Assignment*>(x)) {
            std::string name = nameOf(a->left.get());
            if (!name.empty() && dynamic_cast<Identifier*>(a->left.get())) names.insert(name);
        }
    });
    return names;
}

std::set<std::string> assignedIn(Statement* s) {
    std::set<std::string> names;
    forEachInStatement(
        s,
        [&](Expression* x) {
            if (auto* a = dynamic_cast<Assignment*>(x))
                if (auto* id = dynamic_cast<Identifier*>(a->left.get())) names.insert(id->idToken.value);
        },
        [&](VariableDefinition& v) { names.insert(v.nameToken.value); });
    return names;
}

// -- The pass -----------------------------------------------------------------

// `index < array.size` (array non-empty) or `index < constant`.
struct Fact {
    std::string index;
    std::string array;
    int64_t constant{ -1 };
};

struct VariableInfo {
    int definitions{ 0 };
    bool nonNegative{ true };
    bool isI64{ false };
    bool addressTaken{ false };
    int64_t maxIncrement{ 0 };
};

class Eliminator {
public:
    Eliminator(FunctionDefinition& function, const std::set<std::string>& globals)
        : m_function{ function }, m_globals{ globals } {}

    void run() {
        collectVariables();
        std::set<std::string> modified;
        block(m_function.functionBody.get(), {}, modified);
    }

private:
    // -- Step 1: which locals are never negative ------------------------------

    void collectVariables() {
        forEachInStatement(
            m_function.functionBody.get(),
            [&](Expression* e) {
                if (auto* a = dynamic_cast<Assignment*>(e)) {
                    if (auto* id = dynamic_cast<Identifier*>(a->left.get()))
                        noteAssignment(id->idToken.value, a->right.get());
                } else if (auto* addr = dynamic_cast<AddressOfExpression*>(e)) {
                    std::string name = nameOf(addr->expr.get());
                    if (!name.empty()) m_variables[name].addressTaken = true;
                }
            },
            [&](VariableDefinition& v) {
                VariableInfo& info = m_variables[v.nameToken.value];
                info.definitions++;
                info.isI64 = typeSize(v.variableType) == Size::QWord;
                auto init = v.initializer ? constantOf(v.initializer.get()) : std::nullopt;
                if (!init || *init < 0) info.nonNegative = false;
            });
    }

    // `v = c` (c >= 0) or `v = v + c` / `v = c + v` (c >= 0) keep v >= 0.
    void noteAssignment(const std::string& name, Expression* value) {
        VariableInfo& info = m_variables[name];
        if (auto c = constantOf(value); c && *c >= 0) return;
        if (auto* sum = dynamic_cast<BinaryOperation*>(stripCasts(value)); sum && sum->operatorToken.type == PLUS) {
            for (auto [self, step] : {std::pair{sum->left.get(), sum->right.get()},
                                      std::pair{sum->right.get(), sum->left.get()}}) {
                auto c = constantOf(step);
                if (nameOf(self) == name && dynamic_cast<Identifier*>(stripCasts(self)) && c && *c >= 0) {
                    info.maxIncrement = std::max(info.maxIncrement, *c);
                    return;
                }
            }
        }
        info.nonNegative = false;
    }

    // A name that refers to exactly one variable throughout the function.
    bool unambiguous(const std::string& name) const {
        auto it = m_variables.find(name);
        int definitions = it == m_variables.end() ? 0 : it->second.definitions;
        return definitions <= 1 && !(definitions == 1 && m_globals.count(name));
    }

    bool neverNegative(const std::string& name) const {
        auto it = m_variables.find(name);
        return it != m_variables.end() && it->second.definitions == 1 && it->second.nonNegative
            && !it->second.addressTaken && !m_globals.count(name);
    }

    // -- Step 2: guards ---------------------------------------------------------

    static std::vector<Fact> factsFrom(Expression* condition) {
        std::vector<Fact> facts;
        auto* op = dynamic_cast<BinaryOperation*>(stripCasts(condition));
        if (!op) return facts;
        if (op->operatorToken.type == AND) {
            facts = factsFrom(op->left.get());
            auto more = factsFrom(op->right.get());
            facts.insert(facts.end(), more.begin(), more.end());
            return facts;
        }
        // `i < bound`, or the same written `bound > i`.
        Expression *index = nullptr, *bound = nullptr;
        if (op->operatorToken.type == LESS) { index = op->left.get(); bound = op->right.get(); }
        if (op->operatorToken.type == GREATER) { index = op->right.get(); bound = op->left.get(); }
        if (!index || nameOf(index).empty()) return facts;

        Fact fact;
        fact.index = nameOf(index);
        if (auto* member = dynamic_cast<MemberAccess*>(stripCasts(bound))) {
            if (!dynamic_cast<Identifier*>(member->left.get())) return facts;
            fact.array = nameOf(member->left.get());   // `.size` (the only array member)
        } else if (auto c = constantOf(bound)) {
            fact.constant = *c;
        } else {
            return facts;
        }
        facts.push_back(fact);
        return facts;
    }

    // -- Step 3: walk the function, proving accesses ----------------------------

    bool proven(IndexExpression& access, const std::vector<Fact>& facts,
                const std::set<std::string>& modified) const {
        if (!isArrayType(access.expr->expressionType)) return false;
        std::string index = nameOf(access.index.get());
        if (index.empty() || modified.count(index) || !neverNegative(index)) return false;

        // A `.size` guard must name this very array; a constant guard only
        // needs the array's static size, so any array expression (m[r] in
        // m[r][c]) qualifies.
        auto* base = dynamic_cast<Identifier*>(access.expr.get());
        std::string array = base && unambiguous(base->idToken.value) ? base->idToken.value : "";

        auto type = std::static_pointer_cast<const ArrayType>(access.expr->expressionType);
        const VariableInfo& info = m_variables.at(index);
        for (const Fact& fact : facts) {
            if (fact.index != index) continue;
            int64_t bound = -1;   // largest possible index + 1, if known
            if (!fact.array.empty() && fact.array == array) {
                bound = type->size ? (int64_t)type->size : -1;
            } else if (fact.array.empty() && type->size && fact.constant <= (int64_t)type->size) {
                bound = fact.constant;
            } else {
                continue;
            }
            // An i32 index must not be able to wrap past INT32_MAX.
            if (!info.isI64 && (bound < 0 || bound + info.maxIncrement > (int64_t)INT32_MAX + 1))
                continue;
            return true;
        }
        return false;
    }

    // Marks proven accesses in `e`. The right side of `and` also knows the
    // left side's facts.
    void expression(Expression* e, const std::vector<Fact>& facts,
                    const std::set<std::string>& modified) {
        if (!e) return;
        if (auto* op = dynamic_cast<BinaryOperation*>(e); op && op->operatorToken.type == AND) {
            expression(op->left.get(), facts, modified);
            // The right side runs right after the left side compared its
            // indexes, so those are fresh there.
            std::set<std::string> rightModified = modified;
            auto withLeft = guard(op->left.get(), facts, rightModified);
            expression(op->right.get(), withLeft, rightModified);
            return;
        }
        if (auto* access = dynamic_cast<IndexExpression*>(e))
            if (proven(*access, facts, modified)) access->provenInBounds = true;
        for (Expression* child : children(e)) expression(child, facts, modified);
    }

    // Checks an expression evaluated as one step: assignments inside it make
    // their variables unreliable for the whole expression.
    void step(Expression* e, const std::vector<Fact>& facts, std::set<std::string>& modified) {
        std::set<std::string> local = modified;
        for (const auto& name : assignedIn(e)) local.insert(name);
        expression(e, facts, local);
        modified = local;
    }

    // Facts a condition establishes for the code it guards.
    static std::vector<Fact> guard(Expression* condition, std::vector<Fact> facts,
                                   std::set<std::string>& modified) {
        if (!assignedIn(condition).empty()) return facts;
        for (const Fact& fact : factsFrom(condition)) {
            facts.push_back(fact);
            modified.erase(fact.index);   // freshly compared
        }
        return facts;
    }

    void block(Statement* s, const std::vector<Fact>& facts, std::set<std::string>& modified) {
        if (!s) return;
        if (auto* n = dynamic_cast<CompoundStatement*>(s)) {
            for (auto& child : n->statements) block(child.get(), facts, modified);
        } else if (auto* n = dynamic_cast<IfStatement*>(s)) {
            step(n->condition.get(), facts, modified);
            std::set<std::string> thenModified = modified, elseModified = modified;
            auto thenFacts = guard(n->condition.get(), facts, thenModified);
            block(n->ifBody.get(), thenFacts, thenModified);
            block(n->elseBody.get(), facts, elseModified);
            modified = thenModified;
            modified.insert(elseModified.begin(), elseModified.end());
        } else if (auto* n = dynamic_cast<WhileStatement*>(s)) {
            // Each iteration starts at the condition, after any number of
            // previous iterations: whatever the loop assigns is unreliable
            // there, except what the condition itself just compared.
            std::set<std::string> inLoop = modified;
            for (const auto& name : assignedIn(n->condition.get())) inLoop.insert(name);
            for (const auto& name : assignedIn(n->loopBody.get())) inLoop.insert(name);
            expression(n->condition.get(), facts, inLoop);
            std::set<std::string> bodyModified = inLoop;
            auto bodyFacts = guard(n->condition.get(), facts, bodyModified);
            block(n->loopBody.get(), bodyFacts, bodyModified);
            modified = inLoop;
        } else if (auto* n = dynamic_cast<LoopStatement*>(s)) {
            std::set<std::string> inLoop = modified;
            for (const auto& name : assignedIn(n->loopBody.get())) inLoop.insert(name);
            std::set<std::string> bodyModified = inLoop;
            block(n->loopBody.get(), facts, bodyModified);
            modified = inLoop;
        } else if (auto* n = dynamic_cast<ExpressionStatement*>(s)) {
            step(n->expression.get(), facts, modified);
        } else if (auto* n = dynamic_cast<ReturnStatement*>(s)) {
            step(n->expression.get(), facts, modified);
        } else if (auto* n = dynamic_cast<VariableDefinition*>(s)) {
            step(n->initializer.get(), facts, modified);
            modified.insert(n->nameToken.value);
        }
    }

    FunctionDefinition& m_function;
    const std::set<std::string>& m_globals;
    std::map<std::string, VariableInfo> m_variables;
};

} // namespace

void eliminateBoundsChecks(FunctionDefinition& function, const std::set<std::string>& globalNames) {
    if (!function.functionBody) return;
    Eliminator(function, globalNames).run();
}

} // namespace Fractal
