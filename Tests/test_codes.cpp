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
        {Stage::Parser, false, "A method with type parameters can't be 'x'"},
        {Stage::Analyzer, false, "Cannot compare 'x' with 'x'"},
        {Stage::Analyzer, false, "Invalid pointer arithmetic: 'x' x 'x'"},
        {Stage::Analyzer, false, "'x' is a pointer; use '->' to reach its members"},
        {Stage::Analyzer, false, "Type 'x' has no members"},
        {Stage::Lexer, false, "'}' without a '{' before it; write '}}' for the character"},
        {Stage::Lexer, false, "Unterminated comment: missing '*/'"},
        {Stage::Lexer, false, "Expected x digits after '0x'"},
        {Stage::Lexer, false, "Invalid digit in x number"},
        {Stage::Parser, false, "Expected a unit's name, as in f64<m/s^2>, found 'x'"},
        {Stage::Parser, false, "Expected a power from 1 to 9 after '^'"},
        {Stage::Parser, false, "Only numbers can have a unit"},
        {Stage::Parser, false, "A loop over a range has one variable"},
        {Stage::Parser, false, "A loop's range needs an end, like 0..10"},
        {Stage::Parser, false, "Expected 'in' after the loop's variable, found 'x'"},
        {Stage::Parser, false, "'x' can't be defined for a class (the operators are x)"},
        {Stage::Parser, false, "'operator x' takes one parameter"},
        {Stage::Parser, false, "A function inside an expression has no name: write fn(...) { ... }"},
        {Stage::Parser, false, "Expected a value between '{' and '}'; write '{{' for the character"},
        {Stage::Parser, false, "Expected '{' or '=>' before the function's code, found 'x'"},
        {Stage::Analyzer, false, "The array size 'x' is x; it must be positive"},
        {Stage::Analyzer, false, "The array size 'x' is not the name of an integer constant"},
        {Stage::Analyzer, false, "A C function's parameters can't have 'where': nothing would check it"},
        {Stage::Analyzer, false, "Cannot use 'x' between 'x' and 'x': one has no unit; to give it one, write x(...)"},
        {Stage::Analyzer, false, "Cannot use 'x' between 'x' and 'x': the units differ"},
        {Stage::Analyzer, false, "Cannot convert 'x' to 'x': a conversion doesn't scale the number; multiply or divide by a constant with the unit 'x' per 'x'"},
        {Stage::Analyzer, false, "'x' takes any number of arguments, so it can only be called"},
        {Stage::Analyzer, false, "The C function 'x' takes or returns floats or objects, so it can't be used as a value; wrap it in a function of your own"},
        {Stage::Analyzer, false, "'x' was copied into this function, so assigning it wouldn't change the original; use a pointer to it"},
        {Stage::Analyzer, false, "Class 'x' has no 'operator []=', so its elements can't be assigned"},
        {Stage::Analyzer, false, "'x' on a 'x' element needs a plain variable and index; put them in variables first"},
        {Stage::Analyzer, false, "Cannot take the address of slice 'x'; use &x[0] for its first element"},
        {Stage::Analyzer, false, "A function's name is already its value; write 'x' without '&'"},
        {Stage::Analyzer, false, "'return' can't be used in a 'defer': the block is already ending"},
        {Stage::Analyzer, false, "'x' has type parameters, so no class can override it: call it without 'super'"},
        {Stage::Analyzer, false, "The value of constant 'x' depends on itself"},
        {Stage::Analyzer, false, "Arguments without a name must come before the named ones"},
        {Stage::Analyzer, false, "'x' has no parameter 'x'"},
        {Stage::Analyzer, false, "Argument 'x' of 'x' is given twice"},
        {Stage::Analyzer, false, "'x' needs a value for 'x'"},
        {Stage::Analyzer, false, "Parameter 'x' needs a default too, since 'x' before it has one"},
        {Stage::Analyzer, false, "The default of 'x' must be 'x', got 'x'"},
        {Stage::Analyzer, false, "A 'where' condition can't contain a function"},
        {Stage::Analyzer, false, "A default can't contain a function"},
        {Stage::Analyzer, false, "'x' requires x > 0, which this call breaks"},
        {Stage::Analyzer, false, "A loop's range goes over integers, got 'x'"},
        {Stage::Analyzer, false, "Cannot loop over a value of type 'x'"},
        {Stage::Analyzer, false, "A 'defer' can't be inside another one"},
        {Stage::Analyzer, false, "'defer' must be directly inside a block { ... }, whose end it runs at"},
        {Stage::Analyzer, false, "'x.x' carries no value to name"},
        {Stage::Analyzer, false, "Write a name for the value 'x' carries, like x(value)"},
        {Stage::Analyzer, false, "An arm that names a variant's value can only match that variant"},
        {Stage::Analyzer, false, "Cannot take a slice of a 'x'; only of arrays, pointers and strings"},
        {Stage::Analyzer, false, "A slice of a 'x' needs an end, like p[0..n]: its size isn't known"},
        {Stage::Analyzer, false, "A slice's ends must be integers, got 'x'"},
        {Stage::Analyzer, false, "This slice starts at x"},
        {Stage::Analyzer, false, "'?' works on an Option (Some / None) or a Result (Ok / Err), got 'x'"},
        {Stage::Analyzer, false, "'x' carries no value for '?' to give"},
        {Stage::Analyzer, false, "'?' can't be used in a 'defer': it may return from the function"},
        {Stage::Analyzer, false, "'?' returns from the function on None, so it can't be used in the program's main code; use match"},
        {Stage::Analyzer, false, "Give this function a return type to use '?' in it"},
        {Stage::Analyzer, false, "'?' returns None to the caller, but 'x' returns 'x'"},
        {Stage::Analyzer, false, "'?' would return an error of type 'x', but 'x' returns 'x'"},
        {Stage::Analyzer, false, "An integer has no decimals to show"},
        {Stage::Analyzer, false, "A 'x' can't be put in a string; use its fields"},
        {Stage::Analyzer, false, "'x' doesn't fit a value of type 'x'"},
        {Stage::Analyzer, false, "A value of type 'x' can't be called"},
        {Stage::Analyzer, false, "A function value's arguments can't be named: only its types are known"},
        {Stage::Analyzer, false, "C can't call a function that uses variables from around it ('x'); pass them another way"},
        {Stage::Analyzer, false, "C functions take a function's name here (or a function written in place), not a variable holding one"},
        {Stage::Analyzer, false, "C can only call functions with integers, pointers and strings, not a 'x'"},
        {Stage::Analyzer, false, "'x' is a 'x', which can't be copied into this function; take a pointer first and use that"},
        {Stage::Analyzer, false, "Can't tell the type of 'x' here; write x: type"},
        {Stage::Analyzer, false, "Only functions defined with a name can have defaults and conditions"},
        {Stage::Analyzer, false, "This function does not return a value on every path"},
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
    CHECK_EQ(codeOf("Cannot use '+' between 'f64<m>' and 'f64<s>': the units differ"), "E0025");
    CHECK_EQ(codeOf("Cannot use '+' between 'str' and 'i32'"), "E0022");
    CHECK_EQ(codeOf("'box' has no parameter 'depth'"), "E0026");
    CHECK_EQ(codeOf("Field 'x' is given twice"), "E0060");
    CHECK_EQ(codeOf("Argument 'a' of 'f' is given twice"), "E0026");
    CHECK_EQ(codeOf("'half' requires n > 0, which this call breaks"), "E0027");
    CHECK_EQ(codeOf("Cannot loop over a value of type 'f64'"), "E0032");
    CHECK_EQ(codeOf("'return' can't be used in a 'defer': the block is already ending"), "E0033");
    CHECK_EQ(codeOf("'?' can't be used in a 'defer': it may return from the function"), "E0034");
    CHECK_EQ(codeOf("'f' was copied into this function, so assigning it wouldn't change the original; use a pointer to it"), "E0042");
    CHECK_EQ(codeOf("This slice ends at 9, but the array has 4 elements"), "E0051");
    CHECK_EQ(codeOf("A 'Point' can't be put in a string; use its fields"), "E0052");
    CHECK_EQ(codeOf("'map' has type parameters, so no class can override it: call it without 'super'"), "E0062");
    CHECK_EQ(codeOf("Cannot take the address of array parameter 'x'; use &x[0] for its first element"), "E0041");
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
