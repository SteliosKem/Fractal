// Parser.h
// Contains the Parser Class definition
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once
#include <unordered_map>
#include "Lexer/Token.h"
#include "Nodes.h"
#include "Error/Error.h"

namespace Fractal {
	using BindingPower = uint8_t;
	BindingPower tokenBindingPower(const Token& token);

	class Parser {
	public:
		Parser(ErrorHandler* errorHandler) : m_errorHandler{ errorHandler } {}

		bool parse(const TokenList& tokens);
		// Parses a template's tokens as the instance `instanceName`, with each
		// type parameter replaced as `substitution` says.
		DefinitionPtr instantiate(const std::vector<Token>& tokens,
		                          const std::unordered_map<std::string, TypePtr>& substitution,
		                          const std::string& instanceName);
		const StatementList& statements() const;
		const DefinitionList& definitions() const;
		ProgramFile& program();
	private:
		// -- Utilities --
		
		// Returns current token from the tokenlist
		const Token& currentToken() const;

		// Updates the index and current token
		void advance();
		const Token& peek(uint32_t depth = 1) const;
		// The token before the current one (the last token consumed).
		const Token& previous() const;
		// True at a `<!define>` or `<!external>` marker.
		bool atSectionEnd() const;
		// True at `<define>` / `<external>`; sets `external` to which.
		bool atSectionStart(bool& external) const;

		bool atRange() const;
		bool atWord(const char* word) const;
		std::string textFrom(int32_t start) const;

		// Return if current token is of the given type
		bool match(TokenType type);

		// If current token matches the given type, advance, else throw error
		void consume(TokenType type, const std::string& errorMessage);

		// -- Error recovery --
		void reportError(const Error& error);
		void synchronize();

		// Is able to return basic types, pointers, arrays etc
		TypePtr parseType();

		void pushStatement(StatementPtr statement);
		void pushDefinition(DefinitionPtr definition);

		// -- EXPRESSIONS --

		ExpressionPtr parseExpression(BindingPower bindingPower = 0);
		// Null Denotation
		ExpressionPtr nud(const Token& token);
		// Left Denotation
		ExpressionPtr led(const Token& token, ExpressionPtr left);
		ExpressionPtr expressionLiteral(const Token& token);
		ExpressionPtr expressionUnary(const Token& token);
		ExpressionPtr expressionGroup(const Token& token);
		ExpressionPtr expressionIdentifier(const Token& token);
		ExpressionPtr expressionCall(const Token& token);
		ExpressionPtr expressionDereference(const Token& token);
		ExpressionPtr expressionAddressOf(const Token& token);
		bool parseInteger(const Token& token, int64_t& out);
		ExpressionPtr expressionArray(const Token& token);
		ExpressionPtr expressionLambda(const Token& token);
		ExpressionPtr expressionInterpolated(const Token& token);

		// -- STATEMENTS --

		StatementPtr parseStatement();
		StatementPtr parseStatementAt();
		StatementPtr statementNull();
		StatementPtr statementReturn();
		StatementPtr statementExpression();
		StatementPtr statementCompound();
		StatementPtr statementIf();
		StatementPtr statementWhile();
		StatementPtr statementLoop();
		StatementPtr statementBreak();
		StatementPtr statementContinue();
		StatementPtr statementFor();
		StatementPtr statementDefer();

		// -- DEFINITIONS --

		// A `<define>` or `<external>` section; every definition in an
		// `<external>` one is a declaration marked @external.
		void handleDefinitions(bool external);
		DefinitionPtr markExternal(DefinitionPtr definition);
		// Parses `expects(...)[: type];` (the current token is 'expects').
		std::unique_ptr<ExpectsClause> parseExpects();
		DefinitionPtr parseDefinition();
		DefinitionPtr parseDefinitionAt();
		DefinitionPtr parseDecoratedDefinition();
		DefinitionPtr definitionFunction();
		DefinitionPtr functionAfterKeyword(const Token* operatorName = nullptr);
		DefinitionPtr genericMethod();
		ParameterList parseParameters(const std::string& expectedName, bool* variadic = nullptr,
		                              bool typesOptional = false);
		DefinitionPtr classOperator();
		DefinitionPtr definitionExample();
		void genericParameters(Token& name, GenericDefinition::Kind kind);
		void closeAngle(const std::string& errorMessage);
		TypePtr unitAfter(BasicType type);
		std::vector<TypePtr> typeArguments();
		DefinitionPtr definitionEnum();
		DefinitionPtr definitionTest();
		StatementPtr statementMatch();
		ExpressionPtr expressionObject(const Token& classToken);
		ExpressionPtr expressionCast(const Token& token, TypePtr target);
		DefinitionPtr classMember();
		DefinitionPtr definitionVariable(bool isGlobal = true);
		DefinitionPtr definitionClass();
	private:
		int32_t m_currentIndex{ -1 };
		Token* m_currentToken{ nullptr };
		TokenList m_tokenList{};

		ProgramFile m_programFile{};

		// True between a reported error and the next synchronize().
		bool m_panicMode{ false };
		// Set while parsing a match's subject: `x {` there is not an object literal.
		bool m_noObjectLiteral{ false };
		// Generics: the parameters of the definition being parsed (a
		// template), and when making an instance, the types replacing them.
		std::vector<Token> m_genericParameters{};
		Token m_genericName{};
		GenericDefinition::Kind m_genericKind{ GenericDefinition::Kind::Class };
		bool m_instantiating{ false };
		bool m_halfGreater{ false }; // the first `>` of the current `>>` closed a type list
		bool m_renameNext{ false };
		std::string m_instanceName{};
		std::unordered_map<std::string, TypePtr> m_substitution{};

		ErrorHandler* m_errorHandler{ nullptr };
	};
}