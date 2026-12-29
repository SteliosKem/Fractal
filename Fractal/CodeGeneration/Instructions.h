// Instructions.h
// Contains Instruction related definitions
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once
#include "Common.h"
#include <iostream>

namespace Fractal {
	enum class InstructionType {
		// Definitions
		FunctionDefinition,

		// Instructions
		Instruction,
		Move,
		Lea,        // `lea reg, [rbp - X]` — load effective address of a stack slot
		LeaLabel,   // `lea reg, [rel <label>]` — load effective address of a labeled symbol
		Return,
		Negate,
		BitwiseNot,
		Add,
		Subtract,
		Multiply,
		Divide,
		Remainder,
		Bitwise,    // and / or / xor
		Text,       // any other instruction, written as given (SSE: addsd, ucomisd, ...)
		Shift,      // shl / sar
		Cdq,
		Compare,
		Set,
		Jump,
		Label,
		Call,
		Push,
		Pop,

		// Not an instruction: marks where the code for a source line starts
		// (emitted as a `; line N` comment).
		SourceLine
	};

	enum class OperandType {
		Operand,
		IntegerConstant,
		Register,
		Temp,
		Indirect,  // `[reg]` — memory through a pointer held in a register
		Global     // `[rel symbol]` — a global variable in the data section
	};

	enum class Register : uint8_t {
		AX = 0,
		BX = 1,
		CX = 2,
		DX = 3,
		DI = 4,
		SI = 5,
		BP = 6,
		SP = 7,
		R8 = 8,
		R9 = 9,
		R10 = 10,
		R11 = 11,
		// Callee-saved; used by the register allocator for temps.
		R12 = 12,
		R13 = 13,
		R14 = 14,
		R15 = 15,
		// SSE registers: float values, float arguments / results of C calls.
		// xmm0 and xmm1 are scratch; the others can be allocated.
		XMM0 = 16, XMM1, XMM2, XMM3, XMM4, XMM5, XMM6, XMM7,
		XMM8, XMM9, XMM10, XMM11, XMM12, XMM13, XMM14, XMM15,
	};

	enum class ComparisonType {
		Equal,
		NotEqual,
		Greater,
		GreaterEqual,
		Less,
		LessEqual,
		Below,         // unsigned <
		AboveEqual,    // unsigned >=
		Above,         // unsigned >
		BelowEqual,    // unsigned <=
		None
	};

#define INSTR_TYPE(x) InstructionType getType() const override { return InstructionType::x; }

	class Operand {
	public:
		virtual ~Operand() = default;
		virtual OperandType getType() const { return OperandType::Operand; }
		virtual Size getSize() const { return Size::DWord; }
		virtual void print() const {}
	};

	// Operands are immutable values shared between instructions. To change an
	// operand's size, build a new operand; never mutate a shared one (doing so
	// used to resize a variable's stack slot everywhere it was used).
	using OperandPtr = std::shared_ptr<const Operand>;

	class IntegerConstant : public Operand {
	public:
		IntegerConstant(int64_t integer) : integer{ integer } {}
		virtual OperandType getType() const override { return OperandType::IntegerConstant; }
		void print() const override { std::cout << integer; }
		// x86 instructions only take sign-extended 32-bit immediates, except
		// `mov reg, imm64`.
		bool fitsImm32() const { return integer >= INT32_MIN && integer <= INT32_MAX; }
	public:
		const int64_t integer;
	};

	class RegisterOperand : public Operand {
	public:
		RegisterOperand(Register reg, Size size = Size::DWord) : reg{ reg }, size{ size } {}
		virtual OperandType getType() const override { return OperandType::Register; }
		void print() const override { std::cout << '%' << (int)reg; }
		virtual Size getSize() const override { return size; }
	public:
		const Register reg;
		const Size size;
	};

	class TempOperand : public Operand {
	public:
		TempOperand(int64_t stackOffset, Size size) : stackOffset{ stackOffset }, size{ size } {}
		virtual OperandType getType() const override { return OperandType::Temp; }
		void print() const override { std::cout << "Stack access " << stackOffset; }
		virtual Size getSize() const override { return size; }
	public:
		const int64_t stackOffset;
		const Size size;
	};

	// Memory through registers: `SIZE [base + index * scale + disp]` (no
	// index: just the base). The registers must hold the address when the
	// instruction executes; the operand carries no liveness information.
	class IndirectOperand : public Operand {
	public:
		IndirectOperand(Register baseReg, Size size) : baseReg{ baseReg }, size{ size } {}
		IndirectOperand(Register baseReg, bool hasIndex, Register index, int64_t scale, int64_t disp, Size size)
			: baseReg{ baseReg }, size{ size }, hasIndex{ hasIndex }, index{ index }, scale{ scale }, disp{ disp } {}
		virtual OperandType getType() const override { return OperandType::Indirect; }
		void print() const override { std::cout << "[" << (int)baseReg << "]"; }
		virtual Size getSize() const override { return size; }
	public:
		const Register baseReg;
		const Size size;
		const bool hasIndex{ false };
		const Register index{ Register::AX };
		const int64_t scale{ 1 };
		const int64_t disp{ 0 };
	};

	// A global variable, addressed RIP-relative: `SIZE [rel symbol]`. The
	// symbol is mangled for the platform at emission time.
	class GlobalOperand : public Operand {
	public:
		GlobalOperand(std::string symbol, Size size) : symbol{ std::move(symbol) }, size{ size } {}
		virtual OperandType getType() const override { return OperandType::Global; }
		void print() const override { std::cout << "Global " << symbol; }
		virtual Size getSize() const override { return size; }
	public:
		const std::string symbol;
		const Size size;
	};

	class Instruction {
	public:
		virtual ~Instruction() = default;
		virtual InstructionType getType() const { return InstructionType::Instruction; }
		virtual void print() const {}
	};

	// Each instruction lives in exactly one InstructionList — the validation
	// pass moves them between lists without ever aliasing. unique_ptr makes
	// that single-ownership explicit and prevents accidental aliasing bugs.
	using InstructionPtr = std::unique_ptr<Instruction>;
	using InstructionList = std::vector<InstructionPtr>;

	// `; line N file`: the following instructions come from line N of `file`.
	class SourceLineInstruction : public Instruction {
	public:
		SourceLineInstruction(uint32_t line, std::string file) : line{ line }, file{ std::move(file) } {}
		INSTR_TYPE(SourceLine)
		virtual void print() const override { std::cout << sourceLineMarker(line, file); }
		uint32_t line;
		std::string file;
	};

	class FunctionDefInstruction : public Instruction {
	public:
		FunctionDefInstruction(const std::string& name, InstructionList instructions)
			: name{ name }, instructions{ std::move(instructions) } {}
		INSTR_TYPE(FunctionDefinition)
		virtual void print() const override {
			std::cout << "Function " << name << " stack alloc " << stackAlloc << ":\n";
			for (const auto& instruction : instructions) {
				std::cout << "    ";
				instruction->print();
			}
			std::cout << '\n';
		}
	public:
		std::string name;
		InstructionList instructions;
		uint64_t stackAlloc{ 0 };
		bool frameless{ false };  // uses no stack at all: rbp isn't set up
		uint32_t line{ 0 };   // source line of the definition (0: generated)
		std::string file;     // its source file, for line markers
	};

	class MoveInstruction : public Instruction {
	public:
		MoveInstruction(OperandPtr source, OperandPtr destination)
			: source{ source }, destination{ destination } {}
		INSTR_TYPE(Move)
		virtual void print() const override {
			std::cout << "Move ";
			if (source) source->print(); else std::cout << "<null>";
			std::cout << ", ";
			if (destination) destination->print(); else std::cout << "<null>";
			std::cout << '\n';
		}
	public:
		OperandPtr source;
		OperandPtr destination;
		Size srcSize{ Size::None };
		Size destSize{ Size::None };
		bool signExtend{ false };
		bool zeroExtend{ false }; // movzx (a 32-bit source: a 32-bit mov, which clears the top)
	};

	// `lea reg, mem`. The destination must be a register; the source must be a
	// memory operand (TempOperand today; extend if/when other addressing modes
	// appear). Result size is QWord — pointers are 64-bit on x86_64.
	class LeaInstruction : public Instruction {
	public:
		LeaInstruction(OperandPtr source, OperandPtr destination)
			: source{ source }, destination{ destination } {}
		INSTR_TYPE(Lea)
		virtual void print() const override {
			std::cout << "Lea ";
			if (source) source->print(); else std::cout << "<null>";
			std::cout << ", ";
			if (destination) destination->print(); else std::cout << "<null>";
			std::cout << '\n';
		}
	public:
		OperandPtr source;
		OperandPtr destination;
	};

	class LeaLabelInstruction : public Instruction {
	public:
		LeaLabelInstruction(std::string label, OperandPtr destination)
			: label{ label }, destination{ destination } {}
		INSTR_TYPE(LeaLabel)
		virtual void print() const override {
			std::cout << "Lea label " << label << ", ";
			if (destination) destination->print(); else std::cout << "<null>";
			std::cout << '\n';
		}
	public:
		std::string label;
		OperandPtr destination;
	};

	class Label : public Instruction {
	public:
		Label(const std::string& name) : name{ name } {}
		INSTR_TYPE(Label)
			virtual void print() const override {
			std::cout << "label " << name << ":\n";
		}
	public:
		std::string name;
	};

	class NegateInstruction : public Instruction {
	public:
		NegateInstruction(OperandPtr source) : source{ source } {}
		INSTR_TYPE(Negate)
			virtual void print() const override {
			std::cout << "Negate ";
			source->print();
		}
	public:
		OperandPtr source;
	};

	class BitwiseNotInstruction : public Instruction {
	public:
		BitwiseNotInstruction(OperandPtr source) : source{ source } {}
		INSTR_TYPE(BitwiseNot)
			virtual void print() const override {
			std::cout << "BW-Not ";
			source->print();
		}
	public:
		OperandPtr source;
	};

	class AddInstruction : public Instruction {
	public:
		AddInstruction(OperandPtr destination, OperandPtr other) : destination{ destination }, other{ other } {}
		INSTR_TYPE(Add)
			virtual void print() const override {
			std::cout << "add ";
			other->print();
			std::cout << " to ";
			destination->print();
		}
	public:
		OperandPtr destination;
		OperandPtr other;
	};

	class SubtractInstruction : public Instruction {
	public:
		SubtractInstruction(OperandPtr destination, OperandPtr other) : destination{ destination }, other{ other } {}
		INSTR_TYPE(Subtract)
			virtual void print() const override {
			std::cout << "sub ";
			other->print();
			std::cout << " from ";
			destination->print();
		}
	public:
		OperandPtr destination;
		OperandPtr other;
	};

	class MultiplyInstruction : public Instruction {
	public:
		MultiplyInstruction(OperandPtr destination, OperandPtr other) : destination{ destination }, other{ other } {}
		INSTR_TYPE(Multiply)
			virtual void print() const override {
			std::cout << "mul ";
			other->print();
			std::cout << " with ";
			destination->print();
		}
	public:
		OperandPtr destination;
		OperandPtr other;
	};

	class DivInstruction : public Instruction {
	public:
		DivInstruction(OperandPtr destination) : destination{ destination } {}
		INSTR_TYPE(Divide)
			virtual void print() const override {
			std::cout << "idiv ";
			destination->print();
		}
	public:
		OperandPtr destination;
	};

	// `<mnemonic> op1, op2, ...` for instructions with no special handling,
	// built only in forms x86 accepts (the legalization passes skip it).
	class TextInstruction : public Instruction {
	public:
		TextInstruction(const std::string& mnemonic, std::vector<OperandPtr> operands)
			: mnemonic{ mnemonic }, operands{ std::move(operands) } {}
		INSTR_TYPE(Text)
			virtual void print() const override {
			std::cout << mnemonic;
			for (auto& operand : operands) { std::cout << ' '; operand->print(); }
		}
	public:
		std::string mnemonic;
		std::vector<OperandPtr> operands;
	};

	// `and|or|xor destination, other`
	class BitwiseInstruction : public Instruction {
	public:
		BitwiseInstruction(const std::string& mnemonic, OperandPtr destination, OperandPtr other)
			: mnemonic{ mnemonic }, destination{ destination }, other{ other } {}
		INSTR_TYPE(Bitwise)
			virtual void print() const override {
			std::cout << mnemonic << ' ';
			other->print();
			std::cout << " into ";
			destination->print();
		}
	public:
		std::string mnemonic;
		OperandPtr destination;
		OperandPtr other;
	};

	// `shl|sar destination, count`: count is an immediate or cl.
	class ShiftInstruction : public Instruction {
	public:
		ShiftInstruction(const std::string& mnemonic, OperandPtr destination, OperandPtr count)
			: mnemonic{ mnemonic }, destination{ destination }, count{ count } {}
		INSTR_TYPE(Shift)
			virtual void print() const override {
			std::cout << mnemonic << ' ';
			destination->print();
			std::cout << " by ";
			count->print();
		}
	public:
		std::string mnemonic;
		OperandPtr destination;
		OperandPtr count;
	};

	class CompareInstruction : public Instruction {
	public:
		CompareInstruction(OperandPtr left, OperandPtr right) : left{ left }, right{ right } {}
		INSTR_TYPE(Compare)
			virtual void print() const override {
			std::cout << "cmp ";
			left->print();
			std::cout << " with ";
			right->print();
		}
	public:
		OperandPtr left;
		OperandPtr right;
	};

	class SetInstruction : public Instruction {
	public:
		SetInstruction(OperandPtr destination, ComparisonType type) : destination{ destination }, type{ type } {}
		INSTR_TYPE(Set)
			virtual void print() const override {
			std::cout << "set ";
			destination->print();
		}
	public:
		OperandPtr destination;
		ComparisonType type;
	};

	class JumpInstruction : public Instruction {
	public:
		JumpInstruction(const std::string& label, ComparisonType type) : label{ label }, type{ type } {}
		INSTR_TYPE(Jump)
			virtual void print() const override {
			std::cout << "jump " << label;
		}
	public:
		std::string label;
		ComparisonType type;
	};

	class CallInstruction : public Instruction {
	public:
		CallInstruction(const std::string& func) : func{ func } {}
		INSTR_TYPE(Call)
			virtual void print() const override {
			std::cout << "call " << func;
		}
	public:
		std::string func;
	};

	class PushInstruction : public Instruction {
	public:
		PushInstruction(OperandPtr src) : src{ src } {}
		INSTR_TYPE(Push)
			virtual void print() const override {
			std::cout << "push ";
			src->print();
		}
	public:
		OperandPtr src;
	};

	class ReturnInstruction : public Instruction {
	public:
		ReturnInstruction() = default;
		INSTR_TYPE(Return)
		virtual void print() const override {
			std::cout << "Ret\n";
		}
	};

	// Sign-extends the dividend before idiv: `cdq` (eax -> edx:eax) for 32-bit
	// division, `cqo` (rax -> rdx:rax) for 64-bit division.
	class CdqInstruction : public Instruction {
	public:
		CdqInstruction(Size size = Size::DWord) : size{ size } {}
		INSTR_TYPE(Cdq)
		virtual void print() const override {
			std::cout << (size == Size::QWord ? "cqo\n" : "cdq\n");
		}
	public:
		Size size;
	};
}