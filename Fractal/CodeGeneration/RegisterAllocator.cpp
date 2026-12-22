// RegisterAllocator.cpp
// Liveness analysis, interference and priority-based register assignment.
// See RegisterAllocator.h for the overview.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include "RegisterAllocator.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <set>

namespace Fractal {

using IR::Op;

namespace {

// A fixed-size set of temp ids, one bit per temp.
class TempSet {
public:
    explicit TempSet(size_t count = 0) : m_words((count + 63) / 64, 0) {}
    void insert(uint32_t t) { m_words[t / 64] |= uint64_t(1) << (t % 64); }
    void erase(uint32_t t) { m_words[t / 64] &= ~(uint64_t(1) << (t % 64)); }
    bool contains(uint32_t t) const { return m_words[t / 64] >> (t % 64) & 1; }
    // this |= other; returns true if anything was added.
    bool merge(const TempSet& other) {
        bool changed = false;
        for (size_t i = 0; i < m_words.size(); i++) {
            uint64_t next = m_words[i] | other.m_words[i];
            changed |= next != m_words[i];
            m_words[i] = next;
        }
        return changed;
    }
    bool operator!=(const TempSet& other) const { return m_words != other.m_words; }
    std::vector<uint32_t> items() const {
        std::vector<uint32_t> out;
        for (size_t i = 0; i < m_words.size(); i++)
            for (uint64_t w = m_words[i]; w; w &= w - 1)
                out.push_back((uint32_t)(i * 64 + std::countr_zero(w)));
        return out;
    }
private:
    std::vector<uint64_t> m_words;
};

// Temps read by `in`.
std::vector<uint32_t> uses(const IR::Instruction& in) {
    std::vector<uint32_t> out;
    auto add = [&](const IR::Value& v) { if (v.isTemp()) out.push_back(v.id); };
    switch (in.op) {
    case Op::AddressOf:
        // Taking an address does not read the value (and address-taken temps
        // are never allocated anyway).
        break;
    case Op::Call:
        add(in.a); // a call through a function's address
        for (const auto& arg : in.args) add(arg);
        break;
    default:
        add(in.a);
        add(in.b);
        break;
    }
    return out;
}

// Temp written by `in`, or -1. Stores write memory, not their operands.
int64_t definition(const IR::Instruction& in) {
    return in.op != Op::Store && in.dst.isTemp() ? (int64_t)in.dst.id : -1;
}

// A call's second result (rdx), or -1.
int64_t secondDefinition(const IR::Instruction& in) {
    return in.op == Op::Call && in.dst2.isTemp() ? (int64_t)in.dst2.id : -1;
}

// Successor instruction indexes of each instruction.
std::vector<std::vector<size_t>> successors(const IR::Function& f) {
    std::unordered_map<std::string, size_t> labels;
    for (size_t i = 0; i < f.body.size(); i++)
        if (f.body[i].op == Op::Label) labels[f.body[i].label] = i;

    std::vector<std::vector<size_t>> succ(f.body.size());
    for (size_t i = 0; i < f.body.size(); i++) {
        const auto& in = f.body[i];
        // A call that never returns ends the path like a return: nothing is
        // live after it, so it does not force values into callee-saved
        // registers.
        bool next = in.op != Op::Jump && in.op != Op::Return
                 && !(in.op == Op::Call && in.noReturn);
        if (next && i + 1 < f.body.size()) succ[i].push_back(i + 1);
        if (in.op == Op::Jump || in.op == Op::JumpIfZero || in.op == Op::JumpIfNotZero) {
            auto it = labels.find(in.label);
            if (it != labels.end()) succ[i].push_back(it->second);
        }
    }
    return succ;
}

std::vector<TempSet> liveOutSets(const IR::Function& f) {
    size_t n = f.body.size(), temps = f.temps.size();
    auto succ = successors(f);
    std::vector<TempSet> liveIn(n, TempSet(temps)), liveOut(n, TempSet(temps));

    // Iterate backwards to a fixed point:
    //   out[i] = union of in[s] for successors s
    //   in[i]  = uses(i) + (out[i] - def(i))
    bool changed = true;
    while (changed) {
        changed = false;
        for (size_t k = n; k-- > 0;) {
            TempSet out(temps);
            for (size_t s : succ[k]) out.merge(liveIn[s]);
            TempSet in = out;
            int64_t d = definition(f.body[k]);
            if (d >= 0) in.erase((uint32_t)d);
            int64_t d2 = secondDefinition(f.body[k]);
            if (d2 >= 0) in.erase((uint32_t)d2);
            for (uint32_t u : uses(f.body[k])) in.insert(u);
            if (out != liveOut[k] || in != liveIn[k]) {
                liveOut[k] = std::move(out);
                liveIn[k] = std::move(in);
                changed = true;
            }
        }
    }
    return liveOut;
}

// Loop nesting depth of each instruction: a jump back to an earlier label
// closes a loop spanning [label, jump].
std::vector<int> loopDepths(const IR::Function& f) {
    std::unordered_map<std::string, size_t> labels;
    for (size_t i = 0; i < f.body.size(); i++)
        if (f.body[i].op == Op::Label) labels[f.body[i].label] = i;
    std::vector<int> depth(f.body.size(), 0);
    for (size_t j = 0; j < f.body.size(); j++) {
        const auto& in = f.body[j];
        if (in.op != Op::Jump && in.op != Op::JumpIfZero && in.op != Op::JumpIfNotZero) continue;
        auto it = labels.find(in.label);
        if (it == labels.end() || it->second > j) continue;
        for (size_t i = it->second; i <= j; i++) depth[i]++;
    }
    return depth;
}

} // namespace

std::vector<std::vector<uint32_t>> computeLiveness(const IR::Function& function) {
    std::vector<std::vector<uint32_t>> result;
    for (const auto& set : liveOutSets(function)) result.push_back(set.items());
    return result;
}

RegisterAllocation allocateRegisters(const IR::Function& f,
                                     const std::vector<Register>& calleeSaved,
                                     const std::vector<Register>& callerSaved,
                                     const std::unordered_map<uint32_t, Register>& hints) {
    size_t temps = f.temps.size();
    std::vector<std::set<uint32_t>> interferes(temps);
    auto edge = [&](uint32_t x, uint32_t y) {
        if (x == y) return;
        interferes[x].insert(y);
        interferes[y].insert(x);
    };

    // -- Interference ---------------------------------------------------------
    auto liveOut = liveOutSets(f);
    for (size_t i = 0; i < f.body.size(); i++) {
        const auto& in = f.body[i];
        // A call's second result is written at the same time as its first.
        if (int64_t d2 = secondDefinition(in); d2 >= 0) {
            for (uint32_t t : liveOut[i].items()) edge((uint32_t)d2, t);
            if (in.dst.isTemp()) edge((uint32_t)d2, in.dst.id);
        }
        int64_t d = definition(in);
        if (d < 0) continue;
        for (uint32_t t : liveOut[i].items()) {
            // A copy's source may share the destination's register.
            bool copySource = in.op == Op::Copy && in.a.isTemp() && in.a.id == t;
            if (!copySource) edge((uint32_t)d, t);
        }
        // `mov dst, a; op dst, b` would destroy b if they shared a register.
        bool binary = in.op == Op::Add || in.op == Op::Sub || in.op == Op::Mul
                   || in.op == Op::Div || in.op == Op::Mod || in.op == Op::UDiv || in.op == Op::UMod || in.op == Op::Compare
                   || in.op == Op::BitAnd || in.op == Op::BitOr || in.op == Op::BitXor
                   || in.op == Op::ShiftLeft || in.op == Op::ShiftRight || in.op == Op::UShiftRight;
        if (binary && in.b.isTemp()) edge((uint32_t)d, in.b.id);
    }
    // Temps whose value must survive a call (live after it, other than the
    // call's own result) can only use callee-saved registers.
    std::vector<bool> acrossCall(temps, false);
    for (size_t i = 0; i < f.body.size(); i++) {
        if (f.body[i].op != Op::Call) continue;
        for (uint32_t t : liveOut[i].items())
            if (!(f.body[i].dst.isTemp() && f.body[i].dst.id == t)
                && !(f.body[i].dst2.isTemp() && f.body[i].dst2.id == t))
                acrossCall[t] = true;
    }

    // Parameters all arrive at once on entry.
    for (size_t i = 0; i < f.params.size(); i++)
        for (size_t j = i + 1; j < f.params.size(); j++)
            edge(f.params[i].id, f.params[j].id);

    // -- Priority -------------------------------------------------------------
    std::vector<double> weight(temps, 0);
    auto depth = loopDepths(f);
    for (size_t i = 0; i < f.body.size(); i++) {
        double w = std::pow(10.0, std::min(depth[i], 6));
        for (uint32_t u : uses(f.body[i])) weight[u] += w;
        int64_t d = definition(f.body[i]);
        if (d >= 0) weight[(size_t)d] += w;
        int64_t d2 = secondDefinition(f.body[i]);
        if (d2 >= 0) weight[(size_t)d2] += w;
    }

    std::vector<uint32_t> order;
    for (uint32_t t = 0; t < temps; t++)
        if (!f.temps[t].addressTaken && weight[t] > 0) order.push_back(t);
    std::stable_sort(order.begin(), order.end(),
                     [&](uint32_t x, uint32_t y) { return weight[x] > weight[y]; });

    // -- Assignment -----------------------------------------------------------
    // Caller-saved registers come first: they cost no save / restore.
    std::vector<Register> anyRegister = callerSaved;
    anyRegister.insert(anyRegister.end(), calleeSaved.begin(), calleeSaved.end());

    RegisterAllocation result;
    for (uint32_t t : order) {
        std::vector<Register> candidates = acrossCall[t] ? calleeSaved : anyRegister;
        // Try the hinted register first, if this temp may use it at all.
        auto hint = hints.find(t);
        if (hint != hints.end()) {
            auto at = std::find(candidates.begin(), candidates.end(), hint->second);
            if (at != candidates.end()) std::rotate(candidates.begin(), at, at + 1);
        }
        for (Register r : candidates) {
            bool taken = false;
            for (uint32_t n : interferes[t]) {
                auto it = result.registers.find(n);
                if (it != result.registers.end() && it->second == r) { taken = true; break; }
            }
            if (taken) continue;
            result.registers[t] = r;
            bool isCalleeSaved =
                std::find(calleeSaved.begin(), calleeSaved.end(), r) != calleeSaved.end();
            if (isCalleeSaved
                && std::find(result.usedRegisters.begin(), result.usedRegisters.end(), r)
                       == result.usedRegisters.end())
                result.usedRegisters.push_back(r);
            break;
        }
    }
    return result;
}

} // namespace Fractal
