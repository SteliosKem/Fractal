// CodeGenerator.cpp
// IR -> x86-64 lowering, calling conventions and instruction legalization.
// The AST -> IR half lives in IR/IRBuilder.cpp.

#include "CodeGenerator.h"
#include "IR/IRBuilder.h"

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

    static const char* registerName(Register r) {
        static const char* names[] = {"rbx?", "rbx", "rcx", "rdx", "rdi", "rsi", "rbp", "rsp",
                                      "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};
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
        options.reportWithDprintf = platform != Platform::Win;
        options.windowsABI = platform == Platform::Win;
        options.sourceRoot = m_sourceRoot;
        IRBuilder builder(m_errorHandler, options);
        m_ir = builder.build(program);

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
            // A 32-bit value as its signed twin: the same bits, and always
            // usable as an immediate (a u32 can be above INT32_MAX).
            return intConst(value.size == Size::DWord ? (int64_t)(int32_t)value.constant : value.constant);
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
                emit(move(moves[k].source, reg(moves[k].destination, moves[k].size)));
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
        for (const auto& in : function.body) {
            if (in.op != IR::Op::Call) continue;
            size_t r = 0;
            for (size_t i = 0; i < in.args.size() && r < argRegs.size(); i++) {
                if (i < in.argOnStack.size() && in.argOnStack[i]) continue;
                if (in.args[i].isTemp()) hints.emplace(in.args[i].id, argRegs[r]);
                r++;
            }
        }

        m_allocation = m_registerAllocation
            ? allocateRegisters(function, allocatableRegisters(m_platform),
                                callerSavedRegisters(m_platform), hints)
            : RegisterAllocation{};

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
        for (const auto& in : function.body) {
            for (const IR::Value* v : {&in.a, &in.b})
                if (v->isTemp()) used[v->id] = true;
            for (const auto& arg : in.args)
                if (arg.isTemp()) used[arg.id] = true;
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

        m_liveOut = computeLiveness(function);
        for (size_t i = 0; i < function.body.size();)
            i += lowerAt(i);

        // Keep rsp 16-byte aligned after the prologue, as both the System V
        // and Windows x64 ABIs require at every call.
        funcInstr->stackAlloc = (m_currentStackIndex + 15) & ~int64_t(15);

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

    size_t CodeGenerator::lowerAt(size_t i) {
        const auto& body = m_function->body;
        const IR::Instruction& in = body[i];

        // A marker wherever the source line changes.
        if (in.line && in.line != m_lastLine) {
            emit(std::make_unique<SourceLineInstruction>(in.line, m_function->file));
            m_lastLine = in.line;
        }

        // Compare-and-branch: `t = a < b; if t == 0 goto L` where t is not
        // used afterwards becomes `cmp a, b; jge L` (no 0/1 value at all).
        if (in.op == IR::Op::Compare && i + 1 < body.size()) {
            const IR::Instruction& next = body[i + 1];
            bool branchOnResult = (next.op == IR::Op::JumpIfZero || next.op == IR::Op::JumpIfNotZero)
                                  && next.a == in.dst;
            const auto& live = m_liveOut[i + 1];
            bool resultDead = std::find(live.begin(), live.end(), in.dst.id) == live.end();
            if (branchOnResult && resultDead) {
                ComparisonType type = comparisonType(in.cond);
                emit(cmp(operand(in.a), operand(in.b)));
                emit(jmp(next.label, next.op == IR::Op::JumpIfZero ? inverse(type) : type));
                return 2;
            }
        }

        lowerInstruction(in);
        return 1;
    }

    void CodeGenerator::lowerInstruction(const IR::Instruction& in) {
        using IR::Op;
        switch (in.op) {
        case Op::ZeroExtend: {
            auto widen = std::make_unique<MoveInstruction>(operand(in.a), operand(in.dst));
            widen->destSize = in.dst.size;
            widen->srcSize = in.a.size;
            widen->zeroExtend = true;
            emit(std::move(widen));
            return;
        }
        case Op::Copy:
        case Op::SignExtend:
        case Op::Truncate: {
            // Legalization turns size changes into movsx / low-bit moves.
            OperandPtr src = operand(in.a), dst = operand(in.dst);
            // A copy between temps that share a register is free.
            bool sameRegister = in.op == Op::Copy
                && src->getType() == OperandType::Register
                && dst->getType() == OperandType::Register
                && std::static_pointer_cast<const RegisterOperand>(src)->reg
                       == std::static_pointer_cast<const RegisterOperand>(dst)->reg;
            if (!sameRegister) emit(move(src, dst));
            return;
        }

        case Op::Negate:
            emit(move(operand(in.a), operand(in.dst)));
            emit(negate(operand(in.dst)));
            return;
        case Op::BitNot:
            emit(move(operand(in.a), operand(in.dst)));
            emit(bitwiseNot(operand(in.dst)));
            return;
        case Op::LogicalNot:
            // cmp a, 0; dst = 0; sete low byte of dst. Zeroing dst after the
            // cmp (mov keeps the flags) is safe even if dst shares a's register.
            emit(cmp(operand(in.a), intConst(0)));
            emit(move(intConst(0), operand(in.dst)));
            emit(set(lowByte(in.dst), ComparisonType::Equal));
            return;

        case Op::Add:
        case Op::Sub:
        case Op::Mul: {
            // dst = a; dst op= b. The builder never makes dst alias b.
            OperandPtr dst = operand(in.dst);
            emit(move(operand(in.a), dst));
            OperandPtr b = operand(in.b);
            emit(in.op == Op::Add ? add(dst, b) : in.op == Op::Sub ? sub(dst, b) : mul(dst, b));
            return;
        }
        case Op::UDiv:
        case Op::UMod: {
            // Like idiv below, with rdx zero instead of the sign.
            Size size = in.dst.size;
            emit(move(operand(in.a), reg(Register::AX, size)));
            OperandPtr divisor = operand(in.b);
            if (in.b.isConstant()) {
                emit(move(divisor, reg(Register::R10, size)));
                divisor = reg(Register::R10, size);
            }
            emit(move(intConst(0), reg(Register::DX, size)));
            emit(text("div", {divisor}));
            emit(move(reg(in.op == Op::UDiv ? Register::AX : Register::DX, size), operand(in.dst)));
            return;
        }
        case Op::Div:
        case Op::Mod: {
            // idiv divides rdx:rax by its operand, which cannot be an
            // immediate: the quotient lands in rax, the remainder in rdx.
            Size size = in.dst.size;
            emit(move(operand(in.a), reg(Register::AX, size)));
            emit(std::make_unique<CdqInstruction>(size)); // cdq / cqo
            OperandPtr divisor = operand(in.b);
            if (in.b.isConstant()) {
                emit(move(divisor, reg(Register::R10, size)));
                divisor = reg(Register::R10, size);
            }
            emit(std::make_unique<DivInstruction>(divisor));
            emit(move(reg(in.op == Op::Div ? Register::AX : Register::DX, size), operand(in.dst)));
            return;
        }
        // Floats: their bits live in general registers / memory; arithmetic
        // goes through xmm0 / xmm1.
        case Op::FAdd:
        case Op::FSub:
        case Op::FMul:
        case Op::FDiv: {
            const char* base = in.op == Op::FAdd ? "add" : in.op == Op::FSub ? "sub"
                             : in.op == Op::FMul ? "mul" : "div";
            loadXmm(0, in.a);
            loadXmm(1, in.b);
            emit(text(std::string(base) + floatSuffix(in.dst.size), {xmm(0), xmm(1)}));
            emit(move(xmm(0, in.dst.size), operand(in.dst)));
            return;
        }
        case Op::FCompare: {
            // ucomis* sets the flags like an unsigned compare; NaN makes it
            // "unordered" (parity set), which only != counts as true.
            // a < b is b > a: seta / setae are false when unordered.
            bool swap = in.cond == IR::Cond::Less || in.cond == IR::Cond::LessEqual;
            loadXmm(0, swap ? in.b : in.a);
            loadXmm(1, swap ? in.a : in.b);
            emit(text(std::string("ucomis") + floatSuffix(in.a.size).substr(1), {xmm(0), xmm(1)}));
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
            emit(move(operand(in.a), reg(Register::R10, size)));
            if (size == Size::QWord) {
                emit(move(intConst(INT64_MIN), reg(Register::R11, Size::QWord)));
                emit(text("xor", {reg(Register::R10, size), reg(Register::R11, size)}));
            } else {
                emit(text("xor", {reg(Register::R10, size), intConst(INT32_MIN)}));
            }
            emit(move(reg(Register::R10, size), operand(in.dst)));
            return;
        }
        case Op::IntToFloat: {
            OperandPtr source = operand(in.a);
            if (in.a.isConstant()) {
                emit(move(source, reg(Register::R10, in.a.size)));
                source = reg(Register::R10, in.a.size);
            }
            emit(text(std::string("cvtsi2") + floatSuffix(in.dst.size), {xmm(0), source}));
            emit(move(xmm(0, in.dst.size), operand(in.dst)));
            return;
        }
        case Op::FloatToInt: {
            loadXmm(0, in.a);
            OperandPtr result = reg(Register::R10, in.dst.size);
            emit(text(std::string("cvtt") + floatSuffix(in.a.size) + "2si", {result, xmm(0)}));
            emit(move(result, operand(in.dst)));
            return;
        }
        case Op::FloatConvert: {
            loadXmm(0, in.a);
            emit(text(in.a.size == Size::QWord ? "cvtsd2ss" : "cvtss2sd", {xmm(0), xmm(0)}));
            emit(move(xmm(0, in.dst.size), operand(in.dst)));
            return;
        }

        case Op::BitAnd:
        case Op::BitOr:
        case Op::BitXor: {
            OperandPtr dst = operand(in.dst);
            emit(move(operand(in.a), dst));
            const char* mnemonic = in.op == Op::BitAnd ? "and" : in.op == Op::BitOr ? "or" : "xor";
            emit(std::make_unique<BitwiseInstruction>(mnemonic, dst, operand(in.b)));
            return;
        }
        case Op::ShiftLeft:
        case Op::ShiftRight:
        case Op::UShiftRight: {
            const char* mnemonic = in.op == Op::ShiftLeft ? "shl" : in.op == Op::ShiftRight ? "sar" : "shr";
            Size size = in.dst.size;
            if (in.b.isConstant()) {
                OperandPtr dst = operand(in.dst);
                emit(move(operand(in.a), dst));
                int64_t count = in.b.constant & (size == Size::QWord ? 63 : 31);
                emit(std::make_unique<ShiftInstruction>(mnemonic, dst, intConst(count)));
                return;
            }
            // A variable count must be in cl, but rcx may hold a value: shift
            // in r10 while rcx is parked in r11 (both are scratch).
            OperandPtr work = reg(Register::R10, size);
            emit(move(operand(in.a), work));
            emit(move(reg(Register::CX, Size::QWord), reg(Register::R11, Size::QWord)));
            emit(move(operand(in.b), reg(Register::CX, in.b.size)));
            emit(std::make_unique<ShiftInstruction>(mnemonic, work, reg(Register::CX, Size::Byte)));
            emit(move(reg(Register::R11, Size::QWord), reg(Register::CX, Size::QWord)));
            emit(move(work, operand(in.dst)));
            return;
        }
        case Op::Compare:
            // cmp a, b; dst = 0; setcc low byte of dst (see LogicalNot).
            emit(cmp(operand(in.a), operand(in.b)));
            emit(move(intConst(0), operand(in.dst)));
            emit(set(lowByte(in.dst), comparisonType(in.cond)));
            return;

        case Op::Jump:
            emit(jmp(in.label, ComparisonType::None));
            return;
        case Op::JumpIfZero:
        case Op::JumpIfNotZero:
            emit(cmp(operand(in.a), intConst(0)));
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
            if (in.a)
                emit(move(operand(in.a), reg(Register::AX, in.a.size)));
            restoreCalleeSaved();
            emit(std::make_unique<ReturnInstruction>());
            return;

        case Op::AddressOf:
            emit(lea(operand(in.a), reg(Register::R10, Size::QWord)));
            emit(move(reg(Register::R10, Size::QWord), operand(in.dst)));
            return;
        case Op::StringAddress:
            emit(std::make_unique<LeaLabelInstruction>(in.label, reg(Register::R10, Size::QWord)));
            emit(move(reg(Register::R10, Size::QWord), operand(in.dst)));
            return;
        case Op::Load: {
            // dst = [address]; through r11 unless dst is a register.
            Size size = in.dst.size;
            Register base = addressRegister(in.a);
            OperandPtr dst = operand(in.dst);
            if (dst->getType() == OperandType::Register) {
                emit(move(indirect(base, size), dst));
            } else {
                emit(move(indirect(base, size), reg(Register::R11, size)));
                emit(move(reg(Register::R11, size), dst));
            }
            return;
        }
        case Op::Store: {
            // [address] = value; through r11 unless the value is a register
            // or a 32-bit immediate.
            Size size = in.b.size;
            Register base = addressRegister(in.a);
            OperandPtr value = operand(in.b);
            bool direct = value->getType() == OperandType::Register
                || (value->getType() == OperandType::IntegerConstant
                    && static_cast<const IntegerConstant*>(value.get())->fitsImm32());
            if (!direct) {
                emit(move(value, reg(Register::R11, size)));
                value = reg(Register::R11, size);
            }
            emit(move(value, indirect(base, size)));
            return;
        }
        }
    }

    void CodeGenerator::lowerCall(const IR::Instruction& in) {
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

        // A call through an address (a virtual method from its vtable): the
        // address goes to r11 first, before the argument registers are filled
        // (it may live in one) and before rsp moves. Nothing below uses r11.
        const bool indirectCall = in.label.empty() && in.a;
        if (indirectCall) emit(move(operand(in.a), reg(Register::R11, Size::QWord)));

        // rsp is 16-byte aligned here (the prologue rounds the frame). Keep it
        // aligned at the `call` after pushing the stack arguments.
        int64_t alignPadding = (stackArgs % 2) ? 8 : 0;
        int64_t shadowSpace = (m_platform == Platform::Win) ? 32 : 0;
        if (alignPadding)
            emit(sub(reg(Register::SP, Size::QWord), intConst(alignPadding)));

        // Stack arguments, right to left.
        for (size_t k = stackArgList.size(); k > 0; k--)
            emit(push(operand(in.args[stackArgList[k - 1]])));

        // Float arguments first, while the general registers still hold
        // their sources (xmm registers are never allocated).
        for (const auto& [index, number] : xmmArgs) loadXmm(number, in.args[index]);

        // Register arguments, sized to each argument's value. An argument may
        // itself live in another argument register, so load them as one
        // parallel move.
        std::vector<RegisterMove> loads;
        for (size_t r = 0; r < registerArgs.size(); r++)
            loads.push_back({operand(in.args[registerArgs[r]]), registers[r], in.args[registerArgs[r]].size});
        emitParallelMoves(std::move(loads));

        // Windows: 32 bytes of shadow space directly above the return address.
        if (shadowSpace)
            emit(sub(reg(Register::SP, Size::QWord), intConst(shadowSpace)));
        // System V variadic calls (printf, ...) read the number of vector
        // registers used from al.
        if (m_platform == Platform::Mac)
            emit(move(intConst((int64_t)xmmArgs.size()), reg(Register::AX, Size::DWord)));

        if (indirectCall) emit(text("call", {reg(Register::R11, Size::QWord)}));
        else emit(call(in.label));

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

    // xmm<n> = a float's bits (a constant goes through r10).
    void CodeGenerator::loadXmm(int n, const IR::Value& value) {
        OperandPtr source = operand(value);
        if (value.isConstant()) {
            emit(move(source, reg(Register::R10, value.size)));
            source = reg(Register::R10, value.size);
        }
        emit(move(source, xmm(n, value.size)));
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
