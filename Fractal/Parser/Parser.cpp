// Parser.cpp
// Contains the Parser Class method implementations

#include "Parser.h"
#include "Types/Type.h"

namespace Fractal {

uint8_t tokenBindingPower(const Token& token) {
    switch (token.type) {
        case DOT:
        case LEFT_BRACKET:
        case ARROW:           return 110;
        case AT:
        case AMPERSAND:       return 100;
        case STAR:
        case SLASH:           return 80;
        case PLUS:
        case MINUS:           return 70;
        case GREATER:
        case LESS:
        case GREATER_EQUAL:
        case LESS_EQUAL:      return 60;
        case EQUAL_EQUAL:
        case BANG_EQUAL:      return 50;
        case AND:             return 40;
        case OR:              return 30;
        case EQUAL:           return 20;
        default:              return 0;
    }
}

const StatementList& Parser::statements() const { return m_programFile.statements; }
const DefinitionList& Parser::definitions() const { return m_programFile.definitions; }
ProgramFile& Parser::program() { return m_programFile; }

void Parser::advance() {
    m_currentIndex++;
    if (m_currentIndex < (int32_t)m_tokenList.size())
        m_currentToken = &m_tokenList[m_currentIndex];
}

void Parser::pushStatement(StatementPtr statement) {
    m_programFile.statements.push_back(std::move(statement));
}

void Parser::pushDefinition(DefinitionPtr definition) {
    m_programFile.definitions.push_back(std::move(definition));
}

// Reports a parse error unless the parser is already recovering from one.
// Suppressing errors until synchronize() runs avoids a cascade of follow-up
// errors caused by the first one.
void Parser::reportError(const Error& error) {
    if (m_panicMode) return;
    m_panicMode = true;
    m_errorHandler->reportError(error);
}

// Panic-mode recovery: skip tokens until a likely statement or definition
// boundary, then resume parsing so later, independent errors are reported too.
void Parser::synchronize() {
    while (!match(SPECIAL_EOF)) {
        if (match(SEMICOLON)) { advance(); break; }
        if (match(RIGHT_BRACE) || match(FUNCTION) || match(LET) || match(CONST)
            || match(CLASS) || match(RETURN) || match(IF) || match(WHILE)
            || match(LOOP) || match(AT))
            break;
        // `<define>` / `<!define>` delimit the definition block.
        if (match(LESS) && (peek().value == "define"
                            || (peek().type == BANG && peek(2).value == "define")))
            break;
        advance();
    }
    m_panicMode = false;
}

// Describes a token for error messages: "'}'", "'x'" or "end of file".
static std::string describe(const Token& token) {
    if (token.type == SPECIAL_EOF) return "end of file";
    return "'" + token.value + "'";
}

void Parser::consume(TokenType type, const std::string& errorMessage) {
    // Name the define markers as a whole rather than as their first '<'.
    auto found = [&]() {
        if (atDefineEnd()) return std::string("'<!define>'");
        return describe(currentToken());
    };
    if (currentToken().type == type) {
        advance();
    } else if (type == SEMICOLON && m_currentIndex > 0) {
        // A missing ';' belongs right after the previous token, not at the
        // start of whatever follows (often on the next line).
        Position after = previous().position;
        after.startIndex = after.endIndex;
        reportError({ errorMessage + ", found " + found(), after });
    } else {
        reportError({ errorMessage + ", found " + found(), currentToken().position });
    }
}

bool Parser::match(TokenType type) { return currentToken().type == type; }

const Token& Parser::previous() const {
    return m_tokenList[m_currentIndex > 0 ? m_currentIndex - 1 : 0];
}

bool Parser::atDefineEnd() const {
    return currentToken().type == LESS && peek().type == BANG && peek(2).value == "define";
}
const Token& Parser::currentToken() const { return *m_currentToken; }

const Token& Parser::peek(uint32_t depth) const {
    if (m_currentIndex + depth < m_tokenList.size())
        return m_tokenList[m_currentIndex + depth];
    return m_tokenList[m_tokenList.size() - 1];
}

TypePtr Parser::parseType() {
    switch (currentToken().type) {
        case LEFT_PARENTHESIS: {
            advance();
            TypePtr type = parseType();
            consume(RIGHT_PARENTHESIS, "Expected ')'");
            return std::make_shared<PointerType>(type);
        }
        case LEFT_BRACKET: {
            size_t size = 0;
            advance();
            TypePtr type = parseType();
            if (match(COMMA)) {
                advance();
                const Token& sizeToken = currentToken();
                int64_t value = 0;
                if (sizeToken.type != TYPE_INTEGER || !parseInteger(sizeToken, value) || value <= 0)
                    reportError({ "Expected a positive integer array size", sizeToken.position });
                else
                    size = (size_t)value;
                advance();
            }
            consume(RIGHT_BRACKET, "Expected ']'");
            return std::make_shared<ArrayType>(type, size);
        }
        default: {
            if (!isTypeToken(currentToken())) {
                Token* typeToken = m_currentToken;
                advance();
                return std::make_shared<UserDefinedType>(typeToken->value);
            }
            BasicType type = getBasicType(currentToken());
            advance();
            return fundamental(type);
        }
    }
}

// -- EXPRESSIONS ------------------------------------------------------------

ExpressionPtr Parser::parseExpression(BindingPower bindingPower) {
    Token* token = m_currentToken;
    advance();
    ExpressionPtr left = nud(*token);
    if (!left) return nullptr;
    while (tokenBindingPower(currentToken()) > bindingPower) {
        token = m_currentToken;
        advance();
        // led consumes ownership of `left` and returns a new node wrapping it.
        left = led(*token, std::move(left));
    }
    return left;
}

ExpressionPtr Parser::nud(const Token& token) {
    switch (token.type) {
        case TYPE_INTEGER:
        case TYPE_FLOAT:
        case STRING_LITERAL:
        case CHARACTER_LITERAL:
            return expressionLiteral(token);
        case MINUS:
        case BANG:
        case TILDE:
            return expressionUnary(token);
        case LEFT_PARENTHESIS:
            return expressionGroup(token);
        case IDENTIFIER:
            return expressionIdentifier(token);
        case LEFT_BRACKET:
            return expressionArray(token);
        case AT:
            return expressionDereference(token);
        case AMPERSAND:
            return expressionAddressOf(token);
        default:
            // `token` was already consumed: report at it, not at the next one.
            reportError({ "Expected an expression, found " + describe(token), token.position });
            return nullptr;
    }
}

ExpressionPtr Parser::expressionLiteral(const Token& token) {
    switch (token.type) {
        case TYPE_INTEGER: {
            int64_t value = 0;
            if (!parseInteger(token, value)) {
                reportError({ "Integer literal is out of range", token.position });
                return nullptr;
            }
            return std::make_unique<IntegerLiteral>(value, token.position);
        }
        case TYPE_FLOAT: {
            try {
                return std::make_unique<FloatLiteral>(std::stod(token.value), token.position);
            } catch (const std::exception&) {
                reportError({ "Float literal is out of range", token.position });
                return nullptr;
            }
        }
        case STRING_LITERAL:
            return std::make_unique<StringLiteral>(token.value, token.position);
        case CHARACTER_LITERAL:
            return std::make_unique<CharacterLiteral>(token.value, token.position);
        default: return nullptr;
    }
}

// Parses the digits of an integer token into `out`. Returns false if the value
// does not fit in 64 bits, instead of letting std::stoi throw.
bool Parser::parseInteger(const Token& token, int64_t& out) {
    try {
        out = std::stoll(token.value);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

ExpressionPtr Parser::expressionDereference(const Token& token) {
    ExpressionPtr expr = parseExpression(100);
    return std::make_unique<DereferenceExpression>(std::move(expr), token.position);
}

ExpressionPtr Parser::expressionAddressOf(const Token& token) {
    if(currentToken().type == KEY_NULL) {
        auto to_ret = std::make_unique<NullPointer>(currentToken().position);
        advance();
        return to_ret;
    }
    ExpressionPtr expr = parseExpression(100);
    return std::make_unique<AddressOfExpression>(std::move(expr), token.position);
}

ExpressionPtr Parser::expressionUnary(const Token& token) {
    ExpressionPtr expression = parseExpression(100); // Need high binding power
    return std::make_unique<UnaryOperation>(token, std::move(expression));
}

ExpressionPtr Parser::expressionGroup(const Token& token) {
    (void)token;
    ExpressionPtr expression = parseExpression();
    if (currentToken().type != RIGHT_PARENTHESIS) {
        reportError({ "Expected ')' to close '(', found " + describe(currentToken()),
                      currentToken().position });
        return nullptr;
    }
    // Skip ')'
    advance();
    return expression;
}

ExpressionPtr Parser::expressionIdentifier(const Token& token) {
    if (match(LEFT_PARENTHESIS))
        return expressionCall(token);
    return std::make_unique<Identifier>(token);
}

ExpressionPtr Parser::expressionCall(const Token& token) {
    advance();

    ArgumentList argList;

    // Parse arguments
    while (!match(RIGHT_PARENTHESIS) && !match(SPECIAL_EOF)) {
        argList.push_back(std::make_unique<Argument>("", parseExpression()));
        if (match(COMMA)) advance();
        else if (!match(RIGHT_PARENTHESIS)) break;
    }

    consume(RIGHT_PARENTHESIS, "Expected ')'");
    return std::make_unique<Call>(token, std::move(argList));
}

ExpressionPtr Parser::expressionArray(const Token& token) {
    std::vector<ArrayElement> expressions;
    while (!match(RIGHT_BRACKET) && !match(SPECIAL_EOF)) {
        Position first = currentToken().position;
        ExpressionPtr expr = parseExpression();
        // The element spans from its first token to the end of its last one.
        Position second = first;
        second.endIndex = previous().position.endIndex;
        expressions.push_back(ArrayElement{ std::move(expr), second });
        if (match(COMMA)) advance();
        else if (!match(RIGHT_BRACKET)) break;
    }

    consume(RIGHT_BRACKET, "Expected ']' to close the array");
    return std::make_unique<ArrayList>(std::move(expressions), token.position);
}

ExpressionPtr Parser::led(const Token& token, ExpressionPtr left) {
    switch (token.type) {
        case PLUS:
        case MINUS:
        case STAR:
        case GREATER:
        case LESS:
        case EQUAL_EQUAL:
        case BANG_EQUAL:
        case GREATER_EQUAL:
        case LESS_EQUAL:
        case OR:
        case AND:
        case SLASH: {
            BindingPower bindingPower = tokenBindingPower(token);
            ExpressionPtr right = parseExpression(bindingPower);
            return std::make_unique<BinaryOperation>(std::move(left), token, std::move(right));
        }
        case EQUAL: {
            BindingPower bindingPower = tokenBindingPower(token);
            ExpressionPtr right = parseExpression(bindingPower);
            return std::make_unique<Assignment>(std::move(left), token, std::move(right));
        }
        case ARROW:
        case DOT: {
            BindingPower bindingPower = tokenBindingPower(token);
            ExpressionPtr right = parseExpression(bindingPower);
            return std::make_unique<MemberAccess>(std::move(left), token, std::move(right));
        }
        case LEFT_BRACKET: {
            // The brackets delimit the index, so parse a full expression
            // inside them (`a[i + 1]`), not one at '['s binding power.
            ExpressionPtr index = parseExpression();
            consume(RIGHT_BRACKET, "Expected ']' to close the index");
            return std::make_unique<IndexExpression>(std::move(left), token, std::move(index));
        }
        default:
            return nullptr;
    }
}

// -- STATEMENTS -------------------------------------------------------------

#define CONSUME_SEMICOLON() consume(SEMICOLON, "Expected ';'")
#define CONSUME_DOUBLE_ARROW() consume(DOUBLE_ARROW, "Expected '=>'")

StatementPtr Parser::parseStatement() {
    switch (currentToken().type) {
        case SEMICOLON:   return statementNull();
        case LEFT_BRACE:  return statementCompound();
        case RETURN:      return statementReturn();
        case IF:          return statementIf();
        case LOOP:        return statementLoop();
        case WHILE:       return statementWhile();
        case BREAK:       return statementBreak();
        case CONTINUE:    return statementContinue();
        case LET:
        case CONST:
            // Local variable definition
            return definitionVariable(false);
        case FUNCTION:
        case CLASS: {
            Token token = currentToken();
            reportError({ "'" + token.value + "' definitions must be inside <define> ... <!define>",
                          token.position });
            // Parse and drop the whole definition so its body does not
            // produce follow-up errors.
            parseDefinition();
            return std::make_unique<NullStatement>();
        }
        default: break;
    }
    return statementExpression();
}

StatementPtr Parser::statementNull() {
    advance();
    return std::make_unique<NullStatement>();
}

StatementPtr Parser::statementReturn() {
    Token* token = m_currentToken;
    advance();
    // `return;` (no value) leaves a function without a return type.
    ExpressionPtr value = match(SEMICOLON) ? nullptr : parseExpression();
    StatementPtr statement = std::make_unique<ReturnStatement>(std::move(value), *token);
    CONSUME_SEMICOLON();
    return statement;
}

StatementPtr Parser::statementExpression() {
    Position pos = currentToken().position;
    ExpressionPtr expression = parseExpression();
    pos.endIndex = previous().position.endIndex;
    CONSUME_SEMICOLON();
    return std::make_unique<ExpressionStatement>(std::move(expression), pos);
}

StatementPtr Parser::statementCompound() {
    // Skip '{'
    uint32_t openLine = currentToken().position.line;
    advance();

    StatementList statements;

    // Stop at `<!define>` too: a missing '}' should be reported there, not
    // as a confusing "expected an expression" on the define marker.
    while (!match(RIGHT_BRACE) && !match(SPECIAL_EOF) && !atDefineEnd()) {
        statements.push_back(parseStatement());
        if (m_panicMode) synchronize();
    }

    consume(RIGHT_BRACE, "Expected '}' to close the block opened on line " + std::to_string(openLine));
    return std::make_unique<CompoundStatement>(std::move(statements));
}

StatementPtr Parser::statementIf() {
    advance();
    ExpressionPtr condition = parseExpression();
    CONSUME_DOUBLE_ARROW();
    StatementPtr ifBody = parseStatement();
    StatementPtr elseBody = nullptr;
    if (match(ELSE)) {
        advance();
        elseBody = parseStatement();
    }
    return std::make_unique<IfStatement>(std::move(condition), std::move(ifBody), std::move(elseBody));
}

StatementPtr Parser::statementLoop() {
    advance();
    StatementPtr loopBody = parseStatement();
    return std::make_unique<LoopStatement>(std::move(loopBody));
}

StatementPtr Parser::statementWhile() {
    advance();
    ExpressionPtr condition = parseExpression();
    CONSUME_DOUBLE_ARROW();
    StatementPtr loopBody = parseStatement();
    return std::make_unique<WhileStatement>(std::move(condition), std::move(loopBody));
}

StatementPtr Parser::statementBreak() {
    Token* token = m_currentToken;
    advance();
    CONSUME_SEMICOLON();
    return std::make_unique<BreakStatement>(*token);
}

StatementPtr Parser::statementContinue() {
    Token* token = m_currentToken;
    advance();
    CONSUME_SEMICOLON();
    return std::make_unique<ContinueStatement>(*token);
}

// -- DEFINITIONS ------------------------------------------------------------

void Parser::handleDefinitions() {
    // Skip '<define>'
    advance(); advance(); advance();

    DefinitionPtr ptr;
    while ((ptr = parseDefinition()) != nullptr) {
        pushDefinition(std::move(ptr));
        if (m_panicMode) synchronize();
    }

    if (!(currentToken().type == LESS && peek().type == BANG
          && peek(2).value == "define" && peek(3).type == GREATER)) {
        reportError(
            { "Expected end of definition set '<!define>'", currentToken().position });
    } else {
        advance(); advance(); advance(); advance();
    }
}

DefinitionPtr Parser::parseDefinition() {
    switch (currentToken().type) {
        case AT:       return parseDecoratedDefinition();
        case FUNCTION: return definitionFunction();
        case LET:
        case CONST:    return definitionVariable(true);
        case CLASS:    return definitionClass();
        default:       return nullptr;
    }
}

DefinitionPtr Parser::parseDecoratedDefinition() {
    advance();
    Decorator decorator = Decorator::None;
    if (currentToken().value == "internal") decorator = Decorator::Internal;
    else if (currentToken().value == "external") decorator = Decorator::External;
    else {
        // Report it, then keep parsing the definition it decorates.
        reportError({ "Unknown decorator '@" + currentToken().value
                          + "' (expected @external or @internal)",
                      currentToken().position });
    }
    advance();
    Token defToken = currentToken();
    DefinitionPtr definition = parseDefinition();
    if (!definition) {
        reportError({ "Expected a definition after the decorator, found " + describe(defToken),
                      defToken.position });
        return nullptr;
    }
    return std::make_unique<DecoratedDefinition>(decorator, std::move(definition));
}

DefinitionPtr Parser::definitionFunction() {
    // Skip 'fn'
    advance();

    TypePtr returnType = std::make_shared<FundamentalType>(BasicType::Null);

    Token* nameToken = m_currentToken;
    consume(IDENTIFIER, "Expected a function name after 'fn'");
    ParameterList parameterList;

    if (match(LEFT_PARENTHESIS)) {
        advance();
        while (!match(RIGHT_PARENTHESIS) && !match(SPECIAL_EOF)) {
            Token* paramToken = m_currentToken;
            consume(IDENTIFIER, "Expected parameter name");
            consume(COLON, "Expected ':' after parameter name to specify the parameter type");
            parameterList.push_back(std::make_unique<Parameter>(*paramToken, parseType(), nullptr));
            if (match(COMMA)) advance();
            else if (!match(RIGHT_PARENTHESIS)) break;
        }
        consume(RIGHT_PARENTHESIS, "Expected ')' after function arguments");
    }

    if (match(COLON)) {
        advance();
        returnType = parseType();
    }

    return std::make_unique<FunctionDefinition>(
        *nameToken, std::move(parameterList), returnType, parseStatement());
}

DefinitionPtr Parser::definitionVariable(bool isGlobal) {
    bool isConst = false;
    if (match(CONST))
        isConst = true;
    advance();

    TypePtr variableType = std::make_shared<FundamentalType>(BasicType::None);
    ExpressionPtr initializer = nullptr;
    Token* nameToken = m_currentToken;

    consume(IDENTIFIER, "Expected a variable name");

    bool specifiedType = false;
    if (match(COLON)) {
        specifiedType = true;
        advance();
        variableType = parseType();
    }

    if (match(EQUAL)) {
        advance();
        initializer = parseExpression();
    } else if (!specifiedType) {
        reportError(
            { "A type must be specified if no initializer is given", currentToken().position });
    }

    CONSUME_SEMICOLON();

    return std::make_unique<VariableDefinition>(
        *nameToken, variableType, std::move(initializer), isConst, isGlobal);
}

DefinitionPtr Parser::definitionClass() {
    advance();
    Token* nameToken = m_currentToken;
    consume(IDENTIFIER, "Expected class name");
    consume(LEFT_BRACE, "Expected '{' after class name");

    MemberList classMembers;

    while (!match(RIGHT_BRACE) && !match(SPECIAL_EOF)) {
        if (match(PUBLIC)) {
            advance();
            DefinitionPtr def = parseDefinition();
            if (def == nullptr) break;
            classMembers.push_back({ std::move(def), ClassDecoration::Public });
        } else if (match(PRIVATE)) {
            advance();
            DefinitionPtr def = parseDefinition();
            if (def == nullptr) break;
            classMembers.push_back({ std::move(def), ClassDecoration::Private });
        } else {
            reportError({ "Class members must start with 'public' or 'private', found "
                              + describe(currentToken()),
                          currentToken().position });
            advance();
        }
    }

    consume(RIGHT_BRACE, "Expected '}'");

    return std::make_unique<ClassDefinition>(nameToken->value, std::move(classMembers));
}

bool Parser::parse(const TokenList& tokens) {
    // Reset Values
    m_currentIndex = -1;
    m_tokenList = tokens;
    m_programFile = ProgramFile{};
    m_panicMode = false;
    advance();
    while (currentToken().type != SPECIAL_EOF) {
        if (currentToken().type == LESS && peek().value == "define" && peek(2).type == GREATER) {
            handleDefinitions();
            if (m_panicMode) synchronize();
            continue;
        }
        pushStatement(parseStatement());
        if (m_panicMode) synchronize();
    }
    return !m_errorHandler->hasErrors();
}

} // namespace Fractal
