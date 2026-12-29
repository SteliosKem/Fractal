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
//      Among the free ones, a register that a copy's other side already has
//      is preferred: that copy then costs nothing.
//
// Two kinds of registers are handed out. Caller-saved ones are free to use
// but destroyed by calls, so only temps that are not live across a call get
// them (preferred, since they need no saving). Callee-saved ones survive
// calls; the CodeGenerator saves those a function uses in its prologue and
// restores them before returning. The scratch registers the lowering relies
// on (rax, rdx, r10, r11) are never allocated.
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
    // Caller-saved registers in use are not listed: they need no saving.
    std::vector<Register> usedRegisters;
};

// liveOut[i]: the temps live after instruction i of `function.body`.
std::vector<std::vector<uint32_t>> computeLiveness(const IR::Function& function);

// Assigns temps of `function` to registers. Each list is in preference
// order; `callerSaved` registers are only used for temps not live across a
// call. `hints` names a preferred register per temp (e.g. a parameter's
// incoming argument register), tried first when it is free. `floatRegisters`
// (SSE registers, overwritten by calls) are for temps holding floats; without
// any, floats use the general registers.
RegisterAllocation allocateRegisters(const IR::Function& function,
                                     const std::vector<Register>& calleeSaved,
                                     const std::vector<Register>& callerSaved = {},
                                     const std::unordered_map<uint32_t, Register>& hints = {},
                                     const std::vector<Register>& floatRegisters = {});

} // namespace Fractal
