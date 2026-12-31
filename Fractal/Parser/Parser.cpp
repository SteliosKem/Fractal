// Parser.cpp
// Contains the Parser Class method implementations

#include "Parser.h"
#include "Types/Type.h"

namespace Fractal {

uint8_t tokenBindingPower(const Token& token) {
    switch (token.type) {
        case DOT:
        case LEFT_BRACKET:
        case LEFT_PARENTHESIS: // a call of a function value: `handlers[i](x)`
        case QUESTION:
        case ARROW:           return 110;
        // Unary `@` and `&` parse their operand at 100 (see the nud); as
        // binary operators the bitwise ones bind tighter than comparisons
        // (unlike C), so `x & 1 == 0` is `(x & 1) == 0`.
        case STAR:
        case SLASH:
        case PERCENT:         return 80;
        case PLUS:
        case MINUS:           return 70;
        case LESS_LESS:
        case GREATER_GREATER: return 66;
        case AMPERSAND:       return 65;
        case CAP:             return 64;
        case PIPE:            return 63;
        case GREATER:
        case LESS:
        case GREATER_EQUAL:
        case LESS_EQUAL:      return 60;
        case EQUAL_EQUAL:
        case BANG_EQUAL:      return 50;
        case AND:             return 40;
        case OR:              return 30;
        case EQUAL:
        case PLUS_EQUAL:
        case MINUS_EQUAL:
        case STAR_EQUAL:
        case SLASH_EQUAL:
        case PERCENT_EQUAL:
        case AMPERSAND_EQUAL:
        case PIPE_EQUAL:
        case CAP_EQUAL:
        case LESS_LESS_EQUAL:
        case GREATER_GREATER_EQUAL: return 20;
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
            || match(CLASS) || match(ENUM) || match(RETURN) || match(IF) || match(WHILE)
            || match(MATCH) || match(FOR)
            || match(LOOP) || match(AT) || match(EXPECTS))
            break;
        // `<define>` / `<external>` and their `<!...>` ends delimit sections.
        bool external;
        if (atSectionStart(external) || atSectionEnd())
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
        if (atSectionEnd()) return "'<!" + peek(2).value + ">'";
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

// The source text of the tokens from `start` up to the current one, for
// messages (`n > 0`).
std::string Parser::textFrom(int32_t start) const {
    // Spaces, line breaks and comments between tokens become one space.
    std::string text;
    for (int32_t i = start; i < m_currentIndex; i++) {
        const Token& token = m_tokenList[i];
        if (i > start && token.position.startIndex > m_tokenList[i - 1].position.endIndex) text += ' ';
        text += token.written.empty() ? token.value : token.written;
        if (token.type != INTERPOLATION_START) continue;
        // The whole string is written: go to its end.
        for (int depth = 1; depth > 0 && i + 1 < m_currentIndex;) {
            const TokenType type = m_tokenList[++i].type;
            if (type == INTERPOLATION_START) depth++;
            else if (type == INTERPOLATION_END) depth--;
        }
    }
    return text;
}

// `..`, which is lexed as two dots.
bool Parser::atRange() const { return currentToken().type == DOT && peek().type == DOT; }

// A word that is only special in one place (`in`, `where`, `defer`, ...), so
// programs can still use it as a name.
bool Parser::atWord(const char* word) const {
    return currentToken().type == IDENTIFIER && currentToken().value == word;
}

static bool isSectionName(const Token& token) {
    return token.value == "define" || token.value == "external";
}

bool Parser::atSectionEnd() const {
    return currentToken().type == LESS && peek().type == BANG && isSectionName(peek(2))
        && peek(3).type == GREATER;
}

bool Parser::atSectionStart(bool& external) const {
    external = peek().value == "external";
    return currentToken().type == LESS && isSectionName(peek()) && peek(2).type == GREATER;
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
            if (match(COMMA) && peek().type == IDENTIFIER) { // [T, LIMIT]
                advance();
                std::string name = currentToken().value;
                advance();
                consume(RIGHT_BRACKET, "Expected ']'");
                return std::make_shared<ArrayType>(type, 0, name);
            }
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
        case FUNCTION: { // fn(i32, str): bool
            advance();
            consume(LEFT_PARENTHESIS, "Expected '(' after 'fn' in a function type");
            std::vector<TypePtr> parameters;
            while (!m_panicMode && !match(RIGHT_PARENTHESIS) && !match(SPECIAL_EOF)) {
                // A parameter may be named, for the reader: fn(index: i64).
                if (match(IDENTIFIER) && peek().type == COLON) { advance(); advance(); }
                parameters.push_back(parseType());
                if (match(COMMA)) advance();
                else if (!match(RIGHT_PARENTHESIS)) break;
            }
            consume(RIGHT_PARENTHESIS, "Expected ')' after the parameter types");
            TypePtr returnType = fundamental(BasicType::Null);
            if (match(COLON)) { advance(); returnType = parseType(); }
            return std::make_shared<FunctionType>(returnType, parameters);
        }
        default: {
            if (!isTypeToken(currentToken())) {
                Token typeToken = currentToken();
                advance();
                // A type parameter of the template being made into an instance.
                if (auto it = m_substitution.find(typeToken.value); it != m_substitution.end())
                    return it->second;
                std::vector<TypePtr> arguments;
                if (match(LESS)) arguments = typeArguments();
                return std::make_shared<UserDefinedType>(typeToken.value, nullptr, typeToken.position,
                                                         std::move(arguments));
            }
            BasicType type = getBasicType(currentToken());
            advance();
            return unitAfter(type);
        }
    }
}

// -- EXPRESSIONS ------------------------------------------------------------

ExpressionPtr Parser::parseExpression(BindingPower bindingPower) {
    Token* token = m_currentToken;
    advance();
    ExpressionPtr left = nud(*token);
    if (!left) return nullptr;
    while (left && !atRange() && tokenBindingPower(currentToken()) > bindingPower) {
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
        // `i32(x)`: a cast to a built-in type.
        case KEY_I8: case KEY_I16: case KEY_I32: case KEY_I64:
        case KEY_U8: case KEY_U16: case KEY_U32: case KEY_U64:
        case KEY_F32: case KEY_F64: case KEY_BOOL:
            return expressionCast(token, unitAfter(getBasicType(token)));
        case TRUE:
        case FALSE: {
            auto literal = std::make_unique<IntegerLiteral>(token.type == TRUE ? 1 : 0, token.position);
            literal->isBoolean = true;
            return literal;
        }
        case MINUS:
        case BANG:
        case TILDE:
            return expressionUnary(token);
        case LEFT_PARENTHESIS:
            return expressionGroup(token);
        case IDENTIFIER:
            return expressionIdentifier(token);
        case THIS: // inside a method: the hidden pointer parameter
        case SUPER: // `super.f(...)`: the parent's f, on this object
            return std::make_unique<Identifier>(token);
        case LEFT_BRACKET:
            return expressionArray(token);
        case AT:
            return expressionDereference(token);
        case AMPERSAND:
            return expressionAddressOf(token);
        case FUNCTION:
            return expressionLambda(token);
        case INTERPOLATION_START:
            return expressionInterpolated(token);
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
    bool saved = m_noObjectLiteral;
    m_noObjectLiteral = false; // `match (Vec { }) {` is fine
    ExpressionPtr expression = parseExpression();
    m_noObjectLiteral = saved;
    if (currentToken().type != RIGHT_PARENTHESIS) {
        reportError({ "Expected ')' to close '(', found " + describe(currentToken()),
                      currentToken().position });
        return nullptr;
    }
    // Skip ')'
    advance();
    return expression;
}

// `type(expr)`; `token` (the type's name) was consumed.
ExpressionPtr Parser::expressionCast(const Token& token, TypePtr target) {
    if (!match(LEFT_PARENTHESIS)) {
        reportError({ "Expected '(' after '" + token.value + "' to convert a value, as in "
                          + token.value + "(x)",
                      currentToken().position });
        return nullptr;
    }
    advance();
    ExpressionPtr value = parseExpression();
    if (!value) return nullptr;
    consume(RIGHT_PARENTHESIS, "Expected ')' to close '" + token.value + "('");
    auto cast = std::make_unique<CastExpression>(std::move(value), target);
    cast->isExplicit = true;
    cast->position = token.position;
    return cast;
}

ExpressionPtr Parser::expressionIdentifier(const Token& token) {
    // `T(x)` in a template: a conversion to the type T stands for.
    if (auto it = m_substitution.find(token.value); it != m_substitution.end() && match(LEFT_PARENTHESIS))
        return expressionCast(token, it->second);
    // `Name::<A, B>` then `(` (a generic function), `{` (a generic class's
    // object) or `.` (a generic enum's value).
    if (match(COLON) && peek().type == COLON && peek(2).type == LESS) {
        advance();
        advance();
        std::vector<TypePtr> arguments = typeArguments();
        if (match(LEFT_PARENTHESIS)) {
            ExpressionPtr call = expressionCall(token);
            if (auto* c = dynamic_cast<Call*>(call.get())) c->typeArgs = std::move(arguments);
            return call;
        }
        if (match(LEFT_BRACE)) {
            ExpressionPtr object = expressionObject(token);
            if (auto* o = dynamic_cast<ObjectLiteral*>(object.get())) o->typeArgs = std::move(arguments);
            return object;
        }
        auto id = std::make_unique<Identifier>(token);
        id->typeArgs = std::move(arguments);
        return id;
    }
    if (match(LEFT_PARENTHESIS))
        return expressionCall(token);
    // `Name { }` or `Name { field: ...`: an object literal. (A `{` after a
    // name starts nothing else in an expression; the lookahead keeps typos
    // from turning into confusing object-literal errors.)
    if (match(LEFT_BRACE) && !m_noObjectLiteral
        && (peek().type == RIGHT_BRACE || (peek().type == IDENTIFIER && peek(2).type == COLON)))
        return expressionObject(token);
    return std::make_unique<Identifier>(token);
}

ExpressionPtr Parser::expressionObject(const Token& classToken) {
    advance(); // '{'
    std::vector<ObjectLiteralField> fields;
    while (!match(RIGHT_BRACE) && !match(SPECIAL_EOF)) {
        Token name = currentToken();
        consume(IDENTIFIER, "Expected a field name in the object literal");
        consume(COLON, "Expected ':' after field name '" + name.value + "'");
        ExpressionPtr value = parseExpression();
        if (!value) return nullptr;
        fields.push_back({name, std::move(value)});
        if (match(COMMA)) advance();
        else if (!match(RIGHT_BRACE)) break;
    }
    consume(RIGHT_BRACE, "Expected '}' to close the '" + classToken.value + "' object");
    return std::make_unique<ObjectLiteral>(classToken, std::move(fields));
}

ExpressionPtr Parser::expressionCall(const Token& token) {
    advance();

    ArgumentList argList;

    // Parse arguments
    bool saved = m_noObjectLiteral;
    m_noObjectLiteral = false;
    while (!match(RIGHT_PARENTHESIS) && !match(SPECIAL_EOF)) {
        // `name: value`, for the parameter `name`.
        std::string name;
        Position at = currentToken().position;
        if (match(IDENTIFIER) && peek().type == COLON && peek(2).type != COLON) {
            name = currentToken().value;
            advance();
            advance();
        }
        argList.push_back(std::make_unique<Argument>(name, parseExpression()));
        argList.back()->position = at;
        if (match(COMMA)) advance();
        else if (!match(RIGHT_PARENTHESIS)) break;
    }
    m_noObjectLiteral = saved;

    consume(RIGHT_PARENTHESIS, "Expected ')'");
    return std::make_unique<Call>(token, std::move(argList));
}

// `fn(x: i32): i32 { ... }` or `fn(x: i32) => x * 2`. Types may be left out
// where the function is passed to a parameter that gives them.
ExpressionPtr Parser::expressionLambda(const Token& token) {
    Token keyword = token;
    if (!match(LEFT_PARENTHESIS)) {
        reportError({ match(IDENTIFIER) ? "A function inside an expression has no name: write fn(...) { ... }"
                                        : "Expected '(' after 'fn', found " + describe(currentToken()),
                      currentToken().position });
        return nullptr;
    }
    ParameterList parameters = parseParameters("Expected a parameter name", nullptr, true);
    TypePtr returnType = nullptr;
    if (match(COLON)) {
        advance();
        returnType = parseType();
    }
    bool saved = m_noObjectLiteral;
    m_noObjectLiteral = false;
    auto lambda = std::make_unique<LambdaExpression>(keyword, std::move(parameters), returnType, nullptr);
    if (match(DOUBLE_ARROW)) {
        advance();
        lambda->value = parseExpression();
        if (!lambda->value) return nullptr;
    } else if (match(LEFT_BRACE)) {
        lambda->body = parseStatement();
    } else {
        reportError({ "Expected '{' or '=>' before the function's code, found " + describe(currentToken()),
                      currentToken().position });
        return nullptr;
    }
    m_noObjectLiteral = saved;
    return lambda;
}

// `$"text {value:spec} text"` (see INTERPOLATION_START for its tokens).
ExpressionPtr Parser::expressionInterpolated(const Token& token) {
    Position start = token.position;
    bool saved = m_noObjectLiteral;
    m_noObjectLiteral = false;
    std::vector<InterpolatedPart> parts;
    while (true) {
        InterpolatedPart part;
        if (match(STRING_LITERAL)) { part.text = currentToken().value; advance(); }
        if (!match(INTERPOLATION_VALUE)) {
            parts.push_back(std::move(part));
            break;
        }
        advance();
        if (match(INTERPOLATION_SPEC)) {
            reportError({ "Expected a value between '{' and '}'; write '{{' for the character", previous().position });
            return nullptr;
        }
        part.value = parseExpression();
        if (!part.value) return nullptr;
        part.spec = currentToken().value;
        part.specPosition = currentToken().position;
        consume(INTERPOLATION_SPEC, "Expected '}' after the value");
        if (m_panicMode) return nullptr;
        parts.push_back(std::move(part));
    }
    m_noObjectLiteral = saved;
    start.endIndex = currentToken().position.endIndex;
    consume(INTERPOLATION_END, "Expected the end of the string");
    return std::make_unique<InterpolatedString>(std::move(parts), start);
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
        case SLASH:
        case PERCENT:
        case AMPERSAND:
        case PIPE:
        case CAP:
        case LESS_LESS:
        case GREATER_GREATER: {
            BindingPower bindingPower = tokenBindingPower(token);
            ExpressionPtr right = parseExpression(bindingPower);
            return std::make_unique<BinaryOperation>(std::move(left), token, std::move(right));
        }
        case PLUS_EQUAL:
        case MINUS_EQUAL:
        case STAR_EQUAL:
        case SLASH_EQUAL:
        case PERCENT_EQUAL:
        case AMPERSAND_EQUAL:
        case PIPE_EQUAL:
        case CAP_EQUAL:
        case LESS_LESS_EQUAL:
        case GREATER_GREATER_EQUAL:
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
            bool saved = m_noObjectLiteral;
            m_noObjectLiteral = false;
            ExpressionPtr index = atRange() ? nullptr : parseExpression();
            if (atRange()) { // `a[from..to]`, `a[from..]`, `a[..to]`, `a[..]`
                advance();
                advance();
                bool inclusive = match(EQUAL);
                if (inclusive) advance();
                ExpressionPtr to = match(RIGHT_BRACKET) && !inclusive ? nullptr : parseExpression();
                m_noObjectLiteral = saved;
                consume(RIGHT_BRACKET, "Expected ']' to close the slice");
                return std::make_unique<SliceExpression>(std::move(left), token, std::move(index), std::move(to), inclusive);
            }
            m_noObjectLiteral = saved;
            consume(RIGHT_BRACKET, "Expected ']' to close the index");
            return std::make_unique<IndexExpression>(std::move(left), token, std::move(index));
        }
        case LEFT_PARENTHESIS: { // a call of a function value
            m_currentIndex--; // expressionCall() skips the '('
            m_currentToken = &m_tokenList[m_currentIndex];
            Token at = token;
            at.value = "the function value";
            ExpressionPtr call = expressionCall(at);
            if (auto* c = dynamic_cast<Call*>(call.get())) c->callee = std::move(left);
            return call;
        }
        case QUESTION:
            return std::make_unique<TryExpression>(std::move(left), token);
        default:
            return nullptr;
    }
}

// -- STATEMENTS -------------------------------------------------------------

#define CONSUME_SEMICOLON() consume(SEMICOLON, "Expected ';'")
#define CONSUME_DOUBLE_ARROW() consume(DOUBLE_ARROW, "Expected '=>'")

// Records the line each statement starts on (for line markers in the output).
StatementPtr Parser::parseStatement() {
    const uint32_t line = currentToken().position.line;
    StatementPtr statement = parseStatementAt();
    if (statement && statement->line == 0) statement->line = line;
    return statement;
}

StatementPtr Parser::parseStatementAt() {
    switch (currentToken().type) {
        case SEMICOLON:   return statementNull();
        case LEFT_BRACE:  return statementCompound();
        case RETURN:      return statementReturn();
        case IF:          return statementIf();
        case MATCH:       return statementMatch();
        case LOOP:        return statementLoop();
        case WHILE:       return statementWhile();
        case FOR:         return statementFor();
        case BREAK:       return statementBreak();
        case CONTINUE:    return statementContinue();
        case EXPECTS: {
            // Consume the whole clause, then reject it.
            Token token = currentToken();
            parseExpects();
            reportError({ "'expects' can only be used in a file's top-level code, "
                          "outside <define> and outside any block",
                          token.position });
            return std::make_unique<NullStatement>();
        }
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
    // `defer` is an ordinary name unless a statement follows it.
    if (atWord("defer")) {
        switch (peek().type) {
            case IDENTIFIER: case THIS: case LEFT_BRACE: case AT: case IF: case MATCH: case WHILE: case FOR: case LOOP:
                return statementDefer();
            default: break;
        }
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
    while (!match(RIGHT_BRACE) && !match(SPECIAL_EOF) && !atSectionEnd()) {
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

StatementPtr Parser::statementMatch() {
    Token keyword = currentToken();
    advance();
    // `match x {`: the `{` opens the arms, not an object literal `x { }`.
    bool saved = m_noObjectLiteral;
    m_noObjectLiteral = true;
    ExpressionPtr subject = parseExpression();
    m_noObjectLiteral = saved;
    consume(LEFT_BRACE, "Expected '{' after the value to match");

    std::vector<MatchArm> arms;
    while (!match(RIGHT_BRACE) && !match(SPECIAL_EOF) && !atSectionEnd()) {
        MatchArm arm;
        arm.position = currentToken().position;
        if (match(ELSE)) {
            advance();
            arm.isElse = true;
        } else {
            while (true) {
                ExpressionPtr value = parseExpression();
                if (!value) break;
                arm.values.push_back(std::move(value));
                if (!match(COMMA)) break;
                advance();
            }
        }
        CONSUME_DOUBLE_ARROW();
        if (!m_panicMode && match(RIGHT_BRACE))
            reportError({ "Expected a statement after '=>'; write ';' for an arm that does nothing",
                          currentToken().position });
        if (!m_panicMode) arm.body = parseStatement();
        arms.push_back(std::move(arm));
        if (m_panicMode) synchronize();
    }
    consume(RIGHT_BRACE, "Expected '}' to close the match");
    if (match(SEMICOLON)) advance(); // `match x { ... };`
    if (arms.empty())
        reportError({ "A match needs at least one arm", keyword.position });
    return std::make_unique<MatchStatement>(keyword, std::move(subject), std::move(arms));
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

StatementPtr Parser::statementFor() {
    advance();
    Token name = currentToken(), index;
    consume(IDENTIFIER, "Expected a variable name after 'for'");
    if (match(COMMA)) { // `for i, x in values`
        advance();
        index = name;
        name = currentToken();
        consume(IDENTIFIER, "Expected a second variable name after ','");
    }
    if (!m_panicMode && !atWord("in"))
        reportError({ "Expected 'in' after the loop's variable, found " + describe(currentToken()),
                      currentToken().position });
    if (m_panicMode) return std::make_unique<NullStatement>();
    advance();
    ExpressionPtr from = parseExpression(), to;
    bool inclusive = false;
    if (from && atRange()) {
        Position range = currentToken().position;
        advance();
        advance();
        if ((inclusive = match(EQUAL))) advance();
        if (!index.value.empty())
            reportError({ "A loop over a range has one variable", index.position });
        else if (match(DOUBLE_ARROW))
            reportError({ "A loop's range needs an end, like 0..10", range });
        to = parseExpression();
    }
    CONSUME_DOUBLE_ARROW();
    auto loop = std::make_unique<ForStatement>(name, std::move(from), std::move(to), inclusive, parseStatement());
    loop->indexName = index;
    return loop;
}

StatementPtr Parser::statementDefer() {
    Token keyword = currentToken();
    advance();
    return std::make_unique<DeferStatement>(keyword, parseStatement());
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

void Parser::handleDefinitions(bool external) {
    const std::string name = external ? "external" : "define";
    // Skip '<define>' / '<external>'
    advance(); advance(); advance();

    DefinitionPtr ptr;
    while ((ptr = parseDefinition()) != nullptr) {
        if (external) ptr = markExternal(std::move(ptr));
        if (ptr) pushDefinition(std::move(ptr));
        if (m_panicMode) synchronize();
    }

    if (!atSectionEnd() || peek(2).value != name) {
        reportError(
            { "Expected end of definition set '<!" + name + ">'", currentToken().position });
    } else {
        advance(); advance(); advance(); advance();
    }
}

DefinitionPtr Parser::markExternal(DefinitionPtr definition) {
    Definition* inner = definition.get();
    if (auto* decorated = dynamic_cast<DecoratedDefinition*>(inner)) {
        if (decorated->decorator != Decorator::External) {
            Position position = previous().position;
            if (auto* f = dynamic_cast<FunctionDefinition*>(decorated->definition.get()))
                position = f->nameToken.position;
            reportError({ "Only external declarations can be inside <external>", position });
            return nullptr;
        }
        inner = decorated->definition.get();
    }
    if (auto* f = dynamic_cast<FunctionDefinition*>(inner)) {
        if (!dynamic_cast<NullStatement*>(f->functionBody.get())) {
            reportError({ "Functions inside <external> are declarations: end '"
                              + f->nameToken.value + "' with ';' instead of a body",
                          f->nameToken.position });
            return nullptr;
        }
    } else if (auto* c = dynamic_cast<ClassDefinition*>(inner)) {
        reportError({ "Classes cannot be external; define class '" + c->className
                          + "' inside <define>",
                      previous().position });
        return nullptr;
    } else if (auto* g = dynamic_cast<GenericDefinition*>(inner)) {
        reportError({ "Generic definitions cannot be external; define '" + g->nameToken.value
                          + "' inside <define>",
                      g->nameToken.position });
        return nullptr;
    } else if (auto* e = dynamic_cast<EnumDefinition*>(inner)) {
        reportError({ "Enums cannot be external; define enum '" + e->nameToken.value
                          + "' inside <define>",
                      e->nameToken.position });
        return nullptr;
    }
    if (inner != definition.get()) return definition;  // already @external
    return std::make_unique<DecoratedDefinition>(Decorator::External, std::move(definition));
}

// expects(name: type, ...)[: returnType];
std::unique_ptr<ExpectsClause> Parser::parseExpects() {
    Token keyword = currentToken();
    advance();
    auto clause = std::make_unique<ExpectsClause>();
    clause->keyword = keyword;
    clause->returnType = std::make_shared<FundamentalType>(BasicType::Null);

    if (match(LEFT_PARENTHESIS)) clause->parameters = parseParameters("Expected a parameter name");
    else consume(LEFT_PARENTHESIS, "Expected '(' after 'expects'");
    if (match(COLON)) {
        advance();
        clause->returnType = parseType();
    }
    CONSUME_SEMICOLON();
    return clause;
}

// `(name: type [= default] [where condition], ...)`; the `(` is current.
// `variadic` (if given) allows a last `...` and is set when there is one;
// `typesOptional`: a lambda's, whose types may come from where it's used.
ParameterList Parser::parseParameters(const std::string& expectedName, bool* variadic, bool typesOptional) {
    ParameterList parameters;
    advance();
    while (!m_panicMode && !match(RIGHT_PARENTHESIS) && !match(SPECIAL_EOF)) {
        // `...`: any number of further arguments (must be last).
        if (variadic && atRange() && peek(2).type == DOT) {
            advance(); advance(); advance();
            *variadic = true;
            if (!match(RIGHT_PARENTHESIS))
                reportError({ "'...' must be the last parameter", currentToken().position });
            break;
        }
        Token name = currentToken();
        consume(IDENTIFIER, expectedName);
        TypePtr type = nullptr;
        if (!typesOptional || match(COLON)) {
            consume(COLON, "Expected ':' after parameter name to specify the parameter type");
            if (m_panicMode) break;
            type = parseType();
        }
        auto parameter = std::make_unique<Parameter>(name, type, nullptr);
        if (match(EQUAL)) {
            advance();
            int32_t start = m_currentIndex;
            parameter->defaultValue = parseExpression();
            parameter->defaultText = textFrom(start);
        }
        if (atWord("where")) {
            advance();
            int32_t start = m_currentIndex;
            parameter->contractPosition = currentToken().position;
            parameter->contract = parseExpression(20); // not an assignment
            parameter->contractText = textFrom(start);
            if (m_currentIndex > start) parameter->contractPosition.endIndex = previous().position.endIndex;
        }
        parameters.push_back(std::move(parameter));
        if (match(COMMA)) advance();
        else if (!match(RIGHT_PARENTHESIS)) break;
    }
    consume(RIGHT_PARENTHESIS, "Expected ')' after the parameters");
    return parameters;
}

// `example square(3) == 9;`
DefinitionPtr Parser::definitionExample() {
    Token keyword = currentToken();
    advance();
    int32_t start = m_currentIndex;
    ExpressionPtr expression = parseExpression();
    std::string text = textFrom(start);
    keyword.position.endIndex = previous().position.endIndex;
    CONSUME_SEMICOLON();
    return std::make_unique<ExampleDefinition>(keyword, std::move(expression), text);
}

DefinitionPtr Parser::parseDefinition() {
    const uint32_t line = currentToken().position.line;
    const int32_t start = m_currentIndex;
    // Only this definition's own `<T>` makes it generic (not a nested one).
    auto savedParameters = std::move(m_genericParameters);
    m_genericParameters.clear();
    DefinitionPtr definition = parseDefinitionAt();
    if (definition && definition->line == 0) definition->line = line;

    if (definition && !m_genericParameters.empty()) {
        // A template: keep its tokens to parse again for each instance.
        std::vector<Token> tokens(m_tokenList.begin() + start, m_tokenList.begin() + m_currentIndex);
        Token end{ SPECIAL_EOF, "EOF", previous().position };
        tokens.push_back(end);
        Token name = m_genericName;
        auto kind = m_genericKind;
        definition = std::make_unique<GenericDefinition>(kind, name, std::move(m_genericParameters),
                                                         std::move(tokens), std::move(definition));
        definition->line = line;
    }
    m_genericParameters = std::move(savedParameters);
    return definition;
}

// `<T, U>` after a definition's name. In a template, records the parameters
// (parseDefinition() then makes it a GenericDefinition); when making an
// instance, skips them and gives the definition the instance's name.
void Parser::genericParameters(Token& name, GenericDefinition::Kind kind) {
    if (m_renameNext) {
        name.value = m_instanceName;
        m_renameNext = false;
    }
    if (!match(LESS)) return;
    advance();
    std::vector<Token> parameters;
    while (match(IDENTIFIER)) {
        parameters.push_back(currentToken());
        advance();
        if (!match(COMMA)) break;
        advance();
    }
    if (parameters.empty())
        reportError({ "Expected a type parameter's name, found " + describe(currentToken()),
                      currentToken().position });
    consume(GREATER, "Expected '>' after the type parameters");
    if (m_instantiating) return;
    m_genericParameters = std::move(parameters);
    m_genericName = name;
    m_genericKind = kind;
}

// Parses `tokens` (a template's) as one definition named `instanceName`, with
// each type parameter replaced by its type.
DefinitionPtr Parser::instantiate(const std::vector<Token>& tokens,
                                  const std::unordered_map<std::string, TypePtr>& substitution,
                                  const std::string& instanceName) {
    m_currentIndex = -1;
    m_tokenList = tokens;
    m_panicMode = false;
    m_instantiating = true;
    m_substitution = substitution;
    m_instanceName = instanceName;
    m_renameNext = true;
    advance();
    return parseDefinition();
}

// `<A, B>` of type arguments (the `<` is current). A `>>` closing two lists
// at once is split.
void Parser::closeAngle(const std::string& errorMessage) {
    // `List<List<i64>>`: the inner list takes the first half of the `>>` and
    // the outer one the second. The token itself isn't changed: a template's
    // tokens are parsed again for each instance.
    if (!match(GREATER_GREATER)) {
        consume(GREATER, errorMessage);
        return;
    }
    if (m_halfGreater) advance();
    m_halfGreater = !m_halfGreater;
}

// The unit after a number type, as in `f64<m/s^2>`, `i64<items>` and `f64<1/s>`.
TypePtr Parser::unitAfter(BasicType type) {
    if (!match(LESS)) return fundamental(type);
    const Position at = currentToken().position;
    advance();
    Unit unit;
    int sign = 1;
    while (!m_panicMode) {
        if (match(IDENTIFIER)) {
            const std::string name = currentToken().value;
            int64_t power = 1;
            advance();
            if (match(CAP)) {
                advance();
                if (!match(TYPE_INTEGER) || !parseInteger(currentToken(), power) || power < 1 || power > 9)
                    reportError({ "Expected a power from 1 to 9 after '^'", currentToken().position });
                else advance();
            }
            if ((unit[name] += sign * (int)power) == 0) unit.erase(name);
        } else if (match(TYPE_INTEGER) && currentToken().value == "1") {
            advance();
        } else {
            reportError({ "Expected a unit's name, as in f64<m/s^2>, found " + describe(currentToken()), currentToken().position });
            break;
        }
        if (!match(STAR) && !match(SLASH)) break;
        sign = match(STAR) ? 1 : -1; // m/s/s is m/s^2
        advance();
    }
    closeAngle("Expected '>' after the unit");
    if (type == BasicType::Bool || type == BasicType::String || type == BasicType::Null) {
        reportError({ "Only numbers can have a unit", at });
        return fundamental(type);
    }
    return withUnit(fundamental(type), unit);
}

std::vector<TypePtr> Parser::typeArguments() {
    std::vector<TypePtr> arguments;
    advance(); // '<'
    while (!match(SPECIAL_EOF)) {
        arguments.push_back(parseType());
        if (match(COMMA)) { advance(); continue; }
        break;
    }
    closeAngle("Expected '>' after the type arguments");
    return arguments;
}

DefinitionPtr Parser::parseDefinitionAt() {
    switch (currentToken().type) {
        case AT:       return parseDecoratedDefinition();
        case FUNCTION: return definitionFunction();
        case LET:
        case CONST:    return definitionVariable(true);
        case CLASS:    return definitionClass();
        case ENUM:     return definitionEnum();
        // `test "name" { ... }` (`test` is a keyword only here).
        case IDENTIFIER:
            if (currentToken().value == "test" && peek().type == STRING_LITERAL)
                return definitionTest();
            return atWord("example") ? definitionExample() : nullptr;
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

// A class member after its `public` / `private`:
//   name: Type;                      a field
//   name(params): Type { ... }       a method
DefinitionPtr Parser::classMember() {
    if (match(LET) || match(CONST) || match(FUNCTION)) {
        reportError({ "Class members are written without '" + currentToken().value
                          + "': 'public x: i32;' for a field, 'public f(): i32 { ... }' for a method",
                      currentToken().position });
        advance(); // parse the rest of the member as if the keyword was not there
    }
    if (atWord("operator") && peek().type != COLON && peek().type != LEFT_PARENTHESIS) return classOperator();
    if (!match(IDENTIFIER)) {
        reportError({ "Expected a field or method name, found " + describe(currentToken()),
                      currentToken().position });
        return nullptr;
    }
    if (peek().type == LESS) return genericMethod();
    if (peek().type == LEFT_PARENTHESIS) return functionAfterKeyword();

    Token* nameToken = m_currentToken;
    advance();
    consume(COLON, "Expected ':' and a type after field name '" + nameToken->value + "'");
    TypePtr fieldType = parseType();
    ExpressionPtr initial = nullptr;
    if (match(EQUAL)) {
        advance();
        initial = parseExpression();
    }
    CONSUME_SEMICOLON();
    return std::make_unique<VariableDefinition>(*nameToken, fieldType, std::move(initial), false, false);
}

// `operator +(other: Vec): Vec { ... }`: a method named after the operator.
DefinitionPtr Parser::classOperator() {
    Token name = currentToken();
    advance();
    std::string symbol;
    switch (currentToken().type) {
        case PLUS: case MINUS: case STAR: case SLASH: case PERCENT: case AMPERSAND: case PIPE: case CAP:
        case LESS_LESS: case GREATER_GREATER: case LESS: case GREATER: case LESS_EQUAL: case GREATER_EQUAL:
        case EQUAL_EQUAL: case BANG_EQUAL: case BANG: case TILDE:
            symbol = currentToken().value;
            break;
        case LEFT_BRACKET: // `[]` and `[]=`
            advance();
            symbol = "[]";
            if (match(RIGHT_BRACKET) && peek().type == EQUAL) { advance(); symbol = "[]="; }
            break;
        default: break;
    }
    if (symbol.empty()) {
        reportError({ "'" + currentToken().value + "' can't be defined for a class (the operators are "
                      "+ - * / % & | ^ << >> == != < <= > >= ! ~ [] []=)", currentToken().position });
        return nullptr;
    }
    name.position.endIndex = currentToken().position.endIndex;
    advance();
    name.value = "operator" + symbol;
    DefinitionPtr definition = functionAfterKeyword(&name);
    auto* function = dynamic_cast<FunctionDefinition*>(definition.get());
    if (!function || m_panicMode) return definition;
    const size_t count = function->parameterList.size();
    const bool unary = symbol == "!" || symbol == "~" || (symbol == "-" && count == 0);
    const size_t expected = unary ? 0 : symbol == "[]=" ? 2 : 1;
    if (count != expected)
        reportError({ "'operator " + symbol + "' takes " + (expected == 0 ? "no parameters"
                          : expected == 1 ? "one parameter" : "two parameters: the index and the new value"),
                      name.position });
    if (symbol == "-" && unary) function->nameToken.value = "operator-()"; // `-x`, not `x - y`
    return definition;
}

// test "name" { ... }: a function without parameters, run by `Fractal test`.
DefinitionPtr Parser::definitionTest() {
    Token keyword = currentToken();
    advance();
    Token name = currentToken();
    advance();
    if (name.value.empty()) reportError({ "A test needs a name", name.position });
    if (!match(LEFT_BRACE)) {
        reportError({ "Expected '{' and the test's code after its name", currentToken().position });
        return nullptr;
    }
    // Errors about the whole test point at `test "name"`.
    Token nameToken{ IDENTIFIER, "test", keyword.position };
    nameToken.position.endIndex = name.position.endIndex;
    auto function = std::make_unique<FunctionDefinition>(
        nameToken, ParameterList{}, std::make_shared<FundamentalType>(BasicType::Null),
        parseStatement());
    function->testName = name.value;
    return function;
}

DefinitionPtr Parser::definitionFunction() {
    // Skip 'fn'
    advance();
    return functionAfterKeyword();
}

// `public map<U>(f: fn(T): U): List<U> { ... }` (at its name): a template
// like a generic function's.
DefinitionPtr Parser::genericMethod() {
    const int32_t start = m_currentIndex;
    Token keyword{ FUNCTION, "fn", currentToken().position };
    auto savedParameters = std::move(m_genericParameters);
    const Token savedName = m_genericName;
    const auto savedKind = m_genericKind;
    const bool savedInstantiating = m_instantiating;
    m_genericParameters.clear();
    m_instantiating = false;
    DefinitionPtr definition = functionAfterKeyword();
    m_instantiating = savedInstantiating;
    if (definition && !m_genericParameters.empty()) {
        std::vector<Token> tokens{ keyword };
        tokens.insert(tokens.end(), m_tokenList.begin() + start, m_tokenList.begin() + m_currentIndex);
        tokens.push_back(Token{ SPECIAL_EOF, "EOF", previous().position });
        auto generic = std::make_unique<GenericDefinition>(m_genericKind, m_genericName, std::move(m_genericParameters),
                                                           std::move(tokens), std::move(definition));
        generic->outerSubstitution = m_substitution;
        definition = std::move(generic);
    }
    m_genericParameters = std::move(savedParameters);
    m_genericName = savedName;
    m_genericKind = savedKind;
    return definition;
}

DefinitionPtr Parser::functionAfterKeyword(const Token* operatorName) {
    TypePtr returnType = std::make_shared<FundamentalType>(BasicType::Null);

    Token name = currentToken();
    Token* nameToken = &name;
    if (operatorName) name = *operatorName; // already read
    else consume(IDENTIFIER, "Expected a function name after 'fn'");
    if (!operatorName) genericParameters(name, GenericDefinition::Kind::Function);
    ParameterList parameterList;

    bool variadic = false;
    if (match(LEFT_PARENTHESIS)) parameterList = parseParameters("Expected parameter name", &variadic);

    if (match(COLON)) {
        advance();
        returnType = parseType();
    }

    auto function = std::make_unique<FunctionDefinition>(
        *nameToken, std::move(parameterList), returnType, parseStatement());
    function->variadic = variadic;
    return function;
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

// enum Name { A, B = 5, C }   (a trailing comma is allowed)
DefinitionPtr Parser::definitionEnum() {
    advance(); // 'enum'
    Token nameToken = currentToken();
    consume(IDENTIFIER, "Expected an enum name");
    genericParameters(nameToken, GenericDefinition::Kind::Enum);
    consume(LEFT_BRACE, "Expected '{' after enum name");
    std::vector<EnumMember> members;
    // After an error, skip to the enum's `}` and keep what was read, so the
    // rest of the section still parses.
    auto skipToEnd = [&]() {
        bool external;
        while (!match(RIGHT_BRACE) && !match(SPECIAL_EOF) && !atSectionEnd() && !atSectionStart(external))
            advance();
    };
    while (!match(RIGHT_BRACE) && !match(SPECIAL_EOF)) {
        Token name = currentToken();
        if (!match(IDENTIFIER)) {
            reportError({ "Expected an enum value name, found " + describe(currentToken()),
                          currentToken().position });
            skipToEnd();
            break;
        }
        advance();
        // `Name(T)`: the variant carries a value of type T.
        TypePtr payload = nullptr;
        if (match(LEFT_PARENTHESIS)) {
            advance();
            payload = parseType();
            consume(RIGHT_PARENTHESIS, "Expected ')' after the type '" + name.value + "' carries");
            if (m_panicMode) { skipToEnd(); break; }
        }
        ExpressionPtr value = nullptr;
        if (match(EQUAL)) {
            advance();
            value = parseExpression();
        }
        members.push_back({name, std::move(value), payload});
        if (match(COMMA)) advance();
        else if (!match(RIGHT_BRACE)) {
            reportError({ "Expected ',' or '}' after enum value '" + name.value + "', found "
                              + describe(currentToken()),
                          currentToken().position });
            skipToEnd();
            break;
        }
    }
    if (match(RIGHT_BRACE)) advance();
    else reportError({ "Expected '}' to close enum '" + nameToken.value + "'", currentToken().position });
    if (members.empty() && !m_panicMode)
        reportError({ "Enum '" + nameToken.value + "' needs at least one value", nameToken.position });
    m_panicMode = false; // the enum's own `}` was the recovery point
    return std::make_unique<EnumDefinition>(nameToken, std::move(members));
}

DefinitionPtr Parser::definitionClass() {
    advance();
    Token name = currentToken();
    Token* nameToken = &name;
    consume(IDENTIFIER, "Expected class name");
    genericParameters(name, GenericDefinition::Kind::Class);

    // `inherits Parent` (or a generic instance: `inherits List<i32>`).
    TypePtr parentType;
    if (match(INHERITS)) {
        advance();
        if (match(IDENTIFIER)) {
            parentType = parseType();
        } else {
            reportError({ "Expected the parent class's name after 'inherits', found "
                              + describe(currentToken()),
                          currentToken().position });
        }
        consume(LEFT_BRACE, "Expected '{' after the parent class");
    } else {
        consume(LEFT_BRACE, "Expected '{' after class name");
    }

    MemberList classMembers;

    while (!match(RIGHT_BRACE) && !match(SPECIAL_EOF)) {
        if (match(PUBLIC) || match(PRIVATE)) {
            ClassDecoration access = match(PUBLIC) ? ClassDecoration::Public : ClassDecoration::Private;
            const uint32_t line = currentToken().position.line;
            advance();
            // `public virtual f()` / `public override f()`: methods only.
            Token dispatch{};
            if (match(VIRTUAL) || match(OVERRIDE)) {
                dispatch = currentToken();
                advance();
            }
            DefinitionPtr def = classMember();
            if (def == nullptr) break;
            if (dispatch.type != NO_TYPE) {
                if (auto* method = dynamic_cast<FunctionDefinition*>(def.get())) {
                    method->isVirtual = dispatch.type == VIRTUAL;
                    method->isOverride = dispatch.type == OVERRIDE;
                } else {
                    reportError({ dynamic_cast<GenericDefinition*>(def.get())
                                      ? "A method with type parameters can't be '" + dispatch.value + "'"
                                      : "Only methods can be '" + dispatch.value + "'", dispatch.position });
                }
            }
            if (def->line == 0) def->line = line; // for line markers
            classMembers.push_back({ std::move(def), access });
        } else {
            reportError({ "Class members must start with 'public' or 'private', found "
                              + describe(currentToken()),
                          currentToken().position });
            advance();
        }
    }

    consume(RIGHT_BRACE, "Expected '}'");

    return std::make_unique<ClassDefinition>(*nameToken, std::move(classMembers), std::move(parentType));
}

bool Parser::parse(const TokenList& tokens) {
    // Reset Values
    m_currentIndex = -1;
    m_tokenList = tokens;
    m_programFile = ProgramFile{};
    m_panicMode = false;
    advance();
    while (currentToken().type != SPECIAL_EOF) {
        bool external;
        if (atSectionStart(external)) {
            handleDefinitions(external);
            if (m_panicMode) synchronize();
            continue;
        }
        if (match(EXPECTS)) {
            Position at = currentToken().position;
            auto clause = parseExpects();
            if (m_panicMode) {
                synchronize();
            } else if (m_programFile.expects) {
                reportError({ "A file can only have one 'expects'", at });
            } else if (!m_programFile.statements.empty()) {
                reportError({ "'expects' must come before the rest of the file's top-level code",
                              at });
            } else {
                m_programFile.expects = std::move(clause);
                if (m_programFile.codePosition.sourceFilePath.empty())
                    m_programFile.codePosition = at;
            }
            continue;
        }
        if (m_programFile.codePosition.sourceFilePath.empty())
            m_programFile.codePosition = currentToken().position;
        pushStatement(parseStatement());
        if (m_panicMode) synchronize();
    }
    return !m_errorHandler->hasErrors();
}

} // namespace Fractal
