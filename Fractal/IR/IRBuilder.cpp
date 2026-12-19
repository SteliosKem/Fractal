// IRBuilder.cpp
// AST -> three-address IR. See IRBuilder.h for the invariants.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include "IRBuilder.h"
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

static Cond comparison(TokenType type) {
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

static Instruction jump(Op op, const std::string& label, Value a = {}) {
    Instruction in = make(op, {}, std::move(a));
    in.label = label;
    return in;
}

void IRBuilder::emit(Instruction instruction) {
    instruction.line = m_line;
    if (m_function) m_function->body.push_back(std::move(instruction));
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
    std::string label = "Lstr." + std::to_string(m_program.strings.size());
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
    m_usesBoundsCheck = false;
    for (auto& definition : program.definitions)
        definition->accept(*this);
    if (m_usesBoundsCheck) addBoundsErrorHandler();
    return std::move(m_program);
}

// -- Definitions --------------------------------------------------------------

void IRBuilder::visit(FunctionDefinition& node) {
    m_program.functions.push_back({});
    m_function = &m_program.functions.back();
    m_function->name = node.nameToken.value;
    m_function->line = node.line;
    m_function->file = displayPath(node.nameToken.position.sourceFilePath);
    m_line = node.line;
    m_locals.clear();
    m_arrayParameters.clear();
    m_loops.clear();

    // Parameters are ordinary temps; the CodeGenerator fills them from the
    // calling convention's registers and stack slots. An array parameter is
    // two of them: the address of the first element and the element count.
    for (auto& param : node.parameterList) {
        if (isArrayType(param->type)) {
            const std::string& name = param->nameToken.value;
            std::string base = name.substr(0, name.rfind('.'));
            ArrayParameter array{newTemp(Size::QWord, base), newTemp(Size::QWord, base + ".size")};
            m_function->params.push_back(array.pointer);
            m_function->params.push_back(array.size);
            m_arrayParameters[name] = array;
            continue;
        }
        Value temp = newTemp(typeSize(param->type), param->nameToken.value);
        m_function->params.push_back(temp);
        m_locals[param->nameToken.value] = temp;
    }

    // Drop the checks the function's own loop / if conditions make redundant.
    if (m_options.boundsChecks && m_options.eliminateRedundantChecks) {
        std::set<std::string> globals;
        for (const auto& [name, value] : m_globals) globals.insert(name);
        eliminateBoundsChecks(node, globals);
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
        if (isStructType(node.variableType)) {
            // Class objects have no initializer yet: all fields start at 0.
            global.elementSize = Size::QWord;
            global.zeroBytes = typeByteSize(node.variableType);
        } else if (isArrayType(node.variableType)) {
            global.elementSize = typeSize(leafElementType(node.variableType));
            global.values = node.constantValues;
            if (global.values.empty()) global.zeroBytes = typeByteSize(node.variableType);
        } else {
            global.values = {node.constantValue};
        }
        m_program.globals.push_back(std::move(global));
        m_globals[node.nameToken.value] = Value::makeGlobal(node.nameToken.value, size);
        return;
    }

    // Local arrays and class objects are stack objects: memory that is only
    // reached through its address or a constant offset.
    if (isAggregateType(node.variableType)) {
        m_function->stackObjects.push_back(typeByteSize(node.variableType));
        uint32_t id = (uint32_t)m_function->stackObjects.size() - 1;
        m_locals[node.nameToken.value] = Value::makeStackObject(id, 0, Size::QWord);
        if (auto* literal = dynamic_cast<ArrayList*>(node.initializer.get()))
            storeArrayLiteral(*literal, node.variableType, id, 0);
        return;
    }

    Value variable = newTemp(size, node.nameToken.value);
    m_locals[node.nameToken.value] = variable;
    if (node.initializer) {
        Value init = generate(node.initializer.get());
        if (init) emit(make(Op::Copy, variable, init));
    }
}

void IRBuilder::storeArrayLiteral(ArrayList& list, TypePtr arrayType, uint32_t object,
                                  int64_t offset) {
    TypePtr element = std::static_pointer_cast<const ArrayType>(arrayType)->arrayType;
    int64_t elementBytes = typeByteSize(element);
    for (size_t k = 0; k < list.elements.size(); k++) {
        int64_t at = offset + (int64_t)k * elementBytes;
        Expression* value = list.elements[k].expression.get();
        if (auto* row = dynamic_cast<ArrayList*>(value)) {
            storeArrayLiteral(*row, element, object, at);
            continue;
        }
        Value v = generate(value);
        if (v) emit(make(Op::Copy, Value::makeStackObject(object, at, typeSize(element)), v));
    }
}

void IRBuilder::visit(ClassDefinition& node) {
    // Methods are functions named "Class.method" (see the SemanticAnalyzer);
    // fields need no code.
    for (auto& [definition, access] : node.definitions)
        if (dynamic_cast<FunctionDefinition*>(definition.get())) definition->accept(*this);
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
    for (auto& s : node.statements)
        visitStatement(s.get());
}

void IRBuilder::visit(ExpressionStatement& node) {
    generate(node.expression.get());
}

void IRBuilder::visit(ReturnStatement& node) {
    // `return;` in `main` (no return type) exits with 0, like falling off
    // the end; elsewhere it returns nothing.
    if (!node.expression && m_function->name == "main") {
        emit(make(Op::Return, {}, Value::makeConstant(0, Size::DWord)));
        return;
    }
    emit(make(Op::Return, {}, generate(node.expression.get())));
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

void IRBuilder::visit(LoopStatement& node) {
    std::string start = newLabel("Loop");
    std::string exit = newLabel("EndLoop");
    m_loops.push_back({start, exit});

    emit(jump(Op::Label, start));
    visitStatement(node.loopBody.get());
    emit(jump(Op::Jump, start));
    emit(jump(Op::Label, exit));

    m_loops.pop_back();
}

void IRBuilder::visit(WhileStatement& node) {
    std::string start = newLabel("While");
    std::string exit = newLabel("EndWhile");
    m_loops.push_back({start, exit});

    emit(jump(Op::Label, start));
    emit(jump(Op::JumpIfZero, exit, generate(node.condition.get())));
    visitStatement(node.loopBody.get());
    emit(jump(Op::Jump, start));
    emit(jump(Op::Label, exit));

    m_loops.pop_back();
}

void IRBuilder::visit(BreakStatement& node) {
    (void)node;
    if (!m_loops.empty()) emit(jump(Op::Jump, m_loops.back().breakLabel));
}

void IRBuilder::visit(ContinueStatement& node) {
    (void)node;
    if (!m_loops.empty()) emit(jump(Op::Jump, m_loops.back().continueLabel));
}

// -- Expressions: leaves ------------------------------------------------------

void IRBuilder::visit(IntegerLiteral& node) {
    m_result = Value::makeConstant(node.value, sizeOf(node));
}

void IRBuilder::visit(FloatLiteral& node) {
    notImplemented("FloatLiteral", node.position);
}

void IRBuilder::visit(StringLiteral& node) {
    Instruction in = make(Op::StringAddress, newTemp(Size::QWord));
    in.label = internString(node.value);
    m_result = in.dst;
    emit(std::move(in));
}

void IRBuilder::visit(CharacterLiteral& node) {
    notImplemented("CharacterLiteral", node.position);
}

void IRBuilder::visit(NullPointer& node) {
    (void)node;
    m_result = Value::makeConstant(0, Size::QWord);
}

void IRBuilder::visit(ArrayList& node) {
    // Literals are lowered by visit(VariableDefinition); the analyzer
    // rejects them anywhere else.
    notImplemented("ArrayList", node.position);
}

void IRBuilder::visit(Identifier& node) {
    auto array = m_arrayParameters.find(node.idToken.value);
    if (array != m_arrayParameters.end()) {
        m_result = array->second.pointer;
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
        emit(make(Op::Negate, m_result, inner));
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

    switch (op) {
    case LESS: case LESS_EQUAL: case GREATER: case GREATER_EQUAL:
    case EQUAL_EQUAL: case BANG_EQUAL: {
        Instruction in = make(Op::Compare, newTemp(Size::DWord), left, right);
        in.cond = comparison(op);
        m_result = in.dst;
        emit(std::move(in));
        return;
    }
    case PLUS: case MINUS: case STAR: case SLASH:
        break;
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
    Op irOp = op == PLUS ? Op::Add : op == MINUS ? Op::Sub : op == STAR ? Op::Mul : Op::Div;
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

void IRBuilder::visit(Assignment& node) {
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

void IRBuilder::visit(Call& node) {
    Instruction in = make(Op::Call);
    in.label = node.funcToken.value;
    for (size_t i = 0; i < node.argumentList.size(); i++) {
        // An array argument is passed as (address of first element, count).
        bool arrayParameter = node.calleeType && i < node.calleeType->parameterTypes.size()
                              && isArrayType(node.calleeType->parameterTypes[i]);
        if (arrayParameter) {
            Expression* array = node.argumentList[i]->expression.get();
            Value pointer = address(array);
            Value size = arraySize(array);
            if (!pointer || !size) return;
            in.args.push_back(pointer);
            in.args.push_back(size);
            continue;
        }

        // An argument must not observe a variable changed by a later one.
        Expression* later = nullptr;
        for (size_t j = i + 1; j < node.argumentList.size() && !later; j++)
            if (mayWrite(node.argumentList[j]->expression.get()))
                later = node.argumentList[j]->expression.get();
        Value arg = generateBefore(node.argumentList[i]->expression.get(), later);
        if (!arg) return;
        in.args.push_back(arg);
    }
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

void IRBuilder::emitBoundsCheck(const Value& index, const Value& size, const Position& pos) {
    m_usesBoundsCheck = true;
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
    // Only a [T] parameter has its size decided at runtime.
    if (auto* id = dynamic_cast<Identifier*>(array)) {
        auto it = m_arrayParameters.find(id->idToken.value);
        if (it != m_arrayParameters.end()) return it->second.size;
    }
    notImplemented("size of this array", {});
    return {};
}

void IRBuilder::visit(CastExpression& node) {
    // Array -> pointer: the address of the first element.
    if (node.expr && isArrayType(node.expr->expressionType)) {
        m_result = address(node.expr.get());
        return;
    }

    Value inner = generate(node.expr.get());
    if (!inner) return;
    Size target = typeSize(node.target);

    // Casting a constant is folded at compile time.
    if (inner.isConstant()) {
        int64_t value = inner.constant;
        if (target == Size::DWord) value = (int32_t)value;
        m_result = Value::makeConstant(value, target);
        return;
    }
    if (inner.size == target) {
        m_result = inner;
        return;
    }
    m_result = newTemp(target);
    emit(make((int)target > (int)inner.size ? Op::SignExtend : Op::Truncate, m_result, inner));
}

// -- Memory -------------------------------------------------------------------

Value IRBuilder::address(Expression* lvalue) {
    // `@p`: the address is the pointer's value.
    if (auto* deref = dynamic_cast<DereferenceExpression*>(lvalue))
        return generate(deref->expr.get());

    // `x`: the variable's address. A temp whose address is taken must live
    // in memory from now on. An array parameter already is an address.
    if (auto* id = dynamic_cast<Identifier*>(lvalue)) {
        auto array = m_arrayParameters.find(id->idToken.value);
        if (array != m_arrayParameters.end()) return array->second.pointer;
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
                emitBoundsCheck(offset, size, index->bracketToken.position);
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

} // namespace Fractal
