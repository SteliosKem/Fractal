// CodeGenerator.h
// The x86-64 half of code generation. generate() first lowers the analyzed
// AST to the three-address IR (IRBuilder), then lowers each IR instruction to
// x86 instructions:
//
//   * Every IR temp gets its own stack slot ("pseudo-register replacement").
//     A register allocator can later replace this mapping without touching
//     the IR builder.
//   * The calling convention (System V on macOS, Win64 on Windows), the
//     stack frame layout and argument passing live here.
//   * A legalization pass then rewrites instructions x86 cannot encode
//     (two memory operands, 64-bit immediates, imul to memory, ...).
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once

#include "Error/Error.h"
#include "IR/IR.h"
#include "Instructions.h"
#include <filesystem>
#include <optional>
#include <set>
#include "Parser/Nodes.h"
#include "RegisterAllocator.h"

namespace Fractal {

enum class Platform {
    Win,
    Mac
};

// Where a function's variables live, for debuggers (`Fractal -g`). Offsets
// are from rbp; `indirect` means the slot holds the value's address.
struct DebugVariable {
    std::string name;
    std::string type;
    uint32_t line{ 0 };   // where it's declared (a parameter: the function's line)
    int64_t offset{ 0 };  // the value (or its address) is at [rbp + offset]
    int64_t size{ 0 };
    bool indirect{ false };
};

struct DebugFunction {
    std::string name;
    std::string file;     // relative to the source root, as in line markers
    uint32_t line{ 0 };
    std::vector<DebugVariable> variables;
};

struct CodeGenObjects {
    const std::vector<std::string>* externals{};
    const std::unordered_map<std::string, std::string>* strings{};
    const std::vector<GlobalVariable>* globals{};
};

class CodeGenerator {
public:
    CodeGenerator(ErrorHandler* errorHandler) : m_errorHandler{ errorHandler } {}

    // AST -> IR -> x86. Errors (unsupported features) are reported to the
    // ErrorHandler; callers must check it before emitting the result.
    const InstructionList& generate(const ProgramFile& program, Platform platform);

    const InstructionList& instructions() const { return m_instructions; }
    const IR::Program& ir() const { return m_ir; }

    // Turn register allocation off to keep every temp in a stack slot
    // (`Fractal --no-regalloc`); useful for debugging and comparison.
    void setRegisterAllocation(bool enabled) { m_registerAllocation = enabled; }
    // Optimize the IR (`Fractal --no-optimize` and `-g` turn it off).
    void setOptimize(bool enabled) { m_optimize = enabled; }
    // Debug builds (`-g`): every parameter gets its slot, even unread ones,
    // so a debugger can show it.
    void setDebugInfo(bool enabled) { m_debugInfo = enabled; }
    // Runtime array bounds checks (`Fractal --no-bounds-checks` turns off).
    void setBoundsChecks(bool enabled) { m_boundsChecks = enabled; }
    void setContracts(bool enabled) { m_contracts = enabled; }
    // Report what costs time in loops, except in `library` files.
    void setPerformanceNotes(std::set<std::filesystem::path> library) { m_performanceNotes = std::move(library); }
    // Line markers name files relative to this folder; empty: by file name.
    void setSourceRoot(const std::filesystem::path& root) { m_sourceRoot = root; }
    // Each function's variables and where they live (`Fractal -g`).
    const std::vector<DebugFunction>& debugFunctions() const { return m_debugFunctions; }
    // Which temp went to which register, per function (`Fractal -v`).
    const std::string& allocationSummary() const { return m_allocationSummary; }
    const CodeGenObjects genObjects() const {
        return CodeGenObjects{&m_ir.externals, &m_ir.strings, &m_ir.globals};
    }

private:
    // -- IR -> x86 ----------------------------------------------------------
    void lowerFunction(const IR::Function& function);
    void lowerInstruction(const IR::Instruction& in);
    void lowerCall(const IR::Instruction& in);
    void lowerBinary(const IR::Instruction& in);
    void lowerFloatBinary(const IR::Instruction& in);
    bool divideByConstant(const IR::Instruction& in);
    // Set the flags for a comparison; branch on one of floats.
    void compare(const IR::Value& a, const IR::Value& b);
    void compareFloats(const IR::Instruction& in);
    void branchOnFloats(const IR::Instruction& in, const std::string& label, bool whenTrue);

    // Restores the callee-saved registers the function used (before `ret`).
    void restoreCalleeSaved();

    // Fills several registers "at once": each source is read before any
    // destination it shares a register with is overwritten. Cycles (e.g. a
    // swap of rdi and rsi) are broken through r10. Used for argument setup
    // and for copying parameters out of the argument registers.
    struct RegisterMove {
        OperandPtr source;
        Register destination;
        Size size;
    };
    void emitParallelMoves(std::vector<RegisterMove> moves);

    // The x86 operand for an IR value: the allocated register or a stack
    // slot for temps, a stack slot for stack objects, [rel symbol] for
    // globals, an immediate for constants.
    OperandPtr operand(const IR::Value& value);
    // The low byte of a temp's stack slot (for setcc).
    OperandPtr lowByte(const IR::Value& temp);

    // Emit a single instruction into the current function. Moves from a
    // register to itself are dropped.
    void emit(InstructionPtr instr);

    // Lowers body[i] (and body[i + 1] when the two fuse); returns how many
    // IR instructions were consumed.
    size_t lowerAt(size_t i);
    uint32_t m_lastLine{ 0 };   // source line of the last SourceLine marker
    // The register holding an address operand: its own register if the
    // value is already in one, else r10 after loading it there.
    Register addressRegister(const IR::Value& address);
    // The memory a Load / Store accesses (an index in memory goes in rdx).
    OperandPtr address(const IR::Instruction& in, Size size);
    // Like emit(move(...)), but clears a register with xor. Overwrites the
    // flags, so not between a comparison and its use.
    void moveValue(OperandPtr source, OperandPtr destination);
    OperandPtr floatOperand(const IR::Value& value, int scratch, bool allowMemory);

    // -- Instruction factories ----------------------------------------------
    InstructionPtr move(OperandPtr source, OperandPtr destination);
    InstructionPtr text(const std::string& mnemonic, std::vector<OperandPtr> operands);
    static std::string floatSuffix(Size size);
    OperandPtr xmm(int n, Size size = Size::QWord);
    InstructionPtr lea(OperandPtr source, OperandPtr destination);
    InstructionPtr negate(OperandPtr source);
    InstructionPtr bitwiseNot(OperandPtr source);
    InstructionPtr add(OperandPtr destination, OperandPtr other);
    InstructionPtr sub(OperandPtr destination, OperandPtr other);
    InstructionPtr mul(OperandPtr destination, OperandPtr other);
    InstructionPtr cmp(OperandPtr left, OperandPtr right);
    InstructionPtr set(OperandPtr operand, ComparisonType type);
    InstructionPtr jmp(const std::string& label, ComparisonType type);
    InstructionPtr call(const std::string& func);
    InstructionPtr push(OperandPtr src);
    OperandPtr reg(Register register_, Size size = Size::DWord);
    OperandPtr intConst(int64_t integer);
    InstructionPtr label(const std::string& name);

    // -- Stack --------------------------------------------------------------
    int64_t allocateStack(Size size);
    // Reserves `bytes` of 8-byte aligned stack space (arrays).
    int64_t allocateBytes(int64_t bytes);

    // -- Validation -- second pass over emitted instructions ---------------
    void validateInstructions(InstructionList* instructions);
    void validateFunction(Instruction* instruction);
    void validateMove(InstructionList* instructions, size_t i);
    void validateAdd(InstructionList* instructions, size_t i);
    void validateSub(InstructionList* instructions, size_t i);
    void validateMul(InstructionList* instructions, size_t i);
    void validateCmp(InstructionList* instructions, size_t i);
    void validatePush(InstructionList* instructions, size_t i);
    OperandPtr validateImmediate(InstructionList* instructions, size_t i, OperandPtr operand);
    void validateMoveOperands(InstructionList* instructions, size_t i,
                              OperandPtr source, OperandPtr* destination);
    void validateBinOperands(InstructionList* instructions, size_t i,
                             OperandPtr source, OperandPtr* other);

private:
    IR::Program m_ir{};
    InstructionList m_instructions{};
    Platform m_platform{};

    bool m_registerAllocation{ true };
    bool m_optimize{ true };
    bool m_boundsChecks{ true };
    bool m_contracts{ true };
    std::optional<std::set<std::filesystem::path>> m_performanceNotes;
    std::filesystem::path m_sourceRoot{};
    std::string m_allocationSummary{};

    // Per-function lowering state.
    const IR::Function* m_function{ nullptr };
    RegisterAllocation m_allocation{};
    std::vector<bool> m_deadAfterNext{}; // per IR instruction, see lowerFunction
    bool m_usesRcx{ false };             // some temp lives in rcx
    int m_labelCount{ 0 };
    // Callee-saved registers this function uses, with their save slots.
    std::vector<std::pair<Register, OperandPtr>> m_savedRegisters{};
    int64_t m_currentStackIndex{};
    std::unordered_map<uint32_t, OperandPtr> m_tempSlots{};    // temp id -> slot
    std::vector<DebugFunction> m_debugFunctions{};
    bool m_debugInfo{ false };
    std::unordered_map<uint32_t, int64_t> m_objectOffsets{};   // stack object id -> offset
    InstructionList* m_currentList{ nullptr };

    ErrorHandler* m_errorHandler{ nullptr };
};

} // namespace Fractal
