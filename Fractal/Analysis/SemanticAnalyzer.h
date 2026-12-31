// SemanticAnalyzer.h
// Visitor-based semantic analyzer. Implements ExpressionVisitor and
// StatementVisitor so the compiler enforces exhaustive node coverage and so
// every dispatch site is statically typed (no static_pointer_cast chains).
//
// Pattern: visit() methods compute per-node state and store the result on
// instance members (m_ok, m_currentFunction, ...). Helpers analyze() and
// analyzeStmt() / analyzeDef() dispatch through accept() and short-circuit
// once m_ok flips to false.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include "Error/Error.h"
#include "Parser/Nodes.h"
#include "Parser/Visitor.h"
#include "Analysis/SymbolIndex.h"

namespace Fractal {
    struct SymbolEntry {
        std::string name;
        TypePtr type;
        bool isConst{ false };
        // An array parameter (or a slice): the caller's array, passed as (pointer, size).
        bool isArrayParameter{ false };
        // Where the name was defined, for "first defined here" notes.
        Position position{};
        // Its definition in the symbol index (--symbols), or -1.
        int32_t symbolId{ -1 };
        // A constant's value, as the bits it is stored as: uses of its name
        // become the value itself.
        std::optional<int64_t> constant{};
        // A variable, not a function (which may have the same type).
        bool isVariable{ false };
        // Copied into the current lambda from the function around it.
        bool isCaptured{ false };
    };
    using SymbolTable = std::unordered_map<std::string, SymbolEntry>;
    using GlobalNames = std::vector<std::string>;

    class SemanticAnalyzer : public ExpressionVisitor, public StatementVisitor {
    public:
        SemanticAnalyzer(ErrorHandler* errorHandler) : m_errorHandler{ errorHandler } {}
        // Files of the standard library, so errors can say a name is taken by it.
        void setLibraryFiles(std::set<std::filesystem::path> files) { m_libraryFiles = std::move(files); }

        bool analyze(ProgramFile* program);

        // ExpressionVisitor
        void visit(IntegerLiteral& node) override;
        void visit(FloatLiteral& node) override;
        void visit(StringLiteral& node) override;
        void visit(CharacterLiteral& node) override;
        void visit(NullPointer& node) override;
        void visit(ArrayList& node) override;
        void visit(ObjectLiteral& node) override;
        void visit(CompoundValue& node) override;
        void visit(EnumValue& node) override;
        void visit(EnumExtract& node) override;
        void visit(BinaryOperation& node) override;
        void visit(UnaryOperation& node) override;
        void visit(Identifier& node) override;
        void visit(Call& node) override;
        void visit(Assignment& node) override;
        void visit(MemberAccess& node) override;
        void visit(CastExpression& node) override;
        void visit(DereferenceExpression& node) override;
        void visit(AddressOfExpression& node) override;
        void visit(IndexExpression& node) override;
        void visit(SliceExpression& node) override;
        void visit(LambdaExpression& node) override;
        void visit(TryExpression& node) override;
        void visit(InterpolatedString& node) override;

        // StatementVisitor — plain statements
        void visit(NullStatement& node) override;
        void visit(CompoundStatement& node) override;
        void visit(IfStatement& node) override;
        void visit(MatchStatement& node) override;
        void visit(LoopStatement& node) override;
        void visit(WhileStatement& node) override;
        void visit(BreakStatement& node) override;
        void visit(ContinueStatement& node) override;
        void visit(ExpressionStatement& node) override;
        void visit(ReturnStatement& node) override;
        void visit(ForStatement& node) override;
        void visit(DeferStatement& node) override;
        void visit(ContractStatement& node) override;

        // StatementVisitor — definitions reachable via Statement dispatch
        void visit(FunctionDefinition& node) override;
        void visit(VariableDefinition& node) override;
        void visit(ClassDefinition& node) override;
        void visit(EnumDefinition& node) override;
        void visit(DecoratedDefinition& node) override;
        void visit(ExampleDefinition& node) override;

    private:
        // Dispatch helpers. analyze() runs the child's accept() and short-
        // circuits if a previous step already failed.
        void analyze(ExpressionPtr& e);
        void analyze(StatementPtr& s);
        void analyzeDef(DefinitionPtr& d);

        // Pass 1: register every class name and function signature before
        // any body is analyzed, so definitions may be used before they appear.
        void declareTypes(Definition* d);
        void computeLayout(ClassDefinition& cls);
        // `class Child inherits Parent`: copies the parent's fields and methods
        // into the child's layout; its own fields continue at `offset`.
        void inheritLayout(ClassDefinition& cls, int64_t& offset, int64_t& alignment);
        // Reports a member redefining an inherited one (true if it does);
        // the last argument ends the message.
        using InheritedClash = std::function<bool(const std::string&, const Position&, const std::string&)>;
        bool addMethod(ClassDefinition& cls, FunctionDefinition& method, bool isPrivate,
                       const InheritedClash& inheritedClash);
        static bool isSpecialMethod(const std::string& name); // init / destroy
        void checkOverrides(ClassDefinition& cls);
        // `super.f(args)` inside a method of a class that inherits: the
        // parent's f, called on `this` without virtual dispatch.
        void analyzeSuperCall(MemberAccess& node);
        // A child's init(): starts by running its parent's init (an explicit
        // `super.init(...)` first, or one added when it takes no arguments).
        void chainInit(FunctionDefinition& init);
        Position memberPosition(const std::string& owner, const std::string& name) const;
        // Private members are usable only inside the methods of the class
        // that declares them (`owner`), not those of classes inheriting them.
        bool canUsePrivate(const std::string& owner) const;
        bool classNameClash(const std::string& what, const Token& nameToken);
        void declareFunctions(Definition* d);

        // Reports an error if `type` names a user type that was never defined.
        bool validateType(TypePtr& type, const Position& pos);

        // Innermost symbol named `name` (locals, then globals), or nullptr.
        const SymbolEntry* lookup(const std::string& name);

        // Type-checks `node` when either operand is a pointer.
        bool combineUnits(BinaryOperation& node, Unit& unit);
        void arithmetic(BinaryOperation& node);
        void analyzePointerOperation(BinaryOperation& node);

        // Checks an array literal against an array variable's declared type,
        // converting elements to the element type. Returns the resolved type
        // (an unsized [T] takes the literal's length), or nullptr on error.
        TypePtr checkArrayLiteral(ArrayList& list, const TypePtr& target, const std::string& name);

        // Scope / symbol-table helpers (unchanged from the enum-dispatch version).
        bool findNameGlobal(const Token& nameToken);
        int32_t findNameLocal(const Token& nameToken);
        // `expected`: the parameter's type, if it is known.
        void analyzeArgument(ExpressionPtr& argument, const TypePtr& expected = nullptr);
        bool compareArgsToParams(const std::vector<TypePtr>& paramList, Call& call,
                                 size_t hidden = 0, const std::string& name = "");
        void analyzeMethodCall(MemberAccess& node, const StructLayout& layout);
        void analyzeCompoundAssignment(Assignment& node);
        void promoteSmall(ExpressionPtr* e);
        void declareEnum(EnumDefinition& node);
        bool typeNameTaken(const Token& name, const std::string& kind);
        // False (after reporting) if `name`, used at `at`, is an @internal
        // definition of another file.
        bool canUseInternal(const std::string& name, const Position& at);
        std::vector<Note> firstDefinedHere(const std::string& name, const SymbolTable& table) const;
        void analyzeEnumValue(MemberAccess& node, const EnumDefinition& definition, bool payloadAnalyzed = false);
        void visit(GenericDefinition& node) override;
        Definition* instantiate(GenericDefinition& g, std::vector<TypePtr> arguments, const Position& at);
        bool unify(const GenericDefinition& g, const TypePtr& pattern, const TypePtr& actual,
                   std::map<std::string, TypePtr>& bound, const Position& at);
        void callGeneric(Call& node, GenericDefinition& g);
        bool inferTypeArguments(Call& node, GenericDefinition& g, std::vector<TypePtr>& types);
        static void makeMethod(FunctionDefinition& method, const std::string& className, const std::string& name);
        void analyzeGenericEnumValue(MemberAccess& node, GenericDefinition& g);
        static std::string parameterList(const GenericDefinition& g);
        void analyzeExtract(MemberAccess& node, const EnumInfo& info);
        int64_t variantOf(Expression* e, const EnumInfo& info);
        void computeEnumLayout(EnumDefinition& node);
        void ensureLayout(const std::string& name);
        void analyzeFieldInitial(ClassDefinition& cls, VariableDefinition& field);
        // Checks every field's initial value once (a parent's before its
        // child's, which copies them into its inherited fields).
        bool analyzeFieldInitials(ClassDefinition& cls);
        bool isImplicitMember(const Token& name);
        void replaceWithThisMember(ExpressionPtr member, const Position& at);

        // The symbol index for editors (--symbols), or null.
        SymbolIndex* index() const { return m_errorHandler ? m_errorHandler->symbols() : nullptr; }
        // Records a definition; returns its id (-1 without an index).
        int32_t record(const std::string& key, SymbolDefinition definition);
        void referTo(const Position& at, int32_t id);
        void typeAt(const Position& at, const TypePtr& type);
        // Copies the class layouts into the index once they are known.
        void recordLayouts();

        // Constructors and destructors: `P(args)` runs P's init(); a class
        // with destroy() has it run when its local objects go out of scope.
        void constructObject(Call& node, ClassDefinition& cls, bool argsAnalyzed = false);
        Definition* inferConstructed(Call& node, GenericDefinition& g);
        void useMethod(const std::string& symbol);
        bool hasDestroy(const TypePtr& type) const;
        // Reports `what` holding a class with destroy() by value (fields,
        // arrays, globals, parameters); true if it did.
        bool destroyedByValue(const TypePtr& type, const std::string& what, const Position& at);
        // The expression allowed to make a new object with destroy() (a
        // `let` initializer or a returned value); any other is a temporary.
        const Expression* m_ownedTarget{ nullptr };
        void checkNotTemporary(const Expression* made, const TypePtr& type, const Position& at);

        // -- AnalyzerFeatures.cpp --

        // The value of the global constant `name`, which may not have been
        // checked yet (array sizes and enum values come first).
        bool constantNamed(const std::string& name, int64_t& out);
        bool declareConstant(const std::string& name, const Position& at);
        bool foldNamed(Expression* e, int64_t& out);
        // A constant's value as a literal.
        static ExpressionPtr constantLiteral(const TypePtr& type, int64_t value, const Position& at);

        // Named arguments and defaults: puts `arguments` in the order of
        // `parameters` (after the first `skip`), adding the defaults.
        bool arrangeArguments(ArgumentList& arguments, const ParameterList& parameters, size_t skip,
                              const std::string& callee, const Position& at);
        // Analyzes a default or a contract, which sees only global names.
        void analyzeGlobally(ExpressionPtr& e, const TypePtr& expected);
        void checkDefaults(FunctionDefinition& node);
        void addContracts(FunctionDefinition& node);
        // Reports a contract a call's constant arguments break.
        bool checkContracts(Call& call, const FunctionDefinition& callee, size_t hidden, const std::string& name);

        // A call of a function value.
        void callValue(Call& node, const std::string& name);
        // `name::<T>`, or `name` where a function type is expected.
        bool genericFunctionValue(Identifier& node, GenericDefinition& g);
        // The parts of `pattern` whose type parameters are bound filled in;
        // null if a parameter is missing (outside a function's result).
        TypePtr substitute(const GenericDefinition& g, const TypePtr& pattern,
                           const std::map<std::string, TypePtr>& bound) const;
        // A function passed to C is the bare address of its code.
        bool passCodeAddress(ExpressionPtr& argument);
        bool captureLocal(const std::string& name);
        // Marks `$"..."` arguments of functions that only read them.
        void freeTemporaries(Call& call, const std::string& symbol);

        // Class operators: replaces the node being visited with a method call.
        bool hasOperator(const TypePtr& type, const std::string& name) const;
        void callOperator(const Expression* self, ExpressionPtr object, const std::string& name, const Token& at,
                          std::vector<ExpressionPtr> arguments);
        StatementPtr hiddenVariable(const std::string& prefix, ExpressionPtr value, ExpressionPtr& use);
        StatementPtr increment(const VariableDefinition& variable);
        void loopOverRange(ForStatement& node);
        // `Variant(name)` in a match arm, or null.
        static Call* variantCall(ExpressionPtr& value);
        bool bindVariant(MatchStatement& node, MatchArm& arm, ExpressionPtr& value, Call& call, const EnumInfo& info);
        // Adds a variable whose type is known to the current scope.
        void declareLocal(VariableDefinition& node);
        void loopOverElements(ForStatement& node);

        void pushScope();
        void popScope();
        SymbolTable& topScope();
        std::string createUnique(const std::string& name);

        // Returns false if `original` cannot be coerced to `target`.
        bool handleTypeConversion(ExpressionPtr* a, ExpressionPtr* b);
        static bool tryCast(ExpressionPtr* original, TypePtr target);
        static void cast(ExpressionPtr* original, TypePtr target);

        // Parameters share a helper because they're not AST nodes (they live
        // off FunctionDefinition::parameterList directly).
        bool analyzeParameters(const ParameterList& paramList);

    private:
        ProgramFile* m_program{ nullptr };
        // Global constants by name, and the ones being evaluated (a constant
        // can't be made from itself).
        std::unordered_map<std::string, VariableDefinition*> m_constants{};
        std::set<std::string> m_constantsInProgress{};
        std::set<const VariableDefinition*> m_checkedConstants{};
        // Functions by symbol, for argument names, defaults and contracts.
        std::unordered_map<std::string, FunctionDefinition*> m_signatures{};
        // The lambda being analyzed: the scopes around it, and what it uses
        // from them.
        struct LambdaContext {
            LambdaContext* outer{ nullptr };
            std::vector<SymbolTable> scopes;
            std::vector<Capture> captures;
        };
        LambdaContext* m_lambda{ nullptr };
        uint32_t m_lambdaIndex{ 0 };
        FunctionDefinition* m_functionNode{ nullptr };
        // The current function's return type comes from its first `return`.
        bool m_inferReturn{ false };
        bool m_inDefer{ false };
        // The statement being analyzed is directly inside a block.
        bool m_deferAllowed{ false };
        // Analyzing `&name`: keep the name of a constant.
        bool m_keepName{ false };
        SymbolTable m_globalTable{};
        std::shared_ptr<const FunctionType> m_currentFunction{ nullptr };
        // "Function 'f'", or "The code of 'util.frc'" for a file's top-level code.
        std::string m_currentFunctionLabel{};
        // The class whose method is being analyzed (its private members are
        // accessible), or null.
        const StructLayout* m_currentClass{ nullptr };
        // Declaring the functions of an <external> section / @external.
        bool m_declaringExternal{ false };
        // Standard library files (named in "already defined" notes).
        std::set<std::filesystem::path> m_libraryFiles{};
        // Generics: templates by name; instances (made by instantiate()) until
        // analyze() adds them to the program; where each came from; bodies
        // still to check; generic classes' methods not called yet.
        struct InstanceOrigin {
            GenericDefinition* generic{ nullptr };
            std::vector<TypePtr> arguments;
            Position position;
        };
        std::unordered_map<std::string, GenericDefinition*> m_genericTypes{};
        std::unordered_map<std::string, GenericDefinition*> m_genericFunctions{};
        std::unordered_map<std::string, GenericDefinition*> m_genericMethods{}; // "Class.method"
        std::unordered_map<std::string, Position> m_internal{}; // @internal definitions, by name
        std::vector<DefinitionPtr> m_instances{};
        std::unordered_map<std::string, Definition*> m_instanceCache{};
        std::map<std::string, InstanceOrigin> m_instanceOrigins{};
        std::vector<Definition*> m_pendingBodies{};
        std::unordered_map<std::string, FunctionDefinition*> m_lazyMethods{};
        int m_instantiationDepth{ 0 };
        // Overrides are checked against the methods they replace once every
        // signature is declared; instances made before that wait here.
        bool m_functionsDeclared{ false };
        std::vector<ClassDefinition*> m_overrideChecks{};
        // The `super.init(...)` that may run: the first statement of the
        // child's init() being analyzed.
        const Expression* m_allowedSuperInit{ nullptr };
        // The type a value is about to be given (a declared variable, an
        // assignment's target, the return type), for `Option.None`.
        TypePtr m_expectedType{};
        // Enums by name.
        std::unordered_map<std::string, EnumDefinition*> m_enums{};
        // Functions declared @external / in <external> (C's calling rules).
        std::set<std::string> m_externalFunctions{};
        // Set by a visit that replaces its node; see analyze(ExpressionPtr&).
        ExpressionPtr m_replacement{};
        // The main file's top-level code: `return;` and falling off the end exit with 0.
        bool m_inTopLevelMain{ false };
        // Any file's top-level code (its return type comes from `expects`).
        bool m_inFileCode{ false };
        bool m_inTest{ false }; // a `test "name" { ... }`
        std::vector<SymbolTable> m_localStack{};

        std::vector<uint8_t> m_loopStack{};
        // Class names and their definitions.
        std::unordered_map<std::string, ClassDefinition*> m_userDefinedTypes{};

        // Per-analysis monotonic counters. Reset in analyze().
        uint64_t m_uniqueIndex{ 0 };
        uint8_t m_loopIndex{ 0 };

        // Cumulative success flag. visit() methods flip this to false on
        // error and check it on entry to short-circuit further work.
        bool m_ok{ true };

        // If the current top-level Definition dispatch is in "save only"
        // mode (used by decorated definitions). Mirrors the previous toSave
        // parameter without threading it through every visit().
        bool m_saveMode{ false };

        // True while analyzing an array variable's initializer: array
        // literals are only allowed there.
        bool m_allowArrayLiteral{ false };
        // True when that variable declares its array type: elements are then
        // converted straight to the declared element type (checkArrayLiteral)
        // instead of being unified with each other first.
        bool m_arrayLiteralHasTarget{ false };

        ErrorHandler* m_errorHandler{ nullptr };
    };
}
