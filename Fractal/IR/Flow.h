// Flow.h
// Control flow and liveness of an IR function, shared by the optimizer and
// the register allocator.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once

#include "IR.h"

#include <bit>
#include <cstdint>
#include <vector>

namespace Fractal::IR {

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
    bool operator==(const TempSet& other) const { return m_words == other.m_words; }
    // Calls visit(id) for every member, in increasing order.
    template <typename Visit>
    void forEach(Visit visit) const {
        for (size_t i = 0; i < m_words.size(); i++)
            for (uint64_t w = m_words[i]; w; w &= w - 1)
                visit((uint32_t)(i * 64 + (size_t)std::countr_zero(w)));
    }
private:
    std::vector<uint64_t> m_words;
};

inline bool isBranch(Op op) { return op == Op::JumpIfZero || op == Op::JumpIfNotZero; }

// True if control never continues to the instruction after `in`.
inline bool endsPath(const Instruction& in) {
    return in.op == Op::Jump || in.op == Op::Return || (in.op == Op::Call && in.noReturn);
}

// Calls visit(id) for every temp `in` writes.
template <typename Visit>
void forEachDefinition(const Instruction& in, Visit visit) {
    if (in.op == Op::Store) return;
    if (in.dst.isTemp()) visit(in.dst.id);
    if (in.op == Op::Call && in.dst2.isTemp()) visit(in.dst2.id);
}

// The instructions body[first, last), entered only at the first one.
struct Block {
    size_t first{ 0 };
    size_t last{ 0 };
    std::vector<size_t> successors;    // a fall-through comes first
    std::vector<size_t> predecessors;  // one entry per edge
};

struct FlowGraph {
    static constexpr size_t None = SIZE_MAX;

    explicit FlowGraph(const Function& function);

    std::vector<Block> blocks;       // in body order; block 0 is the entry
    std::vector<size_t> blockOf;     // block of each instruction
    std::vector<size_t> order;       // reachable blocks, in reverse postorder
    std::vector<size_t> dominator;   // immediate dominator (None: entry / unreachable)

    bool reachable(size_t block) const { return block == 0 || dominator[block] != None; }
    // Every path from the entry to `b` goes through `a`.
    bool dominates(size_t a, size_t b) const;
};

// The temps live at the end of each block.
std::vector<TempSet> blockLiveOut(const Function& function, const FlowGraph& flow);

// Updates `live` from "after `in`" to "before `in`".
void stepBack(const Instruction& in, TempSet& live);

} // namespace Fractal::IR
