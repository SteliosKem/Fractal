// IR.h
// Fractal's three-address intermediate representation (IR).
//
// The IRBuilder lowers the analyzed AST into this IR; the CodeGenerator then
// lowers the IR to x86 instructions. Every IR instruction does one operation
// on at most two inputs and writes at most one output:
//
//     t3:i32 = t1 + t2
//     if t3 == 0 goto .L2
//
// Values live in an unlimited supply of virtual registers ("temps"), each
// with a fixed size. Local variables are temps too. Memory is only reached
// through explicit AddressOf / Load / Store, globals and stack objects (local
// arrays), so a later register allocator can place any temp that is not
// address-taken in a machine register.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once

#include "Common.h"
#include "Error/Position.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace Fractal {

// A global variable to be emitted into the data section: `values` holds
// every element (one for a scalar, all leaf elements of an array in memory
// order). If `values` is empty, `zeroBytes` bytes are zero-filled instead.
struct GlobalVariable {
    std::string name;
    Size elementSize;
    std::vector<int64_t> values;
    int64_t zeroBytes{ 0 };
    std::string type{};   // its source type, for debuggers (-g)
    // A function value that captures nothing: holds this function's address.
    std::string function{};
    // 8-byte addresses of symbols at byte offsets (in place of the values
    // there): vtables, and the vtable pointers of objects in the data.
    std::vector<std::pair<int64_t, std::string>> addresses{};
};

namespace IR {

enum class ValueKind {
    None,        // no value (e.g. a void call's result)
    Constant,    // an integer immediate
    Temp,        // virtual register `id`
    Global,      // global variable `symbol` (memory)
    StackObject, // `offset` bytes into stack object `id` (local arrays; memory)
};

// An instruction operand. Small and copyable: compare with ==.
struct Value {
    ValueKind kind{ ValueKind::None };
    Size size{ Size::DWord };
    int64_t constant{ 0 };  // Constant
    uint32_t id{ 0 };       // Temp, StackObject
    int64_t offset{ 0 };    // StackObject
    std::string symbol;     // Global

    static Value makeConstant(int64_t value, Size size) {
        Value v; v.kind = ValueKind::Constant; v.constant = value; v.size = size; return v;
    }
    static Value makeTemp(uint32_t id, Size size) {
        Value v; v.kind = ValueKind::Temp; v.id = id; v.size = size; return v;
    }
    static Value makeGlobal(const std::string& symbol, Size size) {
        Value v; v.kind = ValueKind::Global; v.symbol = symbol; v.size = size; return v;
    }
    static Value makeStackObject(uint32_t id, int64_t offset, Size size) {
        Value v; v.kind = ValueKind::StackObject; v.id = id; v.offset = offset; v.size = size;
        return v;
    }

    explicit operator bool() const { return kind != ValueKind::None; }
    bool isConstant() const { return kind == ValueKind::Constant; }
    bool isTemp() const { return kind == ValueKind::Temp; }

    bool operator==(const Value& o) const {
        return kind == o.kind && size == o.size && constant == o.constant && id == o.id
            && offset == o.offset && symbol == o.symbol;
    }
};

enum class Op {
    Copy,          // dst = a              (same size)
    SignExtend,    // dst = a              (dst wider than a)
    ZeroExtend,    // dst = a              (dst wider than a; a is unsigned)
    Truncate,      // dst = a              (dst narrower than a: low bits)
    Negate,        // dst = -a
    BitNot,        // dst = ~a
    LogicalNot,    // dst = (a == 0)
    Add,           // dst = a + b
    Sub,           // dst = a - b
    Mul,           // dst = a * b
    Div,           // dst = a / b          (signed)
    Mod,           // dst = a % b          (signed; sign of a, like C)
    UDiv,          // dst = a / b          (unsigned)
    UMod,          // dst = a % b          (unsigned)
    BitAnd,        // dst = a & b
    BitOr,         // dst = a | b
    BitXor,        // dst = a ^ b
    ShiftLeft,     // dst = a << b
    ShiftRight,    // dst = a >> b         (arithmetic: keeps the sign)
    UShiftRight,   // dst = a >> b         (logical: fills with zeros)
    // Floats (f32 / f64 by the operands' size; values are their bits):
    FAdd,          // dst = a + b
    FSub,          // dst = a - b
    FMul,          // dst = a * b
    FDiv,          // dst = a / b
    FCompare,      // dst = (a <cond> b)   (0 or 1, i32; false when either is NaN, except !=)
    FNegate,       // dst = -a
    IntToFloat,    // dst = a              (a: signed i32 / i64)
    FloatToInt,    // dst = a              (toward zero; dst: i32 / i64)
    FloatConvert,  // dst = a              (f32 <-> f64)
    Compare,       // dst = (a <cond> b)   (0 or 1, i32)
    Jump,          // goto label
    JumpIfZero,    // if a == 0 goto label
    JumpIfNotZero, // if a != 0 goto label
    Label,         // label:
    Call,          // dst = label(args...) (dst may be None); no label: calls
                   // the code at address a
    Return,        // return a             (a may be None)
    AddressOf,     // dst = &a             (a: Temp, Global or StackObject)
    StringAddress, // dst = &label         (string literal in the data section)
    Load,          // dst = *a
    Store,         // *a = b
};

// Signed comparisons, then the unsigned ones (for u32 / u64, and for bounds
// checks: one `index <u size` test also rejects negative indexes).
enum class Cond { Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual,
                  Below, BelowEqual, Above, AboveEqual };

struct Instruction {
    Op op;
    Value dst;
    Value a;
    Value b;
    Cond cond{ Cond::Equal };
    std::string label;        // Jump*, Label, Call (function), StringAddress
    std::vector<Value> args;  // Call
    // Call: args passed on the stack even if a register is free (System V
    // passes a C struct there when it is large or doesn't fit in the
    // registers left). Empty: none.
    std::vector<bool> argOnStack;
    // Call: a second result, from rdx (a C struct returned in rax:rdx).
    Value dst2;
    // Call of a C function: which args are floats (passed in xmm registers),
    // and whether the result is one (in xmm0). Empty / false: none.
    std::vector<bool> argFloat;
    bool floatResult{ false };
    bool noReturn{ false };   // Call: never returns (e.g. exit); ends the path
    uint32_t line{ 0 };       // source line it came from (0: generated, no line)
    uint32_t origin{ 0 };     // 1 + an index into Program::origins (0: none)
    // Load / Store: the address is a + index * scale + disp. The builder
    // only uses `a`; the optimizer folds address arithmetic into the rest.
    Value index;
    int64_t scale{ 1 };       // 1, 2, 4 or 8
    int64_t disp{ 0 };
};

// Calls visit(value) for every operand `in` reads (not the variable whose
// address an AddressOf takes). `in` may be const.
template <typename Instr, typename Visit>
void forEachRead(Instr& in, Visit visit) {
    if (in.op == Op::Call) {
        for (auto& arg : in.args) visit(arg);
        visit(in.a); // the code's address, in a call of a function value
        return;
    }
    if (in.op == Op::AddressOf) return;
    visit(in.a);
    visit(in.b);
    visit(in.index);
}

struct TempInfo {
    Size size;
    std::string name;          // source variable name, empty for temporaries
    bool addressTaken{ false }; // must live in memory (its address escapes)
    // For debuggers (`-g`): the variable's source type and the line it's
    // declared on, and whether the temp holds the address of the value (an
    // object or array parameter) rather than the value itself.
    std::string type{};
    uint32_t line{ 0 };
    bool indirect{ false };
};

// A local array or object (a stack object), for debuggers (`-g`).
struct StackObjectInfo {
    std::string name;  // empty for compiler-made temporaries
    std::string type;
    uint32_t line{ 0 };
};

struct Function {
    std::string name;
    bool library{ false };             // from the standard library (dropped if unused)
    uint32_t line{ 0 };                // source line of the definition (0: generated)
    std::string file;                  // its source file, for line markers ("" if generated)
    std::vector<Value> params;         // temps, in parameter order
    std::vector<TempInfo> temps;       // indexed by temp id
    std::vector<int64_t> stackObjects; // byte size, indexed by stack object id
    std::vector<StackObjectInfo> stackObjectInfo; // same index; may be shorter
    std::vector<Instruction> body;
};

// Something in the source whose cost `--performance-notes` may report.
struct Origin {
    enum class Kind { Check, Call, Copy, Allocation } kind;
    Position position;
    std::string reason; // why it is there; for a Call, the function's name
};

struct Program {
    std::vector<Function> functions;
    std::vector<GlobalVariable> globals;
    std::unordered_map<std::string, std::string> strings; // contents -> label
    std::vector<std::string> externals;
    std::vector<Origin> origins;
};

// Human-readable listing, printed by `Fractal -v`.
std::string toString(const Program& program);

} // namespace IR
} // namespace Fractal
