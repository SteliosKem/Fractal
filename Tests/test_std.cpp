// test_std.cpp
// The standard library (std/c.frc, std/std.frc): it compiles, its functions
// work, unused code is left out, and programs' names that clash with it are
// reported. Also the language features it relies on: `...` for C functions
// and (null) as C's void pointer.

#include "test_framework.h"

#include "Sequence/Sequence.h"
#include "Utilities.h"
#include "json.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

namespace {

namespace fs = std::filesystem;
using nlohmann::json;

struct StdBuild {
    bool ok;
    json doc;
    fs::path binary;
    std::string assembly; // kept .asm, if it compiled
};

bool tools() {
    return tf::toolOnPath("nasm") && tf::toolOnPath("gcc");
}

// Builds `source` as a single file with the standard library (unless
// `useStd` is false), capturing the JSON diagnostics.
StdBuild buildWithStd(const std::string &name, const std::string &source, bool useStd = true,
                      const fs::path &stdPath = {}) {
    fs::path dir = fs::temp_directory_path() / ("fractal_std_" + name);
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    fs::path file = dir / (name + ".frc");
    Fractal::writeFile(source, file);

    Fractal::BuildOptions options;
    options.jsonDiagnostics = true;
    options.keepAsm = true;
    options.standardLibrary = useStd;
    options.standardLibraryPath = stdPath;
    std::ostringstream captured;
    std::streambuf *saved = std::cout.rdbuf(captured.rdbuf());
    bool ok = Fractal::buildSingleFile(file, dir, options);
    std::cout.rdbuf(saved);
    StdBuild result{ok, json::parse(captured.str()), dir / name, ""};
    std::ifstream asmFile(dir / (name + ".asm"));
    std::stringstream text;
    text << asmFile.rdbuf();
    result.assembly = text.str();
    if (!ok)
        for (const auto &d : result.doc["diagnostics"]) std::cerr << "    " << d["message"].get<std::string>() << "\n";
    return result;
}

// Runs `binary` with `input` on stdin; returns its exit code and stdout.
int run(const fs::path &binary, const std::string &input, std::string &output) {
    fs::path in = binary.string() + ".in", out = binary.string() + ".out";
    Fractal::writeFile(input, in);
    int raw = tf::shell("\"" + binary.string() + "\" < \"" + in.string() + "\" > \"" + out.string()
                        + "\" 2>" + tf::NOWHERE);
    std::ifstream file(out);
    std::stringstream text;
    text << file.rdbuf();
    output = text.str();
#ifdef _WIN32
    return raw;
#else
    return (raw & 0x7f) != 0 ? -1 : (raw >> 8) & 0xff;
#endif
}

std::string firstMessage(const json &doc) {
    for (const auto &d : doc["diagnostics"])
        if (d["severity"] == "error") return d["message"].get<std::string>();
    return "";
}

} // namespace

TEST_CASE("std: the whole library compiles and its functions work") {
    if (!tools()) return;
    const char *source = R"(
print("a"); println("b");
printInt(-5); newline();
printf("%lld %lld %lld %lld %lld\n", min(i64(3), 9), max(i64(3), 9), clamp(i64(15), 0, 10), sign(-7), power(3, 13));
printf("%lld %lld %lld %lld %d %d\n", gcd(-48, 18), lcm(4, 6), isqrt(99), isqrt(100), isPrime(97), isPrime(91));
printf("%d %d %d %d %d\n", streq("a", "a"), startsWith("hello", "he"), endsWith("hello", "llo"), endsWith("lo", "hello"), contains("hello", "ell"));
printf("%s %s %s %lld %s\n", concat("foo", "bar"), repeat("ab", 3), intToStr(-42), parseInt("123abc"), prefix("hello", 3));
printf("[%s] [%s] [%s] %lld %lld\n", toUpper("Hello 1"), toLower("WoRLD"), trim("  \t pad me \n"), indexOfChar("hello", 'l'), indexOfChar("hello", 'z'));
printlnFloat(sqrt(2.0));
printFloat(parseFloat("2.5e3"));
newline();
let parts = split("a,bb,,ccc", ",");
printf("%lld [%s]\n", parts.size(), parts.join("|"));
parts.release();
let b: StringBuilder;
b.append("x=");
b.appendInt(42);
b.appendChar(33);
printf("%s %lld\n", b.toStr(), b.length());
b.release();
let list: I64List;
let i: i64 = 0;
while i < 20 => { list.push((i * 7) % 11); i += 1; }
list.sort();
printf("%lld %lld %lld %lld %lld\n", list.size(), list.get(0), list.get(19), list.sum(), list.indexOf(10));
list.reverse();
printf("%lld %lld %d\n", list.get(0), list.pop(), list.contains(5));
list.release();
let arr = [5, 3, 9, 1];
sortI32(arr);
printf("%d %d %d %d %lld\n", arr[0], arr[1], arr[2], arr[3], sumI32(arr));
seedRandom();
let r = randomInt(1, 6);
assert(r >= 1 and r <= 6, "dice");
let lines: i64 = 0;
loop {
    let line = readLine();
    match line {
        Text => { printf("line: %s\n", line.extract(Text)); lines += 1; }
        End => break;
    }
}
printf("%lld lines\n", lines);
return 0;
)";
    auto build = buildWithStd("all", source);
    REQUIRE(build.ok);
    std::string output;
    std::string longLine(300, 'x');
    CHECK_EQ(run(build.binary, "first\n" + longLine + "\nlast", output), 0);
    CHECK(output == "ab\n-5\n3 9 10 -1 1594323\n6 12 9 10 1 0\n1 1 1 0 1\nfoobar ababab -42 123 hel\n[HELLO 1] [world] [pad me] 2 -1\n1.41421\n2500\n"
                    "4 [a|bb||ccc]\nx=42! 5\n20 0 10 98 18\n10 0 1\n1 3 5 9 18\n"
                    "line: first\nline: " + longLine + "\nline: last\n3 lines\n");
}

TEST_CASE("std: generic containers, strings, math, arrays and files") {
    if (!tools()) return;
    std::string source = R"FRC(<define>
class Point { public x: i64 = 0; public y: i64 = 0; }
enum Color { Red, Green, Blue }
fn half(n: i64): Result<i64, str> {
    if n % 2 != 0 => return Result.Err("odd");
    return Result.Ok(n / 2);
}
<!define>
// Option / Result
let some = Option.Some(i64(5));
let none = Option::<i64>.None;
printf("opt %d %d %lld %lld %lld\n", isSome(some), isNone(none), unwrap(some), unwrapOr(none, 9), expect(some, "x"));
let h = half(10);
let bad = half(3);
printf("res %d %d %lld %s %lld %lld\n", isOk(h), isErr(bad), unwrapOk(h), unwrapErr(bad), okOr(bad, -1), unwrapOr(okValue(h), 0));
// Pair / Triple
let p = Pair("age", 41);
let q = p.swapped();
let t = Triple(1, 2.5, 'z');
printf("pair %s %d %d %s %d %g %c\n", p.first, p.second, q.first, q.second, t.first, t.second, t.third);
// List
let la = [5, 3, 8, 1, 9, 2];
let l = listOf(la);
l.sort();
printf("list %lld %d %d %d %d %lld %d\n", l.size(), l.first(), l.last(), l.smallest(), l.largest(), l.binarySearch(8), l.isSorted());
l.insert(0, 100);
l.insert(l.size(), 200);
printf("ins %d %d %d %d\n", l.get(0), l.get(7), l.removeAt(0), l.size());
printf("rm %d %d %lld %lld\n", l.remove(8), l.remove(77), l.indexOf(9), l.countOf(3));
let s = l.slice(1, 3);
printf("slice %lld %d %d %d\n", s.size(), s.get(0), s.get(1), s.equals(l.slice(1, 3)));
let da = [1, 1, 2, 2, 2, 3, 1];
let d = listOf(da);
d.dedup();
printf("dedup %lld %d %d %d %d\n", d.size(), d.get(0), d.get(1), d.get(2), d.get(3));
let r = range(0, 5);
r.extend(range(10, 12));
printf("range %lld %lld %lld\n", r.size(), r.sum(), r.last());
let pts: List<Point>;
pts.push(Point { x: 1, y: 2 });
pts.at(0)->x = 7;
printf("pts %lld %lld\n", pts.get(0).x, pts.indexOf(Point { x: 7, y: 2 }));
let big: List<i64>;
let i: i64 = 0;
while i < 1000 => { big.push((i * 7919) % 1000); i += 1; }
big.sort();
printf("big %d %lld %lld\n", big.isSorted(), big.get(0), big.get(999));
big.shuffle();
big.release();
// Stack / Queue / Deque
let st: Stack<str>;
st.push("a"); st.push("b");
printf("stack %s %s %lld\n", st.peek(), st.pop(), st.size());
let qu: Queue<i64>;
i = 0;
while i < 20 => { qu.push(i); i += 1; }
let firsts = qu.pop() + qu.pop();
printf("queue %lld %lld %lld\n", firsts, qu.peek(), qu.size());
let dq: Deque<i32>;
dq.pushBack(2); dq.pushFront(1); dq.pushBack(3); dq.pushFront(0);
printf("deque %d %d %d %d %lld\n", dq.front(), dq.back(), dq.get(2), dq.popBack(), dq.size());
// Map / Set
let m: Map<i64, f64>;
i = 0;
while i < 100 => { m.set(i, f64(i) / 2.0); i += 1; }
printf("map %lld %g %g %d %d\n", m.size(), unwrap(m.get(42)), m.getOr(500, -1.0), m.has(99), m.has(100));
m.remove(42);
@m.entry(1, 0.0) += 10.0;
printf("map2 %lld %d %g %lld %lld\n", m.size(), m.has(42), m.getOr(1, 0.0), m.keyList().size(), m.entries().size());
let colors: Map<Color, i32>;
colors.set(Color.Green, 2);
printf("enum keys %d %d\n", colors.getOr(Color.Green, 0), colors.getOr(Color.Red, -1));
let seen: Set<i64>;
printf("set %d %d %d %lld\n", seen.add(3), seen.add(3), seen.has(3), seen.size());
// StrMap / StrSet
let counts: StrMap<i64>;
let text = "the cat and the dog and the bird";
let ws = words(text);
i = 0;
while i < ws.size() => { @counts.entry(ws.get(i), 0) += 1; i += 1; }
printf("strmap %lld %lld %lld %lld\n", counts.size(), counts.getOr("the", 0), counts.getOr("and", 0), counts.getOr("zebra", 0));
let keys = counts.keyList();
printf("keys %lld\n", keys.size());
counts.release();
let names: StrSet;
let buf: [u8, 8] = [97, 98, 0, 0, 0, 0, 0, 0];
names.add(buf);
buf[0] = 120;
printf("strset %d %d %lld\n", names.has("ab"), names.add("ab"), names.size());
// Strings
printf("str %lld %lld %lld [%s] [%s]\n", indexOf("hello", "ll"), lastIndexOf("abcabc", "bc"), countOf("aaaa", "aa"), substring("hello", 1, 3), replace("a-b-c", "-", "+"));
printf("str2 [%s] [%s] [%s] [%s] [%s]\n", reverseStr("abc"), padLeft("7", 3, '0'), padRight("ab", 4, '.'), trimStart("  x "), trimEnd("  x "));
printf("str3 %d %d %d [%s] [%s] [%s] [%s]\n", isBlank(" \t"), isBlank(" a"), equalsIgnoreCase("HeLLo", "hello"), capitalize("word"), floatToStr(1.5), boolToStr(true), charToStr('q'));
printf("parse %lld %d %g %d\n", unwrap(tryParseInt(" 42 ")), isNone(tryParseInt("4x")), unwrap(tryParseFloat("2.5")), isNone(tryParseFloat("")));
let ls = lines("one\r\ntwo\nthree\n");
printf("lines %lld [%s] [%s]\n", ls.size(), ls.get(0), ls.get(2));
ls.sort();
printf("sorted [%s]\n", ls.join(","));
printf("chars %d %d %d %d %c %c\n", isDigit('5'), isLetter('5'), isAlphanumeric('_'), isWhitespace('\t'), toUpperChar('a'), toLowerChar('B'));
let sb: StringBuilder;
sb.append("x"); sb.appendInt(-3); sb.appendFloat(0.25); sb.appendBool(false); sb.appendChar('!'); sb.appendRepeated("ab", 2); sb.appendLine("");
let owned = sb.toOwned();
sb.release();
printf("sb %s", owned);
// Math
let a: i64 = 1; let b: i64 = 2;
swap(&a, &b);
printf("math %lld %lld %d %g %d %d %lld %lld %lld\n", a, b, absolute(-4), absolute(-2.5), between(5, 1, 10), isEven(4), factorial(10), fibonacci(50), digitCount(-12345));
printf("math2 %.4f %.1f %.2f %d %g\n", pi(), toDegrees(pi()), lerp(0.0, 10.0, 0.25), approxEqual(0.1 + 0.2, 0.3, 0.000001), roundTo(3.14159, 2));
seedRandomWith(7);
let rf = randomFloat();
let ri = randomInt(-5, 5);
printf("rand %d %d\n", rf >= 0.0 and rf < 1.0, ri >= -5 and ri <= 5);
let sw: Stopwatch;
sw.start();
printf("time %d %d\n", millis() > 1700000000000, sw.elapsedMillis() >= 0.0);
// Arrays
let arr = [4, 9, 1, 7];
sortArray(arr);
printf("arr %d %d %d %d %d %d %lld %d\n", arr[0], arr[3], arraySum(arr), arrayMin(arr), arrayMax(arr), isSortedArray(arr), binarySearchArray(arr, 7), arrayContains(arr, 5));
reverseArray(arr);
fillArray(arr, 0);
let fs = [2.5, -1.0, 3.0];
sortArray(fs);
printf("farr %g %g\n", fs[0], arraySum(fs));
// Files and I/O
let path = "/tmp/fractal_std_probe.txt";
printf("file %d", writeFile(path, "a\nb\n"));
printf(" %d", appendFile(path, "c\n"));
let content = readFile(path);
printf(" %d [%s]", fileExists(path), unwrap(content));
printf(" %lld", unwrap(readLines(path)).size());
printf(" %d %d %d\n", deleteFile(path), fileExists(path), isNone(readFile(path)));
eprintln("to stderr");
let n = readInt();
printf("readInt %lld %d\n", unwrap(n), isNone(readInt()));
return 0;
)FRC";
    // A folder that exists on every system.
    const std::string probe = "/tmp/";
    source.replace(source.find(probe), probe.size(), fs::temp_directory_path().generic_string() + "/");
    auto build = buildWithStd("modules", source);
    REQUIRE(build.ok);
    std::string output;
    CHECK_EQ(run(build.binary, "12\nzz\n", output), 0);
    const char *expected = R"OUT(opt 1 1 5 9 5
res 1 1 5 odd -1 5
pair age 41 41 age 1 2.5 z
list 6 1 9 1 9 4 1
ins 100 200 100 7
rm 1 0 4 1
slice 2 2 3 1
dedup 4 1 2 3 1
range 7 31 11
pts 7 0
big 1 0 999
stack b b 1
queue 1 2 18
deque 0 3 2 3 3
map 100 21 -1 1 0
map2 99 0 10.5 99 99
enum keys 2 -1
set 1 0 1 1
strmap 5 3 2 0
keys 5
strset 1 0 1
str 2 4 2 [el] [a+b+c]
str2 [cba] [007] [ab..] [x ] [  x]
str3 1 0 1 [Word] [1.5] [true] [q]
parse 42 1 2.5 1
lines 3 [one] [three]
sorted [one,three,two]
chars 1 0 0 1 A b
sb x-30.25false!abab
math 2 1 4 2.5 1 1 3628800 12586269025 5
math2 3.1416 180.0 2.50 1 3.14
rand 1 1
time 1 1
arr 1 9 21 1 9 1 2 0
farr -1 4.5
file 1 1 1 [a
b
c
] 3 1 0 1
readInt 12 1
)OUT";
    CHECK(output == expected);
}

TEST_CASE("std: array literals as arguments, built fresh for each call") {
    if (!tools()) return;
    auto build = buildWithStd("literal_args", R"FRC(<define>
fn sum(a: [i64]): i64 { let t: i64 = 0; let i: i64 = 0; while i < a.size => { t += a[i]; i += 1; } return t; }
fn three(a: [i32, 3]): i32 { return a[0] + a[1] + a[2]; }
fn first(p: (i64)): i64 { return p[0]; }
fn bump(a: [i32]): i32 { a[0] += 10; return a[0]; }
class Acc { public total: i64 = 0; public addAll(v: [i64]) { total += sum(v); } }
fn grid(g: [[i32, 2]]): i32 { return g[1][0]; }
<!define>
let x: i64 = 5;
printf("%lld %d %lld\n", sum([1, 2, x * 10]), three([1, 2, 3]), first([7, 8]));
let k: i64 = 0;
let r: i32 = 0;
while k < 3 => { r = bump([1, 2]); k += 1; }
printf("%d\n", r);
let a: Acc;
a.addAll([4, 5]);
let l = listOf([3.5, 1.5]);
l.sort();
sortArray([3, 1, 2]);
printf("%lld %g %lld %d %d\n", a.total, l.first(), arraySum([1, 2, 3]), grid([[1, 2], [3, 4]]), arrayContains([5, 6], 6));
printf("%d\n", arrayMax([4, 9, 2]));
return 0;
)FRC");
    REQUIRE(build.ok);
    std::string output;
    CHECK_EQ(run(build.binary, "", output), 0);
    CHECK(output == "53 6 7\n11\n9 1.5 6 3 1\n9\n");
}

TEST_CASE("std: array literal arguments are checked against the parameter") {
    const std::string defs = "<define>\nfn sum(a: [i64]): i64 { return 0; }\nfn three(a: [i32, 3]): i32 { return 0; }\n<!define>\n";
    CHECK(firstMessage(buildWithStd("literal_bad_type", defs + "sum([\"a\"]);\nreturn 0;\n").doc)
          == "Cannot store a value of type 'str' in 'argument 1 of sum', whose elements are 'i64'");
    CHECK(firstMessage(buildWithStd("literal_bad_size", defs + "three([1, 2]);\nreturn 0;\n").doc)
          == "Array literal has 2 elements, but 'argument 1 of three' has 3");
    CHECK(firstMessage(buildWithStd("literal_empty", defs + "sum([]);\nreturn 0;\n").doc) == "Array literals cannot be empty");
    // Still only as a whole argument: not inside other expressions.
    CHECK(firstMessage(buildWithStd("literal_in_expression", defs + "let n = sum([1]) + [2];\nreturn 0;\n").doc)
              .find("Array literals can only") == 0);
}

TEST_CASE("std: nested type lists inside generic definitions") {
    auto build = buildWithStd("nested", R"(
<define>
class Grid<T> {
    public rows: List<List<T>>;
    public deep(): List<List<List<T>>> { let l: List<List<List<T>>>; return l; }
}
<!define>
let g: Grid<i64>;
let row: List<i64>;
row.push(4);
g.rows.push(row);
let d = g.deep();
return i32(g.rows.get(0).get(0) + d.size());
)");
    REQUIRE(build.ok);
    std::string output;
    if (tools()) CHECK_EQ(run(build.binary, "", output), 4);
}

TEST_CASE("std: panic and assert stop the program with exit code 1") {
    if (!tools()) return;
    auto build = buildWithStd("panic", "assert(1 + 1 == 2, \"fine\");\nassert(false, \"boom\");\nreturn 0;\n");
    REQUIRE(build.ok);
    std::string output;
    CHECK_EQ(run(build.binary, "", output), 1);
}

TEST_CASE("std: a program only contains the library code it uses") {
    if (!tools()) return;
    auto build = buildWithStd("pruned", "println(\"hi\");\nreturn 0;\n");
    REQUIRE(build.ok);
    CHECK(build.assembly.find("_printf") != std::string::npos);                // println, inlined
    CHECK(build.assembly.find("I64List") == std::string::npos);
    CHECK(build.assembly.find("readLine") == std::string::npos);
    CHECK(build.assembly.find("__fractal_bounds_error") == std::string::npos); // only used by dropped code
    CHECK(build.assembly.find("malloc") == std::string::npos);                // C functions too
}

TEST_CASE("std: a name the library uses is reported with where it is") {
    if (!tools()) return;
    auto build = buildWithStd("clash", "<define>\nfn println(n: i32) { }\n<!define>\nreturn 0;\n");
    CHECK(!build.ok);
    CHECK(firstMessage(build.doc) == "Function 'println' is already defined");
    bool noted = false;
    for (const auto &d : build.doc["diagnostics"])
        for (const auto &note : d["notes"])
            if (note["message"].get<std::string>().find("part of the standard library") != std::string::npos)
                noted = true;
    CHECK(noted);
    // Without the library the same program is fine.
    CHECK(buildWithStd("clash_off", "<define>\nfn println(n: i32) { }\n<!define>\nreturn 0;\n", false).ok);
}

TEST_CASE("std: library files can only contain definitions") {
    fs::path lib = fs::temp_directory_path() / "fractal_stdlib_bad";
    std::error_code ec;
    fs::remove_all(lib, ec);
    fs::create_directories(lib);
    Fractal::writeFile("<external>\nfn puts(s: str): i32;\n<!external>\n", lib / "c.frc");
    Fractal::writeFile("puts(\"top-level code\");\n", lib / "std.frc");
    auto build = buildWithStd("badlib", "return 0;\n", true, lib);
    CHECK(!build.ok);
    CHECK(firstMessage(build.doc) == "Standard library files can only contain definitions");

    auto missing = buildWithStd("nolib", "return 0;\n", true, lib / "nowhere");
    CHECK(!missing.ok);
    CHECK(firstMessage(missing.doc).find("The standard library was not found") == 0);
}

TEST_CASE("std: projects choose the library with \"Std\"") {
    if (!tools()) return;
    fs::path dir = fs::temp_directory_path() / "fractal_std_project";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    Fractal::createProject(dir, Fractal::Project{"demo", "src", "build", Fractal::defaultArchitecture(), true});
    std::ifstream config(dir / "build_config.json");
    json doc = json::parse(config);
    CHECK(doc["Std"] == true);
    Fractal::BuildOptions options;
    options.jsonDiagnostics = true;
    std::ostringstream captured;
    std::streambuf *saved = std::cout.rdbuf(captured.rdbuf());
    bool ok = Fractal::buildProject(dir, options); // the sample uses println
    std::cout.rdbuf(saved);
    CHECK(ok);
}

// -- What the library relies on ---------------------------------------------------

TEST_CASE("std: C functions with ... take extra arguments") {
    if (!tools()) return;
    const char *source = R"(
<define>
enum Color { Red, Green }
<!define>
<external>
fn printf(format: str, ...): i32;
fn snprintf(buffer: str, size: i64, format: str, ...): i32;
fn malloc(size: i64): (null);
<!external>
let big: i64 = 5000000000;
printf("%d %lld %s %d %d|", 7, big, "text", true, Color.Green);
printf("none|");
let buffer: str = malloc(32);
snprintf(buffer, 32, "%d-%d", 1, 2);
printf("%s\n", buffer);
return 0;
)";
    auto build = buildWithStd("variadic", source, false);
    REQUIRE(build.ok);
    std::string output;
    CHECK_EQ(run(build.binary, "", output), 0);
    CHECK(output == "7 5000000000 text 1 1|none|1-2\n");
}

TEST_CASE("std: ... rules") {
    auto fewer = buildWithStd("variadic_fewer", "<external>\nfn printf(format: str, ...): i32;\n<!external>\nprintf();\nreturn 0;\n", false);
    CHECK(firstMessage(fewer.doc) == "'printf' expects at least 1 argument, but got 0");
    auto object = buildWithStd("variadic_object",
                               "<define>\nclass P { public x: i32; }\n<!define>\n<external>\nfn printf(format: str, ...): i32;\n"
                               "<!external>\nlet p: P;\nprintf(\"%d\", p);\nreturn 0;\n", false);
    CHECK(firstMessage(object.doc).find("only numbers, bools, enums, pointers and strings") != std::string::npos);
    auto own = buildWithStd("variadic_own", "<define>\nfn f(a: i32, ...) { }\n<!define>\nreturn 0;\n", false);
    CHECK(firstMessage(own.doc) == "Only C functions (declared in <external>) can take '...'");
}

TEST_CASE("std: (null) is C's void pointer") {
    if (!tools()) return;
    const char *source = R"(
<external>
fn malloc(size: i64): (null);
fn free(memory: (null));
fn strcpy(destination: str, source: str): str;
fn strlen(text: str): i64;
<!external>
let numbers: (i64) = malloc(8 * 4);   // void* -> any pointer
numbers[3] = 40;
let text: str = malloc(16);           // void* -> str
strcpy(text, "abcdef");
let bytes: (null) = text;             // str -> void*
let d: (null) = bytes + 3;            // byte arithmetic
let tail: str = d;
let gap = d - bytes;                  // in bytes
let total = numbers[3] + strlen(tail) + gap;
free(numbers);                        // any pointer -> void*
free(text);
return total;                         // 40 + 3 + 3
)";
    auto build = buildWithStd("void_pointer", source, false);
    REQUIRE(build.ok);
    std::string output;
    CHECK_EQ(run(build.binary, "", output), 46);
    auto deref = buildWithStd("void_deref", "let p: (null) = &null;\nreturn @p;\n", false);
    CHECK(!deref.ok);
}

TEST_CASE("std: the generic List and min / max / clamp / sizeOf") {
    if (!tools()) return;
    const char *source = R"(
<define>
class Point { public x: i64; public y: i64; }
<!define>
let ints: List<i32>;
ints.push(5);
ints.push(1);
ints.push(3);
ints.sort();
let names: List<str>;
names.push("a");
names.push("b");
let points: List<Point>;
points.push(Point { x: 1, y: 2 });
points.push(Point { x: 3, y: 4 });
points.at(1)->y = 40;
let floats: List<f64>;
floats.push(0.5);
floats.push(1.25);
printf("%d%d%d %d %lld %s%s %lld %lld %.2f %d %lld %.1f %d %lld %lld\n", ints.get(0), ints.get(1), ints.get(2),
       ints.sum(), ints.indexOf(3), names.get(0), names.get(1), points.get(1).y, points.size(), floats.sum(),
       min(3, 9), max(i64(2), 7), clamp(15.5, 0.0, 10.0), clamp(-3, 0, 10), sizeOf::<Point>(), sizeOf::<u8>());
ints.release();
return 0;
)";
    auto build = buildWithStd("generic_list", source);
    REQUIRE(build.ok);
    std::string output;
    CHECK_EQ(run(build.binary, "", output), 0);
    CHECK(output == "135 9 1 ab 40 2 1.75 3 7 10.0 0 16 1\n");
}
