// IntelCodeEmission.cpp
// Contains the IntelCodeEmmision method implementations
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include <set>
#include <cctype>
#include <map>
#include "IntelCodeEmission.h"

namespace Fractal {
    std::string getSizeMemory(Size size);

    // Renders a byte string as a NASM `db` operand list: printable ASCII goes
    // into quoted chunks, everything else (newlines, quotes, NULs, high bytes)
    // becomes a comma-separated decimal byte. Example:
    //     "Hello\nWorld!\0"  ->  "Hello", 10, "World!", 0
    // NASM tolerates back-to-back chunks separated by commas, and any byte not
    // legal inside quotes (a quote itself, control chars, the null terminator)
    // must be numeric. Always emits at least one byte so callers don't have
    // to special-case the empty string.
    static std::string nasmDbLiteral(const std::string& bytes) {
        std::string out;
        bool inQuotes = false;
        auto closeQuotes = [&]() {
            if (inQuotes) { out += '"'; inQuotes = false; }
        };
        auto separator = [&]() {
            if (!out.empty()) out += ", ";
        };
        for (unsigned char c : bytes) {
            bool printable = c >= 0x20 && c <= 0x7e && c != '"';
            if (printable) {
                if (!inQuotes) {
                    separator();
                    out += '"';
                    inQuotes = true;
                }
                out += static_cast<char>(c);
            } else {
                closeQuotes();
                separator();
                out += std::to_string(static_cast<unsigned>(c));
            }
        }
        closeQuotes();
        return out.empty() ? "0" : out;
    }

    // Single source of truth for platform-specific name mangling. Mach-O (Mac)
    // expects leading underscores on every C symbol; PE/ELF (Win/Linux) does not.
    std::string IntelCodeEmission::mangle(const std::string& name) const {
        std::string symbol = assemblySymbol(name, m_platform);
        // `$abs` is how NASM writes a symbol named like one of its own words.
        return isNasmWord(symbol) ? "$" + symbol : symbol;
    }

    // Whether NASM reads `name` as a register or keyword instead of a symbol
    // (in any case). Instruction names are fine: it tells those apart.
    bool isNasmWord(const std::string& name) {
        std::string word = name;
        for (char& c : word) c = (char)std::tolower((unsigned char)c);
        static const std::set<std::string> WORDS = {
            "al", "ah", "ax", "eax", "rax", "bl", "bh", "bx", "ebx", "rbx", "cl", "ch", "cx", "ecx", "rcx",
            "dl", "dh", "dx", "edx", "rdx", "si", "sil", "esi", "rsi", "di", "dil", "edi", "rdi",
            "bp", "bpl", "ebp", "rbp", "sp", "spl", "esp", "rsp", "cs", "ds", "es", "fs", "gs", "ss",
            "segr6", "segr7", "abs", "rel", "far", "near", "short", "strict", "byte", "word", "dword",
            "qword", "tword", "oword", "yword", "zword", "to", "nosplit", "seg", "wrt", "times", "default",
            "section", "segment", "global", "extern", "common", "static", "bits", "use16", "use32", "use64",
            "absolute", "struc", "endstruc", "istruc", "iend", "at", "align", "alignb", "incbin", "cpu",
            "float", "rep", "repe", "repne", "repz", "repnz", "lock", "xacquire", "xrelease", "bnd", "nobnd",
            "a16", "a32", "a64", "o16", "o32", "o64", "osp", "asp", "wait", "required", "import", "export", "group",
            "library", "module", "safeseh", "uppercase", "__utf16__", "__utf32__"};
        if (WORDS.count(word)) return true;
        // Numbered registers: r8d, xmm0, st1, k3...
        size_t digits = 0;
        while (digits < word.size() && !std::isdigit((unsigned char)word[digits])) digits++;
        size_t end = digits;
        while (end < word.size() && std::isdigit((unsigned char)word[end])) end++;
        if (digits == 0 || end == digits) return false;
        const std::string family = word.substr(0, digits), suffix = word.substr(end);
        if (family == "r") return suffix.empty() || suffix == "b" || suffix == "w" || suffix == "d" || suffix == "l";
        static const std::set<std::string> FAMILIES = {"mm", "xmm", "ymm", "zmm", "tmm", "st", "k", "bnd", "cr", "dr", "tr"};
        return suffix.empty() && FAMILIES.count(family) > 0;
    }

    std::string assemblySymbol(const std::string& name, Platform platform) {
        // Generic instances have names like `List<(i64)>.push`: characters
        // NASM symbols can't hold become `$` and their hex code (source names
        // never contain `$`, so this can't clash).
        std::string symbol;
        for (unsigned char c : name) {
            if (std::isalnum(c) || c == '_' || c == '.') {
                symbol += (char)c;
            } else {
                static const char* hex = "0123456789abcdef";
                symbol += '$';
                symbol += hex[c >> 4];
                symbol += hex[c & 15];
            }
        }
        return platform == Platform::Mac ? "_" + symbol : symbol;
    }

    const std::string& IntelCodeEmission::emit(const InstructionList* instructions,
                                               const CodeGenObjects& codeGenObjects,
                                               Platform platform) {
        m_platform = platform;
        m_instructions = instructions;
        m_externals = codeGenObjects.externals;
        m_stringMap = codeGenObjects.strings;
        m_output.clear();
        m_debugFunctions.clear();
        m_debugLabel = 0;
        m_debugAssembly.clear();

        if (!m_externals->empty()) {
            std::string writeExt = "extern ";
            for (size_t i = 0; i < m_externals->size(); i++)
                writeExt += (i ? ", " : "") + mangle((*m_externals)[i]);

            writeLine(writeExt);
        }

        writeLine("section .text");

        for (const auto& instruction : *instructions)
            emitInstruction(instruction.get());

        writeLine("section .data");

        // m_stringMap is keyed by the string's literal contents; the value
        // is the unique label the codegen assigned. Each entry becomes:
        //     <label>: db <nasm-escaped bytes>, 0
        // The trailing NUL is appended so C-style consumers (printf, etc.)
        // can treat the address as a normal null-terminated string.
        for (const auto& [content, label] : *m_stringMap) {
            std::string payload = content;
            payload.push_back('\0');
            writeLine(label + ": db " + nasmDbLiteral(payload));
        }

        // Global variables, with the constant value the analyzer folded.
        if (codeGenObjects.globals) {
            for (const auto& global : *codeGenObjects.globals) {
                writeLine("align 8");
                if (!global.function.empty()) { // a function value's record
                    writeLine(mangle(global.name) + ": dq " + mangle(global.function));
                    continue;
                }
                if (global.values.empty()) {
                    // Zero-initialized array.
                    writeLine(mangle(global.name) + ": times " + std::to_string(global.zeroBytes)
                              + " db 0");
                    continue;
                }
                const std::string directive = global.elementSize == Size::QWord ? "dq "
                                            : global.elementSize == Size::DWord ? "dd "
                                            : global.elementSize == Size::Word ? "dw " : "db ";
                if (global.addresses.empty()) {
                    std::string line = mangle(global.name) + ": " + directive;
                    for (size_t i = 0; i < global.values.size(); i++)
                        line += (i ? ", " : "") + std::to_string(global.values[i]);
                    writeLine(line);
                    continue;
                }
                // Symbol addresses (vtables, vtable pointers) in among the
                // values: `dq symbol` there, the values in runs around them.
                writeLine(mangle(global.name) + ":");
                std::map<int64_t, std::string> addresses(global.addresses.begin(), global.addresses.end());
                const int64_t unit = (int64_t)global.elementSize;
                std::string run;
                auto flush = [&]() {
                    if (!run.empty()) writeILine(directive + run);
                    run.clear();
                };
                for (size_t i = 0; i < global.values.size();) {
                    auto address = addresses.find((int64_t)i * unit);
                    if (address != addresses.end()) {
                        flush();
                        writeILine("dq " + mangle(address->second));
                        i += (size_t)(8 / unit);
                        continue;
                    }
                    run += (run.empty() ? "" : ", ") + std::to_string(global.values[i]);
                    i++;
                }
                flush();
            }
        }

        if (ownDwarf()) writeDwarf();
        if (m_debugLines && m_platform == Platform::Win) writeUnwindInfo();
        return m_output;
    }

    // Windows x64 debuggers unwind through .pdata / .xdata; a function
    // without an entry counts as a leaf (its return address at [rsp]), which
    // stopped inside any of ours gives a garbage call stack. Every function
    // starts `push rbp` (1 byte) / `mov rbp, rsp` (3 bytes), so each gets the
    // same two unwind codes, with rbp as the frame register.
    void IntelCodeEmission::writeUnwindInfo() {
        if (m_debugFunctions.empty()) return;
        writeLine("section .pdata rdata align=4");
        for (size_t i = 0; i < m_debugFunctions.size(); i++) {
            const auto& f = m_debugFunctions[i];
            if (f.end.empty()) continue;
            writeLine("    dd " + f.symbol + " wrt ..imagebase");
            writeLine("    dd " + f.end + " wrt ..imagebase");
            writeLine("    dd ..@fractal_unwind wrt ..imagebase");
        }
        writeLine("section .xdata rdata align=8");
        writeLine("..@fractal_unwind:");
        writeLine("    db 1, 4, 2, 0x05        ; version 1, prolog 4 bytes, 2 codes, frame register rbp");
        writeLine("    db 4, 0x03              ; at 4: UWOP_SET_FPREG (rbp = rsp)");
        writeLine("    db 1, 0x50              ; at 1: UWOP_PUSH_NONVOL rbp");
    }

    const std::string& IntelCodeEmission::output() const {
        return m_output;
    }

    std::string IntelCodeEmission::getSize(Size size) {
        switch (size) {
        case Size::Byte:
            return "BYTE";
        case Size::Word:
            return "WORD";
        case Size::DWord:
            return "DWORD";
        case Size::QWord:
            return "QWORD";
        default:
            return "";
        }
    }

    void IntelCodeEmission::emitInstruction(const Instruction* instruction) {
        switch (instruction->getType()) {
        case InstructionType::FunctionDefinition:
            emitFunctionDefinition(instruction);
            return;
        case InstructionType::Move:
            emitMove(instruction);
            return;
        case InstructionType::Lea:
            emitLea(instruction);
            return;
        case InstructionType::LeaLabel:
            emitLeaLabel(instruction);
            return;
        case InstructionType::Negate:
            emitNegation(instruction);
            return;
        case InstructionType::BitwiseNot:
            emitBitwiseNot(instruction);
            return;
        case InstructionType::Add:
            emitAdd(instruction);
            return;
        case InstructionType::Subtract:
            emitSub(instruction);
            return;
        case InstructionType::Multiply:
            emitMul(instruction);
            return;
        case InstructionType::Cdq:
            emitCdq(instruction);
            return;
        case InstructionType::Bitwise: {
            auto* bitwise = static_cast<const BitwiseInstruction*>(instruction);
            writeILine(bitwise->mnemonic + " " + getOperandStr(bitwise->destination) + ", "
                       + getOperandStr(bitwise->other));
            return;
        }
        case InstructionType::Text: {
            auto* text = static_cast<const TextInstruction*>(instruction);
            std::string line = text->mnemonic;
            for (size_t i = 0; i < text->operands.size(); i++)
                line += (i ? ", " : " ") + getOperandStr(text->operands[i]);
            writeILine(line);
            return;
        }
        case InstructionType::Shift: {
            auto* shift = static_cast<const ShiftInstruction*>(instruction);
            writeILine(shift->mnemonic + " " + getOperandStr(shift->destination) + ", "
                       + getOperandStr(shift->count));
            return;
        }
        case InstructionType::Divide:
            emitIdiv(instruction);
            return;
        case InstructionType::Compare:
            emitCmp(instruction);
            return;
        case InstructionType::Set:
            emitSet(instruction);
            return;
        case InstructionType::Jump:
            emitJmp(instruction);
            return;
        case InstructionType::Label:
            emitLabel(instruction);
            return;
        case InstructionType::Call:
            emitCall(instruction);
            return;
        case InstructionType::Return:
            emitFunctionEpilogue();
            emitReturn();
            return;
        case InstructionType::Push:
            emitPush(instruction);
            return;
        case InstructionType::SourceLine: {
            const auto* marker = static_cast<const SourceLineInstruction*>(instruction);
            writeSourceLine(marker->line, marker->file);
            return;
        }
        default:
            return;
        }
    }

    void IntelCodeEmission::emitFunctionDefinition(const Instruction* instruction) {
        auto* functionDefinition = static_cast<const FunctionDefInstruction*>(instruction);

        const std::string sym = mangle(functionDefinition->name);
        writeLine("global " + sym);
        label(sym);
        if (ownDwarf()) m_debugFunctions.push_back({sym, "", {}});
        if (functionDefinition->line)
            writeSourceLine(functionDefinition->line, functionDefinition->file);

        m_frameless = functionDefinition->frameless;
        m_stackAlloc = functionDefinition->stackAlloc;
        emitFunctionPrologue(functionDefinition->stackAlloc);

        for (const auto& instruction : functionDefinition->instructions)
            emitInstruction(instruction.get());
        if (ownDwarf()) {
            // The function's size, where its last line-table row ends.
            m_debugFunctions.back().end = debugAddressLabel();
        }
    }

    // `; line N file`, and with debug info `%line N+0 /abs/file` (every
    // following assembly line counts as source line N).
    void IntelCodeEmission::writeSourceLine(uint32_t line, const std::string& file) {
        writeILine(sourceLineMarker(line, file));
        if (!m_debugLines || file.empty()) return;
        std::filesystem::path path = debugPath(file);
        if (ownDwarf()) {
            if (m_debugFunctions.empty()) return;
            std::string offset = debugAddressLabel();
            m_debugFunctions.back().rows.push_back({offset, path.lexically_normal().string(), line});
            return;
        }
        writeLine("%line " + std::to_string(line) + "+0 " + path.lexically_normal().string());
    }

    // A name relative to the source folder, or (not there) a library file's
    // name: `std.frc` is the standard library's, not one beside the program.
    // A wrong path would break `nasm -F cv8`, which hashes each file it names.
    std::filesystem::path IntelCodeEmission::debugPath(const std::string& file) const {
        std::filesystem::path path = m_debugRoot.empty() ? std::filesystem::path(file) : m_debugRoot / file;
        std::error_code ec;
        if (std::filesystem::exists(path, ec)) return path;
        for (const auto& library : m_debugLibraries)
            if (library.filename() == std::filesystem::path(file))
                return std::filesystem::absolute(library, ec);
        return path;
    }

    bool IntelCodeEmission::ownDwarf() const {
        return m_debugLines && (m_platform == Platform::Mac || m_platform == Platform::Win);
    }

    // A line-table address here. macOS: an `equ` of the offset in .text (see
    // DebugRow). Windows: a real label, exported so the DWARF in <stem>.debug.s
    // can name it (the linker relocates it); a `..@` label doesn't start a new
    // scope for local (`.x`) labels, as a plain one would.
    std::string IntelCodeEmission::debugAddressLabel() {
        std::string n = std::to_string(++m_debugLabel);
        if (m_platform == Platform::Win) {
            std::string name = "..@fractal_line_" + n;
            writeLine("global " + name);
            writeLine(name + ":");
            return name;
        }
        std::string name = "__fractal_line_" + n;
        writeLine(name + " equ $ - $$");
        return name;
    }

    const std::string& IntelCodeEmission::debugAssembly() const {
        return m_debugAssembly;
    }

    namespace {
        std::string uleb(uint64_t value) {
            std::string out;
            do {
                uint8_t byte = value & 0x7f;
                value >>= 7;
                if (value) byte |= 0x80;
                out += (out.empty() ? "" : ", ") + std::to_string(byte);
            } while (value);
            return out;
        }
        std::string sleb(int64_t value) {
            std::string out;
            bool more = true;
            while (more) {
                uint8_t byte = value & 0x7f;
                value >>= 7; // arithmetic shift
                more = !((value == 0 && !(byte & 0x40)) || (value == -1 && (byte & 0x40)));
                if (more) byte |= 0x80;
                out += (out.empty() ? "" : ", ") + std::to_string(byte);
            }
            return out;
        }
    }

    namespace {
        // A GNU assembler string literal: `\` and `"` escaped, bytes outside
        // printable ASCII in octal.
        std::string gasString(const std::string& s) {
            std::string out = "\"";
            for (unsigned char c : s) {
                if (c == '\\' || c == '"') {
                    out += '\\';
                    out += (char)c;
                } else if (c >= 32 && c < 127) {
                    out += (char)c;
                } else {
                    char octal[5];
                    std::snprintf(octal, sizeof octal, "\\%03o", c);
                    out += octal;
                }
            }
            return out + "\"";
        }
    }

    // Windows: the compile unit, a subprogram per function and the line table
    // (DWARF 4), as GNU assembler source. NASM's win64 output carries only
    // CodeView, which GNU ld and gdb don't read, and has no section-relative
    // relocation, which the references between DWARF sections need: the C
    // runtime's own DWARF can be linked in front of ours. GNU as (which gcc
    // runs on a .s) has `.secrel32`. Addresses are the program's exported
    // `..@fractal_line_N` labels, relocated by the linker; each row sets its
    // own address, so no distance between labels is needed here.
    template <typename FileIndex>
    void IntelCodeEmission::writeGasDwarf(const std::vector<const DebugFunction*>& functions,
                                          const std::vector<std::string>& dirs,
                                          const std::vector<std::string>& files,
                                          const std::vector<size_t>& fileDirs, FileIndex& fileIndex) {
        std::string& out = m_debugAssembly;
        auto line = [&](const std::string& text) { out += text + "\n"; };
        const DebugFunction& first = *functions.front();
        const DebugFunction& last = *functions.back();
        std::filesystem::path main(files.front());

        line("    .section .debug_abbrev,\"dr\"");
        line(".Lfractal_abbrev:");
        line("    .uleb128 1, 0x11              # 1: DW_TAG_compile_unit");
        line("    .byte 1                       # with children");
        line("    .uleb128 0x25, 0x08           # DW_AT_producer, string");
        line("    .uleb128 0x13, 0x05           # DW_AT_language, data2");
        line("    .uleb128 0x03, 0x08           # DW_AT_name, string");
        line("    .uleb128 0x1b, 0x08           # DW_AT_comp_dir, string");
        line("    .uleb128 0x10, 0x17           # DW_AT_stmt_list, sec_offset");
        line("    .uleb128 0x11, 0x01           # DW_AT_low_pc, addr");
        line("    .uleb128 0x12, 0x01           # DW_AT_high_pc, addr");
        line("    .byte 0, 0");
        line("    .uleb128 2, 0x2e              # 2: DW_TAG_subprogram");
        line("    .byte 0                       # no children");
        line("    .uleb128 0x03, 0x08           # DW_AT_name, string");
        line("    .uleb128 0x11, 0x01           # DW_AT_low_pc, addr");
        line("    .uleb128 0x12, 0x01           # DW_AT_high_pc, addr");
        line("    .uleb128 0x3f, 0x19           # DW_AT_external, flag_present");
        line("    .byte 0, 0");
        line("    .byte 0");

        line("    .section .debug_info,\"dr\"");
        line("    .long .Lfractal_info_end - .Lfractal_info_start");
        line(".Lfractal_info_start:");
        line("    .short 4                      # DWARF 4");
        line("    .secrel32 .Lfractal_abbrev");
        line("    .byte 8                       # address size");
        line("    .uleb128 1");
        line("    .asciz \"Fractal\"");
        // C, not assembly: gdb skips a function's prologue on stepping into
        // it only outside assembly, and would show the parameters before
        // they are stored. (lldb, on macOS, skips it either way.)
        line("    .short 0x000c                 # DW_LANG_C99");
        line("    .asciz " + gasString(main.filename().string()));
        line("    .asciz " + gasString(main.parent_path().string()));
        line("    .secrel32 .Lfractal_line");
        line("    .quad " + gasString(first.rows.front().offset));
        line("    .quad " + gasString(last.end));
        // A subprogram per function, named after its symbol as LLDB names
        // frames, so the debugger finds it in the debug map either way.
        for (const auto* f : functions) {
            line("    .uleb128 2");
            line("    .asciz " + gasString(f->symbol));
            line("    .quad " + gasString(f->rows.front().offset));
            line("    .quad " + gasString(f->end));
        }
        line("    .byte 0");
        line(".Lfractal_info_end:");

        line("    .section .debug_line,\"dr\"");
        line(".Lfractal_line:");
        line("    .long .Lfractal_line_end - .Lfractal_line_version");
        line(".Lfractal_line_version:");
        line("    .short 4");
        line("    .long .Lfractal_line_program - .Lfractal_line_header");
        line(".Lfractal_line_header:");
        line("    .byte 1, 1, 1                 # min_inst_length, max_ops, default_is_stmt");
        line("    .byte 0xfb, 14, 13            # line_base -5, line_range, opcode_base");
        line("    .byte 0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1");
        for (const auto& dir : dirs) line("    .asciz " + gasString(dir));
        line("    .byte 0");
        for (size_t i = 0; i < files.size(); i++) {
            line("    .asciz " + gasString(std::filesystem::path(files[i]).filename().string()));
            line("    .uleb128 " + std::to_string(fileDirs[i]) + ", 0, 0");
        }
        line("    .byte 0");
        line(".Lfractal_line_program:");
        for (const auto* f : functions) {
            size_t file = 1;
            int64_t current = 1;
            for (const auto& row : f->rows) {
                line("    .byte 0, 9, 2                 # DW_LNE_set_address");
                line("    .quad " + gasString(row.offset));
                size_t index = fileIndex(row.file);
                if (index != file) {
                    line("    .byte 4                       # DW_LNS_set_file");
                    line("    .uleb128 " + std::to_string(index));
                    file = index;
                }
                if ((int64_t)row.line != current) {
                    line("    .byte 3                       # DW_LNS_advance_line");
                    line("    .sleb128 " + std::to_string((int64_t)row.line - current));
                    current = row.line;
                }
                // The body's first row: where a debugger stops on entering
                // the function, after the prologue has set up rbp and stored
                // the parameters (gdb only skips a prologue marked so).
                if (&row == f->rows.data() + 1)
                    line("    .byte 10                      # DW_LNS_set_prologue_end");
                line("    .byte 1                       # DW_LNS_copy");
            }
            line("    .byte 0, 9, 2");
            line("    .quad " + gasString(f->end));
            line("    .byte 0, 1, 1                 # DW_LNE_end_sequence");
        }
        line(".Lfractal_line_end:");
    }

    // The compile unit, its abbreviation and the line table (DWARF 4). One
    // line-table sequence per function, from its first row to its end.
    void IntelCodeEmission::writeDwarf() {
        std::vector<const DebugFunction*> functions;
        for (const auto& f : m_debugFunctions)
            if (!f.rows.empty()) functions.push_back(&f);
        if (functions.empty()) return;

        // Directories and files (1-based indexes).
        std::vector<std::string> dirs, files;
        std::vector<size_t> fileDirs;
        auto fileIndex = [&](const std::string& path) -> size_t {
            for (size_t i = 0; i < files.size(); i++)
                if (files[i] == path) return i + 1;
            std::filesystem::path p(path);
            std::string dir = p.parent_path().string();
            size_t d = std::find(dirs.begin(), dirs.end(), dir) - dirs.begin();
            if (d == dirs.size()) dirs.push_back(dir);
            files.push_back(path);
            fileDirs.push_back(d + 1);
            return files.size();
        };
        for (const auto* f : functions)
            for (const auto& row : f->rows) fileIndex(row.file);
        auto string = [&](const std::string& s) { return nasmDbLiteral(s + std::string(1, '\0')); };
        if (m_platform == Platform::Win) {
            writeGasDwarf(functions, dirs, files, fileDirs, fileIndex);
            return;
        }

        writeLine("section __DWARF,__debug_abbrev debug");
        writeLine("    db 1, 0x11, 0           ; 1: DW_TAG_compile_unit, no children");
        writeLine("    db 0x25, 0x08           ; DW_AT_producer, string");
        writeLine("    db 0x13, 0x05           ; DW_AT_language, data2");
        writeLine("    db 0x03, 0x08           ; DW_AT_name, string");
        writeLine("    db 0x1b, 0x08           ; DW_AT_comp_dir, string");
        writeLine("    db 0x10, 0x17           ; DW_AT_stmt_list, sec_offset");
        writeLine("    db 0x11, 0x01           ; DW_AT_low_pc, addr");
        writeLine("    db 0x12, 0x01           ; DW_AT_high_pc, addr");
        writeLine("    db 0, 0, 0");

        const DebugFunction& first = *functions.front();
        const DebugFunction& last = *functions.back();
        std::filesystem::path main(files.front());
        writeLine("section __DWARF,__debug_info debug");
        writeLine("    dd __fractal_info_end - __fractal_info_start");
        writeLine("__fractal_info_start:");
        writeLine("    dw 4                    ; DWARF 4");
        writeLine("    dd 0                    ; abbreviations at 0");
        writeLine("    db 8                    ; address size");
        writeLine("    db 1                    ; DW_TAG_compile_unit");
        writeLine("    db " + string("Fractal"));
        writeLine("    dw 0x8001               ; DW_LANG_Mips_Assembler");
        writeLine("    db " + string(main.filename().string()));
        writeLine("    db " + string(main.parent_path().string()));
        writeLine("    dd 0                    ; the line table at 0");
        writeLine("    dq " + first.rows.front().offset);
        writeLine("    dq " + last.end);
        writeLine("__fractal_info_end:");

        writeLine("section __DWARF,__debug_line debug");
        writeLine("    dd __fractal_line_end - __fractal_line_version");
        writeLine("__fractal_line_version:");
        writeLine("    dw 4");
        writeLine("    dd __fractal_line_program - __fractal_line_header");
        writeLine("__fractal_line_header:");
        writeLine("    db 1, 1, 1              ; min_inst_length, max_ops, default_is_stmt");
        writeLine("    db 0xfb, 14, 13         ; line_base -5, line_range, opcode_base");
        writeLine("    db 0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1");
        for (const auto& dir : dirs) writeLine("    db " + string(dir));
        writeLine("    db 0");
        for (size_t i = 0; i < files.size(); i++)
            writeLine("    db " + string(std::filesystem::path(files[i]).filename().string()) + ", "
                      + uleb(fileDirs[i]) + ", 0, 0");
        writeLine("    db 0");
        writeLine("__fractal_line_program:");
        for (const auto* f : functions) {
            // DW_LNE_set_address
            writeLine("    db 0, 9, 2");
            writeLine("    dq " + f->rows.front().offset);
            size_t file = 1;
            int64_t line = 1;
            const DebugRow* previous = nullptr;
            for (const auto& row : f->rows) {
                size_t index = fileIndex(row.file);
                if (index != file) {
                    writeLine("    db 4, " + uleb(index) + "             ; DW_LNS_set_file");
                    file = index;
                }
                if ((int64_t)row.line != line) {
                    writeLine("    db 3, " + sleb((int64_t)row.line - line) + "          ; DW_LNS_advance_line");
                    line = row.line;
                }
                if (previous) // DW_LNS_fixed_advance_pc
                    writeLine("    db 9\n    dw " + row.offset + " - " + previous->offset);
                if (&row == f->rows.data() + 1) // the body's first row (see writeGasDwarf)
                    writeLine("    db 10                   ; DW_LNS_set_prologue_end");
                writeLine("    db 1                    ; DW_LNS_copy");
                previous = &row;
            }
            writeLine("    db 9\n    dw " + f->end + " - " + previous->offset);
            writeLine("    db 0, 1, 1              ; DW_LNE_end_sequence");
        }
        writeLine("__fractal_line_end:");
    }

    void IntelCodeEmission::emitFunctionPrologue(uint64_t stackAlloc) {
        if (m_frameless) return;
        writeILine("push rbp");
        writeILine("mov rbp, rsp");
        // Windows grows the stack one page at a time, as the page below the
        // last one is touched: a bigger frame touches each page in order
        // first (r10 and r11 hold nothing yet).
        if (m_platform == Platform::Win && stackAlloc >= 4096) {
            const std::string loop = "..@probe" + std::to_string(m_stackProbes++);
            writeILine("mov r10, rsp");
            writeILine("mov r11d, " + std::to_string(stackAlloc / 4096));
            writeLine(loop + ":");
            writeILine("sub r10, 4096");
            writeILine("test dword [r10], r10d");
            writeILine("dec r11d");
            writeILine("jnz " + loop);
        }
        if (stackAlloc)   // leaf functions in registers need no frame space
            writeILine("sub rsp, " + std::to_string(stackAlloc));
    }

    void IntelCodeEmission::emitFunctionEpilogue() {
        if (m_frameless) return;
        if (m_stackAlloc) writeILine("mov rsp, rbp");
        writeILine("pop rbp");
    }

    void IntelCodeEmission::emitMove(const Instruction* instruction) {
        auto* moveInstruction = static_cast<const MoveInstruction*>(instruction);

        // Into or out of an SSE register: movq (8 bytes) / movd (4 bytes).
        auto isXmm = [](const OperandPtr& o) {
            return o && o->getType() == OperandType::Register
                && static_cast<const RegisterOperand*>(o.get())->reg >= Register::XMM0;
        };
        if (isXmm(moveInstruction->destination) || isXmm(moveInstruction->source)) {
            Size size = moveInstruction->destSize;
            // With memory: movsd / movss; with a general register: movq / movd.
            bool memory = !(moveInstruction->destination->getType() == OperandType::Register
                            && moveInstruction->source->getType() == OperandType::Register);
            // Between SSE registers: movaps copies the whole register.
            const char* mnemonic = isXmm(moveInstruction->destination) && isXmm(moveInstruction->source) ? "movaps "
                                 : memory ? (size == Size::QWord ? "movsd " : "movss ")
                                          : (size == Size::QWord ? "movq " : "movd ");
            writeILine(std::string(mnemonic)
                       + getOperandStr(moveInstruction->destination, size) + ", "
                       + getOperandStr(moveInstruction->source, size));
            return;
        }
        if (moveInstruction->zeroExtend && moveInstruction->destSize > moveInstruction->srcSize) {
            // A 32-bit move clears the register's top half; movzx covers 8 and 16 bits.
            if (moveInstruction->srcSize == Size::DWord) {
                writeILine("mov " + getOperandStr(moveInstruction->destination, Size::DWord) + ", "
                           + getOperandStr(moveInstruction->source, Size::DWord));
                return;
            }
            writeILine("movzx " + getOperandStr(moveInstruction->destination, moveInstruction->destSize) + ", "
                       + getOperandStr(moveInstruction->source, moveInstruction->srcSize));
            return;
        }
        // movsx from 32 bits is spelled movsxd.
        const char* mnemonic = !moveInstruction->signExtend ? "mov "
                             : moveInstruction->srcSize == Size::DWord ? "movsxd " : "movsx ";
        writeILine(mnemonic + getOperandStr(moveInstruction->destination, moveInstruction->destSize) + ", " +
                   getOperandStr(moveInstruction->source, moveInstruction->srcSize));
    }

    void IntelCodeEmission::emitLea(const Instruction* instruction) {
        auto* leaInstruction = static_cast<const LeaInstruction*>(instruction);

        // `lea reg, [mem]` — register form is QWord on x86_64 (we're loading
        // a 64-bit pointer). getOperandStr renders the memory operand with
        // its own size prefix; lea ignores it but the assembler tolerates it.
        writeILine("lea " + getOperandStr(leaInstruction->destination, Size::QWord) + ", " +
                   getOperandStr(leaInstruction->source));
    }

    void IntelCodeEmission::emitLeaLabel(const Instruction* instruction) {
        auto* leaLabelInstruction = static_cast<const LeaLabelInstruction*>(instruction);

        writeILine("lea " + getOperandStr(leaLabelInstruction->destination, Size::QWord) + ", " +
                   "[rel " + leaLabelInstruction->label + "]");
    }

    void IntelCodeEmission::emitNegation(const Instruction* instruction) {
        auto* negInstruction = static_cast<const NegateInstruction*>(instruction);

        writeILine("neg " + getOperandStr(negInstruction->source));
    }

    void IntelCodeEmission::emitBitwiseNot(const Instruction* instruction) {
        auto* notInstruction = static_cast<const BitwiseNotInstruction*>(instruction);

        writeILine("not " + getOperandStr(notInstruction->source));
    }

    void IntelCodeEmission::emitAdd(const Instruction* instruction) {
        auto* addInstruction = static_cast<const AddInstruction*>(instruction);

        writeILine("add " + getOperandStr(addInstruction->destination) + ", " +
                   getOperandStr(addInstruction->other));
    }

    void IntelCodeEmission::emitSub(const Instruction* instruction) {
        auto* subInstruction = static_cast<const SubtractInstruction*>(instruction);

        writeILine("sub " + getOperandStr(subInstruction->destination) + ", " +
                   getOperandStr(subInstruction->other));
    }

    void IntelCodeEmission::emitMul(const Instruction* instruction) {
        auto* mulInstruction = static_cast<const MultiplyInstruction*>(instruction);

        writeILine("imul " + getOperandStr(mulInstruction->destination) + ", " +
                   getOperandStr(mulInstruction->other));
    }

    void IntelCodeEmission::emitCdq(const Instruction* instruction) {
        auto* cdq = static_cast<const CdqInstruction*>(instruction);
        writeILine(cdq->size == Size::QWord ? "cqo" : "cdq");
    }

    void IntelCodeEmission::emitIdiv(const Instruction* instruction) {
        auto* divInstruction = static_cast<const DivInstruction*>(instruction);

        writeILine("idiv " + getOperandStr(divInstruction->destination));
    }

    void IntelCodeEmission::emitCmp(const Instruction* instruction) {
        auto* cmpInstruction = static_cast<const CompareInstruction*>(instruction);

        writeILine("cmp " + getOperandStr(cmpInstruction->left) + ", " +
                   getOperandStr(cmpInstruction->right));
    }

    void IntelCodeEmission::emitSet(const Instruction* instruction) {
        auto* setInstruction = static_cast<const SetInstruction*>(instruction);

        writeILine("set" + getComparisonType(setInstruction->type) + " " +
                   getOperandStr(setInstruction->destination));
    }

    void IntelCodeEmission::emitJmp(const Instruction* instruction) {
        auto* jmpInstruction = static_cast<const JumpInstruction*>(instruction);

        writeILine("j" + getComparisonType(jmpInstruction->type) + " " + jmpInstruction->label);
    }

    void IntelCodeEmission::emitLabel(const Instruction* instruction) {
        auto* label = static_cast<const Label*>(instruction);

        writeLine(label->name + ":");
    }

    void IntelCodeEmission::emitCall(const Instruction* instruction) {
        auto* call = static_cast<const CallInstruction*>(instruction);
        writeILine(call->func.empty() ? "call rax" : "call " + mangle(call->func)); // rax: a function value
    }

    void IntelCodeEmission::emitPush(const Instruction* instruction) {
        auto* push = static_cast<const PushInstruction*>(instruction);

        writeILine("push " + getOperandStr(push->src));
    }

    void IntelCodeEmission::emitReturn() {
        writeILine("ret");
    }

    std::string IntelCodeEmission::getRegister(OperandPtr operand, Size externalSize) {
        auto* reg = static_cast<const RegisterOperand*>(operand.get());
        Size s = ((bool)externalSize ? externalSize : reg->size);

        if (reg->reg >= Register::XMM0)
            return "xmm" + std::to_string((int)reg->reg - (int)Register::XMM0);

        // r8-r11: size is a suffix (r8b, r8w, r8d, r8).
        if ((uint8_t)reg->reg >= 8) {
            std::string base = "r" + std::to_string((int)reg->reg);
            switch (s) {
            case Size::Byte:  return base + "b";
            case Size::Word:  return base + "w";
            case Size::DWord: return base + "d";
            default:          return base;
            }
        }

        // Legacy registers: {8-bit, 16-bit} names; 32/64-bit add e/r prefix.
        static const char* names[8][2] = {
            {"al", "ax"}, {"bl", "bx"}, {"cl", "cx"}, {"dl", "dx"},
            {"dil", "di"}, {"sil", "si"}, {"bpl", "bp"}, {"spl", "sp"},
        };
        const auto& name = names[(uint8_t)reg->reg];
        switch (s) {
        case Size::Byte:  return name[0];
        case Size::Word:  return name[1];
        case Size::QWord: return std::string("r") + name[1];
        default:          return std::string("e") + name[1];
        }
    }

    std::string IntelCodeEmission::getOperandStr(OperandPtr operand, Size externalSize) {
        if (!operand)
            return "";
        switch (operand->getType()) {
        case OperandType::IntegerConstant:
            return std::to_string(static_cast<const IntegerConstant*>(operand.get())->integer);
        case OperandType::Register:
            return getRegister(operand, externalSize);
        case OperandType::Temp:
            return getTemp(operand, externalSize);
        case OperandType::Indirect:
            return getIndirect(operand, externalSize);
        case OperandType::Global: {
            auto* global = static_cast<const GlobalOperand*>(operand.get());
            return getSizeMemory((bool)externalSize ? externalSize : global->size) + " [rel "
                 + mangle(global->symbol) + "]";
        }
        default:
            return "";
        }
    }

    std::string getSizeMemory(Size size) {
        switch (size) {
        case Size::Byte:
            return "BYTE";
        case Size::Word:
            return "WORD";
        case Size::DWord:
            return "DWORD";
        case Size::QWord:
            return "QWORD";
        default:
            return "";
        }
    }

    std::string IntelCodeEmission::getTemp(OperandPtr operand, Size externalSize) {
        auto* temp = static_cast<const TempOperand*>(operand.get());
        std::string sign = temp->stackOffset < 0 ? "+" : "-";
        return getSizeMemory((bool)externalSize ? externalSize : temp->size) + " [rbp " + sign +
               " " + std::to_string(std::llabs(temp->stackOffset)) + "]";
    }

    // Render `[reg]` with the appropriate size prefix. The base register is
    // always emitted at QWord width since pointers are 64-bit; the size
    // prefix on the memory operand reflects how many bytes are read/written.
    std::string IntelCodeEmission::getIndirect(OperandPtr operand, Size externalSize) {
        auto* ind = static_cast<const IndirectOperand*>(operand.get());
        Size sz = (bool)externalSize ? externalSize : ind->size;
        auto baseReg = std::make_shared<RegisterOperand>(ind->baseReg, Size::QWord);
        std::string address = getRegister(baseReg, Size::QWord);
        if (ind->hasIndex) {
            auto index = std::make_shared<RegisterOperand>(ind->index, Size::QWord);
            address += " + " + getRegister(index, Size::QWord);
            if (ind->scale != 1) address += " * " + std::to_string(ind->scale);
        }
        if (ind->disp)
            address += (ind->disp < 0 ? " - " : " + ") + std::to_string(std::llabs(ind->disp));
        return getSizeMemory(sz) + " [" + address + "]";
    }

    std::string IntelCodeEmission::getComparisonType(ComparisonType type) {
        switch (type) {
        case ComparisonType::Equal:
            return "e";
        case ComparisonType::NotEqual:
            return "ne";
        case ComparisonType::Greater:
            return "g";
        case ComparisonType::GreaterEqual:
            return "ge";
        case ComparisonType::Less:
            return "l";
        case ComparisonType::LessEqual:
            return "le";
        case ComparisonType::Below:
            return "b";
        case ComparisonType::BelowEqual:
            return "be";
        case ComparisonType::Above:
            return "a";
        case ComparisonType::AboveEqual:
            return "ae";
        case ComparisonType::None:
            return "mp";
        }
        return "";
    }

    void IntelCodeEmission::write(const std::string& text) {
        m_output += text;
    }

    void IntelCodeEmission::writeLine(const std::string& line) {
        write(line + "\n");
    }

    void IntelCodeEmission::writeILine(const std::string& line) {
        writeLine("    " + line);
    }

    void IntelCodeEmission::label(const std::string& name) {
        writeLine(name + ":");
    }
} // namespace Fractal