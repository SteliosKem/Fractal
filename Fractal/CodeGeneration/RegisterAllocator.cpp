// RegisterAllocator.cpp
// Liveness analysis, interference and priority-based register assignment.
// See RegisterAllocator.h for the overview.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include "RegisterAllocator.h"
#include "IR/Flow.h"

#include <algorithm>
#include <cmath>

namespace Fractal {

using IR::Op;
using IR::TempSet;

namespace {

// Loop nesting depth of each instruction: a jump back to an earlier label
// closes a loop spanning [label, jump].
std::vector<int> loopDepths(const IR::Function& f) {
    std::unordered_map<std::string, size_t> labels;
    for (size_t i = 0; i < f.body.size(); i++)
        if (f.body[i].op == Op::Label) labels[f.body[i].label] = i;
    std::vector<int> depth(f.body.size(), 0);
    std::vector<bool> closed(f.body.size(), false); // one loop per label
    for (size_t j = f.body.size(); j-- > 0;) {
        const auto& in = f.body[j];
        if (in.op != Op::Jump && !IR::isBranch(in.op)) continue;
        auto it = labels.find(in.label);
        if (it == labels.end() || it->second > j || closed[it->second]) continue;
        closed[it->second] = true;
        for (size_t i = it->second; i <= j; i++) depth[i]++;
    }
    return depth;
}

// The temps that hold floats: some float instruction reads or writes them,
// and otherwise they are only copied, loaded, stored or passed around.
std::vector<bool> floatTemps(const IR::Function& f) {
    std::vector<bool> isFloat(f.temps.size(), false), isInteger(f.temps.size(), false);
    auto mark = [](std::vector<bool>& set, const IR::Value& v) { if (v.isTemp()) set[v.id] = true; };
    for (const auto& in : f.body) {
        switch (in.op) {
        case Op::FAdd: case Op::FSub: case Op::FMul: case Op::FDiv: case Op::FNegate: case Op::FloatConvert:
            mark(isFloat, in.dst); mark(isFloat, in.a); mark(isFloat, in.b);
            break;
        case Op::FCompare:
            mark(isInteger, in.dst); mark(isFloat, in.a); mark(isFloat, in.b);
            break;
        case Op::IntToFloat:
            mark(isFloat, in.dst); mark(isInteger, in.a);
            break;
        case Op::FloatToInt:
            mark(isInteger, in.dst); mark(isFloat, in.a);
            break;
        case Op::Copy: case Op::Return:
            break;
        case Op::Load: case Op::Store:
            mark(isInteger, in.a); mark(isInteger, in.index);
            break;
        case Op::Call:
            for (size_t i = 0; i < in.args.size(); i++)
                if (i < in.argFloat.size() && in.argFloat[i]) mark(isFloat, in.args[i]);
            if (in.floatResult) mark(isFloat, in.dst);
            mark(isInteger, in.a);
            break;
        default:
            mark(isInteger, in.dst); mark(isInteger, in.a); mark(isInteger, in.b);
            break;
        }
    }
    for (size_t t = 0; t < isFloat.size(); t++)
        if (isInteger[t]) isFloat[t] = false;
    return isFloat;
}

// dst = a op b, where the lowering writes dst before it reads b.
bool writesBeforeB(Op op) {
    switch (op) {
    case Op::Add: case Op::Sub: case Op::Mul: case Op::Div: case Op::Mod: case Op::UDiv: case Op::UMod:
    case Op::BitAnd: case Op::BitOr: case Op::BitXor: case Op::ShiftLeft: case Op::ShiftRight:
    case Op::UShiftRight: case Op::Compare: case Op::FAdd: case Op::FSub: case Op::FMul: case Op::FDiv:
        return true;
    default:
        return false;
    }
}

} // namespace

std::vector<std::vector<uint32_t>> computeLiveness(const IR::Function& function) {
    std::vector<std::vector<uint32_t>> result(function.body.size());
    IR::FlowGraph flow(function);
    auto liveOut = blockLiveOut(function, flow);
    for (size_t b = 0; b < flow.blocks.size(); b++) {
        TempSet live = liveOut[b];
        for (size_t i = flow.blocks[b].last; i-- > flow.blocks[b].first;) {
            live.forEach([&](uint32_t t) { result[i].push_back(t); });
            stepBack(function.body[i], live);
        }
    }
    return result;
}

RegisterAllocation allocateRegisters(const IR::Function& f,
                                     const std::vector<Register>& calleeSaved,
                                     const std::vector<Register>& callerSaved,
                                     const std::unordered_map<uint32_t, Register>& hints,
                                     const std::vector<Register>& floatRegisters) {
    const size_t temps = f.temps.size();
    std::vector<TempSet> interferes(temps, TempSet(temps));
    // Temps whose value must survive a call (live after it, other than the
    // call's own results) can only use callee-saved registers.
    TempSet acrossCall(temps);
    // Temps that would save a move by sharing a register.
    std::vector<std::vector<uint32_t>> related(temps);
    auto relate = [&](const IR::Value& x, const IR::Value& y) {
        if (!x.isTemp() || !y.isTemp() || x.id == y.id) return;
        related[x.id].push_back(y.id);
        related[y.id].push_back(x.id);
    };

    // -- Interference ---------------------------------------------------------
    IR::FlowGraph flow(f);
    auto liveOut = blockLiveOut(f, flow);
    for (size_t b = 0; b < flow.blocks.size(); b++) {
        TempSet live = liveOut[b];
        for (size_t i = flow.blocks[b].last; i-- > flow.blocks[b].first;) {
            const auto& in = f.body[i];
            forEachDefinition(in, [&](uint32_t d) {
                TempSet others = live;
                // A copy's source may share the destination's register.
                if (in.op == Op::Copy && in.a.isTemp()) others.erase(in.a.id);
                interferes[d].merge(others);
                // A call's two results are written at the same time.
                if (in.op == Op::Call && in.dst.isTemp()) interferes[d].insert(in.dst.id);
                // `mov dst, a; op dst, b` would destroy b if they shared a register.
                if (writesBeforeB(in.op) && in.b.isTemp()) interferes[d].insert(in.b.id);
            });
            if (in.op == Op::Call) {
                TempSet kept = live;
                forEachDefinition(in, [&](uint32_t d) { kept.erase(d); });
                acrossCall.merge(kept);
            } else if (in.op != Op::Store && in.op != Op::Load && in.op != Op::AddressOf) {
                relate(in.dst, in.a);
            }
            stepBack(in, live);
        }
    }
    // Parameters all arrive at once on entry.
    for (const auto& x : f.params)
        for (const auto& y : f.params) interferes[x.id].insert(y.id);
    // Both ways, and never with itself.
    for (uint32_t t = 0; t < temps; t++) {
        interferes[t].erase(t);
        interferes[t].forEach([&](uint32_t n) { interferes[n].insert(t); });
    }

    // -- Priority -------------------------------------------------------------
    std::vector<bool> isFloat = floatRegisters.empty() ? std::vector<bool>(temps, false) : floatTemps(f);
    std::vector<double> weight(temps, 0);
    auto depth = loopDepths(f);
    for (size_t i = 0; i < f.body.size(); i++) {
        double w = std::pow(10.0, std::min(depth[i], 6));
        forEachRead(f.body[i], [&](const IR::Value& v) { if (v.isTemp()) weight[v.id] += w; });
        forEachDefinition(f.body[i], [&](uint32_t t) { weight[t] += w; });
    }
    // A float in a general register still has to be moved for every use:
    // integers go first.
    for (uint32_t t = 0; t < temps; t++)
        if (isFloat[t] && acrossCall.contains(t)) weight[t] /= 4;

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
    auto contains = [](const std::vector<Register>& list, Register r) {
        return std::find(list.begin(), list.end(), r) != list.end();
    };
    for (uint32_t t : order) {
        const std::vector<Register>& allowed = acrossCall.contains(t) ? calleeSaved
                                             : isFloat[t] ? floatRegisters : anyRegister;
        uint32_t taken = 0; // one bit per register
        interferes[t].forEach([&](uint32_t n) {
            auto it = result.registers.find(n);
            if (it != result.registers.end()) taken |= uint32_t(1) << (int)it->second;
        });

        // First the hinted register, then the ones of temps it is copied
        // from or to (or that those would like), then any.
        std::vector<Register> candidates;
        auto prefer = [&](Register r) { if (contains(allowed, r)) candidates.push_back(r); };
        if (auto hint = hints.find(t); hint != hints.end()) prefer(hint->second);
        for (uint32_t n : related[t])
            if (auto it = result.registers.find(n); it != result.registers.end()) prefer(it->second);
        for (uint32_t n : related[t])
            if (auto hint = hints.find(n); hint != hints.end()) prefer(hint->second);
        candidates.insert(candidates.end(), allowed.begin(), allowed.end());

        for (Register r : candidates) {
            if (taken >> (int)r & 1) continue;
            result.registers[t] = r;
            if (contains(calleeSaved, r) && !contains(result.usedRegisters, r)) result.usedRegisters.push_back(r);
            break;
        }
    }
    return result;
}

} // namespace Fractal
