// BoundsCheckElimination.cpp
// See BoundsCheckElimination.h for the rules.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include "BoundsCheckElimination.h"

#include <climits>
#include <functional>
#include <map>
#include <optional>
#include <tuple>
#include <vector>

namespace Fractal {

namespace {

// -- Expression helpers -------------------------------------------------------

// Casts that keep a value in range as far as this pass is concerned: to a
// signed 32- or 64-bit integer, not from an unsigned type of that size, and
// not an explicit narrowing (`i32(n)` can turn a big n into a small one).
bool keepsValue(const CastExpression& cast) {
    if (!isFundamental(cast.target, BasicType::I32) && !isFundamental(cast.target, BasicType::I64)) return false;
    const TypePtr& from = cast.expr->expressionType;
    if (!(bool)isNumType(from)) return false;
    const int to = (int)typeSize(cast.target), size = (int)typeSize(from);
    if (isUnsignedType(from)) return size < to;
    return size <= to || !cast.isExplicit;
}

// Also sees through a compound assignment's CompoundValue to its target, so
// `i += 1` reads like `i = i + 1`.
Expression* stripCasts(Expression* e) {
    while (true) {
        if (auto* cast = dynamic_cast<CastExpression*>(e); cast && keepsValue(*cast)) e = cast->expr.get();
        else if (auto* current = dynamic_cast<CompoundValue*>(e)) e = current->target;
        else return e;
    }
}

// An integer constant, including a negated one (`-1` parses as -(1)).
std::optional<int64_t> constantOf(Expression* e) {
    // Converted like the program would: `let i: i32 = 3000000000;` is negative.
    if (auto* cast = dynamic_cast<CastExpression*>(e)) {
        auto inner = (bool)isNumType(cast->target) ? constantOf(cast->expr.get()) : std::nullopt;
        if (!inner) return std::nullopt;
        return fitConstant(*inner, cast->target);
    }
    if (auto* literal = dynamic_cast<IntegerLiteral*>(e)) return literal->value;
    if (auto* unary = dynamic_cast<UnaryOperation*>(e); unary && unary->operatorToken.type == MINUS)
        if (auto inner = constantOf(unary->expression.get())) return -*inner;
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
    // The right side is a field name, never a variable.
    if (auto* n = dynamic_cast<MemberAccess*>(e)) return {n->left.get()};
    if (auto* n = dynamic_cast<Call*>(e)) {
        std::vector<Expression*> args;
        if (n->callee) args.push_back(n->callee.get());
        for (auto& arg : n->argumentList) args.push_back(arg->expression.get());
        return args;
    }
    if (auto* n = dynamic_cast<EnumValue*>(e)) {
        if (n->payload) return {n->payload.get()};
        return {};
    }
    if (auto* n = dynamic_cast<EnumExtract*>(e)) return {n->object.get()};
    if (auto* n = dynamic_cast<TryExpression*>(e)) return {n->expr.get()};
    if (auto* n = dynamic_cast<SliceExpression*>(e)) return {n->base.get(), n->from.get(), n->to.get()};
    if (auto* n = dynamic_cast<InterpolatedString*>(e)) {
        std::vector<Expression*> values;
        for (auto& part : n->parts) values.push_back(part.value.get());
        return values;
    }
    if (auto* n = dynamic_cast<ObjectLiteral*>(e)) {
        std::vector<Expression*> values;
        for (auto& field : n->fields) values.push_back(field.value.get());
        if (n->initCall) values.push_back(n->initCall.get()); // `P(&i)` runs init()
        return values;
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

} // namespace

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
    } else if (auto* n = dynamic_cast<MatchStatement*>(s)) {
        forEachExpression(n->subject.get(), f);
        for (auto& arm : n->arms) {
            forEachInStatement(arm.binding.get(), f, def);
            forEachInStatement(arm.body.get(), f, def);
        }
    } else if (auto* n = dynamic_cast<WhileStatement*>(s)) {
        forEachExpression(n->condition.get(), f);
        forEachInStatement(n->loopBody.get(), f, def);
        forEachInStatement(n->step.get(), f, def);
    } else if (auto* n = dynamic_cast<ForStatement*>(s)) {
        forEachInStatement(n->lowered.get(), f, def);
    } else if (auto* n = dynamic_cast<DeferStatement*>(s)) {
        forEachInStatement(n->body.get(), f, def);
    } else if (auto* n = dynamic_cast<ContractStatement*>(s)) {
        forEachExpression(n->condition.get(), f);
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

namespace {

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

// What a guard (a condition that just evaluated to true) says about an index.
struct Fact {
    enum Kind { Upper, Lower } kind{ Upper };
    std::string index;
    // Upper: index < bound, where bound is `array.size` (array non-empty) or
    // `constant`. staticSize is the array's static size (0 if unknown).
    std::string array;
    int64_t staticSize{ 0 };
    int64_t constant{ -1 };
    // Upper bound as a number, if known.
    int64_t numeric() const { return !array.empty() ? (staticSize ? staticSize : -1) : constant; }
};

// How a variable is initialized and assigned across the whole function.
struct VariableInfo {
    int definitions{ 0 };
    bool isI64{ false };
    bool addressTaken{ false };
    // Initializer: a constant (>= 0), `X.size - k` (k >= 1), or anything else.
    std::optional<int64_t> initConstant;
    std::string initArray;      // X in `X.size - k`
    int64_t initArraySize{ 0 }; // X's static size (0 if unknown)
    // Assignments: v = v + c, v = v - c (c >= 0), v = c (c >= 0), or other.
    bool increments{ false }, decrements{ false }, otherAssignments{ false };
    int64_t maxConstantAssigned{ -1 };
    // Set by the first walk: every increment / decrement happens where a
    // guard keeps the result in 32-bit range (only matters for i32).
    bool incrementsGuarded{ true }, decrementsGuarded{ true };
};

class Eliminator {
public:
    Eliminator(FunctionDefinition& function, const std::set<std::string>& globals, bool trustContracts)
        : m_function{ function }, m_globals{ globals }, m_trustContracts{ trustContracts } {
        for (const auto& parameter : function.parameterList)
            if (!isPlainInteger(parameter->type)) m_otherTypes.insert(parameter->nameToken.value);
    }

    // The rules here are about i32 and i64: unsigned variables wrap to big
    // values instead of negative ones, and smaller ones wrap much earlier.
    static bool isPlainInteger(const TypePtr& type) {
        return isFundamental(type, BasicType::I32) || isFundamental(type, BasicType::I64);
    }

    void run() {
        collectVariables();
        // Walk 1 only checks that i32 increments / decrements are guarded
        // (needed before invariants can be trusted); walk 2 marks accesses.
        std::vector<Fact> facts;
        m_marking = false;
        block(m_function.functionBody.get(), facts);
        facts.clear();
        m_marking = true;
        block(m_function.functionBody.get(), facts);
    }

private:
    // -- Variables --------------------------------------------------------------

    // `X.size - k` (k >= 0) as (X, k, X's static size); k = -1 if not that shape.
    static std::tuple<std::string, int64_t, int64_t> sizeMinus(Expression* e) {
        e = stripCasts(e);
        int64_t k = 0;
        if (auto* op = dynamic_cast<BinaryOperation*>(e); op && op->operatorToken.type == MINUS) {
            auto c = constantOf(op->right.get());
            if (!c) return {"", -1, 0};
            k = *c;
            e = stripCasts(op->left.get());
        }
        auto* member = dynamic_cast<MemberAccess*>(e);
        if (!member || !dynamic_cast<Identifier*>(member->left.get())
            || !isArrayType(member->left->expressionType))
            return {"", -1, 0};
        auto type = std::static_pointer_cast<const ArrayType>(member->left->expressionType);
        return {nameOf(member->left.get()), k, (int64_t)type->size};
    }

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
                if (!isPlainInteger(v.variableType)) m_otherTypes.insert(v.nameToken.value);
                info.isI64 = typeSize(v.variableType) == Size::QWord;
                if (!v.initializer) return;
                if (auto c = constantOf(v.initializer.get()); c && *c >= 0) {
                    info.initConstant = *c;
                } else if (auto [array, k, size] = sizeMinus(v.initializer.get()); k >= 1) {
                    info.initArray = array;
                    info.initArraySize = size;
                }
            });
    }

    // Classifies `name = value`: v + c, v - c, c, or other.
    enum class Step { Increment, Decrement, Constant, Other };
    static Step classify(const std::string& name, Expression* value, int64_t& amount) {
        if (auto c = constantOf(value); c && *c >= 0) { amount = *c; return Step::Constant; }
        auto* op = dynamic_cast<BinaryOperation*>(stripCasts(value));
        if (!op) return Step::Other;
        auto isSelf = [&](Expression* e) {
            return dynamic_cast<Identifier*>(stripCasts(e)) && nameOf(e) == name;
        };
        if (op->operatorToken.type == PLUS) {
            for (auto [self, step] : {std::pair{op->left.get(), op->right.get()},
                                      std::pair{op->right.get(), op->left.get()}}) {
                auto c = constantOf(step);
                if (isSelf(self) && c && *c >= 0) { amount = *c; return Step::Increment; }
            }
        }
        if (op->operatorToken.type == MINUS && isSelf(op->left.get())) {
            auto c = constantOf(op->right.get());
            if (c && *c >= 0) { amount = *c; return Step::Decrement; }
        }
        return Step::Other;
    }

    void noteAssignment(const std::string& name, Expression* value) {
        VariableInfo& info = m_variables[name];
        int64_t amount = 0;
        switch (classify(name, value, amount)) {
        case Step::Increment: info.increments = true; break;
        case Step::Decrement: info.decrements = true; break;
        case Step::Constant: info.maxConstantAssigned = std::max(info.maxConstantAssigned, amount); break;
        case Step::Other: info.otherAssignments = true; break;
        }
    }

    // A local (or parameter) whose value only changes through visible
    // assignments: not address-taken, not a global, not defined twice.
    bool trackable(const std::string& name) const {
        auto it = m_variables.find(name);
        if (m_globals.count(name) || m_otherTypes.count(name)) return false;
        return it == m_variables.end() || (it->second.definitions <= 1 && !it->second.addressTaken);
    }

    // A name that refers to exactly one array throughout the function.
    bool unambiguous(const std::string& name) const {
        auto it = m_variables.find(name);
        int definitions = it == m_variables.end() ? 0 : it->second.definitions;
        return definitions <= 1 && !(definitions == 1 && m_globals.count(name));
    }

    // Invariant: never negative (starts >= 0, only grows or is set >= 0, and
    // cannot wrap past the top of its range).
    bool neverNegative(const std::string& name) const {
        auto it = m_variables.find(name);
        if (it == m_variables.end() || it->second.definitions != 1 || !trackable(name)) return false;
        const VariableInfo& v = it->second;
        return v.initConstant && !v.decrements && !v.otherAssignments
            && (v.isI64 || v.incrementsGuarded);
    }

    // Invariant: always below the given array's size, for an access on
    // `array` (unambiguous name, or "") with static size `arraySize`. True
    // when the variable starts at `X.size - k` (k >= 1) or a constant below
    // the size, and only goes down (without wrapping past the bottom).
    bool alwaysBelowSize(const std::string& name, const std::string& array, int64_t arraySize) const {
        auto it = m_variables.find(name);
        if (it == m_variables.end() || it->second.definitions != 1 || !trackable(name)) return false;
        const VariableInfo& v = it->second;
        if (v.increments || v.otherAssignments || !(v.isI64 || v.decrementsGuarded)) return false;
        if (!v.initArray.empty())
            return v.maxConstantAssigned < 0
                && ((v.initArray == array && !array.empty())
                    || (v.initArraySize && arraySize && v.initArraySize <= arraySize));
        if (v.initConstant)
            return arraySize && std::max(*v.initConstant, v.maxConstantAssigned) < arraySize;
        return false;
    }

    // -- Guards -----------------------------------------------------------------

    static std::vector<Fact> factsFrom(Expression* condition) {
        std::vector<Fact> facts;
        auto* op = dynamic_cast<BinaryOperation*>(stripCasts(condition));
        if (!op) return facts;
        TokenType t = op->operatorToken.type;
        if (t == AND) {
            facts = factsFrom(op->left.get());
            auto more = factsFrom(op->right.get());
            facts.insert(facts.end(), more.begin(), more.end());
            return facts;
        }
        // Normalize `a > b` to `b < a` and `a >= b` to `b <= a`.
        Expression *left = op->left.get(), *right = op->right.get();
        if (t == GREATER) { std::swap(left, right); t = LESS; }
        if (t == GREATER_EQUAL) { std::swap(left, right); t = LESS_EQUAL; }
        if (t != LESS && t != LESS_EQUAL) return facts;
        const bool strict = t == LESS;

        // Upper: `i < bound` / `i <= bound`.
        if (std::string index = nameOf(left); !index.empty()) {
            Fact fact;
            fact.kind = Fact::Upper;
            fact.index = index;
            if (auto [array, k, size] = sizeMinus(right); k >= (strict ? 0 : 1)) {
                fact.array = array;              // i < X.size - k  or  i <= X.size - k
                fact.staticSize = size;
                facts.push_back(fact);
            } else if (auto c = constantOf(right)) {
                fact.constant = strict ? *c : *c + 1;
                facts.push_back(fact);
            }
        }
        // Lower: `c < i` / `c <= i` with the bound >= 0 afterwards.
        if (std::string index = nameOf(right); !index.empty()) {
            if (auto c = constantOf(left); c && (strict ? *c >= -1 : *c >= 0)) {
                Fact fact;
                fact.kind = Fact::Lower;
                fact.index = index;
                facts.push_back(fact);
            }
        }
        return facts;
    }

    // Drops facts about variables assigned by `assigned`.
    static void kill(std::vector<Fact>& facts, const std::set<std::string>& assigned) {
        std::erase_if(facts, [&](const Fact& f) { return assigned.count(f.index) > 0; });
    }

    // Facts after `condition` was true (none if it assigns anything).
    static std::vector<Fact> guarded(Expression* condition, std::vector<Fact> facts) {
        if (!assignedIn(condition).empty()) return facts;
        auto more = factsFrom(condition);
        facts.insert(facts.end(), more.begin(), more.end());
        return facts;
    }

    // -- Proving accesses -------------------------------------------------------

    bool proven(IndexExpression& access, const std::vector<Fact>& facts) const {
        if (!isArrayType(access.expr->expressionType)) return false;
        std::string index = nameOf(access.index.get());
        if (index.empty() || !trackable(index)) return false;

        auto* base = dynamic_cast<Identifier*>(access.expr.get());
        std::string array = base && unambiguous(base->idToken.value) ? base->idToken.value : "";
        int64_t size = (int64_t)std::static_pointer_cast<const ArrayType>(access.expr->expressionType)->size;

        bool lower = neverNegative(index), upper = alwaysBelowSize(index, array, size);
        for (const Fact& f : facts) {
            if (f.index != index) continue;
            if (f.kind == Fact::Lower) lower = true;
            // `.size` of this very array, or a numeric bound within its size.
            else if ((!f.array.empty() && f.array == array)
                     || (f.numeric() >= 0 && size && f.numeric() <= size))
                upper = true;
        }
        return lower && upper;
    }

    // Why proven() is false, in the source's terms.
    std::string whyNot(IndexExpression& access, const std::vector<Fact>& facts) const {
        const std::string index = nameOf(access.index.get());
        const std::string shown = "'" + index.substr(0, index.find('.')) + "'";
        auto* base = dynamic_cast<Identifier*>(access.expr.get());
        const std::string size = base ? base->idToken.value.substr(0, base->idToken.value.find('.')) + ".size" : "the array's size";
        if (index.empty())
            return "the index is computed here, and only a variable's range is followed; with `let k = ...;`, a test "
                   "`k >= 0 and k < " + size + "` before it lets the check go";
        if (m_globals.count(index)) return shown + " is a global, which other functions may change; copy it to a local variable";
        if (!trackable(index)) return shown + " can change through its address";
        bool lower = neverNegative(index);
        for (const Fact& f : facts) lower |= f.index == index && f.kind == Fact::Lower;
        if (!lower) return "nothing shows that " + shown + " isn't negative; start it at 0 or test `>= 0`";
        return "nothing shows that " + shown + " stays below " + size + "; loop with `for i in 0.." + size + "`, or test `< " + size + "`";
    }

    // Walk 1: an i32 step is guarded if the facts at that point keep its
    // result within 32 bits.
    void noteSteps(Expression* e, const std::vector<Fact>& facts) {
        std::map<std::string, int> count;
        forEachExpression(e, [&](Expression* x) {
            auto* a = dynamic_cast<Assignment*>(x);
            auto* id = a ? dynamic_cast<Identifier*>(a->left.get()) : nullptr;
            if (!id) return;
            const std::string& name = id->idToken.value;
            auto it = m_variables.find(name);
            if (it == m_variables.end()) return;
            VariableInfo& info = it->second;
            int64_t amount = 0;
            Step step = classify(name, a->right.get(), amount);
            // More than one assignment to v in one expression: give up.
            bool repeated = ++count[name] > 1;
            if (step == Step::Increment) {
                // A `for` loop's step only runs while the variable is below
                // its end, so it can't wrap.
                bool ok = m_inLoopStep;
                for (const Fact& f : facts)
                    if (f.index == name && f.kind == Fact::Upper && f.numeric() >= 0
                        && f.numeric() - 1 + amount <= (int64_t)INT32_MAX)
                        ok = true;
                if (!ok || repeated) info.incrementsGuarded = false;
            } else if (step == Step::Decrement) {
                bool ok = false;
                for (const Fact& f : facts)
                    if (f.index == name && f.kind == Fact::Lower && amount <= (int64_t)INT32_MAX)
                        ok = true;
                if (!ok || repeated) info.decrementsGuarded = false;
            }
        });
    }

    // Marks proven accesses in `e`. The right side of `and` also knows the
    // left side's facts.
    void expression(Expression* e, const std::vector<Fact>& facts) {
        if (!e || !m_marking) return;
        if (auto* op = dynamic_cast<BinaryOperation*>(e); op && op->operatorToken.type == AND) {
            expression(op->left.get(), facts);
            expression(op->right.get(), guarded(op->left.get(), facts));
            return;
        }
        if (auto* access = dynamic_cast<IndexExpression*>(e))
            if (isArrayType(access->expr->expressionType)) {
                if (proven(*access, facts)) access->provenInBounds = true;
                else access->checkReason = whyNot(*access, facts);
            }
        for (Expression* child : children(e)) expression(child, facts);
    }

    // An expression evaluated as one step: its assignments make their
    // variables' facts unreliable within it, and kill them afterwards.
    void step(Expression* e, std::vector<Fact>& facts) {
        if (!e) return;
        if (!m_marking) noteSteps(e, facts);
        std::vector<Fact> during = facts;
        auto assigned = assignedIn(e);
        kill(during, assigned);
        expression(e, during);
        kill(facts, assigned);
    }

    void block(Statement* s, std::vector<Fact>& facts) {
        if (!s) return;
        if (auto* n = dynamic_cast<CompoundStatement*>(s)) {
            for (auto& child : n->statements) block(child.get(), facts);
            // What a `defer` changes, it changes here.
            for (auto& child : n->statements)
                if (auto* deferred = dynamic_cast<DeferStatement*>(child.get())) kill(facts, assignedIn(deferred->body.get()));
        } else if (auto* n = dynamic_cast<IfStatement*>(s)) {
            step(n->condition.get(), facts);
            auto thenFacts = guarded(n->condition.get(), facts);
            auto elseFacts = facts;
            block(n->ifBody.get(), thenFacts);
            block(n->elseBody.get(), elseFacts);
            // Afterwards: what held before, minus anything either branch changed.
            kill(facts, assignedIn(n->ifBody.get()));
            kill(facts, assignedIn(n->elseBody.get()));
        } else if (auto* n = dynamic_cast<MatchStatement*>(s)) {
            // Each arm starts from what held before; afterwards, anything any
            // arm changed is unknown.
            step(n->subject.get(), facts);
            for (auto& arm : n->arms) {
                auto armFacts = facts;
                block(arm.body.get(), armFacts);
            }
            for (auto& arm : n->arms) kill(facts, assignedIn(arm.body.get()));
        } else if (auto* n = dynamic_cast<WhileStatement*>(s)) {
            // Each iteration starts at the condition after any number of
            // earlier iterations: facts about what the loop assigns are stale.
            kill(facts, assignedIn(n->condition.get()));
            kill(facts, assignedIn(n->loopBody.get()));
            kill(facts, assignedIn(n->step.get()));
            step(n->condition.get(), facts);
            auto bodyFacts = guarded(n->condition.get(), facts);
            block(n->loopBody.get(), bodyFacts);
            if (n->step) {
                std::vector<Fact> none;
                m_inLoopStep = true;
                block(n->step.get(), none);
                m_inLoopStep = false;
            }
        } else if (auto* n = dynamic_cast<ForStatement*>(s)) {
            block(n->lowered.get(), facts);
        } else if (auto* n = dynamic_cast<DeferStatement*>(s)) {
            std::vector<Fact> none; // it runs later
            block(n->body.get(), none);
        } else if (auto* n = dynamic_cast<ContractStatement*>(s)) {
            step(n->condition.get(), facts);
            if (m_trustContracts) facts = guarded(n->condition.get(), facts);
        } else if (auto* n = dynamic_cast<LoopStatement*>(s)) {
            kill(facts, assignedIn(n->loopBody.get()));
            auto bodyFacts = facts;
            block(n->loopBody.get(), bodyFacts);
        } else if (auto* n = dynamic_cast<ExpressionStatement*>(s)) {
            step(n->expression.get(), facts);
        } else if (auto* n = dynamic_cast<ReturnStatement*>(s)) {
            step(n->expression.get(), facts);
        } else if (auto* n = dynamic_cast<VariableDefinition*>(s)) {
            step(n->initializer.get(), facts);
            kill(facts, {n->nameToken.value});
        }
    }

    FunctionDefinition& m_function;
    const std::set<std::string>& m_globals;
    std::map<std::string, VariableInfo> m_variables;
    bool m_trustContracts;
    std::set<std::string> m_otherTypes; // variables that aren't an i32 or i64
    bool m_marking{ false };
    bool m_inLoopStep{ false };
};

} // namespace

void eliminateBoundsChecks(FunctionDefinition& function, const std::set<std::string>& globalNames,
                           bool trustContracts) {
    if (!function.functionBody) return;
    Eliminator(function, globalNames, trustContracts).run();
}

} // namespace Fractal
