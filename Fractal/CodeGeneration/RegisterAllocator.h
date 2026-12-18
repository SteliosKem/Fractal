// RegisterAllocator.h
// Assigns IR temps to machine registers.
//
//   1. Liveness: a backward dataflow analysis over the IR finds, for every
//      instruction, the temps whose current value is still needed afterwards.
//   2. Interference: a temp written by an instruction conflicts with every
//      other temp live after it (except the source of a plain copy, so that
//      `x = t` can share a register and the move disappears). For
//      `dst = a op b` dst also conflicts with b, because the x86 lowering
//      writes dst before it reads b.
//   3. Assignment: temps are visited from most to least important (uses,
//      weighted x10 per loop nesting level) and each gets the first register
//      none of its already-assigned neighbours uses. Temps that find no free
//      register, and temps whose address is taken, stay in stack slots.
//
// Only callee-saved registers are handed out, so values survive calls with
// no extra work; the CodeGenerator saves the ones a function uses in its
// prologue and restores them before returning. The scratch registers the
// lowering relies on (rax, rdx, r10, r11) and the argument registers are
// never allocated.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once

#include "IR/IR.h"
#include "Instructions.h"

#include <unordered_map>
#include <vector>

namespace Fractal {

struct RegisterAllocation {
    // Temps that live in a register; every other temp gets a stack slot.
    std::unordered_map<uint32_t, Register> registers;
    // Callee-saved registers the function uses (to save and restore).
    std::vector<Register> usedRegisters;
};

// liveOut[i]: the temps live after instruction i of `function.body`.
std::vector<std::vector<uint32_t>> computeLiveness(const IR::Function& function);

// Assigns temps of `function` to registers from `pool` (in preference order).
RegisterAllocation allocateRegisters(const IR::Function& function,
                                     const std::vector<Register>& pool);

} // namespace Fractal
