// Codes.cpp
// The error code table: which messages each code covers, and its explanation.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include "Error/Codes.h"
#include "Error/Error.h"

#include <algorithm>
#include <cctype>
#include <regex>

namespace Fractal {
	namespace {
		struct Rule {
			const char* code;
			// ECMAScript regex searched in the message.
			const char* pattern;
			// Only for diagnostics of this stage (Build = any).
			Stage stage{ Stage::Build };
			bool warning{ false };
		};

		const std::vector<ErrorCode> CODES = {
			{ "E0001", "Unknown character or malformed literal",
R"(The lexer found text that isn't part of Fractal: a character the language
doesn't use, a number with two dots, an escape it doesn't know, a string or
character literal that isn't closed, or a number too big for its type.

    let s = "unclosed;     // Unterminated string or character literal
    let n = 1.2.3;         // Unexpected '.' in number
    let c = 'ab';          // A character literal holds one byte

Escapes are \n \t \r \0 \\ \" and \'. Integer literals must fit in 64 bits,
float literals in a double. A character literal is one byte: use "..." for
text.)" },
			{ "E0002", "Syntax error",
R"(The parser expected something else here: a missing ';', ')', '}' or '=>',
an expression where there is none, a keyword in the wrong place. The message
says what was expected and what was found.

    if x > 3 { return 1; }     // Expected '=>': write  if x > 3 => { ... }
    let y = (1 + 2;            // Expected ')' to close '('

Fractal's `if`, `while` and match arms use '=>' before their statement, and
every statement ends with ';' (or is a { ... } block).)" },
			{ "E0003", "Definitions go inside <define> or <external>",
R"(Functions, classes, enums and globals are written in a <define> ...
<!define> block; declarations of C functions and variables in <external> ...
<!external>. Code outside them is the file's own code (for the main file, the
program).

    fn add(a: i32, b: i32): i32 { return a + b; }   // must be inside <define>

    <define>
    fn add(a: i32, b: i32): i32 { return a + b; }
    <!define>

<external> only holds declarations, ending in ';' with no body. Classes,
enums and generic definitions can't be external: C has none of them.)" },
			{ "E0004", "expects: a file's parameters",
R"(A file other than the main one runs as a function named after it, and
`expects` gives that function's parameters and return type. It must be the
first thing in the file's code, outside <define> and any block, and a file
has at most one. The main file's code is where the program starts, so it
can't take parameters.

    // square.frc
    expects(n: i32): i32;
    return n * n;

    // main.frc
    return square(4);)" },
			{ "E0005", "Files and projects",
R"(Something about the project's files is wrong: the main file or a source
file doesn't exist, there is no build_config.json, a file's name isn't a valid
function name (its code runs as a function named after it), the program has
no code to run, or a standard library file contains more than definitions.

A project is a folder with build_config.json naming its source folder; the
main file's code (outside <define>) is the program. Rename a file like
`my-file.frc` to `my_file.frc` or `myFile.frc` so its function can be called.)" },
			{ "E0010", "Undefined name",
R"(The name isn't a variable, parameter, function, constant or global that
can be seen here. It may be misspelled, defined later in a block, defined in
another block, or a standard library name in a file that doesn't use the
library.

    fn f(): i32 {
        if true => { let x = 1; }
        return x;              // Undefined name 'x': x lived in the block
    }

Variables are visible from their `let` to the end of their block. Single
files use the standard library unless turned off; projects choose it in
build_config.json ("Std": true).)" },
			{ "E0011", "Unknown type",
R"(The name used as a type isn't a built-in type (i8…i64, u8…u64, f32, f64,
bool, str), a class, an enum or a type parameter in scope.

    let p: Pont;               // Unknown type 'Pont'
    let p: Point;              // a class defined in <define>

Generic types need their type arguments: `List<i64>`, not `List`.)" },
			{ "E0012", "Defined twice",
R"(Two definitions have the same name where only one can: two functions, two
classes, a variable defined again in the same scope, a parameter given twice,
a field or method repeated (or already inherited), an enum value repeated, or
a function with the name of a class or enum.

    let total = 0;
    let total = 1;             // Variable 'total' is already defined

Rename one, or assign to the existing variable instead (total = 1;).)" },
			{ "E0013", "Definitions internal to a file",
R"(A definition marked @internal can only be used in the file that defines it.
Other files of the program can't name it. Its name is still taken: two files
can't both define it.

    @internal
    fn helper(): i32 { return 1; }

    let x = helper();          // in another file: 'helper' is internal to ...

Remove @internal to share it, or use something else from that file.)" },
			{ "E0020", "Mismatched types",
R"(A value of one type is used where another is needed: assigned to a
variable, passed as an argument, returned, stored in a field or an array.
Fractal converts between number types only where no information is lost;
otherwise convert explicitly.

    let small: i32 = 5;
    let big: i64 = small;      // fine: widening
    let back: i32 = big;       // Cannot initialize 'back' of type 'i32'...
    let back: i32 = i32(big);  // convert explicitly

Pointers are written in parentheses, (T); take an address with &x.)" },
			{ "E0021", "Wrong number of arguments",
R"(A function, method or conversion is called with more or fewer arguments
than it takes. A class without init() is made with fields, not arguments.

    fn add(a: i32, b: i32): i32 { return a + b; }
    add(1);                    // 'add' expects 2 arguments, but got 1
    i32(1, 2);                 // 'i32(...)' converts one value

    let p = Point { x: 1, y: 2 };   // a class without init()

Only C functions declared with '...' take a variable number of arguments.)" },
			{ "E0022", "Operator not defined for these types",
R"(The operator can't be used with these operand types: arithmetic on bools
or strings, bitwise operators on floats or pointers, comparing a string with a
number, and so on.

    let s = "a" | 1;           // Cannot use '|' between 'str' and 'i32'

Convert one side (i64(x), f64(n)), or use a library function for strings
(concat, equals…). A class gets operators from its own methods:
`public operator +(other: Vec): Vec { ... }`; a[i] = x needs `operator []=`.)" },
			{ "E0023", "Invalid conversion",
R"(The value can't be converted to that type. Conversions are written like a
call to the type, i32(x), and work between numbers, bools and enums without
values, and between pointers.

    let n = i32("12");         // Cannot convert 'str' to 'i32'
    let n = parseInt("12");    // the standard library reads numbers)" },
			{ "E0024", "Condition must be a bool",
R"(An `if` or `while` condition must be a bool, a number (non-zero is true)
or a pointer (non-null is true).

    if "yes" => ...;           // Condition must be a bool...
    if answer == "yes" => ...; // compare to get a bool)" },
			{ "E0025", "Units of measure",
R"(A number type can have a unit, f64<m/s>. Adding, comparing and assigning need
the same unit on both sides; multiplying and dividing combine them. A
conversion only gives or removes a unit: it never scales the number.

    let distance = f64<m>(100.0);
    let time = f64<s>(9.6);
    let speed = distance / time;          // f64<m/s>
    distance + time;                      // the units differ
    let km = distance / f64<m/km>(1000.0);   // scale with a constant that says how)" },
			{ "E0026", "Named arguments and defaults",
R"(An argument can be given by its parameter's name. Arguments without a name
come first, each parameter gets one value, and only parameters with a default
can be left out. Once a parameter has a default, all after it need one.

    fn box(width: i32, height: i32 = 1, filled: bool = false) { }
    box(4, filled: true);      // fine: height is 1
    box(width: 4, 2);          // Arguments without a name must come before...
    box(4, depth: 2);          // 'box' has no parameter 'depth'

Function values take their arguments in order: their type has no names.)" },
			{ "E0027", "Conditions on parameters (where)",
R"(`where` gives a condition a parameter must meet. A call that surely breaks it
is an error when compiling; any other call is checked when it runs, and ends
the program with exit code 103 if it breaks the condition.

    fn half(n: i32 where n > 0): i32 { return n / 2; }
    half(0);                   // 'half' requires n > 0, which this call breaks

Pass a value that meets it, or check first and don't call. C functions and
function values can't have conditions of their own.)" },
			{ "E0030", "Missing or misplaced return",
R"(A function with a return type must return a value on every path, and one
without a return type can't return a value. `return` only makes sense inside
a function (or a file's code, which is one).

    fn sign(x: i32): i32 {
        if x > 0 => return 1;
        if x < 0 => return -1;
    }                          // 'sign' does not return a value on every path

Add the missing return (return 0;), or give the function a return type if it
should return something.)" },
			{ "E0031", "break or continue outside a loop",
R"(`break` and `continue` only work inside `while` or `loop`. To leave a
function early, use `return`.

    fn f() {
        break;                 // Cannot use break outside of a loop
    })" },
			{ "E0032", "for loops and ranges",
R"(A `for` goes over a range of integers, an array, a slice, a string or an
object with `size()` and `operator []`. A range needs an end and has one variable.

    for i in 0..10 => sum += i;             // 0 to 9; 0..=10 includes 10
    for i, value in values => sum += value; // the index, then the element
    for x in 3.5 => ;                       // Cannot loop over a value of type 'f64')" },
			{ "E0033", "defer",
R"(A `defer` runs its code when the block it's in ends, however it ends. It has
to be directly inside a block, and can't leave the function itself.

    let p = malloc(100);
    defer free(p);
    defer return 1;            // 'return' can't be used in a 'defer'
    if big => defer free(p);   // must be directly inside a block)" },
			{ "E0034", "The ? operator",
R"(`value?` takes the value out of a Some or an Ok, and otherwise returns the
None or Err from the function. So the function has to return an Option (for a
None) or a Result with the same error type (for an Err).

    fn sum(a: str, b: str): Option<i64> {
        return Option.Some(number(a)? + number(b)?);
    }

Use match where the function can't return it, such as in the main code.)" },
			{ "E0040", "Can't assign to this",
R"(Only variables, fields of variables, array elements and dereferenced
pointers (@p) can be assigned. Constants, enum values, an array's size and
the result of a call can't.

    const LIMIT: i32 = 10;
    LIMIT = 11;                // Cannot assign to constant 'LIMIT'
    makePoint().x = 3;         // Cannot assign to the result of a method call

Store the value in a variable first, then change the variable.)" },
			{ "E0041", "Addresses and dereferencing",
R"(& takes the address of a variable (or a field or element of one), and @
reads through a pointer. Values that aren't stored anywhere have no address,
and only pointers can be dereferenced.

    let p = &(1 + 2);          // Can only take the address of a variable
    let x: i32 = 5;
    let y = @x;                // Expected pointer type for dereferencing
    let q: (i32) = &x;         // a pointer to x; @q reads it)" },
			{ "E0042", "Function values",
R"(A function's name, or a function written in place, is a value of a type like
fn(i32): i32. It copies the variables it uses from around it, so assigning
one inside wouldn't change the original: use a pointer for that.

    let add = fn(a: i32, b: i32) => a + b;
    let total = 0;
    let count = fn() { total += 1; };    // 'total' was copied into this function
    let at = &total;
    let count = fn() { @at += 1; };      // changes total

Parameter types can be left out only where the function's type is known. C can
take a function that uses nothing from around it.)" },
			{ "E0050", "Arrays",
R"(Arrays have a fixed size, written in their type: [i32, 10]. Indexes are
integers and, when known at compile time, must be in bounds. An array literal
must have as many elements as the type says, all of one type. Functions can't
return arrays (return a pointer, or fill one passed in), and an array whose
size is only known at run time can't be copied.

    let a: [i32, 3] = [1, 2, 3];
    a[3] = 4;                  // Index 3 is out of bounds for an array of 3 elements
    let b: [i32];              // needs a size, or an initializer
    let n = a.size;            // the one member arrays have)" },
			{ "E0051", "Slices",
R"(a[from..to] is a view of part of an array, slice, pointer or string. Its ends
are integers; one that starts from a pointer or string needs an end, because
the size isn't known.

    let a = [1, 2, 3, 4];
    let middle = a[1..3];      // 2, 3
    a[2..9];                   // This slice ends at 9, but the array has 4 elements

Ends only known when the program runs are checked then: a slice that is out
of range ends it with exit code 101.)" },
			{ "E0052", "Values in strings",
R"($"..." puts values in a string: numbers, bools, enums, strings and pointers.
After a ':' comes how to write the value: a width, 0 to fill with zeros, a
number of decimals, or a letter (x, X, c for integers; e, f, g for floats).
Write {{ and }} for the characters themselves.

    $"{name} is {age}";
    $"{price:.2} {code:04x}";
    $"{count:.2}";             // An integer has no decimals to show
    $"{point}";                // A 'Point' can't be put in a string; use its fields)" },
			{ "E0060", "Class members and fields",
R"(A class's members start with `public` or `private` (and no `fn`); a field
or method used must exist; an object literal gives each field once; a field's
initial value must be a constant.

    class Point {
        public x: i32 = 0;
        public len(): i32 { return x; }
    }
    let p = Point { x: 1, x: 2 };  // Field 'x' is given twice
    p.z = 3;                       // Class 'Point' has no field 'z')" },
			{ "E0061", "Private members",
R"(A private field or method (or a private init()) can only be used by the
class's own methods.

    class Account {
        private balance: i64 = 0;
        public deposit(n: i64) { balance += n; }
    }
    a.balance = 5;             // Field 'balance' of class 'Account' is private
    a.deposit(5);              // use the class's public methods)" },
			{ "E0062", "Inheritance and overriding",
R"(`class C inherits P` gives C every field and method of P. A method that
replaces a parent's must be marked `override`, the parent's must be
`virtual`, and both must take the same parameters, return the same type and
have the same visibility. `super.m(...)` calls the parent's method; a child's
init() starts with super.init(...) when the parent's init takes arguments.
A class can't inherit from itself, directly or through others.

    class Shape { public virtual area(): f64 { return 0.0; } }
    class Square inherits Shape {
        public side: f64;
        public override area(): f64 { return side * side; }
    })" },
			{ "E0063", "Objects with destroy()",
R"(A class with destroy() owns something that must be released exactly once,
so its objects can't be copied or assigned (two copies would destroy it
twice), held by value in arrays, enums or other objects, or made without
being stored. Pass a pointer to share one, return a local variable (it moves
to the caller), or make a new object.

    let a = File("notes.txt");
    let b = a;                 // 'File' has destroy(), so it can't be copied
    let r: (File) = &a;        // share it through a pointer)" },
			{ "E0064", "init() and destroy() run by themselves",
R"(init() runs when an object is made (Point(1, 2)), destroy() when it goes
out of scope. Neither is called directly, neither returns a value, and
neither can be virtual or override: a parent's runs by itself (init through
super.init(...)). destroy() takes no parameters.

    let p = Point(1, 2);       // runs init(1, 2)
    p.init(3, 4);              // init() isn't called directly)" },
			{ "E0065", "A type that contains itself",
R"(A class can't have a field of its own type, and an enum can't carry its
own type: the object would be infinitely big. Use a pointer, which has a
fixed size.

    class Node {
        public value: i32;
        public next: Node;     // Class 'Node' cannot contain itself
        public next: (Node);   // a pointer to the next node
    })" },
			{ "E0070", "Enum values",
R"(An enum's values are written Enum.Value (or the bare name in a match arm),
must exist, and have integer constant values that fit in 32 bits. An enum
needs at least one value.

    enum Color { Red, Green = 5 }
    let c = Color.Blue;        // Enum 'Color' has no value 'Blue'
    let d = Red;               // Write an enum's values as 'Color.Red')" },
			{ "E0071", "Enum variants that carry values",
R"(A variant can carry a value of one type: Some(T). It is made with that
value, Option::<i64>.Some(3), and read with match and .extract(Variant).
Enums with such variants can't be compared with == (match on them instead).

    enum Shape { Circle(f64), Empty }
    let s = Shape.Circle(2.0);
    match s {
        Circle(r) => println($"{r}");
        Empty => ;
    })" },
			{ "E0072", "match",
R"(A match takes an integer, bool or enum, and its arms are constants (or an
enum's variant names), each at most once, with at most one `else`, last.

    match n {
        1, 2 => small();
        1 => one();            // This value is already matched
        else => other();
    })" },
			{ "E0080", "Generics",
R"(Generic classes, enums and functions take type arguments: List<i64> in a
type, largest::<i64>(a, b) in a call (or let the arguments tell), and
Option::<str>.None for a value with nothing to tell from. A non-generic
definition takes none; a generic one the right number. A method can have
type parameters of its own too, but then no class can override it.

    let l: List;               // 'List' is generic: write List<T>
    let o = Option.None;       // Can't tell what 'T' is here
    let o = Option::<str>.None;)" },
			{ "E0090", "C functions (<external>)",
R"(Functions declared in <external> are C's, so only what C can pass works:
numbers, bools, pointers, strings and enums without values; objects without
floating-point fields whose size is a multiple of 4. Only they can take
'...' (last), and an external variable can't have an initializer.

    <external>
    fn printf(format: str, ...): i32;
    <!external>)" },
			{ "E0091", "Globals and constants",
R"(Globals are set before the program starts, so their initial value must be
an integer constant, and they can't be objects whose init() would have to
run. A constant must be given a value, and a variable without one needs a
type.

    <define>
    let counter = 0;           // fine
    let start = now();         // must be initialized with an integer constant
    <!define>
    let x;                     // A type must be specified if no initializer is given)" },
			{ "E0100", "Tests and examples",
R"(A test is written in <define> as `test "name" { ... }` and run by
`Fractal test`. It needs a name (a string) and a block. Use assert(cond,
message) in it; returning ends it early. An `example` is one condition
that should hold, run by `Fractal test` too.

    <define>
    test "adds" {
        assert(add(2, 3) == 5, "2 + 3 should be 5");
    }
    example add(2, 3) == 5;
    <!define>)" },
			{ "E0120", "The assembler or linker failed",
R"(Fractal compiles to assembly, then runs NASM and gcc (or the system
linker) to make the program. One of them failed or couldn't be started; its
output follows the message. Check that NASM and gcc are installed and on the
PATH, and that the program isn't still running (on Windows a running .exe
can't be replaced).)" },
			{ "W0001", "Unused expression",
R"(A statement computes a value and drops it, which is usually a mistake (a
comparison meant as an assignment, a call whose result was needed).

    x == 3;                    // Unused expression: did you mean x = 3; ?)" },
			{ "W0002", "Parameter shadows a global",
R"(A parameter has the name of a global, so the global can't be used in the
function. Rename the parameter if you need both.)" },
			{ "W0003", "match doesn't handle every value",
R"(A match on an enum has no arm for some of its values and no `else`, so
nothing happens for them. Add the missing arms, or `else => ;` to say so.)" },
			{ "W0004", "Two tests with one name",
R"(Two tests have the same name, so `--filter` and the results can't tell
them apart. Give each its own name.)" },
			{ "W0005", "A comparison that never changes",
R"(An unsigned number (u32, u64) can't be negative, so `n >= 0` is always true
and `n < 0` always false. Counting down with `while i >= 0` never ends:
0 - 1 wraps around to the largest value.

    let i: u32 = 10;
    while i >= 0 => i -= 1;    // This is always true: a 'u32' is never negative
    while i > 0 => i -= 1;     // stops at 0

Use i32 or i64 for a number that can go below zero.)" },
		};

		const std::vector<Rule> RULES = {
			// Lexer, literals
			{ "E0001", "^Unknown character|^Unexpected '\\.' in number|^Unknown escape sequence|^Unterminated string|literal is out of range|^A character literal" },
			// Placement and files
			{ "E0003", "definitions must be inside <define>|^Only external declarations|^Expected end of definition set|^Functions inside <external> are declarations|cannot be external" },
			{ "E0004", "'expects'" },
			{ "E0005", "is already the top-level code of|^Standard library files can only|^Package files can only|^Package '.*' isn't fetched|runs as a function named after the file|^There is no build_config|^The main file .* does not exist|^Source file|^The program has no code to run" },
			{ "E0120", "^Could not run" },
			// Tests
			{ "E0100", "^A test needs a name|the test's code after its name" },
			{ "W0004", "^There is already a test named", Stage::Build, true },
			// Language features with codes of their own
			{ "E0025", "the units differ|one has no unit|doesn't scale the number|^Only numbers can have a unit|^Expected a unit's name|^Expected a power from 1 to 9|after the unit$" },
			{ "E0027", "^'.*' requires |'where'" },
			{ "E0026", "has no parameter '|^Argument '.*' is given twice$|needs a value for '|^Arguments without a name|needs a default too|^The default of '|have defaults and conditions|^A default can't|arguments can't be named" },
			{ "E0034", "^'\\?'|for '\\?' to give|to use '\\?'" },
			{ "E0033", "'defer'" },
			{ "E0032", "^A loop('s range| over a range)|^Cannot loop over|after the loop's variable|variable name after 'for'" },
			{ "E0052", "can't be put in a string|doesn't fit a value of type|^An integer has no decimals|'\\}' without a|between '\\{' and '\\}'" },
			{ "E0051", "^A slice|^This slice|^Cannot take a slice|address of slice" },
			{ "E0042", "copied into this function|so it can only be called|^A value of type '.*' can't be called|^Can't tell the type of|^A function's name is already|^C functions take a function's name|^C can('t| only) call|can't be used as a value; wrap|^A function inside an expression" },
			// Names and types
			{ "E0065", "cannot contain itself" },
			{ "E0012", "is already defined|is already a value of enum|has the same name as an? (class|enum)|is already a member of class" },
			{ "E0064", "^(init|destroy)\\(\\) can't return a value|^destroy\\(\\) takes no parameters|isn't called directly|goes out of scope; i|^init\\(\\) runs|^destroy\\(\\) runs|\\(\\) can't be '" },
			{ "E0062", "inherit|override|virtual|^'super'|super\\.init" },
			{ "E0063", "has destroy\\(\\)|must be stored in a variable .* so its destroy" },
			{ "E0061", "is private" },
			{ "E0013", "is internal to '" },
			{ "E0010", "^Undefined name|is not a function$" },
			{ "E0011", "^Unknown (type|class) '" },
			// Generics
			{ "E0080", "is generic: write|is not generic|type argument|^Can't tell what|can't be both|generic instances without end|own type parameters|type parameter's name" },
			// C
			{ "E0090", "^External function|of external function|^Only C functions|'\\.\\.\\.' must be the last|^External variable|only numbers, bools, enums, pointers and strings can be passed" },
			// Globals
			{ "E0091", "^Global variable|^Constant '.*' must be initialized|^The value of constant|^A type must be specified if no initializer" },
			// Arrays
			{ "E0050", "^Array|^The array size '|array literal|^Index .* is out of bounds|^Inner arrays|^Cannot index|^Functions cannot return arrays|^Cannot copy an array|^Expected a positive integer array size|^Expected an array literal for a row|^Array literals" },
			// Enums and match
			{ "E0071", "carries|names a variant's value|cannot carry|extract|^Read the value of a|^Expected a variant of|can't be compared with" },
			{ "E0070", "^Enum '.*' (has no value|needs at least one value)|^Write an enum's values as|^The value of '.*\\..*' (does not fit|must be an integer constant)|^Expected an enum value name|after enum value|to close enum" },
			{ "E0072", "^Can only match|^Match values must be constants|^This value is already matched|^A match (can have only one|needs at least one)|must be the last arm of a match" },
			{ "W0003", "^This match doesn't handle", Stage::Build, true },
			{ "W0005", "is never negative$", Stage::Build, true },
			// Classes
			{ "E0020", "^Field '.*' of class '.*' is '.*', got" },
			{ "E0060", "^Class '.*' has no (field|init)|use '->' to reach|has no members$|^Expected a field name after|^Field '|^Class members|^Expected a field or method name|^The initial value of field" },
			// Types and values
			{ "E0021", "' expects .* argument|converts one value" },
			{ "E0022", "^Cannot use '.*' (between|on)|^Cannot compare|^Invalid pointer arithmetic|has no 'operator |element needs a plain variable|^'operator |can't be defined for a class|^Cannot apply" },
			{ "E0023", "^Cannot convert|to convert a value" },
			{ "E0024", "^Condition must be" },
			{ "E0020", "^Cannot assign (expression|an array literal)|^Cannot initialize|^Expected a value of type|^Cannot return type|^Cannot store a value|^Argument .* must be" },
			{ "E0030", "does not return a value on every path|must return a value of type|has no return type, so it cannot return|^Cannot use return outside" },
			{ "E0031", "^Cannot use (break|continue) outside" },
			{ "E0040", "^Cannot assign to|cannot be assigned|[Nn]on-lvalues" },
			{ "E0041", "address of|^Expected pointer type for dereferencing" },
			// Warnings
			{ "W0001", "^Unused expression", Stage::Build, true },
			{ "W0002", "shadows a global name", Stage::Build, true },
			// Anything else the parser reports is a syntax error.
			{ "E0002", "", Stage::Parser },
			{ "E0001", "", Stage::Lexer },
		};

		struct Compiled {
			const ErrorCode* code;
			std::regex pattern;
			Stage stage;
			bool warning;
		};

		const std::vector<Compiled>& compiled() {
			static const std::vector<Compiled> rules = [] {
				std::vector<Compiled> out;
				for (const Rule& r : RULES) {
					const ErrorCode* code = findErrorCode(r.code);
					out.push_back({ code, std::regex(r.pattern, std::regex::ECMAScript | std::regex::optimize), r.stage, r.warning });
				}
				return out;
			}();
			return rules;
		}
	}

	const std::vector<ErrorCode>& allErrorCodes() { return CODES; }

	const ErrorCode* findErrorCode(const std::string& text) {
		if (text.empty()) return nullptr;
		char kind = (char)std::toupper((unsigned char)text[0]);
		std::string digits = text.substr(1);
		if ((kind != 'E' && kind != 'W') || digits.empty() || digits.size() > 4
			|| !std::all_of(digits.begin(), digits.end(), [](unsigned char c) { return std::isdigit(c); }))
			return nullptr;
		std::string code = std::string(1, kind) + std::string(4 - digits.size(), '0') + digits;
		for (const ErrorCode& c : CODES)
			if (code == c.code) return &c;
		return nullptr;
	}

	const ErrorCode* errorCodeFor(const std::string& message, Stage stage, bool warning) {
		if (message.empty()) return nullptr;
		for (const Compiled& r : compiled()) {
			if (r.warning != warning) continue;
			if (r.stage != Stage::Build && r.stage != stage) continue;
			if (std::regex_search(message, r.pattern)) return r.code;
		}
		return nullptr;
	}
}
