// Optimizer.cpp
// See Optimizer.h for the overview. Each pass is a function (or a small
// class) taking an IR::Function and returning whether it changed anything.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include "Optimizer.h"
#include "Flow.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace Fractal::IR {

int64_t signExtended(int64_t value, Size size) {
    switch (size) {
    case Size::Byte:  return (int8_t)value;
    case Size::Word:  return (int16_t)value;
    case Size::DWord: return (int32_t)value;
    default:          return value;
    }
}

uint64_t zeroExtended(int64_t value, Size size) {
    switch (size) {
    case Size::Byte:  return (uint8_t)value;
    case Size::Word:  return (uint16_t)value;
    case Size::DWord: return (uint32_t)value;
    default:          return (uint64_t)value;
    }
}

namespace {

// -- Helpers ------------------------------------------------------------------

// Names for labels the optimizer adds; unique in the program (the builder's
// labels never start with ".O").
class Labels {
public:
    std::string next() { return ".O" + std::to_string(++m_count); }
private:
    int m_count{ 0 };
};

Value constant(int64_t value, Size size) { return Value::makeConstant(signExtended(value, size), size); }

Instruction makeJump(Op op, const std::string& label, uint32_t line, Value a = {}) {
    Instruction in{};
    in.op = op;
    in.a = std::move(a);
    in.label = label;
    in.line = line;
    return in;
}

Instruction makeCopy(Value dst, Value a, uint32_t line) {
    Instruction in{};
    in.op = Op::Copy;
    in.dst = std::move(dst);
    in.a = std::move(a);
    in.line = line;
    return in;
}

// A value in memory: a global, part of a stack object, or a variable whose
// address is taken.
bool inMemory(const Function& f, const Value& v) {
    return v.kind == ValueKind::Global || v.kind == ValueKind::StackObject
        || (v.isTemp() && f.temps[v.id].addressTaken);
}

bool isRegister(const Function& f, const Value& v) { return v.isTemp() && !f.temps[v.id].addressTaken; }

Value newTemp(Function& f, Size size, const std::string& name = {}) {
    TempInfo info{};
    info.size = size;
    info.name = name;
    f.temps.push_back(info);
    return Value::makeTemp((uint32_t)f.temps.size() - 1, size);
}

bool isFloatOp(Op op) {
    return op == Op::FAdd || op == Op::FSub || op == Op::FMul || op == Op::FDiv || op == Op::FCompare
        || op == Op::FNegate || op == Op::FloatToInt || op == Op::FloatConvert;
}

// No effect but writing dst, and no way to stop the program.
bool isPure(const Instruction& in) {
    switch (in.op) {
    case Op::Jump: case Op::JumpIfZero: case Op::JumpIfNotZero: case Op::Label:
    case Op::Call: case Op::Return: case Op::Store:
        return false;
    case Op::Div: case Op::Mod:
        return in.b.isConstant() && signExtended(in.b.constant, in.b.size) != 0
            && signExtended(in.b.constant, in.b.size) != -1;
    case Op::UDiv: case Op::UMod:
        return in.b.isConstant() && zeroExtended(in.b.constant, in.b.size) != 0;
    default:
        return true;
    }
}

bool isCommutative(Op op) {
    return op == Op::Add || op == Op::Mul || op == Op::BitAnd || op == Op::BitOr || op == Op::BitXor;
}

Cond inverse(Cond cond) {
    switch (cond) {
    case Cond::Equal:        return Cond::NotEqual;
    case Cond::NotEqual:     return Cond::Equal;
    case Cond::Less:         return Cond::GreaterEqual;
    case Cond::LessEqual:    return Cond::Greater;
    case Cond::Greater:      return Cond::LessEqual;
    case Cond::GreaterEqual: return Cond::Less;
    case Cond::Below:        return Cond::AboveEqual;
    case Cond::BelowEqual:   return Cond::Above;
    case Cond::Above:        return Cond::BelowEqual;
    case Cond::AboveEqual:   return Cond::Below;
    }
    return cond;
}

// b <mirrored> a is a <cond> b.
Cond mirrored(Cond cond) {
    switch (cond) {
    case Cond::Less:         return Cond::Greater;
    case Cond::LessEqual:    return Cond::GreaterEqual;
    case Cond::Greater:      return Cond::Less;
    case Cond::GreaterEqual: return Cond::LessEqual;
    case Cond::Below:        return Cond::Above;
    case Cond::BelowEqual:   return Cond::AboveEqual;
    case Cond::Above:        return Cond::Below;
    case Cond::AboveEqual:   return Cond::BelowEqual;
    default:                 return cond;
    }
}

bool holds(Cond cond, int64_t a, int64_t b, Size size) {
    int64_t x = signExtended(a, size), y = signExtended(b, size);
    uint64_t ux = zeroExtended(a, size), uy = zeroExtended(b, size);
    switch (cond) {
    case Cond::Equal:        return x == y;
    case Cond::NotEqual:     return x != y;
    case Cond::Less:         return x < y;
    case Cond::LessEqual:    return x <= y;
    case Cond::Greater:      return x > y;
    case Cond::GreaterEqual: return x >= y;
    case Cond::Below:        return ux < uy;
    case Cond::BelowEqual:   return ux <= uy;
    case Cond::Above:        return ux > uy;
    case Cond::AboveEqual:   return ux >= uy;
    }
    return false;
}

// A temp must live in memory only while an AddressOf names it.
void updateAddressTaken(Function& f) {
    for (auto& temp : f.temps) temp.addressTaken = false;
    for (const auto& in : f.body)
        if (in.op == Op::AddressOf && in.a.isTemp()) f.temps[in.a.id].addressTaken = true;
}

// single[t]: t is in a register, has exactly one definition (or is a
// parameter never written), and that definition is on every path to each
// use. Such a temp keeps its value wherever its definition dominates.
std::vector<bool> singleDefinitions(const Function& f, const FlowGraph& flow) {
    std::vector<int> count(f.temps.size(), 0);
    std::vector<size_t> where(f.temps.size(), FlowGraph::None);
    for (size_t i = 0; i < f.body.size(); i++)
        forEachDefinition(f.body[i], [&](uint32_t t) { count[t]++; where[t] = i; });
    std::vector<bool> parameter(f.temps.size(), false);
    for (const auto& p : f.params) parameter[p.id] = true;

    std::vector<bool> single(f.temps.size());
    for (size_t t = 0; t < f.temps.size(); t++)
        single[t] = !f.temps[t].addressTaken && count[t] == (parameter[t] ? 0 : 1);
    for (size_t i = 0; i < f.body.size(); i++)
        forEachRead(f.body[i], [&](const Value& v) {
            if (!v.isTemp() || !single[v.id] || parameter[v.id]) return;
            size_t def = where[v.id], from = flow.blockOf[def], to = flow.blockOf[i];
            if (from == to ? def >= i : !flow.dominates(from, to)) single[v.id] = false;
        });
    return single;
}

// -- Control flow -------------------------------------------------------------

bool simplifyFlow(Function& f) {
    bool any = false;
    for (int round = 0; round < 20; round++) {
        bool changed = false;
        auto& body = f.body;

        // Branches on constants.
        std::vector<Instruction> next;
        next.reserve(body.size());
        for (auto& in : body) {
            if (isBranch(in.op) && in.a.isConstant()) {
                changed = true;
                bool taken = (signExtended(in.a.constant, in.a.size) == 0) == (in.op == Op::JumpIfZero);
                if (taken) next.push_back(makeJump(Op::Jump, in.label, in.line));
                continue;
            }
            next.push_back(std::move(in));
        }
        body = std::move(next);

        // Where a label really leads: labels next to each other are one, and
        // a label followed by a jump is that jump's target.
        std::unordered_map<std::string, std::string> leads;
        for (size_t i = 0; i < body.size(); i++) {
            if (body[i].op != Op::Label) continue;
            size_t k = i + 1;
            while (k < body.size() && body[k].op == Op::Label) k++;
            if (k < body.size() && body[k].op == Op::Jump) leads[body[i].label] = body[k].label;
            else if (k > i + 1) leads[body[i].label] = body[k - 1].label;
        }
        for (auto& in : body) {
            if (in.op != Op::Jump && !isBranch(in.op)) continue;
            for (int hops = 0; hops < 16; hops++) {
                auto it = leads.find(in.label);
                if (it == leads.end() || it->second == in.label) break;
                in.label = it->second;
                changed = true;
            }
        }

        // Unreachable blocks.
        FlowGraph flow(f);
        next.clear();
        for (size_t b = 0; b < flow.blocks.size(); b++) {
            if (!flow.reachable(b)) { changed = true; continue; }
            for (size_t i = flow.blocks[b].first; i < flow.blocks[b].last; i++)
                next.push_back(std::move(body[i]));
        }
        body = std::move(next);

        // `if c goto A; goto B; A:` is `if !c goto B; A:`. Jumps to the next
        // instruction do nothing.
        next.clear();
        auto labelledHere = [&](size_t i, const std::string& label) {
            for (; i < body.size() && body[i].op == Op::Label; i++)
                if (body[i].label == label) return true;
            return false;
        };
        for (size_t i = 0; i < body.size(); i++) {
            auto& in = body[i];
            if (isBranch(in.op) && i + 1 < body.size() && body[i + 1].op == Op::Jump
                && labelledHere(i + 2, in.label)) {
                in.op = in.op == Op::JumpIfZero ? Op::JumpIfNotZero : Op::JumpIfZero;
                in.label = body[i + 1].label;
                next.push_back(std::move(in));
                i++;
                changed = true;
                continue;
            }
            if ((in.op == Op::Jump || isBranch(in.op)) && labelledHere(i + 1, in.label)) {
                changed = true;
                continue;
            }
            next.push_back(std::move(in));
        }
        body = std::move(next);

        // Labels nothing jumps to.
        std::unordered_set<std::string> used;
        for (const auto& in : body)
            if (in.op == Op::Jump || isBranch(in.op)) used.insert(in.label);
        size_t before = body.size();
        std::erase_if(body, [&](const Instruction& in) { return in.op == Op::Label && !used.count(in.label); });
        changed |= body.size() != before;

        if (!changed) break;
        any = true;
    }
    return any;
}

// -- Unused results -----------------------------------------------------------

bool removeDeadCode(Function& f) {
    updateAddressTaken(f);
    // Stack objects somebody can read: directly, or through their address.
    std::vector<bool> objectRead(f.stackObjects.size(), false);
    for (const auto& in : f.body) {
        forEachRead(in, [&](const Value& v) { if (v.kind == ValueKind::StackObject) objectRead[v.id] = true; });
        if (in.op == Op::AddressOf && in.a.kind == ValueKind::StackObject) objectRead[in.a.id] = true;
    }

    FlowGraph flow(f);
    auto liveOut = blockLiveOut(f, flow);
    std::vector<bool> keep(f.body.size(), true);
    bool changed = false;
    for (size_t b = 0; b < flow.blocks.size(); b++) {
        TempSet live = liveOut[b];
        for (size_t i = flow.blocks[b].last; i-- > flow.blocks[b].first;) {
            Instruction& in = f.body[i];
            auto unused = [&](const Value& v) { return isRegister(f, v) && !live.contains(v.id); };
            if (in.op == Op::Call) {
                if (in.dst && !in.dst2 && unused(in.dst)) { in.dst = {}; in.floatResult = false; changed = true; }
            } else if (isPure(in)) {
                bool dead = unused(in.dst)
                         || (in.dst.kind == ValueKind::StackObject && !objectRead[in.dst.id])
                         || (in.op == Op::Copy && in.a == in.dst);
                if (dead) {
                    keep[i] = false;
                    changed = true;
                    continue;
                }
            }
            stepBack(in, live);
        }
    }
    if (!changed) return false;
    std::vector<Instruction> body;
    body.reserve(f.body.size());
    for (size_t i = 0; i < f.body.size(); i++)
        if (keep[i]) body.push_back(std::move(f.body[i]));
    f.body = std::move(body);
    updateAddressTaken(f);
    return true;
}

// -- Splitting local objects --------------------------------------------------

// A stack object whose address is never taken, and whose accesses fall into
// separate pieces (its fields), becomes one temp per piece.
bool splitObjects(Function& f) {
    struct Piece { int64_t offset; Size size; };
    std::vector<bool> split(f.stackObjects.size(), true);
    std::vector<std::vector<Piece>> pieces(f.stackObjects.size());
    auto overlap = [](int64_t a, int64_t aBytes, int64_t b, int64_t bBytes) {
        return a < b + bBytes && b < a + aBytes;
    };
    auto constantStore = [](const Instruction& in) {
        return in.op == Op::Copy && in.dst.kind == ValueKind::StackObject && in.a.isConstant();
    };
    // Adds an access to its object's pieces; false if it overlaps another.
    auto add = [&](const Value& v) {
        auto& list = pieces[v.id];
        for (const Piece& p : list) {
            if (p.offset == v.offset && p.size == v.size) return true;
            if (overlap(p.offset, (int64_t)p.size, v.offset, (int64_t)v.size)) return false;
        }
        list.push_back({v.offset, v.size});
        return list.size() <= 32;
    };
    auto visit = [&](const Value& v) {
        if (v.kind == ValueKind::StackObject && split[v.id] && !add(v)) split[v.id] = false;
    };
    bool found = false;
    for (const auto& in : f.body) {
        if (in.op == Op::AddressOf && in.a.kind == ValueKind::StackObject) split[in.a.id] = false;
        forEachRead(in, visit);
        if (!constantStore(in)) visit(in.dst);
        visit(in.dst2);
        found |= in.dst.kind == ValueKind::StackObject;
    }
    if (!found) return false;
    // Storing a constant may cover several pieces (zero-filling 8 bytes at a
    // time), but not part of one.
    for (const auto& in : f.body) {
        if (!constantStore(in) || !split[in.dst.id]) continue;
        int64_t first = in.dst.offset, end = first + (int64_t)in.dst.size;
        bool covers = false;
        for (const Piece& p : pieces[in.dst.id]) {
            if (!overlap(p.offset, (int64_t)p.size, first, (int64_t)in.dst.size)) continue;
            covers = true;
            if (p.offset < first || p.offset + (int64_t)p.size > end) split[in.dst.id] = false;
        }
        if (!covers && split[in.dst.id]) split[in.dst.id] = add(in.dst);
    }

    std::map<std::pair<uint32_t, int64_t>, Value> temps;
    for (uint32_t o = 0; o < f.stackObjects.size(); o++) {
        if (!split[o]) continue;
        std::string name = o < f.stackObjectInfo.size() ? f.stackObjectInfo[o].name : std::string();
        for (const Piece& p : pieces[o])
            temps[{o, p.offset}] = newTemp(f, p.size, name.empty() ? name : name + "." + std::to_string(p.offset));
    }
    if (temps.empty()) return false;

    auto replace = [&](Value& v) {
        if (v.kind == ValueKind::StackObject && split[v.id]) v = temps.at({v.id, v.offset});
    };
    std::vector<Instruction> body;
    for (auto& in : f.body) {
        if (constantStore(in) && split[in.dst.id]) {
            for (const Piece& p : pieces[in.dst.id]) {
                int64_t shift = p.offset - in.dst.offset;
                if (shift < 0 || shift >= (int64_t)in.dst.size) continue;
                body.push_back(makeCopy(temps.at({in.dst.id, p.offset}),
                                        constant(in.a.constant >> (8 * shift), p.size), in.line));
            }
            continue;
        }
        forEachRead(in, replace);
        replace(in.dst);
        replace(in.dst2);
        body.push_back(std::move(in));
    }
    f.body = std::move(body);
    return true;
}

// -- Values -------------------------------------------------------------------

// Walks the blocks from the entry, tracking what is known about each temp and
// each piece of memory, and rewrites instructions with it.
class Values {
public:
    Values(Function& f, Labels& labels) : f{ f }, labels{ labels } {}
    bool run();

private:
    struct Expression {
        Op op;
        Cond cond;
        Value a, b;
        std::string label;
        Value result;    // a temp holding its value
        size_t block;
    };
    // The memory at `place` (direct), or at place + index * scale + disp.
    struct Address {
        Value place;
        bool pointer{ false };
        Value index;
        int64_t scale{ 1 };
        int64_t disp{ 0 };
        Size size{ Size::QWord };
        bool operator==(const Address&) const = default;
    };
    struct Known { Address address; Value value; };
    struct State {
        std::unordered_map<uint32_t, Value> copies; // temp -> a constant or another temp
        std::vector<Expression> expressions;
        std::vector<Known> memory;
    };
    // A block that only tests a value: `label: if a == 0 goto taken` and then
    // `otherwise:`.
    struct Test { Op op; Value a; std::string taken, otherwise; };

    void labelTests();
    void learn(const Value& a, bool nonZero);
    void process(Instruction& in);
    void fold(Instruction& in);
    void foldFloat(Instruction& in);
    void foldAddress(Instruction& in);
    std::string follow(const std::string& label);
    void finishBlock(std::vector<Instruction>& out, const std::string& nextLabel);

    const Expression* definition(const Value& v) const {
        if (!v.isTemp()) return nullptr;
        for (size_t k = s.expressions.size(); k-- > 0;)
            if (s.expressions[k].result.id == v.id) return &s.expressions[k];
        return nullptr;
    }
    void forget(uint32_t t);
    void write(const Address& address);
    void forgetCallEffects();
    bool mayAlias(const Address& a, const Address& b) const;
    bool escapes(const Value& place) const;
    Address addressOf(const Instruction& in, Size size) const;
    Address direct(const Value& v) const { return {v, false, {}, 1, 0, v.size}; }
    const Value* known(const Address& address) const {
        for (const auto& entry : s.memory)
            if (entry.address == address) return &entry.value;
        return nullptr;
    }
    void remember(const Address& address, const Value& value) {
        // A pointer that is itself in memory may change unnoticed.
        if (address.pointer && (!isRegister(f, address.place) || (address.index && !isRegister(f, address.index))))
            return;
        if (value.isConstant() || isRegister(f, value)) s.memory.push_back({address, value});
    }

    void become(Instruction& in, Value a) { // in: dst = a
        a.size = in.dst.size;
        in.op = Op::Copy;
        in.a = std::move(a);
        in.b = {};
        in.index = {};
        in.scale = 1;
        in.disp = 0;
        in.label.clear();
        changed = true;
    }

    Function& f;
    Labels& labels;
    State s;
    std::vector<bool> single;
    std::vector<bool> objectEscapes;
    std::unordered_map<std::string, Test> tests;
    std::vector<Instruction> extra; // to go before the current instruction
    size_t currentBlock{ 0 };
    bool changed{ false };
};

bool Values::escapes(const Value& place) const {
    if (place.kind == ValueKind::StackObject) return objectEscapes[place.id];
    return true; // globals and address-taken variables
}

bool Values::mayAlias(const Address& a, const Address& b) const {
    auto apart = [&](int64_t x, int64_t y) {
        return x + (int64_t)a.size <= y || y + (int64_t)b.size <= x;
    };
    if (a.pointer != b.pointer) return escapes(a.pointer ? b.place : a.place);
    if (a.pointer)
        return !(a.place == b.place && a.index == b.index && a.scale == b.scale && apart(a.disp, b.disp));
    if (a.place.kind != b.place.kind) return false;
    if (a.place.kind == ValueKind::Global) return a.place.symbol == b.place.symbol;
    if (a.place.id != b.place.id) return false;
    return a.place.kind != ValueKind::StackObject || !apart(a.place.offset, b.place.offset);
}

void Values::write(const Address& address) {
    std::erase_if(s.memory, [&](const Known& k) { return mayAlias(k.address, address); });
}

void Values::forgetCallEffects() {
    std::erase_if(s.memory, [&](const Known& k) { return k.address.pointer || escapes(k.address.place); });
}

// `t` is about to be written.
void Values::forget(uint32_t t) {
    auto is = [&](const Value& v) { return v.isTemp() && v.id == t; };
    s.copies.erase(t);
    if (single[t]) return; // nothing seen so far can mention it
    std::erase_if(s.copies, [&](const auto& entry) { return is(entry.second); });
    std::erase_if(s.expressions, [&](const Expression& e) { return is(e.a) || is(e.b) || is(e.result); });
    std::erase_if(s.memory, [&](const Known& k) {
        return is(k.value) || (k.address.pointer && (is(k.address.place) || is(k.address.index)));
    });
}

// The address of a Load / Store; `p + 8` counts as p with an offset, so two
// fields of one object are seen to be apart.
Values::Address Values::addressOf(const Instruction& in, Size size) const {
    Address address{in.a, true, in.index, in.scale, in.disp, size};
    for (int depth = 0; depth < 4; depth++) {
        const Expression* e = definition(address.place);
        if (!e || e->op != Op::Add || !e->b.isConstant() || !e->a.isTemp()) break;
        address.disp += e->b.constant;
        address.place = e->a;
    }
    return address;
}

// After a branch: `a` is known to be zero, or not to be.
void Values::learn(const Value& a, bool nonZero) {
    if (!isRegister(f, a)) return;
    const Expression* e = definition(a);
    bool boolean = e && (e->op == Op::Compare || e->op == Op::FCompare || e->op == Op::LogicalNot);
    if (e && e->op == Op::Compare && e->cond == (nonZero ? Cond::Equal : Cond::NotEqual)
        && isRegister(f, e->a) && e->b.isConstant())
        s.copies[e->a.id] = e->b;
    if (e && e->op == Op::LogicalNot && nonZero && isRegister(f, e->a))
        s.copies[e->a.id] = constant(0, e->a.size);
    if (!nonZero) s.copies[a.id] = constant(0, a.size);
    else if (boolean) s.copies[a.id] = constant(1, a.size);
}

// Makes sure the code after every test-only block has a label to jump to.
void Values::labelTests() {
    std::vector<Instruction> body;
    body.reserve(f.body.size());
    for (size_t i = 0; i < f.body.size(); i++) {
        bool test = i > 0 && i + 1 < f.body.size() && isBranch(f.body[i].op) && f.body[i - 1].op == Op::Label && f.body[i].a.isTemp();
        body.push_back(f.body[i]);
        if (!test) continue;
        const Instruction& branch = f.body[i];
        bool labelled = i + 1 < f.body.size() && f.body[i + 1].op == Op::Label;
        std::string otherwise = labelled ? f.body[i + 1].label : labels.next();
        if (!labelled) body.push_back(makeJump(Op::Label, otherwise, 0));
        // body[size - 1 or - 2] is the branch; the label before it names the block.
        tests[body[body.size() - (labelled ? 2 : 3)].label] = {branch.op, branch.a, branch.label, otherwise};
    }
    f.body = std::move(body);
}

// Where jumping to `label` ends up, given what is known now: a block that
// only tests a known value is skipped.
std::string Values::follow(const std::string& label) {
    std::string at = label;
    for (int hops = 0; hops < 8; hops++) {
        auto test = tests.find(at);
        if (test == tests.end()) break;
        auto value = s.copies.find(test->second.a.id);
        if (value == s.copies.end() || !value->second.isConstant()) break;
        bool zero = signExtended(value->second.constant, value->second.size) == 0;
        at = zero == (test->second.op == Op::JumpIfZero) ? test->second.taken : test->second.otherwise;
    }
    if (at != label) changed = true;
    return at;
}

bool Values::run() {
    updateAddressTaken(f);
    labelTests();
    FlowGraph flow(f);
    if (flow.blocks.empty()) return false;
    single = singleDefinitions(f, flow);
    objectEscapes.assign(f.stackObjects.size(), false);
    for (const auto& in : f.body)
        if (in.op == Op::AddressOf && in.a.kind == ValueKind::StackObject) objectEscapes[in.a.id] = true;

    // States are kept until every block they flow into has been processed.
    std::vector<std::unique_ptr<State>> after(flow.blocks.size());
    std::vector<size_t> pending(flow.blocks.size(), 0);
    for (size_t b : flow.order)
        if (b != 0) pending[flow.dominator[b]]++;

    std::vector<std::vector<Instruction>> output(flow.blocks.size());
    for (size_t b : flow.order) {
        const Block& block = flow.blocks[b];
        currentBlock = b;
        s = State{};
        if (b != 0) {
            size_t from = flow.dominator[b];
            s = *after[from];
            if (--pending[from] == 0) after[from].reset();
            if (block.predecessors.size() == 1) {
                // Entered only from `from`: also what its branch tells.
                const Instruction& end = output[from].back();
                if (isBranch(end.op) && flow.blocks[from].successors.size() == 2)
                    learn(end.a, (flow.blocks[from].successors[1] == b) == (end.op == Op::JumpIfNotZero));
            } else {
                // Other paths lead here too: only facts about values that
                // can't have changed on the way still hold.
                auto stable = [&](const Value& v) { return !v.isTemp() || single[v.id]; };
                s.memory.clear();
                std::erase_if(s.copies, [&](const auto& c) { return !single[c.first] || !stable(c.second); });
                std::erase_if(s.expressions, [&](const Expression& e) {
                    return !stable(e.a) || !stable(e.b) || !stable(e.result);
                });
            }
        }
        auto& out = output[b];
        for (size_t i = block.first; i < block.last; i++) {
            Instruction in = f.body[i];
            process(in);
            for (auto& before : extra) out.push_back(std::move(before));
            extra.clear();
            out.push_back(std::move(in));
        }
        std::string nextLabel;
        if (b + 1 < flow.blocks.size() && f.body[flow.blocks[b + 1].first].op == Op::Label)
            nextLabel = f.body[flow.blocks[b + 1].first].label;
        finishBlock(out, nextLabel);
        if (pending[b]) after[b] = std::make_unique<State>(std::move(s));
    }

    std::vector<Instruction> body;
    for (size_t b = 0; b < flow.blocks.size(); b++)
        for (auto& in : output[b]) body.push_back(std::move(in));
    f.body = std::move(body);
    return changed;
}

// Sends the jumps at the end of a block past tests whose outcome is known.
void Values::finishBlock(std::vector<Instruction>& out, const std::string& nextLabel) {
    Instruction& end = out.back();
    uint32_t line = end.line;
    if (end.op == Op::Jump) {
        end.label = follow(end.label);
        return;
    }
    if (isBranch(end.op) && end.a.isTemp()) {
        State saved = tests.count(end.label) || tests.count(nextLabel) ? s : State{};
        if (tests.count(end.label)) {
            learn(end.a, end.op == Op::JumpIfNotZero);
            std::string to = follow(end.label);
            s = saved;
            end.label = to;
        }
        if (tests.count(nextLabel)) {
            Value a = end.a;
            learn(a, end.op == Op::JumpIfZero);
            std::string to = follow(nextLabel);
            s = std::move(saved);
            if (to != nextLabel) out.push_back(makeJump(Op::Jump, to, line));
        }
        return;
    }
    if (isBranch(end.op) || endsPath(end) || nextLabel.empty()) return;
    std::string to = follow(nextLabel);
    if (to != nextLabel) out.push_back(makeJump(Op::Jump, to, line));
}

void Values::process(Instruction& in) {
    if (in.op == Op::Label || in.op == Op::Jump) return;

    // Read constants and originals instead of copies, and registers instead
    // of memory whose content is known.
    const bool access = in.op == Op::Load || in.op == Op::Store;
    size_t position = 0;
    forEachRead(in, [&](Value& v) {
        bool base = access && position++ == 0;
        if (v.isConstant()) {
            v.constant = signExtended(v.constant, v.size);
        } else if (isRegister(f, v)) {
            auto copy = s.copies.find(v.id);
            if (copy == s.copies.end() || (base && copy->second.isConstant())) return;
            v = copy->second;
            changed = true;
        } else if (v) {
            if (const Value* value = known(direct(v)); value && !(base && value->isConstant())) {
                v = Value(*value);
                changed = true;
            }
        }
    });

    if (isBranch(in.op)) {
        // `if !x`, `if x == 0` and `if x != 0` test x itself.
        for (int depth = 0; depth < 4; depth++) {
            const Expression* e = definition(in.a);
            if (!e) break;
            bool flips = e->op == Op::LogicalNot || (e->op == Op::Compare && e->cond == Cond::Equal);
            bool tests = e->op == Op::LogicalNot
                      || (e->op == Op::Compare && (e->cond == Cond::Equal || e->cond == Cond::NotEqual)
                          && e->b.isConstant() && e->b.constant == 0);
            if (!tests) break;
            if (flips) in.op = in.op == Op::JumpIfZero ? Op::JumpIfNotZero : Op::JumpIfZero;
            in.a = e->a;
            changed = true;
        }
        return;
    }
    if (in.op == Op::Return) return;

    if (access) {
        foldAddress(in);
        if (in.op == Op::Store) {
            Address address = addressOf(in, in.b.size);
            write(address);
            remember(address, in.b);
            return;
        }
    }
    if (in.op == Op::Load) {
        Address address = addressOf(in, in.dst.size);
        if (const Value* value = known(address)) {
            become(in, *value);
        } else {
            if (isRegister(f, in.dst)) {
                forget(in.dst.id);
                bool own = address.place == in.dst || address.index == in.dst;
                if (!own) remember(address, in.dst);
            } else {
                write(direct(in.dst));
            }
            return;
        }
    }
    if (in.op == Op::Call) {
        forgetCallEffects();
        for (const Value* v : {&in.dst, &in.dst2}) {
            if (isRegister(f, *v)) forget(v->id);
            else if (*v) write(direct(*v));
        }
        return;
    }

    if (in.op != Op::Copy) fold(in);

    if (in.op == Op::Copy) {
        if (in.a.isConstant()) in.a = constant(in.a.constant, in.dst.size);
        Value a = in.a;
        if (isRegister(f, in.dst)) {
            if (a == in.dst) return;
            forget(in.dst.id);
            if (a.isConstant() || isRegister(f, a)) s.copies[in.dst.id] = a;
            else remember(direct(a), in.dst);
        } else {
            write(direct(in.dst));
            remember(direct(in.dst), a);
        }
        return;
    }

    // A pure operation: reuse an earlier result, or remember this one.
    if (!isRegister(f, in.dst)) {
        if (in.dst) write(direct(in.dst));
        return;
    }
    bool readsMemory = (in.a && !in.a.isConstant() && in.op != Op::AddressOf && inMemory(f, in.a))
                    || inMemory(f, in.b);
    const bool address = in.op == Op::AddressOf || in.op == Op::StringAddress;
    if (!readsMemory)
        for (const auto& e : s.expressions)
            if (e.op == in.op && e.cond == in.cond && e.label == in.label
                && ((e.a == in.a && e.b == in.b) || (isCommutative(in.op) && e.a == in.b && e.b == in.a))
                && e.result.size == in.dst.size && !(e.result == in.dst)
                // Addresses are cheap to compute again; keeping one alive
                // over a long stretch costs a register.
                && (!address || e.block == currentBlock)) {
                Value result = e.result;
                become(in, result);
                forget(in.dst.id);
                s.copies[in.dst.id] = result;
                return;
            }
    forget(in.dst.id);
    if (readsMemory || in.a == in.dst || in.b == in.dst) return;
    if (s.expressions.size() >= 256) s.expressions.erase(s.expressions.begin(), s.expressions.begin() + 64);
    s.expressions.push_back({in.op, in.cond, in.a, in.b, in.label, in.dst, currentBlock});
}

// A Load / Store through the known address of a local, a global or a stack
// object becomes a direct access.
void Values::foldAddress(Instruction& in) {
    if (in.index) return;
    const Expression* e = definition(in.a);
    if (!e || e->op != Op::AddressOf) return;
    Size size = in.op == Op::Load ? in.dst.size : in.b.size;
    Value place = e->a;
    if (place.kind == ValueKind::StackObject) {
        place.offset += in.disp;
        if (place.offset < 0 || place.offset + (int64_t)size > f.stackObjects[place.id]) return;
        place.size = size;
    } else if (in.disp != 0) {
        return;
    } else if (place.kind == ValueKind::Global) {
        place.size = size;
    } else if (place.size != size) {
        return;
    }
    if (in.op == Op::Store) {
        // From here on an ordinary copy into memory.
        Value value = in.b;
        in.dst = place;
        become(in, value);
    } else {
        become(in, place);
    }
}

void Values::fold(Instruction& in) {
    const Size size = in.dst.size;
    auto isConst = [](const Value& v, int64_t value) { return v.isConstant() && v.constant == value; };

    if (isFloatOp(in.op) || in.op == Op::IntToFloat) return foldFloat(in);
    if (isCommutative(in.op) && in.a.isConstant() && !in.b.isConstant()) std::swap(in.a, in.b);
    if (in.op == Op::Compare && in.a.isConstant() && !in.b.isConstant()) {
        std::swap(in.a, in.b);
        in.cond = mirrored(in.cond);
    }
    const Value a = in.a, b = in.b;
    const bool constants = a.isConstant() && (b.isConstant() || !b);
    const Expression* e = definition(a);

    switch (in.op) {
    case Op::SignExtend:
        if (constants) return become(in, constant(a.constant, a.size));
        if (e && (e->op == Op::SignExtend || (e->op == Op::ZeroExtend && (int)e->a.size < (int)a.size))) {
            in.op = e->op;
            in.a = e->a;
            changed = true;
        }
        return;
    case Op::ZeroExtend:
        if (constants) return become(in, constant((int64_t)zeroExtended(a.constant, a.size), size));
        if (e && e->op == Op::ZeroExtend) { in.a = e->a; changed = true; }
        return;
    case Op::Truncate:
        if (constants) return become(in, constant(a.constant, size));
        if (e && (e->op == Op::SignExtend || e->op == Op::ZeroExtend) && isRegister(f, e->a)) {
            if (e->a.size == size) return become(in, e->a);
            if ((int)e->a.size > (int)size) { in.a = e->a; changed = true; }
        }
        return;
    case Op::Negate:
        if (constants) become(in, constant((int64_t)(0 - (uint64_t)a.constant), size));
        return;
    case Op::BitNot:
        if (constants) become(in, constant(~a.constant, size));
        return;
    case Op::LogicalNot:
        if (constants) return become(in, constant(a.constant == 0, size));
        if (e && e->op == Op::Compare) { // !(x < y) is x >= y
            in.op = Op::Compare;
            in.cond = inverse(e->cond);
            in.b = e->b;
            in.a = e->a;
            changed = true;
        }
        return;
    case Op::Compare: {
        if (constants) return become(in, constant(holds(in.cond, a.constant, b.constant, a.size), size));
        if (a == b && isRegister(f, a)) return become(in, constant(holds(in.cond, 0, 0, a.size), size));
        if (isConst(b, 0) && in.cond == Cond::Below) return become(in, constant(0, size));
        if (isConst(b, 0) && in.cond == Cond::AboveEqual) return become(in, constant(1, size));
        // x % 8 == 0 only looks at the low bits, whatever x's sign.
        if (e && e->op == Op::Mod && isConst(b, 0) && e->b.isConstant() && isRegister(f, e->a)
            && (in.cond == Cond::Equal || in.cond == Cond::NotEqual)) {
            uint64_t divisor = e->b.constant < 0 ? 0 - (uint64_t)e->b.constant : (uint64_t)e->b.constant;
            if (std::has_single_bit(divisor) && divisor <= uint64_t(1) << 30) {
                Instruction low{};
                low.op = Op::BitAnd;
                low.dst = newTemp(f, a.size);
                low.a = e->a;
                low.b = constant((int64_t)divisor - 1, a.size);
                low.line = in.line;
                in.a = low.dst;
                single.push_back(false); // it is, but nothing needs to know yet
                extra.push_back(std::move(low));
                changed = true;
                return;
            }
        }
        // (x < y) == 0 is x >= y; (x < y) != 0 is x < y.
        if (e && e->op == Op::Compare && isConst(b, 0)
            && (in.cond == Cond::Equal || in.cond == Cond::NotEqual)) {
            in.cond = in.cond == Cond::Equal ? inverse(e->cond) : e->cond;
            in.b = e->b;
            in.a = e->a;
            changed = true;
        }
        return;
    }
    case Op::Add:
    case Op::Sub: {
        if (constants) {
            uint64_t x = (uint64_t)a.constant, y = (uint64_t)b.constant;
            return become(in, constant((int64_t)(in.op == Op::Add ? x + y : x - y), size));
        }
        if (in.op == Op::Sub && a == b && isRegister(f, a)) return become(in, constant(0, size));
        if (!b.isConstant()) return;
        if (in.op == Op::Sub) { // always an addition
            in.op = Op::Add;
            in.b = constant((int64_t)(0 - (uint64_t)b.constant), size);
            changed = true;
        }
        if (in.b.constant == 0) return become(in, a);
        if (e && e->op == Op::Add && e->b.isConstant()) { // (x + 1) + 2
            in.b = constant((int64_t)((uint64_t)in.b.constant + (uint64_t)e->b.constant), size);
            in.a = e->a;
            changed = true;
            if (in.b.constant == 0) return become(in, in.a);
        } else if (e && e->op == Op::AddressOf && e->a.kind == ValueKind::StackObject) {
            // &object + 8 is the address of its part at 8.
            int64_t offset = e->a.offset + in.b.constant;
            if (offset < 0 || offset > f.stackObjects[e->a.id]) return;
            in.op = Op::AddressOf;
            in.a = e->a;
            in.a.offset = offset;
            in.b = {};
            changed = true;
        }
        return;
    }
    case Op::Mul: {
        if (constants) return become(in, constant((int64_t)((uint64_t)a.constant * (uint64_t)b.constant), size));
        if (!b.isConstant()) return;
        if (b.constant == 0) return become(in, constant(0, size));
        if (b.constant == 1) return become(in, a);
        if (e && e->op == Op::Mul && e->b.isConstant()) {
            in.b = constant((int64_t)((uint64_t)b.constant * (uint64_t)e->b.constant), size);
            in.a = e->a;
            changed = true;
        }
        uint64_t factor = zeroExtended(in.b.constant, size);
        if (std::has_single_bit(factor)) {
            in.op = Op::ShiftLeft;
            in.b = constant(std::countr_zero(factor), size);
            changed = true;
        }
        return;
    }
    case Op::Div:
    case Op::Mod: {
        if (isConst(b, 1)) return become(in, in.op == Op::Div ? a : constant(0, size));
        if (!constants || b.constant == 0 || b.constant == -1) return;
        return become(in, constant(in.op == Op::Div ? a.constant / b.constant : a.constant % b.constant, size));
    }
    case Op::UDiv:
    case Op::UMod: {
        if (!b.isConstant() || b.constant == 0) return;
        uint64_t divisor = zeroExtended(b.constant, size);
        if (constants) {
            uint64_t x = zeroExtended(a.constant, size);
            return become(in, constant((int64_t)(in.op == Op::UDiv ? x / divisor : x % divisor), size));
        }
        if (!std::has_single_bit(divisor)) return;
        if (in.op == Op::UDiv) {
            in.op = Op::UShiftRight;
            in.b = constant(std::countr_zero(divisor), size);
        } else {
            in.op = Op::BitAnd;
            in.b = constant((int64_t)(divisor - 1), size);
        }
        changed = true;
        return fold(in);
    }
    case Op::BitAnd:
        if (constants) return become(in, constant(a.constant & b.constant, size));
        if (isConst(b, 0)) return become(in, constant(0, size));
        if (isConst(b, -1) || (a == b && isRegister(f, a))) return become(in, a);
        return;
    case Op::BitOr:
        if (constants) return become(in, constant(a.constant | b.constant, size));
        if (isConst(b, -1)) return become(in, constant(-1, size));
        if (isConst(b, 0) || (a == b && isRegister(f, a))) return become(in, a);
        return;
    case Op::BitXor:
        if (constants) return become(in, constant(a.constant ^ b.constant, size));
        if (isConst(b, 0)) return become(in, a);
        if (a == b && isRegister(f, a)) return become(in, constant(0, size));
        return;
    case Op::ShiftLeft:
    case Op::ShiftRight:
    case Op::UShiftRight: {
        if (isConst(a, 0)) return become(in, constant(0, size));
        if (!b.isConstant()) return;
        int64_t count = b.constant & (size == Size::QWord ? 63 : 31);
        if (count == 0) return become(in, a);
        if (!constants) return;
        int64_t value = in.op == Op::ShiftLeft ? (int64_t)((uint64_t)a.constant << count)
                      : in.op == Op::ShiftRight ? signExtended(a.constant, size) >> count
                                                : (int64_t)(zeroExtended(a.constant, size) >> count);
        return become(in, constant(value, size));
    }
    default:
        return;
    }
}

// Floats fold with the same IEEE rounding the program would use; results that
// are NaN (whose bits may differ) or out of an integer's range are left to
// the processor.
void Values::foldFloat(Instruction& in) {
    auto number = [](const Value& v) {
        return v.size == Size::QWord ? std::bit_cast<double>(v.constant)
                                     : (double)std::bit_cast<float>((uint32_t)v.constant);
    };
    auto bits = [](double value, Size size) {
        return size == Size::QWord ? constant(std::bit_cast<int64_t>(value), size)
                                   : constant((int64_t)std::bit_cast<uint32_t>((float)value), size);
    };
    const Size size = in.dst.size;
    const Value a = in.a, b = in.b;

    if (in.op == Op::IntToFloat) {
        if (!a.isConstant()) return;
        int64_t value = signExtended(a.constant, a.size);
        // From i64 straight to float: rounding twice could differ.
        return become(in, size == Size::QWord ? bits((double)value, size)
                                              : constant((int64_t)std::bit_cast<uint32_t>((float)value), size));
    }
    if ((in.op == Op::FMul || in.op == Op::FDiv) && b.isConstant() && !a.isConstant()) {
        double y = number(b);
        if (y == 1.0) return become(in, a);
        // x / 8.0 is exactly x * 0.125 when both are powers of two.
        int exponent = 0;
        if (in.op == Op::FDiv && std::isnormal(y) && std::fabs(std::frexp(y, &exponent)) == 0.5
            && std::abs(exponent) < 120) {
            in.op = Op::FMul;
            in.b = bits(1.0 / y, size);
            changed = true;
        }
        return;
    }
    if (!a.isConstant() || (b && !b.isConstant())) return;
    double x = number(a), y = b ? number(b) : 0;
    double result = 0;
    switch (in.op) {
    // Two floats' exact f64 sum, difference, product or quotient rounds to
    // the same f32 as doing it in f32.
    case Op::FAdd: result = x + y; break;
    case Op::FSub: result = x - y; break;
    case Op::FMul: result = x * y; break;
    case Op::FDiv: result = x / y; break;
    case Op::FNegate: result = -x; break;
    case Op::FloatConvert: result = x; break;
    case Op::FloatToInt: {
        double limit = size == Size::QWord ? 9223372036854774784.0 : 2147483647.0;
        if (!(x >= -limit && x <= limit)) return;
        return become(in, constant((int64_t)x, size));
    }
    case Op::FCompare: {
        bool value = in.cond == Cond::Equal ? x == y : in.cond == Cond::NotEqual ? x != y
                   : in.cond == Cond::Less ? x < y : in.cond == Cond::LessEqual ? x <= y
                   : in.cond == Cond::Greater ? x > y : x >= y;
        return become(in, constant(value, size));
    }
    default: return;
    }
    if (std::isnan(result)) return;
    become(in, bits(result, size));
}

// -- Loops --------------------------------------------------------------------

struct Loop {
    size_t header;
    std::set<size_t> blocks; // the header included
};

// Natural loops, innermost (smallest) first.
std::vector<Loop> findLoops(const FlowGraph& flow) {
    std::map<size_t, Loop> loops;
    for (size_t b : flow.order)
        for (size_t h : flow.blocks[b].successors) {
            if (!flow.dominates(h, b)) continue;
            Loop& loop = loops[h];
            loop.header = h;
            loop.blocks.insert(h);
            std::vector<size_t> work{b};
            while (!work.empty()) {
                size_t x = work.back();
                work.pop_back();
                if (!loop.blocks.insert(x).second) continue;
                for (size_t p : flow.blocks[x].predecessors)
                    if (flow.reachable(p)) work.push_back(p);
            }
        }
    std::vector<Loop> result;
    for (auto& [header, loop] : loops) result.push_back(std::move(loop));
    std::stable_sort(result.begin(), result.end(),
                     [](const Loop& x, const Loop& y) { return x.blocks.size() < y.blocks.size(); });
    return result;
}

// `L: if !c goto End; ...; goto L; End:` tests c twice per iteration's worth
// of jumps. Copying the test to the bottom leaves one jump per iteration, and
// puts the loop's body right behind a test that it runs at least once.
bool rotateLoops(Function& f, Labels& labels) {
    bool any = false;
    std::set<std::string> done;
    for (bool changed = true; changed;) {
        changed = false;
        FlowGraph flow(f);
        auto liveOut = blockLiveOut(f, flow);
        for (const Loop& loop : findLoops(flow)) {
            const Block& header = flow.blocks[loop.header];
            const Instruction& first = f.body[header.first];
            const Instruction test = f.body[header.last - 1];
            if (first.op != Op::Label || !done.insert(first.label).second) continue;
            if (!isBranch(test.op) || header.last - header.first > 14 || header.successors.size() != 2) continue;
            // It must leave the loop by jumping and stay by falling through.
            if (loop.blocks.count(header.successors[1]) || !loop.blocks.count(header.successors[0])) continue;
            size_t bottom = SIZE_MAX;
            for (size_t b : loop.blocks) {
                size_t last = flow.blocks[b].last - 1;
                if (b != loop.header && f.body[last].op == Op::Jump && f.body[last].label == first.label)
                    bottom = bottom == SIZE_MAX ? last : std::max(bottom, last);
            }
            if (bottom == SIZE_MAX || bottom < header.last) continue;

            // The copy gets its own temps for values only the test uses.
            std::vector<int> definitions(f.temps.size(), 0);
            for (const auto& in : f.body) forEachDefinition(in, [&](uint32_t t) { definitions[t]++; });
            std::unordered_map<uint32_t, Value> renamed;
            std::vector<Instruction> copy;
            const size_t from = header.first + 1, to = header.last;
            for (size_t i = from; i < to; i++) {
                Instruction in = f.body[i];
                forEachRead(in, [&](Value& v) {
                    if (!v.isTemp()) return;
                    auto it = renamed.find(v.id);
                    if (it != renamed.end()) v = it->second;
                });
                for (Value* v : {&in.dst, &in.dst2})
                    if (v->isTemp() && definitions[v->id] == 1 && !f.temps[v->id].addressTaken
                        && !liveOut[loop.header].contains(v->id)) {
                        Value fresh = newTemp(f, v->size);
                        renamed[v->id] = fresh;
                        *v = fresh;
                    }
                copy.push_back(std::move(in));
            }
            const std::string top = first.label, body = labels.next(), again = labels.next();
            Instruction& repeat = copy.back();
            repeat.op = test.op == Op::JumpIfZero ? Op::JumpIfNotZero : Op::JumpIfZero;
            repeat.label = body;

            std::vector<Instruction> result;
            for (size_t i = 0; i < f.body.size(); i++) {
                if (i == bottom) {
                    result.push_back(makeJump(Op::Label, again, 0));
                    for (auto& in : copy) result.push_back(std::move(in));
                    result.push_back(makeJump(Op::Jump, test.label, 0));
                    continue;
                }
                Instruction in = std::move(f.body[i]);
                if (in.op == Op::Jump && in.label == top && loop.blocks.count(flow.blockOf[i])) in.label = again;
                result.push_back(std::move(in));
                if (i + 1 == to) result.push_back(makeJump(Op::Label, body, 0));
            }
            f.body = std::move(result);
            changed = any = true;
            break; // the flow graph is out of date
        }
    }
    return any;
}

// Finds where code can run once before `loop`: in front of the header's
// label. Moves `code` there; false if the loop's shape doesn't allow it.
bool insertBefore(Function& f, const FlowGraph& flow, const Loop& loop, std::vector<Instruction> code, Labels& labels) {
    const Block& header = flow.blocks[loop.header];
    if (f.body[header.first].op != Op::Label) return false;
    if (loop.header > 0 && loop.blocks.count(loop.header - 1)
        && !endsPath(f.body[flow.blocks[loop.header - 1].last - 1]))
        return false; // the loop falls into its own header
    const std::string old = f.body[header.first].label, fresh = labels.next();
    for (size_t i = 0; i < f.body.size(); i++) {
        Instruction& in = f.body[i];
        if ((in.op == Op::Jump || isBranch(in.op)) && in.label == old && !loop.blocks.count(flow.blockOf[i]))
            in.label = fresh;
    }
    code.insert(code.begin(), makeJump(Op::Label, fresh, 0));
    f.body.insert(f.body.begin() + (long)header.first, std::make_move_iterator(code.begin()),
                  std::make_move_iterator(code.end()));
    return true;
}

// Moves computations with the same result in every iteration out of loops.
bool hoistInvariants(Function& f, Labels& labels) {
    bool any = false;
    std::set<std::string> done;
    for (bool changed = true; changed;) {
        changed = false;
        updateAddressTaken(f);
        FlowGraph flow(f);
        std::vector<bool> single = singleDefinitions(f, flow);
        std::vector<bool> escapes(f.stackObjects.size(), false);
        for (const auto& in : f.body)
            if (in.op == Op::AddressOf && in.a.kind == ValueKind::StackObject) escapes[in.a.id] = true;

        for (const Loop& loop : findLoops(flow)) {
            const Block& header = flow.blocks[loop.header];
            if (f.body[header.first].op != Op::Label || !done.insert(f.body[header.first].label).second) continue;

            std::vector<bool> written(f.temps.size(), false);
            bool writesPointers = false; // stores and calls: may write anything that escapes
            std::vector<Value> writes;   // direct writes to memory
            for (size_t b : loop.blocks)
                for (size_t i = flow.blocks[b].first; i < flow.blocks[b].last; i++) {
                    const Instruction& in = f.body[i];
                    forEachDefinition(in, [&](uint32_t t) { written[t] = true; });
                    writesPointers |= in.op == Op::Store || in.op == Op::Call;
                    if (in.op != Op::Store && in.dst && inMemory(f, in.dst)) writes.push_back(in.dst);
                }
            auto unchanged = [&](const Value& v) { // a direct memory operand
                if (writesPointers && (v.kind != ValueKind::StackObject || escapes[v.id])) return false;
                for (const Value& w : writes) {
                    if (w.kind != v.kind) continue;
                    if (v.kind == ValueKind::Global ? w.symbol == v.symbol : w.id == v.id) return false;
                }
                return true;
            };
            auto invariant = [&](const Value& v) {
                if (!v || v.isConstant()) return true;
                if (inMemory(f, v)) return unchanged(v);
                return !written[v.id];
            };

            std::vector<bool> moved(f.body.size(), false);
            std::vector<Instruction> code;
            for (size_t b : flow.order) {
                if (!loop.blocks.count(b)) continue;
                for (size_t i = flow.blocks[b].first; i < flow.blocks[b].last; i++) {
                    const Instruction& in = f.body[i];
                    if (!isPure(in) || !isRegister(f, in.dst) || !single[in.dst.id]) continue;
                    // Comparisons are free where their result is branched on.
                    if (in.op == Op::Compare || in.op == Op::FCompare || in.op == Op::LogicalNot
                        || (in.op == Op::Copy && !inMemory(f, in.a)))
                        continue;
                    // A load could fault: only from the block every entry
                    // into the loop runs first, and if nothing stores.
                    if (in.op == Op::Load && (b != loop.header || writesPointers || !writes.empty())) continue;
                    bool ok = true;
                    forEachRead(in, [&](const Value& v) { ok = ok && invariant(v); });
                    if (!ok) continue;
                    written[in.dst.id] = false;
                    moved[i] = true;
                    code.push_back(in);
                }
            }
            if (code.empty()) continue;
            // Take the originals out only once the new place is known to work.
            Function attempt = f;
            if (!insertBefore(attempt, flow, loop, code, labels)) continue;
            size_t added = attempt.body.size() - f.body.size(), at = header.first;
            std::vector<Instruction> body;
            for (size_t i = 0; i < attempt.body.size(); i++) {
                bool fresh = i >= at && i < at + added;
                size_t original = i < at ? i : i - added;
                if (fresh || !moved[original]) body.push_back(std::move(attempt.body[i]));
            }
            f.body = std::move(body);
            changed = any = true;
            break;
        }
    }
    return any;
}

// Float constants used inside a loop are loaded once, before it (a constant
// can't be an operand of a float instruction).
void hoistFloatConstants(Function& f, Labels& labels) {
    std::set<std::string> done;
    for (bool changed = true; changed;) {
        changed = false;
        FlowGraph flow(f);
        for (const Loop& loop : findLoops(flow)) {
            const Block& header = flow.blocks[loop.header];
            if (f.body[header.first].op != Op::Label || !done.insert(f.body[header.first].label).second) continue;
            std::vector<std::pair<Value, Value>> temps; // constant, its temp
            bool calls = false;
            for (size_t b : loop.blocks)
                for (size_t i = flow.blocks[b].first; i < flow.blocks[b].last; i++)
                    calls |= f.body[i].op == Op::Call;
            if (calls) continue; // calls overwrite the float registers
            Function changedFunction = f;
            for (size_t b : loop.blocks)
                for (size_t i = flow.blocks[b].first; i < flow.blocks[b].last; i++) {
                    Instruction& in = changedFunction.body[i];
                    if (!isFloatOp(in.op)) continue;
                    forEachRead(in, [&](Value& v) {
                        if (!v.isConstant() || v.constant == 0) return;
                        auto it = std::find_if(temps.begin(), temps.end(), [&](auto& t) { return t.first == v; });
                        if (it == temps.end()) {
                            if (temps.size() >= 6) return;
                            temps.push_back({v, newTemp(changedFunction, v.size)});
                            it = temps.end() - 1;
                        }
                        v = it->second;
                    });
                }
            if (temps.empty()) continue;
            std::vector<Instruction> code;
            for (auto& [value, temp] : temps) code.push_back(makeCopy(temp, value, 0));
            if (!insertBefore(changedFunction, flow, loop, code, labels)) continue;
            f = std::move(changedFunction);
            changed = true;
            break;
        }
    }
}

// -- Finishing touches --------------------------------------------------------

// `t = i + 1; i = t` writes i directly when nothing else reads t.
void writeInPlace(Function& f) {
    FlowGraph flow(f);
    std::vector<int> reads(f.temps.size(), 0), writes(f.temps.size(), 0);
    for (const auto& in : f.body) {
        forEachRead(in, [&](const Value& v) { if (v.isTemp()) reads[v.id]++; });
        forEachDefinition(in, [&](uint32_t t) { writes[t]++; });
    }
    std::vector<bool> removed(f.body.size(), false);
    for (size_t j = 0; j < f.body.size(); j++) {
        const Instruction& copy = f.body[j];
        if (copy.op != Op::Copy || !isRegister(f, copy.a) || !isRegister(f, copy.dst)) continue;
        const uint32_t t = copy.a.id, v = copy.dst.id;
        if (t == v || reads[t] != 1 || writes[t] != 1) continue;
        const size_t first = flow.blocks[flow.blockOf[j]].first;
        for (size_t i = j; i-- > first;) {
            if (removed[i]) continue;
            Instruction& in = f.body[i];
            if (in.dst.isTemp() && in.dst.id == t && in.op != Op::Store) {
                if (in.dst2.isTemp() && in.dst2.id == v) break;
                in.dst = Value::makeTemp(v, in.dst.size);
                removed[j] = true;
                break;
            }
            bool touches = false;
            forEachRead(in, [&](const Value& x) { touches |= x.isTemp() && x.id == v; });
            forEachDefinition(in, [&](uint32_t x) { touches |= x == v || x == t; });
            if (touches) break;
        }
    }
    size_t i = 0;
    std::erase_if(f.body, [&](const Instruction&) { return (bool)removed[i++]; });
}

// Folds `base + index * scale + disp` into the loads and stores using it.
void foldAddresses(Function& f) {
    updateAddressTaken(f);
    FlowGraph flow(f);
    std::vector<bool> single = singleDefinitions(f, flow);
    std::vector<size_t> where(f.temps.size(), FlowGraph::None);
    for (size_t i = 0; i < f.body.size(); i++)
        forEachDefinition(f.body[i], [&](uint32_t t) { where[t] = i; });

    // The computation of `v`, if its operands still have the same values at
    // instruction `at`.
    auto computed = [&](const Value& v, size_t at) -> const Instruction* {
        if (!v.isTemp() || !single[v.id] || where[v.id] == FlowGraph::None) return nullptr;
        const size_t def = where[v.id];
        const Instruction& in = f.body[def];
        if (in.op != Op::Add && in.op != Op::ShiftLeft) return nullptr;
        if (in.dst.size != Size::QWord) return nullptr;
        for (const Value* x : {&in.a, &in.b}) {
            if (x->isConstant()) continue;
            if (!isRegister(f, *x)) return nullptr;
            if (single[x->id]) continue;
            if (flow.blockOf[def] != flow.blockOf[at]) return nullptr;
            for (size_t i = def; i < at; i++) {
                bool writes = false;
                forEachDefinition(f.body[i], [&](uint32_t t) { writes |= t == x->id; });
                if (writes) return nullptr;
            }
        }
        return &in;
    };
    auto fits = [](int64_t disp) { return disp >= INT32_MIN / 2 && disp <= INT32_MAX / 2; };

    for (size_t i = 0; i < f.body.size(); i++) {
        Instruction in = f.body[i];
        if ((in.op != Op::Load && in.op != Op::Store) || !in.a.isTemp()) continue;
        for (int round = 0; round < 6; round++) {
            if (const Instruction* base = computed(in.a, i); base && base->op == Op::Add && base->a.isTemp()) {
                if (base->b.isConstant() && fits(in.disp + base->b.constant)) {
                    in.disp += base->b.constant;
                    in.a = base->a;
                    continue;
                }
                if (base->b.isTemp() && !in.index) {
                    in.index = base->b;
                    in.a = base->a;
                    in.scale = 1;
                    // The scaled one must be the index.
                    const Instruction* first = computed(in.a, i);
                    const Instruction* second = computed(in.index, i);
                    if (first && first->op == Op::ShiftLeft && !(second && second->op == Op::ShiftLeft))
                        std::swap(in.a, in.index);
                    continue;
                }
            }
            if (!in.index) break;
            const Instruction* index = computed(in.index, i);
            if (!index || !index->a.isTemp() || !index->b.isConstant()) break;
            if (index->op == Op::Add && fits(index->b.constant) && fits(in.disp + index->b.constant * in.scale)) {
                in.disp += index->b.constant * in.scale;
                in.index = index->a;
                continue;
            }
            if (index->op == Op::ShiftLeft && index->b.constant >= 0 && index->b.constant <= 3
                && in.scale * (int64_t(1) << index->b.constant) <= 8) {
                in.scale *= int64_t(1) << index->b.constant;
                in.index = index->a;
                continue;
            }
            break;
        }
        f.body[i] = std::move(in);
    }
}

// Code that ends the program (a failed bounds check) moves to the function's
// end, so the usual path runs straight through.
void moveColdCode(Function& f, Labels& labels) {
    std::vector<Instruction> body, cold;
    for (size_t i = 0; i < f.body.size(); i++) {
        Instruction& in = f.body[i];
        if (isBranch(in.op)) {
            size_t k = i + 1;
            while (k < f.body.size() && !isBranch(f.body[k].op) && !endsPath(f.body[k])
                   && !(f.body[k].op == Op::Label && f.body[k].label == in.label))
                k++;
            bool stops = k < f.body.size() && f.body[k].op == Op::Call && f.body[k].noReturn;
            if (stops && k + 1 < f.body.size() && f.body[k + 1].op == Op::Label && f.body[k + 1].label == in.label) {
                std::string label = labels.next();
                cold.push_back(makeJump(Op::Label, label, 0));
                in.op = in.op == Op::JumpIfZero ? Op::JumpIfNotZero : Op::JumpIfZero;
                in.label = label;
                body.push_back(std::move(in));
                for (size_t j = i + 1; j <= k; j++) cold.push_back(std::move(f.body[j]));
                i = k;
                continue;
            }
        }
        body.push_back(std::move(in));
    }
    if (cold.empty()) { f.body = std::move(body); return; }
    if (!endsPath(body.back())) { // can't fall into the cold code
        Instruction end{};
        end.op = Op::Return;
        body.push_back(end);
    }
    for (auto& in : cold) body.push_back(std::move(in));
    f.body = std::move(body);
}

// -- Functions ----------------------------------------------------------------

// `return f(x)` inside f: assign the parameters and start over.
bool loopTailCalls(Function& f, Labels& labels) {
    for (const auto& in : f.body)
        if (in.op == Op::AddressOf && in.a.kind != ValueKind::Global) return false; // may be passed on
    auto returnsResult = [&](size_t i) {
        const Instruction& call = f.body[i];
        // Through labels and jumps to the return.
        size_t k = i + 1;
        for (int hops = 0; k < f.body.size() && hops < 32; hops++) {
            const Instruction& in = f.body[k];
            if (in.op == Op::Label) { k++; continue; }
            if (in.op == Op::Return) return isRegister(f, call.dst) && in.a == call.dst;
            if (in.op != Op::Jump) return false;
            size_t target = 0;
            while (target < f.body.size() && !(f.body[target].op == Op::Label && f.body[target].label == in.label))
                target++;
            k = target;
        }
        return false;
    };
    std::vector<Instruction> body;
    const std::string start = labels.next();
    bool any = false;
    for (size_t i = 0; i < f.body.size(); i++) {
        const Instruction in = f.body[i];
        bool same = in.op == Op::Call && in.label == f.name && in.args.size() == f.params.size() && !in.dst2;
        for (size_t k = 0; same && k < in.args.size(); k++) same = in.args[k].size == f.params[k].size;
        if (!same || !returnsResult(i)) { body.push_back(in); continue; }
        std::vector<Value> values;
        for (const auto& arg : in.args) {
            values.push_back(newTemp(f, arg.size));
            body.push_back(makeCopy(values.back(), arg, in.line));
        }
        for (size_t k = 0; k < values.size(); k++) body.push_back(makeCopy(f.params[k], values[k], in.line));
        body.push_back(makeJump(Op::Jump, start, in.line));
        any = true;
    }
    if (!any) return false;
    body.insert(body.begin(), makeJump(Op::Label, start, 0));
    f.body = std::move(body);
    return true;
}

struct CalleeCost {
    size_t size{ 0 };     // instructions
    int64_t objects{ 0 }; // bytes of local objects
    bool recursive{ false };
};

CalleeCost costOf(const Function& callee) {
    CalleeCost cost;
    for (const auto& in : callee.body) {
        cost.recursive |= in.op == Op::Call && in.label == callee.name;
        if (in.op != Op::Label && in.op != Op::StringAddress && !(in.op == Op::Call && in.noReturn)) cost.size++;
    }
    for (int64_t bytes : callee.stackObjects) cost.objects += bytes;
    return cost;
}

constexpr int64_t MaxInlinedObjects = 512;
size_t inlineLimit(int sites) { return sites == 1 ? 120 : 24; }

class Inliner {
public:
    Inliner(Program& program, Labels& labels) : program{ program }, labels{ labels } {
        for (size_t i = 0; i < program.functions.size(); i++) byName[program.functions[i].name] = i;
        for (const auto& f : program.functions)
            for (const auto& in : f.body)
                if (in.op == Op::Call) callSites[in.label]++;
    }

    // Inlines into every function, callees first; `cleanUp` runs on each.
    void run(const std::function<void(Function&)>& cleanUp) {
        state.assign(program.functions.size(), 0);
        for (size_t i = 0; i < program.functions.size(); i++) visit(i, cleanUp);
    }

private:
    void visit(size_t i, const std::function<void(Function&)>& cleanUp) {
        if (state[i]) return;
        state[i] = 1;
        std::vector<size_t> callees;
        for (const auto& in : program.functions[i].body)
            if (in.op == Op::Call)
                if (auto it = byName.find(in.label); it != byName.end()) callees.push_back(it->second);
        for (size_t c : callees) visit(c, cleanUp);
        if (inlineCalls(i)) cleanUp(program.functions[i]);
        state[i] = 2;
    }

    // Small enough that the call itself costs about as much, or called from
    // one place only.
    bool worthIt(const Function& callee) const {
        const CalleeCost cost = costOf(callee);
        auto sites = callSites.find(callee.name);
        return !cost.recursive && cost.objects <= MaxInlinedObjects
            && cost.size <= inlineLimit(sites == callSites.end() ? 0 : sites->second);
    }

    static bool matches(const Instruction& call, const Function& callee) {
        if (call.noReturn || call.dst2 || call.args.size() != callee.params.size()) return false;
        for (size_t k = 0; k < call.args.size(); k++) {
            if (call.args[k].size != callee.params[k].size) return false;
            if (k < call.argOnStack.size() && call.argOnStack[k]) return false;
        }
        if (call.dst)
            for (const auto& in : callee.body)
                if (in.op == Op::Return && !(in.a && (in.a.isConstant() || in.a.size == call.dst.size))) return false;
        return true;
    }

    bool inlineCalls(size_t index) {
        Function& f = program.functions[index];
        bool any = false;
        std::vector<Instruction> body;
        for (auto& in : f.body) {
            auto it = in.op == Op::Call ? byName.find(in.label) : byName.end();
            if (it == byName.end() || it->second == index || state[it->second] != 2 || body.size() > 4000
                || !matches(in, program.functions[it->second]) || !worthIt(program.functions[it->second])) {
                body.push_back(std::move(in));
                continue;
            }
            expand(f, in, program.functions[it->second], body);
            any = true;
        }
        f.body = std::move(body);
        return any;
    }

    void expand(Function& f, const Instruction& call, const Function& callee, std::vector<Instruction>& body) {
        const uint32_t temps = (uint32_t)f.temps.size(), objects = (uint32_t)f.stackObjects.size();
        for (TempInfo info : callee.temps) {
            info.type.clear(); // no longer a variable of this function
            f.temps.push_back(info);
        }
        f.stackObjectInfo.resize(f.stackObjects.size());
        f.stackObjects.insert(f.stackObjects.end(), callee.stackObjects.begin(), callee.stackObjects.end());

        std::unordered_map<std::string, std::string> renamed;
        auto label = [&](const std::string& name) {
            auto [it, added] = renamed.try_emplace(name);
            if (added) it->second = labels.next();
            return it->second;
        };
        auto move = [&](Value& v) {
            if (v.isTemp()) v.id += temps;
            else if (v.kind == ValueKind::StackObject) v.id += objects;
        };
        for (size_t k = 0; k < call.args.size(); k++) {
            Value parameter = callee.params[k];
            move(parameter);
            body.push_back(makeCopy(parameter, call.args[k], call.line));
        }
        const std::string end = labels.next();
        for (Instruction in : callee.body) {
            in.line = call.line;
            move(in.dst); move(in.dst2); move(in.a); move(in.b); move(in.index);
            for (auto& arg : in.args) move(arg);
            if (in.op == Op::Jump || isBranch(in.op) || in.op == Op::Label) in.label = label(in.label);
            if (in.op != Op::Return) { body.push_back(std::move(in)); continue; }
            if (call.dst)
                body.push_back(makeCopy(call.dst, in.a.isConstant() ? constant(in.a.constant, call.dst.size) : in.a,
                                        call.line));
            body.push_back(makeJump(Op::Jump, end, call.line));
        }
        body.push_back(makeJump(Op::Label, end, call.line));
    }

    Program& program;
    Labels& labels;
    std::unordered_map<std::string, size_t> byName;
    std::unordered_map<std::string, int> callSites;
    std::vector<int> state; // 0: not visited, 1: in progress, 2: done
};

// Calls of a function value whose record is known (`records`: record ->
// function) become calls of the function itself, which can be inlined.
bool callDirectly(Function& f, const std::unordered_map<std::string, std::string>& records,
                  const std::unordered_map<std::string, size_t>& parameterCounts) {
    std::vector<int> definitions(f.temps.size(), 0);
    std::vector<const Instruction*> definition(f.temps.size(), nullptr);
    bool indirect = false;
    for (const auto& in : f.body) {
        forEachDefinition(in, [&](uint32_t t) { definitions[t]++; definition[t] = &in; });
        indirect |= in.op == Op::Call && in.label.empty();
    }
    if (!indirect) return false;
    auto defined = [&](const Value& v) -> const Instruction* {
        if (!v.isTemp() || f.temps[v.id].addressTaken || definitions[v.id] != 1) return nullptr;
        return definition[v.id];
    };
    bool changed = false;
    for (auto& in : f.body) {
        if (in.op != Op::Call || !in.label.empty()) continue;
        const Instruction* code = defined(in.a);
        while (code && code->op == Op::Copy && code->a.isTemp()) code = defined(code->a);
        const Value* record = nullptr;
        if (code && code->op == Op::Copy) {
            record = &code->a; // the record of a lambda with captures, seen through
        } else if (code && code->op == Op::Load && !code->index && code->disp == 0) {
            const Instruction* address = defined(code->a);
            while (address && address->op == Op::Copy && address->a.isTemp()) address = defined(address->a);
            if (address && address->op == Op::AddressOf) record = &address->a;
        }
        if (!record || record->kind != ValueKind::Global) continue;
        auto known = records.find(record->symbol);
        if (known == records.end()) continue;
        in.label = known->second;
        in.a = {};
        // Functions that capture nothing have no parameter for the record.
        auto count = parameterCounts.find(in.label);
        if (count == parameterCounts.end() || count->second < in.args.size()) {
            in.args.pop_back();
            if (in.argFloat.size() > in.args.size()) in.argFloat.pop_back();
        }
        changed = true;
    }
    return changed;
}

// Globals that hold one number and are never written are that number.
void useConstantGlobals(Program& program) {
    std::unordered_map<std::string, const GlobalVariable*> constants;
    for (const auto& g : program.globals)
        if (g.values.size() == 1 && g.addresses.empty() && g.function.empty()) constants[g.name] = &g;
    for (const auto& f : program.functions)
        for (const auto& in : f.body) {
            for (const Value* v : {&in.dst, &in.dst2})
                if (v->kind == ValueKind::Global) constants.erase(v->symbol);
            if (in.op == Op::AddressOf && in.a.kind == ValueKind::Global) constants.erase(in.a.symbol);
        }
    for (auto& f : program.functions)
        for (auto& in : f.body)
            forEachRead(in, [&](Value& v) {
                if (v.kind != ValueKind::Global) return;
                auto it = constants.find(v.symbol);
                if (it != constants.end() && it->second->elementSize == v.size)
                    v = constant(it->second->values[0], v.size);
            });
}

// Drops functions main can't reach (all their calls were inlined) and
// globals nothing names any more.
void dropUnused(Program& program) {
    std::unordered_map<std::string, const Function*> byName;
    for (const auto& f : program.functions) byName[f.name] = &f;
    if (!byName.count("main")) return;
    std::unordered_set<std::string> reached{"main"};
    std::vector<const Function*> work{byName["main"]};
    std::unordered_map<std::string, const GlobalVariable*> globals;
    for (const auto& g : program.globals) globals[g.name] = &g;
    std::unordered_set<std::string> named; // globals the kept code uses
    auto reach = [&](const std::string& name) {
        if (auto it = byName.find(name); it != byName.end() && reached.insert(name).second) work.push_back(it->second);
    };
    // A global, with what its data points at: a function value's code, an
    // object's vtable and the methods in it.
    std::function<void(const std::string&)> name = [&](const std::string& symbol) {
        auto it = globals.find(symbol);
        if (it == globals.end() || !named.insert(symbol).second) return;
        if (!it->second->function.empty()) reach(it->second->function);
        for (const auto& [offset, target] : it->second->addresses) {
            reach(target);
            name(target);
        }
    };
    while (!work.empty()) {
        const Function* f = work.back();
        work.pop_back();
        for (const auto& in : f->body) {
            if (in.op == Op::Call) reach(in.label);
            for (const Value* v : {&in.dst, &in.dst2, &in.a, &in.b, &in.index})
                if (v->kind == ValueKind::Global) name(v->symbol);
            for (const auto& arg : in.args)
                if (arg.kind == ValueKind::Global) name(arg.symbol);
        }
    }
    std::erase_if(program.functions, [&](const Function& f) { return !reached.count(f.name); });
    std::erase_if(program.globals, [&](const GlobalVariable& g) { return !named.count(g.name); });
}

} // namespace

std::string whyNotInlined(const Function& callee, int sites) {
    const CalleeCost cost = costOf(callee);
    if (cost.recursive) return "it calls itself, so its code can't be put in place of the call";
    if (cost.objects > MaxInlinedObjects)
        return "its local arrays and objects (" + std::to_string(cost.objects) + " bytes) are too large to put its code in place of the call";
    if (cost.size > inlineLimit(sites))
        return "it is too long (" + std::to_string(cost.size) + " instructions; up to " + std::to_string(inlineLimit(sites))
            + (sites == 1 ? " for a function called in one place)" : " for a function called in several places)")
            + " to put its code in place of the call";
    return "its code couldn't be put in place of the call";
}

void optimize(Program& program) {
    Labels labels;
    auto cleanUp = [&](Function& f) {
        for (int round = 0; round < 10; round++) {
            bool changed = simplifyFlow(f);
            changed |= Values(f, labels).run();
            simplifyFlow(f); // also drops the labels Values added
            changed |= removeDeadCode(f);
            changed |= splitObjects(f);
            if (!changed) break;
        }
    };

    // C functions that never return: what comes after them isn't reached.
    std::unordered_set<std::string> defined;
    for (const auto& f : program.functions) defined.insert(f.name);
    for (auto& f : program.functions)
        for (auto& in : f.body)
            if (in.op == Op::Call && (in.label == "exit" || in.label == "abort") && !defined.count(in.label)) {
                in.noReturn = true;
                in.dst = {};
            }

    useConstantGlobals(program);
    for (auto& f : program.functions) {
        cleanUp(f);
        if (loopTailCalls(f, labels)) cleanUp(f);
    }
    std::unordered_map<std::string, std::string> records;
    std::unordered_map<std::string, size_t> parameterCounts;
    for (const auto& g : program.globals)
        if (!g.function.empty()) records[g.name] = g.function;
    for (const auto& f : program.functions) parameterCounts[f.name] = f.params.size();
    bool direct = false;
    auto cleanUpCalls = [&](Function& f) {
        cleanUp(f);
        if (records.empty() || !callDirectly(f, records, parameterCounts)) return;
        direct = true;
        cleanUp(f);
    };
    if (!records.empty())
        for (auto& f : program.functions) cleanUpCalls(f);
    // Inlining `each(values, print)` shows what it calls: once more, then.
    for (int round = 0; round < 3; round++) {
        direct = false;
        Inliner(program, labels).run(cleanUpCalls);
        if (!direct) break;
    }
    dropUnused(program);

    for (auto& f : program.functions) {
        if (rotateLoops(f, labels)) cleanUp(f);
        if (hoistInvariants(f, labels)) cleanUp(f);
        hoistFloatConstants(f, labels);
        foldAddresses(f);
        removeDeadCode(f);
        writeInPlace(f);
        moveColdCode(f, labels);
        simplifyFlow(f);
    }
}

} // namespace Fractal::IR
