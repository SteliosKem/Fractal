// PerformanceNotes.cpp
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include "PerformanceNotes.h"
#include "Flow.h"
#include "Optimizer.h"

#include <algorithm>
#include <tuple>

namespace Fractal::IR {

namespace {

// The blocks inside a loop: those that can reach a jump back to a block that
// dominates it.
std::vector<bool> blocksInLoops(const FlowGraph& flow) {
    std::vector<bool> inside(flow.blocks.size(), false);
    for (size_t b = 0; b < flow.blocks.size(); b++) {
        if (!flow.reachable(b)) continue;
        for (size_t head : flow.blocks[b].successors) {
            if (!flow.dominates(head, b)) continue;
            std::vector<bool> seen(flow.blocks.size(), false);
            std::vector<size_t> work{b};
            seen[head] = seen[b] = true;
            inside[head] = inside[b] = true;
            while (!work.empty()) {
                const size_t block = work.back();
                work.pop_back();
                if (block == head) continue;
                for (size_t p : flow.blocks[block].predecessors)
                    if (!seen[p] && flow.reachable(p)) { seen[p] = inside[p] = true; work.push_back(p); }
            }
        }
    }
    return inside;
}

} // namespace

void reportPerformance(const Program& program, const std::set<std::filesystem::path>& ignored, ErrorHandler& errorHandler) {
    std::unordered_map<std::string, const Function*> functions;
    std::unordered_map<std::string, int> sites;
    for (const auto& f : program.functions) {
        functions[f.name] = &f;
        for (const auto& in : f.body)
            if (in.op == Op::Call) sites[in.label]++;
    }

    std::set<uint32_t> reported; // inlined code is in several places
    std::vector<std::pair<Position, std::string>> notes;
    for (const auto& f : program.functions) {
        const FlowGraph flow(f);
        const std::vector<bool> inside = blocksInLoops(flow);
        for (size_t i = 0; i < f.body.size(); i++) {
            const Instruction& in = f.body[i];
            if (!in.origin || !flow.reachable(flow.blockOf[i])) continue;
            const Origin& origin = program.origins[in.origin - 1];
            if (ignored.count(origin.position.sourceFilePath)) continue;
            // A failed check leaves the loop; the test before it is inside.
            const Block& block = flow.blocks[flow.blockOf[i]];
            bool loop = inside[flow.blockOf[i]];
            if (in.noReturn)
                for (size_t p : block.predecessors) loop |= inside[p];
            if (!loop || reported.count(in.origin)) continue;

            std::string message;
            switch (origin.kind) {
            case Origin::Kind::Check:
                message = "This is checked on every turn of a loop: " + origin.reason;
                break;
            case Origin::Kind::Copy:
                message = origin.reason;
                break;
            case Origin::Kind::Allocation:
                message = origin.reason;
                break;
            case Origin::Kind::Call: {
                if (in.op != Op::Call) continue;
                if (in.label.empty() && origin.reason.starts_with("virtual ")) {
                    message = "This calls a virtual method on every turn of a loop; which class's version it is isn't "
                              "known here, so its code can't be put in place of the call";
                    break;
                }
                if (in.label.empty()) {
                    message = "This calls a function value on every turn of a loop; which function it is isn't known "
                              "here, so its code can't be put in place of the call";
                    break;
                }
                auto callee = functions.find(in.label);
                if (callee == functions.end()) continue; // a C function
                message = "'" + origin.reason + "' is called on every turn of a loop: "
                    + whyNotInlined(*callee->second, sites[in.label]);
                break;
            }
            }
            reported.insert(in.origin);
            notes.emplace_back(origin.position, message);
        }
    }
    std::stable_sort(notes.begin(), notes.end(), [](const auto& a, const auto& b) {
        return std::tie(a.first.sourceFilePath, a.first.startIndex) < std::tie(b.first.sourceFilePath, b.first.startIndex);
    });
    for (const auto& [position, message] : notes) errorHandler.reportHint({message, position});
}

} // namespace Fractal::IR
