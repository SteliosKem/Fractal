// Nodes.h
// Contains the definitions of all Abstract Syntax Tree Nodes
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once
#include "Common.h"
#include "Lexer/Token.h"
#include "Visitor.h"
#include <iostream>
#include <unordered_map>

namespace Fractal {

// Visitor double-dispatch boilerplate. Each concrete node ends up with one
// of these depending on which visitor hierarchy it belongs to.
#define EXPR_ACCEPT() void accept(ExpressionVisitor& v) override { v.visit(*this); }
#define STMT_ACCEPT() void accept(StatementVisitor& v) override { v.visit(*this); }

	enum class Decorator {
		None,
		External,
		Internal,
	};


	// Base Classes
	class Expression {
	public:
		virtual ~Expression() = default;
		virtual void accept(ExpressionVisitor& v) = 0;
		virtual void print() const {}
		TypePtr expressionType;
		// Set once the SemanticAnalyzer has checked it, so code it builds from
		// checked expressions isn't checked twice.
		bool analyzed{ false };
	};

	class Statement {
	public:
		virtual ~Statement() = default;
		virtual void accept(StatementVisitor& v) = 0;
		virtual void print(uint8_t indent = 0) const {}
		// 1-based source line the statement (or definition) starts on; 0 if
		// unknown. Set by the parser; carried into the IR and the assembly as
		// line markers.
		uint32_t line{ 0 };
	};

	// Derives from Statement in order to be able to create variables in local scope
	class Definition : public Statement {
	public:
		virtual ~Definition() = default;
		virtual void print(uint8_t indent = 0) const override {}
		virtual std::string getName() const { return ""; };
	};

	// AST nodes are uniquely owned: a parent expression owns its children, a
	// CompoundStatement owns its statements, etc. unique_ptr makes that
	// ownership explicit and removes the atomic refcount overhead of shared_ptr.
	using ExpressionPtr = std::unique_ptr<Expression>;
	using StatementPtr = std::unique_ptr<Statement>;
	using DefinitionPtr = std::unique_ptr<Definition>;

	using StatementList = std::vector<StatementPtr>;
	using DefinitionList = std::vector<DefinitionPtr>;

	//
	// Expressions
	//

	class IntegerLiteral : public Expression {
	public:
		IntegerLiteral(int64_t value, const Position& position) : value{ value }, position{ position } {}
		EXPR_ACCEPT()
		void print() const override { std::cout << value; }
	public:
		int64_t value;
		Size size{Size::DWord};
		Position position;
		bool isBoolean{ false }; // `true` / `false`
	};

	// The current value of a compound assignment's target: `x += 1` is
	// analyzed as `x = <current value of x> + 1`, so the target is evaluated
	// once. `target` is the assignment's left side (not owned).
	class CompoundValue : public Expression {
	public:
		explicit CompoundValue(Expression* target) : target{ target } {}
		EXPR_ACCEPT()
		void print() const override { std::cout << "<current>"; }
	public:
		Expression* target;
	};

	class NullPointer : public Expression {
	public:
		NullPointer(const Position& position) : position{ position } {}
		EXPR_ACCEPT()
		void print() const override { std::cout << "Null Pointer"; }
	public:
		Position position;
	};

	class FloatLiteral : public Expression {
	public:
		FloatLiteral(double value, const Position& position) : value{ value }, position{ position } {}
		EXPR_ACCEPT()
		void print() const override { std::cout << value; }
	public:
		double value;
		Size size{Size::DWord};
		Position position;
	};

	class StringLiteral : public Expression {
	public:
		StringLiteral(const std::string& value, const Position& position) : value{ value }, position{ position } {}
		EXPR_ACCEPT()
		void print() const override { std::cout << '"' << value << '"'; }
	public:
		std::string value;
		Position position;
	};

	class CharacterLiteral : public Expression {
	public:
		CharacterLiteral(std::string value, const Position& position) : value{ value }, position{ position } {}
		EXPR_ACCEPT()
		void print() const override { std::cout << "'" << value << "'"; }
	public:
		std::string value;
		Position position;
	};

	struct ArrayElement {
		ExpressionPtr expression;
		Position pos;
	};

	class ArrayList : public Expression {
	public:
		ArrayList(std::vector<ArrayElement> elements, const Position& position = {})
			: elements{ std::move(elements) }, position{ position } {}
		EXPR_ACCEPT()
		void print() const override {
			std::cout << "Array [";
			for (auto& element : elements) {
				element.expression->print();
				std::cout << ", ";
			}
			std::cout << ']';
		}
	public:
		std::vector<ArrayElement> elements;
		TypePtr elementType{ nullptr };
		Position position; // the opening '['
	};

	// `Vec { x: 1, y: 2 }`: an object of a class with some fields given;
	// the others get their initial value (or 0).
	struct ObjectLiteralField {
		Token name;
		ExpressionPtr value;
		// Set by the SemanticAnalyzer.
		int64_t offset{ 0 };
		TypePtr type{ nullptr };
	};

	class ObjectLiteral : public Expression {
	public:
		ObjectLiteral(const Token& classToken, std::vector<ObjectLiteralField> fields)
			: classToken{ classToken }, fields{ std::move(fields) } {}
		EXPR_ACCEPT()
		void print() const override {
			std::cout << classToken.value << " {";
			for (auto& field : fields) {
				std::cout << ' ' << field.name.value << ": ";
				field.value->print();
				std::cout << ',';
			}
			std::cout << " }";
		}
	public:
		Token classToken;
		std::vector<ObjectLiteralField> fields;
		// `List::<i64> { }`: the generic class's type arguments.
		std::vector<TypePtr> typeArgs;
		// `P(args)` for a class with `init(...)`: the analyzer makes it this
		// literal (fields at their initial values) plus the call `P.init`
		// (a Call without the `this` argument; the IRBuilder passes the
		// object's address first).
		ExpressionPtr initCall;
	};

	// `Node.Value2("text")` / `Node.Empty` for an enum whose variants carry
	// values: an object holding the variant's tag and value. Made by the
	// SemanticAnalyzer from the `Node.Value2(...)` the parser read.
	class EnumValue : public Expression {
	public:
		EnumValue(const EnumInfo* info, size_t variant, ExpressionPtr payload, const Position& position)
			: info{ info }, variant{ variant }, payload{ std::move(payload) }, position{ position } {}
		EXPR_ACCEPT()
		void print() const override {
			std::cout << info->name << '.' << info->values[variant].first;
			if (payload) { std::cout << '('; payload->print(); std::cout << ')'; }
		}
	public:
		const EnumInfo* info;
		size_t variant;
		ExpressionPtr payload; // null for a variant without a value
		Position position;     // the variant's name
	};

	// `x.extract(Value2)`: the value x carries, checked at run time to be the
	// Value2 variant. Made by the SemanticAnalyzer.
	class EnumExtract : public Expression {
	public:
		EnumExtract(ExpressionPtr object, const EnumInfo* info, size_t variant, const Position& position)
			: object{ std::move(object) }, info{ info }, variant{ variant }, position{ position } {}
		EXPR_ACCEPT()
		void print() const override {
			object->print();
			std::cout << ".extract(" << info->values[variant].first << ')';
		}
	public:
		ExpressionPtr object;
		const EnumInfo* info;
		size_t variant;
		Position position; // `extract`
	};

	class UnaryOperation : public Expression {
	public:
		UnaryOperation(const Token& operatorToken, ExpressionPtr expression)
			: expression{ std::move(expression) }, operatorToken{ operatorToken } {}
		EXPR_ACCEPT()

		void print() const override {
			std::cout << operatorToken.value << '(';
			expression->print();
			std::cout << ')';
		}

	public:
		ExpressionPtr expression;
		Token operatorToken;
	};

	class BinaryOperation : public Expression {
	public:
		BinaryOperation(ExpressionPtr left, const Token& operatorToken, ExpressionPtr right)
			: left{ std::move(left) }, right{ std::move(right) }, operatorToken{ operatorToken } {}
		EXPR_ACCEPT()

		void print() const override {
			std::cout << '(';
			left->print();
			std::cout << ' ' << operatorToken.value << ' ';
			right->print();
			std::cout << ')';
		}

	public:
		ExpressionPtr left;
		ExpressionPtr right;
		Token operatorToken;

		// Pointer arithmetic, filled in by the SemanticAnalyzer. `p + n`
		// multiplies n by the pointee size (rightScale); `n + p` sets
		// leftScale; `p - q` divides the byte difference by resultDivisor.
		int64_t leftScale{ 1 };
		int64_t rightScale{ 1 };
		int64_t resultDivisor{ 1 };
	};

	class Identifier : public Expression {
	public:
		Identifier(const Token& idToken) : idToken{ idToken } {}
		EXPR_ACCEPT()

		void print() const override {
			std::cout << "name '" << idToken.value << "'";
		}

	public:
		Token idToken;
		// `Option::<i64>` (before `.None`): explicit type arguments.
		std::vector<TypePtr> typeArgs;
		// The name of a function, used as a value. `codeAddress`: passed to a
		// C function, which takes the bare address of the code.
		bool isFunction{ false };
		bool codeAddress{ false };
	};

	class Assignment : public Expression {
	public:
		Assignment(ExpressionPtr left, const Token& operatorToken, ExpressionPtr right)
			: left{ std::move(left) }, right{ std::move(right) }, operatorToken{ operatorToken } {}
		EXPR_ACCEPT()

		void print() const override {
			std::cout << "(Assign ";
			left->print();
			std::cout << " = ";
			right->print();
			std::cout << ')';
		}

	public:
		ExpressionPtr left;
		ExpressionPtr right;
		Token operatorToken;
		// `x op= y` (operatorToken is `op=`): after analysis, `right` computes
		// the new value from a CompoundValue standing for the old one.
		bool isCompound() const { return operatorToken.type != EQUAL; }
	};

	class MemberAccess : public Expression {
	public:
		MemberAccess(ExpressionPtr left, const Token& operatorToken, ExpressionPtr right)
			: left{ std::move(left) }, right{ std::move(right) }, operatorToken{ operatorToken } {}
		EXPR_ACCEPT()

		void print() const override {
			std::cout << "(Access ";
			right->print();
			std::cout << " from " << (operatorToken.type == DOT ? "" : "pointer ");
			left->print();
			std::cout << ')';
		}

	public:
		ExpressionPtr left;
		ExpressionPtr right;
		Token operatorToken;
		// Set by the analyzer for a class field: its byte offset in the object.
		int64_t fieldOffset = 0;
	};

	class IndexExpression : public Expression {
	public:
		IndexExpression(ExpressionPtr expr, Token bracketToken, ExpressionPtr index)
			: expr{ std::move(expr) }, bracketToken{ std::move(bracketToken) }, index{ std::move(index) } {}
		EXPR_ACCEPT()
		void print() const override {
			std::cout << "Index ";
			expr->print();
			std::cout << "[";
			index->print();
			std::cout << "]";
		}
	public:
		ExpressionPtr expr;
		Token bracketToken;
		ExpressionPtr index;
		// Set by eliminateBoundsChecks() when the access cannot be out of
		// bounds; the IRBuilder then emits no runtime check.
		bool provenInBounds{ false };
		// Why it isn't, for --performance-notes.
		std::string checkReason;
	};

	// `a[from..to]`: a view of some of an array's elements (its address and
	// size; nothing is copied). Either end may be left out for an array.
	class SliceExpression : public Expression {
	public:
		SliceExpression(ExpressionPtr base, const Token& bracketToken, ExpressionPtr from, ExpressionPtr to, bool inclusive)
			: base{ std::move(base) }, bracketToken{ bracketToken }, from{ std::move(from) }, to{ std::move(to) },
			  inclusive{ inclusive } {}
		EXPR_ACCEPT()
		void print() const override {
			std::cout << "Slice ";
			base->print();
			std::cout << "[";
			if (from) from->print();
			std::cout << (inclusive ? "..=" : "..");
			if (to) to->print();
			std::cout << "]";
		}
	public:
		ExpressionPtr base;
		Token bracketToken;
		ExpressionPtr from;
		ExpressionPtr to;
		bool inclusive;
	};

	// `value?`: the value a Some / Ok carries; None and Err leave the function,
	// returning them.
	class TryExpression : public Expression {
	public:
		TryExpression(ExpressionPtr expr, const Token& token) : expr{ std::move(expr) }, token{ token } {}
		EXPR_ACCEPT()
		void print() const override { expr->print(); std::cout << '?'; }
	public:
		ExpressionPtr expr;
		Token token;
		// Set by the SemanticAnalyzer: the variants of the value's enum, and
		// the function's own enum with the variant to return on failure.
		const EnumInfo* info{ nullptr };
		size_t success{ 0 }, failure{ 0 };
		const EnumInfo* returnInfo{ nullptr };
		size_t returnFailure{ 0 };
	};

	// `$"x = {x}, y = {y:.2}"`: a new string.
	struct InterpolatedPart {
		std::string text;        // the text before the value
		ExpressionPtr value;     // null in the last part
		std::string spec;        // what follows ':' in the braces, or empty
		Position specPosition;
		std::string conversion;  // the printf conversion, set by the analyzer
	};

	class InterpolatedString : public Expression {
	public:
		InterpolatedString(std::vector<InterpolatedPart> parts, const Position& position)
			: parts{ std::move(parts) }, position{ position } {}
		EXPR_ACCEPT()
		void print() const override {
			std::cout << "$\"";
			for (auto& part : parts) {
				std::cout << part.text;
				if (!part.value) continue;
				std::cout << '{';
				part.value->print();
				std::cout << '}';
			}
			std::cout << '"';
		}
	public:
		std::vector<InterpolatedPart> parts;
		Position position;
		// The compiler frees it after the call it is an argument of (one that
		// only reads it, such as println).
		bool temporary{ false };
		// Printed instead of made into a string (code the compiler writes).
		bool printed{ false };
		// A value that has no text is shown as its variant's or type's name
		// instead of being an error (code the compiler writes).
		bool lenient{ false };
	};

	class CastExpression : public Expression {
	public:
		CastExpression(ExpressionPtr expr, TypePtr target) : expr{ std::move(expr) }, target{ target } {}
		EXPR_ACCEPT()
		void print() const override {
			std::cout << "Cast ";
			expr->print();
			std::cout << " to "<< target->typeName();
		}
	public:
		ExpressionPtr expr;
		TypePtr target;
		// A cast written in the source, `i32(x)` (the analyzer inserts the
		// others itself, already checked): where its type name is.
		bool isExplicit{ false };
		Position position{};
	};

	class DereferenceExpression : public Expression {
	public:
		DereferenceExpression(ExpressionPtr expression, const Position& position = {})
			: expr{ std::move(expression) }, position{ position } {}
		EXPR_ACCEPT()
		void print() const override {
			std::cout << "Dereference ";
			expr->print();
		}
	public:
		ExpressionPtr expr;
		Position position;
	};

	class AddressOfExpression : public Expression {
	public:
		AddressOfExpression(ExpressionPtr expression, const Position& position = {})
			: expr{ std::move(expression) }, position{ position } {}
		EXPR_ACCEPT()
		void print() const override {
			std::cout << "Address of ";
			expr->print();
		}
	public:
		ExpressionPtr expr;
		Position position;
	};

	// MISC

	class Argument {
	public:
		Argument(const std::string& name, ExpressionPtr expression)
			: name{ name }, expression{ std::move(expression) } {}
		void print() const {
			std::cout << "arg " << name;
			if (expression) expression->print();
		}
	public:
		std::string name;         // `name: value`, or empty
		ExpressionPtr expression;
		Position position;        // its first token
	};

	using ArgumentPtr = std::unique_ptr<Argument>;
	using ArgumentList = std::vector<ArgumentPtr>;


	class Call : public Expression {
	public:
		Call(const Token& funcToken, ArgumentList argumentList)
			: funcToken{ funcToken }, argumentList{ std::move(argumentList) } {}
		EXPR_ACCEPT()

		void print() const override {
			std::cout << "call '" << funcToken.value << "' (";
			for (auto& arg : argumentList) {
				arg->print();
				std::cout << ", ";
			}
			std::cout << ")";
		}

	public:
		Token funcToken;
		ArgumentList argumentList;
		// `max::<i64>(...)`: explicit type arguments of a generic function.
		std::vector<TypePtr> typeArgs;
		// The callee's signature, set by the SemanticAnalyzer. The IRBuilder
		// uses it to pass array arguments as (pointer, size).
		std::shared_ptr<const FunctionType> calleeType;
		// The callee is a C function (@external): objects follow C's rules.
		bool calleeExternal{ false };
		// A call of a function value (a variable, field or element); null for
		// a call of a named function.
		ExpressionPtr callee;
		// A virtual method called through a pointer (set by the analyzer):
		// the function is entry `virtualSlot` of the vtable whose address is
		// at byte `vtableOffset` of the receiver (the `this` argument).
		int virtualSlot{ -1 };
		int64_t vtableOffset{ 0 };
	};

	//
	// Statements
	//

	class NullStatement : public Statement {
	public:
		STMT_ACCEPT()
		void print(uint8_t indent = 0) const override {
			(void)indent;
			std::cout << "->\n";
		}
	};

	class CompoundStatement : public Statement {
	public:
		CompoundStatement(StatementList statementList) : statements{ std::move(statementList) } {}
		STMT_ACCEPT()
		void print(uint8_t indent = 0) const override {
			(void)indent;
			std::cout << "{\n";
			for (size_t i = 0; i < statements.size(); i++)
				statements[i]->print();
			std::cout << "}\n";
		}
	public:
		StatementList statements;
	};

	// `match subject { 1, 2 => stmt  3 => stmt  else => stmt }`
	struct MatchArm {
		std::vector<ExpressionPtr> values; // empty for `else`
		bool isElse{ false };
		StatementPtr body;
		Position position;                 // the arm's first token
		std::vector<int64_t> constants;    // the values, set by the analyzer
		// `Variant(name) =>`: the variable holding what the variant carries
		// (a VariableDefinition), set by the analyzer.
		StatementPtr binding;
	};

	class MatchStatement : public Statement {
	public:
		MatchStatement(const Token& keyword, ExpressionPtr subject, std::vector<MatchArm> arms)
			: keyword{ keyword }, subject{ std::move(subject) }, arms{ std::move(arms) } {}
		STMT_ACCEPT()
		void print(uint8_t indent = 0) const override {
			(void)indent;
			std::cout << "->  Match ";
			subject->print();
			std::cout << " {\n";
			for (auto& arm : arms) {
				std::cout << "      ";
				if (arm.isElse) std::cout << "else";
				for (size_t i = 0; i < arm.values.size(); i++) {
					if (i) std::cout << ", ";
					arm.values[i]->print();
				}
				std::cout << " => ";
				if (arm.body) arm.body->print();
				std::cout << '\n';
			}
			std::cout << "    }\n";
		}
	public:
		Token keyword;
		ExpressionPtr subject;
		std::vector<MatchArm> arms;
		// Every value of the subject's type has an arm (an `else`, every
		// value of an enum, or both bools). Set by the analyzer.
		bool exhaustive{ false };
		// The subject is an enum whose variants carry values: arms compare
		// its tag. Set by the analyzer.
		bool onTag{ false };
	};

	class IfStatement : public Statement {
	public:
		IfStatement(ExpressionPtr condition, StatementPtr ifBody, StatementPtr elseBody)
			: condition{ std::move(condition) }, ifBody{ std::move(ifBody) }, elseBody{ std::move(elseBody) } {}
		STMT_ACCEPT()
		void print(uint8_t indent = 0) const override {
			(void)indent;
			std::cout << "->  If ";
			if (condition) condition->print();
			std::cout << " then ";
			if (ifBody) ifBody->print();
			if (elseBody) {
				std::cout << "    else ";
				elseBody->print();
			}
		}
	public:
		ExpressionPtr condition;
		StatementPtr ifBody;
		StatementPtr elseBody;
	};

	class LoopStatement : public Statement {
	public:
		LoopStatement(StatementPtr loopBody) : loopBody{ std::move(loopBody) } {}
		STMT_ACCEPT()
		void print(uint8_t indent = 0) const override {
			(void)indent;
			std::cout << "->  Loop ";
			if (loopBody) loopBody->print();
		}
	public:
		StatementPtr loopBody;
	};

	class WhileStatement : public Statement {
	public:
		WhileStatement(ExpressionPtr condition, StatementPtr loopBody)
			: condition{ std::move(condition) }, loopBody{ std::move(loopBody) } {}
		STMT_ACCEPT()
		void print(uint8_t indent = 0) const override {
			(void)indent;
			std::cout << "->  While ";
			if (condition) condition->print();
			std::cout << " do ";
			if (loopBody) loopBody->print();
		}
	public:
		ExpressionPtr condition;
		StatementPtr loopBody;
		// Runs after the body and on `continue` (loops made from `for`).
		StatementPtr step;
	};

	// `for i in 0..n => body`, `for x in values => body`,
	// `for i, x in values => body`.
	class ForStatement : public Statement {
	public:
		ForStatement(const Token& name, ExpressionPtr from, ExpressionPtr to, bool inclusive, StatementPtr body)
			: name{ name }, from{ std::move(from) }, to{ std::move(to) }, inclusive{ inclusive }, body{ std::move(body) } {}
		STMT_ACCEPT()
		void print(uint8_t indent = 0) const override {
			(void)indent;
			std::cout << "->  For '" << name.value << "' in ";
			if (from) from->print();
			if (to) { std::cout << (inclusive ? "..=" : ".."); to->print(); }
			std::cout << " do ";
			if (body) body->print();
			else if (lowered) lowered->print();
		}
	public:
		Token name;
		Token indexName;        // `for i, x`: i (empty value: not given)
		ExpressionPtr from;     // the range's start, or what to loop over
		ExpressionPtr to;       // the range's end; null when looping over elements
		bool inclusive;
		StatementPtr body;
		// The `while` loop the analyzer made of it (it takes the parts above).
		StatementPtr lowered;
	};

	// `defer statement`: runs when the block it's in ends, however it ends.
	class DeferStatement : public Statement {
	public:
		DeferStatement(const Token& token, StatementPtr body) : token{ token }, body{ std::move(body) } {}
		STMT_ACCEPT()
		void print(uint8_t indent = 0) const override {
			(void)indent;
			std::cout << "->  Defer ";
			if (body) body->print();
		}
	public:
		Token token;
		StatementPtr body;
	};

	// A parameter's `where condition`, checked when the function starts.
	class ContractStatement : public Statement {
	public:
		ContractStatement(ExpressionPtr condition, const std::string& message, const Position& position)
			: condition{ std::move(condition) }, message{ message }, position{ position } {}
		STMT_ACCEPT()
		void print(uint8_t indent = 0) const override {
			(void)indent;
			std::cout << "->  Contract ";
			if (condition) condition->print();
			std::cout << '\n';
		}
	public:
		ExpressionPtr condition;
		std::string message;
		Position position;
	};

	class BreakStatement : public Statement {
	public:
		BreakStatement(const Token& token) : token{ token } {}
		STMT_ACCEPT()
		void print(uint8_t indent = 0) const override {
			(void)indent;
			std::cout << "->  Break\n";
		}
	public:
		Token token;
		uint8_t loopIndex{ 0 };
	};

	class ContinueStatement : public Statement {
	public:
		ContinueStatement(const Token& token) : token{ token } {}
		STMT_ACCEPT()
		void print(uint8_t indent = 0) const override {
			(void)indent;
			std::cout << "->  Continue\n";
		}
	public:
		Token token;
		uint8_t loopIndex{ 0 };
	};

	class ExpressionStatement : public Statement {
	public:
		ExpressionStatement(ExpressionPtr expression, const Position& expressionPos)
			: expression{ std::move(expression) }, expressionPos{ expressionPos } {}
		STMT_ACCEPT()
		void print(uint8_t indent = 0) const override {
			(void)indent;
			std::cout << "->  ";
			if (expression) expression->print();
			std::cout << '\n';
		}
	public:
		ExpressionPtr expression;
		Position expressionPos;
	};

	class ReturnStatement : public Statement {
	public:
		ReturnStatement(ExpressionPtr expression, const Token& token)
			: expression{ std::move(expression) }, token{ token } {}
		STMT_ACCEPT()
		void print(uint8_t indent = 0) const override {
			(void)indent;
			std::cout << "->  return ";
			if (expression) expression->print();
			std::cout << '\n';
		}
	public:
		ExpressionPtr expression; // nullptr for `return;`
		Token token;
		// `return p;` of a local object with destroy(): it moves to the
		// caller, so it isn't destroyed here (its unique name). Set by the
		// SemanticAnalyzer.
		std::string movedLocal;
	};


	// MISC

	class Parameter {
	public:
		Parameter(const Token& nameToken, TypePtr type, ExpressionPtr defaultValue)
			: nameToken{ nameToken }, type{ type }, defaultValue{ std::move(defaultValue) } {}
		void print() const {
			std::cout << "parameter " << nameToken.value;
			if (defaultValue) defaultValue->print();
		}
	public:
		Token nameToken;
		TypePtr type;
		ExpressionPtr defaultValue;
		std::string defaultText;   // as written, for signatures
		// `where condition`: what callers must make true.
		ExpressionPtr contract;
		std::string contractText;
		Position contractPosition;
	};

	using ParameterPtr = std::unique_ptr<Parameter>;
	using ParameterList = std::vector<ParameterPtr>;

	//
	// DEFINITIONS
	//

	// A variable of the enclosing function that a lambda uses: copied when the
	// lambda is made.
	struct Capture {
		std::string outerName;  // the variable's name in the enclosing function
		std::string innerName;  // and in the lambda's
		TypePtr type;
		int64_t offset{ 0 };    // where it is in the function value's record
	};
	class FunctionDefinition : public Definition {
	public:
		FunctionDefinition(const Token& nameToken, ParameterList parameterList, TypePtr returnType, StatementPtr functionBody)
			: nameToken{ nameToken }, returnType{ returnType },
			  parameterList{ std::move(parameterList) }, functionBody{ std::move(functionBody) } {}
		STMT_ACCEPT()
		void print(uint8_t indent = 0) const override {
			std::cout << "=>  function '" << nameToken.value << "'(";
			for (auto& parameter : parameterList) {
				std::cout << parameter->nameToken.value << ", ";
			}
			std::cout << "):\n";
			functionBody->print();
			std::cout << "!=> \n";
		}
		std::string getName() const override { return nameToken.value; }
	public:
		Token nameToken;
		TypePtr returnType;
		ParameterList parameterList;
		StatementPtr functionBody;
		// Set when the function was made from the top-level code of this file
		// (see combineFiles): `main` for the main file, the file's name otherwise.
		std::filesystem::path topLevelOf{};
		// For a class method: the class's name, and the method's own name.
		// The analyzer renames nameToken to "Class.method" and adds the hidden
		// `this` parameter.
		std::string methodOf{};
		std::string methodName{};
		// `fn printf(fmt: str, ...)`: more arguments may follow (C functions).
		bool variadic{ false };
		// A method of a generic class's instance: checked and compiled only
		// once something calls it (`analyzed`), so `List<Point>` works even if
		// `List.sort` compares with `<`.
		bool lazy{ false };
		bool analyzed{ false };
		// Defined in a standard library file (unused ones are left out).
		bool fromLibrary{ false };
		// The function of a lambda: takes the function value's record as a
		// hidden last parameter, which holds these.
		std::vector<Capture> captures;
		// `test "name" { ... }`: a test, named `testName`. combineFiles names
		// its function `__test_<n>`; only `Fractal test` runs (and keeps) it.
		std::string testName{};
		// `public virtual f()`: children may override it; calls through a
		// pointer go through the object's vtable. `public override f()`:
		// replaces the virtual method `overrides` ("Parent.f") inherits.
		bool isVirtual{ false };
		bool isOverride{ false };
		std::string overrides{};
	};

	// `fn(x: i32): i32 { ... }` / `fn(x: i32) => x * 2` as an expression.
	class LambdaExpression : public Expression {
	public:
		LambdaExpression(const Token& token, ParameterList parameters, TypePtr returnType, StatementPtr body)
			: token{ token }, parameters{ std::move(parameters) }, returnType{ returnType }, body{ std::move(body) } {}
		EXPR_ACCEPT()
		void print() const override {
			std::cout << "fn(";
			for (auto& parameter : parameters) std::cout << parameter->nameToken.value << ", ";
			std::cout << ") ";
			if (body) body->print();
			if (value) value->print();
		}
	public:
		Token token;
		ParameterList parameters;  // a null type: taken from where it's used
		TypePtr returnType;        // null: none given
		StatementPtr body;         // `{ ... }`, or
		ExpressionPtr value;       // `=> value`
		// Set by the SemanticAnalyzer: the function made of it, and what it
		// captures.
		std::string functionName;
		std::vector<Capture> captures;
		int64_t recordSize{ 0 };
		bool codeAddress{ false }; // see Identifier::codeAddress
	};

	class VariableDefinition : public Definition {
	public:
		VariableDefinition(const Token& nameToken, TypePtr variableType, ExpressionPtr initializer, bool isConst, bool isGlobal)
			: nameToken{ nameToken }, variableType{ variableType },
			  initializer{ std::move(initializer) }, isConst{ isConst }, isGlobal{ isGlobal } {}
		STMT_ACCEPT()
		void print(uint8_t indent = 0) const override {
			std::cout << "=>  " << (isGlobal ? "global " : "local ") << (isConst ? "const " : "") << "variable '" << nameToken.value << "': ";
			if (initializer) initializer->print();
			std::cout << '\n';
		}
		std::string getName() const override { return nameToken.value; }
	public:
		Token nameToken;
		TypePtr variableType;
		ExpressionPtr initializer;
		bool isConst;
		bool isGlobal;
		// Value a global is initialized with in the data section. Computed by
		// the SemanticAnalyzer, which only accepts constant initializers.
		int64_t constantValue{ 0 };
		// For a global array initialized by a literal: every leaf element,
		// flattened in memory order. Empty means zero-initialized.
		std::vector<int64_t> constantValues;
		// For a global object (or array of objects) with an initializer: the
		// scalars it sets, at byte offsets; everything else is 0.
		std::vector<ConstantPiece> constantPieces;
	};

	// `enum Color { Red, Green = 5, Blue }`
	struct EnumMember {
		Token name;
		ExpressionPtr value; // null: one more than the previous value (or 0)
		TypePtr payload;     // `Name(T)`: the type it carries, or null
	};

	class EnumDefinition : public Definition {
	public:
		EnumDefinition(const Token& nameToken, std::vector<EnumMember> members)
			: nameToken{ nameToken }, members{ std::move(members) } {}
		STMT_ACCEPT()
		void print(uint8_t indent = 0) const override {
			(void)indent;
			std::cout << "=>  Enum '" << nameToken.value << "': {";
			for (auto& member : members) std::cout << ' ' << member.name.value << ',';
			std::cout << " }\n";
		}
		std::string getName() const override { return nameToken.value; }
	public:
		Token nameToken;
		std::vector<EnumMember> members;
		// Filled in by the SemanticAnalyzer; enum types point here.
		EnumInfo info;
		// For an enum whose variants carry values: its layout as an object.
		StructLayout layout;
	};

	// `class List<T> { ... }`, `enum Option<T> { ... }`, `fn max<T>(...)`: a
	// template. Its tokens are parsed again for each instance, with the type
	// parameters replaced (Parser::instantiate); the analyzer makes instances
	// as types and calls need them.
	class GenericDefinition : public Definition {
	public:
		enum class Kind { Class, Enum, Function };
		GenericDefinition(Kind kind, const Token& nameToken, std::vector<Token> parameters,
		                  std::vector<Token> tokens, DefinitionPtr templateDefinition)
			: kind{ kind }, nameToken{ nameToken }, parameters{ std::move(parameters) },
			  tokens{ std::move(tokens) }, templateDefinition{ std::move(templateDefinition) } {}
		STMT_ACCEPT()
		void print(uint8_t indent = 0) const override {
			(void)indent;
			std::cout << "=>  Generic '" << nameToken.value << "<";
			for (size_t i = 0; i < parameters.size(); i++) std::cout << (i ? ", " : "") << parameters[i].value;
			std::cout << ">'\n";
		}
		std::string getName() const override { return nameToken.value; }
	public:
		Kind kind;
		Token nameToken;
		std::vector<Token> parameters;
		std::vector<Token> tokens;            // the whole definition, ending in EOF
		DefinitionPtr templateDefinition;     // parsed once with the parameters as names
		// A method with type parameters of its own: its class, and what the
		// class's type parameters are in this instance.
		std::string owner{};
		std::unordered_map<std::string, TypePtr> outerSubstitution{};
		bool fromLibrary{ false };
	};

	// `example square(3) == 9;`: checked by `Fractal test`.
	class ExampleDefinition : public Definition {
	public:
		ExampleDefinition(const Token& token, ExpressionPtr expression, const std::string& text)
			: token{ token }, expression{ std::move(expression) }, text{ text } {}
		STMT_ACCEPT()
		void print(uint8_t indent = 0) const override {
			(void)indent;
			std::cout << "=>  Example " << text << '\n';
		}
	public:
		Token token;
		ExpressionPtr expression;
		std::string text;
	};

	enum class ClassDecoration {
		Public,
		Private,
	};

	using Member = std::pair<DefinitionPtr, ClassDecoration>;
	using MemberList = std::vector<Member>;

	class ClassDefinition : public Definition {
	public:
		ClassDefinition(const Token& nameToken, MemberList definitions, TypePtr parentType = nullptr)
			: className{ nameToken.value }, nameToken{ nameToken }, definitions{ std::move(definitions) },
			  parentType{ std::move(parentType) } {}
		STMT_ACCEPT()
		std::string getName() const override { return className; }
		void print(uint8_t indent = 0) const override {
			(void)indent;
			std::cout << "=>  " << "Class '" << className << "'";
			if (parentType) std::cout << " inherits " << parentType->typeName();
			std::cout << ": {\n";
			for (auto& [definition, decoration] : definitions) {
				std::cout << (decoration == ClassDecoration::Private ? "private " : "public ");
				definition->print();
			}
			std::cout << "}\n";
		}
	public:
		std::string className;
		Token nameToken;
		MemberList definitions;
		// `class Child inherits Parent`: the parent class as written (a
		// UserDefinedType, possibly a generic instance like List<i32>), or null.
		TypePtr parentType;
		// Filled in by the SemanticAnalyzer; types of this class point here.
		StructLayout layout;
		// Set once its fields' initial values are checked (a child needs its
		// parent's first, to copy them into its inherited fields).
		bool initialsChecked{ false };
	};

	class DecoratedDefinition : public Definition {
	public:
		DecoratedDefinition(Decorator decorator, DefinitionPtr definition)
			: decorator{ decorator }, definition{ std::move(definition) } {}
		STMT_ACCEPT()
		void print(uint8_t indent = 0) const override {
			std::cout << "Decorated ";
			definition->print();
		}
		std::string getName() const override { return definition->getName(); }
	public:
		Decorator decorator;
		DefinitionPtr definition;
	};

	// `expects(a: i32, b: (i32)): i32;` at the top of a file: the parameters
	// and return type of the function made from the file's top-level code.
	struct ExpectsClause {
		Token keyword;
		ParameterList parameters;
		TypePtr returnType;
	};

	struct ProgramFile {
		DefinitionList definitions;

		// The code outside <define> / <external>. In the main file it becomes
		// `main`; in any other file a function named after the file, called
		// from other files (see combineFiles).
		StatementList statements;

		// Where the top-level code starts (for errors about the whole of it).
		Position codePosition{};
		std::unique_ptr<ExpectsClause> expects{};
		std::filesystem::path sourcePath{};
		// A standard library file: definitions only (no top-level code), and
		// its functions are left out of programs that don't use them.
		bool isLibrary{ false };
		// A package's file (a library from the project's packages).
		bool isPackage{ false };
		// After combineFiles: every `test` of the program, in source order.
		std::vector<TestCase> tests{};
	};
}