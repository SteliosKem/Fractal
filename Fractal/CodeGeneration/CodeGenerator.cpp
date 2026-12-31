// CodeGenerator.cpp
// IR -> x86-64 lowering, calling conventions and instruction legalization.
// The AST -> IR half lives in IR/IRBuilder.cpp.

#include "CodeGenerator.h"
#include "IR/Flow.h"
#include "IR/IRBuilder.h"
#include "IR/Optimizer.h"
#include "IR/PerformanceNotes.h"

#include <algorithm>
#include <bit>

namespace Fractal {

    static ComparisonType comparisonType(IR::Cond cond) {
        switch (cond) {
        case IR::Cond::Equal:        return ComparisonType::Equal;
        case IR::Cond::NotEqual:     return ComparisonType::NotEqual;
        case IR::Cond::Less:         return ComparisonType::Less;
        case IR::Cond::LessEqual:    return ComparisonType::LessEqual;
        case IR::Cond::Greater:      return ComparisonType::Greater;
        case IR::Cond::GreaterEqual: return ComparisonType::GreaterEqual;
        case IR::Cond::Below:        return ComparisonType::Below;
        case IR::Cond::BelowEqual:   return ComparisonType::BelowEqual;
        case IR::Cond::Above:        return ComparisonType::Above;
        case IR::Cond::AboveEqual:   return ComparisonType::AboveEqual;
        }
        return ComparisonType::None;
    }

    // The operand of a sized constant: sign-extended from its size, so a u32
    // like 3000000000 (or an f32's bits) is a valid 32-bit immediate.
    static int64_t immediate(const IR::Value& value) {
        return IR::signExtended(value.constant, value.size);
    }

    static bool isRegister(const OperandPtr& o) { return o && o->getType() == OperandType::Register; }
    static bool isConstant(const OperandPtr& o) { return o && o->getType() == OperandType::IntegerConstant; }
    static bool isXmm(const OperandPtr& o) {
        return isRegister(o) && static_cast<const RegisterOperand*>(o.get())->reg >= Register::XMM0;
    }
    static bool isGeneral(const OperandPtr& o) { return isRegister(o) && !isXmm(o); }
    static Register registerOf(const OperandPtr& o) { return static_cast<const RegisterOperand*>(o.get())->reg; }

    // Two temps' operands name the same register or stack slot.
    static bool sameLocation(const OperandPtr& x, const OperandPtr& y) {
        if (!x || !y || x->getType() != y->getType()) return false;
        if (x->getType() == OperandType::Register) return registerOf(x) == registerOf(y);
        return x->getType() == OperandType::Temp
            && static_cast<const TempOperand*>(x.get())->stackOffset
                   == static_cast<const TempOperand*>(y.get())->stackOffset;
    }

    static bool fitsImmediate(int64_t value) { return value >= INT32_MIN && value <= INT32_MAX; }

    // Registers handed to the allocator, in preference order. All are
    // callee-saved, so values survive calls. rsi / rdi are callee-saved only
    // on Windows (on System V they pass arguments).
    static std::vector<Register> allocatableRegisters(Platform platform) {
        std::vector<Register> pool{Register::BX, Register::R12, Register::R13,
                                   Register::R14, Register::R15};
        if (platform == Platform::Win) {
            pool.push_back(Register::SI);
            pool.push_back(Register::DI);
        }
        return pool;
    }

    // Caller-saved registers handed to the allocator, for temps that are not
    // live across a call. rdx is left out (cdq / idiv write it), as are the
    // lowering's scratch registers rax, r10 and r11.
    static std::vector<Register> callerSavedRegisters(Platform platform) {
        if (platform == Platform::Win)
            return {Register::CX, Register::R8, Register::R9};
        return {Register::CX, Register::SI, Register::DI, Register::R8, Register::R9};
    }

    // SSE registers handed to the allocator for float temps. Calls overwrite
    // all of them on System V; on Windows xmm6 and up would have to be saved.
    static std::vector<Register> floatRegisters(Platform platform) {
        std::vector<Register> pool;
        for (int n = 2; n < (platform == Platform::Win ? 6 : 16); n++)
            pool.push_back((Register)((int)Register::XMM0 + n));
        return pool;
    }

    static const char* registerName(Register r) {
        static const char* names[] = {"rbx?", "rbx", "rcx", "rdx", "rdi", "rsi", "rbp", "rsp",
                                      "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};
        static const char* floats[] = {"xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
                                       "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15"};
        if (r >= Register::XMM0) return floats[(int)r - (int)Register::XMM0];
        return r == Register::AX ? "rax" : names[(int)r];
    }

    static std::vector<Register> argumentRegisters(Platform platform) {
        return platform == Platform::Win
            ? std::vector<Register>{Register::CX, Register::DX, Register::R8, Register::R9}
            : std::vector<Register>{Register::DI, Register::SI, Register::DX,
                                    Register::CX, Register::R8, Register::R9};
    }

    // -- Entry point ------------------------------------------------------------

    const InstructionList& CodeGenerator::generate(const ProgramFile& program, Platform platform) {
        m_instructions.clear();
        m_allocationSummary.clear();
        m_debugFunctions.clear();
        m_platform = platform;

        // AST -> IR.
        IRBuilder::Options options;
        options.boundsChecks = m_boundsChecks;
        options.contracts = m_contracts;
        options.reportWithDprintf = platform != Platform::Win;
        options.windowsABI = platform == Platform::Win;
        options.sourceRoot = m_sourceRoot;
        IRBuilder builder(m_errorHandler, options);
        m_ir = builder.build(program);

        if (m_optimize) IR::optimize(m_ir);
        if (m_performanceNotes && m_errorHandler) IR::reportPerformance(m_ir, *m_performanceNotes, *m_errorHandler);

        // IR -> x86, one function at a time.
        for (const auto& function : m_ir.functions)
            lowerFunction(function);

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

    // -- IR values -> x86 operands ---------------------------------------------

    OperandPtr CodeGenerator::operand(const IR::Value& value) {
        switch (value.kind) {
        case IR::ValueKind::Constant:
            return intConst(immediate(value));
        case IR::ValueKind::Temp: {
            Size size = m_function->temps[value.id].size;
            auto allocated = m_allocation.registers.find(value.id);
            if (allocated != m_allocation.registers.end())
                return reg(allocated->second, size);
            // Not allocated: the temp owns one stack slot, created on first use.
            auto it = m_tempSlots.find(value.id);
            if (it != m_tempSlots.end()) return it->second;
            OperandPtr slot = std::make_shared<TempOperand>(allocateStack(size), size);
            m_tempSlots[value.id] = slot;
            return slot;
        }
        case IR::ValueKind::Global:
            return std::make_shared<GlobalOperand>(value.symbol, value.size);
        case IR::ValueKind::StackObject: {
            auto it = m_objectOffsets.find(value.id);
            int64_t base = it != m_objectOffsets.end()
                ? it->second
                : (m_objectOffsets[value.id] = allocateBytes(m_function->stackObjects[value.id]));
            // The object's first byte is [rbp - base]; byte k is [rbp - (base - k)].
            return std::make_shared<TempOperand>(base - value.offset, value.size);
        }
        default:
            return nullptr;
        }
    }

    void CodeGenerator::emit(InstructionPtr instr) {
        // There is no `mov xmm, imm`: zero is a pxor, the rest go through r11.
        if (instr->getType() == InstructionType::Move) {
            auto* m = static_cast<MoveInstruction*>(instr.get());
            if (isConstant(m->source) && isXmm(m->destination)) {
                if (static_cast<const IntegerConstant*>(m->source.get())->integer == 0) {
                    m_currentList->push_back(text("pxor", {m->destination, m->destination}));
                    return;
                }
                OperandPtr scratch = reg(Register::R11, m->destination->getSize());
                m_currentList->push_back(move(m->source, scratch));
                m->source = scratch;
                m->srcSize = scratch->getSize();
            }
        }
        // `mov r, r` within one register does nothing useful: temps that the
        // allocator put in one register produce these. That includes
        // truncation (`mov ecx, rcx`): the low bits are already in place and
        // narrower temps never read the upper ones.
        if (instr->getType() == InstructionType::Move) {
            auto* m = static_cast<MoveInstruction*>(instr.get());
            if (m->source && m->destination
                && m->source->getType() == OperandType::Register
                && m->destination->getType() == OperandType::Register
                && (int)m->destSize <= (int)m->srcSize
                && static_cast<const RegisterOperand*>(m->source.get())->reg
                       == static_cast<const RegisterOperand*>(m->destination.get())->reg)
                return;
        }
        m_currentList->push_back(std::move(instr));
    }

    Register CodeGenerator::addressRegister(const IR::Value& address) {
        OperandPtr op = operand(address);
        if (op->getType() == OperandType::Register)
            return std::static_pointer_cast<const RegisterOperand>(op)->reg;
        emit(move(op, reg(Register::R10, Size::QWord)));
        return Register::R10;
    }

    OperandPtr CodeGenerator::lowByte(const IR::Value& temp) {
        OperandPtr full = operand(temp);
        if (full->getType() == OperandType::Register)
            return reg(std::static_pointer_cast<const RegisterOperand>(full)->reg, Size::Byte);
        auto slot = std::static_pointer_cast<const TempOperand>(full);
        return std::make_shared<TempOperand>(slot->stackOffset, Size::Byte);
    }

    void CodeGenerator::emitParallelMoves(std::vector<RegisterMove> moves) {
        auto readsRegister = [](const OperandPtr& op, Register r) {
            return op->getType() == OperandType::Register
                && static_cast<const RegisterOperand*>(op.get())->reg == r;
        };
        while (!moves.empty()) {
            // Emit any move whose destination no other pending move reads.
            bool progress = false;
            for (size_t k = 0; k < moves.size(); k++) {
                bool destinationNeeded = false;
                for (size_t j = 0; j < moves.size(); j++)
                    if (j != k && readsRegister(moves[j].source, moves[k].destination))
                        destinationNeeded = true;
                if (destinationNeeded) continue;
                moveValue(moves[k].source, reg(moves[k].destination, moves[k].size));
                moves.erase(moves.begin() + (long)k);
                progress = true;
                break;
            }
            if (progress) continue;

            // Only cycles are left: save one destination's current value in
            // r10 and let its readers take it from there.
            Register blocked = moves.front().destination;
            emit(move(reg(blocked, Size::QWord), reg(Register::R10, Size::QWord)));
            for (auto& m : moves)
                if (readsRegister(m.source, blocked))
                    m.source = reg(Register::R10, m.source->getSize());
        }
    }

    void CodeGenerator::restoreCalleeSaved() {
        for (const auto& [r, slot] : m_savedRegisters)
            emit(move(slot, reg(r, Size::QWord)));
    }

    // -- Functions --------------------------------------------------------------

    void CodeGenerator::lowerFunction(const IR::Function& function) {
        m_function = &function;
        m_currentStackIndex = 0;
        m_tempSlots.clear();
        m_objectOffsets.clear();
        m_savedRegisters.clear();
        // Hints: a parameter prefers the register it arrives in, and a call
        // argument the register it is passed in, so those moves vanish.
        std::unordered_map<uint32_t, Register> hints;
        std::vector<Register> argRegs = argumentRegisters(m_platform);
        for (size_t i = 0; i < function.params.size() && i < argRegs.size(); i++)
            hints.emplace(function.params[i].id, argRegs[i]);
        const bool windows = m_platform == Platform::Win;
        for (const auto& in : function.body) {
            if (in.op != IR::Op::Call) continue;
            size_t r = 0;
            int xmmCount = 0;
            for (size_t i = 0; i < in.args.size() && r < argRegs.size(); i++) {
                if (i < in.argOnStack.size() && in.argOnStack[i]) continue;
                if (i < in.argFloat.size() && in.argFloat[i] && !windows) {
                    if (in.args[i].isTemp() && xmmCount < 8)
                        hints.emplace(in.args[i].id, (Register)((int)Register::XMM0 + xmmCount));
                    xmmCount++;
                    continue;
                }
                if (in.args[i].isTemp()) hints.emplace(in.args[i].id, argRegs[r]);
                r++;
            }
        }

        m_allocation = m_registerAllocation
            ? allocateRegisters(function, allocatableRegisters(m_platform),
                                callerSavedRegisters(m_platform), hints, floatRegisters(m_platform))
            : RegisterAllocation{};
        m_usesRcx = false;
        for (const auto& [temp, r] : m_allocation.registers) m_usesRcx |= r == Register::CX;

        auto funcInstr = std::make_unique<FunctionDefInstruction>(function.name, InstructionList{});
        funcInstr->line = function.line;
        funcInstr->file = function.file;
        // The prologue and parameter moves belong to the definition's line
        // (the emitter writes its marker after the label).
        m_lastLine = function.line;
        m_currentList = &funcInstr->instructions;

        // Save the callee-saved registers this function will overwrite.
        for (Register r : m_allocation.usedRegisters) {
            OperandPtr slot = std::make_shared<TempOperand>(allocateStack(Size::QWord), Size::QWord);
            m_savedRegisters.push_back({r, slot});
            emit(move(reg(r, Size::QWord), slot));
        }

        // For `-v`: which temp lives in which register.
        m_allocationSummary += "fn " + function.name + ":";
        for (uint32_t t = 0; t < function.temps.size(); t++) {
            auto it = m_allocation.registers.find(t);
            if (it == m_allocation.registers.end()) continue;
            m_allocationSummary += " t" + std::to_string(t)
                + (function.temps[t].name.empty() ? "" : "." + function.temps[t].name)
                + "=" + registerName(it->second);
        }
        m_allocationSummary += "\n";

        // Parameters: the first N arrive in registers and are copied to their
        // slots; the rest already sit on the caller's stack above the return
        // address ([rbp + 16]; on Windows above the 32-byte shadow space).
        // Parameters that live in memory are stored first, while every
        // argument register still holds its incoming value; the ones that
        // live in registers are then filled as one parallel move (a parameter
        // may be allocated to another parameter's argument register).
        std::vector<Register> registers = argumentRegisters(m_platform);
        int64_t firstStackArg = 16 + (m_platform == Platform::Win ? 32 : 0);
        // Parameters the body never reads need no copy at all.
        std::vector<bool> used(function.temps.size(), false);
        bool returningCalls = false;
        for (const auto& in : function.body) {
            forEachRead(in, [&](const IR::Value& v) { if (v.isTemp()) used[v.id] = true; });
            if (in.op == IR::Op::AddressOf && in.a.isTemp()) used[in.a.id] = true;
            returningCalls |= in.op == IR::Op::Call && !in.noReturn;
        }

        std::vector<RegisterMove> toRegisters;
        for (size_t i = 0; i < function.params.size(); i++) {
            const IR::Value& param = function.params[i];
            if (!used[param.id] && !m_debugInfo) continue;
            OperandPtr incoming;
            if (i < registers.size()) {
                incoming = reg(registers[i], param.size);
            } else {
                int64_t offset = firstStackArg + (int64_t)(i - registers.size()) * 8;
                incoming = std::make_shared<TempOperand>(-offset, param.size);
            }
            auto allocated = m_allocation.registers.find(param.id);
            if (allocated != m_allocation.registers.end())
                toRegisters.push_back({incoming, allocated->second, param.size});
            else if (i < registers.size())
                emit(move(incoming, operand(param)));
            else
                m_tempSlots[param.id] = incoming;   // use the caller's slot directly
        }
        emitParallelMoves(std::move(toRegisters));

        // m_deadAfterNext[i]: what instruction i writes isn't read after
        // instruction i + 1 (so the two may be combined).
        m_deadAfterNext.assign(function.body.size(), false);
        IR::FlowGraph flow(function);
        std::vector<IR::TempSet> liveOut = blockLiveOut(function, flow);
        for (size_t b = 0; b < flow.blocks.size(); b++) {
            IR::TempSet live = liveOut[b];
            for (size_t i = flow.blocks[b].last; i-- > flow.blocks[b].first;) {
                // `live`: after instruction i.
                if (i > flow.blocks[b].first && function.body[i - 1].dst.isTemp()) {
                    const IR::Value& result = function.body[i - 1].dst;
                    m_deadAfterNext[i - 1] = !live.contains(result.id) && !function.temps[result.id].addressTaken;
                }
                stepBack(function.body[i], live);
            }
        }
        for (size_t i = 0; i < function.body.size();)
            i += lowerAt(i);

        // Keep rsp 16-byte aligned after the prologue, as both the System V
        // and Windows x64 ABIs require at every call.
        funcInstr->stackAlloc = (m_currentStackIndex + 15) & ~int64_t(15);
        // A function that keeps everything in registers needs no frame.
        funcInstr->frameless = m_optimize && !returningCalls && m_currentStackIndex == 0 && m_tempSlots.empty();

        // For debuggers: where each named variable ended up. Variables in
        // registers (with register allocation) aren't listed; `-g` turns it off.
        DebugFunction debug{function.name, function.file, function.line, {}};
        for (uint32_t t = 0; t < function.temps.size(); t++) {
            const IR::TempInfo& info = function.temps[t];
            if (info.name.empty() || info.type.empty()) continue;
            auto slot = m_tempSlots.find(t);
            if (slot == m_tempSlots.end() || slot->second->getType() != OperandType::Temp) continue;
            auto* temp = static_cast<const TempOperand*>(slot->second.get());
            debug.variables.push_back({info.name, info.type, info.line, -temp->stackOffset,
                                       (int64_t)info.size, info.indirect});
        }
        for (uint32_t o = 0; o < function.stackObjectInfo.size(); o++) {
            const IR::StackObjectInfo& info = function.stackObjectInfo[o];
            auto base = m_objectOffsets.find(o);
            if (info.name.empty() || base == m_objectOffsets.end()) continue;
            debug.variables.push_back({info.name, info.type, info.line, -base->second,
                                       function.stackObjects[o], false});
        }
        m_debugFunctions.push_back(std::move(debug));

        m_currentList = &m_instructions;
        m_instructions.push_back(std::move(funcInstr));
        m_function = nullptr;
    }

    // -- Instructions -----------------------------------------------------------

    static ComparisonType inverse(ComparisonType type) {
        switch (type) {
        case ComparisonType::Equal:        return ComparisonType::NotEqual;
        case ComparisonType::NotEqual:     return ComparisonType::Equal;
        case ComparisonType::Less:         return ComparisonType::GreaterEqual;
        case ComparisonType::GreaterEqual: return ComparisonType::Less;
        case ComparisonType::Greater:      return ComparisonType::LessEqual;
        case ComparisonType::LessEqual:    return ComparisonType::Greater;
        case ComparisonType::Below:        return ComparisonType::AboveEqual;
        case ComparisonType::AboveEqual:   return ComparisonType::Below;
        case ComparisonType::Above:        return ComparisonType::BelowEqual;
        case ComparisonType::BelowEqual:   return ComparisonType::Above;
        default:                           return type;
        }
    }

    void CodeGenerator::moveValue(OperandPtr source, OperandPtr destination) {
        if (isConstant(source) && isGeneral(destination)
            && static_cast<const IntegerConstant*>(source.get())->integer == 0) {
            OperandPtr low = reg(registerOf(destination), Size::DWord);
            emit(text("xor", {low, low}));
            return;
        }
        emit(move(source, destination));
    }

    OperandPtr CodeGenerator::address(const IR::Instruction& in, Size size) {
        Register base = addressRegister(in.a), index = Register::DX;
        if (in.index) {
            OperandPtr op = operand(in.index);
            if (isGeneral(op)) index = registerOf(op);
            else emit(move(op, reg(index, Size::QWord)));
        }
        return std::make_shared<IndirectOperand>(base, (bool)in.index, index, in.scale, in.disp, size);
    }

    size_t CodeGenerator::lowerAt(size_t i) {
        const auto& body = m_function->body;
        const IR::Instruction& in = body[i];

        // A marker wherever the source line changes.
        if (in.line && in.line != m_lastLine) {
            emit(std::make_unique<SourceLineInstruction>(in.line, m_function->file));
            m_lastLine = in.line;
        }

        if (i + 1 < body.size() && in.dst.isTemp() && m_deadAfterNext[i]) {
            const IR::Instruction& next = body[i + 1];
            // Compare-and-branch: `t = a < b; if t == 0 goto L` where t is not
            // used afterwards becomes `cmp a, b; jge L` (no 0/1 value at all).
            if (IR::isBranch(next.op) && next.a == in.dst) {
                bool whenTrue = next.op == IR::Op::JumpIfNotZero;
                if (in.op == IR::Op::Compare) {
                    ComparisonType type = comparisonType(in.cond);
                    compare(in.a, in.b);
                    emit(jmp(next.label, whenTrue ? type : inverse(type)));
                    return 2;
                }
                if (in.op == IR::Op::FCompare) {
                    branchOnFloats(in, next.label, whenTrue);
                    return 2;
                }
            }
            // A load that is widened right away: one movzx / movsx.
            if (in.op == IR::Op::Load && next.a == in.dst
                && (next.op == IR::Op::SignExtend || next.op == IR::Op::ZeroExtend)
                && isGeneral(operand(next.dst))) {
                auto widen = std::make_unique<MoveInstruction>(address(in, in.dst.size), operand(next.dst));
                widen->srcSize = in.dst.size;
                widen->destSize = next.dst.size;
                widen->zeroExtend = next.op == IR::Op::ZeroExtend;
                emit(std::move(widen));
                return 2;
            }
        }

        lowerInstruction(in);
        return 1;
    }

    // Sets the flags for `a <cond> b`.
    void CodeGenerator::compare(const IR::Value& a, const IR::Value& b) {
        OperandPtr left = operand(a);
        // A constant can't come first. Loaded at its own size: two 64-bit
        // constants must not be compared by their low halves.
        if (a.isConstant()) {
            moveValue(left, reg(Register::AX, a.size));
            left = reg(Register::AX, a.size);
        }
        if (b.isConstant() && immediate(b) == 0 && isGeneral(left)) emit(text("test", {left, left}));
        else emit(cmp(left, operand(b)));
    }

    // dst = a op b, for the operations x86 has as `op dst, b`.
    void CodeGenerator::lowerBinary(const IR::Instruction& in) {
        using IR::Op;
        OperandPtr dst = operand(in.dst), a = operand(in.a), b = operand(in.b);
        const bool apart = isGeneral(dst) && isGeneral(a) && !sameLocation(dst, a);

        // Without copying a first: `lea dst, [a + b]`, `imul dst, a, 10`.
        if (in.op == Op::Add && apart) {
            if (isConstant(b) && fitsImmediate(immediate(in.b))) {
                emit(lea(std::make_shared<IndirectOperand>(registerOf(a), false, Register::AX, 1, immediate(in.b),
                                                           Size::QWord), dst));
                return;
            }
            if (isGeneral(b) && !sameLocation(dst, b)) {
                emit(lea(std::make_shared<IndirectOperand>(registerOf(a), true, registerOf(b), 1, 0, Size::QWord), dst));
                return;
            }
        }
        if (in.op == Op::Mul && isConstant(b) && !isConstant(a) && fitsImmediate(immediate(in.b))) {
            int64_t factor = immediate(in.b);
            if ((factor == 3 || factor == 5 || factor == 9) && isGeneral(dst) && isGeneral(a)) {
                emit(lea(std::make_shared<IndirectOperand>(registerOf(a), true, registerOf(a), factor - 1, 0,
                                                           Size::QWord), dst));
                return;
            }
            OperandPtr result = isGeneral(dst) ? dst : reg(Register::R11, in.dst.size);
            emit(text("imul", {result, a, b}));
            if (result != dst) emit(move(result, dst));
            return;
        }

        if (sameLocation(dst, b) && !sameLocation(dst, a)) {
            if (in.op == Op::Sub) { // dst = a - dst
                emit(negate(dst));
                emit(add(dst, a));
                return;
            }
            std::swap(a, b);
        }
        if (!sameLocation(dst, a)) moveValue(a, dst);
        switch (in.op) {
        case Op::Add:    emit(add(dst, b)); return;
        case Op::Sub:    emit(sub(dst, b)); return;
        case Op::Mul:    emit(mul(dst, b)); return;
        case Op::BitAnd: emit(std::make_unique<BitwiseInstruction>("and", dst, b)); return;
        case Op::BitOr:  emit(std::make_unique<BitwiseInstruction>("or", dst, b)); return;
        default:         emit(std::make_unique<BitwiseInstruction>("xor", dst, b)); return;
        }
    }

    // The multiplier M and shift s with x / d == (x * M >> (bits + s)) + (x < 0)
    // for every signed x (Hacker's Delight, 10-1). d >= 2.
    template <typename Unsigned>
    static std::pair<Unsigned, int> divisionMagic(Unsigned d) {
        const int bits = (int)sizeof(Unsigned) * 8;
        const Unsigned half = Unsigned(1) << (bits - 1);
        Unsigned anc = half - 1 - half % d;
        int p = bits - 1;
        Unsigned q1 = half / anc, r1 = half - q1 * anc;
        Unsigned q2 = half / d, r2 = half - q2 * d;
        Unsigned delta;
        do {
            p++;
            q1 *= 2; r1 *= 2;
            if (r1 >= anc) { q1++; r1 -= anc; }
            q2 *= 2; r2 *= 2;
            if (r2 >= d) { q2++; r2 -= d; }
            delta = d - r2;
        } while (q1 < delta || (q1 == delta && r1 == 0));
        return {q2 + 1, p - bits};
    }

    // Division by a constant with a multiplication or shifts instead of idiv
    // (20-40 cycles), in rax, rdx, r10 and r11. False: use idiv.
    bool CodeGenerator::divideByConstant(const IR::Instruction& in) {
        using IR::Op;
        const Size size = in.dst.size;
        const bool wide = size == Size::QWord, remainder = in.op == Op::Mod || in.op == Op::UMod;
        if (!in.b.isConstant() || in.a.isConstant() || (size != Size::DWord && !wide)) return false;
        const int64_t divisor = immediate(in.b);
        const OperandPtr x = operand(in.a), ax = reg(Register::AX, size), dx = reg(Register::DX, size),
                         rax = reg(Register::AX, Size::QWord),
                         rdx = reg(Register::DX, Size::QWord);
        auto shift = [&](const char* mnemonic, const OperandPtr& what, int64_t count) {
            if (count) emit(std::make_unique<ShiftInstruction>(mnemonic, what, intConst(count)));
        };
        auto multiply = [&](const OperandPtr& what, int64_t factor) {
            if (fitsImmediate(factor)) { emit(text("imul", {what, what, intConst(factor)})); return; }
            emit(move(intConst(factor), reg(Register::R11, Size::QWord)));
            emit(text("imul", {what, reg(Register::R11, what->getSize())}));
        };
        // quotient -> the remainder x - quotient * divisor, when asked for.
        auto finish = [&](const OperandPtr& quotient) {
            if (!remainder) { emit(move(quotient, operand(in.dst))); return; }
            multiply(quotient, divisor);
            OperandPtr dst = operand(in.dst), work = isGeneral(dst) ? dst : reg(Register::R10, size);
            if (!sameLocation(work, x)) emit(move(x, work));
            emit(sub(work, quotient));
            if (work != dst) emit(move(work, dst));
        };

        if (in.op == Op::UDiv || in.op == Op::UMod) {
            // u32: the high half of x * ceil(2^64 / d). (Powers of two are
            // already shifts; u64 keeps div.)
            const uint64_t d = IR::zeroExtended(in.b.constant, size);
            if (wide || d < 3 || std::has_single_bit(d)) return false;
            emit(move(x, dx));
            emit(move(intConst((int64_t)(UINT64_MAX / d + 1)), rax));
            // `mov edx, x` cleared the top half, unless x already was edx.
            emit(text("mul", {rdx}));
            finish(dx);
            return true;
        }

        if (divisor == 0 || divisor == 1 || divisor == -1) return false;
        const uint64_t d = divisor < 0 ? 0 - (uint64_t)divisor : (uint64_t)divisor;
        const int bits = wide ? 64 : 32;
        if (std::has_single_bit(d)) {
            const int k = std::countr_zero(d);
            if (k > 30) return false;
            // Rounding toward zero: add d - 1 to negative numbers first.
            emit(move(x, ax));
            emit(move(ax, dx));
            shift("sar", dx, bits - 1);
            shift("shr", dx, bits - k);
            emit(add(ax, dx));
            if (remainder) {
                emit(std::make_unique<BitwiseInstruction>("and", ax, intConst((int64_t)d - 1)));
                emit(sub(ax, dx));
            } else {
                shift("sar", ax, k);
                if (divisor < 0) emit(negate(ax));
            }
            emit(move(ax, operand(in.dst)));
            return true;
        }
        if (!wide) {
            auto [magic, s] = divisionMagic<uint32_t>((uint32_t)d);
            auto widen = std::make_unique<MoveInstruction>(x, rax);
            widen->srcSize = Size::DWord;
            widen->destSize = Size::QWord;
            emit(std::move(widen)); // movsxd
            multiply(rax, (int64_t)magic);
            shift("sar", rax, 32 + s);
            emit(move(x, dx));
            shift("sar", dx, 31);
            emit(sub(ax, dx)); // + 1 when x is negative
            if (divisor < 0) emit(negate(ax));
            finish(ax);
            return true;
        }
        auto [magic, s] = divisionMagic<uint64_t>(d);
        emit(move(intConst((int64_t)magic), rax));
        emit(text("imul", {x})); // rdx:rax = rax * x
        if ((int64_t)magic < 0) emit(add(rdx, x));
        shift("sar", rdx, s);
        emit(move(x, rax));
        shift("shr", rax, 63);
        emit(add(rdx, rax));
        if (divisor < 0) emit(negate(rdx));
        finish(rdx);
        return true;
    }

    // An operand SSE instructions accept as their second one: an SSE register
    // or memory; anything else goes through `scratch`.
    OperandPtr CodeGenerator::floatOperand(const IR::Value& value, int scratch, bool allowMemory) {
        OperandPtr op = operand(value);
        if (isXmm(op) || (allowMemory && !isRegister(op) && !isConstant(op))) return op;
        emit(move(op, xmm(scratch, value.size)));
        return xmm(scratch, value.size);
    }

    void CodeGenerator::lowerFloatBinary(const IR::Instruction& in) {
        using IR::Op;
        const char* base = in.op == Op::FAdd ? "add" : in.op == Op::FSub ? "sub"
                         : in.op == Op::FMul ? "mul" : "div";
        OperandPtr dst = operand(in.dst);
        OperandPtr work = isXmm(dst) ? dst : xmm(0, in.dst.size);
        const IR::Value *a = &in.a, *b = &in.b;
        if (sameLocation(work, operand(*b)) && !sameLocation(work, operand(*a))) {
            if (in.op == Op::FAdd || in.op == Op::FMul) std::swap(a, b);
            else work = xmm(0, in.dst.size);
        }
        emit(move(operand(*a), work));
        OperandPtr other = floatOperand(*b, 1, true);
        emit(text(std::string(base) + floatSuffix(in.dst.size), {work, other}));
        if (!sameLocation(work, dst)) emit(move(work, dst));
    }

    // ucomis* sets the flags like an unsigned compare; NaN makes it
    // "unordered" (parity set), which only != counts as true. a < b is done
    // as b > a: "above" is false when unordered.
    void CodeGenerator::compareFloats(const IR::Instruction& in) {
        bool swap = in.cond == IR::Cond::Less || in.cond == IR::Cond::LessEqual;
        OperandPtr left = floatOperand(swap ? in.b : in.a, 0, false);
        OperandPtr right = floatOperand(swap ? in.a : in.b, 1, true);
        emit(text(std::string("ucomis") + floatSuffix(in.a.size).substr(1), {left, right}));
    }

    void CodeGenerator::branchOnFloats(const IR::Instruction& in, const std::string& label, bool whenTrue) {
        compareFloats(in);
        if (in.cond == IR::Cond::Equal || in.cond == IR::Cond::NotEqual) {
            // Different: ZF clear, or unordered.
            if ((in.cond == IR::Cond::NotEqual) == whenTrue) {
                emit(text("jp " + label, {}));
                emit(jmp(label, ComparisonType::NotEqual));
            } else {
                std::string skip = ".Unordered" + std::to_string(++m_labelCount);
                emit(text("jp " + skip, {}));
                emit(jmp(label, ComparisonType::Equal));
                emit(this->label(skip));
            }
            return;
        }
        bool strict = in.cond == IR::Cond::Less || in.cond == IR::Cond::Greater;
        ComparisonType type = strict ? ComparisonType::Above : ComparisonType::AboveEqual;
        emit(jmp(label, whenTrue ? type : inverse(type)));
    }

    void CodeGenerator::lowerInstruction(const IR::Instruction& in) {
        using IR::Op;
        switch (in.op) {
        case Op::ZeroExtend: {
            if (in.a.isConstant()) {
                emit(move(intConst((int64_t)IR::zeroExtended(in.a.constant, in.a.size)), operand(in.dst)));
                return;
            }
            auto widen = std::make_unique<MoveInstruction>(operand(in.a), operand(in.dst));
            widen->destSize = in.dst.size;
            widen->srcSize = in.a.size;
            widen->zeroExtend = true;
            emit(std::move(widen));
            return;
        }
        case Op::Copy:
        case Op::SignExtend:
        case Op::Truncate:
            // Legalization turns size changes into movsx / low-bit moves; a
            // copy between temps that share a register is dropped by emit().
            moveValue(operand(in.a), operand(in.dst));
            return;

        case Op::Negate:
            emit(move(operand(in.a), operand(in.dst)));
            emit(negate(operand(in.dst)));
            return;
        case Op::BitNot:
            emit(move(operand(in.a), operand(in.dst)));
            emit(bitwiseNot(operand(in.dst)));
            return;

        case Op::Add:
        case Op::Sub:
        case Op::Mul:
        case Op::BitAnd:
        case Op::BitOr:
        case Op::BitXor:
            lowerBinary(in);
            return;
        case Op::Div:
        case Op::Mod:
        case Op::UDiv:
        case Op::UMod: {
            if (divideByConstant(in)) return;
            // (i)div divides rdx:rax by its operand, which cannot be an
            // immediate: the quotient lands in rax, the remainder in rdx.
            Size size = in.dst.size;
            const bool isSigned = in.op == Op::Div || in.op == Op::Mod;
            const bool quotient = in.op == Op::Div || in.op == Op::UDiv;
            emit(move(operand(in.a), reg(Register::AX, size)));
            OperandPtr divisor = operand(in.b);
            if (in.b.isConstant()) {
                emit(move(divisor, reg(Register::R10, size)));
                divisor = reg(Register::R10, size);
            }
            if (isSigned) {
                emit(std::make_unique<CdqInstruction>(size)); // cdq / cqo
                emit(std::make_unique<DivInstruction>(divisor));
            } else {
                moveValue(intConst(0), reg(Register::DX, size));
                emit(text("div", {divisor}));
            }
            emit(move(reg(quotient ? Register::AX : Register::DX, size), operand(in.dst)));
            return;
        }

        case Op::FAdd:
        case Op::FSub:
        case Op::FMul:
        case Op::FDiv:
            lowerFloatBinary(in);
            return;
        case Op::FCompare: {
            compareFloats(in);
            OperandPtr low = reg(Register::R10, Size::Byte), other = reg(Register::R11, Size::Byte);
            switch (in.cond) {
            case IR::Cond::Equal:
                emit(text("sete", {low}));
                emit(text("setnp", {other}));
                emit(text("and", {low, other}));
                break;
            case IR::Cond::NotEqual:
                emit(text("setne", {low}));
                emit(text("setp", {other}));
                emit(text("or", {low, other}));
                break;
            case IR::Cond::Less:
            case IR::Cond::Greater:
                emit(text("seta", {low}));
                break;
            default: // LessEqual, GreaterEqual
                emit(text("setae", {low}));
                break;
            }
            emit(text("movzx", {reg(Register::R10, Size::DWord), low}));
            emit(move(reg(Register::R10, Size::DWord), operand(in.dst)));
            return;
        }
        case Op::FNegate: {
            // Flip the sign bit.
            Size size = in.dst.size;
            OperandPtr dst = operand(in.dst), work = isXmm(dst) ? dst : xmm(0, size);
            emit(move(intConst(size == Size::QWord ? INT64_MIN : INT32_MIN), xmm(1, size)));
            emit(move(operand(in.a), work));
            emit(text("xorps", {work, xmm(1)}));
            if (!sameLocation(work, dst)) emit(move(work, dst));
            return;
        }
        case Op::IntToFloat: {
            OperandPtr source = operand(in.a);
            if (in.a.isConstant()) {
                emit(move(source, reg(Register::R10, in.a.size)));
                source = reg(Register::R10, in.a.size);
            }
            OperandPtr dst = operand(in.dst), work = isXmm(dst) ? dst : xmm(0, in.dst.size);
            // The conversion keeps the register's upper half; clearing it
            // first saves waiting for whatever was computed there.
            emit(text("pxor", {work, work}));
            emit(text(std::string("cvtsi2") + floatSuffix(in.dst.size), {work, source}));
            if (!sameLocation(work, dst)) emit(move(work, dst));
            return;
        }
        case Op::FloatToInt: {
            OperandPtr source = floatOperand(in.a, 0, true), dst = operand(in.dst);
            OperandPtr result = isGeneral(dst) ? dst : reg(Register::R10, in.dst.size);
            emit(text(std::string("cvtt") + floatSuffix(in.a.size) + "2si", {result, source}));
            if (!sameLocation(result, dst)) emit(move(result, dst));
            return;
        }
        case Op::FloatConvert: {
            OperandPtr source = floatOperand(in.a, 0, false), dst = operand(in.dst);
            OperandPtr work = isXmm(dst) ? dst : xmm(0, in.dst.size);
            emit(text(in.a.size == Size::QWord ? "cvtsd2ss" : "cvtss2sd", {work, source}));
            if (!sameLocation(work, dst)) emit(move(work, dst));
            return;
        }

        case Op::ShiftLeft:
        case Op::ShiftRight:
        case Op::UShiftRight: {
            const char* mnemonic = in.op == Op::ShiftLeft ? "shl" : in.op == Op::ShiftRight ? "sar" : "shr";
            Size size = in.dst.size;
            OperandPtr dst = operand(in.dst), a = operand(in.a);
            if (in.b.isConstant()) {
                int64_t count = in.b.constant & (size == Size::QWord ? 63 : 31);
                if (count == 1 && in.op == Op::ShiftLeft && isGeneral(dst) && isGeneral(a)
                    && !sameLocation(dst, a)) {
                    emit(lea(std::make_shared<IndirectOperand>(registerOf(a), true, registerOf(a), 1, 0,
                                                               Size::QWord), dst));
                    return;
                }
                if (!sameLocation(a, dst)) emit(move(a, dst));
                emit(std::make_unique<ShiftInstruction>(mnemonic, dst, intConst(count)));
                return;
            }
            // A variable count must be in cl, but rcx may hold a value: shift
            // in r10 while rcx is parked in r11 (both are scratch).
            OperandPtr work = reg(Register::R10, size);
            emit(move(a, work));
            if (m_usesRcx) emit(move(reg(Register::CX, Size::QWord), reg(Register::R11, Size::QWord)));
            emit(move(operand(in.b), reg(Register::CX, in.b.size)));
            emit(std::make_unique<ShiftInstruction>(mnemonic, work, reg(Register::CX, Size::Byte)));
            if (m_usesRcx) emit(move(reg(Register::R11, Size::QWord), reg(Register::CX, Size::QWord)));
            emit(move(work, dst));
            return;
        }
        case Op::LogicalNot:
        case Op::Compare: {
            // dst = 0; cmp a, b; setcc low byte of dst. When dst shares a
            // register with an operand it is cleared after the cmp (mov
            // keeps the flags).
            const IR::Value b = in.op == Op::Compare ? in.b : IR::Value::makeConstant(0, in.a.size);
            OperandPtr dst = operand(in.dst);
            bool first = isGeneral(dst) && !sameLocation(dst, operand(in.a)) && !sameLocation(dst, operand(b));
            if (first) moveValue(intConst(0), dst);
            compare(in.a, b);
            if (!first) emit(move(intConst(0), dst));
            emit(set(lowByte(in.dst), in.op == Op::Compare ? comparisonType(in.cond) : ComparisonType::Equal));
            return;
        }

        case Op::Jump:
            emit(jmp(in.label, ComparisonType::None));
            return;
        case Op::JumpIfZero:
        case Op::JumpIfNotZero:
            compare(in.a, IR::Value::makeConstant(0, in.a.size));
            emit(jmp(in.label, in.op == Op::JumpIfZero ? ComparisonType::Equal
                                                        : ComparisonType::NotEqual));
            return;
        case Op::Label:
            emit(label(in.label));
            return;

        case Op::Call:
            lowerCall(in);
            return;
        case Op::Return:
            if (in.a) moveValue(operand(in.a), reg(Register::AX, in.a.size));
            restoreCalleeSaved();
            emit(std::make_unique<ReturnInstruction>());
            return;

        case Op::AddressOf:
        case Op::StringAddress: {
            OperandPtr dst = operand(in.dst);
            OperandPtr result = isGeneral(dst) ? dst : reg(Register::R10, Size::QWord);
            if (in.op == Op::AddressOf) emit(lea(operand(in.a), result));
            else emit(std::make_unique<LeaLabelInstruction>(in.label, result));
            if (result != dst) emit(move(result, dst));
            return;
        }
        case Op::Load: {
            // dst = [address]; through r11 unless dst is a register.
            Size size = in.dst.size;
            OperandPtr source = address(in, size), dst = operand(in.dst);
            if (isGeneral(dst) && (int)size < (int)Size::DWord) {
                // movzx writes the whole register: no wait for its old value.
                emit(text("movzx", {reg(registerOf(dst), Size::DWord), source}));
            } else if (isRegister(dst)) {
                emit(move(source, dst));
            } else {
                emit(move(source, reg(Register::R11, size)));
                emit(move(reg(Register::R11, size), dst));
            }
            return;
        }
        case Op::Store: {
            // [address] = value; through r11 unless the value is a register
            // or a 32-bit immediate.
            Size size = in.b.size;
            OperandPtr destination = address(in, size);
            OperandPtr value = operand(in.b);
            bool direct = isRegister(value) || (isConstant(value) && fitsImmediate(immediate(in.b)));
            if (!direct) {
                emit(move(value, reg(Register::R11, size)));
                value = reg(Register::R11, size);
            }
            emit(move(value, destination));
            return;
        }
        }
    }

    void CodeGenerator::lowerCall(const IR::Instruction& in) {
        // Nothing comes back from this call, so align the stack here: the
        // function may have no frame.
        if (in.noReturn && m_optimize) emit(text("and", {reg(Register::SP, Size::QWord), intConst(-16)}));
        // Arguments are already in stable storage (temps / constants), so
        // loading the argument registers cannot overwrite one another.
        std::vector<Register> registers = argumentRegisters(m_platform);
        // Arguments take the argument registers in order; the rest, and any
        // the IR marks as stack-only (System V C structs), go on the stack in
        // argument order.
        //
        // Floats of C calls (argFloat) go in xmm registers: on System V, the
        // next of xmm0-7 (they don't use a general register; past 8, the
        // stack); on Windows, xmm<position> as well as their general
        // register (which variadic callees read).
        std::vector<size_t> registerArgs, stackArgList;
        std::vector<std::pair<size_t, int>> xmmArgs; // arg index, xmm number
        const bool windows = m_platform == Platform::Win;
        for (size_t i = 0; i < in.args.size(); i++) {
            bool onStack = i < in.argOnStack.size() && in.argOnStack[i];
            bool isFloat = i < in.argFloat.size() && in.argFloat[i];
            if (isFloat && !windows) {
                if (xmmArgs.size() < 8) xmmArgs.push_back({i, (int)xmmArgs.size()});
                else stackArgList.push_back(i);
                continue;
            }
            if (!onStack && registerArgs.size() < registers.size()) {
                if (isFloat) xmmArgs.push_back({i, (int)registerArgs.size()});
                registerArgs.push_back(i);
            } else {
                stackArgList.push_back(i);
            }
        }
        size_t stackArgs = stackArgList.size();

        // rsp is 16-byte aligned here (the prologue rounds the frame). Keep it
        // aligned at the `call` after pushing the stack arguments.
        int64_t alignPadding = (stackArgs % 2) ? 8 : 0;
        int64_t shadowSpace = (m_platform == Platform::Win) ? 32 : 0;
        if (alignPadding)
            emit(sub(reg(Register::SP, Size::QWord), intConst(alignPadding)));

        // Stack arguments, right to left.
        for (size_t k = stackArgList.size(); k > 0; k--)
            emit(push(operand(in.args[stackArgList[k - 1]])));

        // Register arguments, sized to each argument's value. An argument may
        // itself live in another argument register, so load them as one
        // parallel move.
        std::vector<RegisterMove> loads;
        for (size_t r = 0; r < registerArgs.size(); r++)
            loads.push_back({operand(in.args[registerArgs[r]]), registers[r], in.args[registerArgs[r]].size});
        for (const auto& [index, number] : xmmArgs)
            loads.push_back({operand(in.args[index]), (Register)((int)Register::XMM0 + number), in.args[index].size});
        // A call through an address (a function value, or a virtual method from
        // its vtable): the address goes in rax.
        if (in.label.empty()) loads.push_back({operand(in.a), Register::AX, Size::QWord});
        emitParallelMoves(std::move(loads));

        // Windows: 32 bytes of shadow space directly above the return address.
        if (shadowSpace)
            emit(sub(reg(Register::SP, Size::QWord), intConst(shadowSpace)));
        // System V variadic calls (printf, ...) read the number of vector
        // registers used from al. Fractal's own functions don't.
        const bool external = std::find(m_ir.externals.begin(), m_ir.externals.end(), in.label) != m_ir.externals.end();
        if (!windows && external)
            emit(move(intConst((int64_t)xmmArgs.size()), reg(Register::AX, Size::DWord)));

        if (in.label.empty()) emit(text("call", {reg(Register::AX, Size::QWord)}));
        else emit(call(in.label));
        if (in.noReturn) return;

        int64_t cleanup = alignPadding + 8 * (int64_t)stackArgs + shadowSpace;
        if (cleanup)
            emit(add(reg(Register::SP, Size::QWord), intConst(cleanup)));

        // Copy the return value out of rax (and rdx), or xmm0 for a C
        // function's float, into the result temps.
        if (in.dst)
            emit(move(in.floatResult ? xmm(0, in.dst.size) : reg(Register::AX, in.dst.size),
                      operand(in.dst)));
        if (in.dst2)
            emit(move(reg(Register::DX, in.dst2.size), operand(in.dst2)));
    }

    // -- Floats -------------------------------------------------------------------

    // "sd" for f64, "ss" for f32 (the suffix of SSE scalar instructions).
    std::string CodeGenerator::floatSuffix(Size size) {
        return size == Size::QWord ? "sd" : "ss";
    }

    OperandPtr CodeGenerator::xmm(int n, Size size) {
        return reg((Register)((int)Register::XMM0 + n), size);
    }

    InstructionPtr CodeGenerator::text(const std::string& mnemonic, std::vector<OperandPtr> operands) {
        return std::make_unique<TextInstruction>(mnemonic, std::move(operands));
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
            case InstructionType::Bitwise: {
                // Like add: a 32-bit immediate at most, one memory operand.
                auto* bitwise = static_cast<BitwiseInstruction*>((*instructions)[i].get());
                OperandPtr other = validateImmediate(instructions, i, bitwise->other);
                if (other != bitwise->other) {
                    i++; // the immediate's move was inserted before
                    bitwise = static_cast<BitwiseInstruction*>((*instructions)[i].get());
                    bitwise->other = other;
                }
                size_t before = instructions->size();
                validateBinOperands(instructions, i, bitwise->destination, &bitwise->other);
                i += instructions->size() - before;
                break;
            }
            case InstructionType::Subtract:
                validateSub(instructions, i);
                break;
            case InstructionType::Multiply:
                validateMul(instructions, i);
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
            moveInstruction->signExtend = !moveInstruction->zeroExtend;
            // movsx / movzx need a register destination; widen into AX, then store.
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
        if (isLargeImmediate(pushInstruction->src) || isXmm(pushInstruction->src) ||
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
