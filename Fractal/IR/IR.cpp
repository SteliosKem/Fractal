// IR.cpp
// Printing of the three-address IR (see IR.h).
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include "IR.h"

namespace Fractal::IR {

static std::string sizeName(Size size) {
    switch (size) {
    case Size::Byte:  return "i8";
    case Size::Word:  return "i16";
    case Size::QWord: return "i64";
    default:          return "i32";
    }
}

static std::string valueName(const Function& f, const Value& v) {
    switch (v.kind) {
    case ValueKind::Constant:
        return std::to_string(v.constant);
    case ValueKind::Temp: {
        std::string name = "t" + std::to_string(v.id);
        if (v.id < f.temps.size() && !f.temps[v.id].name.empty())
            name += "." + f.temps[v.id].name;
        return name;
    }
    case ValueKind::Global:
        return "@" + v.symbol;
    case ValueKind::StackObject:
        // Byte offset into the object: stack0[8] is 8 bytes past its start.
        return "stack" + std::to_string(v.id)
             + (v.offset ? "[" + std::to_string(v.offset) + "]" : std::string());
    default:
        return "<none>";
    }
}

static const char* condName(Cond cond) {
    switch (cond) {
    case Cond::Equal:        return "==";
    case Cond::NotEqual:     return "!=";
    case Cond::Less:         return "<";
    case Cond::LessEqual:    return "<=";
    case Cond::Greater:      return ">";
    case Cond::GreaterEqual: return ">=";
    case Cond::Below:        return "<u";
    case Cond::BelowEqual:   return "<=u";
    case Cond::Above:        return ">u";
    case Cond::AboveEqual:   return ">=u";
    }
    return "?";
}

static std::string instructionString(const Function& f, const Instruction& in) {
    auto v = [&](const Value& value) { return valueName(f, value); };
    auto address = [&]() {
        if (!in.index && !in.disp) return "*" + v(in.a);
        std::string s = "*(" + v(in.a);
        if (in.index) s += " + " + v(in.index) + (in.scale != 1 ? " * " + std::to_string(in.scale) : "");
        if (in.disp) s += (in.disp < 0 ? " - " : " + ") + std::to_string(in.disp < 0 ? -in.disp : in.disp);
        return s + ")";
    };
    auto dst = [&]() { return v(in.dst) + ":" + sizeName(in.dst.size) + " = "; };
    switch (in.op) {
    case Op::Copy:          return dst() + v(in.a);
    case Op::SignExtend:    return dst() + "sext " + v(in.a);
    case Op::ZeroExtend:    return dst() + "zext " + v(in.a);
    case Op::Truncate:      return dst() + "trunc " + v(in.a);
    case Op::Negate:        return dst() + "-" + v(in.a);
    case Op::BitNot:        return dst() + "~" + v(in.a);
    case Op::LogicalNot:    return dst() + "!" + v(in.a);
    case Op::Add:           return dst() + v(in.a) + " + " + v(in.b);
    case Op::Sub:           return dst() + v(in.a) + " - " + v(in.b);
    case Op::Mul:           return dst() + v(in.a) + " * " + v(in.b);
    case Op::Div:           return dst() + v(in.a) + " / " + v(in.b);
    case Op::UDiv:          return dst() + v(in.a) + " /u " + v(in.b);
    case Op::Mod:           return dst() + v(in.a) + " % " + v(in.b);
    case Op::UMod:          return dst() + v(in.a) + " %u " + v(in.b);
    case Op::BitAnd:        return dst() + v(in.a) + " & " + v(in.b);
    case Op::BitOr:         return dst() + v(in.a) + " | " + v(in.b);
    case Op::BitXor:        return dst() + v(in.a) + " ^ " + v(in.b);
    case Op::ShiftLeft:     return dst() + v(in.a) + " << " + v(in.b);
    case Op::ShiftRight:    return dst() + v(in.a) + " >> " + v(in.b);
    case Op::UShiftRight:   return dst() + v(in.a) + " >>u " + v(in.b);
    case Op::FAdd:          return dst() + v(in.a) + " +. " + v(in.b);
    case Op::FSub:          return dst() + v(in.a) + " -. " + v(in.b);
    case Op::FMul:          return dst() + v(in.a) + " *. " + v(in.b);
    case Op::FDiv:          return dst() + v(in.a) + " /. " + v(in.b);
    case Op::FCompare:      return dst() + v(in.a) + " " + condName(in.cond) + ". " + v(in.b);
    case Op::FNegate:       return dst() + "-." + v(in.a);
    case Op::IntToFloat:    return dst() + "itof " + v(in.a);
    case Op::FloatToInt:    return dst() + "ftoi " + v(in.a);
    case Op::FloatConvert:  return dst() + "fconv " + v(in.a);
    case Op::Compare:       return dst() + v(in.a) + " " + condName(in.cond) + " " + v(in.b);
    case Op::Jump:          return "goto " + in.label;
    case Op::JumpIfZero:    return "if " + v(in.a) + " == 0 goto " + in.label;
    case Op::JumpIfNotZero: return "if " + v(in.a) + " != 0 goto " + in.label;
    case Op::Label:         return in.label + ":";
    case Op::Call: {
        std::string s = in.dst2 ? v(in.dst) + ":" + sizeName(in.dst.size) + ", " + v(in.dst2) + ":"
                                      + sizeName(in.dst2.size) + " = "
                      : in.dst ? dst() : std::string();
        s += "call " + (in.label.empty() ? "*" + v(in.a) : in.label) + "(";
        for (size_t i = 0; i < in.args.size(); i++) {
            s += (i ? ", " : "") + v(in.args[i]);
            if (i < in.argOnStack.size() && in.argOnStack[i]) s += " (stack)";
        }
        return s + ")" + (in.noReturn ? " noreturn" : "");
    }
    case Op::Return:        return in.a ? "return " + v(in.a) : "return";
    case Op::AddressOf:     return dst() + "&" + v(in.a);
    case Op::StringAddress: return dst() + "&" + in.label;
    case Op::Load:          return dst() + address();
    case Op::Store:         return address() + " = " + v(in.b);
    }
    return "?";
}

std::string toString(const Program& program) {
    std::string out;
    for (const auto& f : program.functions) {
        out += "fn " + f.name + "(";
        for (size_t i = 0; i < f.params.size(); i++)
            out += (i ? ", " : "") + valueName(f, f.params[i]) + ":" + sizeName(f.params[i].size);
        out += "):\n";
        // `; line N` wherever the source line changes (the header is the
        // function's own line).
        uint32_t line = f.line;
        for (const auto& in : f.body) {
            if (in.line && in.line != line) {
                line = in.line;
                out += "    " + sourceLineMarker(line, f.file) + "\n";
            }
            out += (in.op == Op::Label ? "" : "    ") + instructionString(f, in) + "\n";
        }
        out += "\n";
    }
    return out;
}

} // namespace Fractal::IR
