// SemanticAnalyzer.cpp
// Visitor-based semantic analyzer implementation. Each visit() method does
// the work that the old analyzeExpressionX / analyzeStatementX / analyze
// DefinitionX functions did, but takes the concrete node by reference (no
// static_pointer_cast) and reports errors through m_ok rather than returning
// bool down a deep call chain.

#include <bit>
#include <map>
#include <set>
#include "SemanticAnalyzer.h"
#include "AnalyzerHelpers.h"
#include "Parser/Clone.h"
#include "Parser/Parser.h"
#include "Parser/Nodes.h"

namespace Fractal {

// True if `e` is an l-value the language allows on the LHS of an assignment
// or the receiver of a member access / address-of. We deliberately use
// dynamic_cast here (instead of an enum tag) because the visitor pattern
// already handles dispatch — these checks are just structural predicates.
static bool isLvalue(Expression* e) {
    return dynamic_cast<Identifier*>(e)
        || dynamic_cast<Call*>(e)
        || dynamic_cast<MemberAccess*>(e)
        || dynamic_cast<DereferenceExpression*>(e)
        || dynamic_cast<IndexExpression*>(e);
}

// What members can be read of, besides l-values: temporaries.
static bool hasMembers(Expression* e) {
    return isLvalue(e) || dynamic_cast<ObjectLiteral*>(e) || dynamic_cast<SliceExpression*>(e)
        || dynamic_cast<TryExpression*>(e) || dynamic_cast<EnumExtract*>(e)
        || dynamic_cast<BinaryOperation*>(e) || dynamic_cast<UnaryOperation*>(e); // a class's operator
}

static bool isAddressable(Expression* e) {
    return dynamic_cast<Identifier*>(e) || dynamic_cast<MemberAccess*>(e)
        || dynamic_cast<IndexExpression*>(e);
}

// "Side-effecting" expressions are ones whose value is allowed to be ignored
// when used as a statement — calls, member-accesses (might be properties),
// and assignments. Everything else triggers an "unused expression" warning.
static bool isSideEffecting(Expression* e) {
    return dynamic_cast<Call*>(e)
        || dynamic_cast<MemberAccess*>(e)
        || dynamic_cast<TryExpression*>(e)
        || (dynamic_cast<InterpolatedString*>(e) && static_cast<InterpolatedString*>(e)->printed)
        || dynamic_cast<Assignment*>(e);
}

// Best-effort source position of an expression, for error messages.
Position exprPosition(Expression* e) {
    if (!e) return {};
    if (auto* n = dynamic_cast<Identifier*>(e)) return n->idToken.position;
    if (auto* n = dynamic_cast<IntegerLiteral*>(e)) return n->position;
    if (auto* n = dynamic_cast<FloatLiteral*>(e)) return n->position;
    if (auto* n = dynamic_cast<StringLiteral*>(e)) return n->position;
    if (auto* n = dynamic_cast<CharacterLiteral*>(e)) return n->position;
    if (auto* n = dynamic_cast<NullPointer*>(e)) return n->position;
    if (auto* n = dynamic_cast<ArrayList*>(e)) return n->position;
    if (auto* n = dynamic_cast<ObjectLiteral*>(e)) return n->classToken.position;
    if (auto* n = dynamic_cast<CompoundValue*>(e)) return exprPosition(n->target);
    if (auto* n = dynamic_cast<EnumValue*>(e)) return n->position;
    if (auto* n = dynamic_cast<EnumExtract*>(e)) return n->position;
    if (auto* n = dynamic_cast<BinaryOperation*>(e)) return n->operatorToken.position;
    if (auto* n = dynamic_cast<UnaryOperation*>(e)) return n->operatorToken.position;
    if (auto* n = dynamic_cast<Call*>(e)) return n->funcToken.position;
    if (auto* n = dynamic_cast<Assignment*>(e)) return n->operatorToken.position;
    if (auto* n = dynamic_cast<MemberAccess*>(e)) return n->operatorToken.position;
    if (auto* n = dynamic_cast<IndexExpression*>(e)) return n->bracketToken.position;
    if (auto* n = dynamic_cast<DereferenceExpression*>(e)) return n->position;
    if (auto* n = dynamic_cast<AddressOfExpression*>(e)) return n->position;
    if (auto* n = dynamic_cast<SliceExpression*>(e)) return n->bracketToken.position;
    if (auto* n = dynamic_cast<LambdaExpression*>(e)) return n->token.position;
    if (auto* n = dynamic_cast<TryExpression*>(e)) return n->token.position;
    if (auto* n = dynamic_cast<InterpolatedString*>(e)) return n->position;
    if (auto* n = dynamic_cast<CastExpression*>(e))
        return n->isExplicit ? n->position : exprPosition(n->expr.get());
    return {};
}

// Folds the constant expressions allowed as global initializers: integer
// and bool literals, `&null`, unary and binary operators on constants (no
// division by zero), and analyzer-inserted casts.
// Folds a constant float expression (literals, integers converted to
// floats, unary minus, + - * /).
static bool evalFloat(Expression* e, double& out) {
    if (auto* n = dynamic_cast<FloatLiteral*>(e)) { out = n->value; return true; }
    if (auto* n = dynamic_cast<CastExpression*>(e)) {
        if (isFloatType(n->expr->expressionType)) {
            if (!evalFloat(n->expr.get(), out)) return false;
        } else {
            int64_t value = 0;
            if (!evalConstant(n->expr.get(), value)) return false;
            out = isUnsignedType(n->expr->expressionType) ? (double)(uint64_t)value : (double)value;
        }
        if (isFundamental(n->target, BasicType::F32)) out = (float)out;
        return true;
    }
    if (auto* n = dynamic_cast<UnaryOperation*>(e); n && n->operatorToken.type == MINUS) {
        if (!evalFloat(n->expression.get(), out)) return false;
        out = -out;
        return true;
    }
    if (auto* n = dynamic_cast<BinaryOperation*>(e)) {
        double a = 0, b = 0;
        if (!evalFloat(n->left.get(), a) || !evalFloat(n->right.get(), b)) return false;
        switch (n->operatorToken.type) {
        case PLUS: out = a + b; break;
        case MINUS: out = a - b; break;
        case STAR: out = a * b; break;
        case SLASH: out = a / b; break;
        default: return false;
        }
        if (isFundamental(n->expressionType, BasicType::F32)) out = (float)out;
        return true;
    }
    // evalConstant() would come straight back here for a float.
    if (e && e->expressionType && isFloatType(e->expressionType)) return false;
    int64_t value = 0;
    if (evalConstant(e, value)) { out = (double)value; return true; }
    return false;
}

// A float's bits as an integer constant (how floats are stored and moved).
static int64_t floatBits(double value, const TypePtr& type) {
    if (isFundamental(type, BasicType::F32)) return (int64_t)std::bit_cast<uint32_t>((float)value);
    return std::bit_cast<int64_t>(value);
}

bool evalConstant(Expression* e, int64_t& out) {
    // A float constant is folded as a number, then kept as its bits.
    if (e && e->expressionType && isFloatType(e->expressionType)) {
        double value = 0;
        if (!evalFloat(e, value)) return false;
        out = floatBits(value, e->expressionType);
        return true;
    }
    if (auto* n = dynamic_cast<IntegerLiteral*>(e)) { out = n->value; return true; }
    if (auto* n = dynamic_cast<CharacterLiteral*>(e)) {
        out = n->value.empty() ? 0 : (uint8_t)n->value[0];
        return true;
    }
    if (dynamic_cast<NullPointer*>(e)) { out = 0; return true; }
    if (auto* n = dynamic_cast<CastExpression*>(e)) {
        if (n->expr->expressionType && isFloatType(n->expr->expressionType)) { // toward zero
            double value = 0;
            if (!evalFloat(n->expr.get(), value)) return false;
            out = fitConstant(floatToInteger(value, n->target), n->target);
            return true;
        }
        if (!evalConstant(n->expr.get(), out)) return false;
        out = fitConstant(out, n->target);
        return true;
    }
    if (auto* n = dynamic_cast<UnaryOperation*>(e)) {
        if (!evalConstant(n->expression.get(), out)) return false;
        if (n->operatorToken.type == MINUS || n->operatorToken.type == TILDE) {
            out = n->operatorToken.type == TILDE ? ~out : (int64_t)(0 - (uint64_t)out);
            if (n->expressionType) out = fitConstant(out, n->expressionType);
            return true;
        }
        if (n->operatorToken.type == BANG) { out = out == 0; return true; }
        return false;
    }
    if (auto* n = dynamic_cast<BinaryOperation*>(e)) {
        int64_t a = 0, b = 0;
        if (n->leftScale != 1 || n->rightScale != 1 || n->resultDivisor != 1) return false; // pointers
        if (n->left->expressionType && isFloatType(n->left->expressionType)) { // a float comparison
            double x = 0, y = 0;
            if (!evalFloat(n->left.get(), x) || !evalFloat(n->right.get(), y)) return false;
            switch (n->operatorToken.type) {
            case LESS: out = x < y; return true;
            case LESS_EQUAL: out = x <= y; return true;
            case GREATER: out = x > y; return true;
            case GREATER_EQUAL: out = x >= y; return true;
            case EQUAL_EQUAL: out = x == y; return true;
            case BANG_EQUAL: out = x != y; return true;
            default: return false;
            }
        }
        if (!evalConstant(n->left.get(), a) || !evalConstant(n->right.get(), b)) return false;
        bool wide = typeSize(n->expressionType) == Size::QWord;
        int bits = wide ? 64 : 32;
        bool isUnsigned = isUnsignedType(n->left->expressionType);
        switch (n->operatorToken.type) {
        case PLUS: out = (int64_t)((uint64_t)a + (uint64_t)b); break;
        case MINUS: out = (int64_t)((uint64_t)a - (uint64_t)b); break;
        case STAR: out = (int64_t)((uint64_t)a * (uint64_t)b); break;
        // INT64_MIN / -1 doesn't fit (and stops the program at run time).
        case SLASH:
        case PERCENT: {
            if (b == 0 || (!isUnsigned && a == INT64_MIN && b == -1)) return false;
            bool divide = n->operatorToken.type == SLASH;
            if (isUnsigned) out = (int64_t)(divide ? (uint64_t)a / (uint64_t)b : (uint64_t)a % (uint64_t)b);
            else out = divide ? a / b : a % b;
            break;
        }
        case AMPERSAND: out = a & b; break;
        case PIPE: out = a | b; break;
        case CAP: out = a ^ b; break;
        case LESS_LESS: out = (int64_t)((uint64_t)a << (b & (bits - 1))); break;
        case GREATER_GREATER:
            out = isUnsigned ? (int64_t)((uint64_t)a >> (b & (bits - 1))) : a >> (b & (bits - 1));
            break;
        case LESS: out = isUnsigned ? (uint64_t)a < (uint64_t)b : a < b; break;
        case LESS_EQUAL: out = isUnsigned ? (uint64_t)a <= (uint64_t)b : a <= b; break;
        case GREATER: out = isUnsigned ? (uint64_t)a > (uint64_t)b : a > b; break;
        case GREATER_EQUAL: out = isUnsigned ? (uint64_t)a >= (uint64_t)b : a >= b; break;
        case EQUAL_EQUAL: out = a == b; break;
        case BANG_EQUAL: out = a != b; break;
        case AND: out = a && b; break;
        case OR: out = a || b; break;
        default: return false;
        }
        if (n->expressionType) out = fitConstant(out, n->expressionType);
        else if (!wide) out = (int32_t)out;
        return true;
    }
    return false;
}

// Folds a global's initializer for an object (or array of objects) of
// `type` at byte `base` into the scalars it sets: listed fields take their
// values, the others their initial values. False if anything isn't constant.
static bool evalConstantPieces(Expression* e, const TypePtr& type, int64_t base,
                               std::vector<ConstantPiece>& out) {
    if (auto* list = dynamic_cast<ArrayList*>(e)) {
        auto array = std::static_pointer_cast<const ArrayType>(type);
        int64_t elementBytes = typeByteSize(array->arrayType);
        for (size_t k = 0; k < list->elements.size(); k++)
            if (!evalConstantPieces(list->elements[k].expression.get(), array->arrayType,
                                    base + (int64_t)k * elementBytes, out))
                return false;
        return true;
    }
    if (auto* object = dynamic_cast<ObjectLiteral*>(e)) {
        const StructLayout* layout = structLayout(type);
        if (!layout) return false;
        for (const auto& field : layout->fields) {
            auto given = std::find_if(object->fields.begin(), object->fields.end(),
                                      [&](const auto& f) { return f.name.value == field.name; });
            if (given != object->fields.end()) {
                if (!evalConstantPieces(given->value.get(), field.type, base + field.offset, out))
                    return false;
            } else if (!field.initialSymbol.empty()) { // the vtable pointer
                out.push_back({base + field.offset, Size::QWord, 0, field.initialSymbol});
            } else if (!field.initial.empty()) {
                Size size = typeSize(leafElementType(field.type));
                for (size_t k = 0; k < field.initial.size(); k++)
                    out.push_back({base + field.offset + (int64_t)k * (int64_t)size, size, field.initial[k]});
            } else {
                forEachInitialValue(field.type, base + field.offset,
                                    [&](int64_t at, Size size, int64_t value, const std::string& symbol) {
                                        out.push_back({at, size, value, symbol});
                                    });
            }
        }
        return true;
    }
    if (auto* value = dynamic_cast<EnumValue*>(e)) {
        out.push_back({base, Size::DWord, value->info->values[value->variant].second});
        if (value->payload)
            return evalConstantPieces(value->payload.get(), value->info->payloads[value->variant],
                                      base + value->info->payloadOffset, out);
        return true;
    }
    if (isAggregateType(type)) return false; // e.g. another object: not a constant
    int64_t value = 0;
    if (!evalConstant(e, value)) return false;
    out.push_back({base, typeSize(type), value});
    return true;
}

// True if `type` holds floating-point data anywhere (C passes those
// differently; Fractal's floats aren't usable yet anyway).
static bool containsFloat(const TypePtr& type) {
    if (isFundamental(type, BasicType::F32) || isFundamental(type, BasicType::F64)) return true;
    if (isArrayType(type)) return containsFloat(std::static_pointer_cast<const ArrayType>(type)->arrayType);
    if (const StructLayout* layout = structLayout(type))
        for (const auto& field : layout->fields)
            if (containsFloat(field.type)) return true;
    return false;
}

// True if `s` contains a `break` that exits the enclosing loop (breaks in
// nested loops belong to those loops and are ignored).
static bool containsBreak(Statement* s) {
    if (!s) return false;
    if (dynamic_cast<BreakStatement*>(s)) return true;
    if (auto* c = dynamic_cast<CompoundStatement*>(s)) {
        for (auto& st : c->statements)
            if (containsBreak(st.get())) return true;
        return false;
    }
    if (auto* i = dynamic_cast<IfStatement*>(s))
        return containsBreak(i->ifBody.get()) || containsBreak(i->elseBody.get());
    if (auto* m = dynamic_cast<MatchStatement*>(s)) {
        for (auto& arm : m->arms)
            if (containsBreak(arm.body.get())) return true;
        return false;
    }
    return false;
}

// True if every control-flow path through `s` ends in a `return`.
bool alwaysReturns(Statement* s) {
    if (!s) return false;
    if (dynamic_cast<ReturnStatement*>(s)) return true;
    if (auto* c = dynamic_cast<CompoundStatement*>(s)) {
        for (auto& st : c->statements)
            if (alwaysReturns(st.get())) return true;
        return false;
    }
    if (auto* i = dynamic_cast<IfStatement*>(s))
        return i->elseBody && alwaysReturns(i->ifBody.get()) && alwaysReturns(i->elseBody.get());
    // A match returns when every value has an arm and every arm returns.
    if (auto* m = dynamic_cast<MatchStatement*>(s)) {
        if (!m->exhaustive) return false;
        for (auto& arm : m->arms)
            if (!alwaysReturns(arm.body.get())) return false;
        return true;
    }
    // `loop` never falls through unless something breaks out of it.
    if (auto* l = dynamic_cast<LoopStatement*>(s)) return !containsBreak(l->loopBody.get());
    return false;
}

// Size in bytes of the value a pointer of type `pointerType` points at.
static int64_t pointeeSize(const TypePtr& pointerType) {
    return typeByteSize(std::static_pointer_cast<const PointerType>(pointerType)->pointingType);
}

// Flattens a fully-converted array literal of integer constants into `out`
// in memory order. Used for global array initializers.
static bool evalConstantArray(Expression* e, std::vector<int64_t>& out) {
    if (auto* list = dynamic_cast<ArrayList*>(e)) {
        for (auto& element : list->elements)
            if (!evalConstantArray(element.expression.get(), out)) return false;
        return true;
    }
    int64_t value = 0;
    if (!evalConstant(e, value)) return false;
    out.push_back(value);
    return true;
}


// -- Symbol lookup -----------------------------------------------------------

const SymbolEntry* SemanticAnalyzer::lookup(const std::string& name) {
    for (int32_t i = (int32_t)m_localStack.size() - 1; i >= 0; i--) {
        auto it = m_localStack[i].find(name);
        if (it != m_localStack[i].end()) return &it->second;
    }
    if (captureLocal(name)) return &m_localStack[0][name];
    auto it = m_globalTable.find(name);
    return it != m_globalTable.end() ? &it->second : nullptr;
}

// Checks that every class name in `type` exists and replaces the parser's
// name-only class types with ones that point at the class's layout.
bool SemanticAnalyzer::validateType(TypePtr& type, const Position& pos) {
    if (!type) return true;
    switch (type->typeInfo()) {
    case TypeInfo::UserDefined: {
        auto user = std::static_pointer_cast<const UserDefinedType>(type);
        if (user->layout) return true;
        const Position& written = user->position.sourceFilePath.empty() ? pos : user->position;
        if (!canUseInternal(user->name, written)) return false;
        // `List<i64>`: the instance of a generic class or enum.
        if (auto g = m_genericTypes.find(user->name); g != m_genericTypes.end()) {
            if (user->typeArgs.empty()) {
                m_errorHandler->reportError({"'" + user->name + "' is generic: write " + user->name + "<"
                                                 + parameterList(*g->second) + ">",
                                             written});
                return false;
            }
            Definition* instance = instantiate(*g->second, user->typeArgs, written);
            if (!instance) return false;
            type = std::make_shared<UserDefinedType>(instance->getName(), nullptr, user->position);
            return validateType(type, pos);
        }
        if (!user->typeArgs.empty()) {
            const bool known = m_userDefinedTypes.count(user->name) || m_enums.count(user->name);
            m_errorHandler->reportError({known ? "'" + user->name + "' is not generic: it takes no type arguments"
                                               : "Unknown type '" + user->name + "'",
                                         written});
            return false;
        }
        auto cls = m_userDefinedTypes.find(user->name);
        if (cls == m_userDefinedTypes.end()) {
            if (auto e = m_enums.find(user->name); e != m_enums.end()) {
                if (e->second->info.hasPayloads)
                    type = std::make_shared<UserDefinedType>(user->name, &e->second->layout, user->position);
                else
                    type = std::make_shared<EnumType>(user->name, &e->second->info);
                if (SymbolIndex* symbols = index())
                    symbols->refer(user->position, symbols->find("e:" + user->name));
                return true;
            }
            m_errorHandler->reportError({"Unknown type '" + user->name + "'", written});
            return false;
        }
        type = std::make_shared<UserDefinedType>(user->name, &cls->second->layout, user->position);
        // The class name in a type annotation refers to the class (--symbols).
        if (SymbolIndex* symbols = index())
            symbols->refer(user->position, symbols->find("c:" + user->name));
        return true;
    }
    case TypeInfo::Pointer: {
        TypePtr inner = std::static_pointer_cast<const PointerType>(type)->pointingType;
        TypePtr resolved = inner;
        if (!validateType(resolved, pos)) return false;
        if (resolved != inner) type = std::make_shared<PointerType>(resolved);
        return true;
    }
    case TypeInfo::Array: {
        // Only the outermost array may leave its size open ([T] parameters).
        auto array = std::static_pointer_cast<const ArrayType>(type);
        TypePtr element = array->arrayType;
        if (isArrayType(element) && std::static_pointer_cast<const ArrayType>(element)->size == 0) {
            m_errorHandler->reportError({"Inner arrays need a size: '" + type->typeName()
                                             + "' must be written like [[T, N]]",
                                         pos});
            return false;
        }
        size_t size = array->size;
        if (!array->sizeName.empty()) { // [T, LIMIT]
            int64_t value = 0;
            const SymbolEntry* local = lookup(array->sizeName);
            bool known = local && local->constant && (bool)isNumType(local->type);
            if (known) value = *local->constant;
            else known = constantNamed(array->sizeName, value);
            if (!known || value <= 0) {
                m_errorHandler->reportError({known ? "The array size '" + array->sizeName + "' is " + std::to_string(value)
                                                         + "; it must be positive"
                                                   : "The array size '" + array->sizeName
                                                         + "' is not the name of an integer constant",
                                             pos});
                return false;
            }
            size = (size_t)value;
        }
        TypePtr resolved = element;
        if (!validateType(resolved, pos)) return false;
        if (resolved != element || size != array->size) type = std::make_shared<ArrayType>(resolved, size);
        return true;
    }
    case TypeInfo::Function: {
        auto function = std::static_pointer_cast<const FunctionType>(type);
        TypePtr returnType = function->returnType;
        std::vector<TypePtr> parameters = function->parameterTypes;
        if (!validateType(returnType, pos)) return false;
        for (TypePtr& parameter : parameters)
            if (!validateType(parameter, pos)) return false;
        if (isArrayType(returnType)) {
            m_errorHandler->reportError({"Functions cannot return arrays; return a pointer instead", pos});
            return false;
        }
        type = std::make_shared<FunctionType>(returnType, parameters, function->variadic);
        return true;
    }
    default:
        return true;
    }
}

// A "'x' was first defined here" note, if `table` knows where `name` was defined.
std::vector<Note> SemanticAnalyzer::firstDefinedHere(const std::string& name, const SymbolTable& table) const {
    auto it = table.find(name);
    if (it == table.end() || it->second.position.sourceFilePath.empty()) return {};
    if (m_libraryFiles.count(it->second.position.sourceFilePath))
        return {{"'" + name + "' is part of the standard library, defined here (choose another name)",
                 it->second.position}};
    return {{"'" + name + "' was first defined here", it->second.position}};
}

// Runs before declareFunctions() and before globals are declared, so it only
// sees other classes; functions and globals check against classes themselves
// (see classNameClash()).
// -- Symbols for editors (--symbols) ------------------------------------------

int32_t SemanticAnalyzer::record(const std::string& key, SymbolDefinition definition) {
    if (!definition.name.empty() && definition.name[0] == '$') return -1; // the compiler's own
    SymbolIndex* symbols = index();
    return symbols ? symbols->define(key, std::move(definition)) : -1;
}

void SemanticAnalyzer::referTo(const Position& at, int32_t id) {
    if (SymbolIndex* symbols = index()) symbols->refer(at, id);
}

void SemanticAnalyzer::typeAt(const Position& at, const TypePtr& type) {
    if (SymbolIndex* symbols = index(); symbols && type) symbols->typeAt(at, type->typeName());
}

void SemanticAnalyzer::recordLayouts() {
    SymbolIndex* symbols = index();
    if (!symbols) return;
    for (const auto& [name, cls] : m_userDefinedTypes) {
        SymbolDefinition* d = symbols->get(symbols->find("c:" + name));
        if (!d || cls->layout.state != StructLayout::State::Done) continue;
        d->hasLayout = true;
        d->size = cls->layout.size;
        d->alignment = cls->layout.alignment;
        d->inherits = cls->layout.parent ? cls->layout.parent->name : "";
        d->fields.clear();
        for (const StructField& f : cls->layout.fields)
            d->fields.push_back({f.name, f.type->typeName(), f.offset, typeByteSize(f.type)});
    }
    // Enums: a plain one is an i32; one whose variants carry values is a
    // 4-byte tag and room for the largest value. Variants name what they carry.
    for (const auto& [name, definition] : m_enums) {
        const EnumInfo& info = definition->info;
        SymbolDefinition* d = symbols->get(symbols->find("e:" + name));
        if (!d) continue;
        if (!info.hasPayloads) {
            d->hasLayout = true;
            d->size = d->alignment = 4;
            d->fields.clear();
        } else if (definition->layout.state == StructLayout::State::Done) {
            d->hasLayout = true;
            d->size = definition->layout.size;
            d->alignment = definition->layout.alignment;
            d->fields.clear();
            d->fields.push_back({"tag", "i32", 0, 4});
            int64_t largest = 0;
            for (const auto& payload : info.payloads)
                if (payload) largest = std::max(largest, typeByteSize(payload));
            if (largest) d->fields.push_back({"value", "(largest variant)", info.payloadOffset, largest});
        }
        for (size_t i = 0; i < info.values.size(); i++) {
            const auto& [valueName, value] = info.values[i];
            SymbolDefinition* v = symbols->get(symbols->find("e:" + name + "." + valueName));
            if (!v) continue;
            const auto& payload = i < info.payloads.size() ? info.payloads[i] : nullptr;
            v->signature = valueName + (payload ? "(" + payload->typeName() + ")" : "") + " = " + std::to_string(value);
        }
    }
}

// "name(a: i32, b: (P)): i64" (a method's hidden `this` left out).
static std::string signatureOf(const std::string& name, const ParameterList& parameters,
                               const TypePtr& returnType) {
    std::string out = name + "(";
    bool first = true;
    for (const auto& p : parameters) {
        if (p->nameToken.value == "this") continue;
        if (!first) out += ", ";
        first = false;
        out += p->nameToken.value + ": " + (p->type ? p->type->typeName() : "?");
        if (p->defaultValue) out += " = " + p->defaultText;
        if (p->contract) out += " where " + p->contractText;
    }
    out += ")";
    if (returnType && !isFundamental(returnType, BasicType::Null)) out += ": " + returnType->typeName();
    return out;
}

void SemanticAnalyzer::declareTypes(Definition* d) {
    if (auto* g = dynamic_cast<GenericDefinition*>(d)) {
        if (g->kind == GenericDefinition::Kind::Function) {
            if (m_genericFunctions.count(g->nameToken.value)) {
                m_errorHandler->reportError({"Function '" + g->nameToken.value + "' is already defined",
                                             g->nameToken.position});
                m_ok = false;
                return;
            }
            m_genericFunctions[g->nameToken.value] = g;
            return;
        }
        if (typeNameTaken(g->nameToken, g->kind == GenericDefinition::Kind::Class ? "Class" : "Enum")) return;
        m_genericTypes[g->nameToken.value] = g;
        return;
    }
    if (auto* e = dynamic_cast<EnumDefinition*>(d)) {
        declareEnum(*e);
        return;
    }
    if (auto* c = dynamic_cast<ClassDefinition*>(d)) {
        if (typeNameTaken(c->nameToken, "Class")) return;
        auto previous = m_userDefinedTypes.find(c->className);
        if (previous != m_userDefinedTypes.end()) {
            std::vector<Note> notes;
            const Position& first = previous->second->nameToken.position;
            if (!first.sourceFilePath.empty())
                notes.push_back({"'" + c->className + "' was first defined here", first});
            m_errorHandler->reportError({"Class '" + c->className + "' is already defined",
                                         c->nameToken.position, notes});
            m_ok = false;
            return;
        }
        c->layout = StructLayout{};
        c->layout.name = c->className;
        m_userDefinedTypes[c->className] = c;
        SymbolDefinition symbol{"class", c->className};
        symbol.position = c->nameToken.position;
        record("c:" + c->className, symbol);

        // A method becomes the function "Class.method" (a name no source
        // function can have) with a hidden first parameter `this: (Class)`.
        for (auto& [definition, access] : c->definitions) {
            auto* method = dynamic_cast<FunctionDefinition*>(definition.get());
            if (auto* generic = dynamic_cast<GenericDefinition*>(definition.get())) generic->owner = c->className;
            if (method && method->methodOf.empty()) makeMethod(*method, c->className, method->nameToken.value);
        }
    } else if (auto* dec = dynamic_cast<DecoratedDefinition*>(d)) {
        declareTypes(dec->definition.get());
    }
}

void SemanticAnalyzer::makeMethod(FunctionDefinition& method, const std::string& className, const std::string& name) {
    method.methodOf = className;
    method.methodName = name;
    method.nameToken.value = className + "." + name;
    Token thisToken = method.nameToken;
    thisToken.value = "this";
    method.parameterList.insert(
        method.parameterList.begin(),
        std::make_unique<Parameter>(thisToken,
                                    std::make_shared<PointerType>(std::make_shared<UserDefinedType>(className)),
                                    nullptr));
}

static ClassDefinition* asClass(Definition* d) {
    if (auto* dec = dynamic_cast<DecoratedDefinition*>(d)) return asClass(dec->definition.get());
    return dynamic_cast<ClassDefinition*>(d);
}

// Lays out a class's fields in order, each aligned to its own alignment
// (C's rules), and rounds the size up to the strictest one. A field that is
// itself a class object (or an array of them) needs that class laid out
// first; reaching a class that is still being laid out means it contains
// itself, which only a pointer can do.
void SemanticAnalyzer::computeLayout(ClassDefinition& cls) {
    StructLayout& layout = cls.layout;
    if (layout.state != StructLayout::State::Pending) return;
    layout.state = StructLayout::State::InProgress;

    int64_t offset = 0;
    int64_t alignment = 1;
    if (cls.parentType) inheritLayout(cls, offset, alignment);

    // The first class in a chain with a virtual method holds the vtable
    // pointer: a hidden field at the start of its own fields (after its
    // parent's), so every class below it finds it at the same offset.
    if (layout.vtableOffset < 0) {
        bool hasVirtual = false;
        for (auto& [definition, access] : cls.definitions)
            if (auto* method = dynamic_cast<FunctionDefinition*>(definition.get()))
                hasVirtual |= method->isVirtual && !isSpecialMethod(method->methodName);
        if (hasVirtual) {
            offset = (offset + 7) / 8 * 8;
            layout.vtableOffset = offset;
            layout.fields.push_back({"$vtable", std::make_shared<PointerType>(fundamental(BasicType::Null)),
                                     offset, true, {}, cls.className, {}});
            offset += 8;
            alignment = std::max<int64_t>(alignment, 8);
        }
    }

    // A field with the name of an inherited member, or a method with the
    // name of an inherited field: members can't be redefined.
    auto inheritedClash = [&](const std::string& name, const Position& pos, const std::string& hint) {
        std::string owner;
        if (const StructField* f = layout.find(name)) owner = f->owner;
        else if (const StructMethod* m = layout.findMethod(name)) owner = m->owner;
        else if (const StructMethod* g = layout.findGenericMethod(name)) owner = g->owner;
        else return false;
        std::vector<Note> notes;
        Position where = memberPosition(owner, name);
        if (!where.sourceFilePath.empty()) notes.push_back({"'" + name + "' is defined here", where});
        m_errorHandler->reportError({"'" + name + "' is already a member of class '" + owner + "', which '"
                                         + cls.className + "' inherits from; " + hint,
                                     pos, notes});
        m_ok = false;
        return true;
    };

    std::string ownDestroy;
    std::vector<std::pair<std::string, Position>> seen;
    for (auto& [definition, access] : cls.definitions) {
        auto* generic = dynamic_cast<GenericDefinition*>(definition.get());
        auto* method = dynamic_cast<FunctionDefinition*>(definition.get());
        if (method || generic) {
            const std::string name = method ? method->methodName : generic->nameToken.value;
            const Position at = method ? method->nameToken.position : generic->nameToken.position;
            auto first = std::find_if(seen.begin(), seen.end(),
                                      [&](const auto& s) { return s.first == name; });
            if (first != seen.end()) {
                m_errorHandler->reportError(
                    {"'" + name + "' is already defined in class '" + cls.className + "'",
                     at, {{"'" + name + "' was first defined here", first->second}}});
                m_ok = false;
                continue;
            }
            seen.emplace_back(name, at);
            if (generic) { // its instances are added as calls need them
                if (inheritedClash(name, at, "members can't be redefined")) continue;
                layout.genericMethods.push_back({name, "", access == ClassDecoration::Private, cls.className});
                m_genericMethods[cls.className + "." + name] = generic;
            } else {
                if (!addMethod(cls, *method, access == ClassDecoration::Private, inheritedClash)) continue;
                if (name == "destroy") ownDestroy = method->nameToken.value;
            }
            SymbolDefinition symbol{"method", name};
            symbol.container = cls.className;
            symbol.isPrivate = access == ClassDecoration::Private;
            symbol.position = at;
            if (SymbolIndex* symbols = index(); symbols && method && !method->overrides.empty())
                symbol.overrides = symbols->find("g:" + method->overrides);
            record("g:" + (method ? method->nameToken.value : cls.className + "." + name), symbol);
            continue;
        }
        auto* field = dynamic_cast<VariableDefinition*>(definition.get());
        if (!field) continue;
        const std::string name = field->nameToken.value;
        const Position& pos = field->nameToken.position;

        auto first = std::find_if(seen.begin(), seen.end(),
                                  [&](const auto& s) { return s.first == name; });
        if (first != seen.end()) {
            m_errorHandler->reportError({"Field '" + name + "' is already defined in class '"
                                             + cls.className + "'",
                                         pos, {{"'" + name + "' was first defined here", first->second}}});
            m_ok = false;
            continue;
        }
        if (inheritedClash(name, pos, "members can't be redefined")) continue;
        seen.emplace_back(name, pos);

        if (!validateType(field->variableType, pos)) { m_ok = false; continue; }
        TypePtr type = field->variableType;
        if (isFundamental(type, BasicType::Null) || isFundamental(type, BasicType::None)) {
            m_errorHandler->reportError({"Field '" + name + "' cannot have type '"
                                             + type->typeName() + "'", pos});
            m_ok = false;
            continue;
        }
        if (isArrayType(type) && std::static_pointer_cast<const ArrayType>(type)->size == 0) {
            m_errorHandler->reportError({"Array field '" + name + "' needs a size, like [T, N]", pos});
            m_ok = false;
            continue;
        }
        if (const StructLayout* inner = structLayout(leafElementType(type))) {
            if (inner->state == StructLayout::State::InProgress) {
                m_errorHandler->reportError(
                    {"Class '" + cls.className + "' cannot contain itself through field '" + name
                         + "'; use a pointer '(" + inner->name + ")' instead",
                     pos});
                m_ok = false;
                continue;
            }
            ensureLayout(inner->name);
            if (destroyedByValue(type, "Field '" + name + "' of class '" + cls.className + "'", pos)) continue;
        }

        int64_t fieldAlignment = typeAlignment(type);
        offset = (offset + fieldAlignment - 1) / fieldAlignment * fieldAlignment;
        layout.fields.push_back({name, type, offset, access == ClassDecoration::Private, {}, cls.className});
        SymbolDefinition symbol{"field", name, type->typeName()};
        symbol.container = cls.className;
        symbol.isPrivate = access == ClassDecoration::Private;
        symbol.position = pos;
        record("f:" + cls.className + "." + name, symbol);
        offset += typeByteSize(type);
        alignment = std::max(alignment, fieldAlignment);
    }

    layout.size = (offset + alignment - 1) / alignment * alignment;
    layout.alignment = alignment;

    // Objects of this class point at its own vtable.
    if (layout.vtableOffset >= 0) {
        layout.vtableSymbol = cls.className + ".$vtable";
        for (auto& field : layout.fields)
            if (field.name == "$vtable") field.initialSymbol = layout.vtableSymbol;
        for (const auto& function : layout.vtable) useMethod(function); // generic instances' methods
    }
    // Its own destroy() first, then its ancestors'.
    if (!ownDestroy.empty()) layout.destroyChain.push_back(ownDestroy);
    if (layout.parent)
        layout.destroyChain.insert(layout.destroyChain.end(), layout.parent->destroyChain.begin(),
                                   layout.parent->destroyChain.end());
    layout.state = StructLayout::State::Done;
}

bool SemanticAnalyzer::isSpecialMethod(const std::string& name) {
    return name == "init" || name == "destroy";
}

// Adds `method` (declared by `cls`) to its layout: a new method (a new
// vtable slot if virtual), an override of an inherited virtual method (it
// takes over its slot), or a class's own init() / destroy() in place of the
// inherited ones. False (after reporting) if it can't be added.
bool SemanticAnalyzer::addMethod(ClassDefinition& cls, FunctionDefinition& method, bool isPrivate,
                                 const InheritedClash& inheritedClash) {
    StructLayout& layout = cls.layout;
    const std::string& name = method.methodName;
    const std::string& symbol = method.nameToken.value;
    const Position& pos = method.nameToken.position;
    if (isSpecialMethod(name) && (method.isVirtual || method.isOverride)) {
        m_errorHandler->reportError({name + "() can't be '" + (method.isVirtual ? "virtual" : "override")
                                         + "'; a parent's " + name + "() runs by itself"
                                         + (name == "init" ? " (or through super.init(...))" : ""),
                                     pos});
        m_ok = false;
        method.isVirtual = method.isOverride = false;
    }

    StructMethod* inherited = nullptr;
    for (auto& m : layout.methods)
        if (m.name == name) inherited = &m;
    if (layout.find(name)) // an inherited field
        return !inheritedClash(name, pos, "members can't be redefined");

    if (inherited && isSpecialMethod(name)) {
        // The child's own init() / destroy() (the parent's still run: see
        // destroyChain and the init's super.init call).
        *inherited = {name, symbol, isPrivate, cls.className, -1};
        return true;
    }
    if (inherited && method.isOverride) {
        std::vector<Note> notes;
        Position where = memberPosition(inherited->owner, name);
        if (!where.sourceFilePath.empty()) notes.push_back({"'" + inherited->symbol + "' is defined here", where});
        if (inherited->slot < 0) {
            m_errorHandler->reportError({"'" + inherited->symbol + "' isn't virtual, so '" + cls.className
                                             + "' can't override it (mark it 'virtual' in '" + inherited->owner + "')",
                                         pos, notes});
            m_ok = false;
            return false;
        }
        if (inherited->isPrivate != isPrivate) {
            m_errorHandler->reportError({"'" + name + "' must be " + (inherited->isPrivate ? "private" : "public")
                                             + ", like '" + inherited->symbol + "', which it overrides",
                                         pos, notes});
            m_ok = false;
            return false;
        }
        method.overrides = inherited->symbol;
        inherited->symbol = symbol;
        inherited->owner = cls.className;
        layout.vtable[(size_t)inherited->slot] = symbol;
        return true;
    }
    if (inherited)
        return !inheritedClash(name, pos, inherited->slot >= 0
                                              ? "mark it 'override' to replace it"
                                              : "members can't be redefined (only virtual methods can be overridden)");
    if (method.isOverride) {
        m_errorHandler->reportError({"'" + name + "' is marked 'override', but '" + cls.className
                                         + "' inherits no method '" + name + "'",
                                     pos});
        m_ok = false;
        method.isOverride = false; // still added, as an ordinary method
    }

    StructMethod added{name, symbol, isPrivate, cls.className, -1};
    if (method.isVirtual) {
        added.slot = (int)layout.vtable.size();
        layout.vtable.push_back(symbol);
    }
    layout.methods.push_back(added);
    return true;
}

// An override must take the same parameters and return the same type as
// the method it replaces (a caller through the parent can't know which one
// runs). Checked once every method's signature is declared.
void SemanticAnalyzer::checkOverrides(ClassDefinition& cls) {
    for (auto& [definition, access] : cls.definitions) {
        auto* method = dynamic_cast<FunctionDefinition*>(definition.get());
        if (!method || method->overrides.empty()) continue;
        auto own = m_globalTable.find(method->nameToken.value);
        auto base = m_globalTable.find(method->overrides);
        if (own == m_globalTable.end() || base == m_globalTable.end()) continue; // reported
        auto ownType = std::static_pointer_cast<const FunctionType>(own->second.type);
        auto baseType = std::static_pointer_cast<const FunctionType>(base->second.type);
        bool same = ownType->parameterTypes.size() == baseType->parameterTypes.size()
                 && sameType(ownType->returnType, baseType->returnType);
        for (size_t i = 1; same && i < ownType->parameterTypes.size(); i++) // [0] is `this`
            same = sameType(ownType->parameterTypes[i], baseType->parameterTypes[i]);
        if (same) continue;
        std::vector<Note> notes;
        size_t dot = method->overrides.rfind('.');
        Position where = dot == std::string::npos ? Position{}
            : memberPosition(method->overrides.substr(0, dot), method->overrides.substr(dot + 1));
        if (!where.sourceFilePath.empty()) notes.push_back({"'" + method->overrides + "' is defined here", where});
        m_errorHandler->reportError({"'" + method->methodName + "' must take the same parameters and return the same type as '"
                                         + method->overrides + "', which it overrides",
                                     method->nameToken.position, notes});
        m_ok = false;
    }
}

// `class Child inherits Parent`: the child's layout starts as a copy of the
// parent's, so the parent's fields keep their offsets and a pointer to a
// child is a valid pointer to its parent. The parent's methods are the
// child's too (they keep the parent's symbol: `Parent.method`). `offset` and
// `alignment` continue from the parent's whole size, padding included, so
// writing through a `(Parent)` never touches the child's own fields.
void SemanticAnalyzer::inheritLayout(ClassDefinition& cls, int64_t& offset, int64_t& alignment) {
    TypePtr parentType = cls.parentType;
    Position at = cls.nameToken.position;
    if (isStructType(parentType)) {
        const auto& user = std::static_pointer_cast<const UserDefinedType>(parentType);
        if (!user->position.sourceFilePath.empty()) at = user->position;
        if (user->name == cls.className && user->typeArgs.empty()) {
            m_errorHandler->reportError({"Class '" + cls.className + "' cannot inherit from itself", at});
            m_ok = false;
            return;
        }
    }
    if (!validateType(parentType, at)) { m_ok = false; return; }
    const StructLayout* parent = structLayout(parentType);
    if (!parent || parent->enumInfo) {
        m_errorHandler->reportError({"'" + parentType->typeName() + "' is not a class; '" + cls.className
                                         + "' can only inherit from a class",
                                     at});
        m_ok = false;
        return;
    }
    if (parent == &cls.layout || parent->state == StructLayout::State::InProgress) {
        m_errorHandler->reportError({"Class '" + cls.className + "' inherits from itself through '"
                                         + parent->name + "'",
                                     at});
        m_ok = false;
        return;
    }
    ensureLayout(parent->name);
    cls.parentType = parentType;

    // init() and destroy() come along too: a child without its own init()
    // is made with its parent's, and its parent's destroy() runs after its
    // own (destroyChain).
    StructLayout& layout = cls.layout;
    layout.parent = parent;
    layout.fields = parent->fields;
    layout.methods = parent->methods;
    layout.genericMethods = parent->genericMethods;
    layout.vtableOffset = parent->vtableOffset;
    layout.vtable = parent->vtable;
    offset = parent->size;
    alignment = parent->alignment;
}

// Where member `name` of class `owner` is declared, or an empty position.
Position SemanticAnalyzer::memberPosition(const std::string& owner, const std::string& name) const {
    auto cls = m_userDefinedTypes.find(owner);
    if (cls == m_userDefinedTypes.end()) return {};
    for (const auto& [definition, access] : cls->second->definitions) {
        if (auto* method = dynamic_cast<FunctionDefinition*>(definition.get())) {
            if (method->methodName == name) return method->nameToken.position;
        } else if (auto* generic = dynamic_cast<GenericDefinition*>(definition.get())) {
            if (generic->nameToken.value == name) return generic->nameToken.position;
        } else if (auto* field = dynamic_cast<VariableDefinition*>(definition.get())) {
            if (field->nameToken.value == name) return field->nameToken.position;
        }
    }
    return {};
}

bool SemanticAnalyzer::canUseInternal(const std::string& name, const Position& at) {
    auto it = m_internal.find(name);
    if (it == m_internal.end() || at.sourceFilePath.empty()
        || it->second.sourceFilePath == at.sourceFilePath)
        return true;
    m_errorHandler->reportError({"'" + name + "' is internal to '" + it->second.sourceFilePath.filename().string()
                                     + "', so only that file can use it",
                                 at, {{"'" + name + "' is marked @internal here", it->second}}});
    m_ok = false;
    return false;
}

bool SemanticAnalyzer::canUsePrivate(const std::string& owner) const {
    return m_currentClass && m_currentClass->name == owner;
}

// Reports `what` 'name' sharing its name with a class. Types and values
// share one namespace, so `fn Point` next to `class Point` is ambiguous.
bool SemanticAnalyzer::classNameClash(const std::string& what, const Token& nameToken) {
    if (auto e = m_enums.find(nameToken.value); e != m_enums.end()) {
        std::vector<Note> notes;
        const Position& where = e->second->nameToken.position;
        if (!where.sourceFilePath.empty())
            notes.push_back({"Enum '" + nameToken.value + "' is defined here", where});
        m_errorHandler->reportError({what + " '" + nameToken.value + "' has the same name as an enum",
                                     nameToken.position, notes});
        m_ok = false;
        return true;
    }
    auto cls = m_userDefinedTypes.find(nameToken.value);
    if (cls == m_userDefinedTypes.end()) return false;
    std::vector<Note> notes;
    const Position& where = cls->second->nameToken.position;
    if (!where.sourceFilePath.empty())
        notes.push_back({"Class '" + nameToken.value + "' is defined here", where});
    m_errorHandler->reportError({what + " '" + nameToken.value + "' has the same name as a class",
                                 nameToken.position, notes});
    m_ok = false;
    return true;
}

void SemanticAnalyzer::declareFunctions(Definition* d) {
    if (auto* dec = dynamic_cast<DecoratedDefinition*>(d)) {
        m_declaringExternal = dec->decorator == Decorator::External;
        declareFunctions(dec->definition.get());
        m_declaringExternal = false;
        return;
    }
    // Methods are declared like functions under their "Class.method" name.
    // A duplicate was already reported by computeLayout(): only the first
    // one with a name is declared.
    if (auto* cls = dynamic_cast<ClassDefinition*>(d)) {
        std::set<std::string> declared;
        for (auto& [definition, access] : cls->definitions) {
            auto* method = dynamic_cast<FunctionDefinition*>(definition.get());
            if (method && declared.insert(method->methodName).second)
                declareFunctions(method);
        }
        return;
    }
    auto* f = dynamic_cast<FunctionDefinition*>(d);
    if (!f) return;

    if (findNameGlobal(f->nameToken)) {
        m_errorHandler->reportError(
            {"Function '" + f->nameToken.value + "' is already defined", f->nameToken.position,
             firstDefinedHere(f->nameToken.value, m_globalTable)});
        m_ok = false;
        return;
    }
    if (classNameClash("Function", f->nameToken)) return;
    if (auto g = m_genericFunctions.find(f->nameToken.value); g != m_genericFunctions.end()) {
        m_errorHandler->reportError({"Function '" + f->nameToken.value + "' is already defined",
                                     f->nameToken.position,
                                     {{"'" + f->nameToken.value + "' was first defined here (generic)",
                                       g->second->nameToken.position}}});
        m_ok = false;
        return;
    }

    if (!validateType(f->returnType, f->nameToken.position)) { m_ok = false; return; }
    // Constructors and destructors: `init(...)` and `destroy()` return nothing.
    if (!f->methodOf.empty() && (f->methodName == "init" || f->methodName == "destroy")) {
        std::string problem;
        if (!isFundamental(f->returnType, BasicType::Null))
            problem = f->methodName + "() can't return a value";
        else if (f->methodName == "destroy" && f->parameterList.size() > 1)
            problem = "destroy() takes no parameters";
        if (!problem.empty()) {
            m_errorHandler->reportError({problem + " (in class '" + f->methodOf + "')", f->nameToken.position});
            m_ok = false;
            return;
        }
    }
    if (isArrayType(f->returnType)) {
        m_errorHandler->reportError({"Functions cannot return arrays; return a pointer instead",
                                     f->nameToken.position});
        m_ok = false;
        return;
    }
    // C functions take and return objects with the platform's C rules (see
    // IRBuilder::externalCall), which only cover integer fields here.
    if (m_declaringExternal && isStructType(f->returnType) && typeByteSize(f->returnType) % 4 != 0) {
        m_errorHandler->reportError({"External function '" + f->nameToken.value + "' returns a "
                                         + std::to_string(typeByteSize(f->returnType))
                                         + "-byte object; C objects whose size isn't a multiple of 4 aren't supported yet",
                                     f->nameToken.position});
        m_ok = false;
        return;
    }
    if (m_declaringExternal && isStructType(f->returnType) && containsFloat(f->returnType)) {
        m_errorHandler->reportError({"External function '" + f->nameToken.value
                                         + "' cannot return an object with floating-point fields",
                                     f->nameToken.position});
        m_ok = false;
        return;
    }
    std::vector<TypePtr> parameterTypes;
    parameterTypes.reserve(f->parameterList.size());
    for (auto& param : f->parameterList) {
        if (!validateType(param->type, param->nameToken.position)) { m_ok = false; return; }
        if (param->nameToken.value != "this"
            && destroyedByValue(param->type, "Parameter '" + param->nameToken.value + "'",
                                param->nameToken.position))
            return;
        if (m_declaringExternal && structLayout(param->type) && structLayout(param->type)->enumInfo) {
            m_errorHandler->reportError({"Parameter '" + param->nameToken.value + "' of external function '"
                                             + f->nameToken.value + "' cannot take an enum with values; C has no such type",
                                         param->nameToken.position});
            m_ok = false;
            return;
        }
        if (m_declaringExternal && isStructType(param->type) && typeByteSize(param->type) % 4 != 0) {
            m_errorHandler->reportError({"Parameter '" + param->nameToken.value + "' of external function '"
                                             + f->nameToken.value + "' is a " + std::to_string(typeByteSize(param->type))
                                             + "-byte object; C objects whose size isn't a multiple of 4 aren't supported yet",
                                         param->nameToken.position});
            m_ok = false;
            return;
        }
        if (m_declaringExternal && isStructType(param->type) && containsFloat(param->type)) {
            m_errorHandler->reportError({"Parameter '" + param->nameToken.value
                                             + "' of external function '" + f->nameToken.value
                                             + "' cannot take an object with floating-point fields",
                                         param->nameToken.position});
            m_ok = false;
            return;
        }
        // Array parameters ([T] any length, [T, N] exactly N) receive the
        // caller's array as (pointer, size); see visit(MemberAccess) for .size.
        parameterTypes.push_back(param->type);
    }
    if (f->variadic && !m_declaringExternal) {
        m_errorHandler->reportError({"Only C functions (declared in <external>) can take '...'",
                                     f->nameToken.position});
        m_ok = false;
        return;
    }
    SymbolEntry entry{
        f->nameToken.value, std::make_shared<FunctionType>(f->returnType, parameterTypes, f->variadic),
        false, false, f->nameToken.position};
    if (SymbolIndex* symbols = index()) {
        // Methods were recorded with their class; add what is known now.
        int32_t id = f->methodOf.empty() ? -1 : symbols->find("g:" + f->nameToken.value);
        if (id < 0) {
            SymbolDefinition symbol{!f->testName.empty() ? "test"
                                    : f->topLevelOf.empty() ? "function" : "file",
                                    f->testName.empty() ? f->nameToken.value : f->testName};
            symbol.position = f->nameToken.position;
            symbol.external = m_declaringExternal;
            id = symbols->define("g:" + f->nameToken.value, symbol);
        }
        SymbolDefinition* symbol = symbols->get(id);
        symbol->type = f->returnType ? f->returnType->typeName() : "";
        symbol->signature = !f->testName.empty()
            ? "test \"" + f->testName + "\""
            : signatureOf(f->methodOf.empty() ? f->nameToken.value : f->methodName,
                          f->parameterList, f->returnType);
        entry.symbolId = id;
    }
    if (m_declaringExternal)
        for (const auto& param : f->parameterList)
            if (param->contract) {
                m_errorHandler->reportError({"A C function's parameters can't have 'where': nothing would check it",
                                             param->contractPosition});
                m_ok = false;
            }
    m_globalTable[f->nameToken.value] = entry;
    m_signatures[f->nameToken.value] = f;
    if (m_declaringExternal) m_externalFunctions.insert(f->nameToken.value);
}

bool SemanticAnalyzer::findNameGlobal(const Token& nameToken) {
    return m_globalTable.find(nameToken.value) != m_globalTable.end();
}

int32_t SemanticAnalyzer::findNameLocal(const Token& nameToken) {
    for (int32_t i = (int32_t)m_localStack.size() - 1; i >= 0; i--) {
        if (m_localStack[i].find(nameToken.value) != m_localStack[i].end()) return i;
    }
    // In a lambda: a variable of the function around it.
    return captureLocal(nameToken.value) ? 0 : -1;
}

std::string SemanticAnalyzer::createUnique(const std::string& name) {
    return name + "." + std::to_string(m_uniqueIndex++);
}

void SemanticAnalyzer::pushScope() { m_localStack.push_back({}); }
void SemanticAnalyzer::popScope() { m_localStack.pop_back(); }
SymbolTable& SemanticAnalyzer::topScope() { return m_localStack.back(); }

// Adds `d` to `internal` if it's marked @internal: where it's defined.
static void noteInternal(Definition* d, std::unordered_map<std::string, Position>& internal) {
    bool marked = false;
    while (auto* dec = dynamic_cast<DecoratedDefinition*>(d)) {
        marked |= dec->decorator == Decorator::Internal;
        d = dec->definition.get();
    }
    if (!marked) return;
    const Token* name = nullptr;
    if (auto* f = dynamic_cast<FunctionDefinition*>(d)) name = &f->nameToken;
    else if (auto* v = dynamic_cast<VariableDefinition*>(d)) name = &v->nameToken;
    else if (auto* c = dynamic_cast<ClassDefinition*>(d)) name = &c->nameToken;
    else if (auto* e = dynamic_cast<EnumDefinition*>(d)) name = &e->nameToken;
    else if (auto* g = dynamic_cast<GenericDefinition*>(d)) name = &g->nameToken;
    if (name) internal.emplace(name->value, name->position); // a second one is reported as a duplicate
}

// -- Entry point -------------------------------------------------------------

bool SemanticAnalyzer::analyze(ProgramFile* program) {
    m_program = program;

    // Reset per-run state so the analyzer is safe to reuse across files.
    m_globalTable.clear();
    m_userDefinedTypes.clear();
    m_enums.clear();
    m_genericTypes.clear();
    m_genericFunctions.clear();
    m_genericMethods.clear();
    m_internal.clear();
    m_instances.clear();
    m_instanceCache.clear();
    m_instanceOrigins.clear();
    m_pendingBodies.clear();
    m_lazyMethods.clear();
    m_constants.clear();
    m_constantsInProgress.clear();
    m_checkedConstants.clear();
    m_deferAllowed = false;
    m_signatures.clear();
    m_lambda = nullptr;
    m_lambdaIndex = 0;
    m_functionNode = nullptr;
    m_inferReturn = m_inDefer = m_keepName = false;
    for (auto& definition : program->definitions)
        if (auto* v = dynamic_cast<VariableDefinition*>(definition.get()); v && v->isConst)
            m_constants.emplace(v->nameToken.value, v);
    m_instantiationDepth = 0;
    m_functionsDeclared = false;
    m_overrideChecks.clear();
    m_allowedSuperInit = nullptr;
    m_localStack.clear();
    m_loopStack.clear();
    m_currentFunction = nullptr;
    m_uniqueIndex = 0;
    m_loopIndex = 0;
    m_ok = true;
    m_saveMode = false;

    // Pass 1: declare class names, then every function signature, so bodies
    // can refer to functions and types defined later in the file.
    //
    // Error recovery: m_ok short-circuits only the definition (or top-level
    // statement) being analyzed. It is reset before the next one, so a single
    // run reports one error per broken function instead of stopping at the
    // first. `failed` remembers whether anything went wrong.
    bool failed = false;
    for (auto& definition : m_program->definitions) noteInternal(definition.get(), m_internal);
    for (auto& definition : m_program->definitions) {
        m_ok = true;
        declareTypes(definition.get());
        failed |= !m_ok;
    }
    for (auto& definition : m_program->definitions) {
        if (ClassDefinition* cls = asClass(definition.get())) {
            m_ok = true;
            computeLayout(*cls);
            failed |= !m_ok;
        } else if (auto* e = dynamic_cast<EnumDefinition*>(definition.get()); e && e->info.hasPayloads) {
            m_ok = true;
            computeEnumLayout(*e);
            failed |= !m_ok;
        }
    }
    for (auto& definition : m_program->definitions) {
        m_ok = true;
        declareFunctions(definition.get());
        failed |= !m_ok;
    }
    // Every signature is known: check overrides against what they replace.
    m_functionsDeclared = true;
    for (auto& definition : m_program->definitions)
        if (ClassDefinition* cls = asClass(definition.get())) m_overrideChecks.push_back(cls);
    for (ClassDefinition* cls : m_overrideChecks) {
        m_ok = true;
        checkOverrides(*cls);
        failed |= !m_ok;
    }
    m_overrideChecks.clear();

    // Pass 2: analyze bodies and globals in source order.
    for (auto& definition : m_program->definitions) {
        m_ok = true;
        m_localStack.clear();
        m_loopStack.clear();
        m_currentFunction = nullptr;
        analyzeDef(definition);
        failed |= !m_ok;
    }

    // Top-level code is normally turned into functions by combineFiles()
    // first; if it was not, it is still checked.
    pushScope();
    for (auto& statement : m_program->statements) {
        m_ok = true;
        analyze(statement);
        failed |= !m_ok;
    }
    popScope();

    // Generic instances: their bodies (and the methods called so far, which
    // may make more instances and call more methods).
    for (size_t i = 0; i < m_pendingBodies.size(); i++) {
        Definition* body = m_pendingBodies[i];
        m_ok = true;
        m_localStack.clear();
        m_loopStack.clear();
        m_currentFunction = nullptr;
        size_t errorsBefore = m_errorHandler->errors().size();
        body->accept(*this);
        failed |= !m_ok;
        if (m_errorHandler->errors().size() > errorsBefore) {
            // Say which instance the errors are in (they point at the template).
            std::string instance = body->getName();
            for (const auto& [key, origin] : m_instanceOrigins)
                if (instance == key || instance.rfind(key + ".", 0) == 0) {
                    m_errorHandler->addNoteToErrorsFrom(errorsBefore,
                        {"In '" + key + "', made here", origin.position});
                    break;
                }
        }
    }
    for (auto& instance : m_instances) m_program->definitions.push_back(std::move(instance));
    m_instances.clear();

    recordLayouts();
    m_ok = !failed;
    return m_ok;
}

// -- Dispatch helpers --------------------------------------------------------

void SemanticAnalyzer::analyze(ExpressionPtr& e) {
    if (!m_ok || !e || e->analyzed) return;
    e->accept(*this);
    // A visit may replace its node (a method call `p.f()` becomes the call
    // `Class.f(&p)`); it does so as its last step, so it is picked up here.
    if (m_replacement) e = std::move(m_replacement);
    if (m_ok) e->analyzed = true;
}

void SemanticAnalyzer::analyze(StatementPtr& s) {
    if (!m_ok || !s) return;
    s->accept(*this);
}

void SemanticAnalyzer::analyzeDef(DefinitionPtr& d) {
    if (!m_ok || !d) return;
    // Definition derives from Statement; accept(StatementVisitor&) is the
    // only dispatch surface, and StatementVisitor declares visit() methods
    // for every concrete Definition kind.
    d->accept(*this);
}

// -- Expressions: leaves -----------------------------------------------------

void SemanticAnalyzer::visit(IntegerLiteral& node) {
    if (node.isBoolean) {
        node.expressionType = fundamental(BasicType::Bool);
        return;
    }
    // Literals that do not fit in 32 bits are typed i64.
    bool fits32 = node.value >= INT32_MIN && node.value <= INT32_MAX;
    node.expressionType = fundamental(fits32 ? BasicType::I32 : BasicType::I64);
}

// `1.5`: an f64 (`f32(1.5)` for an f32).
void SemanticAnalyzer::visit(FloatLiteral& node) {
    node.expressionType = fundamental(BasicType::F64);
}

void SemanticAnalyzer::visit(StringLiteral& node) {
    node.expressionType = fundamental(BasicType::String);
}

// `'a'`: a u8 holding the character's byte (escapes like '\n' count as one).
void SemanticAnalyzer::visit(CharacterLiteral& node) {
    if (node.value.size() != 1) {
        m_errorHandler->reportError({node.value.empty()
                                         ? "A character literal needs one character"
                                         : "A character literal holds one byte; use \"...\" for a string",
                                     node.position});
        m_ok = false;
        return;
    }
    node.expressionType = fundamental(BasicType::U8);
}

void SemanticAnalyzer::visit(NullPointer& node) {
    static const TypePtr nullPointer = std::make_shared<PointerType>(fundamental(BasicType::Null));
    node.expressionType = nullPointer;
}

// -- Expressions: composites -------------------------------------------------

void SemanticAnalyzer::visit(ArrayList& node) {
    if (!m_allowArrayLiteral) {
        m_errorHandler->reportError(
            {"Array literals can only initialize array variables "
             "(e.g. let a: [i32, 3] = [1, 2, 3];)",
             node.position});
        m_ok = false;
        return;
    }
    if (node.elements.empty()) {
        m_errorHandler->reportError({"Array literals cannot be empty", node.position});
        m_ok = false;
        return;
    }

    // Nested literals stay allowed (rows of a 2D array); any other element
    // expression may not itself contain an array literal.
    auto analyzeElement = [&](ExpressionPtr& element) {
        bool saved = m_allowArrayLiteral;
        m_allowArrayLiteral = dynamic_cast<ArrayList*>(element.get()) != nullptr;
        analyze(element);
        m_allowArrayLiteral = saved;
    };

    for (auto& element : node.elements) {
        analyzeElement(element.expression);
        if (!m_ok) return;
    }

    // With a declared type, checkArrayLiteral converts each element.
    if (m_arrayLiteralHasTarget) return;

    // Inferred: all elements share one type. Numbers widen to the widest
    // element type, so [1, 3000000000] is [i64, 2] (never truncated).
    TypePtr firstType = node.elements[0].expression->expressionType;
    for (auto& element : node.elements) {
        const TypePtr& t = element.expression->expressionType;
        if ((bool)isNumType(t) && (bool)isNumType(firstType)) {
            firstType = combinedInteger(firstType, t);
        } else if (!sameType(t, firstType)) {
            m_errorHandler->reportError(
                {"Array elements must all have the same type: found '" + t->typeName()
                     + "' after '" + node.elements[0].expression->expressionType->typeName() + "'",
                 element.pos});
            m_ok = false;
            return;
        }
    }
    for (auto& element : node.elements)
        tryCast(&element.expression, firstType);

    node.expressionType = std::make_shared<ArrayType>(firstType, node.elements.size());
    node.elementType = firstType;
}

static bool isComparison(TokenType t) {
    return t == LESS || t == LESS_EQUAL || t == GREATER || t == GREATER_EQUAL
        || t == EQUAL_EQUAL || t == BANG_EQUAL;
}

void SemanticAnalyzer::visit(BinaryOperation& node) {
    analyze(node.left);
    analyze(node.right);
    if (!m_ok) return;

    const TokenType op = node.operatorToken.type;
    const TypePtr& l = node.left->expressionType;
    const TypePtr& r = node.right->expressionType;

    auto fail = [&]() {
        m_errorHandler->reportError(
            {"Cannot use '" + node.operatorToken.value + "' between '" + l->typeName()
                 + "' and '" + r->typeName() + "'",
             node.operatorToken.position});
        m_ok = false;
    };

    // `and` / `or` test each side for truthiness independently.
    if (op == AND || op == OR) {
        if (!isScalarType(l) || !isScalarType(r)) return fail();
        node.expressionType = fundamental(BasicType::Bool);
        return;
    }

    // A class's own operators.
    if (isStructType(l)) {
        const std::string name = "operator" + node.operatorToken.value;
        std::vector<ExpressionPtr> arguments;
        if (hasOperator(l, name)) {
            arguments.push_back(std::move(node.right));
            callOperator(&node, std::move(node.left), name, node.operatorToken, std::move(arguments));
            return;
        }
        // `a != b` is `!(a == b)` for a class that only defines ==.
        if (op == BANG_EQUAL && hasOperator(l, "operator==")) {
            Token equal{EQUAL_EQUAL, "==", node.operatorToken.position}, bang{BANG, "!", node.operatorToken.position};
            ExpressionPtr test = std::make_unique<UnaryOperation>(
                bang, std::make_unique<BinaryOperation>(std::move(node.left), equal, std::move(node.right)));
            analyze(test);
            if (m_ok) m_replacement = std::move(test);
            return;
        }
    }
    // Function values only compare with each other and &null.
    if ((isFunctionType(l) || isFunctionType(r)) && (op == EQUAL_EQUAL || op == BANG_EQUAL)
        && (sameType(l, r) || tryCast(isFunctionType(l) ? &node.right : &node.left, isFunctionType(l) ? l : r))) {
        static const TypePtr address = std::make_shared<PointerType>(fundamental(BasicType::Null));
        cast(&node.left, address);
        cast(&node.right, address);
    }

    // Enums: values of the same enum compare; nothing else applies to them.
    if (isEnumType(l) || isEnumType(r)) {
        if (!isComparison(op) || !sameType(l, r)) return fail();
        node.expressionType = fundamental(BasicType::Bool);
        return;
    }

    // Two bools: `== != & | ^` keep them bools. Anything else works on their
    // values as integers (0 and 1), like C.
    if (isBoolType(l) && isBoolType(r)
        && (op == EQUAL_EQUAL || op == BANG_EQUAL || op == AMPERSAND || op == PIPE || op == CAP)) {
        node.expressionType = fundamental(BasicType::Bool);
        return;
    }
    if (isBoolType(l)) cast(&node.left, fundamental(BasicType::I32));
    if (isBoolType(r)) cast(&node.right, fundamental(BasicType::I32));
    // Numbers with units: checked here, then the rest works on plain numbers.
    if ((!unitOf(l).empty() || !unitOf(r).empty()) && isArithmeticType(l) && isArithmeticType(r)) {
        Unit unit;
        if (!combineUnits(node, unit)) { m_ok = false; return; }
        const Unit result = isComparison(op) ? Unit{} : unit;
        node.left->expressionType = withUnit(l, {});
        node.right->expressionType = withUnit(r, {});
        arithmetic(node);
        if (m_ok && isArithmeticType(node.expressionType)) node.expressionType = withUnit(node.expressionType, result);
        return;
    }
    arithmetic(node);
}

// A number written out: it has whatever unit is needed.
static bool plainNumber(Expression* e) {
    if (!unitOf(e->expressionType).empty()) return false;
    if (dynamic_cast<IntegerLiteral*>(e) || dynamic_cast<FloatLiteral*>(e)) return true;
    if (auto* cast = dynamic_cast<CastExpression*>(e)) return !cast->isExplicit && plainNumber(cast->expr.get());
    if (auto* op = dynamic_cast<UnaryOperation*>(e)) return plainNumber(op->expression.get());
    if (auto* op = dynamic_cast<BinaryOperation*>(e)) return plainNumber(op->left.get()) && plainNumber(op->right.get());
    return false;
}

// The unit of `a op b`: `*` and `/` combine units; everything else needs the
// same one on both sides. Reports an error if they don't fit.
bool SemanticAnalyzer::combineUnits(BinaryOperation& node, Unit& unit) {
    const Unit &left = unitOf(node.left->expressionType), &right = unitOf(node.right->expressionType);
    const TokenType op = node.operatorToken.type;
    unit = left;
    if (op == STAR || op == SLASH) {
        for (const auto& [name, exponent] : right)
            if ((unit[name] += op == STAR ? exponent : -exponent) == 0) unit.erase(name);
        return true;
    }
    const bool shift = op == LESS_LESS || op == GREATER_GREATER;
    if (shift ? right.empty() : left == right) return true;
    if (!shift && left.empty() && plainNumber(node.left.get())) { unit = right; return true; }
    if (!shift && right.empty() && plainNumber(node.right.get())) return true;
    std::string message = "Cannot use '" + node.operatorToken.value + "' between '" + node.left->expressionType->typeName()
        + "' and '" + node.right->expressionType->typeName() + "': ";
    if (left.empty() || right.empty()) {
        const TypePtr& plain = (left.empty() ? node.left : node.right)->expressionType;
        const TypePtr& measured = (left.empty() ? node.right : node.left)->expressionType;
        message += "one has no unit; to give it one, write " + withUnit(plain, unitOf(measured))->typeName() + "(...)";
    } else {
        message += "the units differ";
    }
    m_errorHandler->reportError({message, node.operatorToken.position});
    return false;
}

// `a op b` for pointers, objects and plain numbers.
void SemanticAnalyzer::arithmetic(BinaryOperation& node) {
    const TokenType op = node.operatorToken.type;
    const TypePtr& l = node.left->expressionType;
    const TypePtr& r = node.right->expressionType;
    auto fail = [&]() {
        m_errorHandler->reportError(
            {"Cannot use '" + node.operatorToken.value + "' between '" + l->typeName()
                 + "' and '" + r->typeName() + "'",
             node.operatorToken.position});
        m_ok = false;
    };

    // Like C, integers smaller than 4 bytes (u8, i16, ...) work as i32.
    promoteSmall(&node.left);
    promoteSmall(&node.right);
    const TypePtr& lt = node.left->expressionType;
    const TypePtr& rt = node.right->expressionType;

    if (isPointerType(lt) || isPointerType(rt)) {
        analyzePointerOperation(node);
        return;
    }

    // Objects compare field by field with `==` / `!=`.
    if (isStructType(lt) || isStructType(rt)) {
        if ((op != EQUAL_EQUAL && op != BANG_EQUAL) || !sameType(lt, rt)) return fail();
        if (structLayout(lt)->enumInfo) {
            m_errorHandler->reportError({"Enums whose variants carry values can't be compared with '"
                                             + node.operatorToken.value + "'; use match",
                                         node.operatorToken.position});
            m_ok = false;
            return;
        }
        node.expressionType = fundamental(BasicType::Bool);
        return;
    }

    // Floats: `+ - * /` and comparisons, with an integer side converted to
    // the float type (and f32 to f64 when the other side is f64).
    if (isFloatType(lt) || isFloatType(rt)) {
        bool arithmetic = op == PLUS || op == MINUS || op == STAR || op == SLASH;
        if ((!arithmetic && !isComparison(op)) || !isArithmeticType(lt) || !isArithmeticType(rt)) return fail();
        TypePtr type = isFundamental(lt, BasicType::F64) || isFundamental(rt, BasicType::F64)
                           ? fundamental(BasicType::F64) : fundamental(BasicType::F32);
        if (!sameType(lt, type)) cast(&node.left, type);
        if (!sameType(node.right->expressionType, type)) cast(&node.right, type);
        node.expressionType = isComparison(op) ? fundamental(BasicType::Bool) : type;
        return;
    }

    // Everything else operates on numbers only.
    if (!(bool)isNumType(lt) || !(bool)isNumType(rt)) return fail();

    // A shift has the type of its left side; the count converts to it.
    if (op == LESS_LESS || op == GREATER_GREATER) {
        TypePtr type = lt;
        if (!sameType(rt, type)) cast(&node.right, type);
        node.expressionType = type;
        return;
    }

    if (!handleTypeConversion(&node.left, &node.right)) return fail();
    // `u >= 0` and `u < 0`: an easy way to write an endless loop.
    if ((op == GREATER_EQUAL || op == LESS) && isUnsignedType(node.left->expressionType)) {
        auto* converted = dynamic_cast<CastExpression*>(node.right.get());
        auto* zero = dynamic_cast<IntegerLiteral*>(converted ? converted->expr.get() : node.right.get());
        if (zero && zero->value == 0)
            m_errorHandler->reportWarning({std::string("This is always ") + (op == LESS ? "false" : "true")
                                               + ": a '" + node.left->expressionType->typeName() + "' is never negative",
                                           node.operatorToken.position});
    }
    node.expressionType = isComparison(op) ? fundamental(BasicType::Bool)
                                           : node.left->expressionType;
}

void SemanticAnalyzer::analyzePointerOperation(BinaryOperation& node) {
    const TokenType op = node.operatorToken.type;
    const TypePtr l = node.left->expressionType;
    const TypePtr r = node.right->expressionType;
    const bool lp = isPointerType(l), rp = isPointerType(r);

    auto fail = [&](const std::string& message) {
        m_errorHandler->reportError({message, node.operatorToken.position});
        m_ok = false;
    };
    auto isNullPointer = [](const TypePtr& t) {
        return isFundamental(std::static_pointer_cast<const PointerType>(t)->pointingType,
                             BasicType::Null);
    };

    // Pointer comparisons: both sides must be compatible pointers.
    if (isComparison(op)) {
        if (!lp || !rp || !getCommonPointerType(l, r))
            return fail("Cannot compare '" + l->typeName() + "' with '" + r->typeName() + "'");
        node.expressionType = fundamental(BasicType::Bool);
        return;
    }

    // A `(null)` pointer (C's `void *`) moves by bytes, like GNU C's.
    auto elementSize = [&](const TypePtr& t) { return isNullPointer(t) ? 1 : pointeeSize(t); };

    // `p + n`, `p - n`: offset by n elements.
    if (lp && !rp && (op == PLUS || op == MINUS) && (bool)isNumType(r)) {
        cast(&node.right, fundamental(BasicType::I64));
        node.rightScale = elementSize(l);
        node.expressionType = l;
        return;
    }
    // `n + p`
    if (!lp && rp && op == PLUS && (bool)isNumType(l)) {
        cast(&node.left, fundamental(BasicType::I64));
        node.leftScale = elementSize(r);
        node.expressionType = r;
        return;
    }
    // `p - q`: distance in elements between two pointers of the same type.
    if (lp && rp && op == MINUS && sameType(l, r)) {
        node.resultDivisor = elementSize(l);
        node.expressionType = fundamental(BasicType::I64);
        return;
    }

    fail("Invalid pointer arithmetic: '" + l->typeName() + "' " + node.operatorToken.value
         + " '" + r->typeName() + "'");
}

void SemanticAnalyzer::visit(UnaryOperation& node) {
    analyze(node.expression);
    if (!m_ok) return;

    if (isStructType(node.expression->expressionType)) {
        const std::string name = "operator" + node.operatorToken.value + (node.operatorToken.type == MINUS ? "()" : "");
        if (hasOperator(node.expression->expressionType, name)) {
            callOperator(&node, std::move(node.expression), name, node.operatorToken, {});
            return;
        }
    }
    if (node.operatorToken.type != BANG && isBoolType(node.expression->expressionType))
        cast(&node.expression, fundamental(BasicType::I32)); // `-b`, `~b`: as an integer
    if (node.operatorToken.type != BANG) promoteSmall(&node.expression);
    const TypePtr& t = node.expression->expressionType;
    if (node.operatorToken.type == BANG) {
        // Logical not: a bool, number or pointer; the result is a bool.
        if (isScalarType(t)) {
            node.expressionType = fundamental(BasicType::Bool);
            return;
        }
    } else if (node.operatorToken.type == MINUS && isFloatType(t)) {
        node.expressionType = t;
        return;
    } else if ((bool)isNumType(t)) {
        // `-x` and `~x` keep the operand's type.
        node.expressionType = t;
        return;
    }
    m_errorHandler->reportError({"Cannot apply '" + node.operatorToken.value + "' to type '"
                                     + t->typeName() + "'",
                                 node.operatorToken.position});
    m_ok = false;
}

// Inside a method, a name that is not a local but a member of the class
// means that member of `this` (locals and parameters come first, then the
// class's members, then globals).
bool SemanticAnalyzer::isImplicitMember(const Token& name) {
    return m_currentClass && findNameLocal(name) < 0
        && (m_currentClass->find(name.value) || m_currentClass->hasMethod(name.value));
}

// Replaces the node being visited with `this-><member>` (see analyze()).
void SemanticAnalyzer::replaceWithThisMember(ExpressionPtr member, const Position& at) {
    Token thisToken{IDENTIFIER, "this", at};
    Token arrow{ARROW, "->", at};
    ExpressionPtr access = std::make_unique<MemberAccess>(
        std::make_unique<Identifier>(thisToken), arrow, std::move(member));
    analyze(access);
    if (m_ok) m_replacement = std::move(access);
}

void SemanticAnalyzer::visit(Identifier& node) {
    if (node.idToken.type == SUPER) {
        m_errorHandler->reportError({"'super' only calls the parent's methods: super.method(...)",
                                     node.idToken.position});
        m_ok = false;
        return;
    }
    int32_t index = findNameLocal(node.idToken);
    if (index > -1) {
        const SymbolEntry& entry = m_localStack[index][node.idToken.value];
        node.expressionType = entry.type;
        referTo(node.idToken.position, entry.symbolId);
        typeAt(node.idToken.position, entry.type);
        if (entry.constant && !m_keepName) {
            m_replacement = constantLiteral(entry.type, *entry.constant, node.idToken.position);
            return;
        }
        node.idToken.value = entry.name;
        return;
    }
    if (isImplicitMember(node.idToken) && m_currentClass->find(node.idToken.value)) {
        replaceWithThisMember(std::make_unique<Identifier>(node.idToken), node.idToken.position);
        return;
    }

    if (auto g = m_genericFunctions.find(node.idToken.value); g != m_genericFunctions.end()) {
        if (!genericFunctionValue(node, *g->second)) { m_ok = false; return; }
    }
    // A constant defined further down.
    if (!findNameGlobal(node.idToken) && declareConstant(node.idToken.value, node.idToken.position) && !m_ok) return;
    if (!findNameGlobal(node.idToken)) {
        std::string message = "Undefined name '" + node.idToken.value + "'";
        if (node.idToken.value == "this")
            message = "'this' can only be used inside a method";
        m_errorHandler->reportError({message, node.idToken.position});
        m_ok = false;
        return;
    }
    if (!canUseInternal(node.idToken.value, node.idToken.position)) return;
    const SymbolEntry& entry = m_globalTable[node.idToken.value];
    node.expressionType = entry.type;
    referTo(node.idToken.position, entry.symbolId);
    if (entry.constant && !m_keepName) {
        typeAt(node.idToken.position, entry.type);
        m_replacement = constantLiteral(entry.type, *entry.constant, node.idToken.position);
        return;
    }
    if (isFunctionType(entry.type) && !entry.isVariable) {
        node.isFunction = true;
        if (std::static_pointer_cast<const FunctionType>(entry.type)->variadic) {
            m_errorHandler->reportError({"'" + node.idToken.value + "' takes any number of arguments, so it can only be called",
                                         node.idToken.position});
            m_ok = false;
            return;
        }
        if (m_externalFunctions.count(node.idToken.value)) {
            auto type = std::static_pointer_cast<const FunctionType>(entry.type);
            bool plain = !isAggregateType(type->returnType) && !isFloatType(type->returnType);
            for (const auto& p : type->parameterTypes) plain &= !isAggregateType(p) && !isFloatType(p);
            if (!plain) {
                m_errorHandler->reportError({"The C function '" + node.idToken.value + "' takes or returns floats or objects, so it "
                                                 "can't be used as a value; wrap it in a function of your own",
                                             node.idToken.position});
                m_ok = false;
            }
        }
        return;
    }
    typeAt(node.idToken.position, entry.type);
}

// `hidden` leading arguments (a method's `this`) were added by the compiler:
// they are left out of counts and argument numbers, and `name` is what the
// messages call the callee (its source name).
// A call's argument. An array literal is allowed here (`sum([1, 2, 3])`):
// its type is inferred now and fitted to the parameter in
// compareArgsToParams; the caller builds it in a temporary for each call.
void SemanticAnalyzer::analyzeArgument(ExpressionPtr& argument, const TypePtr& expected) {
    if (!dynamic_cast<ArrayList*>(argument.get())) {
        TypePtr saved = m_expectedType;
        m_expectedType = expected;
        analyze(argument);
        m_expectedType = saved;
        return;
    }
    bool saved = m_allowArrayLiteral, savedTarget = m_arrayLiteralHasTarget;
    m_allowArrayLiteral = true;
    m_arrayLiteralHasTarget = false;
    analyze(argument);
    m_allowArrayLiteral = saved;
    m_arrayLiteralHasTarget = savedTarget;
}

bool SemanticAnalyzer::compareArgsToParams(const std::vector<TypePtr>& paramList,
                                            Call& call, size_t hidden, const std::string& name) {
    ArgumentList& argList = call.argumentList;
    const std::string& callee = name.empty() ? call.funcToken.value : name;
    // `printf(fmt, ...)`: arguments after the declared ones go as they are,
    // like C's: numbers, bools and enums (as i32), pointers and strings.
    const bool variadic = call.calleeType && call.calleeType->variadic;
    if (variadic && argList.size() > paramList.size()) {
        for (size_t i = paramList.size(); i < argList.size(); i++) {
            ExpressionPtr& extra = argList[i]->expression;
            const TypePtr type = extra->expressionType;
            if (isBoolType(type) || isEnumType(type)
                || ((bool)isNumType(type) && (int)isNumType(type) < (int)Size::DWord)) {
                cast(&extra, fundamental(BasicType::I32)); // C's promotion
            } else if (isArrayType(type) && std::static_pointer_cast<const ArrayType>(type)->size > 0) {
                // An array passes its first element's address, as in C.
                cast(&extra, std::make_shared<PointerType>(std::static_pointer_cast<const ArrayType>(type)->arrayType));
            } else if (isFundamental(type, BasicType::F32)) {
                cast(&extra, fundamental(BasicType::F64)); // C's promotion
            } else if (!isArithmeticType(type) && !isPointerType(type)
                       && !isFundamental(type, BasicType::String)) {
                m_errorHandler->reportError(
                    {"Argument " + std::to_string(i + 1 - hidden) + " of '" + callee + "' is a '"
                         + type->typeName()
                         + "'; only numbers, bools, enums, pointers and strings can be passed to '...'",
                     exprPosition(extra.get())});
                return false;
            }
        }
    }
    if (variadic ? argList.size() < paramList.size() : paramList.size() != argList.size()) {
        size_t expected = paramList.size() - hidden;
        m_errorHandler->reportError(
            {"'" + callee + "' expects " + (variadic ? "at least " : "") + std::to_string(expected)
                 + (expected == 1 ? " argument" : " arguments") + ", but got "
                 + std::to_string(argList.size() - hidden),
             call.funcToken.position});
        return false;
    }
    for (size_t i = 0; i < paramList.size(); i++) { // the declared parameters
        // Report at the offending argument, before tryCast wraps it.
        Position argPos = exprPosition(argList[i]->expression.get());
        // An array literal takes the parameter's element type: `[1, 2]` for
        // an [i64] or (i64) parameter is an array of i64.
        if (auto* literal = dynamic_cast<ArrayList*>(argList[i]->expression.get())) {
            TypePtr target;
            if (isArrayType(paramList[i])) target = paramList[i];
            else if (isPointerType(paramList[i]))
                target = std::make_shared<ArrayType>(
                    std::static_pointer_cast<const PointerType>(paramList[i])->pointingType, 0);
            const std::string what = "argument " + std::to_string(i + 1 - hidden) + " of " + callee;
            if (target && !checkArrayLiteral(*literal, target, what)) return false;
        }
        if (!tryCast(&argList[i]->expression, paramList[i])) {
            m_errorHandler->reportError(
                {"Argument " + std::to_string(i + 1 - hidden) + " of '" + callee
                     + "' must be '" + paramList[i]->typeName() + "', got '"
                     + argList[i]->expression->expressionType->typeName() + "'",
                 argPos});
            return false;
        }
        if (call.calleeExternal && isFunctionType(paramList[i]) && !passCodeAddress(argList[i]->expression)) return false;
    }
    return true;
}

void SemanticAnalyzer::visit(Call& node) {
    if (node.callee) {
        callValue(node, node.funcToken.value);
        return;
    }
    // `P(args)`: a new object of class P (its init() runs). For a generic
    // class, `Box::<i64>(4)`, `Box(4)` where a `Box<i64>` is expected, or
    // `Box(4)` with the type taken from init()'s arguments.
    bool argsAnalyzed = false;
    if (findNameLocal(node.funcToken) < 0 && !isImplicitMember(node.funcToken)
        && !canUseInternal(node.funcToken.value, node.funcToken.position))
        return;
    if (findNameLocal(node.funcToken) < 0 && !findNameGlobal(node.funcToken)) {
        if (auto g = m_genericTypes.find(node.funcToken.value);
            g != m_genericTypes.end() && !m_enums.count(node.funcToken.value)) {
            std::string expected = m_expectedType ? m_expectedType->typeName() : "";
            if (!node.typeArgs.empty()) {
                Definition* instance = instantiate(*g->second, node.typeArgs, node.funcToken.position);
                if (!instance) { m_ok = false; return; }
                node.funcToken.value = instance->getName();
                node.typeArgs.clear();
            } else if (expected.rfind(node.funcToken.value + "<", 0) == 0 && m_userDefinedTypes.count(expected)) {
                node.funcToken.value = expected;
            } else if (Definition* instance = inferConstructed(node, *g->second)) {
                node.funcToken.value = instance->getName(); // from init()'s arguments
                argsAnalyzed = true;
            } else if (!m_ok) {
                return;
            } else {
                m_errorHandler->reportError({"'" + node.funcToken.value + "' is generic: write "
                                                 + node.funcToken.value + "::<" + parameterList(*g->second) + ">(...)",
                                             node.funcToken.position});
                m_ok = false;
                return;
            }
        }
        if (auto cls = m_userDefinedTypes.find(node.funcToken.value); cls != m_userDefinedTypes.end()) {
            constructObject(node, *cls->second, argsAnalyzed);
            return;
        }
    }
    // `Color(1)`: a conversion to an enum, which parses like a call.
    if (findNameLocal(node.funcToken) < 0 && !findNameGlobal(node.funcToken)) {
        if (auto e = m_enums.find(node.funcToken.value); e != m_enums.end()) {
            if (node.argumentList.size() != 1) {
                m_errorHandler->reportError({"'" + node.funcToken.value + "(...)' converts one value, got "
                                                 + std::to_string(node.argumentList.size()),
                                             node.funcToken.position});
                m_ok = false;
                return;
            }
            if (SymbolIndex* symbols = index())
                symbols->refer(node.funcToken.position, symbols->find("e:" + node.funcToken.value));
            auto cast = std::make_unique<CastExpression>(std::move(node.argumentList[0]->expression),
                                                         std::make_shared<EnumType>(e->first, &e->second->info));
            cast->isExplicit = true;
            cast->position = node.funcToken.position;
            ExpressionPtr converted = std::move(cast);
            analyze(converted);
            if (m_ok) m_replacement = std::move(converted);
            return;
        }
    }

    // A generic function: its instance for these types (given, or inferred
    // from the arguments).
    if (findNameLocal(node.funcToken) < 0 && !findNameGlobal(node.funcToken)) {
        if (auto g = m_genericFunctions.find(node.funcToken.value); g != m_genericFunctions.end()) {
            callGeneric(node, *g->second);
            return;
        }
    }

    // A field holding a function: `onClick(x)` inside a method.
    if (isImplicitMember(node.funcToken) && m_currentClass->find(node.funcToken.value)) {
        node.callee = std::make_unique<Identifier>(node.funcToken);
        callValue(node, node.funcToken.value);
        return;
    }
    // `f()` inside a method of a class with a method `f`: `this->f()`.
    if (isImplicitMember(node.funcToken) && m_currentClass->hasMethod(node.funcToken.value)) {
        auto call = std::make_unique<Call>(node.funcToken, std::move(node.argumentList));
        call->typeArgs = std::move(node.typeArgs);
        replaceWithThisMember(std::move(call), node.funcToken.position);
        return;
    }

    std::shared_ptr<const FunctionType> funcType;

    int32_t index = findNameLocal(node.funcToken);
    if (index > -1) {
        SymbolEntry& symbol = m_localStack[index][node.funcToken.value];
        if (symbol.type->typeInfo() != TypeInfo::Function) {
            m_errorHandler->reportError(
                {"'" + node.funcToken.value + "' is not a function", node.funcToken.position});
            m_ok = false;
            return;
        }
        node.callee = std::make_unique<Identifier>(node.funcToken);
        callValue(node, node.funcToken.value);
        return;
    } else if (!findNameGlobal(node.funcToken)) {
        m_errorHandler->reportError(
            {"Undefined name '" + node.funcToken.value + "'", node.funcToken.position});
        m_ok = false;
        return;
    } else {
        SymbolEntry& symbol = m_globalTable[node.funcToken.value];
        if (symbol.type->typeInfo() != TypeInfo::Function) {
            m_errorHandler->reportError(
                {"'" + node.funcToken.value + "' is not a function", node.funcToken.position});
            m_ok = false;
            return;
        }
        if (symbol.isVariable) {
            node.callee = std::make_unique<Identifier>(node.funcToken);
            callValue(node, node.funcToken.value);
            return;
        }
        funcType = std::static_pointer_cast<const FunctionType>(symbol.type);
        referTo(node.funcToken.position, symbol.symbolId);
        node.expressionType = funcType->returnType;
    }
    typeAt(node.funcToken.position, node.expressionType);

    FunctionDefinition* signature = m_signatures.count(node.funcToken.value) ? m_signatures[node.funcToken.value] : nullptr;
    if (signature && !arrangeArguments(node.argumentList, signature->parameterList, 0, node.funcToken.value,
                                       node.funcToken.position)) {
        m_ok = false;
        return;
    }
    for (size_t i = 0; i < node.argumentList.size(); i++) {
        analyzeArgument(node.argumentList[i]->expression,
                        i < funcType->parameterTypes.size() ? funcType->parameterTypes[i] : nullptr);
        if (!m_ok) return;
    }

    node.calleeType = funcType;
    node.calleeExternal = m_externalFunctions.count(node.funcToken.value) > 0;
    checkNotTemporary(&node, funcType->returnType, node.funcToken.position);
    if (!compareArgsToParams(funcType->parameterTypes, node)
        || (signature && !checkContracts(node, *signature, 0, node.funcToken.value))) {
        m_ok = false;
        return;
    }
    freeTemporaries(node, node.funcToken.value);
}

// Evaluating it again gives the same value and does nothing else.
static bool repeatable(const Expression* e) {
    if (auto* member = dynamic_cast<const MemberAccess*>(e))
        return repeatable(member->left.get()) && repeatable(member->right.get());
    if (auto* op = dynamic_cast<const BinaryOperation*>(e)) return repeatable(op->left.get()) && repeatable(op->right.get());
    if (auto* op = dynamic_cast<const UnaryOperation*>(e)) return repeatable(op->expression.get());
    if (auto* cast = dynamic_cast<const CastExpression*>(e)) return repeatable(cast->expr.get());
    if (auto* pointer = dynamic_cast<const DereferenceExpression*>(e)) return repeatable(pointer->expr.get());
    return dynamic_cast<const Identifier*>(e) || dynamic_cast<const IntegerLiteral*>(e)
        || dynamic_cast<const StringLiteral*>(e) || dynamic_cast<const CharacterLiteral*>(e);
}

static TokenType compoundOperator(TokenType type);

void SemanticAnalyzer::visit(Assignment& node) {
    // Only lvalues are assignable, and a call's result is a temporary.
    if (!isLvalue(node.left.get()) || dynamic_cast<Call*>(node.left.get())) {
        m_errorHandler->reportError(
            {"Cannot assign to this expression; only variables and dereferenced pointers "
             "can be assigned",
             exprPosition(node.left.get())});
        m_ok = false;
        return;
    }

    if (auto* id = dynamic_cast<Identifier*>(node.left.get()); id && !isImplicitMember(id->idToken)) {
        const SymbolEntry* symbol = lookup(id->idToken.value);
        if (symbol && symbol->isConst) {
            m_errorHandler->reportError(
                {symbol->isCaptured
                     ? "'" + id->idToken.value + "' was copied into this function, so assigning it wouldn't change the "
                       "original; use a pointer to it"
                     : "Cannot assign to constant '" + id->idToken.value + "'",
                 id->idToken.position});
            m_ok = false;
            return;
        }
    }

    // `list[i] = v` for a class with `operator []=`.
    if (auto* element = dynamic_cast<IndexExpression*>(node.left.get())) {
        ExpressionPtr again; // for `x[i] += v`; copied before it's analyzed
        if (node.isCompound() && repeatable(element->expr.get()) && repeatable(element->index.get()))
            again = std::make_unique<IndexExpression>(cloneExpression(element->expr.get()), element->bracketToken,
                                                      cloneExpression(element->index.get()));
        analyze(element->expr);
        if (!m_ok) return;
        if (isStructType(element->expr->expressionType)) {
            const TypePtr type = element->expr->expressionType;
            if (!hasOperator(type, "operator[]=")) {
                m_errorHandler->reportError({"Class '" + type->typeName() + "' has no 'operator []=', so its elements can't be assigned",
                                             element->bracketToken.position});
                m_ok = false;
                return;
            }
            if (node.isCompound()) { // `x[i] += v` is `x[i] = x[i] + v`
                if (!again) {
                    m_errorHandler->reportError({"'" + node.operatorToken.value + "' on a '" + type->typeName()
                                                     + "' element needs a plain variable and index; put them in variables first",
                                                 node.operatorToken.position});
                    m_ok = false;
                    return;
                }
                Token op = node.operatorToken;
                op.type = compoundOperator(op.type);
                op.value.pop_back();
                node.right = std::make_unique<BinaryOperation>(std::move(again), op, std::move(node.right));
            }
            std::vector<ExpressionPtr> arguments;
            arguments.push_back(std::move(element->index));
            arguments.push_back(std::move(node.right));
            callOperator(&node, std::move(element->expr), "operator[]=", element->bracketToken, std::move(arguments));
            return;
        }
    }
    analyze(node.left);
    if (!m_ok) return;
    if (dynamic_cast<IntegerLiteral*>(node.left.get())) { // `Color.Red = ...`
        m_errorHandler->reportError(
            {"Cannot assign to an enum value", exprPosition(node.left.get())});
        m_ok = false;
        return;
    }
    // Replacing an object with destroy() would skip destroying the old one.
    if (hasDestroy(node.left->expressionType)) {
        m_errorHandler->reportError(
            {"'" + node.left->expressionType->typeName() + "' has destroy(), so it can't be assigned; "
             "make a new variable, or change its fields",
             exprPosition(node.left.get())});
        m_ok = false;
        return;
    }
    if (node.isCompound()) {
        analyzeCompoundAssignment(node);
        return;
    }
    // `a = [1, 2, 3]`: an array literal assigned to a whole array.
    if (auto* literal = dynamic_cast<ArrayList*>(node.right.get())) {
        if (!isArrayType(node.left->expressionType)) {
            m_errorHandler->reportError({"Cannot assign an array literal to a value of type '"
                                             + node.left->expressionType->typeName() + "'",
                                         literal->position});
            m_ok = false;
            return;
        }
        bool saved = m_allowArrayLiteral, savedTarget = m_arrayLiteralHasTarget;
        m_allowArrayLiteral = m_arrayLiteralHasTarget = true;
        analyze(node.right);
        m_allowArrayLiteral = saved;
        m_arrayLiteralHasTarget = savedTarget;
        if (!m_ok) return;
        if (!checkArrayLiteral(*literal, node.left->expressionType, "the array")) return;
    } else {
        TypePtr saved = m_expectedType;
        m_expectedType = node.left->expressionType; // `x = Option.None;`
        analyze(node.right);
        m_expectedType = saved;
    }
    if (!m_ok) return;

    // `p.f() = v`: the member access was a method call.
    if (dynamic_cast<Call*>(node.left.get())) {
        m_errorHandler->reportError(
            {"Cannot assign to the result of a method call", exprPosition(node.left.get())});
        m_ok = false;
        return;
    }

    // `a.size` is analyzed like any member access; it is read-only.
    if (auto* member = dynamic_cast<MemberAccess*>(node.left.get())) {
        if (isArrayType(member->left->expressionType)) {
            m_errorHandler->reportError(
                {"An array's size cannot be assigned", node.operatorToken.position});
            m_ok = false;
            return;
        }
    }

    // Whole arrays are copied; both sizes must be known here (and equal,
    // checked by tryCast below).
    if (isArrayType(node.left->expressionType)) {
        auto sizeOf = [](const TypePtr& t) {
            return isArrayType(t) ? std::static_pointer_cast<const ArrayType>(t)->size : 1;
        };
        if (sizeOf(node.left->expressionType) == 0 || sizeOf(node.right->expressionType) == 0) {
            m_errorHandler->reportError(
                {"Cannot copy an array whose size is only known at run time; give the "
                 "parameter a size ([T, N]) or copy its elements",
                 node.operatorToken.position});
            m_ok = false;
            return;
        }
    }


    if (!tryCast(&node.right, node.left->expressionType)) {
        m_errorHandler->reportError(
            {"Cannot assign expression of type '" + node.right->expressionType->typeName()
                 + "' to variable of type '" + node.left->expressionType->typeName() + "'",
             node.operatorToken.position});
        m_ok = false;
        return;
    }

    node.expressionType = node.left->expressionType;
}

// `obj.f(args)` / `ptr->f(args)`: a call of the method's function with the
// object's address as the hidden first argument. `node.left` is already
// analyzed; the MemberAccess is replaced by the Call (see analyze()).
// A generic class's method is checked (and compiled) once something calls it.
void SemanticAnalyzer::useMethod(const std::string& symbol) {
    if (auto lazy = m_lazyMethods.find(symbol); lazy != m_lazyMethods.end()) {
        m_pendingBodies.push_back(lazy->second);
        m_lazyMethods.erase(lazy);
    }
}

// -- Constructors and destructors ---------------------------------------------

bool SemanticAnalyzer::hasDestroy(const TypePtr& type) const {
    const StructLayout* layout = structLayout(type);
    return layout && !layout->enumInfo && layout->findMethod("destroy");
}

bool SemanticAnalyzer::destroyedByValue(const TypePtr& type, const std::string& what, const Position& at) {
    TypePtr leaf = leafElementType(type);
    if (!hasDestroy(leaf)) return false;
    m_errorHandler->reportError({what + " cannot hold a '" + leaf->typeName()
                                     + "' by value: it has destroy(), which must run exactly once"
                                     + "; use a pointer '(" + leaf->typeName() + ")'",
                                 at});
    m_ok = false;
    return true;
}

// A new object with destroy() must belong to something (a variable, or the
// caller through `return`): a temporary would never be destroyed.
void SemanticAnalyzer::checkNotTemporary(const Expression* made, const TypePtr& type, const Position& at) {
    if (!m_ok || !hasDestroy(type) || made == m_ownedTarget) return;
    m_errorHandler->reportError({"A new '" + type->typeName() + "' must be stored in a variable "
                                     "(let x = ...) so its destroy() runs",
                                 at});
    m_ok = false;
}

// `P(a, b)`: an object of class P with its fields at their initial values,
// then `P.init(&object, a, b)`. Without init(), only `P()` (no arguments).
// `Box(4)` for `class Box<T> { public init(v: T) ... }`: the instance whose
// type parameters match init()'s arguments (`Box<i32>`). The arguments are
// analyzed here. Null (m_ok still true) when init() doesn't tell them all.
Definition* SemanticAnalyzer::inferConstructed(Call& node, GenericDefinition& g) {
    auto* cls = dynamic_cast<ClassDefinition*>(g.templateDefinition.get());
    FunctionDefinition* init = nullptr;
    if (cls)
        for (auto& [definition, access] : cls->definitions)
            if (auto* method = dynamic_cast<FunctionDefinition*>(definition.get());
                method && (method->methodName.empty() ? method->nameToken.value : method->methodName) == "init")
                init = method;
    if (!init) return nullptr;
    if (!arrangeArguments(node.argumentList, init->parameterList, init->methodOf.empty() ? 0 : 1, g.nameToken.value,
                          node.funcToken.position)) {
        m_ok = false;
        return nullptr;
    }
    for (auto& arg : node.argumentList) {
        analyzeArgument(arg->expression);
        if (!m_ok) return nullptr;
    }
    std::map<std::string, TypePtr> bound;
    for (size_t i = 0; i < init->parameterList.size() && i < node.argumentList.size(); i++) {
        if (init->parameterList[i]->nameToken.value == "this") continue;
        if (!unify(g, init->parameterList[i]->type, node.argumentList[i]->expression->expressionType, bound,
                   exprPosition(node.argumentList[i]->expression.get()))) {
            m_ok = false;
            return nullptr;
        }
    }
    std::vector<TypePtr> arguments;
    for (const Token& parameter : g.parameters) {
        auto it = bound.find(parameter.value);
        if (it == bound.end()) {
            m_errorHandler->reportError({"Can't tell what '" + parameter.value + "' is from the arguments of '"
                                             + g.nameToken.value + "(...)'; write " + g.nameToken.value + "::<"
                                             + parameterList(g) + ">(...) with the types",
                                         node.funcToken.position});
            m_ok = false;
            return nullptr;
        }
        arguments.push_back(it->second);
    }
    Definition* instance = instantiate(g, arguments, node.funcToken.position);
    if (!instance) m_ok = false;
    return instance;
}

void SemanticAnalyzer::constructObject(Call& node, ClassDefinition& cls, bool argsAnalyzed) {
    const StructLayout& layout = cls.layout;
    const std::string& name = layout.name;
    if (SymbolIndex* symbols = index()) symbols->refer(node.funcToken.position, symbols->find("c:" + name));
    const bool owned = &node == m_ownedTarget;
    auto literal = std::make_unique<ObjectLiteral>(node.funcToken, std::vector<ObjectLiteralField>{});
    const StructMethod* init = layout.findMethod("init");
    if (!init) {
        if (!node.argumentList.empty()) {
            m_errorHandler->reportError({"Class '" + name + "' has no init(), so '" + name
                                             + "(...)' takes no arguments; give fields with " + name
                                             + " { field: value }",
                                         node.funcToken.position});
            m_ok = false;
            return;
        }
    } else {
        if (init->isPrivate && !canUsePrivate(init->owner)) {
            m_errorHandler->reportError({"init() of class '" + init->owner + "' is private; only its methods can make "
                                             + (init->owner == name ? "one" : "a '" + name + "'"),
                                         node.funcToken.position});
            m_ok = false;
            return;
        }
        auto symbol = m_globalTable.find(init->symbol);
        if (symbol == m_globalTable.end()) { // its declaration failed (already reported)
            m_ok = false;
            return;
        }
        useMethod(init->symbol);
        auto funcType = std::static_pointer_cast<const FunctionType>(symbol->second.type);
        std::vector<TypePtr> params(funcType->parameterTypes.begin() + 1, funcType->parameterTypes.end());
        auto call = std::make_unique<Call>(node.funcToken, std::move(node.argumentList));
        const FunctionDefinition& signature = *m_signatures[init->symbol];
        if (!argsAnalyzed // already, to infer the type arguments
            && !arrangeArguments(call->argumentList, signature.parameterList, 1, name, node.funcToken.position)) {
            m_ok = false;
            return;
        }
        for (size_t i = 0; i < call->argumentList.size() && !argsAnalyzed; i++) {
            analyzeArgument(call->argumentList[i]->expression, i < params.size() ? params[i] : nullptr);
            if (!m_ok) return;
        }
        if (!compareArgsToParams(params, *call, 0, name) || !checkContracts(*call, signature, 0, name)) {
            m_ok = false;
            return;
        }
        call->funcToken.value = init->symbol;
        call->calleeType = std::make_shared<FunctionType>(funcType->returnType, params);
        call->expressionType = funcType->returnType;
        literal->initCall = std::move(call);
    }
    for (const auto& destroy : layout.destroyChain) useMethod(destroy); // they run later
    ExpressionPtr made = std::move(literal);
    analyze(made);
    if (!m_ok) return;
    if (owned) m_ownedTarget = made.get();
    checkNotTemporary(made.get(), made->expressionType, node.funcToken.position);
    if (m_ok) m_replacement = std::move(made);
}

void SemanticAnalyzer::analyzeMethodCall(MemberAccess& node, const StructLayout& layout) {
    auto* call = static_cast<Call*>(node.right.get());
    std::string name = call->funcToken.value;
    if ((name == "init" || name == "destroy") && !layout.enumInfo && layout.findMethod(name)) {
        m_errorHandler->reportError({name == "init"
                                         ? "init() runs when an object is made (" + layout.name + "(...)); it isn't called directly"
                                         : "destroy() runs when the object goes out of scope; it isn't called directly",
                                     call->funcToken.position});
        m_ok = false;
        return;
    }
    if (const StructMethod* generic = layout.findGenericMethod(name)) {
        // The instance for these types becomes a method of the class that
        // declares it, and of this one if that is a parent.
        const std::string owner = generic->owner;
        const bool isPrivate = generic->isPrivate;
        GenericDefinition& g = *m_genericMethods.at(owner + "." + name);
        std::vector<TypePtr> types = call->typeArgs;
        if (types.empty() && !inferTypeArguments(*call, g, types)) { m_ok = false; return; }
        Definition* instance = instantiate(g, types, call->funcToken.position);
        if (!instance) { m_ok = false; return; }
        const std::string instanceName = static_cast<FunctionDefinition*>(instance)->methodName;
        for (const std::string& className : {owner, layout.name}) {
            StructLayout& target = m_userDefinedTypes[className]->layout;
            if (!target.findMethod(instanceName))
                target.methods.push_back({instanceName, instance->getName(), isPrivate, owner});
        }
        call->typeArgs.clear();
        name = instanceName;
    }
    const StructMethod* method = layout.findMethod(name);
    // `button.onClick(x)`: a field holding a function.
    if (const StructField* field = method ? nullptr : layout.find(name); field && isFunctionType(field->type)) {
        call->callee = std::make_unique<MemberAccess>(std::move(node.left), node.operatorToken,
                                                      std::make_unique<Identifier>(call->funcToken));
        callValue(*call, layout.name + "." + name);
        if (m_ok) m_replacement = std::move(node.right);
        return;
    }
    if (!method) {
        std::string message = layout.find(name)
            ? "'" + name + "' is a field of class '" + layout.name + "', not a method"
            : "Class '" + layout.name + "' has no method '" + name + "'";
        m_errorHandler->reportError({message, call->funcToken.position});
        m_ok = false;
        return;
    }
    if (method->isPrivate && !canUsePrivate(method->owner)) {
        m_errorHandler->reportError({"Method '" + name + "' of class '" + method->owner
                                         + "' is private; only its methods can call it",
                                     call->funcToken.position});
        m_ok = false;
        return;
    }
    auto symbol = m_globalTable.find(method->symbol);
    if (symbol == m_globalTable.end()) { // its declaration failed (already reported)
        m_ok = false;
        return;
    }
    useMethod(method->symbol);
    auto funcType = std::static_pointer_cast<const FunctionType>(symbol->second.type);
    referTo(call->funcToken.position, symbol->second.symbolId);
    typeAt(call->funcToken.position, funcType->returnType);

    const FunctionDefinition& signature = *m_signatures[method->symbol];
    if (!arrangeArguments(call->argumentList, signature.parameterList, 1, layout.name + "." + name, call->funcToken.position)) {
        m_ok = false;
        return;
    }
    for (size_t i = 0; i < call->argumentList.size(); i++) {
        analyzeArgument(call->argumentList[i]->expression,
                        i + 1 < funcType->parameterTypes.size() ? funcType->parameterTypes[i + 1] : nullptr);
        if (!m_ok) return;
    }

    // A virtual method runs the version of the object's class, found in its
    // vtable, when the object may be of a class inheriting this one: reached
    // through a pointer (`p->f()`, `f()` inside a method), `@p` or `p[i]`.
    // A variable, field, array element or new object is of exactly its type,
    // so that call goes straight to the function.
    if (method->slot >= 0 && layout.vtableOffset >= 0) {
        Expression* object = node.left.get();
        auto* index = dynamic_cast<IndexExpression*>(object);
        if (node.operatorToken.type == ARROW || dynamic_cast<DereferenceExpression*>(object)
            || (index && index->expr && isPointerType(index->expr->expressionType))) {
            call->virtualSlot = method->slot;
            call->vtableOffset = layout.vtableOffset;
        }
    }

    // The receiver: the object's address, or the pointer itself.
    ExpressionPtr receiver;
    if (node.operatorToken.type == ARROW) {
        receiver = std::move(node.left);
    } else {
        TypePtr objectType = node.left->expressionType;
        Position at = exprPosition(node.left.get());
        receiver = std::make_unique<AddressOfExpression>(std::move(node.left), at);
        receiver->expressionType = std::make_shared<PointerType>(objectType);
    }
    call->argumentList.insert(call->argumentList.begin(),
                              std::make_unique<Argument>("", std::move(receiver)));

    call->funcToken.value = method->symbol;
    call->calleeType = funcType;
    call->expressionType = funcType->returnType;
    checkNotTemporary(&node, funcType->returnType, call->funcToken.position);
    if (!compareArgsToParams(funcType->parameterTypes, *call, 1, layout.name + "." + name)
        // An override may accept more than the parent's `where` says.
        || (call->virtualSlot < 0 && !checkContracts(*call, signature, 1, layout.name + "." + name))) {
        m_ok = false;
        return;
    }
    freeTemporaries(*call, method->symbol);
    m_replacement = std::move(node.right);
}

void SemanticAnalyzer::visit(ObjectLiteral& node) {
    if (!canUseInternal(node.classToken.value, node.classToken.position)) return;
    // `List::<i64> { }`: an instance of a generic class.
    if (auto g = m_genericTypes.find(node.classToken.value); g != m_genericTypes.end()) {
        if (node.typeArgs.empty()) {
            m_errorHandler->reportError({"'" + node.classToken.value + "' is generic: write "
                                             + node.classToken.value + "::<" + parameterList(*g->second) + "> { ... }",
                                         node.classToken.position});
            m_ok = false;
            return;
        }
        Definition* instance = instantiate(*g->second, node.typeArgs, node.classToken.position);
        if (!instance) { m_ok = false; return; }
        node.classToken.value = instance->getName();
        node.typeArgs.clear();
    }
    auto cls = m_userDefinedTypes.find(node.classToken.value);
    if (cls == m_userDefinedTypes.end()) {
        m_errorHandler->reportError({"Unknown class '" + node.classToken.value + "'",
                                     node.classToken.position});
        m_ok = false;
        return;
    }
    const StructLayout& layout = cls->second->layout;
    if (SymbolIndex* symbols = index()) symbols->refer(node.classToken.position, symbols->find("c:" + layout.name));
    std::vector<std::pair<std::string, Position>> seen;
    for (auto& given : node.fields) {
        const std::string& name = given.name.value;
        const StructField* field = layout.find(name);
        if (!field) {
            std::string message = layout.findMethod(name)
                ? "'" + name + "' is a method of class '" + layout.name + "', not a field"
                : "Class '" + layout.name + "' has no field '" + name + "'";
            m_errorHandler->reportError({message, given.name.position});
            m_ok = false;
            return;
        }
        if (field->isPrivate && !canUsePrivate(field->owner)) {
            m_errorHandler->reportError({"Field '" + name + "' of class '" + field->owner
                                             + "' is private; only its methods can use it",
                                         given.name.position});
            m_ok = false;
            return;
        }
        auto first = std::find_if(seen.begin(), seen.end(),
                                  [&](const auto& s) { return s.first == name; });
        if (first != seen.end()) {
            m_errorHandler->reportError({"Field '" + name + "' is given twice", given.name.position,
                                         {{"'" + name + "' was first given here", first->second}}});
            m_ok = false;
            return;
        }
        seen.emplace_back(name, given.name.position);

        Position at = exprPosition(given.value.get());
        if (auto* literal = dynamic_cast<ArrayList*>(given.value.get())) {
            if (!isArrayType(field->type)) {
                m_errorHandler->reportError({"Field '" + name + "' of type '" + field->type->typeName()
                                                 + "' cannot take an array literal",
                                             literal->position});
                m_ok = false;
                return;
            }
            bool saved = m_allowArrayLiteral, savedTarget = m_arrayLiteralHasTarget;
            m_allowArrayLiteral = m_arrayLiteralHasTarget = true;
            analyze(given.value);
            m_allowArrayLiteral = saved;
            m_arrayLiteralHasTarget = savedTarget;
            if (!m_ok) return;
            if (!checkArrayLiteral(*literal, field->type, name)) return;
        } else {
            analyze(given.value);
            if (!m_ok) return;
            if (!tryCast(&given.value, field->type)) {
                m_errorHandler->reportError({"Field '" + name + "' of class '" + layout.name
                                                 + "' is '" + field->type->typeName() + "', got '"
                                                 + given.value->expressionType->typeName() + "'",
                                             at.sourceFilePath.empty() ? given.name.position : at});
                m_ok = false;
                return;
            }
        }
        given.offset = field->offset;
        given.type = field->type;
        if (SymbolIndex* symbols = index())
            symbols->refer(given.name.position, symbols->find("f:" + field->owner + "." + name));
    }
    node.expressionType = std::make_shared<UserDefinedType>(layout.name, &layout);
}

// The binary operator of a compound assignment: `+=` -> `+`.
static TokenType compoundOperator(TokenType t) {
    switch (t) {
    case PLUS_EQUAL: return PLUS;
    case MINUS_EQUAL: return MINUS;
    case STAR_EQUAL: return STAR;
    case SLASH_EQUAL: return SLASH;
    case PERCENT_EQUAL: return PERCENT;
    case AMPERSAND_EQUAL: return AMPERSAND;
    case PIPE_EQUAL: return PIPE;
    case CAP_EQUAL: return CAP;
    case LESS_LESS_EQUAL: return LESS_LESS;
    case GREATER_GREATER_EQUAL: return GREATER_GREATER;
    default: return NO_TYPE;
    }
}

// `x op= y` is `x = x op y` with `x` evaluated once: the right side becomes
// the binary operation on a CompoundValue (x's current value), checked like
// any other, then converted back to x's type. `node.left` is analyzed.
void SemanticAnalyzer::analyzeCompoundAssignment(Assignment& node) {
    if (dynamic_cast<Call*>(node.left.get())) {
        m_errorHandler->reportError(
            {"Cannot assign to the result of a method call", exprPosition(node.left.get())});
        m_ok = false;
        return;
    }
    if (auto* member = dynamic_cast<MemberAccess*>(node.left.get());
        member && isArrayType(member->left->expressionType)) {
        m_errorHandler->reportError(
            {"An array's size cannot be assigned", node.operatorToken.position});
        m_ok = false;
        return;
    }
    const TypePtr target = node.left->expressionType;
    std::string symbol = node.operatorToken.value.substr(0, node.operatorToken.value.size() - 1);
    Token op{compoundOperator(node.operatorToken.type), symbol, node.operatorToken.position};

    auto current = std::make_unique<CompoundValue>(node.left.get());
    current->expressionType = target;
    ExpressionPtr value = std::make_unique<BinaryOperation>(std::move(current), op, std::move(node.right));
    analyze(value);
    if (!m_ok) return;
    if (!tryCast(&value, target)) {
        m_errorHandler->reportError({"Cannot use '" + node.operatorToken.value + "' on '"
                                         + target->typeName() + "': the result is '"
                                         + value->expressionType->typeName() + "'",
                                     node.operatorToken.position});
        m_ok = false;
        return;
    }
    node.right = std::move(value);
    node.expressionType = target;
}

void SemanticAnalyzer::visit(CompoundValue& node) {
    (void)node; // its type was set when it was made
}

void SemanticAnalyzer::visit(MemberAccess& node) {
    if (auto* id = dynamic_cast<Identifier*>(node.left.get()); id && id->idToken.type == SUPER) {
        analyzeSuperCall(node);
        return;
    }
    // `Color.Red`: an enum's value (unless a variable hides the enum's name).
    if (auto* id = dynamic_cast<Identifier*>(node.left.get());
        id && findNameLocal(id->idToken) < 0 && !findNameGlobal(id->idToken)) {
        if (!isImplicitMember(id->idToken) && !canUseInternal(id->idToken.value, id->idToken.position)) return;
        if (auto e = m_enums.find(id->idToken.value); e != m_enums.end()) {
            analyzeEnumValue(node, *e->second);
            return;
        }
        if (auto g = m_genericTypes.find(id->idToken.value);
            g != m_genericTypes.end() && g->second->kind == GenericDefinition::Kind::Enum) {
            analyzeGenericEnumValue(node, *g->second);
            return;
        }
    }
    if (!hasMembers(node.left.get())) {
        m_errorHandler->reportError(
            {"Cannot access member of non-lvalues", node.operatorToken.position});
        m_ok = false;
        return;
    }
    if (!isLvalue(node.right.get())) {
        m_errorHandler->reportError(
            {"Non-lvalues are not valid members of lvalues", node.operatorToken.position});
        m_ok = false;
        return;
    }
    analyze(node.left);
    if (!m_ok) return;

    // Arrays have one member: `.size`, the number of elements (i64).
    if (isArrayType(node.left->expressionType)) {
        auto* member = dynamic_cast<Identifier*>(node.right.get());
        if (!member || member->idToken.value != "size" || node.operatorToken.type != DOT) {
            m_errorHandler->reportError(
                {"Arrays have one member, '.size'", exprPosition(node.right.get())});
            m_ok = false;
            return;
        }
        node.expressionType = fundamental(BasicType::I64);
        typeAt(member->idToken.position, node.expressionType);
        return;
    }

    // Class fields: `object.field`, or `pointer->field` through a pointer.
    const TypePtr& leftType = node.left->expressionType;
    bool arrow = node.operatorToken.type == ARROW;
    const StructLayout* layout = nullptr;
    if (!arrow && isStructType(leftType)) {
        layout = structLayout(leftType);
    } else if (arrow && isPointerType(leftType)) {
        layout = structLayout(std::static_pointer_cast<const PointerType>(leftType)->pointingType);
    }

    if (!layout) {
        std::string message;
        if (!arrow && isPointerType(leftType)
            && structLayout(std::static_pointer_cast<const PointerType>(leftType)->pointingType))
            message = "'" + leftType->typeName() + "' is a pointer; use '->' to reach its members";
        else if (arrow && isStructType(leftType))
            message = "'" + leftType->typeName() + "' is not a pointer; use '.' to reach its members";
        else
            message = "Type '" + leftType->typeName() + "' has no members";
        m_errorHandler->reportError({message, node.operatorToken.position});
        m_ok = false;
        return;
    }

    if (layout->enumInfo) { // an enum value: only `.extract(Variant)`
        analyzeExtract(node, *layout->enumInfo);
        return;
    }
    if (dynamic_cast<Call*>(node.right.get())) {
        analyzeMethodCall(node, *layout);
        return;
    }

    auto* member = dynamic_cast<Identifier*>(node.right.get());
    if (!member) {
        m_errorHandler->reportError({"Expected a field name after '" + node.operatorToken.value + "'",
                                     exprPosition(node.right.get())});
        m_ok = false;
        return;
    }
    const StructField* field = layout->find(member->idToken.value);
    if (!field) {
        m_errorHandler->reportError({"Class '" + layout->name + "' has no field '"
                                         + member->idToken.value + "'",
                                     member->idToken.position});
        m_ok = false;
        return;
    }
    if (field->isPrivate && !canUsePrivate(field->owner)) {
        m_errorHandler->reportError({"Field '" + field->name + "' of class '" + field->owner
                                         + "' is private; only its methods can use it",
                                     member->idToken.position});
        m_ok = false;
        return;
    }
    node.expressionType = field->type;
    node.fieldOffset = field->offset;
    if (SymbolIndex* symbols = index()) {
        symbols->refer(member->idToken.position, symbols->find("f:" + field->owner + "." + field->name));
        typeAt(member->idToken.position, field->type);
    }
}

// `type(x)`: an explicit conversion. Allowed:
//   integer <-> integer (wraps or sign-extends), bool <-> integer (an
//   integer is true when not 0), pointer -> bool, pointer -> i64 / u64 (its
//   address), enum <-> integer (an integer to an enum is not checked: it can
//   make a value outside the enum), and any type to itself.
void SemanticAnalyzer::visit(CastExpression& node) {
    analyze(node.expr);
    if (!m_ok || !node.isExplicit) return;
    const TypePtr from = node.expr->expressionType;
    const TypePtr& to = node.target;
    auto integer = [](const TypePtr& t) { return (bool)isNumType(t); };
    bool allowed = sameType(from, to)
        || (integer(from) && integer(to))
        || (isArithmeticType(from) && isFloatType(to))  // to a float
        || (isFloatType(from) && integer(to))           // a float toward zero
        || (isBoolType(to) && (integer(from) || isPointerType(from)))
        || (isBoolType(from) && integer(to))
        || (isPointerType(from) && typeSize(to) == Size::QWord && integer(to))
        || (isEnumType(from) && integer(to))
        || (integer(from) && isEnumType(to));
    // Units don't scale by themselves: metres to kilometres is a division.
    if (allowed && !unitOf(from).empty() && !unitOf(to).empty() && unitOf(from) != unitOf(to)) {
        m_errorHandler->reportError({"Cannot convert '" + from->typeName() + "' to '" + to->typeName()
                                         + "': a conversion doesn't scale the number; multiply or divide by a constant "
                                           "with the unit '" + unitName(unitOf(to)) + "' per '" + unitName(unitOf(from)) + "'",
                                     node.position});
        m_ok = false;
        return;
    }
    if (!allowed) {
        m_errorHandler->reportError({"Cannot convert '" + from->typeName() + "' to '" + to->typeName() + "'",
                                     node.position});
        m_ok = false;
        return;
    }
    node.expressionType = to;
}

void SemanticAnalyzer::visit(DereferenceExpression& node) {
    analyze(node.expr);
    if (!m_ok) return;

    if (node.expr->expressionType->typeInfo() != TypeInfo::Pointer) {
        m_errorHandler->reportError(
            {"Expected pointer type for dereferencing, got '"
                 + node.expr->expressionType->typeName() + "'",
             node.position});
        m_ok = false;
        return;
    }
    node.expressionType = std::static_pointer_cast<const PointerType>(node.expr->expressionType)
                              ->pointingType;
}

void SemanticAnalyzer::visit(AddressOfExpression& node) {
    // Checked before analysis, which renames parameter identifiers.
    if (auto* id = dynamic_cast<Identifier*>(node.expr.get())) {
        const SymbolEntry* symbol = lookup(id->idToken.value);
        if (symbol && symbol->isArrayParameter) {
            m_errorHandler->reportError(
                {std::string("Cannot take the address of ") + (symbol->isVariable ? "slice '" : "array parameter '")
                     + id->idToken.value + "'; use &" + id->idToken.value + "[0] for its first element",
                 id->idToken.position});
            m_ok = false;
            return;
        }
    }

    m_keepName = dynamic_cast<Identifier*>(node.expr.get()) != nullptr;
    analyze(node.expr);
    m_keepName = false;
    if (!m_ok) return;
    if (auto* id = dynamic_cast<Identifier*>(node.expr.get()); id && id->isFunction) {
        m_errorHandler->reportError({"A function's name is already its value; write '" + id->idToken.value + "' without '&'",
                                     node.position});
        m_ok = false;
        return;
    }

    if (auto* member = dynamic_cast<MemberAccess*>(node.expr.get());
        member && isArrayType(member->left->expressionType)) {
        m_errorHandler->reportError(
            {"Cannot take the address of an array's '.size'", exprPosition(node.expr.get())});
        m_ok = false;
        return;
    }

    node.expressionType = std::make_shared<PointerType>(node.expr->expressionType);
    if (!isAddressable(node.expr.get())) {
        m_errorHandler->reportError(
            {"Can only take the address of a variable", exprPosition(node.expr.get())});
        m_ok = false;
    }
}

void SemanticAnalyzer::visit(IndexExpression& node) {
    analyze(node.expr);
    analyze(node.index);
    if (!m_ok) return;

    const TypePtr base = node.expr->expressionType;
    if (hasOperator(base, "operator[]")) {
        std::vector<ExpressionPtr> arguments;
        arguments.push_back(std::move(node.index));
        callOperator(&node, std::move(node.expr), "operator[]", node.bracketToken, std::move(arguments));
        return;
    }
    TypePtr element;
    if (isArrayType(base)) {
        element = std::static_pointer_cast<const ArrayType>(base)->arrayType;
    } else if (isFundamental(base, BasicType::String)) {
        element = fundamental(BasicType::U8); // a string's bytes
    } else if (isPointerType(base)
               && !isFundamental(std::static_pointer_cast<const PointerType>(base)->pointingType,
                                 BasicType::Null)) {
        element = std::static_pointer_cast<const PointerType>(base)->pointingType;
    } else {
        m_errorHandler->reportError({"Cannot index a value of type '" + base->typeName()
                                         + "'; only arrays and pointers can be indexed",
                                     node.bracketToken.position});
        m_ok = false;
        return;
    }

    if (isEnumType(node.index->expressionType)) // `names[Color.Red]`
        cast(&node.index, fundamental(BasicType::I32));
    if (!(bool)isNumType(node.index->expressionType)) {
        m_errorHandler->reportError({"Array index must be an integer, got '"
                                         + node.index->expressionType->typeName() + "'",
                                     exprPosition(node.index.get())});
        m_ok = false;
        return;
    }

    // Catch constant out-of-range indexes on arrays of known size.
    int64_t constantIndex = 0;
    if (isArrayType(base) && evalConstant(node.index.get(), constantIndex)) {
        size_t size = std::static_pointer_cast<const ArrayType>(base)->size;
        if (size > 0 && (constantIndex < 0 || (uint64_t)constantIndex >= size)) {
            m_errorHandler->reportError(
                {"Index " + std::to_string(constantIndex) + " is out of bounds for an array of "
                     + std::to_string(size) + " elements",
                 exprPosition(node.index.get())});
            m_ok = false;
            return;
        }
    }

    // Addresses are computed in 64 bits.
    if (!isFundamental(node.index->expressionType, BasicType::I64))
        cast(&node.index, fundamental(BasicType::I64));
    node.expressionType = element;
}

// -- Statements -------------------------------------------------------------

void SemanticAnalyzer::visit(NullStatement& node) { (void)node; }

void SemanticAnalyzer::visit(CompoundStatement& node) {
    pushScope();
    for (auto& s : node.statements) {
        m_deferAllowed = dynamic_cast<DeferStatement*>(s.get()) != nullptr;
        analyze(s);
        if (!m_ok) {
            popScope();
            return;
        }
    }
    popScope();
}

// Conditions must be numbers or pointers; codegen compares them against 0.
bool checkCondition(Expression* condition, ErrorHandler* errorHandler) {
    if (isScalarType(condition->expressionType)) return true;
    errorHandler->reportError({"Condition must be a bool, a number or a pointer, got '"
                                   + condition->expressionType->typeName() + "'",
                               exprPosition(condition)});
    return false;
}

void SemanticAnalyzer::visit(IfStatement& node) {
    analyze(node.condition);
    if (!m_ok) return;
    if (!checkCondition(node.condition.get(), m_errorHandler)) { m_ok = false; return; }
    analyze(node.ifBody);
    if (node.elseBody) analyze(node.elseBody);
}

// `match subject { values => body ... }`: the subject is an integer, bool
// or enum; each value is a constant of its type, matched at most once.
void SemanticAnalyzer::visit(MatchStatement& node) {
    analyze(node.subject);
    if (!m_ok) return;
    const TypePtr type = node.subject->expressionType;
    // An enum's arms may name its values alone: `Red =>` for `Color.Red =>`.
    const EnumInfo* info = isEnumType(type) ? std::static_pointer_cast<const EnumType>(type)->info
                         : structLayout(type) ? structLayout(type)->enumInfo : nullptr;
    node.onTag = structLayout(type) && info;
    if (!(bool)isNumType(type) && !isBoolType(type) && !info) {
        m_errorHandler->reportError({"Can only match integers, bools and enums, got '" + type->typeName() + "'",
                                     exprPosition(node.subject.get())});
        m_ok = false;
        return;
    }

    std::map<int64_t, Position> seen;
    bool hasElse = false;
    for (size_t a = 0; a < node.arms.size(); a++) {
        MatchArm& arm = node.arms[a];
        if (arm.isElse) {
            if (hasElse || a + 1 != node.arms.size()) {
                m_errorHandler->reportError({hasElse ? "A match can have only one 'else'"
                                                     : "'else' must be the last arm of a match",
                                             arm.position});
                m_ok = false;
                return;
            }
            hasElse = true;
        }
        for (auto& value : arm.values) {
            Position at = exprPosition(value.get());
            int64_t constant = 0;
            bool named = false; // a variant's name: no further checks needed
            // `Some(x) =>`: x is what the variant carries.
            if (auto* call = node.onTag ? variantCall(value) : nullptr) {
                if (!bindVariant(node, arm, value, *call, *info)) { m_ok = false; return; }
                at = exprPosition(value.get());
            }
            if (int64_t variant = info ? variantOf(value.get(), *info) : -1; variant >= 0) {
                constant = info->values[(size_t)variant].second;
                named = true;
            } else if (node.onTag) {
                m_errorHandler->reportError({"Expected a variant of '" + info->name + "'", at});
                m_ok = false;
                return;
            } else {
                analyze(value);
                if (!m_ok) return;
                bool fits = isEnumType(type) ? sameType(value->expressionType, type)
                                             : !isEnumType(value->expressionType) && tryCast(&value, type);
                if (!fits) {
                    m_errorHandler->reportError({"Expected a value of type '" + type->typeName() + "', got '"
                                                     + value->expressionType->typeName() + "'",
                                                 at});
                    m_ok = false;
                    return;
                }
            }
            if (!named && !evalConstant(value.get(), constant)) {
                m_errorHandler->reportError({"Match values must be constants", at});
                m_ok = false;
                return;
            }
            if (auto first = seen.find(constant); first != seen.end()) {
                m_errorHandler->reportError({"This value is already matched", at,
                                             {{"It was first matched here", first->second}}});
                m_ok = false;
                return;
            }
            seen.emplace(constant, at);
            arm.constants.push_back(constant);
        }
        pushScope();
        if (auto* bound = static_cast<VariableDefinition*>(arm.binding.get())) declareLocal(*bound);
        if (m_ok) analyze(arm.body);
        popScope();
        if (!m_ok) return;
    }

    // Values left out: every value of an enum, or both bools.
    node.exhaustive = hasElse;
    if (!hasElse && info) {
        std::string missing;
        size_t count = 0;
        for (const auto& [name, value] : info->values)
            if (!seen.count(value)) {
                missing += (count++ ? ", " : "") + info->name + "." + name;
            }
        if (count)
            m_errorHandler->reportWarning({"This match doesn't handle " + missing
                                               + "; add arms or an 'else'",
                                           node.keyword.position});
        node.exhaustive = count == 0;
    } else if (!hasElse && isBoolType(type)) {
        node.exhaustive = seen.count(0) && seen.count(1);
    }
}

void SemanticAnalyzer::visit(LoopStatement& node) {
    m_loopStack.push_back(m_loopIndex++);
    analyze(node.loopBody);
    m_loopStack.pop_back();
}

void SemanticAnalyzer::visit(WhileStatement& node) {
    m_loopStack.push_back(m_loopIndex++);
    analyze(node.condition);
    if (m_ok && !checkCondition(node.condition.get(), m_errorHandler)) m_ok = false;
    analyze(node.loopBody);
    m_loopStack.pop_back();
}

void SemanticAnalyzer::visit(BreakStatement& node) {
    if (m_loopStack.empty()) {
        m_errorHandler->reportError(
            {"Cannot use break outside of a loop", node.token.position});
        m_ok = false;
        return;
    }
    node.loopIndex = m_loopStack.back();
}

void SemanticAnalyzer::visit(ContinueStatement& node) {
    if (m_loopStack.empty()) {
        m_errorHandler->reportError(
            {"Cannot use continue outside of a loop", node.token.position});
        m_ok = false;
        return;
    }
    node.loopIndex = m_loopStack.back();
}

void SemanticAnalyzer::visit(ExpressionStatement& node) {
    if (!isSideEffecting(node.expression.get())) {
        m_errorHandler->reportWarning({"Unused expression", node.expressionPos});
    }
    analyze(node.expression);
}

void SemanticAnalyzer::visit(ReturnStatement& node) {
    if (!m_currentFunction) {
        m_errorHandler->reportError(
            {"Cannot use return outside of a function body", node.token.position});
        m_ok = false;
        return;
    }

    if (m_inDefer) {
        m_errorHandler->reportError({"'return' can't be used in a 'defer': the block is already ending", node.token.position});
        m_ok = false;
        return;
    }
    // A lambda without a return type gets the type of its first `return`.
    if (m_inferReturn && node.expression) {
        const Expression* savedOwned = m_ownedTarget;
        m_ownedTarget = node.expression.get();
        analyze(node.expression);
        m_ownedTarget = savedOwned;
        if (!m_ok) return;
        const TypePtr type = node.expression->expressionType;
        if (isArrayType(type)) {
            m_errorHandler->reportError({"Functions cannot return arrays; return a pointer instead", node.token.position});
            m_ok = false;
            return;
        }
        m_currentFunction = std::make_shared<FunctionType>(type, m_currentFunction->parameterTypes);
        m_inferReturn = false;
        if (isFundamental(type, BasicType::Null)) return; // `=> println(x)`
    }
    const bool returnsNothing = isFundamental(m_currentFunction->returnType, BasicType::Null)
                             || isFundamental(m_currentFunction->returnType, BasicType::None);

    // `return;` is only valid where there is nothing to return.
    if (!node.expression) {
        if (!returnsNothing && !m_inTopLevelMain) {
            m_errorHandler->reportError(
                {m_currentFunctionLabel + " must return a value of type '"
                     + m_currentFunction->returnType->typeName() + "'",
                 node.token.position});
            m_ok = false;
        }
        return;
    }

    {
        TypePtr saved = m_expectedType;
        const Expression* savedOwned = m_ownedTarget;
        m_expectedType = m_currentFunction->returnType; // `return Option.None;`
        m_ownedTarget = node.expression.get();          // a new object goes to the caller
        analyze(node.expression);
        m_expectedType = saved;
        m_ownedTarget = savedOwned;
    }
    if (!m_ok) return;
    // An object with destroy(): a new one, or a local that moves to the caller.
    if (hasDestroy(node.expression->expressionType)
        && !dynamic_cast<ObjectLiteral*>(node.expression.get())
        && !dynamic_cast<Call*>(node.expression.get())) {
        // A name here is a local: globals and parameters can't hold such objects.
        if (auto* local = dynamic_cast<Identifier*>(node.expression.get())) {
            node.movedLocal = local->idToken.value; // its unique name (see visit(Identifier))
        } else {
            m_errorHandler->reportError(
                {"'" + node.expression->expressionType->typeName() + "' has destroy(), so it can't be copied; "
                 "return a local variable (it moves to the caller) or a new one",
                 exprPosition(node.expression.get())});
            m_ok = false;
            return;
        }
    }

    Position valuePos = exprPosition(node.expression.get());
    if (returnsNothing) {
        m_errorHandler->reportError(
            {m_currentFunctionLabel + " has no return type, so it cannot return a value; "
             + std::string(m_inTest ? "write `return;` to end it early"
                                    : "write `return;` or give it a return type")
             + std::string(m_inFileCode ? " (in its `expects(...): type`)" : ""),
             valuePos.sourceFilePath.empty() ? node.token.position : valuePos});
        m_ok = false;
        return;
    }
    if (!tryCast(&node.expression, m_currentFunction->returnType)) {
        m_errorHandler->reportError(
            {"Cannot return type '" + node.expression->expressionType->typeName()
                 + "' from a function which returns type '"
                 + m_currentFunction->returnType->typeName() + "'",
             valuePos.sourceFilePath.empty() ? node.token.position : valuePos});
        m_ok = false;
    }
}

// -- Definitions -------------------------------------------------------------

bool SemanticAnalyzer::analyzeParameters(const ParameterList& paramList) {
    // Source names and positions (nameToken.value is renamed below).
    std::vector<std::pair<std::string, Position>> seen;
    for (const auto& parameter : paramList) {
        if (findNameGlobal(parameter->nameToken) && !m_libraryFiles.count(parameter->nameToken.position.sourceFilePath))
            m_errorHandler->reportWarning(
                {"Parameter '" + parameter->nameToken.value + "' shadows a global name",
                 parameter->nameToken.position});
        auto first = std::find_if(seen.begin(), seen.end(), [&](const auto& s) {
            return s.first == parameter->nameToken.value;
        });
        if (first != seen.end()) {
            m_errorHandler->reportError(
                {"Parameter '" + parameter->nameToken.value + "' is already defined",
                 parameter->nameToken.position,
                 {{"'" + parameter->nameToken.value + "' was first defined here",
                   first->second}}});
            return false;
        }
        seen.emplace_back(parameter->nameToken.value, parameter->nameToken.position);
        std::string newName = createUnique(parameter->nameToken.value);
        SymbolEntry entry{newName, parameter->type, false, isArrayType(parameter->type),
                          parameter->nameToken.position};
        if (parameter->nameToken.value != "this" && index()) {
            SymbolDefinition symbol{"parameter", parameter->nameToken.value,
                                    parameter->type ? parameter->type->typeName() : ""};
            symbol.position = parameter->nameToken.position;
            entry.symbolId = record("", symbol);
        }
        topScope()[parameter->nameToken.value] = entry;
        parameter->nameToken.value = newName;
    }
    return true;
}

// A child's init() runs its parent's first: `super.init(args);` as its first
// statement, or, when the parent's init() takes no arguments, a call added
// in front. (A child without its own init() is made with its parent's.)
void SemanticAnalyzer::chainInit(FunctionDefinition& init) {
    const StructLayout* parent = m_currentClass->parent;
    const StructMethod* parentInit = parent ? parent->findMethod("init") : nullptr;
    if (!parentInit) return;

    // The body as a block, so a statement can go first.
    auto* body = dynamic_cast<CompoundStatement*>(init.functionBody.get());
    if (!body) {
        StatementList statements;
        if (init.functionBody) statements.push_back(std::move(init.functionBody));
        init.functionBody = std::make_unique<CompoundStatement>(std::move(statements));
        body = static_cast<CompoundStatement*>(init.functionBody.get());
    }
    auto isSuperInit = [](Statement* s) -> MemberAccess* {
        auto* statement = dynamic_cast<ExpressionStatement*>(s);
        auto* access = statement ? dynamic_cast<MemberAccess*>(statement->expression.get()) : nullptr;
        auto* left = access ? dynamic_cast<Identifier*>(access->left.get()) : nullptr;
        auto* call = access ? dynamic_cast<Call*>(access->right.get()) : nullptr;
        return left && left->idToken.type == SUPER && call && call->funcToken.value == "init" ? access : nullptr;
    };
    if (!body->statements.empty()) {
        if (MemberAccess* first = isSuperInit(body->statements.front().get())) {
            m_allowedSuperInit = first;
            return;
        }
    }

    auto parentType = m_globalTable.find(parentInit->symbol);
    if (parentType == m_globalTable.end()) return; // its declaration failed (already reported)
    const ParameterList& parameters = m_signatures[parentInit->symbol]->parameterList;
    if (std::any_of(parameters.begin() + 1, parameters.end(), // after `this`
                    [](const auto& p) { return !p->defaultValue; })) {
        std::vector<Note> notes;
        Position where = memberPosition(parentInit->owner, "init");
        if (!where.sourceFilePath.empty()) notes.push_back({"'" + parentInit->symbol + "' is defined here", where});
        m_errorHandler->reportError({"init() of class '" + m_currentClass->name + "' must start with super.init(...): '"
                                         + parentInit->symbol + "' takes arguments",
                                     init.nameToken.position, notes});
        m_ok = false;
        return;
    }
    // `super.init();` in front.
    const Position& at = init.nameToken.position;
    auto access = std::make_unique<MemberAccess>(
        std::make_unique<Identifier>(Token{SUPER, "super", at}), Token{DOT, ".", at},
        std::make_unique<Call>(Token{IDENTIFIER, "init", at}, ArgumentList{}));
    m_allowedSuperInit = access.get();
    body->statements.insert(body->statements.begin(),
                            std::make_unique<ExpressionStatement>(std::move(access), at));
}

// `super.f(args)`: the parent's f (whatever version the parent has, its own
// or inherited), called directly on `this`. Not virtual: `super.area()`
// inside an override of `area` runs the parent's, not itself.
void SemanticAnalyzer::analyzeSuperCall(MemberAccess& node) {
    const Position& at = static_cast<Identifier*>(node.left.get())->idToken.position;
    auto* call = dynamic_cast<Call*>(node.right.get());
    auto fail = [&](const std::string& message, const Position& where) {
        m_errorHandler->reportError({message, where});
        m_ok = false;
    };
    if (node.operatorToken.type != DOT || !call)
        return fail("'super' only calls the parent's methods: super.method(...)", at);
    if (!m_currentClass || !m_currentClass->parent)
        return fail("'super' can only be used in the methods of a class that inherits from another", at);
    const StructLayout& parent = *m_currentClass->parent;
    const std::string name = call->funcToken.value;
    const Position& namePos = call->funcToken.position;
    if (name == "destroy")
        return fail("A parent's destroy() runs by itself after the child's; it isn't called with super", namePos);
    const StructMethod* method = parent.findMethod(name);
    if (parent.findGenericMethod(name))
        return fail("'" + name + "' has type parameters, so no class can override it: call it without 'super'", namePos);
    if (name == "init") {
        if (!method) return fail("Class '" + parent.name + "' has no init() to call", namePos);
        if (&node != m_allowedSuperInit)
            return fail("super.init(...) can only be the first statement of init()", namePos);
    }
    if (!method)
        return fail(parent.find(name) ? "'" + name + "' is a field of class '" + parent.name + "', not a method"
                                      : "Class '" + parent.name + "' has no method '" + name + "'",
                    namePos);
    if (method->isPrivate && !canUsePrivate(method->owner))
        return fail("Method '" + name + "' of class '" + method->owner + "' is private; only its methods can call it",
                    namePos);
    auto symbol = m_globalTable.find(method->symbol);
    if (symbol == m_globalTable.end()) { // its declaration failed (already reported)
        m_ok = false;
        return;
    }
    useMethod(method->symbol);
    auto funcType = std::static_pointer_cast<const FunctionType>(symbol->second.type);
    referTo(namePos, symbol->second.symbolId);
    typeAt(namePos, funcType->returnType);
    const FunctionDefinition& signature = *m_signatures[method->symbol];
    const auto& types = funcType->parameterTypes;
    if (!arrangeArguments(call->argumentList, signature.parameterList, 1, parent.name + "." + name, namePos)) {
        m_ok = false;
        return;
    }
    for (size_t i = 0; i < call->argumentList.size(); i++) {
        analyzeArgument(call->argumentList[i]->expression, i + 1 < types.size() ? types[i + 1] : nullptr);
        if (!m_ok) return;
    }
    ExpressionPtr receiver = std::make_unique<Identifier>(Token{THIS, "this", at});
    analyze(receiver);
    if (!m_ok) return;
    call->argumentList.insert(call->argumentList.begin(), std::make_unique<Argument>("", std::move(receiver)));
    call->funcToken.value = method->symbol;
    call->calleeType = funcType;
    call->expressionType = funcType->returnType;
    checkNotTemporary(&node, funcType->returnType, namePos);
    if (!compareArgsToParams(funcType->parameterTypes, *call, 1, parent.name + "." + name)
        || !checkContracts(*call, signature, 1, parent.name + "." + name)) {
        m_ok = false;
        return;
    }
    freeTemporaries(*call, method->symbol);
    m_replacement = std::move(node.right);
}

void SemanticAnalyzer::visit(FunctionDefinition& node) {
    // The signature was registered by declareFunctions() in pass 1. If it is
    // missing, declaring it failed and the error was already reported.
    if (!findNameGlobal(node.nameToken)) {
        m_ok = false;
        return;
    }

    checkDefaults(node);
    if (!m_ok) return;
    addContracts(node);
    if (!m_ok) return;
    pushScope();
    m_functionNode = &node;

    if (!analyzeParameters(node.parameterList)) {
        m_ok = false;
        popScope();
        return;
    }

    // External functions have no body to check.
    if (m_saveMode) {
        popScope();
        return;
    }

    m_currentFunction =
        std::static_pointer_cast<const FunctionType>(m_globalTable[node.nameToken.value].type);
    m_currentFunctionLabel = !node.methodOf.empty()
        ? "Method '" + node.methodName + "' of class '" + node.methodOf + "'"
        : !node.testName.empty()
        ? "Test '" + node.testName + "'"
        : node.topLevelOf.empty()
        ? "Function '" + node.nameToken.value + "'"
        : "The code of '" + node.topLevelOf.filename().string() + "'";
    // In a method: `this` can't be reassigned, and private members of its
    // class are accessible.
    m_currentClass = nullptr;
    if (!node.methodOf.empty()) {
        topScope()["this"].isConst = true;
        m_currentClass = &m_userDefinedTypes[node.methodOf]->layout;
    }
    m_inFileCode = !node.topLevelOf.empty();
    m_inTest = !node.testName.empty();
    m_inTopLevelMain = m_inFileCode && node.nameToken.value == "main";
    m_allowedSuperInit = nullptr;
    if (m_currentClass && node.methodName == "init") chainInit(node);
    if (!m_ok) {
        m_currentFunction = nullptr;
        m_currentClass = nullptr;
        popScope();
        return;
    }
    analyze(node.functionBody);
    m_allowedSuperInit = nullptr;

    // A function with a return type must not fall off its end (the main
    // file's code may: it exits with 0).
    if (m_ok && !m_inTopLevelMain && !isFundamental(node.returnType, BasicType::Null)
        && !alwaysReturns(node.functionBody.get())) {
        m_errorHandler->reportError(
            {m_currentFunctionLabel + " does not return a value on every path",
             node.nameToken.position});
        m_ok = false;
    }

    node.analyzed = true;
    m_currentFunction = nullptr;
    m_currentClass = nullptr;
    m_inTopLevelMain = m_inFileCode = m_inTest = false;
    popScope();
}

// Constants of these types are replaced by their values where they're used.
static bool holdsConstant(const TypePtr& type) {
    return isArithmeticType(type) || isBoolType(type) || isEnumType(type);
}

void SemanticAnalyzer::visit(VariableDefinition& node) {
    // A constant may have been checked already, where it was first used.
    if (node.isGlobal && !m_checkedConstants.insert(&node).second) return;
    // While it is being checked, using it again is a cycle (declareConstant).
    struct InProgress {
        std::set<std::string>& names;
        const std::string* name;
        ~InProgress() { if (name) names.erase(*name); }
    } inProgress{m_constantsInProgress, nullptr};
    if (node.isGlobal && node.isConst && m_constantsInProgress.insert(node.nameToken.value).second)
        inProgress.name = &node.nameToken.value;
    // Its entry in the symbol index (--symbols), once its type is known.
    auto recordVariable = [&](const std::string& key) -> int32_t {
        SymbolDefinition symbol{node.isGlobal ? (node.isConst ? "constant" : "global") : "local",
                                node.nameToken.value,
                                node.variableType ? node.variableType->typeName() : ""};
        symbol.isConst = node.isConst;
        symbol.position = node.nameToken.position;
        return record(key, symbol);
    };
    if (!validateType(node.variableType, node.nameToken.position)) { m_ok = false; return; }

    if (node.isConst && !node.initializer) {
        m_errorHandler->reportError(
            {"Constant '" + node.nameToken.value + "' must be initialized",
             node.nameToken.position});
        m_ok = false;
        return;
    }
    if (m_saveMode && node.initializer) {
        m_errorHandler->reportError(
            {"External variable '" + node.nameToken.value + "' cannot have an initializer",
             node.nameToken.position});
        m_ok = false;
        return;
    }

    // Objects with init() / destroy(): globals and arrays of them aren't
    // supported; `let p: P;` runs P's init() with no arguments.
    if (!isFundamental(node.variableType, BasicType::None)) {
        if ((node.isGlobal || isArrayType(node.variableType))
            && destroyedByValue(node.variableType, (node.isGlobal ? "Global variable '" : "Array '")
                                                       + node.nameToken.value + "'",
                                node.nameToken.position))
            return;
        const StructLayout* layout = structLayout(node.variableType);
        bool hasInit = layout && !layout->enumInfo && layout->findMethod("init");
        if (hasInit && node.isGlobal) {
            m_errorHandler->reportError({"Global variable '" + node.nameToken.value + "' cannot be a '"
                                             + layout->name + "': its init() would have to run before the program",
                                         node.nameToken.position});
            m_ok = false;
            return;
        }
        if (hasInit && !node.initializer && !node.isGlobal)
            node.initializer = std::make_unique<Call>(
                Token{IDENTIFIER, layout->name, node.nameToken.position}, ArgumentList{});
    }
    // A new object with destroy() may be made here (it belongs to the variable).
    const Expression* savedOwned = m_ownedTarget;
    m_ownedTarget = node.initializer.get();
    struct RestoreOwned {
        const Expression*& target;
        const Expression* saved;
        ~RestoreOwned() { target = saved; }
    } restoreOwned{m_ownedTarget, savedOwned};

    auto* literal = dynamic_cast<ArrayList*>(node.initializer.get());

    auto* slice = dynamic_cast<SliceExpression*>(node.initializer.get());
    if (isArrayType(node.variableType) && !literal && !slice) {
        auto array = std::static_pointer_cast<const ArrayType>(node.variableType);
        if (array->size == 0) {
            m_errorHandler->reportError(
                {"Array '" + node.nameToken.value + "' needs a size, e.g. [" +
                     array->arrayType->typeName() + ", 10], or an array literal initializer",
                 node.nameToken.position});
            m_ok = false;
            return;
        }
    }

    if (literal) {
        // Array literal: only valid for array variables.
        bool saved = m_allowArrayLiteral, savedTarget = m_arrayLiteralHasTarget;
        m_allowArrayLiteral = true;
        m_arrayLiteralHasTarget = isArrayType(node.variableType);
        analyze(node.initializer);
        m_allowArrayLiteral = saved;
        m_arrayLiteralHasTarget = savedTarget;
        if (!m_ok) return;

        if (isFundamental(node.variableType, BasicType::None)) {
            node.variableType = literal->expressionType;
        } else if (isArrayType(node.variableType)) {
            TypePtr resolved = checkArrayLiteral(*literal, node.variableType, node.nameToken.value);
            if (!resolved) return;
            node.variableType = resolved;
        } else {
            m_errorHandler->reportError(
                {"Cannot initialize '" + node.nameToken.value + "' of type '"
                     + node.variableType->typeName() + "' with an array literal",
                 literal->position});
            m_ok = false;
            return;
        }
    } else if (node.initializer) {
        TypePtr saved = m_expectedType;
        if (!isFundamental(node.variableType, BasicType::None)) m_expectedType = node.variableType;
        analyze(node.initializer);
        m_expectedType = saved;
        if (!m_ok) return;

        // An object with destroy() isn't copied: each one is destroyed once.
        if (hasDestroy(node.initializer->expressionType)
            && !dynamic_cast<ObjectLiteral*>(node.initializer.get())
            && !dynamic_cast<Call*>(node.initializer.get())) {
            m_errorHandler->reportError(
                {"'" + node.initializer->expressionType->typeName() + "' has destroy(), so it can't be copied; "
                 "use a pointer '(" + node.initializer->expressionType->typeName() + ")' to share it",
                 exprPosition(node.initializer.get())});
            m_ok = false;
            return;
        }

        // `let b = a;` copies the array; its size must be known here.
        if (isArrayType(node.initializer->expressionType) && !isPointerType(node.variableType) && !slice
            && std::static_pointer_cast<const ArrayType>(node.initializer->expressionType)->size == 0) {
            m_errorHandler->reportError(
                {"Cannot copy an array whose size is only known at run time; give the "
                 "parameter a size ([T, N]) or copy its elements",
                 exprPosition(node.initializer.get())});
            m_ok = false;
            return;
        }


        if (node.variableType->typeInfo() == TypeInfo::Fundamental
            && std::static_pointer_cast<const FundamentalType>(node.variableType)->type
                   == BasicType::None) {
            node.variableType = node.initializer->expressionType;
        } else {
            Position initPos = exprPosition(node.initializer.get());
            if (!tryCast(&node.initializer, node.variableType)) {
                m_errorHandler->reportError(
                    {"Cannot initialize '" + node.nameToken.value + "' of type '"
                         + node.variableType->typeName() + "' with a value of type '"
                         + node.initializer->expressionType->typeName() + "'",
                     initPos.sourceFilePath.empty() ? node.nameToken.position : initPos});
                m_ok = false;
            }
        }
    }

    // A global whose initializer is wrong is still declared when its type is
    // known, so functions using it do not report follow-up "Undefined name"
    // errors (the analyzer keeps going after errors, see analyze()).
    auto declareBrokenGlobal = [&]() {
        if (node.isGlobal && !findNameGlobal(node.nameToken)
            && !isFundamental(node.variableType, BasicType::None))
            m_globalTable[node.nameToken.value] = SymbolEntry{
                node.nameToken.value, node.variableType, node.isConst, false,
                node.nameToken.position, recordVariable("g:" + node.nameToken.value)};
    };

    if (!m_ok) {
        declareBrokenGlobal();
        return;
    }

    if (node.isGlobal) {
        // Globals live in the data section, so their value must be known now.
        bool constant = !node.initializer
            || (isStructType(leafElementType(node.variableType))
                    ? evalConstantPieces(node.initializer.get(), node.variableType, 0,
                                         node.constantPieces)
                : literal ? evalConstantArray(literal, node.constantValues)
                          : evalConstant(node.initializer.get(), node.constantValue));
        if (!constant) {
            m_errorHandler->reportError(
                {"Global variable '" + node.nameToken.value
                     + "' must be initialized with an integer constant",
                 exprPosition(node.initializer.get())});
            m_ok = false;
            declareBrokenGlobal();
            return;
        }
        if (findNameGlobal(node.nameToken)) {
            m_errorHandler->reportError(
                {"Variable '" + node.nameToken.value + "' is already defined globally",
                 node.nameToken.position, firstDefinedHere(node.nameToken.value, m_globalTable)});
            m_ok = false;
            return;
        }
        if (classNameClash("Global variable", node.nameToken)) return;
        SymbolEntry entry{node.nameToken.value, node.variableType, node.isConst, false, node.nameToken.position,
                          recordVariable("g:" + node.nameToken.value)};
        entry.isVariable = true;
        if (node.isConst && holdsConstant(node.variableType)) entry.constant = node.constantValue;
        m_globalTable[node.nameToken.value] = entry;
    } else {
        if (findNameLocal(node.nameToken) > -1) {
            m_errorHandler->reportError(
                {"Variable '" + node.nameToken.value + "' is already defined in local scope",
                 node.nameToken.position,
                 firstDefinedHere(node.nameToken.value, m_localStack[findNameLocal(node.nameToken)])});
            m_ok = false;
            return;
        }
        SymbolEntry entry{node.nameToken.value, node.variableType, node.isConst, slice != nullptr,
                          node.nameToken.position, recordVariable("")};
        entry.isVariable = true;
        int64_t value = 0;
        if (node.isConst && holdsConstant(node.variableType) && evalConstant(node.initializer.get(), value))
            entry.constant = value;
        topScope()[node.nameToken.value] = entry;
    }
}

// `public x: i32 = 5;`: a constant, like a global's initializer, given to
// the field whenever an object is created. Array fields take an array
// literal of constants.
void SemanticAnalyzer::analyzeFieldInitial(ClassDefinition& cls, VariableDefinition& field) {
    StructField* target = nullptr;
    for (auto& f : cls.layout.fields)
        if (f.name == field.nameToken.value) target = &f;
    if (!target) return; // the field itself was rejected (already reported)

    const std::string& name = field.nameToken.value;
    Position at = exprPosition(field.initializer.get());
    if (at.sourceFilePath.empty()) at = field.nameToken.position;
    auto* literal = dynamic_cast<ArrayList*>(field.initializer.get());
    bool constant = false;
    if (literal) {
        if (!isArrayType(target->type)) {
            m_errorHandler->reportError({"Cannot initialize field '" + name + "' of type '"
                                             + target->type->typeName() + "' with an array literal",
                                         at});
            m_ok = false;
            return;
        }
        bool saved = m_allowArrayLiteral, savedTarget = m_arrayLiteralHasTarget;
        m_allowArrayLiteral = m_arrayLiteralHasTarget = true;
        analyze(field.initializer);
        m_allowArrayLiteral = saved;
        m_arrayLiteralHasTarget = savedTarget;
        if (!m_ok) return;
        if (!checkArrayLiteral(*literal, target->type, name)) return;
        constant = evalConstantArray(literal, target->initial);
    } else {
        if (isAggregateType(target->type)) {
            m_errorHandler->reportError({"Field '" + name + "' of type '" + target->type->typeName()
                                             + "' cannot have an initial value"
                                             + (isArrayType(target->type) ? " other than an array literal" : ""),
                                         at});
            m_ok = false;
            return;
        }
        analyze(field.initializer);
        if (!m_ok) return;
        if (!tryCast(&field.initializer, target->type)) {
            m_errorHandler->reportError({"Cannot initialize field '" + name + "' of type '"
                                             + target->type->typeName() + "' with a value of type '"
                                             + field.initializer->expressionType->typeName() + "'",
                                         at});
            m_ok = false;
            return;
        }
        int64_t value = 0;
        constant = evalConstant(field.initializer.get(), value);
        if (constant) target->initial = {value};
    }
    if (!constant) {
        target->initial.clear();
        m_errorHandler->reportError(
            {"The initial value of field '" + name + "' must be an integer constant", at});
        m_ok = false;
    }
}

// True (after reporting) if a class or enum already has `name`'s name.
// `kind` is what is being defined: "Class" or "Enum".
bool SemanticAnalyzer::typeNameTaken(const Token& name, const std::string& kind) {
    const Position* first = nullptr;
    std::string firstKind;
    if (auto c = m_userDefinedTypes.find(name.value); c != m_userDefinedTypes.end()) {
        first = &c->second->nameToken.position;
        firstKind = "Class";
    } else if (auto e = m_enums.find(name.value); e != m_enums.end()) {
        first = &e->second->nameToken.position;
        firstKind = "Enum";
    } else if (auto g = m_genericTypes.find(name.value); g != m_genericTypes.end()) {
        first = &g->second->nameToken.position;
        firstKind = g->second->kind == GenericDefinition::Kind::Class ? "Class" : "Enum";
    }
    if (!first) return false;
    std::vector<Note> notes;
    if (!first->sourceFilePath.empty())
        notes.push_back({"'" + name.value + "' was first defined here", *first});
    std::string message = kind == firstKind
        ? kind + " '" + name.value + "' is already defined"
        : kind + " '" + name.value + "' has the same name as " + (firstKind == "Class" ? "a class" : "an enum");
    m_errorHandler->reportError({message, name.position, notes});
    m_ok = false;
    return true;
}

// Pass 1: an enum and its values. A value without `= n` is one more than
// the previous one (the first is 0); `= n` takes any integer constant.
void SemanticAnalyzer::declareEnum(EnumDefinition& node) {
    const std::string& name = node.nameToken.value;
    if (typeNameTaken(node.nameToken, "Enum")) return;
    node.info = EnumInfo{};
    node.info.name = name;
    node.layout = StructLayout{};
    node.layout.name = name;
    for (const auto& member : node.members) node.info.hasPayloads |= member.payload != nullptr;
    if (node.info.hasPayloads) node.layout.enumInfo = &node.info;
    m_enums[name] = &node;
    SymbolDefinition symbol;
    symbol.kind = "enum";
    symbol.name = name;
    symbol.position = node.nameToken.position;
    record("e:" + name, symbol);

    int64_t next = 0;
    std::vector<std::pair<std::string, Position>> seen;
    for (auto& member : node.members) {
        const std::string& valueName = member.name.value;
        auto first = std::find_if(seen.begin(), seen.end(),
                                  [&](const auto& s) { return s.first == valueName; });
        if (first != seen.end()) {
            m_errorHandler->reportError({"'" + valueName + "' is already a value of enum '" + name + "'",
                                         member.name.position,
                                         {{"'" + valueName + "' was first defined here", first->second}}});
            m_ok = false;
            continue;
        }
        seen.emplace_back(valueName, member.name.position);

        int64_t value = next;
        if (member.value) {
            // Only literals and operators can be constants here; checking
            // first keeps a name or call from being reported as undefined.
            int64_t folded = 0;
            const bool literals = evalConstant(member.value.get(), folded);
            if (!literals && foldNamed(member.value.get(), value)) {
                // Made from a constant's name: nothing more to check.
            } else if (!literals) {
                m_errorHandler->reportError({"The value of '" + name + "." + valueName
                                                 + "' must be an integer constant",
                                             exprPosition(member.value.get())});
                m_ok = false;
                continue;
            } else {
            bool saved = m_ok;
            m_ok = true;
            analyze(member.value);
            bool constant = m_ok && (bool)isNumType(member.value->expressionType)
                         && evalConstant(member.value.get(), value);
            if (m_ok && !constant)
                m_errorHandler->reportError({"The value of '" + name + "." + valueName
                                                 + "' must be an integer constant",
                                             exprPosition(member.value.get())});
            m_ok = saved && constant;
            if (!constant) continue;
            }
        }
        if (value < INT32_MIN || value > INT32_MAX) {
            m_errorHandler->reportError({"The value of '" + name + "." + valueName
                                             + "' does not fit in 32 bits",
                                         member.name.position});
            m_ok = false;
            continue;
        }
        node.info.values.emplace_back(valueName, value);
        node.info.payloads.push_back(member.payload); // resolved by computeEnumLayout()
        next = value + 1;

        SymbolDefinition valueSymbol;
        valueSymbol.kind = "enumerator";
        valueSymbol.name = valueName;
        valueSymbol.type = name;
        valueSymbol.container = name;
        valueSymbol.signature = valueName + " = " + std::to_string(value);
        valueSymbol.position = member.name.position;
        record("e:" + name + "." + valueName, valueSymbol);
    }
}

// `Color.Red` becomes the constant itself (typed Color); see analyze().
// For an enum whose variants carry values, `Node.Value2(x)` / `Node.Empty`
// becomes an EnumValue object.
void SemanticAnalyzer::analyzeEnumValue(MemberAccess& node, const EnumDefinition& definition,
                                         bool payloadAnalyzed) {
    const EnumInfo& info = definition.info;
    auto* enumName = static_cast<Identifier*>(node.left.get());
    if (SymbolIndex* symbols = index())
        symbols->refer(enumName->idToken.position, symbols->find("e:" + info.name));
    auto* member = dynamic_cast<Identifier*>(node.right.get());
    auto* call = dynamic_cast<Call*>(node.right.get());
    if (node.operatorToken.type != DOT || (!member && !call)) {
        m_errorHandler->reportError({"Write an enum's values as '" + info.name + ".Value'",
                                     node.operatorToken.position});
        m_ok = false;
        return;
    }
    const Token& nameToken = member ? member->idToken : call->funcToken;
    int64_t variant = info.indexOf(nameToken.value);
    if (variant < 0) {
        m_errorHandler->reportError({"Enum '" + info.name + "' has no value '" + nameToken.value + "'",
                                     nameToken.position});
        m_ok = false;
        return;
    }
    const auto& value = info.values[(size_t)variant];
    if (SymbolIndex* symbols = index())
        symbols->refer(nameToken.position, symbols->find("e:" + info.name + "." + value.first));
    TypePtr payloadType = info.payloads[(size_t)variant];
    const std::string written = info.name + "." + value.first;

    if (!info.hasPayloads) {
        if (call) {
            m_errorHandler->reportError({"'" + written + "' carries no value", nameToken.position});
            m_ok = false;
            return;
        }
        auto literal = std::make_unique<IntegerLiteral>(value.second, nameToken.position);
        literal->expressionType = std::make_shared<EnumType>(info.name, &info);
        typeAt(nameToken.position, literal->expressionType);
        m_replacement = std::move(literal);
        return;
    }

    // An enum whose variants carry values.
    ExpressionPtr payload;
    if (payloadType) {
        if (!call || call->argumentList.size() != 1) {
            m_errorHandler->reportError({"'" + written + "' carries a value of type '" + payloadType->typeName()
                                             + "': write " + written + "(value)",
                                         nameToken.position});
            m_ok = false;
            return;
        }
        payload = std::move(call->argumentList[0]->expression);
        Position at = exprPosition(payload.get());
        if (auto* literal = dynamic_cast<ArrayList*>(payload.get()); literal && isArrayType(payloadType)) {
            bool saved = m_allowArrayLiteral, savedTarget = m_arrayLiteralHasTarget;
            m_allowArrayLiteral = m_arrayLiteralHasTarget = true;
            analyze(payload);
            m_allowArrayLiteral = saved;
            m_arrayLiteralHasTarget = savedTarget;
            if (!m_ok || !checkArrayLiteral(*literal, payloadType, written)) { m_ok = false; return; }
        } else {
            if (!payloadAnalyzed) analyze(payload);
            if (!m_ok) return;
            if (!tryCast(&payload, payloadType)) {
                m_errorHandler->reportError({"'" + written + "' carries a value of type '" + payloadType->typeName()
                                                 + "', got '" + payload->expressionType->typeName() + "'",
                                             at.sourceFilePath.empty() ? nameToken.position : at});
                m_ok = false;
                return;
            }
        }
    } else if (call) {
        m_errorHandler->reportError({"'" + written + "' carries no value", nameToken.position});
        m_ok = false;
        return;
    }
    auto made = std::make_unique<EnumValue>(&info, (size_t)variant, std::move(payload), nameToken.position);
    made->expressionType = std::make_shared<UserDefinedType>(info.name, &definition.layout);
    typeAt(nameToken.position, made->expressionType);
    m_replacement = std::move(made);
}

// `x.extract(Variant)` on an enum whose variants carry values: the value,
// typed as the variant's. (Checked at run time to be that variant.)
void SemanticAnalyzer::analyzeExtract(MemberAccess& node, const EnumInfo& info) {
    auto* call = dynamic_cast<Call*>(node.right.get());
    if (!call || call->funcToken.value != "extract" || node.operatorToken.type != DOT) {
        m_errorHandler->reportError({"Read the value of a '" + info.name + "' with match and '.extract(Variant)'",
                                     node.operatorToken.position});
        m_ok = false;
        return;
    }
    if (call->argumentList.size() != 1) {
        m_errorHandler->reportError({"'extract' takes the variant to read, like .extract("
                                         + info.values[0].first + ")",
                                     call->funcToken.position});
        m_ok = false;
        return;
    }
    Expression* argument = call->argumentList[0]->expression.get();
    Position at = exprPosition(argument);
    int64_t variant = variantOf(argument, info);
    if (variant < 0) {
        m_errorHandler->reportError({"Expected a variant of '" + info.name + "' to extract", at});
        m_ok = false;
        return;
    }
    TypePtr payloadType = info.payloads[(size_t)variant];
    if (!payloadType) {
        m_errorHandler->reportError({"'" + info.name + "." + info.values[(size_t)variant].first
                                         + "' carries no value to extract",
                                     at});
        m_ok = false;
        return;
    }
    auto extract = std::make_unique<EnumExtract>(std::move(node.left), &info, (size_t)variant,
                                                 call->funcToken.position);
    extract->expressionType = payloadType;
    typeAt(call->funcToken.position, payloadType);
    m_replacement = std::move(extract);
}

// A variant written as `Variant` or `Enum.Variant` (as in match arms and
// extract), or -1. Records the reference for --symbols.
int64_t SemanticAnalyzer::variantOf(Expression* e, const EnumInfo& info) {
    const Token* name = nullptr;
    if (auto* id = dynamic_cast<Identifier*>(e)) {
        name = &id->idToken;
    } else if (auto* access = dynamic_cast<MemberAccess*>(e); access && access->operatorToken.type == DOT) {
        auto* left = dynamic_cast<Identifier*>(access->left.get());
        auto* right = dynamic_cast<Identifier*>(access->right.get());
        if (left && right && left->idToken.value == info.name) {
            if (SymbolIndex* symbols = index())
                symbols->refer(left->idToken.position, symbols->find("e:" + info.name));
            name = &right->idToken;
        }
    }
    if (!name) return -1;
    int64_t variant = info.indexOf(name->value);
    if (variant >= 0)
        if (SymbolIndex* symbols = index())
            symbols->refer(name->position, symbols->find("e:" + info.name + "." + name->value));
    return variant;
}

// Lays out an enum whose variants carry values: a 4-byte tag, then room for
// the largest value (aligned for the strictest). New objects start as the
// first variant (the tag field's initial value).
void SemanticAnalyzer::computeEnumLayout(EnumDefinition& node) {
    StructLayout& layout = node.layout;
    if (layout.state != StructLayout::State::Pending) return;
    layout.state = StructLayout::State::InProgress;
    EnumInfo& info = node.info;
    int64_t size = 0, alignment = 4;
    for (size_t i = 0; i < info.values.size(); i++) {
        if (!info.payloads[i]) continue;
        const std::string& valueName = info.values[i].first;
        Position pos;
        for (auto& member : node.members)
            if (member.name.value == valueName) pos = member.name.position;
        TypePtr type = info.payloads[i];
        if (!validateType(type, pos)) { m_ok = false; continue; }
        if (isFundamental(type, BasicType::Null) || (isArrayType(type)
                && std::static_pointer_cast<const ArrayType>(type)->size == 0)) {
            m_errorHandler->reportError({"'" + info.name + "." + valueName + "' cannot carry a '"
                                             + type->typeName() + "'",
                                         pos});
            m_ok = false;
            continue;
        }
        if (const StructLayout* inner = structLayout(leafElementType(type))) {
            if (inner->state == StructLayout::State::InProgress) {
                m_errorHandler->reportError({"Enum '" + info.name + "' cannot contain itself through '"
                                                 + valueName + "'; carry a pointer '(" + inner->name + ")' instead",
                                             pos});
                m_ok = false;
                continue;
            }
            ensureLayout(inner->name);
        }
        info.payloads[i] = type;
        size = std::max(size, typeByteSize(type));
        alignment = std::max(alignment, typeAlignment(type));
    }
    info.payloadOffset = (4 + alignment - 1) / alignment * alignment;
    layout.alignment = alignment;
    layout.size = (info.payloadOffset + size + alignment - 1) / alignment * alignment;
    // A new value is the first variant with its value all zeros: the tag
    // and the value area are fields with those initial values (they can't
    // be named in source: `$` isn't allowed in names).
    layout.fields = {{"$tag", fundamental(BasicType::I32), 0, false, {info.values[0].second}}};
    int64_t words = (layout.size - info.payloadOffset) / 4;
    if (words > 0)
        layout.fields.push_back({"$value", std::make_shared<ArrayType>(fundamental(BasicType::I32), (size_t)words),
                                 info.payloadOffset, false, std::vector<int64_t>((size_t)words, 0)});
    layout.state = StructLayout::State::Done;
}

// Lays out the class or enum called `name`, if it isn't yet.
void SemanticAnalyzer::ensureLayout(const std::string& name) {
    if (auto c = m_userDefinedTypes.find(name); c != m_userDefinedTypes.end()) computeLayout(*c->second);
    else if (auto e = m_enums.find(name); e != m_enums.end()) computeEnumLayout(*e->second);
}

void SemanticAnalyzer::visit(EnumValue& node) { (void)node; }   // made analyzed
void SemanticAnalyzer::visit(EnumExtract& node) { (void)node; } // made analyzed

// -- Generics ---------------------------------------------------------------------

void SemanticAnalyzer::visit(GenericDefinition& node) {
    (void)node; // a template: its instances are analyzed instead
}

std::string SemanticAnalyzer::parameterList(const GenericDefinition& g) {
    std::string text;
    for (size_t i = 0; i < g.parameters.size(); i++) text += (i ? ", " : "") + g.parameters[i].value;
    return text;
}

// The instance of template `g` for `arguments` (resolved here): made once,
// by parsing the template's tokens with the parameters replaced. Its types
// and signatures are declared now; its body (a class's field values, a
// function's code) is checked after the program's own code, and a class's
// methods once something calls them. Null after an error.
Definition* SemanticAnalyzer::instantiate(GenericDefinition& g, std::vector<TypePtr> arguments,
                                          const Position& at) {
    if (arguments.size() != g.parameters.size()) {
        m_errorHandler->reportError({"'" + g.nameToken.value + "' takes " + std::to_string(g.parameters.size())
                                         + " type argument" + (g.parameters.size() == 1 ? "" : "s")
                                         + " (" + parameterList(g) + "), got " + std::to_string(arguments.size()),
                                     at});
        return nullptr;
    }
    std::string key = (g.owner.empty() ? "" : g.owner + ".") + g.nameToken.value + "<";
    for (size_t i = 0; i < arguments.size(); i++) {
        if (!validateType(arguments[i], at)) return nullptr;
        key += (i ? ", " : "") + arguments[i]->typeName();
    }
    key += ">";
    if (auto cached = m_instanceCache.find(key); cached != m_instanceCache.end()) return cached->second;

    if (m_instantiationDepth >= 32) {
        m_errorHandler->reportError({"'" + key + "' makes generic instances without end (each needs a deeper one)", at});
        return nullptr;
    }
    std::unordered_map<std::string, TypePtr> substitution = g.outerSubstitution;
    for (size_t i = 0; i < arguments.size(); i++) substitution[g.parameters[i].value] = arguments[i];
    Parser parser(m_errorHandler);
    DefinitionPtr definition = parser.instantiate(g.tokens, substitution, key);
    if (!definition) return nullptr;

    Definition* instance = definition.get();
    m_instances.push_back(std::move(definition));
    m_instanceCache[key] = instance;
    m_instanceOrigins[key] = {&g, arguments, at};
    auto* cls = dynamic_cast<ClassDefinition*>(instance);
    auto* function = dynamic_cast<FunctionDefinition*>(instance);
    if (function) function->fromLibrary = g.fromLibrary;
    if (function && !g.owner.empty())
        makeMethod(*function, g.owner, key.substr(g.owner.size() + 1));
    if (cls) {
        for (auto& [member, access] : cls->definitions) {
            if (auto* method = dynamic_cast<FunctionDefinition*>(member.get())) {
                method->fromLibrary = g.fromLibrary;
                method->lazy = true;
            } else if (auto* generic = dynamic_cast<GenericDefinition*>(member.get())) {
                generic->fromLibrary = g.fromLibrary;
            }
        }
    }

    m_instantiationDepth++;
    bool saved = m_ok;
    m_ok = true;
    declareTypes(instance);
    if (cls) {
        computeLayout(*cls);
        for (auto& [member, access] : cls->definitions)
            if (auto* method = dynamic_cast<FunctionDefinition*>(member.get()))
                m_lazyMethods[method->nameToken.value] = method;
        // The vtable names its functions: they're compiled whether called or not.
        for (const auto& entry : cls->layout.vtable) useMethod(entry);
    } else if (auto* e = dynamic_cast<EnumDefinition*>(instance); e && e->info.hasPayloads) {
        computeEnumLayout(*e);
    }
    declareFunctions(instance);
    if (cls) {
        if (m_functionsDeclared) checkOverrides(*cls);
        else m_overrideChecks.push_back(cls);
    }
    if (!dynamic_cast<EnumDefinition*>(instance)) m_pendingBodies.push_back(instance);
    bool ok = m_ok;
    m_ok = saved && ok;
    m_instantiationDepth--;
    return ok ? instance : nullptr;
}

// Binds the type parameters in `pattern` (a template's type) by matching it
// against `actual`. Two bindings of the same parameter merge like
// arithmetic does (the wider integer, a float over an integer).
bool SemanticAnalyzer::unify(const GenericDefinition& g, const TypePtr& pattern, const TypePtr& actual,
                             std::map<std::string, TypePtr>& bound, const Position& at) {
    if (!pattern || !actual) return true;
    if (pattern->typeInfo() == TypeInfo::UserDefined) {
        auto user = std::static_pointer_cast<const UserDefinedType>(pattern);
        bool parameter = user->typeArgs.empty()
            && std::any_of(g.parameters.begin(), g.parameters.end(),
                           [&](const Token& p) { return p.value == user->name; });
        if (parameter) {
            auto [it, fresh] = bound.emplace(user->name, actual);
            if (fresh || sameType(it->second, actual)) return true;
            const TypePtr had = it->second;
            const Unit &hadUnit = unitOf(had), &actualUnit = unitOf(actual);
            if (isArithmeticType(had) && isArithmeticType(actual)
                && (hadUnit == actualUnit || hadUnit.empty() || actualUnit.empty())) {
                const Unit unit = hadUnit.empty() ? actualUnit : hadUnit;
                if (isFloatType(had) && isFloatType(actual)) {
                    it->second = fundamental(BasicType::F64); // f32 with f64 (they differ)
                } else if (isFloatType(actual)) {
                    it->second = actual;                      // a float over an integer
                } else if (!isFloatType(had)) {
                    it->second = combinedInteger(had, actual);
                }
                it->second = withUnit(it->second, unit);
                return true;
            }
            m_errorHandler->reportError({"'" + user->name + "' of '" + g.nameToken.value + "' can't be both '"
                                             + had->typeName() + "' and '" + actual->typeName() + "'; write "
                                             + g.nameToken.value + "::<...> with the types",
                                         at});
            return false;
        }
        // `List<T>` against an instance of List: match the arguments.
        if (!user->typeArgs.empty() && actual->typeInfo() == TypeInfo::UserDefined) {
            auto origin = m_instanceOrigins.find(std::static_pointer_cast<const UserDefinedType>(actual)->name);
            if (origin != m_instanceOrigins.end() && origin->second.generic->nameToken.value == user->name)
                for (size_t i = 0; i < user->typeArgs.size() && i < origin->second.arguments.size(); i++)
                    if (!unify(g, user->typeArgs[i], origin->second.arguments[i], bound, at)) return false;
        }
        return true;
    }
    if (pattern->typeInfo() == TypeInfo::Pointer && isPointerType(actual))
        return unify(g, std::static_pointer_cast<const PointerType>(pattern)->pointingType,
                     std::static_pointer_cast<const PointerType>(actual)->pointingType, bound, at);
    if (isFunctionType(pattern) && isFunctionType(actual)) {
        auto a = std::static_pointer_cast<const FunctionType>(pattern), b = std::static_pointer_cast<const FunctionType>(actual);
        for (size_t i = 0; i < a->parameterTypes.size() && i < b->parameterTypes.size(); i++)
            if (!unify(g, a->parameterTypes[i], b->parameterTypes[i], bound, at)) return false;
        return unify(g, a->returnType, b->returnType, bound, at);
    }
    if (pattern->typeInfo() == TypeInfo::Array && isArrayType(actual))
        return unify(g, std::static_pointer_cast<const ArrayType>(pattern)->arrayType,
                     std::static_pointer_cast<const ArrayType>(actual)->arrayType, bound, at);
    return true;
}

// `max(3, 4)` / `max::<i64>(3, 4)`: a call of a generic function's instance.
// Infers the type arguments from the arguments' types, in order: a lambda's
// parameters may take theirs from the arguments before it. Analyzes the
// arguments.
bool SemanticAnalyzer::inferTypeArguments(Call& node, GenericDefinition& g, std::vector<TypePtr>& types) {
    auto* fn = static_cast<FunctionDefinition*>(g.templateDefinition.get());
    if (!arrangeArguments(node.argumentList, fn->parameterList, 0, g.nameToken.value, node.funcToken.position))
        return false;
    std::map<std::string, TypePtr> bound;
    for (size_t i = 0; i < node.argumentList.size(); i++) {
        ExpressionPtr& argument = node.argumentList[i]->expression;
        const bool declared = i < fn->parameterList.size();
        Position at = exprPosition(argument.get());
        analyzeArgument(argument, declared && isFunctionType(fn->parameterList[i]->type)
                                      ? substitute(g, fn->parameterList[i]->type, bound) : nullptr);
        if (!m_ok) return false;
        if (declared && !unify(g, fn->parameterList[i]->type, argument->expressionType, bound, at)) return false;
    }
    for (const Token& parameter : g.parameters) {
        auto it = bound.find(parameter.value);
        if (it == bound.end()) {
            m_errorHandler->reportError({"Can't tell what '" + parameter.value + "' is in this call of '"
                                             + g.nameToken.value + "'; write " + g.nameToken.value
                                             + "::<" + parameterList(g) + ">(...) with the types",
                                         node.funcToken.position});
            return false;
        }
        types.push_back(it->second);
    }
    return true;
}

void SemanticAnalyzer::callGeneric(Call& node, GenericDefinition& g) {
    std::vector<TypePtr> arguments = node.typeArgs;
    const bool analyzed = arguments.empty();
    if (analyzed && !inferTypeArguments(node, g, arguments)) {
        m_ok = false;
        return;
    }
    Definition* instance = instantiate(g, arguments, node.funcToken.position);
    if (!instance) { m_ok = false; return; }
    if (SymbolIndex* symbols = index())
        symbols->refer(node.funcToken.position, symbols->find("g:" + instance->getName()));
    node.funcToken.value = instance->getName();
    node.typeArgs.clear();
    if (!analyzed) { // explicit types: an ordinary call from here on
        node.accept(*this);
        return;
    }
    auto symbol = m_globalTable.find(node.funcToken.value);
    if (symbol == m_globalTable.end()) { m_ok = false; return; }
    auto funcType = std::static_pointer_cast<const FunctionType>(symbol->second.type);
    node.calleeType = funcType;
    node.expressionType = funcType->returnType;
    typeAt(node.funcToken.position, funcType->returnType);
    if (!compareArgsToParams(funcType->parameterTypes, node)
        || !checkContracts(node, *m_signatures[node.funcToken.value], 0, g.nameToken.value)) {
        m_ok = false;
        return;
    }
    freeTemporaries(node, g.nameToken.value);
}

// `Option.Some(5)`, `Option::<i64>.None`, or `Option.None` where the type is
// expected to be an Option instance: a value of a generic enum's instance.
void SemanticAnalyzer::analyzeGenericEnumValue(MemberAccess& node, GenericDefinition& g) {
    auto* id = static_cast<Identifier*>(node.left.get());
    auto* e = static_cast<EnumDefinition*>(g.templateDefinition.get());
    std::vector<TypePtr> arguments = id->typeArgs;
    bool payloadAnalyzed = false;
    // Where it goes decides first: `return Option.Some(0);` in a function
    // returning Option<i64> is an Option<i64> (the 0 converts), not an
    // Option<i32> that then doesn't fit.
    if (arguments.empty() && m_expectedType) {
        std::string expected;
        if (m_expectedType->typeInfo() == TypeInfo::UserDefined)
            expected = std::static_pointer_cast<const UserDefinedType>(m_expectedType)->name;
        else if (isEnumType(m_expectedType))
            expected = std::static_pointer_cast<const EnumType>(m_expectedType)->name;
        auto origin = m_instanceOrigins.find(expected);
        if (origin != m_instanceOrigins.end() && origin->second.generic == &g) arguments = origin->second.arguments;
    }
    if (arguments.empty()) {
        std::map<std::string, TypePtr> bound;
        // From the value it carries: `Option.Some(5)`.
        auto* call = dynamic_cast<Call*>(node.right.get());
        if (call && call->argumentList.size() == 1 && !dynamic_cast<ArrayList*>(call->argumentList[0]->expression.get())) {
            for (auto& member : e->members)
                if (member.name.value == call->funcToken.value && member.payload) {
                    analyze(call->argumentList[0]->expression);
                    if (!m_ok) return;
                    payloadAnalyzed = true;
                    if (!unify(g, member.payload, call->argumentList[0]->expression->expressionType, bound,
                               exprPosition(call->argumentList[0]->expression.get()))) {
                        m_ok = false;
                        return;
                    }
                }
        }
        // From where it goes: `let x: Option<i64> = Option.None;`.
        if (m_expectedType && m_expectedType->typeInfo() == TypeInfo::UserDefined) {
            auto origin = m_instanceOrigins.find(std::static_pointer_cast<const UserDefinedType>(m_expectedType)->name);
            if (origin != m_instanceOrigins.end() && origin->second.generic == &g)
                for (size_t i = 0; i < g.parameters.size(); i++)
                    bound.emplace(g.parameters[i].value, origin->second.arguments[i]);
        } else if (isEnumType(m_expectedType)) {
            auto origin = m_instanceOrigins.find(std::static_pointer_cast<const EnumType>(m_expectedType)->name);
            if (origin != m_instanceOrigins.end() && origin->second.generic == &g)
                for (size_t i = 0; i < g.parameters.size(); i++)
                    bound.emplace(g.parameters[i].value, origin->second.arguments[i]);
        }
        for (const Token& parameter : g.parameters) {
            auto it = bound.find(parameter.value);
            if (it == bound.end()) {
                auto* variantCall = dynamic_cast<Call*>(node.right.get());
                auto* variantName = dynamic_cast<Identifier*>(node.right.get());
                std::string variant = variantCall ? variantCall->funcToken.value + "(...)"
                                    : variantName ? variantName->idToken.value : "Variant";
                m_errorHandler->reportError({"Can't tell what '" + parameter.value + "' is here; write "
                                                 + g.nameToken.value + "::<" + parameterList(g) + ">." + variant
                                                 + " with the types, or give the variable a type",
                                             node.operatorToken.position});
                m_ok = false;
                return;
            }
            arguments.push_back(it->second);
        }
    }
    Definition* instance = instantiate(g, arguments, id->idToken.position);
    if (!instance) { m_ok = false; return; }
    id->idToken.value = instance->getName();
    id->typeArgs.clear();
    analyzeEnumValue(node, *static_cast<EnumDefinition*>(instance), payloadAnalyzed);
}

void SemanticAnalyzer::visit(EnumDefinition& node) {
    (void)node; // declared, with its values, in pass 1
}

bool SemanticAnalyzer::analyzeFieldInitials(ClassDefinition& cls) {
    if (cls.initialsChecked) return true; // done earlier, for a child (errors reported then)
    cls.initialsChecked = true;

    // Inherited fields take the parent's initial values, so the parent's
    // must be known first (it may be defined later in the source).
    if (const StructLayout* parent = cls.layout.parent) {
        if (auto p = m_userDefinedTypes.find(parent->name); p != m_userDefinedTypes.end())
            analyzeFieldInitials(*p->second);
        for (size_t i = 0; i < parent->fields.size() && i < cls.layout.fields.size(); i++)
            cls.layout.fields[i].initial = parent->fields[i].initial;
    }

    bool failed = false;
    for (auto& [definition, access] : cls.definitions) {
        auto* field = dynamic_cast<VariableDefinition*>(definition.get());
        if (!field || !field->initializer) continue;
        m_ok = true;
        m_localStack.clear();
        analyzeFieldInitial(cls, *field);
        failed |= !m_ok;
    }
    m_ok = true;
    return !failed;
}

void SemanticAnalyzer::visit(ClassDefinition& node) {
    // The class and its layout were handled in pass 1; here its fields'
    // initial values and its methods' bodies are checked.
    bool failed = !analyzeFieldInitials(node);
    for (auto& [definition, access] : node.definitions) {
        auto* method = dynamic_cast<FunctionDefinition*>(definition.get());
        if (!method || method->lazy) continue; // lazy: checked when called
        m_ok = true;
        m_localStack.clear();
        m_loopStack.clear();
        m_currentFunction = nullptr;
        analyzeDef(definition);
        failed |= !m_ok;
    }
    m_ok = !failed;
}

void SemanticAnalyzer::visit(DecoratedDefinition& node) {
    // @external definitions are declarations only (no body / initializer);
    // @internal ones differ in who can use them (canUseInternal).
    bool saved = m_saveMode;
    m_saveMode = node.decorator == Decorator::External;
    analyzeDef(node.definition);
    m_saveMode = saved;
}

// -- Type conversion helpers (unchanged) ------------------------------------

TypePtr SemanticAnalyzer::checkArrayLiteral(ArrayList& list, const TypePtr& target,
                                            const std::string& name) {
    auto array = std::static_pointer_cast<const ArrayType>(target);
    if (array->size != 0 && array->size != list.elements.size()) {
        m_errorHandler->reportError(
            {"Array literal has " + std::to_string(list.elements.size()) + " elements, but '"
                 + name + "' has " + std::to_string(array->size),
             list.position});
        m_ok = false;
        return nullptr;
    }

    for (auto& element : list.elements) {
        if (isArrayType(array->arrayType)) {
            // Rows of a multi-dimensional array must be literals too.
            auto* row = dynamic_cast<ArrayList*>(element.expression.get());
            if (!row) {
                m_errorHandler->reportError(
                    {"Expected an array literal for a row of '" + name + "'", element.pos});
                m_ok = false;
                return nullptr;
            }
            if (!checkArrayLiteral(*row, array->arrayType, name)) return nullptr;
        } else if (!tryCast(&element.expression, array->arrayType)) {
            m_errorHandler->reportError(
                {"Cannot store a value of type '" + element.expression->expressionType->typeName()
                     + "' in '" + name + "', whose elements are '"
                     + array->arrayType->typeName() + "'",
                 element.pos});
            m_ok = false;
            return nullptr;
        }
    }

    TypePtr resolved = array->size != 0
        ? target
        : std::make_shared<ArrayType>(array->arrayType, list.elements.size());
    list.expressionType = resolved;
    list.elementType = array->arrayType;
    return resolved;
}

// Integers smaller than 4 bytes become i32 (u8 and u16 without a sign) before
// arithmetic and comparisons, as in C.
void SemanticAnalyzer::promoteSmall(ExpressionPtr* e) {
    Size size = isNumType((*e)->expressionType);
    if ((bool)size && (int)size < (int)Size::DWord) cast(e, withUnit(fundamental(BasicType::I32), unitOf((*e)->expressionType)));
}

bool SemanticAnalyzer::handleTypeConversion(ExpressionPtr* a, ExpressionPtr* b) {
    if (sameType((*a)->expressionType, (*b)->expressionType)) return true;
    Size x = isNumType((*a)->expressionType);
    Size y = isNumType((*b)->expressionType);
    if ((bool)x && (bool)y) {
        // The wider type wins; between i32 and u32 (or i64 and u64) the
        // unsigned one does, like in C.
        bool xGreater = (int)x > (int)y || (x == y && isUnsignedType((*a)->expressionType));
        cast(xGreater ? b : a, xGreater ? (*a)->expressionType : (*b)->expressionType);
        return true;
    }
    return false;
}

bool SemanticAnalyzer::tryCast(ExpressionPtr* original, TypePtr target) {
    if (sameType((*original)->expressionType, target)) return true;
    // Numbers keep their unit; only one written out takes the target's.
    if (isArithmeticType((*original)->expressionType) && isArithmeticType(target)
        && unitOf((*original)->expressionType) != unitOf(target) && !plainNumber(original->get()))
        return false;
    // Integers and floats convert to floats implicitly; floats to integers
    // only with a cast (`i64(x)`), since that drops the fraction.
    if (isFloatType(target) && isArithmeticType((*original)->expressionType)) {
        cast(original, target);
        return true;
    }
    if (isFloatType((*original)->expressionType)) return false;
    // An enum value converts to an integer (its number), not the reverse.
    if (isEnumType((*original)->expressionType) && (bool)isNumType(target)) {
        cast(original, target);
        return true;
    }
    // bool <-> integers, like C: a bool is 0 or 1 as an integer; an integer
    // or pointer is true when it isn't 0.
    if (isBoolType((*original)->expressionType) && (bool)isNumType(target)) {
        cast(original, target);
        return true;
    }
    if (isBoolType(target) && ((bool)isNumType((*original)->expressionType)
                               || isPointerType((*original)->expressionType))) {
        cast(original, target);
        return true;
    }
    Size x = isNumType((*original)->expressionType);
    if((bool)x) {
        Size y = isNumType(target);
        if((bool)y) {
            cast(original, target);
            return true;
        }
        return false;
    }
    // Passing an array to a [T] parameter: any length of the same element
    // type. ([T, N] parameters need exactly N; sameType above covers that.)
    if (isArrayType((*original)->expressionType) && isArrayType(target)) {
        auto from = std::static_pointer_cast<const ArrayType>((*original)->expressionType);
        auto to = std::static_pointer_cast<const ArrayType>(target);
        return to->size == 0 && sameType(from->arrayType, to->arrayType);
    }

    // An array converts to a pointer to its first element: [T, N] -> (T).
    if (isArrayType((*original)->expressionType) && isPointerType(target)) {
        auto array = std::static_pointer_cast<const ArrayType>((*original)->expressionType);
        auto pointee = std::static_pointer_cast<const PointerType>(target)->pointingType;
        if (sameType(array->arrayType, pointee)) {
            cast(original, target);
            return true;
        }
        return false;
    }

    // A string is its bytes: str <-> (u8), and a [u8, N] array to str.
    auto bytePointer = [](const TypePtr& t) {
        return isPointerType(t)
            && isFundamental(std::static_pointer_cast<const PointerType>(t)->pointingType, BasicType::U8);
    };
    {
        const TypePtr& source = (*original)->expressionType;
        bool toStr = isFundamental(target, BasicType::String);
        if ((toStr && bytePointer(source)) || (bytePointer(target) && isFundamental(source, BasicType::String))
            || (toStr && isArrayType(source)
                && isFundamental(std::static_pointer_cast<const ArrayType>(source)->arrayType, BasicType::U8))) {
            cast(original, target);
            return true;
        }
    }

    // `(null)` is C's `void *`: any pointer (and a string) converts to it,
    // and it converts to any pointer and to a string.
    auto voidPointer = [](const TypePtr& t) {
        return isPointerType(t)
            && isFundamental(std::static_pointer_cast<const PointerType>(t)->pointingType, BasicType::Null);
    };
    const TypePtr& from = (*original)->expressionType;
    if ((voidPointer(target) && (isPointerType(from) || isFundamental(from, BasicType::String) || isFunctionType(from)))
        || (voidPointer(from) && (isFundamental(target, BasicType::String) || isFunctionType(target)))) {
        cast(original, target);
        return true;
    }

    // A pointer to a class converts to a pointer to any class it inherits
    // from: the object starts with its ancestors' fields.
    if (isPointerType(from) && isPointerType(target)) {
        const StructLayout* fromClass = structLayout(std::static_pointer_cast<const PointerType>(from)->pointingType);
        const StructLayout* toClass = structLayout(std::static_pointer_cast<const PointerType>(target)->pointingType);
        if (fromClass && toClass && fromClass != toClass && fromClass->isOrDerivesFrom(toClass)) {
            cast(original, target);
            return true;
        }
    }

    // Pointers convert only to the same pointer type, or from `&null` to any
    // pointer type.
    if (isPointerType((*original)->expressionType) && isPointerType(target)) {
        auto common = getCommonPointerType((*original)->expressionType, target);
        if (common && sameType(*common, target)) {
            cast(original, target);
            return true;
        }
    }
    return false;
}

void SemanticAnalyzer::cast(ExpressionPtr* original, TypePtr target) {
    auto castExpr = std::make_unique<CastExpression>(std::move(*original), target);
    castExpr->expressionType = target;
    *original = std::move(castExpr);
}

} // namespace Fractal
