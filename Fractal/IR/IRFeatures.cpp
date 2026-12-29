// IRFeatures.cpp
// The IRBuilder's lowering of slices, `?`, `defer`, contracts, interpolated
// strings and function values, and the functions that report run-time errors.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include <algorithm>
#include <set>
#include "Analysis/BoundsCheckElimination.h"
#include "IRBuilder.h"

namespace Fractal {

using IR::Cond;
using IR::Instruction;
using IR::Op;
using IR::Value;

namespace {

Instruction make(Op op, Value dst = {}, Value a = {}, Value b = {}) {
    Instruction in;
    in.op = op;
    in.dst = std::move(dst);
    in.a = std::move(a);
    in.b = std::move(b);
    return in;
}

Instruction jump(Op op, const std::string& label, Value a = {}) {
    Instruction in = make(op, {}, std::move(a));
    in.label = label;
    return in;
}

Value number(int64_t value, Size size = Size::QWord) { return Value::makeConstant(value, size); }

} // namespace

// -- Reporting run-time errors --------------------------------------------------

// file, line, column: a handler's first arguments.
std::vector<Value> IRBuilder::locationArguments(const Position& pos) {
    const uint32_t column = pos.startIndex >= pos.lineIndexOffset ? pos.startIndex - pos.lineIndexOffset : 0;
    return {stringAddress(pos.sourceFilePath.filename().string()), number(pos.line), number(column + 1)};
}

void IRBuilder::failWithMessage(const char* handler, const std::string& message, const Position& pos) {
    Instruction in = make(Op::Call);
    in.label = handler;
    in.origin = newOrigin(IR::Origin::Kind::Check, pos, handler == ExtractErrorHandler
        ? "extract() makes sure the value is that variant; a match arm that names the value (`Some(x) =>`) doesn't need to"
        : "the condition isn't known to hold when the program is compiled");
    in.args = locationArguments(pos);
    in.args.push_back(stringAddress(message));
    in.noReturn = true;
    emit(std::move(in));
}

// The end of a handler: prints to stderr (on Windows, stdout) and exits.
void IRBuilder::reportAndExit(const std::string& format, std::vector<Value> args, int code) {
    args.insert(args.begin(), stringAddress(format));
    if (m_options.reportWithDprintf) args.insert(args.begin(), number(2, Size::DWord));
    call(m_options.reportWithDprintf ? "dprintf" : "printf", std::move(args), Size::None);
    Instruction stop = make(Op::Call);
    stop.label = "exit";
    stop.args = {number(code, Size::DWord)};
    stop.noReturn = true;
    addExternal("exit");
    emit(std::move(stop));
    emit(make(Op::Return, {}, number(0, Size::DWord)));
    m_function = nullptr;
}

void IRBuilder::addMessageHandler(const char* name, int code) {
    m_program.functions.push_back({});
    m_function = &m_program.functions.back();
    m_function->name = name;
    m_line = 0; // generated: no source line
    std::vector<Value> args;
    for (const char* parameter : {"file", "line", "column", "message"}) args.push_back(newTemp(Size::QWord, parameter));
    m_function->params = args;
    reportAndExit("%s:%lld:%lld: %s\n", args, code);
}

void IRBuilder::addSliceErrorHandler() {
    m_program.functions.push_back({});
    m_function = &m_program.functions.back();
    m_function->name = SliceErrorHandler;
    m_line = 0;
    std::vector<Value> args;
    for (const char* parameter : {"file", "line", "column", "from", "to", "size"}) args.push_back(newTemp(Size::QWord, parameter));
    m_function->params = args;
    reportAndExit("%s:%lld:%lld: slice %lld..%lld is out of bounds for an array of %lld elements\n", args, BoundsErrorExitCode);
}

// -- Small helpers ----------------------------------------------------------------

Value IRBuilder::stringAddress(const std::string& text) {
    Instruction in = make(Op::StringAddress, newTemp(Size::QWord));
    in.label = internString(text);
    Value result = in.dst;
    emit(std::move(in));
    return result;
}

// A call of a C function.
Value IRBuilder::call(const std::string& function, std::vector<Value> args, Size result, std::vector<bool> argFloat) {
    Instruction in = make(Op::Call);
    in.label = function;
    in.args = std::move(args);
    in.argFloat = std::move(argFloat);
    if (result != Size::None) in.dst = newTemp(result);
    Value dst = in.dst;
    addExternal(function);
    emit(std::move(in));
    return dst;
}

// -- Statements ---------------------------------------------------------------------

void IRBuilder::visit(ForStatement& node) { visitStatement(node.lowered.get()); }

void IRBuilder::visit(DeferStatement& node) {
    if (!m_destroyScopes.empty()) m_destroyScopes.back().push_back({{}, "", node.body.get()});
}

void IRBuilder::visit(ContractStatement& node) {
    if (!m_options.contracts) return;
    std::string ok = newLabel("Holds");
    emit(jump(Op::JumpIfNotZero, ok, generate(node.condition.get())));
    failWithMessage(ContractErrorHandler, node.message, node.position);
    emit(jump(Op::Label, ok));
}

void IRBuilder::visit(ExampleDefinition& node) {
    (void)node; // `Fractal test` makes a program of them; others leave them out
}

// -- Slices ---------------------------------------------------------------------------

void IRBuilder::visit(SliceExpression& node) {
    m_result = evaluateSlice(node);
}

// The slice's address; its size waits in m_sliceSizes for arraySize().
Value IRBuilder::evaluateSlice(SliceExpression& node) {
    const TypePtr& type = node.base->expressionType;
    const bool array = isArrayType(type);
    // Everything is copied out of variables a later part may change.
    auto snapshot = [&](Value v) {
        if (!v || v.isConstant()) return v;
        Value copy = newTemp(Size::QWord);
        emit(make(Op::Copy, copy, v));
        return copy;
    };
    Value base = snapshot(array ? address(node.base.get()) : generate(node.base.get()));
    Value size = array ? arraySize(node.base.get()) : Value{};
    Value from = node.from ? snapshot(generate(node.from.get())) : number(0);
    Value to = node.to ? snapshot(generate(node.to.get())) : size;
    if (!base || !from || !to) return {};
    if (node.to && node.inclusive) {
        if (to.isConstant()) {
            to = number(to.constant + 1);
        } else {
            Value after = newTemp(Size::QWord);
            emit(make(Op::Add, after, to, number(1)));
            to = after;
        }
    }

    // from <= to <= size, compared as unsigned numbers so neither can be
    // negative. Constants were checked by the analyzer.
    if (m_options.boundsChecks) {
        std::string fail = newLabel("BadSlice"), ok = newLabel("Slice");
        bool checks = false;
        auto check = [&](Value a, const Value& b) {
            if (a == b || (a.isConstant() && (b.isConstant() || a.constant == 0))) return;
            if (a.isConstant()) { // a comparison's left side isn't a constant
                Value copy = newTemp(Size::QWord);
                emit(make(Op::Copy, copy, a));
                a = copy;
            }
            Instruction test = make(Op::Compare, newTemp(Size::DWord), a, b);
            test.cond = Cond::BelowEqual;
            Value holds = test.dst;
            emit(std::move(test));
            emit(jump(Op::JumpIfZero, fail, holds));
            checks = true;
        };
        check(from, to);
        if (size && node.to) check(to, size);
        if (checks) {
            emit(jump(Op::Jump, ok));
            emit(jump(Op::Label, fail));
            Instruction in = make(Op::Call);
            in.label = SliceErrorHandler;
            in.origin = newOrigin(IR::Origin::Kind::Check, node.bracketToken.position, "a slice must be inside its array");
            in.args = locationArguments(node.bracketToken.position);
            for (const Value& v : {from, to, size ? size : to}) in.args.push_back(v);
            in.noReturn = true;
            emit(std::move(in));
            emit(jump(Op::Label, ok));
        }
    }

    const int64_t elementBytes = typeByteSize(std::static_pointer_cast<const ArrayType>(node.expressionType)->arrayType);
    Value length = to;
    if (!(from.isConstant() && from.constant == 0)) {
        if (from.isConstant() && to.isConstant()) {
            length = number(to.constant - from.constant);
        } else {
            Value start = from;
            if (to.isConstant()) { // `sub` works in place on its left side
                Value end = newTemp(Size::QWord);
                emit(make(Op::Copy, end, to));
                to = end;
            }
            length = newTemp(Size::QWord);
            emit(make(Op::Sub, length, to, start));
        }
        Value offset = number(from.constant * elementBytes);
        if (!from.isConstant()) {
            offset = from;
            if (elementBytes > 1) {
                offset = newTemp(Size::QWord);
                emit(make(Op::Mul, offset, from, number(elementBytes)));
            }
        }
        Value start = newTemp(Size::QWord);
        emit(make(Op::Add, start, base, offset));
        base = start;
    }
    m_sliceSizes[&node] = length;
    return base;
}

// -- `value?` ------------------------------------------------------------------------------

IRBuilder::Place IRBuilder::tryPlace(TryExpression& node) {
    Place object = placeOf(node.expr.get());
    std::string ok = newLabel("Succeeded");
    Instruction test = make(Op::Compare, newTemp(Size::DWord), loadAt(object, 0, Size::DWord),
                            number(node.info->values[node.success].second, Size::DWord));
    test.cond = Cond::Equal;
    Value succeeded = test.dst;
    emit(std::move(test));
    emit(jump(Op::JumpIfNotZero, ok, succeeded));

    // The failure, as the function's own type of result.
    Place result{{}, m_returnSlot};
    if (const TypePtr& error = node.info->payloads[node.failure])
        copyValue(shifted(result, node.returnInfo->payloadOffset), shifted(object, node.info->payloadOffset), error);
    storeConstant(result, 0, Size::DWord, node.returnInfo->values[node.returnFailure].second);
    destroyScopes(0);
    emit(make(Op::Return));
    emit(jump(Op::Label, ok));
    return shifted(object, node.info->payloadOffset);
}

void IRBuilder::copyValue(const Place& to, const Place& from, const TypePtr& type) {
    if (isAggregateType(type)) {
        copyObject(to, from, type);
        return;
    }
    Value value = loadAt(from, 0, typeSize(type));
    if (to.stack) emit(make(Op::Copy, Value::makeStackObject(to.stack.id, to.stack.offset, value.size), value));
    else emit(make(Op::Store, {}, to.address, value));
}

void IRBuilder::visit(TryExpression& node) {
    Place place = tryPlace(node);
    if (isAggregateType(node.expressionType)) {
        m_result = place.stack ? place.stack : place.address;
        return;
    }
    m_result = loadAt(place, 0, typeSize(node.expressionType));
}

// -- `$"x = {x}"` ------------------------------------------------------------------------------

// "true" / "false", or the name of an enum's value ("?" if it has none).
Value IRBuilder::valueName(const Value& value, const TypePtr& type) {
    std::vector<std::pair<int64_t, std::string>> names;
    std::string otherwise = "?";
    if (isBoolType(type)) {
        names = {{0, "false"}};
        otherwise = "true";
    } else {
        const EnumInfo* info = isEnumType(type) ? std::static_pointer_cast<const EnumType>(type)->info
                                                : structLayout(type)->enumInfo;
        for (const auto& [name, constant] : info->values) names.emplace_back(constant, name);
    }
    if (value.isConstant()) {
        for (const auto& [constant, name] : names)
            if (constant == value.constant) otherwise = name;
        return stringAddress(otherwise);
    }
    Value result = newTemp(Size::QWord);
    const std::string end = newLabel("Named");
    for (const auto& [constant, name] : names) {
        const std::string next = newLabel("NextName");
        Instruction test = make(Op::Compare, newTemp(Size::DWord), value, number(constant, value.size));
        test.cond = Cond::Equal;
        Value same = test.dst;
        emit(std::move(test));
        emit(jump(Op::JumpIfZero, next, same));
        emit(make(Op::Copy, result, stringAddress(name)));
        emit(jump(Op::Jump, end));
        emit(jump(Op::Label, next));
    }
    emit(make(Op::Copy, result, stringAddress(otherwise)));
    emit(jump(Op::Label, end));
    return result;
}

void IRBuilder::interpolationArguments(InterpolatedString& node, std::string& format, std::vector<Value>& args,
                                       std::vector<bool>& argFloat) {
    auto writeText = [&](const std::string& text) {
        for (char c : text) format += c == '%' ? "%%" : std::string(1, c);
    };
    for (size_t k = 0; k < node.parts.size(); k++) {
        InterpolatedPart& part = node.parts[k];
        writeText(part.text);
        if (!part.value) continue;
        format += part.conversion;
        const TypePtr& type = part.value->expressionType;
        const bool variant = isStructType(type); // an enum carrying values: its tag
        Value value = variant ? loadAt(placeOf(part.value.get()), 0, Size::DWord) : generate(part.value.get());
        if (!value) return;
        if (variant || isBoolType(type) || isEnumType(type)) {
            value = valueName(value, type);
        } else if (k + 2 < node.parts.size() && !value.isConstant()) { // a later part may change the variable
            Value copy = newTemp(value.size);
            emit(make(Op::Copy, copy, value));
            value = copy;
        }
        args.push_back(value);
        argFloat.push_back(isFloatType(type));
    }
}

void IRBuilder::printInterpolated(InterpolatedString& node, const std::string& end) {
    const size_t strings = m_temporaryStrings.size();
    std::string format;
    std::vector<Value> args{{}};
    std::vector<bool> argFloat{false};
    interpolationArguments(node, format, args, argFloat);
    args[0] = stringAddress(format + end);
    m_result = call("printf", args, Size::DWord, argFloat);
    m_temporaryStrings.resize(strings);
}

// Measured with snprintf, then written into memory from malloc.
void IRBuilder::visit(InterpolatedString& node) {
    if (node.printed) {
        printInterpolated(node, "");
        return;
    }
    std::string format;
    std::vector<Value> args{number(0), number(0), {}};
    std::vector<bool> argFloat{false, false, false};
    interpolationArguments(node, format, args, argFloat);
    args[2] = stringAddress(format);
    Value length = call("snprintf", args, Size::DWord, argFloat);
    Value wide = newTemp(Size::QWord), bytes = newTemp(Size::QWord);
    emit(make(Op::SignExtend, wide, length));
    emit(make(Op::Add, bytes, wide, number(1)));
    m_origin = newOrigin(IR::Origin::Kind::Allocation, node.position,
                         "This makes a new string on every turn of a loop, which allocates memory; print it directly, "
                         "or build the text with a StringBuilder");
    Value text = call("malloc", {bytes}, Size::QWord);
    m_origin = 0;
    args[0] = text;
    args[1] = bytes;
    call("snprintf", args, Size::None, argFloat);
    if (node.temporary) m_temporaryStrings.push_back(text);
    m_result = text;
}

// -- Function values -----------------------------------------------------------------------------

// A function value points at a record: the address of the function's code,
// then what it captured. Functions that capture nothing share one record in
// the data section.
Value IRBuilder::functionRecord(const std::string& function) {
    const std::string name = function + ".value";
    if (m_functionRecords.emplace(name, function).second) {
        GlobalVariable record{name, Size::QWord, {}, 0};
        record.function = function;
        m_program.globals.push_back(std::move(record));
    }
    return Value::makeGlobal(name, Size::QWord);
}

void IRBuilder::visit(LambdaExpression& node) {
    const bool onStack = m_stackClosure == &node;
    m_stackClosure = nullptr;
    if (node.captures.empty()) {
        Value record = functionRecord(node.functionName);
        m_result = newTemp(Size::QWord);
        emit(make(node.codeAddress ? Op::Copy : Op::AddressOf, m_result, record));
        return;
    }
    m_result = closure(node, onStack);
}

Value IRBuilder::closure(LambdaExpression& node, bool onStack) {
    Place record;
    if (onStack) record.stack = newStackObject(node.recordSize);
    else {
        m_origin = newOrigin(IR::Origin::Kind::Allocation, node.token.position,
                             "This allocates memory on every turn of a loop, to keep the variables this function uses "
                             "from around it; make the function before the loop");
        record.address = call("malloc", {number(node.recordSize)}, Size::QWord);
        m_origin = 0;
    }
    auto store = [&](int64_t offset, const Value& value) {
        if (record.stack) emit(make(Op::Copy, Value::makeStackObject(record.stack.id, offset, value.size), value));
        else emit(make(Op::Store, {}, placeAddress(record, offset), value));
    };
    Value code = newTemp(Size::QWord);
    emit(make(Op::Copy, code, functionRecord(node.functionName)));
    store(0, code);
    for (const Capture& capture : node.captures) {
        Identifier variable(Token{IDENTIFIER, capture.outerName, node.token.position});
        variable.expressionType = capture.type;
        if (isAggregateType(capture.type)) {
            copyObject(shifted(record, capture.offset), placeOf(&variable), capture.type);
            continue;
        }
        Value value = newTemp(typeSize(capture.type));
        emit(make(Op::Copy, value, generate(&variable)));
        store(capture.offset, value);
    }
    return placeAddress(record);
}

// True unless every use of the variable `name` in `body` calls it, or passes
// it to a function that only calls it.
bool IRBuilder::keeps(const std::string& name, Statement* body) {
    size_t uses = 0, calls = 0;
    bool kept = false;
    auto names = [&](Expression* e) {
        auto* id = dynamic_cast<Identifier*>(e);
        return id && !id->isFunction && id->idToken.value == name;
    };
    forEachInStatement(
        body,
        [&](Expression* e) {
            if (names(e)) uses++;
            if (auto* lambda = dynamic_cast<LambdaExpression*>(e))
                for (const Capture& capture : lambda->captures) kept |= capture.outerName == name;
            auto* call = dynamic_cast<Call*>(e);
            if (!call) return;
            if (names(call->callee.get())) calls++;
            else if (call->callee) return;
            for (size_t i = 0; i < call->argumentList.size(); i++)
                if (!call->callee && names(call->argumentList[i]->expression.get()) && !keepsArgument(call->funcToken.value, i)) calls++;
        },
        [](VariableDefinition&) {});
    return kept || uses != calls;
}

bool IRBuilder::keepsArgument(const std::string& function, size_t index) {
    auto definition = m_definitions.find(function);
    if (definition == m_definitions.end()) return true; // a C function
    const FunctionDefinition& f = *definition->second;
    if (index >= f.parameterList.size() || !f.functionBody) return true;
    // Until it is known (a function passing it to itself), assume it does.
    auto [found, added] = m_keeps.try_emplace({function, index}, true);
    if (!added) return found->second;
    const bool result = keeps(f.parameterList[index]->nameToken.value, f.functionBody.get());
    return m_keeps[{function, index}] = result;
}

} // namespace Fractal
