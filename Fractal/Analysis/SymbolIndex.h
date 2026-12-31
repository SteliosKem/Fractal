// SymbolIndex.h
// What the semantic analyzer learned about names, for editors (`--symbols`):
// every definition (functions, methods, classes with their layout, fields,
// globals, parameters, locals), every reference to one, and the type of
// every name in an expression. Written into the JSON document by
// ErrorHandler::toJson.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "Error/Position.h"

namespace Fractal {
    struct SymbolField {
        std::string name{};
        std::string type{};
        int64_t offset{ 0 };
        int64_t size{ 0 };
    };

    struct SymbolDefinition {
        // function, file (a file's top-level code), method, class, field,
        // global, constant, parameter, local
        std::string kind{};
        // As written: a method's own name, not "Class.method".
        std::string name{};
        // Declared (or inferred) type; for functions and methods the return type.
        std::string type{};
        // Functions and methods: "add(a: i32, b: i32): i32".
        std::string signature{};
        // The class of a field or method.
        std::string container{};
        // Classes: the class it inherits from, if any.
        std::string inherits{};
        // Methods: the definition this one overrides in a parent, or -1.
        int overrides{ -1 };
        Position position{};
        bool isPrivate{ false };
        bool external{ false };
        bool isConst{ false };
        // Classes: their memory layout (once computed).
        bool hasLayout{ false };
        int64_t size{ 0 };
        int64_t alignment{ 1 };
        std::vector<SymbolField> fields{};
    };

    struct SymbolReference {
        Position position{};
        int definition{ -1 };
    };

    struct ExpressionTypeEntry {
        Position position{};
        std::string type{};
    };

    class SymbolIndex {
    public:
        // Adds a definition; `key` (if not empty) finds it again later:
        // "g:<global name>" (functions, methods as "Class.m", globals),
        // "c:<class>", "f:<class>.<field>".
        int define(const std::string& key, SymbolDefinition definition) {
            int id = (int)m_definitions.size();
            m_definitions.push_back(std::move(definition));
            if (!key.empty()) m_keys[key] = id;
            return id;
        }
        int find(const std::string& key) const {
            auto it = m_keys.find(key);
            return it == m_keys.end() ? -1 : it->second;
        }
        SymbolDefinition* get(int id) {
            return id >= 0 && id < (int)m_definitions.size() ? &m_definitions[id] : nullptr;
        }
        void refer(const Position& position, int id) {
            if (id < 0 || position.sourceFilePath.empty()) return;
            m_references.push_back({ position, id });
        }
        void typeAt(const Position& position, const std::string& type) {
            if (type.empty() || position.sourceFilePath.empty()) return;
            m_types.push_back({ position, type });
        }

        const std::vector<SymbolDefinition>& definitions() const { return m_definitions; }
        const std::vector<SymbolReference>& references() const { return m_references; }
        const std::vector<ExpressionTypeEntry>& types() const { return m_types; }

    private:
        std::vector<SymbolDefinition> m_definitions;
        std::vector<SymbolReference> m_references;
        std::vector<ExpressionTypeEntry> m_types;
        std::unordered_map<std::string, int> m_keys;
    };
}
