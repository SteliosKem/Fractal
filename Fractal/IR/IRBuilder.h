// IRBuilder.h
// Lowers the analyzed AST into the three-address IR (see IR.h). This is the
// target-independent half of code generation: it decides evaluation order,
// control flow and memory accesses, but knows nothing about x86 registers,
// calling conventions or instruction encodings (that is CodeGenerator's job).
//
// Invariants the CodeGenerator relies on:
//   * Every arithmetic / comparison / load result goes into a fresh temp, so
//     an instruction's dst never aliases its b operand.
//   * Operand sizes match the instruction (the analyzer inserted casts; the
//     builder turns them into SignExtend / Truncate).
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once

#include <map>
#include "Error/Error.h"
#include "IR.h"
#include "Parser/Nodes.h"
#include "Parser/Visitor.h"

namespace Fractal {

struct IRBuilderOptions {
    // Check every array index at runtime (not pointer indexing, and not
    // constant indexes into sized arrays, which the analyzer checks).
    bool boundsChecks{ true };
    // How the bounds-check handler reports: dprintf to stderr (POSIX) or
    // printf (Windows, which has no dprintf).
    bool reportWithDprintf{ true };
    // Calls to C functions taking or returning objects use the Windows x64
    // rules instead of System V's.
    bool windowsABI{ false };
    // Skip checks that a loop / if condition already proves (see
    // Analysis/BoundsCheckElimination.h).
    bool eliminateRedundantChecks{ true };
    // Check each parameter's `where` condition when a function starts.
    bool contracts{ true };
    // Line markers name files relative to this folder (the project's source
    // folder); empty: by file name only.
    std::filesystem::path sourceRoot{};
};

class IRBuilder : public ExpressionVisitor, public StatementVisitor {
public:
    using Options = IRBuilderOptions;

    // Name of the generated function called when an index is out of bounds.
    static constexpr const char* BoundsErrorHandler = "__fractal_bounds_error";
    // Exit code of a program stopped by a failed bounds check.
    static constexpr int BoundsErrorExitCode = 101;
    // Called when `x.extract(V)` finds another variant; exits with this code.
    static constexpr const char* ExtractErrorHandler = "__fractal_extract_error";
    static constexpr int ExtractErrorExitCode = 102;
    // Called for a slice whose ends are out of range (exit code 101 too).
    static constexpr const char* SliceErrorHandler = "__fractal_slice_error";
    // Called when a parameter's `where` condition is false.
    static constexpr const char* ContractErrorHandler = "__fractal_contract_error";
    static constexpr int ContractErrorExitCode = 103;

    explicit IRBuilder(ErrorHandler* errorHandler, Options options = {})
        : m_errorHandler{ errorHandler }, m_options{ options } {}

    IR::Program build(const ProgramFile& program);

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

    // StatementVisitor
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
    void visit(FunctionDefinition& node) override;
    void visit(VariableDefinition& node) override;
    void visit(ClassDefinition& node) override;
    void visit(EnumDefinition& node) override;
    void visit(GenericDefinition& node) override;
    void visit(DecoratedDefinition& node) override;
    void visit(ExampleDefinition& node) override;

private:
    // Evaluates `expression` and returns the value holding its result.
    IR::Value generate(Expression* expression);

    // Like generate(), but if the result is a variable and `later` may
    // write to variables, copies it to a fresh temp first. Keeps `x + (x = 5)`
    // and `f(x, x = 2)` from seeing the updated value on the left.
    IR::Value generateBefore(Expression* expression, Expression* later);

    // Address of an lvalue (`x`, `@p`, `a[i]`) as a QWord temp.
    IR::Value address(Expression* lvalue);

    // Number of elements of an array-typed expression: a constant for sized
    // arrays, the size temp for a [T] parameter.
    IR::Value arraySize(Expression* array);

    // `if index <u size goto ok; call handler(...) noreturn; ok:`
    void emitBoundsCheck(const IR::Value& index, const IR::Value& size, const Position& pos, const std::string& reason);
    // Adds the handler function (once, if any check was emitted).
    void addBoundsErrorHandler();
    void addExternal(const std::string& name);

    // If `e` is a local array element at a constant index (`a[2]`,
    // `m[1][0]`), the element as a direct stack-object operand; else None.
    // Saves computing an address and loading through it.
    IR::Value directElement(Expression* e);


    // -- Objects (class values) -------------------------------------------
    // Where an object is: a stack object (read and written in place) or an
    // address in a temp.
    struct Place {
        IR::Value stack;   // a StackObject value, or None
        IR::Value address; // a QWord temp, or None
    };
    // The place of an object-typed expression: a variable, field, element,
    // `@p`, a call's result, or an assignment (its destination).
    Place placeOf(Expression* object);
    Place shifted(const Place& place, int64_t offset);
    IR::Value placeAddress(const Place& place, int64_t offset = 0);
    IR::Value newStackObject(int64_t bytes);
    // Copies `bytes` bytes (a multiple of 4) from `src` to `dst`.
    // Its vtable pointer is its class's again (the source, reached through a
    // pointer, may be an object of a class inheriting it).
    // `at`: where the source copies it (for --performance-notes).
    void copyObject(const Place& dst, const Place& src, const TypePtr& type, const Position& at = {});
    uint32_t newOrigin(IR::Origin::Kind kind, const Position& at, const std::string& reason);
    uint32_t m_origin{ 0 }; // given to the instructions emitted
    void resetVtable(const Place& place, TypePtr type);
    // Gives every field of an object (or array of objects) of `type` that
    // has an initial value that value.
    void initializeObject(const Place& place, TypePtr type);
    // `symbol` not empty: stores that symbol's address (a vtable pointer).
    void storeConstant(const Place& place, int64_t offset, Size size, int64_t value,
                       const std::string& symbol = "");
    // Passes an object argument: a fresh copy's address (a call's result
    // is already a fresh object).
    IR::Value objectArgument(Expression* argument, TypePtr type);
    // Stores `value` (of `type`) at `place`: builds object and array
    // literals in place, copies other objects and arrays, stores scalars.
    void storeValue(const Place& place, Expression* value, TypePtr type);
    void storeArrayLiteral(const Place& place, ArrayList& list, TypePtr arrayType);
    // An object literal: zero, then initial values, then the given fields.
    void buildObject(const Place& place, ObjectLiteral& literal);
    void zeroFill(const Place& place, int64_t bytes);
    IR::Value loadAt(const Place& place, int64_t offset, Size size);
    // Jumps to `notEqual` unless the objects (or arrays) at `a` and `b`
    // have equal fields.
    void compareObjects(const Place& a, const Place& b, TypePtr type, const std::string& notEqual);
    // A call of a C function taking or returning objects (System V / Win64).
    void externalCall(Call& node);
    void buildCall(Call& node);
    void compoundAssignment(Assignment& node);
    void pruneUnused();
    IR::Value convertFloat(IR::Value value, const TypePtr& from, const TypePtr& to);
    // An enum whose variants carry values: tag at 0, value at payloadOffset.
    void buildEnumValue(const Place& place, EnumValue& value);
    // Checks the tag (exit 102 if it's another variant), then the place of
    // the carried value.
    Place extractPlace(EnumExtract& node);
    // fn name(file, line, column, message): reports and exits with `code`.
    void addMessageHandler(const char* name, int code);
    void addSliceErrorHandler();
    // Calls a handler above; `message` goes last.
    void failWithMessage(const char* handler, const std::string& message, const Position& pos);
    std::vector<IR::Value> locationArguments(const Position& pos);
    void reportAndExit(const std::string& format, std::vector<IR::Value> args, int code);

    // The place of what `value?` gives; returns from the function on failure.
    Place tryPlace(TryExpression& node);
    void copyValue(const Place& to, const Place& from, const TypePtr& type);
    // The static record of a function that captures nothing.
    IR::Value functionRecord(const std::string& function);
    // The record of a lambda with captures, at a new place in the function's
    // frame if nothing can keep it, else from malloc.
    IR::Value closure(LambdaExpression& node, bool onStack);
    // True if the function (or variable's block) may keep the function value
    // in `name` after it returns: it's used other than by calling it.
    bool keeps(const std::string& name, Statement* body);
    bool keepsArgument(const std::string& function, size_t index);
    // A string literal's address, and one of the two names of a bool or the
    // name of an enum's value.
    IR::Value stringAddress(const std::string& text);
    IR::Value valueName(const IR::Value& value, const TypePtr& type);
    IR::Value call(const std::string& function, std::vector<IR::Value> args, Size result, std::vector<bool> argFloat = {});
    // printf(text) with `end` added after it.
    void printInterpolated(InterpolatedString& node, const std::string& end);
    void interpolationArguments(InterpolatedString& node, std::string& format, std::vector<IR::Value>& args,
                                std::vector<bool>& argFloat);

    void emit(IR::Instruction instruction);
    // Visits a statement with its line as the current line, then restores
    // the enclosing statement's (so a loop's closing jump keeps its line).
    void visitStatement(Statement* statement);
    std::string displayPath(const std::filesystem::path& path) const;
    IR::Value newTemp(Size size, const std::string& name = "");
    // The arguments of `node`, appended to a call instruction.
    bool callArguments(Call& node, IR::Instruction& in);
    // Source type and line of a variable's temp, for debuggers (-g).
    void describeTemp(const IR::Value& temp, const std::string& type, uint32_t line, bool indirect = false);
    std::string newLabel(const std::string& prefix);
    IR::Value lookupVariable(const std::string& name);
    std::string internString(const std::string& str);

    void notImplemented(const std::string& what, const Position& pos);

private:
    struct LoopLabels {
        std::string continueLabel;
        std::string breakLabel;
        // How many destroy scopes were open at the loop (break / continue
        // destroy the objects of the scopes inside it).
        size_t destroyDepth{ 0 };
    };

    // Local objects whose class has destroy(), per open block: destroyed in
    // reverse order when the block ends, and by return / break / continue.
    struct Destructible {
        Place place;
        // "Class.destroy", then its ancestors' (StructLayout::destroyChain).
        std::vector<std::string> destroy;
        Statement* deferred{ nullptr }; // a `defer`'s statement instead
    };
    std::vector<std::vector<Destructible>> m_destroyScopes;
    // Destroy the objects of scopes [depth, end), innermost first, except
    // the one at `keep` (moved out by `return`).
    void destroyScopes(size_t depth, const IR::Value& keep = {});
    void callDestroy(const Destructible& object);

    IR::Program m_program;
    IR::Function* m_function{ nullptr };
    uint32_t m_line{ 0 };   // source line stamped on emitted instructions
    std::unordered_map<std::string, IR::Value> m_locals;
    std::unordered_map<std::string, IR::Value> m_globals;

    // Array parameters: the caller's array, as its first element's address
    // and its element count (two IR parameters).
    struct ArrayParameter {
        IR::Value pointer;
        IR::Value size;
    };
    std::unordered_map<std::string, ArrayParameter> m_arrayParameters;
    // A slice's (address, size): address() evaluates it, and the arraySize()
    // that follows takes the size from here.
    std::unordered_map<const SliceExpression*, IR::Value> m_sliceSizes;
    IR::Value evaluateSlice(SliceExpression& node);
    // Strings made for a call's arguments, freed after it.
    std::vector<IR::Value> m_temporaryStrings;
    // Every function's definition by name, and what keepsArgument() found.
    std::unordered_map<std::string, FunctionDefinition*> m_definitions;
    std::map<std::pair<std::string, size_t>, bool> m_keeps;
    const Expression* m_stackClosure{ nullptr };
    CompoundStatement* m_blockOf{ nullptr }; // the block being built
    std::unordered_map<std::string, std::string> m_functionRecords; // record -> function
    // Object parameters: the address of the caller's copy.
    std::unordered_map<std::string, IR::Value> m_objectParameters;
    // A function returning an object gets the address to build it at as a
    // hidden first parameter.
    IR::Value m_returnSlot;
    // Where the next call returning an object should build it (a stack
    // object or an address), instead of a temporary; consumed by visit(Call).
    IR::Value m_resultTarget;
    // The target's current value while a compound assignment's new value is
    // computed (see visit(CompoundValue)).
    IR::Value m_compoundValue;
    std::vector<LoopLabels> m_loops;
    uint64_t m_labelIndex{ 0 };

    IR::Value m_result;  // set by expression visit() methods
    ErrorHandler* m_errorHandler{ nullptr };
    Options m_options;
    uint64_t m_stringIndex{ 0 };
};

} // namespace Fractal
