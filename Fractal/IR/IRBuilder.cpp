// IRBuilder.cpp
// AST -> three-address IR. See IRBuilder.h for the invariants.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include <bit>
#include <set>
#include <functional>
#include "IRBuilder.h"
#include "Analysis/AnalyzerHelpers.h"
#include "Analysis/BoundsCheckElimination.h"

#include <algorithm>

namespace Fractal {

using IR::Cond;
using IR::Instruction;
using IR::Op;
using IR::Value;

// -- Small helpers ------------------------------------------------------------

static Size sizeOf(const Expression& e) {
    return e.expressionType ? typeSize(e.expressionType) : Size::DWord;
}

static Cond comparison(TokenType type, bool isUnsigned = false) {
    switch (type) {
    case LESS:          if (isUnsigned) return Cond::Below; break;
    case LESS_EQUAL:    if (isUnsigned) return Cond::BelowEqual; break;
    case GREATER:       if (isUnsigned) return Cond::Above; break;
    case GREATER_EQUAL: if (isUnsigned) return Cond::AboveEqual; break;
    default: break;
    }
    switch (type) {
    case EQUAL_EQUAL:   return Cond::Equal;
    case BANG_EQUAL:    return Cond::NotEqual;
    case LESS:          return Cond::Less;
    case LESS_EQUAL:    return Cond::LessEqual;
    case GREATER:       return Cond::Greater;
    default:            return Cond::GreaterEqual;
    }
}

// True if evaluating `e` may assign to a variable: it contains an assignment
// or a call (which may write globals or through pointers).
static bool mayWrite(Expression* e) {
    if (!e) return false;
    if (dynamic_cast<Assignment*>(e) || dynamic_cast<Call*>(e)) return true;
    if (auto* n = dynamic_cast<BinaryOperation*>(e)) return mayWrite(n->left.get()) || mayWrite(n->right.get());
    if (auto* n = dynamic_cast<UnaryOperation*>(e)) return mayWrite(n->expression.get());
    if (auto* n = dynamic_cast<CastExpression*>(e)) return mayWrite(n->expr.get());
    if (auto* n = dynamic_cast<DereferenceExpression*>(e)) return mayWrite(n->expr.get());
    if (auto* n = dynamic_cast<AddressOfExpression*>(e)) return mayWrite(n->expr.get());
    if (auto* n = dynamic_cast<IndexExpression*>(e)) return mayWrite(n->expr.get()) || mayWrite(n->index.get());
    if (auto* n = dynamic_cast<MemberAccess*>(e)) return mayWrite(n->left.get()); // right: a field name
    if (auto* n = dynamic_cast<ObjectLiteral*>(e)) {
        if (n->initCall) return true; // runs init()
        for (auto& field : n->fields)
            if (mayWrite(field.value.get())) return true;
        return false;
    }
    if (dynamic_cast<CompoundValue*>(e)) return false;
    if (auto* n = dynamic_cast<EnumValue*>(e)) return mayWrite(n->payload.get());
    if (auto* n = dynamic_cast<EnumExtract*>(e)) return mayWrite(n->object.get());
    if (auto* n = dynamic_cast<TryExpression*>(e)) return mayWrite(n->expr.get());
    if (auto* n = dynamic_cast<SliceExpression*>(e))
        return mayWrite(n->base.get()) || mayWrite(n->from.get()) || mayWrite(n->to.get());
    if (auto* n = dynamic_cast<InterpolatedString*>(e))
        return std::any_of(n->parts.begin(), n->parts.end(), [](const auto& part) { return mayWrite(part.value.get()); });
    if (auto* n = dynamic_cast<ArrayList*>(e))
        return std::any_of(n->elements.begin(), n->elements.end(), [](const auto& x) { return mayWrite(x.expression.get()); });
    return false;
}

static Instruction make(Op op, Value dst = {}, Value a = {}, Value b = {}) {
    Instruction in;
    in.op = op;
    in.dst = std::move(dst);
    in.a = std::move(a);
    in.b = std::move(b);
    return in;
}

static bool comparisonOperator(TokenType t) {
    return t == LESS || t == LESS_EQUAL || t == GREATER || t == GREATER_EQUAL
        || t == EQUAL_EQUAL || t == BANG_EQUAL;
}

static Instruction jump(Op op, const std::string& label, Value a = {}) {
    Instruction in = make(op, {}, std::move(a));
    in.label = label;
    return in;
}

void IRBuilder::emit(Instruction instruction) {
    instruction.line = m_line;
    if (!instruction.origin) instruction.origin = m_origin;
    if (m_function) m_function->body.push_back(std::move(instruction));
}

uint32_t IRBuilder::newOrigin(IR::Origin::Kind kind, const Position& at, const std::string& reason) {
    m_program.origins.push_back({kind, at, reason});
    return (uint32_t)m_program.origins.size();
}

// How line markers name `path`: relative to the source folder when it is
// inside it, else by file name. Always with '/' separators.
std::string IRBuilder::displayPath(const std::filesystem::path& path) const {
    if (path.empty()) return {};
    if (!m_options.sourceRoot.empty()) {
        std::error_code ec;
        std::filesystem::path root = std::filesystem::weakly_canonical(m_options.sourceRoot, ec);
        std::filesystem::path full = std::filesystem::weakly_canonical(path, ec);
        if (!ec) {
            std::filesystem::path relative = full.lexically_relative(root);
            if (!relative.empty() && *relative.begin() != "..")
                return relative.generic_string();
        }
    }
    return path.filename().generic_string();
}

void IRBuilder::visitStatement(Statement* statement) {
    if (!statement) return;
    const uint32_t outer = m_line;
    if (statement->line) m_line = statement->line;
    statement->accept(*this);
    m_line = outer;
}

Value IRBuilder::newTemp(Size size, const std::string& name) {
    // The analyzer makes parameter names unique ("n.0"); show the source
    // name in the IR listing. Lookups use the unique name via m_locals.
    std::string display = name;
    size_t dot = name.rfind('.');
    if (dot != std::string::npos && dot + 1 < name.size()
        && name.find_first_not_of("0123456789", dot + 1) == std::string::npos)
        display = name.substr(0, dot);
    m_function->temps.push_back({size, display, false});
    return Value::makeTemp((uint32_t)m_function->temps.size() - 1, size);
}

void IRBuilder::describeTemp(const Value& temp, const std::string& type, uint32_t line, bool indirect) {
    IR::TempInfo& info = m_function->temps[temp.id];
    info.type = type;
    info.line = line;
    info.indirect = indirect;
}

std::string IRBuilder::newLabel(const std::string& prefix) {
    return "." + prefix + std::to_string(++m_labelIndex);
}

Value IRBuilder::lookupVariable(const std::string& name) {
    auto local = m_locals.find(name);
    if (local != m_locals.end()) return local->second;
    auto global = m_globals.find(name);
    if (global != m_globals.end()) return global->second;
    return {};
}

std::string IRBuilder::internString(const std::string& str) {
    auto it = m_program.strings.find(str);
    if (it != m_program.strings.end()) return it->second;
    // A counter, not the table's size: pruneUnused() may remove entries.
    std::string label = "Lstr." + std::to_string(m_stringIndex++);
    m_program.strings[str] = label;
    return label;
}

void IRBuilder::notImplemented(const std::string& what, const Position& pos) {
    if (m_errorHandler)
        m_errorHandler->reportError(
            {"Code generation for '" + what + "' is not implemented yet", pos});
    m_result = {};
}

Value IRBuilder::generate(Expression* expression) {
    if (!expression) return {};
    Value saved = std::move(m_result);
    m_result = {};
    expression->accept(*this);
    Value result = std::move(m_result);
    m_result = std::move(saved);
    return result;
}

Value IRBuilder::generateBefore(Expression* expression, Expression* later) {
    Value value = generate(expression);
    bool isVariable = (value.isTemp() && !m_function->temps[value.id].name.empty())
                   || value.kind == IR::ValueKind::Global
                   || value.kind == IR::ValueKind::StackObject;
    if (isVariable && mayWrite(later)) {
        Value copy = newTemp(value.size);
        emit(make(Op::Copy, copy, value));
        return copy;
    }
    return value;
}

// -- Entry point --------------------------------------------------------------

IR::Program IRBuilder::build(const ProgramFile& program) {
    m_program = IR::Program{};
    m_globals.clear();
    m_labelIndex = 0;
    m_stringIndex = 0;
    m_definitions.clear();
    m_functionRecords.clear();
    m_blockOf = nullptr;
    m_keeps.clear();
    for (auto& definition : program.definitions) {
        if (auto* f = dynamic_cast<FunctionDefinition*>(definition.get())) m_definitions[f->nameToken.value] = f;
        else if (auto* c = dynamic_cast<ClassDefinition*>(definition.get()))
            for (auto& [member, access] : c->definitions)
                if (auto* method = dynamic_cast<FunctionDefinition*>(member.get())) m_definitions[method->nameToken.value] = method;
    }
    for (auto& definition : program.definitions)
        definition->accept(*this);
    // Unused library code goes first, so a handler only comes along when
    // code that is kept calls it.
    pruneUnused();
    auto called = [&](const std::string& handler) {
        for (const auto& f : m_program.functions)
            for (const auto& in : f.body)
                if (in.op == Op::Call && in.label == handler) return true;
        return false;
    };
    if (called(BoundsErrorHandler)) addBoundsErrorHandler();
    if (called(SliceErrorHandler)) addSliceErrorHandler();
    if (called(ExtractErrorHandler)) addMessageHandler(ExtractErrorHandler, ExtractErrorExitCode);
    if (called(ContractErrorHandler)) addMessageHandler(ContractErrorHandler, ContractErrorExitCode);
    return std::move(m_program);
}

// -- Definitions --------------------------------------------------------------

void IRBuilder::visit(FunctionDefinition& node) {
    m_program.functions.push_back({});
    m_function = &m_program.functions.back();
    m_function->name = node.nameToken.value;
    m_function->library = node.fromLibrary;
    m_function->line = node.line;
    m_function->file = displayPath(node.nameToken.position.sourceFilePath);
    m_line = node.line;
    m_locals.clear();
    m_arrayParameters.clear();
    m_objectParameters.clear();
    m_loops.clear();
    m_destroyScopes.clear();
    m_sliceSizes.clear();
    m_temporaryStrings.clear();
    m_returnSlot = {};

    // A function returning an object builds it where its caller says.
    if (isStructType(node.returnType)) {
        m_returnSlot = newTemp(Size::QWord, "result");
        m_function->params.push_back(m_returnSlot);
    }

    // Parameters are ordinary temps; the CodeGenerator fills them from the
    // calling convention's registers and stack slots. An array parameter is
    // two of them: the address of the first element and the element count.
    for (auto& param : node.parameterList) {
        if (isArrayType(param->type)) {
            const std::string& name = param->nameToken.value;
            std::string base = name.substr(0, name.rfind('.'));
            ArrayParameter array{newTemp(Size::QWord, base), newTemp(Size::QWord, base + ".size")};
            describeTemp(array.pointer, param->type->typeName(), node.line, true);
            describeTemp(array.size, "i64", node.line);
            m_function->params.push_back(array.pointer);
            m_function->params.push_back(array.size);
            m_arrayParameters[name] = array;
            continue;
        }
        // An object parameter is the address of the caller's copy.
        if (isStructType(param->type)) {
            Value pointer = newTemp(Size::QWord, param->nameToken.value);
            describeTemp(pointer, param->type->typeName(), node.line, true);
            m_function->params.push_back(pointer);
            m_objectParameters[param->nameToken.value] = pointer;
            continue;
        }
        Value temp = newTemp(typeSize(param->type), param->nameToken.value);
        describeTemp(temp, param->type->typeName(), node.line);
        m_function->params.push_back(temp);
        m_locals[param->nameToken.value] = temp;
    }

    // A lambda gets its record last; what it captured is read from there.
    if (!node.captures.empty()) {
        Value record = newTemp(Size::QWord, "captured");
        m_function->params.push_back(record);
        for (const Capture& capture : node.captures) {
            if (!isAggregateType(capture.type)) {
                Value value = newTemp(typeSize(capture.type), capture.innerName);
                describeTemp(value, capture.type->typeName(), node.line);
                emit(make(Op::Load, value, placeAddress({{}, record}, capture.offset)));
                m_locals[capture.innerName] = value;
                continue;
            }
            Value at = placeAddress({{}, record}, capture.offset);
            if (isStructType(capture.type)) m_objectParameters[capture.innerName] = at;
            else m_arrayParameters[capture.innerName] = {at, {}};
        }
    }

    // Drop the checks the function's own loop / if conditions make redundant.
    if (m_options.boundsChecks && m_options.eliminateRedundantChecks) {
        std::set<std::string> globals;
        for (const auto& [name, value] : m_globals) globals.insert(name);
        eliminateBoundsChecks(node, globals, m_options.contracts);
    }

    visitStatement(node.functionBody.get());

    // Falling off the end returns 0 (only reachable for functions without a
    // return type; the analyzer requires a return everywhere else).
    if (m_function->body.empty() || m_function->body.back().op != Op::Return)
        emit(make(Op::Return, {}, Value::makeConstant(0, Size::DWord)));
    m_function = nullptr;
    m_line = 0;
}

void IRBuilder::visit(VariableDefinition& node) {
    Size size = typeSize(node.variableType);

    // Globals go to the data section with their analyzer-folded value.
    if (node.isGlobal) {
        GlobalVariable global{node.nameToken.value, size, {}, 0};
        if (isStructType(leafElementType(node.variableType))) {
            // An object (or array of them): zero, except fields with an
            // initial value. The image is in 4-byte units (object sizes are
            // multiples of 4).
            int64_t bytes = typeByteSize(node.variableType);
            std::vector<int64_t> image((size_t)bytes, 0); // one entry per byte
            bool any = false;
            auto put = [&](int64_t offset, Size sz, int64_t value, const std::string& symbol) {
                any = true;
                if (!symbol.empty()) { // a vtable pointer: the linker fills in its address
                    global.addresses.push_back({offset, symbol});
                    return;
                }
                for (int64_t k = 0; k < (int64_t)sz; k++) // little-endian
                    image[(size_t)(offset + k)] = (uint8_t)((uint64_t)value >> (8 * k));
            };
            // An initializer's pieces already include the initial values of
            // the fields it doesn't give.
            if (node.initializer)
                for (const auto& piece : node.constantPieces)
                    put(piece.offset, piece.size, piece.value, piece.symbol);
            else
                forEachInitialValue(node.variableType, 0, put);
            global.elementSize = Size::Byte;
            if (any) global.values = std::move(image);
            else global.zeroBytes = bytes;
        } else if (isArrayType(node.variableType)) {
            global.elementSize = typeSize(leafElementType(node.variableType));
            global.values = node.constantValues;
            if (global.values.empty()) global.zeroBytes = typeByteSize(node.variableType);
        } else {
            global.values = {node.constantValue};
        }
        global.type = node.variableType->typeName();
        m_program.globals.push_back(std::move(global));
        m_globals[node.nameToken.value] = Value::makeGlobal(node.nameToken.value, size);
        return;
    }

    // A slice: the address of its first element and its size.
    m_arrayParameters.erase(node.nameToken.value); // of an earlier block
    if (auto* slice = dynamic_cast<SliceExpression*>(node.initializer.get()); slice && isArrayType(node.variableType)) {
        Value pointer = address(slice), length = arraySize(slice);
        if (!pointer || !length) return;
        ArrayParameter view{newTemp(Size::QWord, node.nameToken.value), newTemp(Size::QWord, node.nameToken.value + ".size")};
        describeTemp(view.pointer, node.variableType->typeName(), node.line, true);
        describeTemp(view.size, "i64", node.line);
        emit(make(Op::Copy, view.pointer, pointer));
        emit(make(Op::Copy, view.size, length));
        m_locals.erase(node.nameToken.value);
        m_arrayParameters[node.nameToken.value] = view;
        return;
    }

    // Local arrays and class objects are stack objects: memory that is only
    // reached through its address or a constant offset.
    if (isAggregateType(node.variableType)) {
        Value object = newStackObject(typeByteSize(node.variableType));
        m_function->stackObjectInfo.resize(m_function->stackObjects.size());
        m_function->stackObjectInfo.back() = {node.nameToken.value, node.variableType->typeName(), node.line};
        if (dynamic_cast<ArrayList*>(node.initializer.get())
            || dynamic_cast<ObjectLiteral*>(node.initializer.get())
            || dynamic_cast<EnumValue*>(node.initializer.get())) {
            storeValue({object, {}}, node.initializer.get(), node.variableType);
        } else if (node.initializer) {
            // `let q = p;` copies; `let q = make();` builds in place.
            auto* call = dynamic_cast<Call*>(node.initializer.get());
            if (call && call->calleeType && isStructType(call->calleeType->returnType)) {
                m_resultTarget = object;
                generate(call);
            } else {
                copyObject({object, {}}, placeOf(node.initializer.get()),
                           node.variableType, node.nameToken.position);
            }
        } else {
            initializeObject({object, {}}, node.variableType);
        }
        // Declared after its initializer: `let p = p;` can't see itself.
        m_locals[node.nameToken.value] = object;
        // Destroyed when its block ends (or on return / break / continue).
        if (const StructLayout* layout = structLayout(node.variableType);
            layout && !layout->enumInfo && !m_destroyScopes.empty()) {
            if (!layout->destroyChain.empty())
                m_destroyScopes.back().push_back({{object, {}}, layout->destroyChain});
        }
        return;
    }

    Value variable = newTemp(size, node.nameToken.value);
    describeTemp(variable, node.variableType->typeName(), node.line);
    m_locals[node.nameToken.value] = variable;
    if (node.initializer) {
        // Its record can live in the frame if the variable is only called.
        if (dynamic_cast<LambdaExpression*>(node.initializer.get()) && m_blockOf && !keeps(node.nameToken.value, m_blockOf))
            m_stackClosure = node.initializer.get();
        Value init = generate(node.initializer.get());
        if (init) emit(make(Op::Copy, variable, init));
    }
}

void IRBuilder::visit(GenericDefinition& node) {
    (void)node; // a template: the analyzer added its instances to the program
}

void IRBuilder::visit(EnumDefinition& node) {
    (void)node; // enum values are constants in the code that uses them
}

void IRBuilder::visit(ClassDefinition& node) {
    // Methods are functions named "Class.method" (see the SemanticAnalyzer);
    // fields need no code.
    // A generic class's methods that nothing calls weren't checked: skip them.
    for (auto& [definition, access] : node.definitions)
        if (auto* method = dynamic_cast<FunctionDefinition*>(definition.get());
            method && (!method->lazy || method->analyzed))
            definition->accept(*this);

    // A class with virtual methods: its vtable, the address of each slot's
    // function, in the data section.
    const StructLayout& layout = node.layout;
    if (layout.vtableSymbol.empty()) return;
    GlobalVariable vtable{layout.vtableSymbol, Size::QWord,
                          std::vector<int64_t>(layout.vtable.size(), 0), 0, ""}; // no type: not a variable (-g)
    for (size_t slot = 0; slot < layout.vtable.size(); slot++)
        vtable.addresses.push_back({8 * (int64_t)slot, layout.vtable[slot]});
    m_program.globals.push_back(std::move(vtable));
}

void IRBuilder::visit(DecoratedDefinition& node) {
    if (!node.definition) return;
    if (node.decorator == Decorator::External) {
        m_program.externals.push_back(node.definition->getName());
        // External variables are accessed like globals defined elsewhere.
        if (auto* var = dynamic_cast<VariableDefinition*>(node.definition.get()))
            m_globals[var->nameToken.value] =
                Value::makeGlobal(var->nameToken.value, typeSize(var->variableType));
        return;
    }
    // @internal definitions are generated like undecorated ones.
    node.definition->accept(*this);
}

// -- Statements ---------------------------------------------------------------

void IRBuilder::visit(NullStatement& node) { (void)node; }

void IRBuilder::visit(CompoundStatement& node) {
    m_destroyScopes.emplace_back();
    for (auto& s : node.statements) {
        m_blockOf = &node;
        visitStatement(s.get());
    }
    // The block's objects with destroy(), newest first.
    destroyScopes(m_destroyScopes.size() - 1);
    m_destroyScopes.pop_back();
}

void IRBuilder::visit(ExpressionStatement& node) {
    generate(node.expression.get());
}

void IRBuilder::visit(ReturnStatement& node) {
    // `return;` in `main` (no return type) exits with 0, like falling off
    // the end; elsewhere it returns nothing.
    // Objects with destroy() are destroyed after the value is computed
    // (a returned local moves to the caller instead).
    Value moved;
    if (!node.movedLocal.empty()) {
        auto it = m_locals.find(node.movedLocal);
        if (it != m_locals.end()) moved = it->second;
    }
    if (!node.expression && m_function->name == "main") {
        destroyScopes(0);
        emit(make(Op::Return, {}, Value::makeConstant(0, Size::DWord)));
        return;
    }
    // An object is built (or copied) at the caller's address.
    if (m_returnSlot && node.expression) {
        auto* call = dynamic_cast<Call*>(node.expression.get());
        if (call && call->calleeType && isStructType(call->calleeType->returnType)) {
            m_resultTarget = m_returnSlot;
            generate(call);
        } else if (auto* literal = dynamic_cast<ObjectLiteral*>(node.expression.get())) {
            buildObject({{}, m_returnSlot}, *literal);
        } else if (auto* value = dynamic_cast<EnumValue*>(node.expression.get())) {
            buildEnumValue({{}, m_returnSlot}, *value);
        } else {
            copyObject({{}, m_returnSlot}, placeOf(node.expression.get()),
                       node.expression->expressionType);
        }
        destroyScopes(0, moved);
        emit(make(Op::Return));
        return;
    }
    Value value = generate(node.expression.get());
    bool destroys = false;
    for (const auto& scope : m_destroyScopes) destroys |= !scope.empty();
    // The value is taken before destroy() runs (which may change what it was read from).
    if (value && destroys && !value.isConstant()) {
        Value copy = newTemp(value.size);
        emit(make(Op::Copy, copy, value));
        value = copy;
    }
    destroyScopes(0, moved);
    emit(make(Op::Return, {}, value));
}

void IRBuilder::visit(IfStatement& node) {
    std::string elseLabel = newLabel("Else");
    std::string endLabel = newLabel("EndIf");

    emit(jump(Op::JumpIfZero, node.elseBody ? elseLabel : endLabel,
              generate(node.condition.get())));
    visitStatement(node.ifBody.get());
    if (node.elseBody) {
        emit(jump(Op::Jump, endLabel));
        emit(jump(Op::Label, elseLabel));
        visitStatement(node.elseBody.get());
    }
    emit(jump(Op::Label, endLabel));
}

// The subject is compared with each arm's values in order; the first match
// jumps to its arm, and no match goes to `else` (or past the match).
void IRBuilder::visit(MatchStatement& node) {
    // An enum whose variants carry values is matched by its tag.
    Place object = node.onTag ? placeOf(node.subject.get()) : Place{};
    Value subject = node.onTag ? loadAt(object, 0, Size::DWord) : generate(node.subject.get());
    if (!subject) return;
    if (subject.isConstant()) { // `cmp imm, imm` doesn't exist
        Value copy = newTemp(subject.size);
        emit(make(Op::Copy, copy, subject));
        subject = copy;
    }
    std::string end = newLabel("EndMatch");
    std::vector<std::string> labels;
    std::string otherwise = end;
    for (auto& arm : node.arms) {
        labels.push_back(newLabel(arm.isElse ? "MatchElse" : "MatchArm"));
        if (arm.isElse) otherwise = labels.back();
    }
    for (size_t a = 0; a < node.arms.size(); a++) {
        for (int64_t constant : node.arms[a].constants) {
            Instruction test = make(Op::Compare, newTemp(Size::DWord), subject,
                                    Value::makeConstant(constant, subject.size));
            test.cond = Cond::Equal;
            emit(test);
            emit(jump(Op::JumpIfNotZero, labels[a], test.dst));
        }
    }
    emit(jump(Op::Jump, otherwise));
    for (size_t a = 0; a < node.arms.size(); a++) {
        emit(jump(Op::Label, labels[a]));
        // `Some(x) =>`: x is a copy of what the variant carries.
        if (auto* bound = static_cast<VariableDefinition*>(node.arms[a].binding.get())) {
            Place payload = shifted(object, structLayout(node.subject->expressionType)->enumInfo->payloadOffset);
            Value& variable = m_locals[bound->nameToken.value];
            if (isAggregateType(bound->variableType)) {
                variable = newStackObject(typeByteSize(bound->variableType));
                copyObject({variable, {}}, payload, bound->variableType);
            } else {
                variable = newTemp(typeSize(bound->variableType), bound->nameToken.value);
                describeTemp(variable, bound->variableType->typeName(), node.arms[a].position.line);
                emit(make(Op::Copy, variable, loadAt(payload, 0, variable.size)));
            }
        }
        visitStatement(node.arms[a].body.get());
        emit(jump(Op::Jump, end));
    }
    emit(jump(Op::Label, end));
}

void IRBuilder::visit(LoopStatement& node) {
    std::string start = newLabel("Loop");
    std::string exit = newLabel("EndLoop");
    m_loops.push_back({start, exit, m_destroyScopes.size()});

    emit(jump(Op::Label, start));
    visitStatement(node.loopBody.get());
    emit(jump(Op::Jump, start));
    emit(jump(Op::Label, exit));

    m_loops.pop_back();
}

void IRBuilder::visit(WhileStatement& node) {
    std::string start = newLabel("While");
    std::string exit = newLabel("EndWhile");
    std::string next = node.step ? newLabel("Next") : start; // where `continue` goes
    m_loops.push_back({next, exit, m_destroyScopes.size()});

    emit(jump(Op::Label, start));
    emit(jump(Op::JumpIfZero, exit, generate(node.condition.get())));
    visitStatement(node.loopBody.get());
    if (node.step) {
        emit(jump(Op::Label, next));
        visitStatement(node.step.get());
    }
    emit(jump(Op::Jump, start));
    emit(jump(Op::Label, exit));

    m_loops.pop_back();
}

void IRBuilder::visit(BreakStatement& node) {
    (void)node;
    if (m_loops.empty()) return;
    destroyScopes(m_loops.back().destroyDepth);
    emit(jump(Op::Jump, m_loops.back().breakLabel));
}

void IRBuilder::visit(ContinueStatement& node) {
    (void)node;
    if (m_loops.empty()) return;
    destroyScopes(m_loops.back().destroyDepth);
    emit(jump(Op::Jump, m_loops.back().continueLabel));
}

// -- Expressions: leaves ------------------------------------------------------

void IRBuilder::visit(IntegerLiteral& node) {
    m_result = Value::makeConstant(node.value, sizeOf(node));
}

void IRBuilder::visit(FloatLiteral& node) {
    // Floats are kept as their bits; the literal is an f64 (the analyzer's
    // casts turn it into an f32 where needed).
    m_result = Value::makeConstant(std::bit_cast<int64_t>(node.value), Size::QWord);
}

void IRBuilder::visit(StringLiteral& node) {
    Instruction in = make(Op::StringAddress, newTemp(Size::QWord));
    in.label = internString(node.value);
    m_result = in.dst;
    emit(std::move(in));
}

void IRBuilder::visit(CharacterLiteral& node) {
    // A u8: the analyzer checked it is exactly one byte.
    m_result = Value::makeConstant(node.value.empty() ? 0 : (uint8_t)node.value[0], Size::Byte);
}

void IRBuilder::visit(NullPointer& node) {
    (void)node;
    m_result = Value::makeConstant(0, Size::QWord);
}

// Literals are built in a fresh stack object (callers that know where the
// value goes build it there directly instead, see storeValue()).
void IRBuilder::visit(ArrayList& node) {
    m_result = placeOf(&node).stack;
}

void IRBuilder::visit(ObjectLiteral& node) {
    m_result = placeOf(&node).stack;
}

void IRBuilder::visit(Identifier& node) {
    if (node.isFunction) { // a function's name as a value
        Value record = functionRecord(node.idToken.value);
        m_result = newTemp(Size::QWord);
        emit(make(node.codeAddress ? Op::Copy : Op::AddressOf, m_result, record));
        return;
    }
    auto array = m_arrayParameters.find(node.idToken.value);
    if (array != m_arrayParameters.end()) {
        m_result = array->second.pointer;
        return;
    }
    auto object = m_objectParameters.find(node.idToken.value);
    if (object != m_objectParameters.end()) {
        m_result = object->second;
        return;
    }
    m_result = lookupVariable(node.idToken.value);
    if (!m_result && m_errorHandler)
        m_errorHandler->reportError(
            {"Internal error: no storage for variable '" + node.idToken.value + "'",
             node.idToken.position});
}

// -- Expressions: operators ---------------------------------------------------

void IRBuilder::visit(UnaryOperation& node) {
    Value inner = generate(node.expression.get());
    if (!inner) return;
    switch (node.operatorToken.type) {
    case BANG:
        m_result = newTemp(Size::DWord);
        emit(make(Op::LogicalNot, m_result, inner));
        return;
    case MINUS:
        m_result = newTemp(sizeOf(node));
        emit(make(isFloatType(node.expressionType) ? Op::FNegate : Op::Negate, m_result, inner));
        return;
    case TILDE:
        m_result = newTemp(sizeOf(node));
        emit(make(Op::BitNot, m_result, inner));
        return;
    default:
        notImplemented("unary '" + node.operatorToken.value + "'", node.operatorToken.position);
    }
}

void IRBuilder::visit(BinaryOperation& node) {
    const TokenType op = node.operatorToken.type;

    // Objects: `==` is true when every field is equal (padding is ignored).
    if (node.left && isStructType(node.left->expressionType)) {
        Place a = placeOf(node.left.get());
        Place b = placeOf(node.right.get());
        bool equal = op == EQUAL_EQUAL;
        std::string differ = newLabel("NotEqual"), end = newLabel("EndEqual");
        Value result = newTemp(Size::DWord);
        compareObjects(a, b, node.left->expressionType, differ);
        emit(make(Op::Copy, result, Value::makeConstant(equal ? 1 : 0, Size::DWord)));
        emit(jump(Op::Jump, end));
        emit(jump(Op::Label, differ));
        emit(make(Op::Copy, result, Value::makeConstant(equal ? 0 : 1, Size::DWord)));
        emit(jump(Op::Label, end));
        m_result = result;
        return;
    }

    // `and` / `or` short-circuit: the right side runs only when needed.
    if (op == AND || op == OR) {
        Value result = newTemp(Size::DWord);
        std::string shortLabel = newLabel(op == AND ? "False" : "True");
        std::string endLabel = newLabel("EndLogic");
        Op test = op == AND ? Op::JumpIfZero : Op::JumpIfNotZero;

        emit(jump(test, shortLabel, generate(node.left.get())));
        emit(jump(test, shortLabel, generate(node.right.get())));
        emit(make(Op::Copy, result, Value::makeConstant(op == AND ? 1 : 0, Size::DWord)));
        emit(jump(Op::Jump, endLabel));
        emit(jump(Op::Label, shortLabel));
        emit(make(Op::Copy, result, Value::makeConstant(op == AND ? 0 : 1, Size::DWord)));
        emit(jump(Op::Label, endLabel));
        m_result = result;
        return;
    }

    Value left = generateBefore(node.left.get(), node.right.get());
    Value right = generate(node.right.get());
    if (!left || !right) return;

    if (isFloatType(node.left->expressionType)) { // the analyzer made both sides the same float
        if (comparisonOperator(op)) {
            Instruction in = make(Op::FCompare, newTemp(Size::DWord), left, right);
            in.cond = comparison(op);
            m_result = in.dst;
            emit(std::move(in));
            return;
        }
        Op irOp = op == PLUS ? Op::FAdd : op == MINUS ? Op::FSub : op == STAR ? Op::FMul : Op::FDiv;
        m_result = newTemp(sizeOf(node));
        emit(make(irOp, m_result, left, right));
        return;
    }

    // u32 and u64 (smaller ones were promoted to i32) divide, shift and
    // compare as unsigned numbers; the other operations are the same bits.
    const bool isUnsigned = isUnsignedType(node.left->expressionType);

    switch (op) {
    case LESS: case LESS_EQUAL: case GREATER: case GREATER_EQUAL:
    case EQUAL_EQUAL: case BANG_EQUAL: {
        Instruction in = make(Op::Compare, newTemp(Size::DWord), left, right);
        in.cond = comparison(op, isUnsigned);
        m_result = in.dst;
        emit(std::move(in));
        return;
    }
    case PLUS: case MINUS: case STAR: case SLASH:
        break;
    case PERCENT: case AMPERSAND: case PIPE: case CAP: case LESS_LESS: case GREATER_GREATER: {
        Op irOp = op == PERCENT ? (isUnsigned ? Op::UMod : Op::Mod) : op == AMPERSAND ? Op::BitAnd : op == PIPE ? Op::BitOr
                : op == CAP ? Op::BitXor : op == LESS_LESS ? Op::ShiftLeft
                : isUnsigned ? Op::UShiftRight : Op::ShiftRight;
        m_result = newTemp(sizeOf(node));
        emit(make(irOp, m_result, left, right));
        return;
    }
    default:
        notImplemented("binary '" + node.operatorToken.value + "'", node.operatorToken.position);
        return;
    }

    // Pointer arithmetic: scale the integer side by the pointee size.
    auto scale = [&](Value v, int64_t factor) {
        if (factor <= 1) return v;
        if (v.isConstant()) return Value::makeConstant(v.constant * factor, Size::QWord);
        Value scaled = newTemp(Size::QWord);
        emit(make(Op::Mul, scaled, v, Value::makeConstant(factor, Size::QWord)));
        return scaled;
    };
    left = scale(left, node.leftScale);
    right = scale(right, node.rightScale);

    // `p - q` is computed in bytes at pointer width, then divided below.
    Size size = node.resultDivisor > 1 ? Size::QWord : sizeOf(node);
    Op irOp = op == PLUS ? Op::Add : op == MINUS ? Op::Sub : op == STAR ? Op::Mul
            : isUnsigned ? Op::UDiv : Op::Div;
    Value result = newTemp(size);
    emit(make(irOp, result, left, right));

    if (node.resultDivisor > 1) {
        Value elements = newTemp(Size::QWord);
        emit(make(Op::Div, elements, result,
                  Value::makeConstant(node.resultDivisor, Size::QWord)));
        result = elements;
    }
    m_result = result;
}

void IRBuilder::visit(CompoundValue& node) {
    (void)node;
    m_result = m_compoundValue;
}

// `x op= y`: the target is located once, its current value read, the new
// value (the analyzer's `current op y`) computed and written back.
void IRBuilder::compoundAssignment(Assignment& node) {
    Value saved = m_compoundValue;
    if (isAggregateType(node.left->expressionType)) { // a class with the operator
        Place object{{}, address(node.left.get())};
        m_compoundValue = object.address;
        copyObject(object, placeOf(node.right.get()), node.left->expressionType);
        m_compoundValue = saved;
        m_result = object.address;
        return;
    }
    Expression* target = node.left.get();
    Value location; // the variable or stack slot itself, when there is one
    if (auto* id = dynamic_cast<Identifier*>(target)) location = generate(id);
    else location = directElement(target);

    if (location) {
        m_compoundValue = location;
        Value value = generate(node.right.get());
        if (value) emit(make(Op::Copy, location, value));
        m_result = location;
    } else {
        Value addr = address(target);
        if (!addr) return;
        Value current = newTemp(typeSize(target->expressionType));
        emit(make(Op::Load, current, addr));
        m_compoundValue = current;
        Value value = generate(node.right.get());
        if (value) emit(make(Op::Store, {}, addr, value));
        m_result = value;
    }
    m_compoundValue = saved;
}

void IRBuilder::visit(Assignment& node) {
    if (node.isCompound()) {
        compoundAssignment(node);
        return;
    }
    // `a = b` for objects and arrays copies b's bytes; the value is a's
    // address.
    if (isAggregateType(node.left->expressionType)) {
        Place src = placeOf(node.right.get());
        Place dst = placeOf(node.left.get());
        copyObject(dst, src, node.left->expressionType, node.operatorToken.position);
        m_result = placeAddress(dst);
        return;
    }
    // `@p = v` / `a[i] = v`: store through the computed address. The value
    // is evaluated first and snapshotted if the address computation may
    // change it.
    if (dynamic_cast<DereferenceExpression*>(node.left.get())
        || dynamic_cast<IndexExpression*>(node.left.get())
        || dynamic_cast<MemberAccess*>(node.left.get())) {
        Value value = generateBefore(node.right.get(), node.left.get());
        if (!value) return;
        if (Value element = directElement(node.left.get())) {
            emit(make(Op::Copy, element, value));
            m_result = value;
            return;
        }
        Value addr = address(node.left.get());
        if (!addr) return;
        emit(make(Op::Store, {}, addr, value));
        m_result = value;
        return;
    }

    auto* id = dynamic_cast<Identifier*>(node.left.get());
    if (!id) {
        notImplemented("assignment to this expression", node.operatorToken.position);
        return;
    }
    Value value = generate(node.right.get());
    Value variable = generate(node.left.get());
    if (!value || !variable) return;
    emit(make(Op::Copy, variable, value));
    m_result = variable;
}

// The arguments of `node`, appended to `in` (objects as the address of a
// copy, arrays as (address, count)). False if one couldn't be generated.
bool IRBuilder::callArguments(Call& node, Instruction& in) {
    const bool external = node.calleeExternal;
    auto pushArg = [&](const Value& value, bool isFloat) {
        in.args.push_back(value);
        in.argFloat.push_back(external && isFloat);
    };
    for (size_t i = 0; i < node.argumentList.size(); i++) {
        // An object argument is passed as the address of a copy.
        if (node.calleeType && i < node.calleeType->parameterTypes.size()
            && isStructType(node.calleeType->parameterTypes[i])) {
            Value arg = objectArgument(node.argumentList[i]->expression.get(),
                                       node.calleeType->parameterTypes[i]);
            if (!arg) return false;
            pushArg(arg, false);
            continue;
        }
        // An array argument is passed as (address of first element, count).
        bool arrayParameter = node.calleeType && i < node.calleeType->parameterTypes.size()
                              && isArrayType(node.calleeType->parameterTypes[i]);
        if (arrayParameter) {
            Expression* array = node.argumentList[i]->expression.get();
            Value pointer = address(array);
            Value size = arraySize(array);
            if (!pointer || !size) return false;
            pushArg(pointer, false);
            pushArg(size, false);
            continue;
        }

        // An argument must not observe a variable changed by a later one.
        Expression* later = nullptr;
        for (size_t j = i + 1; j < node.argumentList.size() && !later; j++)
            if (mayWrite(node.argumentList[j]->expression.get()))
                later = node.argumentList[j]->expression.get();
        Expression* argument = node.argumentList[i]->expression.get();
        // A function made for a call that only calls it lives in this frame.
        if (dynamic_cast<LambdaExpression*>(argument) && !node.callee && !external
            && !keepsArgument(node.funcToken.value, i))
            m_stackClosure = argument;
        Value arg = generateBefore(argument, later);
        if (!arg) return false;
        pushArg(arg, isFloatType(node.argumentList[i]->expression->expressionType));
    }
    return true;
}

void IRBuilder::visit(Call& node) {
    // print($"...") and println($"..."): printf writes it, with no string made.
    if (node.argumentList.size() == 1 && (node.funcToken.value == "print" || node.funcToken.value == "println"))
        if (auto* text = dynamic_cast<InterpolatedString*>(node.argumentList[0]->expression.get()); text && text->temporary) {
            printInterpolated(*text, node.funcToken.value == "println" ? "\n" : "");
            return;
        }
    const size_t strings = m_temporaryStrings.size();
    buildCall(node);
    // Strings made for the arguments aren't needed any more.
    Value result = m_result;
    while (m_temporaryStrings.size() > strings) {
        call("free", {m_temporaryStrings.back()}, Size::None);
        m_temporaryStrings.pop_back();
    }
    m_result = result;
}

void IRBuilder::buildCall(Call& node) {
    // C functions taking or returning objects follow the platform's rules.
    if (node.calleeExternal && node.calleeType) {
        bool objects = isStructType(node.calleeType->returnType);
        for (const auto& type : node.calleeType->parameterTypes) objects |= isStructType(type);
        if (objects) {
            externalCall(node);
            return;
        }
    }

    Instruction in = make(Op::Call);
    in.label = node.funcToken.value;
    if (!node.calleeExternal)
        in.origin = newOrigin(IR::Origin::Kind::Call, node.funcToken.position, node.funcToken.value);
    // A function value: its record starts with the code's address, and is
    // passed as a last argument (functions that capture nothing ignore it).
    Value record;
    if (node.callee) {
        Expression* later = nullptr;
        for (auto& argument : node.argumentList)
            if (mayWrite(argument->expression.get())) later = argument->expression.get();
        record = generateBefore(node.callee.get(), later);
        if (!record) return;
        in.label.clear();
        in.a = newTemp(Size::QWord);
    }
    // C functions take and return floats in xmm registers.
    const bool external = node.calleeExternal;
    auto pushArg = [&](const Value& value, bool isFloat) {
        in.args.push_back(value);
        in.argFloat.push_back(external && isFloat);
    };

    // A call returning an object passes where to build it first: the
    // target set by the caller of generate(), or a temporary.
    Value result;
    if (node.calleeType && isStructType(node.calleeType->returnType)) {
        result = m_resultTarget ? m_resultTarget
                                : newStackObject(typeByteSize(node.calleeType->returnType));
        pushArg(result.kind == IR::ValueKind::StackObject ? placeAddress({result, {}}) : result, false);
    }
    m_resultTarget = {}; // not for calls in the arguments

    if (!callArguments(node, in)) return;
    if (record) {
        emit(make(Op::Load, in.a, record));
        pushArg(record, false);
    }
    // A virtual method: the function at its slot of the receiver's vtable.
    if (node.virtualSlot >= 0) {
        Value receiver = in.args[result ? 1 : 0]; // `this` (after the result's address)
        Value at = receiver;
        if (node.vtableOffset != 0) {
            at = newTemp(Size::QWord);
            emit(make(Op::Add, at, receiver, Value::makeConstant(node.vtableOffset, Size::QWord)));
        }
        Value vtable = newTemp(Size::QWord);
        emit(make(Op::Load, vtable, at));
        Value entry = vtable;
        if (node.virtualSlot != 0) {
            entry = newTemp(Size::QWord);
            emit(make(Op::Add, entry, vtable, Value::makeConstant(8 * (int64_t)node.virtualSlot, Size::QWord)));
        }
        Value function = newTemp(Size::QWord);
        emit(make(Op::Load, function, entry));
        in.label.clear();
        in.a = function;
        in.origin = newOrigin(IR::Origin::Kind::Call, node.funcToken.position, "virtual " + node.funcToken.value);
    }
    if (result) {
        emit(std::move(in));
        m_result = result;
        return;
    }
    in.floatResult = external && isFloatType(node.expressionType);
    in.dst = newTemp(sizeOf(node));
    m_result = in.dst;
    emit(std::move(in));
}

void IRBuilder::visit(MemberAccess& node) {
    // `a.size`
    if (node.left && isArrayType(node.left->expressionType)) {
        m_result = arraySize(node.left.get());
        return;
    }
    // A field: read straight from the stack when its offset is known,
    // otherwise load from its address. An array or object field is only
    // used through its address (indexing, `.size`, passing it on).
    if (Value field = directElement(&node); field && !isAggregateType(node.expressionType)) {
        m_result = field;
        return;
    }
    Value addr = address(&node);
    if (!addr) return;
    if (isAggregateType(node.expressionType)) {
        m_result = addr;
        return;
    }
    m_result = newTemp(sizeOf(node));
    emit(make(Op::Load, m_result, addr));
}

void IRBuilder::addExternal(const std::string& name) {
    auto& externals = m_program.externals;
    if (std::find(externals.begin(), externals.end(), name) == externals.end())
        externals.push_back(name);
}

void IRBuilder::emitBoundsCheck(const Value& index, const Value& size, const Position& pos, const std::string& reason) {
    std::string ok = newLabel("InBounds");

    // One unsigned comparison also rejects negative indexes. The compare and
    // the jump fuse into `cmp index, size; jb ok` in the CodeGenerator.
    Instruction test = make(Op::Compare, newTemp(Size::DWord), index, size);
    test.cond = Cond::Below;
    emit(test);
    emit(jump(Op::JumpIfNotZero, ok, test.dst));

    // Failure path: report where it happened. Only runs when out of bounds.
    Instruction file = make(Op::StringAddress, newTemp(Size::QWord));
    file.label = internString(pos.sourceFilePath.filename().string());
    emit(file);

    uint32_t column = pos.startIndex >= pos.lineIndexOffset ? pos.startIndex - pos.lineIndexOffset : 0;
    Instruction call = make(Op::Call);
    call.label = BoundsErrorHandler;
    call.args = {index, size, file.dst,
                 Value::makeConstant(pos.line, Size::QWord),
                 Value::makeConstant(column + 1, Size::QWord)};
    // Never returns, so values live at `ok` are not considered live across
    // this call (they keep their caller-saved registers).
    call.noReturn = true;
    call.origin = newOrigin(IR::Origin::Kind::Check, pos, reason);
    emit(std::move(call));
    emit(jump(Op::Label, ok));
}

// fn __fractal_bounds_error(index, size, file, line, column) {
//     dprintf(2, "<file>:<line>:<column>: index <i> is out of bounds for an
//                 array of <n> elements\n", ...);   // printf on Windows
//     exit(101);
// }
void IRBuilder::addBoundsErrorHandler() {
    m_program.functions.push_back({});
    m_function = &m_program.functions.back();
    m_function->name = BoundsErrorHandler;
    m_line = 0; // generated: no source line
    m_locals.clear();
    m_arrayParameters.clear();

    Value index = newTemp(Size::QWord, "index");
    Value size = newTemp(Size::QWord, "size");
    Value file = newTemp(Size::QWord, "file");
    Value line = newTemp(Size::QWord, "line");
    Value column = newTemp(Size::QWord, "column");
    m_function->params = {index, size, file, line, column};

    Instruction format = make(Op::StringAddress, newTemp(Size::QWord));
    format.label = internString(
        "%s:%lld:%lld: index %lld is out of bounds for an array of %lld elements\n");
    emit(format);

    Instruction report = make(Op::Call);
    if (m_options.reportWithDprintf) {
        report.label = "dprintf";   // dprintf(2, format, ...) writes to stderr
        report.args = {Value::makeConstant(2, Size::DWord), format.dst, file, line, column, index, size};
    } else {
        report.label = "printf";
        report.args = {format.dst, file, line, column, index, size};
    }
    addExternal(report.label);
    emit(std::move(report));

    Instruction stop = make(Op::Call);
    stop.label = "exit";
    stop.args = {Value::makeConstant(BoundsErrorExitCode, Size::DWord)};
    stop.noReturn = true;
    addExternal("exit");
    emit(std::move(stop));
    emit(make(Op::Return, {}, Value::makeConstant(0, Size::DWord)));
    m_function = nullptr;
}

Value IRBuilder::arraySize(Expression* array) {
    auto type = std::static_pointer_cast<const ArrayType>(array->expressionType);
    if (type->size > 0) return Value::makeConstant((int64_t)type->size, Size::QWord);
    // [T] parameters and slices have their size decided at runtime.
    if (auto* id = dynamic_cast<Identifier*>(array)) {
        auto it = m_arrayParameters.find(id->idToken.value);
        if (it != m_arrayParameters.end()) return it->second.size;
    }
    if (auto* slice = dynamic_cast<SliceExpression*>(array)) {
        if (!m_sliceSizes.count(slice)) evaluateSlice(*slice);
        Value size = m_sliceSizes[slice];
        m_sliceSizes.erase(slice);
        return size;
    }
    notImplemented("size of this array", {});
    return {};
}

void IRBuilder::visit(CastExpression& node) {
    // Array -> pointer: the address of the first element.
    if (node.expr && isArrayType(node.expr->expressionType)) {
        m_result = address(node.expr.get());
        m_sliceSizes.erase(dynamic_cast<SliceExpression*>(node.expr.get())); // only its address
        return;
    }

    Value inner = generate(node.expr.get());
    if (!inner) return;
    const TypePtr& from = node.expr->expressionType;

    // To or from a float.
    if (isFloatType(node.target) || isFloatType(from)) {
        m_result = convertFloat(inner, from, node.target);
        return;
    }

    // To bool: true when not zero (a bool is always 0 or 1).
    if (isBoolType(node.target) && !isBoolType(node.expr->expressionType)) {
        if (inner.isConstant()) {
            m_result = Value::makeConstant(inner.constant != 0, Size::DWord);
            return;
        }
        Instruction test = make(Op::Compare, newTemp(Size::DWord), inner,
                                Value::makeConstant(0, inner.size));
        test.cond = Cond::NotEqual;
        m_result = test.dst;
        emit(std::move(test));
        return;
    }
    Size target = typeSize(node.target);

    // Casting a constant is folded at compile time.
    if (inner.isConstant()) {
        m_result = Value::makeConstant(fitConstant(inner.constant, node.target), target);
        return;
    }
    if (inner.size == target) {
        m_result = inner;
        return;
    }
    m_result = newTemp(target);
    Op widen = isUnsignedType(node.expr->expressionType) ? Op::ZeroExtend : Op::SignExtend;
    emit(make((int)target > (int)inner.size ? widen : Op::Truncate, m_result, inner));
}

// -- Memory -------------------------------------------------------------------

Value IRBuilder::address(Expression* lvalue) {
    // `f([1, 2, 3])`: the literal, built in a fresh stack object (per call).
    if (dynamic_cast<ArrayList*>(lvalue)) return placeAddress(placeOf(lvalue));
    if (auto* slice = dynamic_cast<SliceExpression*>(lvalue)) return evaluateSlice(*slice);

    // `@p`: the address is the pointer's value.
    if (auto* deref = dynamic_cast<DereferenceExpression*>(lvalue))
        return generate(deref->expr.get());

    // `x`: the variable's address. A temp whose address is taken must live
    // in memory from now on. An array parameter already is an address.
    if (auto* id = dynamic_cast<Identifier*>(lvalue)) {
        auto array = m_arrayParameters.find(id->idToken.value);
        if (array != m_arrayParameters.end()) return array->second.pointer;
        auto object = m_objectParameters.find(id->idToken.value);
        if (object != m_objectParameters.end()) return object->second;
        Value variable = lookupVariable(id->idToken.value);
        if (!variable) {
            notImplemented("address of unknown identifier '" + id->idToken.value + "'",
                           id->idToken.position);
            return {};
        }
        if (variable.isTemp()) m_function->temps[variable.id].addressTaken = true;
        Value result = newTemp(Size::QWord);
        emit(make(Op::AddressOf, result, variable));
        return result;
    }

    // `a[i]`: base + i * element size, where base is the array's address or
    // the pointer's value.
    if (auto* index = dynamic_cast<IndexExpression*>(lvalue)) {
        Value base = isArrayType(index->expr->expressionType)
                         ? address(index->expr.get())
                         : generateBefore(index->expr.get(), index->index.get());
        if (!base) return {};
        Value offset = generate(index->index.get()); // i64 (analyzer cast)
        if (!offset) return {};

        // Runtime bounds check for arrays (pointers carry no size). A
        // constant index into a sized array was already checked statically.
        if (m_options.boundsChecks && isArrayType(index->expr->expressionType)
            && !index->provenInBounds) {
            Value size = arraySize(index->expr.get());
            if (!size) return {};
            if (!(offset.isConstant() && size.isConstant()))
                emitBoundsCheck(offset, size, index->bracketToken.position, index->checkReason);
        }

        int64_t elementBytes = typeByteSize(index->expressionType);
        if (offset.isConstant()) {
            offset = Value::makeConstant(offset.constant * elementBytes, Size::QWord);
            if (offset.constant == 0) return base;
        } else if (elementBytes > 1) {
            Value scaled = newTemp(Size::QWord);
            emit(make(Op::Mul, scaled, offset, Value::makeConstant(elementBytes, Size::QWord)));
            offset = scaled;
        }
        Value result = newTemp(Size::QWord);
        emit(make(Op::Add, result, base, offset));
        return result;
    }

    // `s.f` / `p->f`: the object's address (or the pointer's value) plus
    // the field's offset.
    // A chain like `p->a.b.c` adds its offsets up first: one addition.
    if (auto* member = dynamic_cast<MemberAccess*>(lvalue)) {
        int64_t offset = 0;
        Value base;
        while (true) {
            offset += member->fieldOffset;
            if (member->operatorToken.type == ARROW) {
                base = generate(member->left.get());
                break;
            }
            auto* inner = dynamic_cast<MemberAccess*>(member->left.get());
            if (!inner || !isStructType(inner->expressionType)) {
                base = address(member->left.get());
                break;
            }
            member = inner;
        }
        if (!base) return {};
        if (offset == 0) return base;
        Value result = newTemp(Size::QWord);
        emit(make(Op::Add, result, base, Value::makeConstant(offset, Size::QWord)));
        return result;
    }

    if (dynamic_cast<CompoundValue*>(lvalue)) return m_compoundValue; // of an object: its address

    // A call's result object, or an object assignment's destination.
    if (dynamic_cast<Call*>(lvalue) || dynamic_cast<Assignment*>(lvalue)
        || dynamic_cast<ObjectLiteral*>(lvalue) || dynamic_cast<EnumValue*>(lvalue)
        || dynamic_cast<EnumExtract*>(lvalue) || dynamic_cast<TryExpression*>(lvalue))
        return placeAddress(placeOf(lvalue));

    notImplemented("address of this expression", {});
    return {};
}

void IRBuilder::visit(AddressOfExpression& node) {
    m_result = address(node.expr.get());
}

void IRBuilder::visit(DereferenceExpression& node) {
    Value pointer = generate(node.expr.get());
    if (!pointer) return;
    m_result = newTemp(sizeOf(node));
    emit(make(Op::Load, m_result, pointer));
}

Value IRBuilder::directElement(Expression* e) {
    if (auto* id = dynamic_cast<Identifier*>(e)) {
        Value v = lookupVariable(id->idToken.value);
        return v.kind == IR::ValueKind::StackObject ? v : Value{};
    }
    // `s.f` on a local object: the field's slot inside it.
    if (auto* member = dynamic_cast<MemberAccess*>(e)) {
        if (member->operatorToken.type != DOT || !isStructType(member->left->expressionType))
            return {};
        Value base = directElement(member->left.get());
        if (!base) return {};
        return Value::makeStackObject(base.id, base.offset + member->fieldOffset,
                                      typeSize(member->expressionType));
    }
    auto* index = dynamic_cast<IndexExpression*>(e);
    if (!index || !isArrayType(index->expr->expressionType)) return {};
    // Only a constant index qualifies; generating it emits no code.
    if (mayWrite(index->index.get())) return {};
    Value base = directElement(index->expr.get());
    if (!base) return {};
    Value offset = generate(index->index.get());
    if (!offset.isConstant()) return {};
    return Value::makeStackObject(base.id,
                                  base.offset + offset.constant * typeByteSize(index->expressionType),
                                  typeSize(index->expressionType));
}

void IRBuilder::visit(IndexExpression& node) {
    if (Value element = directElement(&node)) {
        m_result = element;
        return;
    }
    Value addr = address(&node);
    if (!addr) return;
    m_result = newTemp(sizeOf(node));
    emit(make(Op::Load, m_result, addr));
}

// -- Objects ------------------------------------------------------------------

Value IRBuilder::newStackObject(int64_t bytes) {
    m_function->stackObjects.push_back(bytes);
    return Value::makeStackObject((uint32_t)m_function->stackObjects.size() - 1, 0, Size::QWord);
}

IRBuilder::Place IRBuilder::placeOf(Expression* object) {
    if (auto* extract = dynamic_cast<EnumExtract*>(object)) return extractPlace(*extract);
    if (auto* attempt = dynamic_cast<TryExpression*>(object)) return tryPlace(*attempt);
    // Literals are built in a fresh stack object.
    if (dynamic_cast<ObjectLiteral*>(object) || dynamic_cast<ArrayList*>(object)
        || dynamic_cast<EnumValue*>(object)) {
        Place place{newStackObject(typeByteSize(object->expressionType)), {}};
        storeValue(place, object, object->expressionType);
        return place;
    }
    if (dynamic_cast<Call*>(object)) {
        Value result = generate(object); // its result object
        return result.kind == IR::ValueKind::StackObject ? Place{result, {}} : Place{{}, result};
    }
    if (dynamic_cast<Assignment*>(object)) return {{}, generate(object)};
    if (Value direct = directElement(object); direct.kind == IR::ValueKind::StackObject)
        return {direct, {}};
    return {{}, address(object)};
}

IRBuilder::Place IRBuilder::shifted(const Place& place, int64_t offset) {
    if (place.stack)
        return {Value::makeStackObject(place.stack.id, place.stack.offset + offset, Size::QWord), {}};
    return {{}, placeAddress(place, offset)};
}

Value IRBuilder::placeAddress(const Place& place, int64_t offset) {
    Value base = place.address;
    if (place.stack) {
        base = newTemp(Size::QWord);
        emit(make(Op::AddressOf, base, place.stack));
    }
    if (!base || offset == 0) return base;
    Value result = newTemp(Size::QWord);
    emit(make(Op::Add, result, base, Value::makeConstant(offset, Size::QWord)));
    return result;
}

void IRBuilder::resetVtable(const Place& place, TypePtr type) {
    const StructLayout* layout = structLayout(type);
    if (!layout || layout->vtableOffset < 0 || layout->vtableSymbol.empty()) return;
    storeConstant(place, layout->vtableOffset, Size::QWord, 0, layout->vtableSymbol);
}

// The scalars of a small plain object (no arrays or enum values inside), as
// {offset, size}; false when it should be copied as 8-byte words instead.
static bool scalarPieces(const TypePtr& type, int64_t base, std::vector<std::pair<int64_t, Size>>& out) {
    const StructLayout* layout = structLayout(type);
    if (!layout) {
        if (isArrayType(type)) return false;
        out.push_back({base, typeSize(type)});
        return out.size() <= 8;
    }
    if (layout->enumInfo) return false;
    for (const auto& field : layout->fields)
        if (!scalarPieces(field.type, base + field.offset, out)) return false;
    return true;
}

void IRBuilder::copyObject(const Place& dst, const Place& src, const TypePtr& type, const Position& at) {
    const int64_t bytes = typeByteSize(type);
    struct RestoreOrigin {
        uint32_t &origin, saved;
        ~RestoreOrigin() { origin = saved; }
    } restore{m_origin, m_origin};
    if (bytes >= 64 && at.line)
        m_origin = newOrigin(IR::Origin::Kind::Copy, at,
                             "This copies " + std::to_string(bytes) + " bytes on every turn of a loop"
                                 + (isStructType(type) ? "; a pointer '(" + type->typeName() + ")' would copy 8" : ""));
    if ((!dst.stack && !dst.address) || (!src.stack && !src.address)) return;
    if (dst.stack && src.stack && dst.stack.id == src.stack.id && dst.stack.offset == src.stack.offset)
        return; // `p = p`

    auto chunk = [&](const Place& to, const Place& from, int64_t offset, Size size) {
        Value value = newTemp(size);
        if (from.stack)
            emit(make(Op::Copy, value,
                      Value::makeStackObject(from.stack.id, from.stack.offset + offset, size)));
        else
            emit(make(Op::Load, value, placeAddress(from, offset)));
        if (to.stack)
            emit(make(Op::Copy, Value::makeStackObject(to.stack.id, to.stack.offset + offset, size),
                      value));
        else
            emit(make(Op::Store, {}, placeAddress(to, offset), value));
    };

    int64_t whole = bytes / 8 * 8;
    // What's left after the 8-byte words: 4, 2 and 1 byte pieces.
    auto tail = [&](const Place& to, const Place& from) {
        int64_t offset = whole;
        for (Size size : {Size::DWord, Size::Word, Size::Byte})
            if (bytes - offset >= (int64_t)size) {
                chunk(to, from, offset, size);
                offset += (int64_t)size;
            }
    };
    // Objects of a few fields: field by field, so the optimizer can keep the
    // fields of a local one in registers.
    std::vector<std::pair<int64_t, Size>> pieces;
    if (isStructType(type) && scalarPieces(type, 0, pieces)) {
        for (const auto& [offset, size] : pieces) chunk(dst, src, offset, size);
        resetVtable(dst, type);
        return;
    }
    // Small objects: one load and store per 8 bytes.
    if (bytes <= 128) {
        for (int64_t offset = 0; offset < whole; offset += 8) chunk(dst, src, offset, Size::QWord);
        tail(dst, src);
        resetVtable(dst, type);
        return;
    }

    // Large ones: a loop over the 8-byte words.
    Value to = placeAddress(dst), from = placeAddress(src);
    Value offset = newTemp(Size::QWord);
    emit(make(Op::Copy, offset, Value::makeConstant(0, Size::QWord)));
    std::string loop = newLabel("Copy"), done = newLabel("EndCopy");
    emit(jump(Op::Label, loop));
    Instruction more = make(Op::Compare, newTemp(Size::DWord), offset, Value::makeConstant(whole, Size::QWord));
    more.cond = Cond::Less;
    emit(more);
    emit(jump(Op::JumpIfZero, done, more.dst));
    Value fromAt = newTemp(Size::QWord), toAt = newTemp(Size::QWord), value = newTemp(Size::QWord);
    emit(make(Op::Add, fromAt, from, offset));
    emit(make(Op::Load, value, fromAt));
    emit(make(Op::Add, toAt, to, offset));
    emit(make(Op::Store, {}, toAt, value));
    Value next = newTemp(Size::QWord);
    emit(make(Op::Add, next, offset, Value::makeConstant(8, Size::QWord)));
    emit(make(Op::Copy, offset, next));
    emit(jump(Op::Jump, loop));
    emit(jump(Op::Label, done));
    tail({{}, to}, {{}, from});
    resetVtable(dst, type);
}

void IRBuilder::storeConstant(const Place& place, int64_t offset, Size size, int64_t value,
                              const std::string& symbol) {
    Value constant = Value::makeConstant(value, size);
    if (!symbol.empty()) {
        // A vtable pointer: the address of the class's vtable.
        constant = newTemp(Size::QWord);
        emit(make(Op::AddressOf, constant, Value::makeGlobal(symbol, Size::QWord)));
    } else if (size == Size::QWord && (value < INT32_MIN || value > INT32_MAX)) {
        // x86 stores only 32-bit immediates (sign-extended).
        Value wide = newTemp(Size::QWord);
        emit(make(Op::Copy, wide, constant));
        constant = wide;
    }
    if (place.stack)
        emit(make(Op::Copy, Value::makeStackObject(place.stack.id, place.stack.offset + offset, size),
                  constant));
    else
        emit(make(Op::Store, {}, placeAddress(place, offset), constant));
}

void IRBuilder::initializeObject(const Place& place, TypePtr type) {
    size_t count = 0;
    forEachInitialValue(type, 0, [&](int64_t, Size, int64_t, const std::string&) { count++; });
    if (count == 0) return;

    // Few values (or a single object): store each one.
    if (count <= 64 || !isArrayType(type)) {
        forEachInitialValue(type, 0, [&](int64_t offset, Size size, int64_t value, const std::string& symbol) {
            storeConstant(place, offset, size, value, symbol);
        });
        return;
    }

    // A large array of objects: a loop that initializes each element.
    auto array = std::static_pointer_cast<const ArrayType>(type);
    int64_t elementBytes = typeByteSize(array->arrayType);
    Value base = placeAddress(place);
    Value index = newTemp(Size::QWord);
    emit(make(Op::Copy, index, Value::makeConstant(0, Size::QWord)));
    std::string loop = newLabel("Init"), done = newLabel("EndInit");
    emit(jump(Op::Label, loop));
    Instruction more = make(Op::Compare, newTemp(Size::DWord), index,
                            Value::makeConstant((int64_t)array->size, Size::QWord));
    more.cond = Cond::Less;
    emit(more);
    emit(jump(Op::JumpIfZero, done, more.dst));
    Value offset = newTemp(Size::QWord), element = newTemp(Size::QWord);
    emit(make(Op::Mul, offset, index, Value::makeConstant(elementBytes, Size::QWord)));
    emit(make(Op::Add, element, base, offset));
    initializeObject({{}, element}, array->arrayType);
    Value next = newTemp(Size::QWord);
    emit(make(Op::Add, next, index, Value::makeConstant(1, Size::QWord)));
    emit(make(Op::Copy, index, next));
    emit(jump(Op::Jump, loop));
    emit(jump(Op::Label, done));
}

Value IRBuilder::objectArgument(Expression* argument, TypePtr type) {
    auto* call = dynamic_cast<Call*>(argument);
    if ((call && call->calleeType && isStructType(call->calleeType->returnType))
        || dynamic_cast<ObjectLiteral*>(argument) || dynamic_cast<EnumValue*>(argument))
        return placeAddress(placeOf(argument)); // already a fresh object
    Value copy = newStackObject(typeByteSize(type));
    copyObject({copy, {}}, placeOf(argument), type, exprPosition(argument));
    return placeAddress({copy, {}});
}

Value IRBuilder::loadAt(const Place& place, int64_t offset, Size size) {
    Value value = newTemp(size);
    if (place.stack)
        emit(make(Op::Copy, value,
                  Value::makeStackObject(place.stack.id, place.stack.offset + offset, size)));
    else
        emit(make(Op::Load, value, placeAddress(place, offset)));
    return value;
}

void IRBuilder::zeroFill(const Place& place, int64_t bytes) {
    if (bytes <= 128) {
        int64_t offset = 0;
        for (; offset + 8 <= bytes; offset += 8) storeConstant(place, offset, Size::QWord, 0);
        for (Size size : {Size::DWord, Size::Word, Size::Byte})
            if (bytes - offset >= (int64_t)size) {
                storeConstant(place, offset, size, 0);
                offset += (int64_t)size;
            }
        return;
    }
    Value base = placeAddress(place);
    Value offset = newTemp(Size::QWord);
    emit(make(Op::Copy, offset, Value::makeConstant(0, Size::QWord)));
    std::string loop = newLabel("Zero"), done = newLabel("EndZero");
    emit(jump(Op::Label, loop));
    Instruction more = make(Op::Compare, newTemp(Size::DWord), offset,
                            Value::makeConstant(bytes / 8 * 8, Size::QWord));
    more.cond = Cond::Less;
    emit(more);
    emit(jump(Op::JumpIfZero, done, more.dst));
    Value at = newTemp(Size::QWord);
    emit(make(Op::Add, at, base, offset));
    emit(make(Op::Store, {}, at, Value::makeConstant(0, Size::QWord)));
    Value next = newTemp(Size::QWord);
    emit(make(Op::Add, next, offset, Value::makeConstant(8, Size::QWord)));
    emit(make(Op::Copy, offset, next));
    emit(jump(Op::Jump, loop));
    emit(jump(Op::Label, done));
    int64_t tail = bytes / 8 * 8;
    for (Size size : {Size::DWord, Size::Word, Size::Byte})
        if (bytes - tail >= (int64_t)size) {
            storeConstant({{}, base}, tail, size, 0);
            tail += (int64_t)size;
        }
}

void IRBuilder::storeValue(const Place& place, Expression* value, TypePtr type) {
    if (auto* object = dynamic_cast<ObjectLiteral*>(value)) {
        buildObject(place, *object);
        return;
    }
    if (auto* list = dynamic_cast<ArrayList*>(value)) {
        storeArrayLiteral(place, *list, type);
        return;
    }
    if (auto* enumValue = dynamic_cast<EnumValue*>(value)) {
        buildEnumValue(place, *enumValue);
        return;
    }
    if (isAggregateType(type)) {
        auto* call = dynamic_cast<Call*>(value);
        if (call && call->calleeType && isStructType(call->calleeType->returnType)) {
            m_resultTarget = place.stack ? place.stack : place.address; // built in place
            generate(call);
            return;
        }
        copyObject(place, placeOf(value), type, exprPosition(value));
        return;
    }
    Value v = generate(value);
    if (!v) return;
    if (v.isConstant()) {
        storeConstant(place, 0, typeSize(type), v.constant);
        return;
    }
    if (place.stack)
        emit(make(Op::Copy, Value::makeStackObject(place.stack.id, place.stack.offset, v.size), v));
    else
        emit(make(Op::Store, {}, place.address, v));
}

void IRBuilder::storeArrayLiteral(const Place& place, ArrayList& list, TypePtr arrayType) {
    TypePtr element = std::static_pointer_cast<const ArrayType>(arrayType)->arrayType;
    int64_t elementBytes = typeByteSize(element);
    for (size_t k = 0; k < list.elements.size(); k++)
        storeValue(shifted(place, (int64_t)k * elementBytes), list.elements[k].expression.get(), element);
}

void IRBuilder::buildObject(const Place& place, ObjectLiteral& literal) {
    const StructLayout* layout = structLayout(literal.expressionType);
    if (!layout) return;
    // Fields not given: their initial value, or zero.
    for (const auto& field : layout->fields) {
        bool given = std::any_of(literal.fields.begin(), literal.fields.end(),
                                 [&](const auto& f) { return f.name.value == field.name; });
        if (given) continue;
        if (!field.initialSymbol.empty()) { // the vtable pointer
            storeConstant(place, field.offset, Size::QWord, 0, field.initialSymbol);
            continue;
        }
        if (!field.initial.empty()) {
            Size size = typeSize(leafElementType(field.type));
            for (size_t k = 0; k < field.initial.size(); k++)
                storeConstant(place, field.offset + (int64_t)k * (int64_t)size, size, field.initial[k]);
            continue;
        }
        Place at = shifted(place, field.offset);
        zeroFill(at, typeByteSize(field.type));
        forEachInitialValue(field.type, 0, [&](int64_t offset, Size size, int64_t value, const std::string& symbol) {
            storeConstant(at, offset, size, value, symbol);
        });
    }
    // Given fields, in the order they are written.
    for (auto& field : literal.fields)
        storeValue(shifted(place, field.offset), field.value.get(), field.type);

    // `P(args)`: then P's init(&object, args).
    if (literal.initCall) {
        auto& init = static_cast<Call&>(*literal.initCall);
        Instruction in = make(Op::Call);
        in.label = init.funcToken.value;
        in.args.push_back(placeAddress(place));
        in.argFloat.push_back(false);
        if (!callArguments(init, in)) return;
        emit(std::move(in));
    }
}

void IRBuilder::callDestroy(const Destructible& object) {
    if (object.deferred) { // a `defer`: its code again, at each way out
        visitStatement(object.deferred);
        return;
    }
    // The class's own destroy(), then each ancestor's.
    for (const auto& destroy : object.destroy) {
        Instruction in = make(Op::Call);
        in.label = destroy;
        in.args.push_back(placeAddress(object.place));
        in.argFloat.push_back(false);
        emit(std::move(in));
    }
}

void IRBuilder::destroyScopes(size_t depth, const Value& keep) {
    for (size_t s = m_destroyScopes.size(); s-- > depth;) {
        const auto scope = m_destroyScopes[s]; // a copy: a defer's blocks add scopes
        for (auto it = scope.rbegin(); it != scope.rend(); ++it) {
            if (keep && !it->deferred && it->place.stack.kind == keep.kind && it->place.stack.id == keep.id) continue;
            callDestroy(*it);
        }
    }
}

void IRBuilder::compareObjects(const Place& a, const Place& b, TypePtr type,
                               const std::string& notEqual) {
    if (const StructLayout* layout = structLayout(type)) {
        for (const auto& field : layout->fields)
            compareObjects(shifted(a, field.offset), shifted(b, field.offset), field.type, notEqual);
        return;
    }
    if (isArrayType(type)) {
        auto array = std::static_pointer_cast<const ArrayType>(type);
        int64_t elementBytes = typeByteSize(array->arrayType);
        if (array->size <= 16) {
            for (size_t k = 0; k < array->size; k++)
                compareObjects(shifted(a, (int64_t)k * elementBytes), shifted(b, (int64_t)k * elementBytes),
                               array->arrayType, notEqual);
            return;
        }
        Value baseA = placeAddress(a), baseB = placeAddress(b);
        Value index = newTemp(Size::QWord);
        emit(make(Op::Copy, index, Value::makeConstant(0, Size::QWord)));
        std::string loop = newLabel("CompareLoop"), done = newLabel("EndCompareLoop");
        emit(jump(Op::Label, loop));
        Instruction more = make(Op::Compare, newTemp(Size::DWord), index,
                                Value::makeConstant((int64_t)array->size, Size::QWord));
        more.cond = Cond::Less;
        emit(more);
        emit(jump(Op::JumpIfZero, done, more.dst));
        Value offset = newTemp(Size::QWord), atA = newTemp(Size::QWord), atB = newTemp(Size::QWord);
        emit(make(Op::Mul, offset, index, Value::makeConstant(elementBytes, Size::QWord)));
        emit(make(Op::Add, atA, baseA, offset));
        emit(make(Op::Add, atB, baseB, offset));
        compareObjects({{}, atA}, {{}, atB}, array->arrayType, notEqual);
        Value next = newTemp(Size::QWord);
        emit(make(Op::Add, next, index, Value::makeConstant(1, Size::QWord)));
        emit(make(Op::Copy, index, next));
        emit(jump(Op::Jump, loop));
        emit(jump(Op::Label, done));
        return;
    }
    Size size = typeSize(type);
    Value left = loadAt(a, 0, size), right = loadAt(b, 0, size);
    // Floats compare as numbers, not bits: 0.0 == -0.0, and NaN != NaN.
    Instruction differs = make(isFloatType(type) ? Op::FCompare : Op::Compare,
                               newTemp(Size::DWord), left, right);
    differs.cond = Cond::NotEqual;
    emit(differs);
    emit(jump(Op::JumpIfNotZero, notEqual, differs.dst));
}

// C's rules for objects (only integer and pointer fields reach here):
//   System V (macOS, Linux): an object of up to 16 bytes travels in one or
//     two integer registers, one per 8 bytes, or on the stack if not enough
//     registers are left; larger ones are copied onto the stack. A result of
//     up to 16 bytes comes back in rax (and rdx); larger ones are built at
//     an address passed as a hidden first argument.
//   Windows x64: objects of 4 or 8 bytes travel (and come back) in a
//     register; others are passed as the address of a copy, and returned
//     through a hidden first argument.
void IRBuilder::externalCall(Call& node) {
    const FunctionType& type = *node.calleeType;
    const bool windows = m_options.windowsABI;
    const size_t integerRegisters = 6; // System V
    auto pieceSize = [](int64_t bytes) { return bytes >= 8 ? Size::QWord : Size::DWord; };

    Instruction in = make(Op::Call);
    in.label = node.funcToken.value;
    auto pass = [&](Value v, bool onStack, bool isFloat = false) {
        in.args.push_back(v);
        in.argOnStack.push_back(onStack);
        in.argFloat.push_back(isFloat);
    };

    int64_t resultBytes = isStructType(type.returnType) ? typeByteSize(type.returnType) : 0;
    bool resultInRegisters = resultBytes
        && (windows ? (resultBytes == 4 || resultBytes == 8) : resultBytes <= 16);
    Value result;
    if (resultBytes) {
        result = m_resultTarget ? m_resultTarget : newStackObject(resultBytes);
        if (!resultInRegisters)
            pass(result.kind == IR::ValueKind::StackObject ? placeAddress({result, {}}) : result, false);
    }
    m_resultTarget = {};

    size_t usedRegisters = in.args.size();
    for (size_t i = 0; i < node.argumentList.size(); i++) {
        Expression* argument = node.argumentList[i]->expression.get();
        // Arguments past a variadic function's parameters are plain values.
        TypePtr parameter = i < type.parameterTypes.size() ? type.parameterTypes[i]
                                                          : argument->expressionType;
        if (isArrayType(parameter)) { // (address, size), as for any call
            Value pointer = address(argument), size = arraySize(argument);
            if (!pointer || !size) return;
            pass(pointer, false);
            pass(size, false);
            usedRegisters += 2;
            continue;
        }
        if (!isStructType(parameter)) {
            Expression* later = nullptr;
            for (size_t j = i + 1; j < node.argumentList.size() && !later; j++)
                if (mayWrite(node.argumentList[j]->expression.get()))
                    later = node.argumentList[j]->expression.get();
            Value value = generateBefore(argument, later);
            if (!value) return;
            bool isFloat = isFloatType(argument->expressionType);
            pass(value, false, isFloat);
            if (!isFloat) usedRegisters++; // System V: floats use xmm registers
            continue;
        }
        int64_t bytes = typeByteSize(parameter);
        if (windows) {
            if (bytes == 4 || bytes == 8) pass(loadAt(placeOf(argument), 0, pieceSize(bytes)), false);
            else pass(objectArgument(argument, parameter), false);
            usedRegisters++;
            continue;
        }
        // System V: the object's 8-byte pieces, loaded now (a snapshot, as a
        // copy would be).
        Place object = placeOf(argument);
        std::vector<Value> pieces;
        for (int64_t offset = 0; offset < bytes; offset += 8)
            pieces.push_back(loadAt(object, offset, pieceSize(bytes - offset)));
        bool inMemory = bytes > 16 || usedRegisters + pieces.size() > integerRegisters;
        for (const Value& piece : pieces) pass(piece, inMemory);
        if (!inMemory) usedRegisters += pieces.size();
    }

    if (resultInRegisters) {
        in.dst = newTemp(pieceSize(resultBytes));
        if (resultBytes > 8) in.dst2 = newTemp(pieceSize(resultBytes - 8));
    } else if (!resultBytes) {
        in.dst = newTemp(sizeOf(node));
        in.floatResult = isFloatType(type.returnType);
    }
    Value first = in.dst, second = in.dst2;
    emit(std::move(in));

    if (!resultBytes) {
        m_result = first;
        return;
    }
    if (resultInRegisters) {
        Place place = result.kind == IR::ValueKind::StackObject ? Place{result, {}} : Place{{}, result};
        auto store = [&](int64_t offset, const Value& v) {
            if (place.stack)
                emit(make(Op::Copy,
                          Value::makeStackObject(place.stack.id, place.stack.offset + offset, v.size), v));
            else
                emit(make(Op::Store, {}, placeAddress(place, offset), v));
        };
        store(0, first);
        if (second) store(8, second);
    }
    m_result = result;
}

// -- Enums whose variants carry values ----------------------------------------

void IRBuilder::visit(EnumValue& node) {
    m_result = placeOf(&node).stack;
}

void IRBuilder::visit(EnumExtract& node) {
    Place place = extractPlace(node);
    TypePtr type = node.expressionType;
    if (isAggregateType(type)) { // used through its place (fields, copies)
        m_result = place.stack ? place.stack : place.address;
        return;
    }
    m_result = loadAt(place, 0, typeSize(type));
}

void IRBuilder::buildEnumValue(const Place& place, EnumValue& value) {
    storeConstant(place, 0, Size::DWord, value.info->values[value.variant].second);
    if (value.payload)
        storeValue(shifted(place, value.info->payloadOffset), value.payload.get(),
                   value.info->payloads[value.variant]);
}

IRBuilder::Place IRBuilder::extractPlace(EnumExtract& node) {
    Place object = placeOf(node.object.get());
    std::string ok = newLabel("Extracted");
    Value tag = loadAt(object, 0, Size::DWord);
    Instruction test = make(Op::Compare, newTemp(Size::DWord), tag,
                            Value::makeConstant(node.info->values[node.variant].second, Size::DWord));
    test.cond = Cond::Equal;
    emit(test);
    emit(jump(Op::JumpIfNotZero, ok, test.dst));

    failWithMessage(ExtractErrorHandler,
                    "extract(" + node.info->name + "." + node.info->values[node.variant].first
                        + ") on a value that is another variant",
                    node.position);
    emit(jump(Op::Label, ok));
    return shifted(object, node.info->payloadOffset);
}

// -- Leaving out unused library code ------------------------------------------

// Standard library functions no program function reaches (through calls) are
// dropped, and so are C functions nothing calls, so a program pays only for
// what it uses (and doesn't need C functions it never names to exist).
void IRBuilder::pruneUnused() {
    std::unordered_map<std::string, const IR::Function*> byName;
    for (const auto& f : m_program.functions) byName[f.name] = &f;

    std::set<std::string> reached, used; // functions kept; every symbol named
    std::vector<const IR::Function*> work;
    for (const auto& f : m_program.functions)
        if (!f.library) {
            reached.insert(f.name);
            work.push_back(&f);
        }
    // Functions named in the data (vtables) are reached too.
    for (const auto& global : m_program.globals)
        for (const auto& [offset, symbol] : global.addresses) {
            used.insert(symbol);
            auto callee = byName.find(symbol);
            if (callee != byName.end() && reached.insert(symbol).second) work.push_back(callee->second);
        }
    auto note = [&](const IR::Value& v) {
        if (v.kind != IR::ValueKind::Global) return;
        used.insert(v.symbol);
        // A function used as a value.
        auto record = m_functionRecords.find(v.symbol);
        if (record == m_functionRecords.end()) return;
        used.insert(record->second);
        auto target = byName.find(record->second);
        if (target != byName.end() && reached.insert(target->first).second) work.push_back(target->second);
    };
    while (!work.empty()) {
        const IR::Function* f = work.back();
        work.pop_back();
        for (const auto& in : f->body) {
            if (in.op == Op::StringAddress) used.insert(in.label);
            note(in.dst); note(in.a); note(in.b);
            for (const auto& arg : in.args) note(arg);
            if (in.op != Op::Call) continue;
            used.insert(in.label);
            auto callee = byName.find(in.label);
            if (callee != byName.end() && reached.insert(in.label).second) work.push_back(callee->second);
        }
    }

    std::vector<IR::Function> kept;
    for (auto& f : m_program.functions)
        if (reached.count(f.name)) kept.push_back(std::move(f));
    m_program.functions = std::move(kept);
    std::vector<std::string> externals;
    for (const auto& name : m_program.externals)
        if (used.count(name)) externals.push_back(name);
    m_program.externals = std::move(externals);
    std::erase_if(m_program.globals, [&](const GlobalVariable& g) { return !g.function.empty() && !used.count(g.name); });
    for (auto it = m_program.strings.begin(); it != m_program.strings.end();)
        it = used.count(it->second) ? std::next(it) : m_program.strings.erase(it);
}

// -- Floats ---------------------------------------------------------------------

// `value` (of type `from`) as type `to`, where at least one is a float.
// Constants are converted here; otherwise integers go through i32 / i64
// (unsigned ones widened with zeros first), and floats to integers round
// toward zero.
Value IRBuilder::convertFloat(Value value, const TypePtr& from, const TypePtr& to) {
    Size target = typeSize(to);
    if (value.isConstant()) {
        double number;
        if (isFloatType(from))
            number = isFundamental(from, BasicType::F32)
                ? (double)std::bit_cast<float>((uint32_t)value.constant)
                : std::bit_cast<double>(value.constant);
        else
            number = isUnsignedType(from) ? (double)(uint64_t)value.constant : (double)value.constant;
        int64_t bits;
        if (isFundamental(to, BasicType::F32)) bits = (int64_t)std::bit_cast<uint32_t>((float)number);
        else if (isFloatType(to)) bits = std::bit_cast<int64_t>(number);
        else bits = fitConstant(floatToInteger(number, to), to);
        return Value::makeConstant(bits, target);
    }
    if (isFloatType(from) && isFloatType(to)) {
        if (value.size == target) return value;
        Value result = newTemp(target);
        emit(make(Op::FloatConvert, result, value));
        return result;
    }
    if (isFloatType(to)) { // an integer: as a signed i32 / i64 first
        if (isUnsignedType(from) && value.size != Size::QWord) {
            Value wide = newTemp(Size::QWord);
            emit(make(Op::ZeroExtend, wide, value));
            value = wide;
        } else if ((int)value.size < (int)Size::DWord) {
            Value wide = newTemp(Size::DWord);
            emit(make(Op::SignExtend, wide, value));
            value = wide;
        }
        Value result = newTemp(target);
        if (isFundamental(from, BasicType::U64)) {
            // The conversion is signed. From 2^63 on: half the value (its
            // last bit kept, so it rounds the same), converted and doubled.
            std::string big = newLabel("BigUnsigned"), end = newLabel("EndUnsigned");
            Instruction test = make(Op::Compare, newTemp(Size::DWord), value, Value::makeConstant(0, Size::QWord));
            test.cond = Cond::Less;
            Value isBig = test.dst;
            emit(std::move(test));
            emit(jump(Op::JumpIfNotZero, big, isBig));
            emit(make(Op::IntToFloat, result, value));
            emit(jump(Op::Jump, end));
            emit(jump(Op::Label, big));
            Value half = newTemp(Size::QWord), last = newTemp(Size::QWord), odd = newTemp(Size::QWord);
            emit(make(Op::UShiftRight, half, value, Value::makeConstant(1, Size::QWord)));
            emit(make(Op::BitAnd, last, value, Value::makeConstant(1, Size::QWord)));
            emit(make(Op::BitOr, odd, half, last));
            Value halfResult = newTemp(target);
            emit(make(Op::IntToFloat, halfResult, odd));
            emit(make(Op::FAdd, result, halfResult, halfResult));
            emit(jump(Op::Label, end));
            return result;
        }
        emit(make(Op::IntToFloat, result, value));
        return result;
    }
    // A float to a u64: from 2^63 on it doesn't fit the signed conversion,
    // so convert what is above 2^63 and set the top bit.
    if (isFundamental(to, BasicType::U64)) {
        const Value limit = value.size == Size::QWord
            ? Value::makeConstant(std::bit_cast<int64_t>(9223372036854775808.0), Size::QWord)
            : Value::makeConstant((int64_t)std::bit_cast<uint32_t>(9223372036854775808.0f), Size::DWord);
        std::string big = newLabel("BigUnsigned"), end = newLabel("EndUnsigned");
        Value result = newTemp(Size::QWord);
        Instruction test = make(Op::FCompare, newTemp(Size::DWord), value, limit);
        test.cond = Cond::GreaterEqual;
        Value isBig = test.dst;
        emit(std::move(test));
        emit(jump(Op::JumpIfNotZero, big, isBig));
        emit(make(Op::FloatToInt, result, value));
        emit(jump(Op::Jump, end));
        emit(jump(Op::Label, big));
        Value rest = newTemp(value.size), low = newTemp(Size::QWord), top = newTemp(Size::QWord);
        emit(make(Op::FSub, rest, value, limit));
        emit(make(Op::FloatToInt, low, rest));
        emit(make(Op::Copy, top, Value::makeConstant(INT64_MIN, Size::QWord)));
        emit(make(Op::BitXor, result, low, top));
        emit(jump(Op::Label, end));
        return result;
    }
    // A float to an integer: to i32 / i64 (a u32 needs i64's range), then
    // narrower if needed.
    Size through = isFundamental(to, BasicType::U32) ? Size::QWord
                 : (int)target < (int)Size::DWord ? Size::DWord : target;
    Value integer = newTemp(through);
    emit(make(Op::FloatToInt, integer, value));
    if (through == target) return integer;
    Value narrow = newTemp(target);
    emit(make(Op::Truncate, narrow, integer));
    return narrow;
}

} // namespace Fractal
