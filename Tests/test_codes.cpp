// test_codes.cpp
// Error codes (Error/Codes.h): every message the compiler reports gets one,
// the right one for representative messages, in the text and JSON output,
// and `Fractal explain`'s lookup.

#include "test_framework.h"

#include "Error/Codes.h"
#include "Error/Error.h"
#include "Sequence/Sequence.h"
#include "Utilities.h"
#include "json.hpp"

#include <filesystem>
#include <iostream>
#include <set>
#include <sstream>

using Fractal::Stage;

namespace {

struct Sample {
    Stage stage;
    bool warning;
    const char *message;
};

// Every message the compiler reports, with 'x' for what it fills in
// (taken from its sources; internal errors have no code).
const Sample SAMPLES[] = {
        {Stage::Build, false, "'main' is already the top-level code of 'x'; remove this function or move its body outside <define>"},
        {Stage::Build, false, "Standard library files can only contain definitions"},
        {Stage::Build, false, "Package files can only contain definitions"},
        {Stage::Build, false, "Package 'x' isn't fetched: run 'Fractal fetch' in x"},
        {Stage::Build, false, "The code of 'x' runs as a function named after the file, but 'x' is not a valid function name; rename the file"},
        {Stage::Build, false, "The main file's code is where the program starts, so it cannot have 'expects'"},
        {Stage::Lexer, false, "Source file 'x' does not exist"},
        {Stage::Lexer, false, "Unexpected '.' in number"},
        {Stage::Lexer, false, "Unknown character 'x'"},
        {Stage::Lexer, false, "Unknown escape sequence '\\x'"},
        {Stage::Lexer, false, "Unterminated string or character literal"},
        {Stage::Build, false, "'x' is internal to 'x', so only that file can use it"},
        {Stage::Build, true, "This is always true: a 'x' is never negative"},
        {Stage::Parser, false, "'...' must be the last parameter"},
        {Stage::Parser, false, "'expects' can only be used in a file's top-level code, outside <define> and outside any block"},
        {Stage::Parser, false, "'expects' must come before the rest of the file's top-level code"},
        {Stage::Parser, false, "'x' definitions must be inside <define> ... <!define>"},
        {Stage::Parser, false, "A file can only have one 'expects'"},
        {Stage::Parser, false, "A match needs at least one arm"},
        {Stage::Parser, false, "A test needs a name"},
        {Stage::Parser, false, "A type must be specified if no initializer is given"},
        {Stage::Parser, false, "Class members are written without 'x': 'public x: i32;' for a field, 'public f(): i32 { ... }' for a method"},
        {Stage::Parser, false, "Class members must start with 'public' or 'private', found x"},
        {Stage::Parser, false, "Classes cannot be external; define class 'x' inside <define>"},
        {Stage::Parser, false, "Enum 'x' needs at least one value"},
        {Stage::Parser, false, "Enums cannot be external; define enum 'x' inside <define>"},
        {Stage::Parser, false, "Expected '(' after 'x' to convert a value, as in x(x)"},
        {Stage::Parser, false, "Expected ')' to close '(', found x"},
        {Stage::Parser, false, "Expected ',' or '}' after enum value 'x', found x"},
        {Stage::Parser, false, "Expected '{' and the test's code after its name"},
        {Stage::Parser, false, "Expected '}' to close enum 'x'"},
        {Stage::Parser, false, "Expected a definition after the decorator, found x"},
        {Stage::Parser, false, "Expected a field or method name, found x"},
        {Stage::Parser, false, "Expected a positive integer array size"},
        {Stage::Parser, false, "Expected a statement after '=>'; write ';' for an arm that does nothing"},
        {Stage::Parser, false, "Expected a type parameter's name, found x"},
        {Stage::Parser, false, "Expected an enum value name, found x"},
        {Stage::Parser, false, "Expected an expression, found x"},
        {Stage::Parser, false, "Expected end of definition set '<!x>'"},
        {Stage::Parser, false, "Expected the parent class's name after 'inherits', found x"},
        {Stage::Parser, false, "Float literal is out of range"},
        {Stage::Parser, false, "Functions inside <external> are declarations: end 'x' with ';' instead of a body"},
        {Stage::Parser, false, "Generic definitions cannot be external; define 'x' inside <define>"},
        {Stage::Parser, false, "Integer literal is out of range"},
        {Stage::Parser, false, "Methods can't have their own type parameters; give them to the class"},
        {Stage::Parser, false, "Only external declarations can be inside <external>"},
        {Stage::Parser, false, "Only methods can be 'x'"},
        {Stage::Parser, false, "Unknown decorator '@x' (expected @external or @internal)"},
        {Stage::Parser, false, "x, found x"},
        {Stage::Analyzer, false, "'extract' takes the variant to read, like .extract(x)"},
        {Stage::Analyzer, false, "'super' only calls the parent's methods: super.method(...)"},
        {Stage::Analyzer, false, "'x' carries a value of type 'x', got 'x'"},
        {Stage::Analyzer, false, "'x' carries a value of type 'x': write x(value)"},
        {Stage::Analyzer, false, "'x' carries no value"},
        {Stage::Analyzer, false, "'x' expects xat least x argument argumentsx, but got x"},
        {Stage::Analyzer, false, "'x' has destroy(), so it can't be assigned; make a new variable, or change its fields"},
        {Stage::Analyzer, false, "'x' has destroy(), so it can't be copied; return a local variable (it moves to the caller) or a new one"},
        {Stage::Analyzer, false, "'x' has destroy(), so it can't be copied; use a pointer '(x)' to share it"},
        {Stage::Analyzer, false, "'x' is already a member of class 'x', which 'x' inherits from; x"},
        {Stage::Analyzer, false, "'x' is already a value of enum 'x'"},
        {Stage::Analyzer, false, "'x' is already defined in class 'x'"},
        {Stage::Analyzer, false, "'x' is generic: write x::<x> { ... }"},
        {Stage::Analyzer, false, "'x' is generic: write x::<x>(...)"},
        {Stage::Analyzer, false, "'x' is generic: write x<x>"},
        {Stage::Analyzer, false, "'x' is marked 'override', but 'x' inherits no method 'x'"},
        {Stage::Analyzer, false, "'x' is not a class; 'x' can only inherit from a class"},
        {Stage::Analyzer, false, "'x' is not a function"},
        {Stage::Analyzer, false, "'x' is not generic: it takes no type argumentsUnknown type 'x'"},
        {Stage::Analyzer, false, "'x' isn't virtual, so 'x' can't override it (mark it 'virtual' in 'x')"},
        {Stage::Analyzer, false, "'x' makes generic instances without end (each needs a deeper one)"},
        {Stage::Analyzer, false, "'x' must be xprivatepublicx, like 'x', which it overrides"},
        {Stage::Analyzer, false, "'x' must take the same parameters and return the same type as 'x', which it overrides"},
        {Stage::Analyzer, false, "'x' of 'x' can't be both 'x' and 'x'; write x::<...> with the types"},
        {Stage::Analyzer, false, "'x' takes x type argumentxsx (x), got x"},
        {Stage::Analyzer, false, "'x(...)' converts one value, got x"},
        {Stage::Analyzer, false, "'x.x' cannot carry a 'x'"},
        {Stage::Analyzer, false, "'x.x' carries no value to extract"},
        {Stage::Analyzer, false, "A character literal needs one characterA character literal holds one byte; use \"...\" for a string"},
        {Stage::Analyzer, false, "A match can have only one 'else''else' must be the last arm of a match"},
        {Stage::Analyzer, false, "A new 'x' must be stored in a variable (let x = ...) so its destroy() runs"},
        {Stage::Analyzer, false, "An array's size cannot be assigned"},
        {Stage::Analyzer, false, "Argument x of 'x' is a 'x'; only numbers, bools, enums, pointers and strings can be passed to '...'"},
        {Stage::Analyzer, false, "Argument x of 'x' must be 'x', got 'x'"},
        {Stage::Analyzer, false, "Array 'x' needs a size, e.g. [x, 10], or an array literal initializer"},
        {Stage::Analyzer, false, "Array elements must all have the same type: found 'x' after 'x'"},
        {Stage::Analyzer, false, "Array field 'x' needs a size, like [T, N]"},
        {Stage::Analyzer, false, "Array index must be an integer, got 'x'"},
        {Stage::Analyzer, false, "Array literal has x elements, but 'x' has x"},
        {Stage::Analyzer, false, "Array literals can only initialize array variables (e.g. let a: [i32, 3] = [1, 2, 3];)"},
        {Stage::Analyzer, false, "Array literals cannot be empty"},
        {Stage::Analyzer, false, "Arrays have one member, '.size'"},
        {Stage::Analyzer, false, "Can only match integers, bools and enums, got 'x'"},
        {Stage::Analyzer, false, "Can only take the address of a variable"},
        {Stage::Analyzer, false, "Can't tell what 'x' is from the arguments of 'x(...)'; write x::<x>(...) with the types"},
        {Stage::Analyzer, false, "Can't tell what 'x' is here; write x::<x>.x with the types, or give the variable a type"},
        {Stage::Analyzer, false, "Can't tell what 'x' is in this call of 'x'; write x::<x>(...) with the types"},
        {Stage::Analyzer, false, "Cannot access member of non-lvalues"},
        {Stage::Analyzer, false, "Cannot apply 'x' to type 'x'"},
        {Stage::Analyzer, false, "Cannot assign an array literal to a value of type 'x'"},
        {Stage::Analyzer, false, "Cannot assign expression of type 'x' to variable of type 'x'"},
        {Stage::Analyzer, false, "Cannot assign to an enum value"},
        {Stage::Analyzer, false, "Cannot assign to constant 'x'"},
        {Stage::Analyzer, false, "Cannot assign to the result of a method call"},
        {Stage::Analyzer, false, "Cannot assign to this expression; only variables and dereferenced pointers can be assigned"},
        {Stage::Analyzer, false, "Cannot convert 'x' to 'x'"},
        {Stage::Analyzer, false, "Cannot copy an array whose size is only known at run time; give the parameter a size ([T, N]) or copy its elements"},
        {Stage::Analyzer, false, "Cannot index a value of type 'x'; only arrays and pointers can be indexed"},
        {Stage::Analyzer, false, "Cannot initialize 'x' of type 'x' with a value of type 'x'"},
        {Stage::Analyzer, false, "Cannot initialize 'x' of type 'x' with an array literal"},
        {Stage::Analyzer, false, "Cannot initialize field 'x' of type 'x' with a value of type 'x'"},
        {Stage::Analyzer, false, "Cannot initialize field 'x' of type 'x' with an array literal"},
        {Stage::Analyzer, false, "Cannot return type 'x' from a function which returns type 'x'"},
        {Stage::Analyzer, false, "Cannot store a value of type 'x' in 'x', whose elements are 'x'"},
        {Stage::Analyzer, false, "Cannot take the address of an array's '.size'"},
        {Stage::Analyzer, false, "Cannot take the address of array parameter 'x'; use &x[0] for its first element"},
        {Stage::Analyzer, false, "Cannot use 'x' between 'x' and 'x'"},
        {Stage::Analyzer, false, "Cannot use 'x' on 'x': the result is 'x'"},
        {Stage::Analyzer, false, "Cannot use break outside of a loop"},
        {Stage::Analyzer, false, "Cannot use continue outside of a loop"},
        {Stage::Analyzer, false, "Cannot use return outside of a function body"},
        {Stage::Analyzer, false, "Class 'x' cannot contain itself through field 'x'; use a pointer '(x)' instead"},
        {Stage::Analyzer, false, "Class 'x' cannot inherit from itself"},
        {Stage::Analyzer, false, "Class 'x' has no field 'x'"},
        {Stage::Analyzer, false, "Class 'x' has no init(), so 'x(...)' takes no arguments; give fields with x { field: value }"},
        {Stage::Analyzer, false, "Class 'x' inherits from itself through 'x'"},
        {Stage::Analyzer, false, "Class 'x' is already defined"},
        {Stage::Analyzer, false, "Condition must be a bool, a number or a pointer, got 'x'"},
        {Stage::Analyzer, false, "Constant 'x' must be initialized"},
        {Stage::Analyzer, false, "Enum 'x' cannot contain itself through 'x'; carry a pointer '(x)' instead"},
        {Stage::Analyzer, false, "Enum 'x' has no value 'x'"},
        {Stage::Analyzer, false, "Enums whose variants carry values can't be compared with 'x'; use match"},
        {Stage::Analyzer, false, "Expected a field name after 'x'"},
        {Stage::Analyzer, false, "Expected a value of type 'x', got 'x'"},
        {Stage::Analyzer, false, "Expected a variant of 'x'"},
        {Stage::Analyzer, false, "Expected a variant of 'x' to extract"},
        {Stage::Analyzer, false, "Expected an array literal for a row of 'x'"},
        {Stage::Analyzer, false, "Expected pointer type for dereferencing, got 'x'"},
        {Stage::Analyzer, false, "External function 'x' cannot return an object with floating-point fields"},
        {Stage::Analyzer, false, "External function 'x' returns a x-byte object; C objects whose size isn't a multiple of 4 aren't supported yet"},
        {Stage::Analyzer, false, "External variable 'x' cannot have an initializer"},
        {Stage::Analyzer, false, "Field 'x' cannot have type 'x'"},
        {Stage::Analyzer, false, "Field 'x' is already defined in class 'x'"},
        {Stage::Analyzer, false, "Field 'x' is given twice"},
        {Stage::Analyzer, false, "Field 'x' of class 'x' is 'x', got 'x'"},
        {Stage::Analyzer, false, "Field 'x' of class 'x' is private; only its methods can use it"},
        {Stage::Analyzer, false, "Field 'x' of type 'x' cannot have an initial valuex other than an array literal"},
        {Stage::Analyzer, false, "Field 'x' of type 'x' cannot take an array literal"},
        {Stage::Analyzer, false, "Function 'x' is already defined"},
        {Stage::Analyzer, false, "Functions cannot return arrays; return a pointer instead"},
        {Stage::Analyzer, false, "Global variable 'x' cannot be a 'x': its init() would have to run before the program"},
        {Stage::Analyzer, false, "Global variable 'x' must be initialized with an integer constant"},
        {Stage::Analyzer, false, "Index x is out of bounds for an array of x elements"},
        {Stage::Analyzer, false, "Inner arrays need a size: 'x' must be written like [[T, N]]"},
        {Stage::Analyzer, false, "Match values must be constants"},
        {Stage::Analyzer, false, "Method 'x' of class 'x' is private; only its methods can call it"},
        {Stage::Analyzer, false, "Non-lvalues are not valid members of lvalues"},
        {Stage::Analyzer, false, "Only C functions (declared in <external>) can take '...'"},
        {Stage::Analyzer, false, "Parameter 'x' is already defined"},
        {Stage::Analyzer, false, "Parameter 'x' of external function 'x' cannot take an enum with values; C has no such type"},
        {Stage::Analyzer, false, "Parameter 'x' of external function 'x' cannot take an object with floating-point fields"},
        {Stage::Analyzer, false, "Parameter 'x' of external function 'x' is a x-byte object; C objects whose size isn't a multiple of 4 aren't supported yet"},
        {Stage::Analyzer, false, "Read the value of a 'x' with match and '.extract(Variant)'"},
        {Stage::Analyzer, false, "The initial value of field 'x' must be an integer constant"},
        {Stage::Analyzer, false, "The value of 'x.x' does not fit in 32 bits"},
        {Stage::Analyzer, false, "The value of 'x.x' must be an integer constant"},
        {Stage::Analyzer, false, "This value is already matched"},
        {Stage::Analyzer, false, "Undefined name 'x'"},
        {Stage::Analyzer, false, "Unknown class 'x'"},
        {Stage::Analyzer, false, "Unknown type 'x'"},
        {Stage::Analyzer, false, "Variable 'x' is already defined globally"},
        {Stage::Analyzer, false, "Variable 'x' is already defined in local scope"},
        {Stage::Analyzer, false, "Write an enum's values as 'x.Value'"},
        {Stage::Analyzer, false, "init() of class 'x' is private; only its methods can make xonea 'x'"},
        {Stage::Analyzer, false, "init() of class 'x' must start with super.init(...): 'x' takes arguments"},
        {Stage::Analyzer, false, "initinit() runs when an object is made (x(...)); it isn't called directlydestroy() runs when the object goes out of scope; it isn't called directly"},
        {Stage::Analyzer, false, "x 'x' has the same name as a class"},
        {Stage::Analyzer, false, "x 'x' has the same name as an enum"},
        {Stage::Analyzer, false, "init() can't return a value (in class 'x')"},
        {Stage::Analyzer, false, "destroy() takes no parameters (in class 'x')"},
        {Stage::Analyzer, false, "x cannot hold a 'x' by value: it has destroy(), which must run exactly oncex; use a pointer '(x)'"},
        {Stage::Analyzer, false, "x does not return a value on every path"},
        {Stage::Analyzer, false, "x has no return type, so it cannot return a value; xwrite `return;` to end it earlywrite `return;` or give it a return typex (in its `expects(...): type`)"},
        {Stage::Analyzer, false, "x must return a value of type 'x'"},
        {Stage::Analyzer, false, "x() can't be 'xvirtualoverridex'; a parent's x() runs by itselfxinit (or through super.init(...))"},
        {Stage::Build, false, "Could not run x: x"},
        {Stage::Build, false, "Source file does not exist: x"},
        {Stage::Build, false, "The main file x does not exist"},
        {Stage::Build, false, "The program has no code to run: write it outside <define> in 'x'"},
        {Stage::Build, false, "There is no build_config.json file in x"},
        {Stage::Build, true, "There is already a test named 'x'"},
        {Stage::Analyzer, true, "Parameter 'x' shadows a global name"},
        {Stage::Analyzer, true, "This match doesn't handle x; add arms or an 'else'"},
        {Stage::Analyzer, true, "Unused expression"},
};

std::string codeOf(const char *message, Stage stage = Stage::Analyzer, bool warning = false) {
    const Fractal::ErrorCode *code = Fractal::errorCodeFor(message, stage, warning);
    return code ? code->code : "";
}

} // namespace

TEST_CASE("codes: every message the compiler reports has one") {
    for (const Sample &s : SAMPLES) {
        if (!Fractal::errorCodeFor(s.message, s.stage, s.warning)) {
            std::cerr << "    no code for: " << s.message << "\n";
            CHECK(false);
        }
    }
}

TEST_CASE("codes: the right code for each kind of message") {
    CHECK_EQ(codeOf("Undefined name 'x'"), "E0010");
    CHECK_EQ(codeOf("Unknown type 'Pont'"), "E0011");
    CHECK_EQ(codeOf("Variable 'total' is already defined in local scope"), "E0012");
    CHECK_EQ(codeOf("'x' is already a member of class 'P', which 'C' inherits from; rename it"), "E0012");
    CHECK_EQ(codeOf("Cannot initialize 'back' of type 'i32' with a value of type 'i64'"), "E0020");
    CHECK_EQ(codeOf("Field 'x' of class 'P' is 'i32', got 'str'"), "E0020");
    CHECK_EQ(codeOf("'add' expects 2 arguments, but got 1"), "E0021");
    CHECK_EQ(codeOf("Cannot use '|' between 'str' and 'i32'"), "E0022");
    CHECK_EQ(codeOf("'sign' does not return a value on every path"), "E0030");
    CHECK_EQ(codeOf("Cannot use break outside of a loop"), "E0031");
    CHECK_EQ(codeOf("Cannot assign to constant 'LIMIT'"), "E0040");
    CHECK_EQ(codeOf("Index 3 is out of bounds for an array of 3 elements"), "E0050");
    CHECK_EQ(codeOf("Field 'balance' of class 'Account' is private; only its methods can use it"), "E0061");
    CHECK_EQ(codeOf("'File' has destroy(), so it can't be copied; use a pointer '(File)' to share it"), "E0063");
    CHECK_EQ(codeOf("Class 'Node' cannot contain itself through field 'next'; use a pointer '(Node)' instead"), "E0065");
    CHECK_EQ(codeOf("'List' is generic: write List<T>"), "E0080");
    CHECK_EQ(codeOf("Expected ')' to close '(', found ';'", Stage::Parser), "E0002");
    CHECK_EQ(codeOf("Something new from the parser", Stage::Parser), "E0002"); // any syntax error
    CHECK_EQ(codeOf("Something new from the analyzer"), "");                    // unknown: no code
    CHECK_EQ(codeOf("Unused expression", Stage::Analyzer, true), "W0001");
    CHECK_EQ(codeOf("Unused expression", Stage::Analyzer, false), "");          // warnings' codes are W
}

TEST_CASE("codes: explain finds them by any spelling") {
    REQUIRE(Fractal::findErrorCode("E0010") != nullptr);
    CHECK_EQ(std::string(Fractal::findErrorCode("e10")->code), "E0010");
    CHECK_EQ(std::string(Fractal::findErrorCode("W1")->code), "W0001");
    CHECK(Fractal::findErrorCode("E9999") == nullptr);
    CHECK(Fractal::findErrorCode("X0010") == nullptr);
    CHECK(Fractal::findErrorCode("") == nullptr);
    std::set<std::string> seen;
    for (const auto &c : Fractal::allErrorCodes()) {
        CHECK(seen.insert(c.code).second);                         // no code twice
        CHECK(std::string(c.explanation).size() > 40);
    }
}

TEST_CASE("codes: in the JSON diagnostics") {
    namespace fs = std::filesystem;
    fs::path dir = fs::temp_directory_path() / "fractal_codes";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    Fractal::writeFile("let x = missing + 1;\nx == 3;\nreturn 0;\n", dir / "main.frc");
    Fractal::BuildOptions options;
    options.jsonDiagnostics = true;
    options.checkOnly = true;
    std::ostringstream captured;
    std::streambuf *saved = std::cout.rdbuf(captured.rdbuf());
    Fractal::buildSingleFile(dir / "main.frc", dir / "out", options);
    std::cout.rdbuf(saved);
    nlohmann::json doc = nlohmann::json::parse(captured.str());
    std::set<std::string> codes;
    for (const auto &d : doc["diagnostics"]) codes.insert(d.value("code", ""));
    CHECK(codes.count("E0010") == 1);
}
