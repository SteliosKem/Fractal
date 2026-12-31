// IntelCodeEmission.h
// Contains the IntelCodeEmmision class definition, with which intel assembly is generated from an InstructionList
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once

#include "CodeEmitter.h"
#include "Utilities.h"

namespace Fractal {

	// The assembly symbol for a function or global: escaped for NASM (generic
	// instances like `List<i64>.push`), with `_` in front on macOS.
	std::string assemblySymbol(const std::string& name, Platform platform);
	// Whether NASM has its own meaning for `name`.
	bool isNasmWord(const std::string& name);

	class IntelCodeEmission : public CodeEmitter {
	public:
		IntelCodeEmission() = default;

		const std::string& emit(const InstructionList* instructions, const CodeGenObjects& codeGenObjects, Platform platform) override;
		const std::string& output() const override;
		// Debug info (`Fractal -g`): after each line marker, a NASM `%line`
		// directive naming the absolute source file, so `nasm -g` writes a
		// DWARF line table. Markers name files relative to `root`, and files
		// outside it (the standard library's, in `libraries`) by name.
		void setDebugLines(const std::filesystem::path& root,
		                   std::vector<std::filesystem::path> libraries = {}) {
			m_debugRoot = root;
			m_debugLibraries = std::move(libraries);
			m_debugLines = true;
		}
		// The file on disk a line marker's name means (see setDebugLines).
		std::filesystem::path debugPath(const std::string& file) const;
		// Windows with debug info: the DWARF, as GNU assembler source to
		// assemble and link with the program (`gcc x.o x.debug.s`); empty
		// otherwise. See writeGasDwarf.
		const std::string& debugAssembly() const;
	private:
		// -- FROM INSTRUCTION LIST --
		void emitInstruction(const Instruction* instruction);
		void emitFunctionDefinition(const Instruction* instruction);
		void emitFunctionPrologue(uint64_t stackAlloc);
		void emitFunctionEpilogue();
		void emitMove(const Instruction* instruction);
		void emitLea(const Instruction* instruction);
		void emitLeaLabel(const Instruction* instruction);
		void emitNegation(const Instruction* instruction);
		void emitBitwiseNot(const Instruction* instruction);
		void emitAdd(const Instruction* instruction);
		void emitSub(const Instruction* instruction);
		void emitMul(const Instruction* instruction);
		void emitCdq(const Instruction* instruction);
		void emitCmp(const Instruction* instruction);
		void emitSet(const Instruction* instruction);
		void emitIdiv(const Instruction* instruction);
		void emitJmp(const Instruction* instruction);
		void emitLabel(const Instruction* instruction);
		void emitCall(const Instruction* instruction);
		void emitPush(const Instruction* instruction);
		void emitReturn();

		std::string getOperandStr(OperandPtr operand, Size externalSize = Size::None);
		std::string getTemp(OperandPtr operand, Size externalSize);
		std::string getIndirect(OperandPtr operand, Size externalSize);

		// -- UTILITY --

		// Apply platform-specific symbol mangling. The only public-facing
		// convention difference between PE/ELF and Mach-O is the leading
		// underscore on every C symbol on Mac.
		std::string mangle(const std::string& name) const;
		int m_stackProbes{ 0 }; // labels made for large frames (Windows)

		void write(const std::string& text);
		void writeLine(const std::string& line);
		std::string getComparisonType(ComparisonType type);

		// Write Indented Line
		void writeILine(const std::string& line);
		void label(const std::string& name);
		std::string getSize(Size size);
		std::string getRegister(OperandPtr operand, Size externalSize);
	private:
		const InstructionList* m_instructions;
		Platform m_platform;
		const std::vector<std::string>* m_externals;
		const std::unordered_map<std::string, std::string>* m_stringMap;
		std::string m_output;
		bool m_debugLines{ false };
		std::filesystem::path m_debugRoot{};
		std::vector<std::filesystem::path> m_debugLibraries{};
		void writeSourceLine(uint32_t line, const std::string& file);

		// DWARF line information written by the compiler itself (macOS). NASM's
		// own (`-g -F dwarf`, Mach-O) records every file in the .asm's folder
		// and, past a few hundred lines, leaves the line table unterminated,
		// which LLDB rejects; so the line table, a compile unit and its
		// abbreviations are emitted as `__DWARF` sections. Each row's address
		// is its offset in .text (`equ $ - $$`), which is its address in the
		// object file (.text comes first, at 0): LLDB reads a .o's DWARF
		// addresses as they are, without relocations. An `equ` is an absolute
		// symbol, so it doesn't become a frame name or split local labels.
		struct DebugRow {
			std::string offset;  // the `equ` name
			std::string file;    // absolute
			uint32_t line;
		};
		struct DebugFunction {
			std::string symbol;
			std::string end;     // `equ` of the function's size
			std::vector<DebugRow> rows;
		};
		std::vector<DebugFunction> m_debugFunctions;
		uint64_t m_debugLabel{ 0 };

		// The function being written.
		bool m_frameless{ false };
		uint64_t m_stackAlloc{ 0 };
		bool ownDwarf() const;
		std::string debugAddressLabel();
		void writeUnwindInfo();
		// Windows: the DWARF as GNU assembler source (see debugAssembly).
		std::string m_debugAssembly;
		template <typename FileIndex>
		void writeGasDwarf(const std::vector<const DebugFunction*>& functions,
		                   const std::vector<std::string>& dirs, const std::vector<std::string>& files,
		                   const std::vector<size_t>& fileDirs, FileIndex& fileIndex);
		void writeDwarf();
	};
}