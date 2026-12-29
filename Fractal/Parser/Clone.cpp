// Clone.cpp
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include "Clone.h"

namespace Fractal {

ExpressionPtr cloneExpression(const Expression* e, const CloneHook& hook) {
    if (!e) return nullptr;
    if (hook)
        if (ExpressionPtr other = hook(*e)) return other;
    bool ok = true;
    // A child that must exist; clears `ok` if it can't be copied.
    auto copy = [&](const ExpressionPtr& child) {
        ExpressionPtr result = cloneExpression(child.get(), hook);
        if (child && !result) ok = false;
        return result;
    };
    ExpressionPtr result;
    if (auto* n = dynamic_cast<const IntegerLiteral*>(e)) {
        auto literal = std::make_unique<IntegerLiteral>(n->value, n->position);
        literal->isBoolean = n->isBoolean;
        result = std::move(literal);
    } else if (auto* n = dynamic_cast<const FloatLiteral*>(e)) {
        result = std::make_unique<FloatLiteral>(n->value, n->position);
    } else if (auto* n = dynamic_cast<const StringLiteral*>(e)) {
        result = std::make_unique<StringLiteral>(n->value, n->position);
    } else if (auto* n = dynamic_cast<const CharacterLiteral*>(e)) {
        result = std::make_unique<CharacterLiteral>(n->value, n->position);
    } else if (auto* n = dynamic_cast<const NullPointer*>(e)) {
        result = std::make_unique<NullPointer>(n->position);
    } else if (auto* n = dynamic_cast<const Identifier*>(e)) {
        auto id = std::make_unique<Identifier>(n->idToken);
        id->typeArgs = n->typeArgs;
        result = std::move(id);
    } else if (auto* n = dynamic_cast<const UnaryOperation*>(e)) {
        result = std::make_unique<UnaryOperation>(n->operatorToken, copy(n->expression));
    } else if (auto* n = dynamic_cast<const BinaryOperation*>(e)) {
        ExpressionPtr left = copy(n->left);
        result = std::make_unique<BinaryOperation>(std::move(left), n->operatorToken, copy(n->right));
    } else if (auto* n = dynamic_cast<const MemberAccess*>(e)) {
        ExpressionPtr left = copy(n->left);
        result = std::make_unique<MemberAccess>(std::move(left), n->operatorToken, copy(n->right));
    } else if (auto* n = dynamic_cast<const IndexExpression*>(e)) {
        ExpressionPtr base = copy(n->expr);
        result = std::make_unique<IndexExpression>(std::move(base), n->bracketToken, copy(n->index));
    } else if (auto* n = dynamic_cast<const SliceExpression*>(e)) {
        ExpressionPtr base = copy(n->base), from = copy(n->from);
        result = std::make_unique<SliceExpression>(std::move(base), n->bracketToken, std::move(from), copy(n->to), n->inclusive);
    } else if (auto* n = dynamic_cast<const DereferenceExpression*>(e)) {
        result = std::make_unique<DereferenceExpression>(copy(n->expr), n->position);
    } else if (auto* n = dynamic_cast<const AddressOfExpression*>(e)) {
        result = std::make_unique<AddressOfExpression>(copy(n->expr), n->position);
    } else if (auto* n = dynamic_cast<const CastExpression*>(e)) {
        auto cast = std::make_unique<CastExpression>(copy(n->expr), n->target);
        cast->isExplicit = n->isExplicit;
        cast->position = n->position;
        result = std::move(cast);
    } else if (auto* n = dynamic_cast<const Call*>(e)) {
        ArgumentList arguments;
        for (const auto& argument : n->argumentList) {
            arguments.push_back(std::make_unique<Argument>(argument->name, copy(argument->expression)));
            arguments.back()->position = argument->position;
        }
        auto call = std::make_unique<Call>(n->funcToken, std::move(arguments));
        call->typeArgs = n->typeArgs;
        call->callee = copy(n->callee);
        result = std::move(call);
    } else if (auto* n = dynamic_cast<const ArrayList*>(e)) {
        std::vector<ArrayElement> elements;
        for (const auto& element : n->elements) elements.push_back({ copy(element.expression), element.pos });
        result = std::make_unique<ArrayList>(std::move(elements), n->position);
    } else if (auto* n = dynamic_cast<const ObjectLiteral*>(e)) {
        std::vector<ObjectLiteralField> fields;
        for (const auto& field : n->fields) fields.push_back({ field.name, copy(field.value) });
        auto object = std::make_unique<ObjectLiteral>(n->classToken, std::move(fields));
        object->typeArgs = n->typeArgs;
        result = std::move(object);
    } else if (auto* n = dynamic_cast<const InterpolatedString*>(e)) {
        std::vector<InterpolatedPart> parts;
        for (const auto& part : n->parts) parts.push_back({ part.text, copy(part.value), part.spec, part.specPosition, "" });
        result = std::make_unique<InterpolatedString>(std::move(parts), n->position);
    }
    return ok ? std::move(result) : nullptr;
}

} // namespace Fractal
