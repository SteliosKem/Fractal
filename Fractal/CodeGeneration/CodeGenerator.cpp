// CodeGenerator.cpp
// Visitor-based IR code generator. Each visit() emits instructions into
// m_currentList; expression visit() methods also stash their result on
// m_result for the parent to read via generate().

#include "CodeGenerator.h"

namespace Fractal {

    // -- Type sizing ------------------------------------------------------------

    // Sizes come from the shared Types/Type.h helper so the analyzer (pointer
    // arithmetic) and the code generator always agree.
    static Size getTypeSize(TypePtr type) { return typeSize(type); }

    // Returns the byte-size of an expression's value as the SemanticAnalyzer
    // determined it. Falls back to DWord if the expression has no resolved
    // type, which only happens before the analyzer has run (e.g. when codegen
    // is invoked on partial AST in tests).
    static Size resultSize(const Expression& e) {
        return e.expressionType ? getTypeSize(e.expressionType) : Size::DWord;
    }

    static ComparisonType getComparisonType(TokenType tokType) {
        switch (tokType) {
        case EQUAL_EQUAL:
            return ComparisonType::Equal;
        case BANG_EQUAL:
            return ComparisonType::NotEqual;
        case GREATER:
            return ComparisonType::Greater;
        case GREATER_EQUAL:
            return ComparisonType::GreaterEqual;
        case LESS:
            return ComparisonType::Less;
        case LESS_EQUAL:
            return ComparisonType::LessEqual;
        default:
            return ComparisonType::None;
        }
    }

    // -- Entry point ------------------------------------------------------------

    const InstructionList& CodeGenerator::generate(const ProgramFile& program, Platform platform) {
        // m_program is borrowed for the duration of this call only; the AST is
        // owned by the caller via unique_ptr, so we keep a non-owning pointer.
        m_program = const_cast<ProgramFile*>(&program);
        m_instructions.clear();
        m_externals.clear();
        m_strings.clear();
        m_globals.clear();
        m_globalVarMap.clear();
        m_platform = platform;
        m_currentList = &m_instructions;

        for (auto& definition : program.definitions) {
            definition->accept(*this);
        }

        // Legalization runs to a fixed point: a pass may insert helper
        // instructions that themselves need legalizing, so repeat until a
        // pass inserts nothing. Every validator is idempotent, so this
        // terminates; the iteration cap only guards against a future bug.
        auto countInstructions = [](const InstructionList& list) {
            size_t count = 0;
            for (const auto& instr : list) {
                count++;
                if (instr->getType() == InstructionType::FunctionDefinition)
                    count += static_cast<FunctionDefInstruction*>(instr.get())->instructions.size();
            }
            return count;
        };
        size_t before = 0;
        int passes = 0;
        do {
            before = countInstructions(m_instructions);
            validateInstructions(&m_instructions);
        } while (countInstructions(m_instructions) != before && ++passes < 16);
        if (passes >= 16 && m_errorHandler)
            m_errorHandler->reportError({"Internal error: instruction legalization did not converge", {}});

        return m_instructions;
    }

    // -- Generate helper --------------------------------------------------------

    // RAII guard that redirects emit() to a new InstructionList for the
    // lifetime of the guard, then restores the previous target. Used so
    // visit(FunctionDefinition&) (and any future nested-emission visitor)
    // can't forget to put m_currentList back even on early return / exception.
    struct ScopedEmitTarget {
        CodeGenerator& gen;
        InstructionList* previous;
        ScopedEmitTarget(CodeGenerator& g, InstructionList* newList)
            : gen{g}, previous{g.m_currentList} {
            g.m_currentList = newList;
        }
        ScopedEmitTarget(const ScopedEmitTarget&) = delete;
        ScopedEmitTarget& operator=(const ScopedEmitTarget&) = delete;
        ~ScopedEmitTarget() { gen.m_currentList = previous; }
    };

    // Reports an "unimplemented codegen for X" error and clears m_result.
    // Used as the body of every visit() that doesn't lower yet, so a missing
    // feature surfaces as a hard error instead of silently corrupting output.
    void CodeGenerator::notImplemented(const std::string& nodeName, const Position& pos) {
        if (m_errorHandler)
            m_errorHandler->reportError(
                {"Code generation for '" + nodeName + "' is not implemented yet", pos});
        m_result = nullptr;
    }

    OperandPtr CodeGenerator::generate(Expression* expression) {
        if (!expression)
            return nullptr;
        OperandPtr saved = std::move(m_result);
        m_result.reset();
        expression->accept(*this);
        OperandPtr result = std::move(m_result);
        m_result = std::move(saved);
        return result;
    }

    // -- Definitions ------------------------------------------------------------

    void CodeGenerator::visit(FunctionDefinition& node) {
        // Save current local variable map
        auto savedVars = std::move(m_localVarMap);
        m_localVarMap.clear();

        m_currentStackIndex = 0;
        auto funcInstr =
            std::make_unique<FunctionDefInstruction>(node.nameToken.value, InstructionList{});

        std::vector<Register> argumentRegisters =
            (m_platform == Platform::Win)
                ? std::vector<Register>{Register::CX, Register::DX, Register::R8, Register::R9}
                : std::vector<Register>{Register::DI, Register::SI, Register::DX,
                                        Register::CX, Register::R8, Register::R9};

        bool addToStack = node.parameterList.size() > argumentRegisters.size();
        size_t inRegs = addToStack ? argumentRegisters.size() : node.parameterList.size();

        // Redirect emit() to write into the function's own instruction list
        // for the scoped block below; ScopedEmitTarget restores m_currentList
        // when the block exits. This keeps the rest of the function readable
        // without leaking the redirect into the final emit(std::move(funcInstr)).
        {
        ScopedEmitTarget _target{*this, &funcInstr->instructions};

        for (size_t i = 0; i < inRegs; i++) {
            Size paramSize = getTypeSize(node.parameterList[i]->type);
            OperandPtr stackParam =
                std::make_shared<TempOperand>(allocateStack(paramSize), paramSize);
            emit(move(reg(argumentRegisters[i], paramSize), stackParam));
            m_localVarMap[node.parameterList[i]->nameToken.value] = stackParam;
        }

        if (addToStack) {
            // Stack arguments start above the saved rbp and return address
            // ([rbp + 16]); on Windows, above the 32-byte shadow space too.
            int64_t firstArg = 16 + (m_platform == Platform::Win ? 32 : 0);
            for (int64_t i = (int64_t)node.parameterList.size() - 1;
                 i >= (int64_t)argumentRegisters.size(); i--) {
                int64_t offset = firstArg + (i - (int64_t)argumentRegisters.size()) * 8;
                m_localVarMap[node.parameterList[i]->nameToken.value] =
                    std::make_shared<TempOperand>(-offset, getTypeSize(node.parameterList[i]->type));
            }
        }

        if (node.functionBody)
            node.functionBody->accept(*this);

        // Keep rsp 16-byte aligned after the prologue, as both the System V
        // and Windows x64 ABIs require at every call.
        funcInstr->stackAlloc = (m_currentStackIndex + 15) & ~int64_t(15);

        // Implicit `return 0` if control flow falls off the end.
        emit(move(intConst(0), reg(Register::AX, Size::DWord)));
        emit(std::make_unique<ReturnInstruction>());
        } // ScopedEmitTarget destructor restores m_currentList to the outer list

        // Now emit the assembled function instruction into the program's list.
        emit(std::move(funcInstr));

        // Restore local variable map
        m_localVarMap = std::move(savedVars);
    }

    void CodeGenerator::visit(VariableDefinition& node) {
        Size varSize = getTypeSize(node.variableType);

        // Globals go to the data section with their analyzer-folded value.
        if (node.isGlobal) {
            GlobalVariable global{node.nameToken.value, varSize, {}, 0};
            if (isArrayType(node.variableType)) {
                global.elementSize = getTypeSize(leafElementType(node.variableType));
                global.values = node.constantValues;
                if (global.values.empty())
                    global.zeroBytes = typeByteSize(node.variableType);
            } else {
                global.values = {node.constantValue};
            }
            m_globals.push_back(std::move(global));
            m_globalVarMap[node.nameToken.value] =
                std::make_shared<GlobalOperand>(node.nameToken.value, varSize);
            return;
        }

        // Local arrays: a block of stack memory. The operand names the first
        // element ([rbp - offset]); it is only ever used through `lea`.
        if (isArrayType(node.variableType)) {
            int64_t offset = allocateBytes(typeByteSize(node.variableType));
            m_localVarMap[node.nameToken.value] = std::make_shared<TempOperand>(offset, Size::QWord);
            if (auto* literal = dynamic_cast<ArrayList*>(node.initializer.get()))
                storeArrayLiteral(*literal, node.variableType, offset);
            return;
        }

        OperandPtr varPtr = std::make_shared<TempOperand>(allocateStack(varSize), varSize);
        m_localVarMap[node.nameToken.value] = varPtr;

        if (node.initializer) {
            OperandPtr init = generate(node.initializer.get());
            if (init)
                emit(move(init, varPtr));
        }
    }

    void CodeGenerator::visit(ClassDefinition& node) {
        (void)node; // class bodies are not lowered yet
    }

    void CodeGenerator::visit(DecoratedDefinition& node) {
        if (!node.definition) return;
        if (node.decorator == Decorator::External) {
            m_externals.push_back(node.definition->getName());
            // External variables are accessed like globals defined elsewhere.
            if (auto* var = dynamic_cast<VariableDefinition*>(node.definition.get()))
                m_globalVarMap[var->nameToken.value] = std::make_shared<GlobalOperand>(
                    var->nameToken.value, getTypeSize(var->variableType));
            return;
        }
        // @internal definitions are generated like undecorated ones.
        node.definition->accept(*this);
    }

    // -- Statements -------------------------------------------------------------

    void CodeGenerator::visit(NullStatement& node) {
        (void)node;
    }

    void CodeGenerator::visit(CompoundStatement& node) {
        for (auto& s : node.statements)
            if (s)
                s->accept(*this);
    }

    void CodeGenerator::visit(ExpressionStatement& node) {
        generate(node.expression.get());
    }

    void CodeGenerator::visit(ReturnStatement& node) {
        OperandPtr result = generate(node.expression.get());
        if (result) {
            // Use the expression's own type rather than a hardcoded DWord so
            // i64/pointer returns end up in RAX, not just EAX.
            Size sz = node.expression ? resultSize(*node.expression) : Size::DWord;
            emit(move(result, reg(Register::AX, sz)));
        }
        emit(std::make_unique<ReturnInstruction>());
    }

    void CodeGenerator::visit(IfStatement& node) {
        uint64_t index = generateIfIndex();
        std::string falseLabel = ".IF" + std::to_string(index);
        std::string endLabel = ".IE" + std::to_string(index);

        if (!node.elseBody)
            falseLabel = endLabel;

        OperandPtr cond = generate(node.condition.get());
        emit(cmp(cond, intConst(0)));
        emit(jmp(falseLabel, ComparisonType::Equal));
        if (node.ifBody)
            node.ifBody->accept(*this);

        if (node.elseBody) {
            emit(jmp(endLabel, ComparisonType::None));
            emit(label(falseLabel));
            node.elseBody->accept(*this);
        }
        emit(label(endLabel));
    }

    void CodeGenerator::visit(LoopStatement& node) {
        uint64_t index = generateIfIndex();
        std::string startLabel = ".LS" + std::to_string(index);
        std::string exitLabel = ".LE" + std::to_string(index);

        m_loopStack.push_back({startLabel, exitLabel});

        emit(label(startLabel));
        if (node.loopBody)
            node.loopBody->accept(*this);
        emit(jmp(startLabel, ComparisonType::None));
        emit(label(exitLabel));

        m_loopStack.pop_back();
    }

    void CodeGenerator::visit(WhileStatement& node) {
        uint64_t index = generateIfIndex();
        std::string startLabel = ".LS" + std::to_string(index);
        std::string exitLabel = ".LE" + std::to_string(index);

        m_loopStack.push_back({startLabel, exitLabel});

        emit(label(startLabel));
        OperandPtr cond = generate(node.condition.get());
        emit(cmp(cond, intConst(0)));
        emit(jmp(exitLabel, ComparisonType::Equal));
        if (node.loopBody)
            node.loopBody->accept(*this);
        emit(jmp(startLabel, ComparisonType::None));
        emit(label(exitLabel));

        m_loopStack.pop_back();
    }

    void CodeGenerator::visit(BreakStatement& node) {
        (void)node;
        if (m_loopStack.empty())
            return;
        emit(jmp(m_loopStack.back().exitLabel, ComparisonType::None));
    }

    void CodeGenerator::visit(ContinueStatement& node) {
        (void)node;
        if (m_loopStack.empty())
            return;
        emit(jmp(m_loopStack.back().startLabel, ComparisonType::None));
    }

    // -- Expressions: leaves ----------------------------------------------------

    void CodeGenerator::visit(IntegerLiteral& node) {
        m_result = intConst(node.value);
    }

    void CodeGenerator::visit(FloatLiteral& node) {
        notImplemented("FloatLiteral", node.position);
    }

    void CodeGenerator::visit(StringLiteral& node) {
        std::string label = internString(node.value);
        OperandPtr slot = std::make_shared<TempOperand>(allocateStack(Size::QWord), Size::QWord);
        OperandPtr scratch = reg(Register::R10, Size::QWord);
        emit(std::make_unique<LeaLabelInstruction>(label, scratch));
        emit(move(scratch, slot));
        m_result = slot;
    }

    void CodeGenerator::visit(CharacterLiteral& node) {
        notImplemented("CharacterLiteral", node.position);
    }

    void CodeGenerator::visit(NullPointer& node) {
        (void)node;
        m_result = intConst(0);
    }

    void CodeGenerator::visit(ArrayList& node) {
        // Literals are lowered by visit(VariableDefinition) via
        // storeArrayLiteral; the analyzer rejects them anywhere else.
        notImplemented("ArrayList", node.position);
    }

    void CodeGenerator::storeArrayLiteral(ArrayList& list, TypePtr arrayType, int64_t baseOffset) {
        TypePtr element = std::static_pointer_cast<const ArrayType>(arrayType)->arrayType;
        int64_t elementBytes = typeByteSize(element);
        for (size_t k = 0; k < list.elements.size(); k++) {
            // Element k starts at base + k * size, i.e. at [rbp - (offset - k * size)].
            int64_t offset = baseOffset - (int64_t)k * elementBytes;
            Expression* value = list.elements[k].expression.get();
            if (auto* row = dynamic_cast<ArrayList*>(value)) {
                storeArrayLiteral(*row, element, offset);
                continue;
            }
            OperandPtr operand = generate(value);
            if (operand)
                emit(move(operand, std::make_shared<TempOperand>(offset, getTypeSize(element))));
        }
    }

    OperandPtr CodeGenerator::address(Expression* lvalue) {
        // `@p`: the address is the pointer's value.
        if (auto* deref = dynamic_cast<DereferenceExpression*>(lvalue))
            return spill(generate(deref->expr.get()));

        // `x`: lea of the variable's storage.
        if (auto* id = dynamic_cast<Identifier*>(lvalue)) {
            OperandPtr storage = lookupVariable(id->idToken.value);
            if (!storage) {
                notImplemented("address of unknown identifier '" + id->idToken.value + "'",
                               id->idToken.position);
                return nullptr;
            }
            OperandPtr slot = std::make_shared<TempOperand>(allocateStack(Size::QWord), Size::QWord);
            OperandPtr scratch = reg(Register::R10, Size::QWord);
            emit(lea(storage, scratch));   // lea r10, [rbp - X] / [rel global]
            emit(move(scratch, slot));
            return slot;
        }

        // `a[i]`: base + i * element size. The base is the array's own
        // address, or the pointer's value when indexing through a pointer.
        if (auto* index = dynamic_cast<IndexExpression*>(lvalue)) {
            OperandPtr base = isArrayType(index->expr->expressionType)
                                  ? address(index->expr.get())
                                  : spill(generate(index->expr.get()));
            if (!base) return nullptr;
            OperandPtr offset = spill(generate(index->index.get())); // i64 (analyzer cast)
            if (!offset) return nullptr;

            OperandPtr slot = std::make_shared<TempOperand>(allocateStack(Size::QWord), Size::QWord);
            emit(move(offset, slot));
            int64_t elementBytes = typeByteSize(index->expressionType);
            if (elementBytes > 1)
                emit(mul(slot, intConst(elementBytes)));
            emit(add(slot, base));
            return slot;
        }

        // Only member access reaches here (the analyzer rejects the rest).
        auto* member = dynamic_cast<MemberAccess*>(lvalue);
        notImplemented("address of this expression",
                       member ? member->operatorToken.position : Position{});
        return nullptr;
    }

    OperandPtr CodeGenerator::loadThrough(OperandPtr addr, Size size) {
        OperandPtr result = std::make_shared<TempOperand>(allocateStack(size), size);
        emit(move(addr, reg(Register::R10, Size::QWord)));           // mov r10, <address>
        emit(move(indirect(Register::R10, size), reg(Register::R11, size))); // mov r11, [r10]
        emit(move(reg(Register::R11, size), result));
        return result;
    }

    void CodeGenerator::storeThrough(OperandPtr addr, OperandPtr value, Size size) {
        emit(move(addr, reg(Register::R10, Size::QWord)));           // mov r10, <address>
        emit(move(value, reg(Register::R11, size)));                 // mov r11, <value>
        emit(move(reg(Register::R11, size), indirect(Register::R10, size))); // mov [r10], r11
    }

    OperandPtr CodeGenerator::lookupVariable(const std::string& name) {
        auto local = m_localVarMap.find(name);
        if (local != m_localVarMap.end()) return local->second;
        auto global = m_globalVarMap.find(name);
        if (global != m_globalVarMap.end()) return global->second;
        return nullptr;
    }

    void CodeGenerator::visit(Identifier& node) {
        m_result = lookupVariable(node.idToken.value);
        if (!m_result && m_errorHandler)
            m_errorHandler->reportError(
                {"Internal error: no storage for variable '" + node.idToken.value + "'",
                 node.idToken.position});
    }

    OperandPtr CodeGenerator::spill(OperandPtr operand) {
        if (!operand || operand->getType() != OperandType::Register) return operand;
        Size sz = operand->getSize();
        auto slot = std::make_shared<TempOperand>(allocateStack(sz), sz);
        emit(move(operand, slot));
        return slot;
    }

    // -- Expressions: composites ------------------------------------------------

    void CodeGenerator::visit(UnaryOperation& node) {
        // `!x` is 1 if x == 0, else 0.
        if (node.operatorToken.type == BANG) {
            OperandPtr inner = generate(node.expression.get());
            auto destination = std::make_shared<TempOperand>(allocateStack(Size::DWord), Size::DWord);
            emit(move(intConst(0), destination));
            emit(cmp(inner, intConst(0)));
            emit(set(std::make_shared<TempOperand>(destination->stackOffset, Size::Byte),
                     ComparisonType::Equal));
            m_result = destination;
            return;
        }

        Size sz = resultSize(node);
        auto destination = std::make_shared<TempOperand>(allocateStack(sz), sz);
        OperandPtr inner = generate(node.expression.get());
        if (inner)
            emit(move(inner, destination));

        switch (node.operatorToken.type) {
        case MINUS:
            emit(negate(destination));
            break;
        case TILDE:
            emit(bitwiseNot(destination));
            break;
        default:
            break;
        }

        m_result = destination;
    }

    void CodeGenerator::visit(BinaryOperation& node) {
        switch (node.operatorToken.type) {
        case PLUS:
        case MINUS:
        case STAR:
            m_result = arithmetic(node);
            return;
        case SLASH:
            m_result = idiv(node);
            return;
        case LESS:
        case LESS_EQUAL:
        case GREATER:
        case GREATER_EQUAL:
        case EQUAL_EQUAL:
        case BANG_EQUAL:
            m_result = relational(node);
            return;
        case OR:
        case AND:
            m_result = logical(node);
            return;
        default:
            notImplemented(
                "BinaryOperation '" + node.operatorToken.value + "'",
                node.operatorToken.position);
            return;
        }
    }

    OperandPtr CodeGenerator::arithmetic(BinaryOperation& node) {
        // Pointer differences are computed at pointer width, then scaled.
        Size sz = node.resultDivisor > 1 ? Size::QWord : resultSize(node);
        auto destination = std::make_shared<TempOperand>(allocateStack(sz), sz);
        OperandPtr leftOp = generate(node.left.get());
        if (leftOp)
            emit(move(leftOp, destination));
        // `n + p`: scale the integer by the pointee size.
        if (node.leftScale > 1)
            emit(mul(destination, intConst(node.leftScale)));

        OperandPtr rightOp = spill(generate(node.right.get()));
        // `p + n` / `p - n`: scale n by the pointee size in its own slot.
        if (node.rightScale > 1 && rightOp) {
            auto scaled = std::make_shared<TempOperand>(allocateStack(Size::QWord), Size::QWord);
            emit(move(rightOp, scaled));
            emit(mul(scaled, intConst(node.rightScale)));
            rightOp = scaled;
        }

        switch (node.operatorToken.type) {
        case PLUS:
            emit(add(destination, rightOp));
            break;
        case MINUS:
            emit(sub(destination, rightOp));
            break;
        case STAR:
            emit(mul(destination, rightOp));
            break;
        default:
            break;
        }

        // `p - q`: convert the byte distance into an element count.
        if (node.resultDivisor > 1) {
            auto divisor = std::make_shared<TempOperand>(allocateStack(Size::QWord), Size::QWord);
            emit(move(intConst(node.resultDivisor), divisor));
            emit(move(destination, reg(Register::AX, Size::QWord)));
            emit(std::make_unique<CdqInstruction>(Size::QWord));
            emit(std::make_unique<DivInstruction>(divisor));
            emit(move(reg(Register::AX, Size::QWord), destination));
        }
        return destination;
    }

    OperandPtr CodeGenerator::relational(BinaryOperation& node) {
        // The result is a full DWord 0/1: zero the slot, then `setcc` its
        // low byte.
        auto destination = std::make_shared<TempOperand>(allocateStack(Size::DWord), Size::DWord);
        ComparisonType type = getComparisonType(node.operatorToken.type);
        // Spill the left result so evaluating the right one (e.g. another
        // call) cannot overwrite it in AX.
        OperandPtr leftOp = spill(generate(node.left.get()));
        OperandPtr rightOp = spill(generate(node.right.get()));
        emit(move(intConst(0), destination));
        emit(cmp(leftOp, rightOp));
        emit(set(std::make_shared<TempOperand>(destination->stackOffset, Size::Byte), type));
        return destination;
    }

    OperandPtr CodeGenerator::logical(BinaryOperation& node) {
        auto destination = std::make_shared<TempOperand>(allocateStack(Size::DWord), Size::DWord);

        uint64_t index = generateComparisonIndex();
        std::string falseLabel = ".CF" + std::to_string(index);
        std::string trueLabel = ".CT" + std::to_string(index);
        std::string endLabel = ".CE" + std::to_string(index);

        if (node.operatorToken.type == AND) {
            OperandPtr a = generate(node.left.get());
            emit(cmp(a, intConst(0)));
            emit(jmp(falseLabel, ComparisonType::Equal));
            OperandPtr b = generate(node.right.get());
            emit(cmp(b, intConst(0)));
            emit(jmp(falseLabel, ComparisonType::Equal));

            emit(move(intConst(1), destination));
            emit(jmp(endLabel, ComparisonType::None));
            emit(label(falseLabel));
            emit(move(intConst(0), destination));
        } else {
            // Any non-zero value is true, not just 1.
            OperandPtr a = generate(node.left.get());
            emit(cmp(a, intConst(0)));
            emit(jmp(trueLabel, ComparisonType::NotEqual));
            OperandPtr b = generate(node.right.get());
            emit(cmp(b, intConst(0)));
            emit(jmp(trueLabel, ComparisonType::NotEqual));

            emit(move(intConst(0), destination));
            emit(jmp(endLabel, ComparisonType::None));
            emit(label(trueLabel));
            emit(move(intConst(1), destination));
        }
        emit(label(endLabel));

        return destination;
    }

    OperandPtr CodeGenerator::idiv(BinaryOperation& node) {
        Size sz = resultSize(node);
        OperandPtr rightOp = generate(node.right.get());
        auto temp = std::make_shared<TempOperand>(allocateStack(sz), sz);
        if (rightOp)
            emit(move(rightOp, temp));
        OperandPtr leftOp = generate(node.left.get());
        if (leftOp)
            emit(move(leftOp, reg(Register::AX, sz)));
        // cdq for 32-bit, cqo for 64-bit dividends.
        emit(std::make_unique<CdqInstruction>(sz));
        emit(std::make_unique<DivInstruction>(temp));
        return spill(reg(Register::AX, sz));
    }

    std::string CodeGenerator::internString(const std::string& str) {
        auto it = m_strings.find(str);
        if (it != m_strings.end()) {
            return it->second;
        }
        std::string label = "Lstr." + std::to_string(m_strings.size());
        m_strings[str] = label;
        return label;
    }

    void CodeGenerator::visit(Assignment& node) {
        // `@ptr = rhs` / `a[i] = rhs` — store through a computed address. The
        // storage is not a fixed slot, so compute its address at runtime.
        if (dynamic_cast<DereferenceExpression*>(node.left.get())
            || dynamic_cast<IndexExpression*>(node.left.get())) {
            // Evaluate the rhs first and keep it out of registers, so
            // computing the address (calls, divisions) cannot overwrite it.
            OperandPtr rhsValue = spill(generate(node.right.get()));
            if (!rhsValue) return;

            OperandPtr addr = address(node.left.get());
            if (!addr) return;

            storeThrough(addr, rhsValue, resultSize(*node.left));
            m_result = rhsValue;            // value of an assignment is the rhs
            return;
        }

        // Default lvalue path (Identifier / MemberAccess).
        OperandPtr temp = generate(node.right.get());
        OperandPtr var = generate(node.left.get());
        if (temp && var)
            emit(move(temp, var));
        m_result = var;
    }

    void CodeGenerator::visit(Call& node) {
        std::vector<Register> argumentRegisters =
            (m_platform == Platform::Win)
                ? std::vector<Register>{Register::CX, Register::DX, Register::R8, Register::R9}
                : std::vector<Register>{Register::DI, Register::SI, Register::DX,
                                        Register::CX, Register::R8, Register::R9};

        // 1. Evaluate every argument into stable storage first. Loading
        //    argument registers as we go would let a later argument (e.g. a
        //    nested call, or a division using DX) overwrite an earlier one.
        std::vector<OperandPtr> args;
        args.reserve(node.argumentList.size());
        for (auto& arg : node.argumentList) {
            OperandPtr argOp = spill(generate(arg->expression.get()));
            if (!argOp) return;
            args.push_back(argOp);
        }

        size_t inRegs = std::min(args.size(), argumentRegisters.size());
        size_t stackArgs = args.size() - inRegs;

        // 2. rsp is 16-byte aligned here (the prologue rounds the frame).
        //    Keep it aligned at the `call` after pushing the stack arguments.
        int64_t alignPadding = (stackArgs % 2) ? 8 : 0;
        int64_t shadowSpace = (m_platform == Platform::Win) ? 32 : 0;
        if (alignPadding)
            emit(sub(reg(Register::SP, Size::QWord), intConst(alignPadding)));

        // 3. Stack arguments, right to left.
        for (size_t i = args.size(); i > inRegs; i--)
            emit(push(args[i - 1]));

        // 4. Register arguments, sized to each argument's value.
        for (size_t i = 0; i < inRegs; i++)
            emit(move(args[i], reg(argumentRegisters[i], args[i]->getSize())));

        // Windows: 32 bytes of shadow space directly above the return address.
        if (shadowSpace)
            emit(sub(reg(Register::SP, Size::QWord), intConst(shadowSpace)));
        // System V variadic calls (printf, ...) read the number of vector
        // registers used from al; we never pass floats in registers.
        if (m_platform == Platform::Mac)
            emit(move(intConst(0), reg(Register::AX, Size::DWord)));

        emit(call(node.funcToken.value));

        int64_t cleanup = alignPadding + 8 * (int64_t)stackArgs + shadowSpace;
        if (cleanup)
            emit(add(reg(Register::SP, Size::QWord), intConst(cleanup)));

        // Copy the return value out of AX right away so later code cannot
        // overwrite it. Size it to the call's result type (64-bit returns).
        m_result = spill(reg(Register::AX, resultSize(node)));
    }

    void CodeGenerator::visit(MemberAccess& node) {
        notImplemented("MemberAccess", node.operatorToken.position);
    }

    void CodeGenerator::visit(CastExpression& node) {
        // Array -> pointer: the value is the address of the first element.
        if (node.expr && isArrayType(node.expr->expressionType)) {
            m_result = address(node.expr.get());
            return;
        }

        Size typeSize = getTypeSize(node.target);
        OperandPtr temp = std::make_shared<TempOperand>(allocateStack(typeSize), typeSize);
        // Moving between different sizes is handled by legalization
        // (sign-extension when widening, low bits when narrowing). The inner
        // operand must not be resized in place: it may be a variable's slot.
        OperandPtr inner = generate(node.expr.get());
        if (inner)
            emit(move(inner, temp));
        m_result = temp;
    }

    // `&x` / `&a[i]` — the address computed by address().
    void CodeGenerator::visit(AddressOfExpression& node) {
        m_result = address(node.expr.get());
    }

    // `@ptr` — load through a pointer, sized by the analyzer's result type.
    void CodeGenerator::visit(DereferenceExpression& node) {
        OperandPtr pointerValue = spill(generate(node.expr.get()));
        if (!pointerValue) return;
        m_result = loadThrough(pointerValue, resultSize(node));
    }

    // `a[i]` — load the element at the computed address.
    void CodeGenerator::visit(IndexExpression& node) {
        OperandPtr addr = address(&node);
        if (!addr) return;
        m_result = loadThrough(addr, resultSize(node));
    }

    // -- Instruction factories --------------------------------------------------

    InstructionPtr CodeGenerator::move(OperandPtr source, OperandPtr destination) {
        auto instr = std::make_unique<MoveInstruction>(source, destination);
        if (destination)
            instr->destSize = destination->getSize();
        if (source)
            instr->srcSize = source->getSize();
        return instr;
    }

    InstructionPtr CodeGenerator::lea(OperandPtr source, OperandPtr destination) {
        return std::make_unique<LeaInstruction>(source, destination);
    }

    OperandPtr CodeGenerator::indirect(Register baseReg, Size size) {
        return std::make_shared<IndirectOperand>(baseReg, size);
    }

    InstructionPtr CodeGenerator::negate(OperandPtr source) {
        return std::make_unique<NegateInstruction>(source);
    }

    InstructionPtr CodeGenerator::bitwiseNot(OperandPtr source) {
        return std::make_unique<BitwiseNotInstruction>(source);
    }

    InstructionPtr CodeGenerator::add(OperandPtr destination, OperandPtr other) {
        return std::make_unique<AddInstruction>(destination, other);
    }

    InstructionPtr CodeGenerator::sub(OperandPtr destination, OperandPtr other) {
        return std::make_unique<SubtractInstruction>(destination, other);
    }

    InstructionPtr CodeGenerator::mul(OperandPtr destination, OperandPtr other) {
        return std::make_unique<MultiplyInstruction>(destination, other);
    }

    InstructionPtr CodeGenerator::cmp(OperandPtr left, OperandPtr right) {
        return std::make_unique<CompareInstruction>(left, right);
    }

    InstructionPtr CodeGenerator::set(OperandPtr operand, ComparisonType type) {
        return std::make_unique<SetInstruction>(operand, type);
    }

    InstructionPtr CodeGenerator::jmp(const std::string& label, ComparisonType type) {
        return std::make_unique<JumpInstruction>(label, type);
    }

    InstructionPtr CodeGenerator::call(const std::string& func) {
        return std::make_unique<CallInstruction>(func);
    }

    InstructionPtr CodeGenerator::push(OperandPtr src) {
        return std::make_unique<PushInstruction>(src);
    }

    OperandPtr CodeGenerator::reg(Register register_, Size size) {
        return std::make_shared<RegisterOperand>(register_, size);
    }

    OperandPtr CodeGenerator::intConst(int64_t integer) {
        return std::make_shared<IntegerConstant>(integer);
    }

    InstructionPtr CodeGenerator::label(const std::string& name) {
        return std::make_unique<Label>(name);
    }

    int64_t CodeGenerator::allocateBytes(int64_t bytes) {
        // The block's start is [rbp - index]; rbp is 16-byte aligned, so an
        // index that is a multiple of 8 makes the first element 8-aligned.
        m_currentStackIndex = (m_currentStackIndex + bytes + 7) & ~int64_t(7);
        return m_currentStackIndex;
    }

    int64_t CodeGenerator::allocateStack(Size size) {
        m_currentStackIndex += (int)size;
        return m_currentStackIndex;
    }

    uint64_t CodeGenerator::generateComparisonIndex() {
        return ++m_currentComparisonIndex;
    }
    uint64_t CodeGenerator::generateIfIndex() {
        return ++m_currentIfIndex;
    }
    uint64_t CodeGenerator::generateLoopIndex() {
        return ++m_currentLoopIndex;
    }

    // -- Validation pass --------------------------------------------------------

    void CodeGenerator::validateInstructions(InstructionList* instructions) {
        for (size_t i = 0; i < instructions->size(); i++) {
            switch ((*instructions)[i]->getType()) {
            case InstructionType::FunctionDefinition:
                validateFunction((*instructions)[i].get());
                break;
            case InstructionType::Move:
                validateMove(instructions, i);
                break;
            case InstructionType::Add:
                validateAdd(instructions, i);
                break;
            case InstructionType::Subtract:
                validateSub(instructions, i);
                break;
            case InstructionType::Multiply:
                validateMul(instructions, i);
                break;
            case InstructionType::Divide:
                validateDiv(instructions, i);
                break;
            case InstructionType::Compare:
                validateCmp(instructions, i);
                break;
            case InstructionType::Push:
                validatePush(instructions, i);
                break;
            default:
                break;
            }
        }
    }

    void CodeGenerator::validateFunction(Instruction* instruction) {
        auto* func = static_cast<FunctionDefInstruction*>(instruction);
        validateInstructions(&func->instructions);
    }

    // Memory operands: x86 allows at most one per instruction.
    static bool isMemory(OperandPtr operand) {
        return operand && (operand->getType() == OperandType::Temp
                           || operand->getType() == OperandType::Global);
    }

    static bool isLargeImmediate(OperandPtr operand) {
        return operand && operand->getType() == OperandType::IntegerConstant
            && !static_cast<const IntegerConstant*>(operand.get())->fitsImm32();
    }

    // An immediate that does not fit in 32 bits can only be used by
    // `mov reg, imm64`: load it into R10 first and use R10 instead.
    OperandPtr CodeGenerator::validateImmediate(InstructionList* instructions, size_t i,
                                                OperandPtr operand) {
        if (!isLargeImmediate(operand)) return operand;
        OperandPtr scratchReg = reg(Register::R10, Size::QWord);
        instructions->emplace(instructions->begin() + i, move(operand, scratchReg));
        return scratchReg;
    }

    void CodeGenerator::validateMoveOperands(InstructionList* instructions, size_t i,
                                             OperandPtr source, OperandPtr* destination) {
        if (isMemory(source) && isMemory(*destination)) {
            auto* moveInstruction = static_cast<MoveInstruction*>((*instructions)[i].get());
            OperandPtr scratchReg = reg(Register::R10, moveInstruction->destSize);
            OperandPtr oldDestination = *destination;
            *destination = scratchReg;
            instructions->emplace(instructions->begin() + i + 1, move(scratchReg, oldDestination));
        }
    }

    void CodeGenerator::validateBinOperands(InstructionList* instructions, size_t i,
                                            OperandPtr source, OperandPtr* other) {
        if (isMemory(source) && isMemory(*other)) {
            OperandPtr scratchReg = reg(Register::R10, (*other)->getSize());
            OperandPtr oldOther = *other;
            *other = scratchReg;
            instructions->emplace(instructions->begin() + i, move(oldOther, scratchReg));
        }
    }

    void CodeGenerator::validateMove(InstructionList* instructions, size_t i) {
        auto* moveInstruction = static_cast<MoveInstruction*>((*instructions)[i].get());
        if (!moveInstruction->source || !moveInstruction->destination)
            return;

        // `mov mem, imm64` does not exist; go through R10.
        if (isLargeImmediate(moveInstruction->source) && isMemory(moveInstruction->destination)) {
            OperandPtr scratch = validateImmediate(instructions, i, moveInstruction->source);
            moveInstruction = static_cast<MoveInstruction*>((*instructions)[i + 1].get());
            moveInstruction->source = scratch;
            moveInstruction->srcSize = Size::QWord;
            return; // the moved instruction is revisited at index i + 1
        }

        if (moveInstruction->destSize < moveInstruction->srcSize &&
            moveInstruction->source->getType() != OperandType::IntegerConstant) {
            moveInstruction->srcSize = moveInstruction->destSize;
        }
        if (moveInstruction->destSize > moveInstruction->srcSize &&
            moveInstruction->source->getType() != OperandType::IntegerConstant) {
            moveInstruction->signExtend = true;
            // movsx needs a register destination; widen into AX, then store.
            if (moveInstruction->destination->getType() != OperandType::Register) {
                OperandPtr scratchReg = reg(Register::AX, moveInstruction->destSize);
                OperandPtr oldDest = moveInstruction->destination;
                moveInstruction->destination = scratchReg;
                instructions->emplace(instructions->begin() + i + 1, move(scratchReg, oldDest));
            }
        } else {
            validateMoveOperands(instructions, i, moveInstruction->source,
                                 &moveInstruction->destination);
        }
    }

    void CodeGenerator::validateAdd(InstructionList* instructions, size_t i) {
        auto* addInstruction = static_cast<AddInstruction*>((*instructions)[i].get());
        OperandPtr other = validateImmediate(instructions, i, addInstruction->other);
        addInstruction = static_cast<AddInstruction*>((*instructions)[other == addInstruction->other ? i : i + 1].get());
        addInstruction->other = other;
        validateBinOperands(instructions, i, addInstruction->destination, &addInstruction->other);
    }

    void CodeGenerator::validateSub(InstructionList* instructions, size_t i) {
        auto* subInstruction = static_cast<SubtractInstruction*>((*instructions)[i].get());
        OperandPtr other = validateImmediate(instructions, i, subInstruction->other);
        subInstruction = static_cast<SubtractInstruction*>((*instructions)[other == subInstruction->other ? i : i + 1].get());
        subInstruction->other = other;
        validateBinOperands(instructions, i, subInstruction->destination, &subInstruction->other);
    }

    void CodeGenerator::validateMul(InstructionList* instructions, size_t i) {
        auto* mulInstruction = static_cast<MultiplyInstruction*>((*instructions)[i].get());
        OperandPtr other = validateImmediate(instructions, i, mulInstruction->other);
        if (other != mulInstruction->other) {
            mulInstruction = static_cast<MultiplyInstruction*>((*instructions)[i + 1].get());
            mulInstruction->other = other;
            return; // revisited at index i + 1
        }
        // imul needs a register destination.
        if (isMemory(mulInstruction->destination)) {
            OperandPtr scratchReg = reg(Register::R11, mulInstruction->destination->getSize());
            OperandPtr oldDestination = mulInstruction->destination;
            mulInstruction->destination = scratchReg;
            instructions->emplace(instructions->begin() + i, move(oldDestination, scratchReg));
            instructions->emplace(instructions->begin() + i + 2, move(scratchReg, oldDestination));
        }
    }

    void CodeGenerator::validateDiv(InstructionList* instructions, size_t i) {
        (void)instructions;
        (void)i;
    }

    void CodeGenerator::validateCmp(InstructionList* instructions, size_t i) {
        auto* cmpInstruction = static_cast<CompareInstruction*>((*instructions)[i].get());
        if (!cmpInstruction->left || !cmpInstruction->right)
            return;
        OperandPtr right = validateImmediate(instructions, i, cmpInstruction->right);
        if (right != cmpInstruction->right) {
            cmpInstruction = static_cast<CompareInstruction*>((*instructions)[i + 1].get());
            cmpInstruction->right = right;
            return; // revisited at index i + 1
        }
        // The left operand must be a register (when it is a constant) or the
        // only memory operand. Size the scratch register to the comparison:
        // the left value's size, or the right's when the left is a constant.
        if (cmpInstruction->left->getType() == OperandType::IntegerConstant ||
            (isMemory(cmpInstruction->left) && isMemory(cmpInstruction->right))) {
            Size sz = cmpInstruction->left->getType() == OperandType::IntegerConstant
                          ? (cmpInstruction->right->getType() == OperandType::IntegerConstant
                                 ? Size::DWord
                                 : cmpInstruction->right->getSize())
                          : cmpInstruction->left->getSize();
            OperandPtr scratchReg = reg(Register::AX, sz);
            OperandPtr oldLeft = cmpInstruction->left;
            cmpInstruction->left = scratchReg;
            instructions->emplace(instructions->begin() + i, move(oldLeft, scratchReg));
        }
    }

    void CodeGenerator::validatePush(InstructionList* instructions, size_t i) {
        auto* pushInstruction = static_cast<PushInstruction*>((*instructions)[i].get());
        if (!pushInstruction->src)
            return;
        // push takes a 64-bit operand or a 32-bit immediate.
        if (isLargeImmediate(pushInstruction->src) ||
            (pushInstruction->src->getType() != OperandType::IntegerConstant &&
             pushInstruction->src->getSize() != Size::QWord)) {
            OperandPtr scratchReg = reg(Register::AX, Size::QWord);
            instructions->emplace(instructions->begin() + i,
                                  move(pushInstruction->src, scratchReg));
            pushInstruction = static_cast<PushInstruction*>((*instructions)[i + 1].get());
            pushInstruction->src = scratchReg;
        }
    }

} // namespace Fractal
