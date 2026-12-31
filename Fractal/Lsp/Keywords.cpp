// Keywords.cpp
// The explanations of keywords shown on hover. The Fractal Editor has the
// same ones (src/language/fractal/keywords.ts): change both together.
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include "Lsp/Keywords.h"

#include <cctype>
#include <cstring>
#include <map>

namespace Fractal::Lsp {

namespace {

const std::map<std::string, KeywordHelp> KEYWORD_HELP = {
    {"<define>", {"Definitions block",
        "Holds the file's definitions: functions, classes, enums, globals and tests.",
        "Ends with <!define>. Code outside it is what runs. In a project, every file can use the definitions of every other file, without imports.",
        R"(<define>
fn twice(n: i32): i32 { return n * 2; }
<!define>
let x = twice(4);)"}},
    {"<external>", {"C declarations block",
        "Declares functions that are defined elsewhere, such as in the C library.",
        "Ends with <!external>. Functions end with ; instead of a body, and everything in it is already @external. The linker finds the real function by its name.",
        R"(<external>
fn labs(n: i32): i32;
<!external>
let size = labs(-5);   // 5)"}},
    {"expects", {"File parameters",
        "Gives the code of a file its parameters and return type, so other files can call it like a function.",
        "The function is named after the file: square.frc is called as square(7). It comes before the file's code, once per file, and not in the main file. Without it, the file's code takes and returns nothing.",
        R"(expects(x: i32): i32;
return x * x;)"}},
    {"let", {"Variable",
        "Makes a variable whose value can change.",
        "The type can be left out when there is an initial value. A local lasts until its block ends, and has no defined value until it's given one. A global (in <define>) starts at zero, or at a constant.",
        R"(let count: i64 = 0;
let name = "Ada";
count += 1;)"}},
    {"const", {"Constant",
        "Makes a variable that can't be assigned to again.",
        "It needs an initial value where it's defined. Assigning to it later is an error when compiling.",
        R"(const LIMIT: i32 = 100;)"}},
    {"fn", {"Function",
        "Defines a function: code with a name that can be called with arguments.",
        "The type after the parameters is what it returns; without one it returns nothing. With one, every path must return a value. Functions can be used before they are defined. Arguments can be given by name, and parameters can have defaults. Without a name, fn(x) => x * 2 is a function value. Methods in a class are written without fn.",
        R"(fn add(a: i32, b: i32): i32 {
    return a + b;
})"}},
    {"class", {"Class",
        "Defines a type made of fields, with methods that work on them.",
        "Each member starts with public or private. Objects are values: assigning or passing one copies it, so use a pointer (Point) to share it. init() runs when an object is made and destroy() when it goes out of scope.",
        R"(class Point {
    public x: i32 = 0;
    public y: i32 = 0;
    public sum(): i32 { return x + y; }
})"}},
    {"enum", {"Enum",
        "Defines a type that is always one of a list of named values.",
        "Values count up from 0 unless given with = n, and are written Color.Red. A value can also carry data, like Text(str): match finds which one it is, and extract reads the data.",
        R"(enum Color { Red, Green, Blue }
enum Item { Number(i32), Text(str), Empty })"}},
    {"test", {"Test",
        "Defines a test, run by Product › Test or Fractal test.",
        "It passes if it finishes, and fails if a check like assert stops it or it crashes. Each test runs in its own process, so globals start fresh. Normal builds leave tests out. It's a keyword only before a name in quotes.",
        R"(test "adds" {
    assert(1 + 1 == 2, "1 + 1 should be 2");
})"}},
    {"external", {"Decorator",
        "Says that a function is defined elsewhere, such as in the C library.",
        "Written @external before a function that ends with ; instead of a body. The linker finds the real function by its name. An <external> block does the same for many functions.",
        R"(@external
fn labs(n: i32): i32;)"}},
    {"internal", {"Decorator",
        "Marks a definition as meant only for the file it's in.",
        "Written @internal before the definition. Using it from another file is an error. Its name is still taken, so no other file can define the same one.",
        R"(@internal
fn helper(): i32 { return 0; })"}},
    {"public", {"Member access",
        "Makes a field or method usable from anywhere.",
        "Every member of a class starts with public or private.",
        R"(class Counter {
    public step: i64 = 1;
})"}},
    {"private", {"Member access",
        "Makes a field or method usable only inside the methods of its own class.",
        "Classes that inherit it can't use it either, except through the parent's own methods. A private init() lets only the class itself make objects.",
        R"(class Counter {
    private count: i64 = 0;
    public get(): i64 { return count; }
})"}},
    {"this", {"Current object",
        "Inside a method, a pointer to the object the method was called on.",
        "Members are reached with ->. It can usually be left out: count means this->count, unless a parameter or local has the same name. It can't be assigned to.",
        R"(class Counter {
    private count: i64 = 0;
    public set(count: i64) { this->count = count; }
})"}},
    {"inherits", {"Inheritance",
        "Gives a class all the fields and methods of another class.",
        "A class has one parent at most. A pointer to the child can be used where a pointer to the parent is expected. The parent's private members stay out of reach, and only its virtual methods can be replaced.",
        R"(class Animal { public legs: i32 = 4; }
class Dog inherits Animal { public age: i32 = 0; })"}},
    {"virtual", {"Replaceable method",
        "Lets classes that inherit this method replace it with override.",
        "Called through a pointer, the version of the object's own class runs, found while the program runs. It adds a hidden 8-byte pointer to each object. init() and destroy() can't be virtual.",
        R"(class Shape {
    public virtual area(): i64 { return 0; }
})"}},
    {"override", {"Replacing method",
        "Replaces a virtual method inherited from the parent class.",
        "It must have the same parameters, return type and access as the method it replaces. It stays virtual, so children can replace it again. super calls the version it replaced.",
        R"(class Shape { public virtual area(): i64 { return 0; } }
class Square inherits Shape {
    public side: i64 = 1;
    public override area(): i64 { return side * side; }
})"}},
    {"super", {"Parent class",
        "Inside a method, calls the parent class's version of a method on the same object.",
        "It reaches methods only, not fields. super.init(…) must be the first statement of the child's init(), and is added for you when the parent's init() takes no arguments. The parent's destroy() always runs by itself.",
        R"(class Shape { public virtual sides(): i32 { return 1; } }
class Star inherits Shape {
    public override sides(): i32 { return super.sides() + 9; }
})"}},
    {"if", {"Condition",
        "Runs a statement only when a condition is true.",
        "Write => between the condition and the statement. The condition is a bool, an integer or a pointer; anything but zero is true. Use { } for several statements, and else for the other case.",
        R"(if n > 0 => {
    n = n - 1;
} else n = 10;)"}},
    {"else", {"Otherwise",
        "Runs when the if before it was false, or when no other arm of a match is equal.",
        "After an if it belongs to the nearest one, and else if chains several conditions. In a match it's the last arm, written else =>.",
        R"(if n < 0 => n = 0;
else if n > 9 => n = 9;
else n = n + 1;)"}},
    {"while", {"Loop",
        "Repeats a statement for as long as a condition is true.",
        "The condition is checked before every round, so the statement may never run. Write => after the condition. break leaves the loop and continue goes to the next check.",
        R"(let i = 0;
while i < 10 => {
    i += 1;
})"}},
    {"loop", {"Endless loop",
        "Repeats a statement until something leaves it.",
        "It has no condition: use break to leave the loop, or return to leave the function.",
        R"(let i = 0;
loop {
    i += 1;
    if i == 10 => break;
})"}},
    {"break", {"Leave the loop",
        "Ends the innermost while, for or loop; the code after it runs next.",
        "Objects made inside the loop are destroyed on the way out. In a match arm it still ends the loop around the match: arms never need a break.",
        R"(loop {
    n += 1;
    if n > 100 => break;
})"}},
    {"continue", {"Next round",
        "Skips the rest of this round of the innermost while, for or loop.",
        "A while checks its condition again, a for takes its next value, and a loop starts over. In a while, update the counter before continue, or the loop may never end.",
        R"(let i = 0;
while i < 10 => {
    i += 1;
    if i % 2 == 0 => continue;
    n += i;
})"}},
    {"match", {"Choice by value",
        "Compares a value with several constants and runs the arm that is equal.",
        "Works on integers, bools and enums. Only one arm runs, and else runs when none is equal. An arm can list several values, and name an enum's values alone (Red =>). Text(t) => names the data a value carries. You get a warning when an enum's value is left out.",
        R"(match n {
    0 => n = 1;
    1, 2 => n = 10;
    else => n = 0;
})"}},
    {"return", {"Leave the function",
        "Ends the function and gives its value back to the caller.",
        "The value must fit the function's return type; a function without one uses return; alone. Local objects with destroy() are destroyed first, except one being returned.",
        R"(fn largest(a: i32, b: i32): i32 {
    if a > b => return a;
    return b;
})"}},
    {"and", {"Logical operator",
        "True when both sides are true.",
        "The right side is evaluated only if the left is true, so the left can guard it. It binds tighter than or.",
        R"(let ok = n > 0 and 100 / n > 5;)"}},
    {"or", {"Logical operator",
        "True when at least one side is true.",
        "The right side is evaluated only if the left is false. and binds tighter: a or b and c is a or (b and c).",
        R"(let outside = n < 0 or n > 9;)"}},
    {"true", {"Bool value",
        "The bool that means yes. Comparisons that hold give it.",
        "It counts as 1 when used as a number.",
        R"(let done: bool = true;)"}},
    {"false", {"Bool value",
        "The bool that means no. Comparisons that don't hold give it.",
        "It counts as 0 when used as a number.",
        R"(let done: bool = false;)"}},
    {"null", {"No value",
        "&null is a pointer to nothing. As a type, null means no value, and (null) is a pointer to anything.",
        "&null fits any pointer type and is false in a condition, so check a pointer before using it. A (null) pointer converts to and from any other pointer, but can't be dereferenced.",
        R"(let p: (i32) = &null;
if p => @p = 5;)"}},
    {"i8", {"Type",
        "A 8-bit signed integer: -128 to 127.",
        "Takes less memory in arrays and fields, but arithmetic and comparisons are done in i32. Storing a result back keeps only the low bits, so it can wrap around.",
        R"(let a: i8 = 100;)"}},
    {"i16", {"Type",
        "A 16-bit signed integer: -32,768 to 32,767.",
        "Takes less memory in arrays and fields, but arithmetic and comparisons are done in i32. Storing a result back keeps only the low bits, so it can wrap around.",
        R"(let a: i16 = 1000;)"}},
    {"i32", {"Type",
        "A 32-bit signed integer: about -2.1 to 2.1 billion.",
        "The type of whole numbers written in code, unless they need more bits. Mixed with an i64, it widens to i64. i32(x) converts a value, keeping the low 32 bits.",
        R"(let a: i32 = 42;
let b = i32(3.9);   // 3)"}},
    {"i64", {"Type",
        "A 64-bit signed integer: about -9.2 to 9.2 quintillion.",
        "The type of an array's size. i32 values widen to it by themselves. i64(x) converts a value.",
        R"(let a: i64 = 5000000000;)"}},
    {"u8", {"Type",
        "A 8-bit unsigned integer: 0 to 255.",
        "A byte, or a character: 'a' and text[0] are u8. Takes less memory in arrays and fields, but arithmetic and comparisons are done in i32. Storing a result back keeps only the low bits, so it can wrap around.",
        R"(let letter: u8 = 'a';)"}},
    {"u16", {"Type",
        "A 16-bit unsigned integer: 0 to 65,535.",
        "Takes less memory in arrays and fields, but arithmetic and comparisons are done in i32. Storing a result back keeps only the low bits, so it can wrap around.",
        R"(let port: u16 = 8080;)"}},
    {"u32", {"Type",
        "A 32-bit unsigned integer: 0 to about 4.2 billion.",
        "It can't be negative: 0 - 1 wraps around to the largest value, so n >= 0 is always true. Mixed with a signed number of the same size, both are treated as unsigned.",
        R"(let a: u32 = 7;)"}},
    {"u64", {"Type",
        "A 64-bit unsigned integer: 0 to about 18.4 quintillion.",
        "It can't be negative: 0 - 1 wraps around to the largest value, so n >= 0 is always true. Mixed with a signed number of the same size, both are treated as unsigned.",
        R"(let a: u64 = 7;)"}},
    {"f32", {"Type",
        "A 32-bit number with a fraction, accurate to about 7 digits.",
        "Half the memory of an f64. Mixed with an f64, the result is an f64. % and the bitwise operators don't work on it, and it can't be a condition.",
        R"(let half: f32 = f32(0.5);)"}},
    {"f64", {"Type",
        "A 64-bit number with a fraction, accurate to about 15 digits.",
        "The type of numbers written with a point, like 2.5. Integers convert to it by themselves; the other way needs a conversion such as i64(x), which drops the fraction.",
        R"(let x: f64 = 2.5;
let whole = i64(x);   // 2)"}},
    {"bool", {"Type",
        "Either true or false. Comparisons, and, or and ! give one.",
        "Used as a number it's 1 or 0. An integer or pointer converts to it by itself: anything but zero is true.",
        R"(let big: bool = n > 100;)"}},
    {"str", {"Type",
        "Text: a pointer to its first byte, with a zero byte marking the end.",
        "text[i] is byte i, a u8, and isn't checked against the end. Assigning a str copies the pointer, not the text. It's the same as a C string, so C functions take it directly.",
        R"(let text: str = "Hello";
let first: u8 = text[0];)"}},
    {"for", {"Loop",
        "Repeats its body for each number in a range or each element of something.",
        "0..n stops before n, and 0..=n includes it. Over an array, a slice, a string or an object with size() and operator [], a name before the variable is the index. The variable is a copy, and can't be assigned to.",
        R"(for i in 0..10 => println($"{i}");
for i, name in names => println($"{i}: {name}");)"}},
    {"in", {"Loop",
        "Comes between a for loop's variable and what it goes over.",
        "It's a keyword only there, so it can still be used as a name.",
        R"(for i in 0..10 => println($"{i}");)"}},
    {"defer", {"Run at the end",
        "Runs its code when the block it's in ends, however it ends.",
        "Several run in reverse order, along with the destroy() of the block's objects. It must be directly inside a block, and can't contain return. A program that ends early, as with exit or a failed check, doesn't run it.",
        R"(let p = malloc(100);
defer free(p);)"}},
    {"where", {"Condition",
        "Gives a condition a function's parameter must meet.",
        "A call that surely breaks it is an error when compiling. Others are checked when they run: breaking it ends the program with a message and exit code 103.",
        R"(fn half(n: i32 where n > 0): i32 { return n / 2; })"}},
    {"operator", {"Operator method",
        "Defines what an operator does with objects of a class.",
        "Written in a class, after public or private. Works for + - * / % & | ^ << >> == != < <= > >=, for ! ~ and - without a parameter, and for [] and []= to use a[i].",
        R"(class Vec {
    public x: i32 = 0;
    public operator +(other: Vec): Vec { return Vec { x: x + other.x }; }
})"}},
    {"example", {"Example",
        "States something that should be true, checked by Fractal test.",
        "Written in <define>, usually next to the function it's about. When it's a comparison, a failure shows the value it got. Normal builds check its types but leave it out of the program.",
        R"(fn square(x: i32): i32 { return x * x; }
example square(3) == 9;)"}},
    {"do", {"Reserved word",
        "Reserved by the language, but it doesn't do anything yet.",
        "It can't be used as a name. Use loop with a break at the end instead.",
        R"()"}},
    {"global", {"Reserved word",
        "Reserved by the language, but it doesn't do anything yet.",
        "It can't be used as a name. Variables in <define> are already global.",
        R"()"}},
};

bool isWordChar(char c) { return std::isalnum((unsigned char)c) || c == '_'; }

// Whether `offset` is inside a comment, string or character literal.
bool inText(const std::string &text, size_t offset) {
    size_t i = 0;
    while (i < offset && i < text.size()) {
        size_t end = i + 1;
        if (text.compare(i, 2, "//") == 0) {
            end = text.find('\n', i);
        } else if (text.compare(i, 2, "/*") == 0) {
            end = text.find("*/", i + 2);
            if (end != std::string::npos) end += 2;
        } else if (text[i] == '"' || text[i] == '\'') {
            while (end < text.size() && text[end] != text[i] && text[end] != '\n') end += text[end] == '\\' ? 2 : 1;
            end++;
        } else {
            i++;
            continue;
        }
        if (end == std::string::npos || end > offset) return true;
        i = end;
    }
    return false;
}

// Some keywords are ordinary names except in one place: whether this is it.
bool isKeywordHere(const std::string &text, const std::string &word, size_t from, size_t to) {
    const char *space = " \t\r\n";
    const size_t next = text.find_first_not_of(space, to);
    const char after = next == std::string::npos ? '\0' : text[next];
    const size_t last = from ? text.find_last_not_of(space, from - 1) : std::string::npos;
    const char before = last == std::string::npos ? '\0' : text[last];
    const auto oneOf = [](char c, const char *set) { return c && std::strchr(set, c); };
    if (word == "test") return after == '"';
    const bool value = isWordChar(after) || oneOf(after, "\"'$!@&~");
    if (word == "example") return value || after == '(';
    if (word == "defer") return value || after == '{';
    if (word == "in" || word == "where") return (value || oneOf(after, "([")) && (isWordChar(before) || oneOf(before, ")]>"));
    if (word == "operator") {
        size_t start = last == std::string::npos ? 0 : last + 1;
        while (start > 0 && isWordChar(text[start - 1])) start--;
        const std::string previous = last == std::string::npos ? "" : text.substr(start, last + 1 - start);
        return previous == "public" || previous == "private";
    }
    return true;
}

} // namespace

const KeywordHelp *findKeyword(const std::string &word) {
    auto it = KEYWORD_HELP.find(word);
    return it == KEYWORD_HELP.end() ? nullptr : &it->second;
}

std::optional<KeywordAt> keywordAt(const std::string &text, size_t offset) {
    if (offset > text.size()) return std::nullopt;
    size_t from = offset, to = offset;
    while (from > 0 && isWordChar(text[from - 1])) from--;
    while (to < text.size() && isWordChar(text[to])) to++;
    if (from == to) return std::nullopt;
    std::string word = text.substr(from, to - from);
    // `<define>`, `<!define>`: the whole tag.
    if (word == "define" || word == "external") {
        size_t open = from;
        if (open > 0 && text[open - 1] == '!') open--;
        if (open > 0 && text[open - 1] == '<' && to < text.size() && text[to] == '>') {
            from = open - 1;
            to++;
            word = "<" + word + ">";
        }
    }
    const KeywordHelp *help = findKeyword(word);
    if (!help || inText(text, from)) return std::nullopt;
    if (!isKeywordHere(text, word, from, to)) return std::nullopt;
    return KeywordAt{from, to, help};
}

} // namespace Fractal::Lsp
