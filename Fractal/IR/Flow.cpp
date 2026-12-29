// Flow.cpp
// Basic blocks, dominators and liveness. See Flow.h.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include "Flow.h"

#include <algorithm>
#include <unordered_map>

namespace Fractal::IR {

FlowGraph::FlowGraph(const Function& f) {
    const auto& body = f.body;
    blockOf.resize(body.size());
    std::unordered_map<std::string, size_t> labels;

    // A block starts at a label and after every jump.
    for (size_t i = 0; i < body.size(); i++) {
        bool starts = blocks.empty() || body[i].op == Op::Label
                   || endsPath(body[i - 1]) || isBranch(body[i - 1].op);
        if (starts) {
            if (!blocks.empty()) blocks.back().last = i;
            blocks.push_back({i, i, {}, {}});
        }
        blockOf[i] = blocks.size() - 1;
        if (body[i].op == Op::Label) labels[body[i].label] = blocks.size() - 1;
    }
    if (blocks.empty()) return;
    blocks.back().last = body.size();

    for (size_t b = 0; b < blocks.size(); b++) {
        const Instruction& end = body[blocks[b].last - 1];
        if (!endsPath(end) && b + 1 < blocks.size()) blocks[b].successors.push_back(b + 1);
        if (end.op == Op::Jump || isBranch(end.op)) {
            auto target = labels.find(end.label);
            if (target != labels.end()) blocks[b].successors.push_back(target->second);
        }
        for (size_t s : blocks[b].successors) blocks[s].predecessors.push_back(b);
    }

    // Reverse postorder, by a depth-first walk with an explicit stack.
    std::vector<bool> seen(blocks.size(), false);
    std::vector<std::pair<size_t, size_t>> stack{{0, 0}};
    seen[0] = true;
    while (!stack.empty()) {
        auto& [b, next] = stack.back();
        if (next < blocks[b].successors.size()) {
            size_t s = blocks[b].successors[next++];
            if (!seen[s]) {
                seen[s] = true;
                stack.push_back({s, 0});
            }
        } else {
            order.push_back(b);
            stack.pop_back();
        }
    }
    std::reverse(order.begin(), order.end());

    // Immediate dominators (Cooper, Harvey, Kennedy).
    dominator.assign(blocks.size(), None);
    std::vector<size_t> position(blocks.size(), None);
    for (size_t k = 0; k < order.size(); k++) position[order[k]] = k;
    dominator[0] = 0;
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t b : order) {
            if (b == 0) continue;
            size_t common = None;
            for (size_t p : blocks[b].predecessors) {
                if (dominator[p] == None) continue;
                if (common == None) { common = p; continue; }
                size_t x = p, y = common;
                while (x != y) {
                    while (position[x] > position[y]) x = dominator[x];
                    while (position[y] > position[x]) y = dominator[y];
                }
                common = x;
            }
            if (common != dominator[b]) {
                dominator[b] = common;
                changed = true;
            }
        }
    }
    dominator[0] = None;
}

bool FlowGraph::dominates(size_t a, size_t b) const {
    if (!reachable(b)) return true; // no path at all
    while (b != a && b != 0) b = dominator[b];
    return b == a;
}

void stepBack(const Instruction& in, TempSet& live) {
    forEachDefinition(in, [&](uint32_t t) { live.erase(t); });
    forEachRead(in, [&](const Value& v) { if (v.isTemp()) live.insert(v.id); });
}

std::vector<TempSet> blockLiveOut(const Function& f, const FlowGraph& flow) {
    const size_t count = flow.blocks.size(), temps = f.temps.size();
    // Per block: what it reads before writing, and what it writes.
    std::vector<TempSet> reads(count, TempSet(temps)), in(count, TempSet(temps)), out(count, TempSet(temps));
    std::vector<std::vector<uint32_t>> writes(count);
    for (size_t b = 0; b < count; b++)
        for (size_t i = flow.blocks[b].last; i-- > flow.blocks[b].first;) {
            stepBack(f.body[i], reads[b]);
            forEachDefinition(f.body[i], [&](uint32_t t) { writes[b].push_back(t); });
        }
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t b = count; b-- > 0;) {
            for (size_t s : flow.blocks[b].successors) out[b].merge(in[s]);
            TempSet before = out[b];
            for (uint32_t t : writes[b]) before.erase(t);
            before.merge(reads[b]);
            changed |= in[b].merge(before);
        }
    }
    return out;
}

} // namespace Fractal::IR
