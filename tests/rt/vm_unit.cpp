// Runtime 2.0 CP11: unit tests for the compiler and VM (in-process).
// Expected outputs are the legacy engine's (checked by hand against
// v4.12/runtime-2 and, for whole programs, by tests/runtime2/vm_parity.py).
#include "RuntimeValue.h"
#include "rt/aggregate.h"
#include "rt/infer.h"
#include "rt/resolver.h"
#include "rt/legacy_names.h"
#include "rt/literal.h"
#include "rt/render.h"
#include "rt/string.h"
#include "rt_test.h"
#include "rt_vm_tool.h"

#include <pthread.h>

#include <cstdint>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define NIFT_TEST_INSTRUMENTED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || \
    __has_feature(undefined_behavior_sanitizer)
#define NIFT_TEST_INSTRUMENTED 1
#endif
#endif
#ifndef NIFT_TEST_INSTRUMENTED
#define NIFT_TEST_INSTRUMENTED 0
#endif

using namespace nift::rt;

namespace {

struct Case {
    const char* source;
    const char* output;
};

void check_outputs() {
    const Case cases[] = {
        {"print(1 + 2)\n", "3\n"},
        {"print(7 / 2)\nprint(-7 % 3)\nprint(10 / 2)\n", "3.5\n-1\n5\n"},
        {"print(0.1 + 0.2)\n", "0.30000000000000004\n"},
        {"print(1.5e-7)\n", "1.5e-07\n"},
        {"print(\"a\" + 1 + 2)\nprint(1 + 2 + \"a\")\n", "a12\n3a\n"},
        {"print(\"x\" + true + null + 1.5)\n", "xtruenull1.5\n"},
        {"x := 1\nx += 2\nx++\nprint(x)\n", "4\n"},
        {"x := 0\ni := 0\nwhile (i < 3) { i += 1\nx = x + 1\nx += 2 }\nprint(x)\n", "9\n"},
        {"d := 1.5\ni := 0\nwhile (i < 2) { i += 1\nd = d + 1\nd = 2 }\nprint(d)\n", "2\n"},
        {"s := \"ab\"\ns += \"cd\"\nprint(s.length())\n", "4\n"},
        {"w := \"h\xc3\xa9llo\"\nprint(w.length())\n", "5\n"},
        {"print(1 && \"a\")\nprint(0 || \"\")\nprint(null ?? 3)\n", "true\nfalse\n3\n"},
        {"x := (2 > 1 ? \"y\" : \"n\")\nprint(x)\n", "y\n"},
        {"print([1, 2] == [1, 2])\nprint(1 == 1.0)\nprint(\"1\" == 1)\n", "true\ntrue\nfalse\n"},
        {"i := 0\nwhile(i < 5) { i += 1; if(i == 2) { continue } if(i == 4) { break } print(i) }\n", "1\n3\n"},
        {"fn(f(n)) { if(n < 2) { return n } return f(n - 1) + f(n - 2) }\nprint(f(15))\n", "610\n"},
        {"fn(f()) { }\nprint(f())\n", "null\n"},
        // CP12 phase B: function declarations after statements.
        {"print(1)\nfn(f()) { return 2 }\nprint(f())\n", "1\n2\n"},
        {"fn(g()) { return f(3) + 1 }\nprint(5)\nfn(f(x)) { return x }\nprint(g())\n", "5\n4\n"},
        // `a = t` reads t's binding type (text type of a bare name): its BindType must survive.
        {"fn(g(a, b)) { while(b != 0) { t := b; b = a % b; a = t } return a }\nprint(g(1071, 462))\n", "21\n"},
        {"a := [1, 2]\na.push(3)\na[0] = 9\nprint(a[0] + a.length())\n", "12\n"},
        {"o := {\"k\": [{\"z\": 4}, {\"z\": 5}]}\nprint(o.k[1].z)\nprint(o[\"k\"][0].z)\n", "5\n4\n"},
        // D-NEXT-refsem #1: a mutating callee gets an explicit copy (the implicit
        // D-040 copy at the call is refused by the Phase A guard; see the refusals).
        {"fn(g(a)) { a.push(1); return a.length() }\nb := [5]\nprint(g(deepcopy(b)))\nprint(b.length())\n", "2\n1\n"},
        {"i := 0\nwhile(i < 9) { i += 1; if(i == 3) { return i } }\n", "3\n"},
        {"k := 1\nif(true) { k := 2; print(k) }\nprint(k)\n", "2\n1\n"},
        // Review round 1.
        {"a := [1, 2]\nprint(a.size())\n", "2\n"},                                       // D3: size() on arrays
        {"x := 0.5 - 0.5\nprint(-x)\nprint(x)\n", "0\n0\n"},                            // D1: a computed zero
        {"i := 0\nwhile(i < 3) { i += 1; if(i == 2) { break } }\nprint(i)\n", "2\n"},   // D2: jump last
        {"fn(f(p)) { return p.length() }\nprint(f([1, 2]))\n", "2\n"},
        // CP12 review round 1, D3: -INT64_MIN is an exact Decimal; print and
        // concatenation render its spelling, as legacy (exit 70 before).
        {"q := 2147483648\nm := (0 - q * q) * 2\nd := -m\nprint(d)\nprint(-d)\nprint(\"s\" + d)\nprint(d + \"s\")\n",
         "9223372036854775808\n-9223372036854775808\ns9223372036854775808\n9223372036854775808s\n"},
        {"q := 2147483648\nm := (0 - q * q) * 2\nd := -m\ni := 0\nwhile (i < 1) { i += 1\nprint(d)\nprint(\"s\" + d) }\n",
         "9223372036854775808\ns9223372036854775808\n"},
        {"fn(f(d)) { return d }\nq := 2147483648\nm := (0 - q * q) * 2\nprint(f(-m))\nprint(-m - 1)\nprint(-m / 2)\n",
         "9223372036854775808\n9.223372036854776e+18\n4611686018427387904\n"},
        // A parameter copy called with a fractional double literal: legacy
        // value-types the argument as double, as the declaration does.
        {"fn(f(s)) {\n  out := s\n  print(out)\n  out = 1.5\n  print(out)\n  return 0\n}\ni := 0\n"
         "while (i < 1) { f(2.5); i += 1 }\n", "2.5\n1.5\n"},
    };
    for (const Case& c : cases) {
        const rt_vm_tool::Run r = rt_vm_tool::run(c.source);
        CHECK(r.reason.empty());
        CHECK(r.result.reason == StopReason::None);
        CHECK(r.output == c.output);
        if (r.output != c.output || !r.reason.empty())
            std::fprintf(stderr, "  program: %s  got [%s] reason [%s]\n", c.source, r.output.c_str(), r.reason.c_str());
    }
}

void check_fallbacks() {
    // Since the CP10 review fixes (integrated before CP11), the parser marks
    // several shapes Opaque that the CP11 compiler also refused; the parser's
    // verdict comes first (the compiler checks stay as a second line).
    const Case cases[] = {
        {"fn(f()) { return n }\nprint(f())\n", "free-name"},
        // CP12 phase B: a declaration after statements is admitted unless a
        // call can run before it (directly or through another function).
        {"print(f())\nfn(f()) { return 1 }\n", "fn-called-before-declaration"},
        {"fn(g()) { return f() }\nprint(g())\nfn(f()) { return 1 }\n", "fn-called-before-declaration"},
        {"x := 1\nif (x > 5) { print(f()) }\nfn(f()) { return 1 }\n", "fn-called-before-declaration"},
        // Const object admission is scoped to standalone script code.
        {"fn(f()) { const c := {\"a\": 1}; return c.a }\nprint(f())\n", "declare-const"},
        {"fn(loop(a, b)) { return 0 }\nprint(loop(1, 2))\n", "fn-name-reserved"},
        {"x := \"a\"\nprint(x.replace_once(\"a\", \"b\"))\n", "method:replace_once"},  // CP14: split is bound
        {"print(args)\n", "unresolved-name"},
        {"a := [1]\nprint(a [0])\n", "opaque:legacy-runtime-error"},
        {"a := [1,]\n", "opaque:legacy-runtime-error"},
        {"o := {\"a\": 1, \"a\": 2}\n", "opaque:legacy-runtime-error"},
        {"x := 1\nx\n", "expression-statement"},
        {"f := (x) => x\n", ""},
        {"if(1 { }\n", "parse-error"},
        {"x := 2\nprint(!x + 1)\n", "opaque:irregular-legacy-parse"},
        {"x := 2\ny := 1\nprint(y && !x || true)\n", ""},
        // D2: legacy ignores a jump followed by statements in its block.
        {"i := 0\nwhile(i < 3) { i += 1; break; print(\"after\") }\n", "jump-not-last"},
        {"i := 0\nwhile(i < 3) { i += 1; if(true) { continue; print(\"x\") } }\n", "jump-not-last"},
        // D4/D5: names legacy dispatches specially (generated from its source).
        {"fn(args(x)) { return 42 }\nprint(args(1))\n", "fn-name-reserved"},
        {"fn(cmd(x)) { return 42 }\nprint(cmd(1))\n", "fn-name-reserved"},
        {"fn(f()) { args := 1\nreturn args }\nprint(f())\n", "binding-name-reserved"},
        {"loop := 1\nprint(loop)\n", "binding-name-reserved"},
        // CP25-R: a reserved parameter name is refused only when it is called
        // in the body (legacy calls the built-in there).
        {"fn(f(args)) { args(1)\nreturn 0 }\nprint(f(1))\n", "param-name-reserved"},
        // Review round 2: statically known errors are refused, not replayed.
        {"x := 1\nx := 2\n", "static-error:redeclared"},
        // CP25-R: outside loop code and return expressions the call raises
        // legacy's arity Error at run time; loop code keeps the refusal.
        {"fn(f(a)) { return a }\ni := 0\nwhile(i < 1) { i += 1\nprint(f()) }\n", "static-error:arity"},
        {"o := {\"k\": 1}\no.k = 2\n", "static-error:member-assign"},
    };
    for (const Case& c : cases) {
        const rt_vm_tool::Run r = rt_vm_tool::run(c.source);
        CHECK(r.reason == c.output);
        if (r.reason != c.output) std::fprintf(stderr, "  program: %s  reason [%s]\n", c.source, r.reason.c_str());
    }
    // Owner 2026-12-13 (B5): a computed aggregate place argument is a shared
    // value; the callee may mutate the aggregate but never the caller's
    // binding or storage location.
    for (const char* source : {
             "fn(f(p)) { p.push(9) }\no := {\"k\": [1]}\nf(o.k)\n",
             "fn(f(p)) { p[0] = 5 }\na := [[1]]\nf(a[0])\n",
             "fn(h(z)) { z.push(8) }\nfn(f(p)) { h(p) }\no := {\"k\": [1]}\nf(o.k)\n"}) {
        const rt_vm_tool::Run r = rt_vm_tool::run(source);
        CHECK(r.reason.empty());
        CHECK(r.result.reason == StopReason::None);
    }
}

// CP12: run-time errors are reported by the VM itself (legacy's message);
// nothing is replayed. Shapes whose legacy behaviour depends on a run-time
// kind are refused before execution instead (former replay reasons).
void check_errors() {
    struct ErrorCase {
        const char* source;
        StopReason reason;
        const char* message;  // for Error; for None, the output
    };
    const ErrorCase cases[] = {
        // CP14B: fixed arity diagnostic is emitted before operand execution.
        {"a := [1]\na.push(1, 2)\n", StopReason::Error, "push: expected one argument"},
        {"print(1 / 0)\n", StopReason::Error, "division by zero"},
        {"x := 1\nx = \"s\"\n", StopReason::Error, "cannot assign string to int binding 'x'"},
        {"a := [1]\nprint(a[3])\n", StopReason::Error, "JSON array index 3 is out of range in 'a[3]'"},
        {"e := error(\"x\")\nprint(e.cause.message)\n", StopReason::Error, "value has no member: message"},
        {"x := 4000000000\nprint(x * x)\n", StopReason::Error, "signed 64-bit integer overflow"},
        {"x := 100000000\nprint(x * x)\n", StopReason::None, "10000000000000000\n"},
        {"x := 0\ny := -1\nprint(x * y)\n", StopReason::None, "0\n"},
        {"a := [1]\na[0] = \"s\"\nprint(a[0])\n", StopReason::None, "s\n"},
        {"o := {\"k\": 1}\nprint(o.size())\n", StopReason::None, "1\n"},
        {"x := 1\nprint(\"$[x]\")\n", StopReason::None, "1\n"},
        {"print(\"a\\tb\")\n", StopReason::None, "a\tb\n"},
        {"print(9007199254740993)\n", StopReason::None, "9007199254740993\n"},
        {"o := {\"k\": 1}\nprint(o.length())\n", StopReason::Error, "unknown value or malformed expression: o.length()"},
        {"x := 1\nx = x + 0.5\n", StopReason::Error, "cannot assign double to int binding 'x'"},
        // D3: an integral Decimal index (-INT64_MIN) is out of range, as legacy.
        {"q := 2147483648\nd := -((0 - q * q) * 2)\na := [1]\nprint(a[d])\n", StopReason::Error,
         "JSON array index 9223372036854775808 is out of range in 'a[d]'"},
        {"q := 2147483648\nd := -((0 - q * q) * 2)\na := [1]\na[d] = 2\n", StopReason::Error, "index out of range: d"},
        // D-018a: one number rule everywhere, each statement evaluated once
        // (legacy prints 9007199254740992 for the second, a loop double).
        {"w := 9007199254740991\ni := 0\nwhile(i < 1) { i += 1; q := w + 2; print(q); print(w + 2) }\n",
         StopReason::None, "9007199254740993\n9007199254740993\n"},
        // D-018c: errors at the failing expression, no "return: " prefix.
        {"fn(f(a)) { return a[2] }\nprint(f([1]))\n", StopReason::Error,
         "JSON array index 2 is out of range in 'a[2]'"},
        // Reconciled package guard controls: these now execute with legacy's
        // reached values/errors (the old refusals were VM limitations).
        {"o := {\"k\": 1}\ni := 0\nwhile(i < 1) { i += 1; print(o.length()) }\n", StopReason::None, "1\n"},
        {"fn(f(p)) {\nif (p > 1) { return 1 }\nreturn 0\n}\nprint(f(\"s\"))\n", StopReason::Error,
         "@if ordering comparisons require two numbers or two strings of the same type"},
        {"s := \"a\"\nwhile (s < 1) { s = \"b\" }\n", StopReason::Error,
         "ordering comparisons require two numbers or two strings"},
        {"x := null\nprint(x.size())\n", StopReason::Error,
         "unknown value or malformed expression: x.size()"},
        {"o := {\"k\": [1, {\"z\": 4}]}\ni := 1\nprint(o.k[i].z)\n", StopReason::None, "4\n"},
    };
    for (const ErrorCase& c : cases) {
        const rt_vm_tool::Run r = rt_vm_tool::run(c.source);
        CHECK(r.reason.empty());
        CHECK(r.result.reason == c.reason);
        if (c.reason == StopReason::Error) CHECK(r.result.message == c.message);
        else CHECK(r.output == c.message);
        if (r.result.reason != c.reason || (c.reason == StopReason::Error && r.result.message != c.message))
            std::fprintf(stderr, "  program: %s  stop [%s] %s\n", c.source, stop_reason_name(r.result.reason),
                         r.result.message.c_str());
    }
    // Former replay reasons, and context-dependent legacy behaviour (D-018),
    // refused before execution.
    const Case refused[] = {
        {"x := 0\ni := 0\nwhile(i < 1) { i += 1; print(-x) }\n", "context:negative-zero"},
        // A fused condition takes the comparison's kind check (an ordering
        // of a string and a number reached the VM as an internal failure).
        {"x := 7.5\ni := 0\nwhile(i < 1) { i += 1; x %= 2 }\n", "context:modulo-assignment"},
        {"s := \"a\" + 0.5\ni := 0\nwhile(i < 1) { i += 1; s += \"b\" }\n", "context:string-append-type"},
        // Review round 2: a loop-code assignment whose binding-type check
        // could fail (legacy words that error differently there, D-018c).
        {"x := 0\ni := 0\nwhile (i < 1) { i += 1\nx = \"s\" }\n", "context:assignment-error"},
        {"fn(f(a)) {\nx := 1\nx = a\nreturn x }\ni := 0\nwhile (i < 1) { i += 1\nprint(f(\"s\")) }\n",
         "context:assignment-error"},
        // CP25-R: print([1]) compiles; the VM raises legacy's print Error.
        {"s := \"abc\"\nprint(s.size())\n", "type:length"},
        {"x := 5\nprint(x.length())\n", "type:length"},
        {"print(\"a\" < 1)\n", "type:<"},
        {"s := \"a\"\nprint(-s)\n", "type:unary"},
        {"s := \"a\"\ns += 1\n", "type:compound-assignment"},
        {"print(\"a\" + [1])\n", "type:+"},
    };
    for (const Case& c : refused) {
        const rt_vm_tool::Run r = rt_vm_tool::run(c.source);
        CHECK(r.reason == c.output);
        if (r.reason != c.output)
            std::fprintf(stderr, "  program: %s  reason [%s]\n", c.source, r.reason.c_str());
    }
    // Owner decisions (2026-12-13): an uncertain loop assignment and a path
    // argument reach the ordinary run-time checks (both engines agree on the
    // reached error/result), not a context-dependent pre-refusal.
    {
        const auto widened = rt_vm_tool::run("x := 1\ni := 0\nwhile(i < 2) { x = x + 0.5; i += 1 }\n");
        CHECK(widened.reason.empty());
        CHECK(widened.result.reason == StopReason::Error);
        const auto compound_widened = rt_vm_tool::run("n := 7\nh := 5.5\ni := 0\nwhile (i < 1) { i += 1\nn += h }\n");
        CHECK(compound_widened.reason.empty());
        CHECK(compound_widened.result.reason == StopReason::Error);
        const auto path_value = rt_vm_tool::run(
            "fn(f(p)) { return p.length() }\no := {\"k\": [1, 2]}\nprint(f(o.k))\n");
        CHECK(path_value.reason.empty());
        CHECK(path_value.result.reason == StopReason::None);
        CHECK(path_value.output == "2\n");
    }
    // B5 (D-NEXT-refsem-b): the `aliasing` and Phase A guard refusals are deleted; these run with
    // shared references (g's push reaches b: plan section 8 Q3 row 1; legacy copies: 2 1).
    const Case shared[] = {
        {"a := [1]\nb := a\n", ""},
        {"fn(g(a)) { a.push(1); return a.length() }\nb := [5]\nprint(g(b))\nprint(b.length())\n", "2\n2\n"},
        {"fn(f()) { a := [1]\n return a }\nx := f()\n", ""},
    };
    for (const Case& c : shared) {
        const rt_vm_tool::Run r = rt_vm_tool::run(c.source);
        CHECK(r.reason.empty() && r.result.reason == StopReason::None && r.output == c.output);
    }
}

void check_literals() {
    Value v;
    CHECK(decode_number_literal("42", v) && v.is(Kind::Int) && v.as_int() == 42);
    CHECK(decode_number_literal("9007199254740991", v) && v.as_int() == 9007199254740991);
    CHECK(decode_number_literal("9007199254740992", v) && v.as_int() == 9007199254740992);
    CHECK(decode_number_literal("9223372036854775807", v) && v.as_int() == 9223372036854775807);
    CHECK(!decode_number_literal("9223372036854775808", v));
    CHECK(!decode_number_literal("007", v));
    CHECK(decode_number_literal("1.5", v) && v.is(Kind::Double) && v.as_double() == 1.5);
    CHECK(decode_number_literal(".5", v) && v.as_double() == 0.5);
    CHECK(decode_number_literal("5.", v) && v.as_double() == 5.0);
    CHECK(decode_number_literal("1e3", v) && v.as_double() == 1000.0);
    CHECK(decode_number_literal("1e300", v) && v.is(Kind::Decimal));
    CHECK(decode_number_literal("0.1000000000000000055511151231257827", v) && v.as_double() == 0.1);
    CHECK(decode_number_literal("0.0", v) && v.is(Kind::Decimal));
    CHECK(decode_number_literal("5e-324", v) && v.is(Kind::Decimal));
    CHECK(!decode_number_literal(".03e-467", v));
    CHECK(!decode_number_literal("06490551634104E-452", v));
    CHECK(decode_string_literal("\"abc\"", v) && string_view_of(v) == "abc");
    CHECK(decode_string_literal("'it'", v) && string_view_of(v) == "it");
    CHECK(decode_string_literal("\"a\\nb\"", v) && string_view_of(v) == "a\nb");
    CHECK(decode_string_literal("\"a$b\"", v) && string_view_of(v) == "a$b");
    CHECK(!decode_string_literal("\"a$[x]\"", v));
    CHECK(!decode_string_literal("\"\xff\"", v));
    CHECK(decode_string_literal("\"\xe2\x9c\x93\"", v));
}

// Int rendering must equal legacy's rendering of the same value as a double.
void check_rendering() {
    std::mt19937_64 rng(20261018);
    for (int k = 0; k < 20000; ++k) {
        const std::int64_t i = static_cast<std::int64_t>(rng() % (std::uint64_t(1) << 54)) - (std::int64_t(1) << 53) + 1;
        std::string mine;
        CHECK(append_rendered(Value::integer(i), mine));
        const std::string theirs = nift::RuntimeValue(static_cast<double>(i)).dump(0);
        CHECK(mine == theirs);
        if (mine != theirs) std::fprintf(stderr, "  %s vs %s\n", mine.c_str(), theirs.c_str());
    }
    std::string text;
    CHECK(!append_rendered(make_array(), text));
}

void check_frame_budget() {
    const char* deep = "fn(d(n)) { if(n == 0) { return 0 } return d(n - 1) + 1 }\nprint(d(99990))\n";
    rt_vm_tool::Run ok = rt_vm_tool::run(deep);
    CHECK(ok.result.reason == StopReason::None && ok.output == "99990\n");
    const char* deeper = "fn(d(n)) { if(n == 0) { return 0 } return d(n - 1) + 1 }\nprint(d(100000))\n";
    const rt_vm_tool::Run too_deep = rt_vm_tool::run(deeper);
    CHECK(too_deep.result.reason == StopReason::Error && too_deep.result.beyond_legacy_depth);
    CHECK(too_deep.result.message == "callable recursion depth exceeded: d");
    VmOptions small;
    small.max_frames = 10;
    CHECK(rt_vm_tool::run("fn(d(n)) { if(n == 0) { return 0 } return d(n - 1) }\nprint(d(9))\n", small).result.reason ==
          StopReason::None);
    CHECK(rt_vm_tool::run("fn(d(n)) { if(n == 0) { return 0 } return d(n - 1) }\nprint(d(10))\n", small).result.reason ==
          StopReason::Error);
}

// Nift-to-Nift calls must not recurse on the C++ stack: 90,000 nested calls
// run on a thread with a 256 KiB stack.
void* deep_on_small_stack(void* out) {
    const rt_vm_tool::Run r = rt_vm_tool::run(
        "fn(d(n)) { if(n == 0) { return 0 } return d(n - 1) + 1 }\nprint(d(90000))\n");
    *static_cast<bool*>(out) = r.result.reason == StopReason::None && r.output == "90000\n";
    return nullptr;
}

void check_no_native_recursion() {
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    pthread_t thread;
    bool ok = false;
    CHECK(pthread_create(&thread, &attr, deep_on_small_stack, &ok) == 0);
    pthread_join(thread, nullptr);
    pthread_attr_destroy(&attr);
    CHECK(ok);
}

struct Flushed {
    std::string text;
    int calls = 0;
};

void flush_into(std::string& output, void* context) {
    auto* f = static_cast<Flushed*>(context);
    f->text += output;
    ++f->calls;
    output.clear();
}

// CP12: output streams through the flush hook (nothing is ever replayed).
void check_streaming() {
    Flushed flushed;
    VmOptions options;
    options.flush_threshold = 16;
    options.flush = &flush_into;
    options.flush_context = &flushed;
    rt_vm_tool::Run r = rt_vm_tool::run("i := 0\nwhile(i < 10) { print(\"line\"); i += 1 }\n", options);
    CHECK(r.result.reason == StopReason::None);
    CHECK(flushed.calls > 0);
    CHECK(flushed.text.size() + r.output.size() == 50);
    // Output before an error stays written (legacy streams it too).
    Flushed before;
    options.flush_context = &before;
    rt_vm_tool::Run e = rt_vm_tool::run("i := 0\nwhile(i < 10) { print(\"line\"); i += 1 }\nprint(1 / 0)\n", options);
    CHECK(e.result.reason == StopReason::Error && before.text.size() + e.output.size() == 50);
}

// Review R1 / round 2 R5: memory is bounded exactly (live rt heap + stacks).
void check_memory_budget() {
    const char* growing =
        "fn(f(n, s)) { t := s + \"xxxxxxxx\"; if (n == 0) { return 0 } return f(n - 1, t) + 1 }\nprint(f(5000, \"a\"))\n";
    VmOptions tight;
    tight.heap_budget = 8 << 20;  // 8 MiB
    rt_vm_tool::Run r = rt_vm_tool::run(growing, tight);
    CHECK(r.result.reason == StopReason::Error);
    CHECK(r.result.beyond_legacy_depth);
    rt_vm_tool::Run fine = rt_vm_tool::run(growing);
    CHECK(fine.result.reason == StopReason::None && fine.output == "5000\n" && fine.result.beyond_legacy_depth);
    VmOptions few;
    few.max_registers = 4096;
    CHECK(rt_vm_tool::run("fn(d(n)) { if(n == 0) { return 0 } return d(n - 1) + 1 }\nprint(d(5000))\n", few)
              .result.reason == StopReason::Error);
    CHECK(!rt_vm_tool::run("fn(d(n)) { if(n == 0) { return 0 } return d(n - 1) }\nprint(d(63))\n")
               .result.beyond_legacy_depth);
    CHECK(rt_vm_tool::run("fn(d(n)) { if(n == 0) { return 0 } return d(n - 1) }\nprint(d(64))\n")
              .result.beyond_legacy_depth);
    // R5: frames holding [[s]] with distinct ~400 KB strings (nested values,
    // which the old two-level scan missed) stop at the budget, deep.
    const char* hidden =
        "fn(mk(n)) { s := \"B\" + n\nk := 0\nwhile(k < 16) { s += s; k += 1 }\nreturn [[s]] }\n"
        "fn(f(n)) { if(n == 0) { return 0 }\nw := mk(n)\nreturn f(n - 1) + w.length() }\nprint(f(60000))\n";
    VmOptions mid;
    mid.heap_budget = 64 << 20;
    rt_vm_tool::Run h = rt_vm_tool::run(hidden, mid);
    CHECK(h.result.reason == StopReason::Error && h.result.beyond_legacy_depth);
    // Exceeding the budget at a depth legacy also reaches is an internal
    // failure (reported, never replayed).
    VmOptions small;
    small.heap_budget = 4 << 20;
    rt_vm_tool::Run flat = rt_vm_tool::run("s := \"abcdefghijklmnopq\"\nk := 0\nwhile(k < 20) { s += s; k += 1 }\n"
                                           "print(s.length())\n", small);
    CHECK(flat.result.reason == StopReason::Internal && !flat.result.beyond_legacy_depth);
    // R6 (CP12): values nested deeper than the source's own literals cannot
    // be built any more (a place holding an aggregate is not copied into a
    // literal: aliasing), so `==` needs no depth bound.
}

// Review round 3. F1: element-assignment targets; F2: comparison chains; F3:
// tree depth bounded before any analysis.
void check_round3_fallbacks() {
    const Case cases[] = {
        {"a := [1, 2, 3]\na[a.length() - 1] = 9\nprint(a[2])\n", "index-target"},
        {"a := [1, 2]\no := {\"k\": 1}\na[o.k] = 9\n", "index-target"},
        {"a := [1, 2]\na[1.0] = 9\n", "index-target"},
        {"fn(g(x)) { return 0 }\na := [1]\na[g(\"x.y\")] = 9\n", "index-target"},
        {"a := [1, 2]\ni := 1\na[(i)] = 9\n", "index-target"},
        {"a := [1, 2]\ni := 0\na[i + 1] = 9\n", "index-target"},
        {"a := [1, 2]\ni := 0\na[i + 1] += 1\n", "index-target"},  // checkpoint 1: a[0] += 1 compiles
        {"o := {\"k\": 1}\no.k += 1\n", "compound-target"},
        {"print(1 != 1 == 1)\n", "comparison-chain"},
        {"x := 1\nprint((x < 2) == true)\n", "comparison-chain"},
        {"x := 1\nif (true == (x >= 2)) { print(1) }\n", "comparison-chain"},
        {"x := 1\nwhile ((x < 2) != false) { x += 1 }\n", "comparison-chain"},
    };
    for (const Case& c : cases) {
        const rt_vm_tool::Run r = rt_vm_tool::run(c.source);
        CHECK(r.reason == c.output);
        if (r.reason != c.output) std::fprintf(stderr, "  program: %s  reason [%s]\n", c.source, r.reason.c_str());
    }
    // Admitted forms still compile and run.
    const Case ok[] = {
        {"a := [1, 2, 3]\ni := 2\na[i] = 7\na[0] = 5\na[ i ] = a[i] + 1\nprint(a[0] + a[2])\n", "13\n"},
        {"a := [1, 2]\na[0] += 1\ng := [[1]]\ng[0][0] *= 3\no := {\"k\": 1}\no[\"k\"] -= 4\n"
         "print(a[0] + g[0][0] + o[\"k\"])\n", "2\n"},  // checkpoint 1
        {"x := 1\nprint(x < 2)\nprint((x + 1) == 2)\nprint((x < 2) && (x > 0))\n", "true\ntrue\ntrue\n"},
    };
    for (const Case& c : ok) {
        const rt_vm_tool::Run r = rt_vm_tool::run(c.source);
        CHECK(r.reason.empty() && r.output == c.output);
        if (!r.reason.empty() || r.output != c.output)
            std::fprintf(stderr, "  program: %s  got [%s] reason [%s]\n", c.source, r.output.c_str(), r.reason.c_str());
    }
}

std::string chain(const char* head, const char* op, const char* term, int n, const char* tail) {
    std::string s = head;
    for (int k = 0; k < n; ++k) {
        if (k) s += op;
        s += term;
    }
    return s + tail;
}

// No input may exhaust the stack during parsing or compilation: the deep
// inputs are compiled on a thread with a 512 KiB stack.
void* deep_inputs(void* out) {
    auto grouped_target = [](const char* target, const char* op) {
        return std::string("x := 1\na := [0]\no := {\"k\": 1}\n") + std::string(100, '(') + target +
               std::string(100, ')') + op + "\n";
    };
    auto id_calls = [](int n) {
        std::string text;
        for (int i = 0; i < n; ++i) text += "id(";
        text += "1";
        for (int i = 0; i < n; ++i) text += ")";
        return text;
    };
    const std::string sources[] = {
        chain("print(", " + ", "1", 100000, ")\n"),
        chain("print(", " && ", "true", 100000, ")\n"),
        chain("print(", " || ", "false", 100000, ")\n"),
        chain("print(", " ?? ", "null", 100000, ")\n"),
        chain("fn(f()) { return ", " - ", "1", 100000, " }\nprint(f())\n"),
        chain("i := 0\nwhile (i < 1) { i += 1\nprint(", " + ", "1", 100000, ") }\n"),
        std::string("print(") + std::string(100000, '(') + "1" + std::string(100000, ')') + ")\n",
        std::string("print(") + std::string(100000, '[') + "1" + std::string(100000, ']') + ")\n",
        std::string("print(") + std::string(100000, '-') + "1)\n",
        chain("", "", "if (true) {\n", 3000, "print(1)\n") + chain("", "", "}\n", 3000, ""),
        grouped_target("x", " = 5"), grouped_target("x", "++"), grouped_target("x", " += 2"),
        grouped_target("a[0]", " = 5"), grouped_target("a[0]", "++"), grouped_target("a[0]", " += 2"),
        grouped_target("o.k", " = 5"),
        "fn(id(x)) { return x }\nx := print(" + id_calls(95) + ")\n",
        "fn(id(x)) { return x }\nx := [print(" + id_calls(94) + ")]\n",
        "fn(id(x)) { return x }\nfn(f(x)) { return x }\nf(print(" + id_calls(95) + "))\n",
    };
    int refused = 0;
    for (const std::string& s : sources) refused += rt_vm_tool::compile(s).program ? 0 : 1;
    *static_cast<int*>(out) = refused;
    return nullptr;
}

void* deep_admitted(void* out) {
    std::string text = "fn(id(x)) { return x }\nprint(";
    for (int i = 0; i < 95; ++i) text += "id(";
    text += "1";
    for (int i = 0; i < 95; ++i) text += ")";
    text += ")\n";
    *static_cast<bool*>(out) = rt_vm_tool::compile(text).program != nullptr;
    return nullptr;
}

void check_deep_inputs() {
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 * 1024);
    pthread_t thread;
    int refused = -1;
    CHECK(pthread_create(&thread, &attr, deep_inputs, &refused) == 0);
    pthread_join(thread, nullptr);
    CHECK(refused == 19);
    // The top-level output call at the same limit is admitted. Sanitizer
    // instrumentation uses more stack per frame, so only the instrumented
    // build scales this thread; production keeps the 512 KiB low-stack check.
    CHECK(pthread_attr_setstacksize(
        &attr, NIFT_TEST_INSTRUMENTED ? 2u * 1024u * 1024u : 512u * 1024u) == 0);
    bool admitted = false;
    CHECK(pthread_create(&thread, &attr, deep_admitted, &admitted) == 0);
    pthread_join(thread, nullptr);
    CHECK(admitted);
    pthread_attr_destroy(&attr);
    // Pure grouping parentheses are stripped iteratively, so even 100,000 of
    // them compile on the 512 KiB thread stack (legacy parity).
    const std::string grouping = std::string("print(") + std::string(100000, '(') + "1" +
                                 std::string(100000, ')') + ")\n";
    CHECK(rt_vm_tool::compile(grouping).program != nullptr);
    CHECK(rt_vm_tool::compile(chain("print(", " + ", "1", 100000, ")\n")).reason == "nesting-limit");
    CHECK(rt_vm_tool::compile(chain("x := 1", " + 1", "", 100000, "\n")).reason == "nesting-limit");
    // A long flat statement list has no depth and still compiles.
    const rt_vm_tool::Run flat = rt_vm_tool::run(chain("x := 0\n", "", "x += 1\n", 50000, "print(x)\n"));
    CHECK(flat.reason.empty() && flat.output == "50000\n");
}

void check_depth_boundaries() {
    auto flat = [](int terms) {
        std::string text = "x := 1";
        for (int i = 1; i < terms; ++i) text += " + 1";
        return text + "\nprint(x)\n";
    };
    auto arrays = [](int n) { return "x := " + std::string(n, '[') + "1" + std::string(n, ']') + "\n"; };
    auto calls = [](int n) {
        std::string text = "fn(id(x)) { return x }\nprint(";
        for (int i = 0; i < n; ++i) text += "id(";
        text += "1";
        for (int i = 0; i < n; ++i) text += ")";
        return text + ")\n";
    };
    auto unary = [](int n) { return "x := " + std::string(n, '!') + "true\nprint(x)\n"; };
    auto method = [](int n) {
        std::string links;
        for (int i = 0; i < n; ++i) links += ".to_string()";
        return "s := \"a\"\nprint(s" + links + ")\n";
    };
    auto id_calls = [](int n) {
        std::string text;
        for (int i = 0; i < n; ++i) text += "id(";
        text += "1";
        for (int i = 0; i < n; ++i) text += ")";
        return text;
    };
    auto mixed = [](int depth) {
        const int n = depth - 3;
        return std::string("fn(id(x)) { return x }\nx := id(") + std::string(n, '[') + "-1" +
               std::string(n, ']') + ")\nprint(1)\n";
    };
    auto grouped_target = [](int n, const std::string& target, const std::string& op) {
        return "x := 1\na := [0]\no := {\"k\": 1}\n" + std::string(n, '(') + target +
               std::string(n, ')') + op + "\n";
    };
    for (int n : {47, 48, 49, 253, 254}) CHECK(rt_vm_tool::compile(flat(n)).program != nullptr);
    for (int n : {255, 256, 257}) CHECK(rt_vm_tool::compile(flat(n)).reason == "nesting-limit");
    for (int n : {94, 95}) CHECK(rt_vm_tool::compile(arrays(n)).program != nullptr);
    for (int n : {96, 97}) CHECK(rt_vm_tool::compile(arrays(n)).reason == "opaque:nesting-limit");
    for (int n : {94, 95}) CHECK(rt_vm_tool::compile(calls(n)).program != nullptr);
    for (int n : {96, 97}) CHECK(rt_vm_tool::compile(calls(n)).reason == "opaque:nesting-limit");
    for (int n : {94, 95}) CHECK(rt_vm_tool::compile(method(n)).program != nullptr);
    for (int n : {96, 97}) CHECK(rt_vm_tool::compile(method(n)).reason == "opaque:nesting-limit");
    for (int n : {94, 95}) CHECK(rt_vm_tool::compile(unary(n)).program != nullptr);
    for (int n : {96, 97}) CHECK(rt_vm_tool::compile(unary(n)).reason == "opaque:nesting-limit");
    for (int depth : {96, 97}) CHECK(rt_vm_tool::compile(mixed(depth)).program != nullptr);
    CHECK(rt_vm_tool::compile(mixed(98)).reason == "opaque:nesting-limit");
    // The output baseline applies only to a whole top-level output call.
    CHECK(rt_vm_tool::compile(calls(95)).program != nullptr);
    CHECK(rt_vm_tool::compile("fn(id(x)) { return x }\nx := print(" + id_calls(95) + ")").reason ==
          "opaque:nesting-limit");
    CHECK(rt_vm_tool::compile("fn(id(x)) { return x }\nx := [print(" + id_calls(94) + ")]").reason ==
          "opaque:nesting-limit");
    CHECK(rt_vm_tool::compile("fn(id(x)) { return x }\nfn(f(x)) { return x }\nf(print(" +
                              id_calls(95) + "))").reason == "opaque:nesting-limit");
    CHECK(rt_vm_tool::compile("fn(id(x)) { return x }\nprint(" + id_calls(95) + ") + 1").reason ==
          "opaque:nesting-limit");
    // A wholly grouped assignment/increment target is legacy's run-time error,
    // never a VM write (regression from the grouping collapse).
    for (int n : {1, 65, 100})
        for (const char* target : {"x", "a[0]", "o.k"})
            for (const char* op : {" = 5", "++", " += 2"})
                CHECK(rt_vm_tool::compile(grouped_target(n, target, op)).reason ==
                      "opaque:legacy-runtime-error");
    // Pure grouping does not consume the expression bound.
    for (int n : {500, 5000, 8000}) {
        const std::string source = "x := " + std::string(n, '(') + "1" + std::string(n, ')') + "\nprint(x)\n";
        const rt_vm_tool::Run run = rt_vm_tool::run(source);
        CHECK(run.reason.empty() && run.output == "1\n");
    }
}

void check_legacy_names() {
    for (const char* name : {"is_null", "is_enum", "is_collection", "title", "name", "loop", "print", "error",
                             "build_all", "first", "split", "json"})
        CHECK(legacy_special_name(name));
    for (const char* name : {"fib", "add", "x", "n", "f0", "rec", "total"}) CHECK(!legacy_special_name(name));
    CHECK(legacy_special_name_count() > 150);
}

void check_code_shape() {
    rt_vm_tool::Compiled c = rt_vm_tool::compile(
        "fn(add(a, b)) { return a + b }\ni := 0\ns := 0\nwhile(i < 10) { s = add(s, i); i += 1 }\nprint(s)\n");
    CHECK(c.program != nullptr);
    if (!c.program) return;
    const std::string text = disassemble(*c.program);
    // CP12 (D-018): one proto per function, whatever the calling context;
    // flags=1 (kInstrLoopPath) is evidence only.
    CHECK(text.find("Call 4 1 2 flags=1") != std::string::npos);  // arguments in place
    CHECK(text.find("JmpNotLt") != std::string::npos);            // fused loop condition
    CHECK(text.find("AddI 1 1 1 flags=1") != std::string::npos);  // i += 1
    CHECK(text.find("JmpLarge") == std::string::npos);            // no re-evaluation code
    CHECK(c.program->protos.size() == 2);
    CHECK(c.program->protos[1]->nparams == 2);
}

} // namespace

// CP12 review round 1, D2: integer arithmetic at the int64 bounds.
// INT64_MIN % -1 trapped with SIGFPE in the Mod fast path (now 0, as legacy
// and CP09); AddI computed x + offset before its range check (signed
// overflow, UB, near INT64_MIN/MAX). test-rt-vm-sanitize runs these under
// UBSan. Kept self-contained so it applies to CP11 (runtime-2) as well.
void check_integer_bounds() {
    using Stop = decltype(VmResult().reason);  // StopReason (CP12) / BailReason (CP11)
    const char* min = "q := 2147483648\nm := (0 - q * q) * 2\n";  // INT64_MIN
    const Case outputs[] = {
        {"n := 0 - 1\nprint(m % n)\nprint(m % (0 - 1))\nm %= n\nprint(m)\n", "0\n0\n0\n"},
        {"i := 0\nwhile (i < 2) { i += 1\nprint(m % (0 - 1)) }\n", "0\n0\n"},
        {"print(m / (0 - 1))\nprint(m % 7)\nprint(m % (0 - 7))\n", "9.223372036854776e+18\n-1\n-1\n"},
    };
    for (const Case& c : outputs) {
        const std::string source = std::string(min) + c.source;
        const rt_vm_tool::Run r = rt_vm_tool::run(source.c_str());
        CHECK(r.reason.empty() && r.result.reason == Stop::None && r.output == c.output);
        if (r.output != c.output) std::fprintf(stderr, "  program: %s  got [%s]\n", source.c_str(), r.output.c_str());
    }
    {
        const rt_vm_tool::Run r =
            rt_vm_tool::run("fn(f(a, b)) { return a % b }\nq := 2147483648\nprint(f((0 - q * q) * 2, 0 - 1))\n");
        CHECK(r.reason.empty() && r.result.reason == Stop::None && r.output == "0\n");
    }
    const Case errors[] = {
        {"m--\n", "signed 64-bit integer overflow"},
        {"m -= 1\n", "signed 64-bit integer overflow"},
        {"x := 0 - (m + 1)\nx++\n", "signed 64-bit integer overflow"},
        {"x := 0\nprint(5 % x)\n", "modulo by zero"},
        {"x := 0\nprint(5 / x)\n", "division by zero"},
    };
    for (const Case& c : errors) {
        const std::string source = std::string(min) + c.source;
        const rt_vm_tool::Run r = rt_vm_tool::run(source.c_str());
        CHECK(r.reason.empty() && r.result.reason == Stop::Error && r.result.message == c.output);
        if (r.result.message != c.output)
            std::fprintf(stderr, "  program: %s  got [%s]\n", source.c_str(), r.result.message.c_str());
    }
}

// CP12 review round 1, D1: the kind inference converges on long call chains
// (worklist, not passes over the unit), and when it cannot it refuses the
// unit; it never gives up into "unknown" kinds that switch checks off.
std::string chain_program(int n, const char* tail) {
    std::string src = "fn(g0(a)) { return a }\n";
    for (int k = 1; k < n; ++k)
        src += "fn(g" + std::to_string(k) + "(a)) {\n  x := a\n  return g" + std::to_string(k - 1) + "(x)\n}\n";
    return src + "if (0 > 1) { print(g" + std::to_string(n - 1) + "(1)) }\n" + tail;
}

void check_kind_inference() {
    // The reviewer's repros: 201 functions (one more than the old 200-pass
    // limit), the chain never called; each tail must still be refused.
    const Case tails[] = {
        {"x := 0\ni := 0\nwhile (i < 1) { i += 1\nprint(-x) }\n", "context:negative-zero"},
        {"fn_v := 1\nprint(\"x\" < 1)\n", "type:<"},
        {"x := 1\ni := 0\nwhile (i < 2) { x = \"s\"; i++ }\nprint(x)\n", "context:assignment-error"},
    };
    for (int n : {199, 201, 500}) {
        for (const Case& c : tails) {
            const rt_vm_tool::Run r = rt_vm_tool::run(chain_program(n, c.source));
            CHECK(r.reason == c.output);
            if (r.reason != c.output) std::fprintf(stderr, "  chain %d %s: reason [%s]\n", n, c.output, r.reason.c_str());
        }
    }
    // CP14B's approved D-040 copy is independent. Keep long-chain coverage
    // as a positive execution assertion, rather than the obsolete refusal.
    // B5 (D-NEXT-refsem-b): `b := a` aliases (the guard is deleted), so the long
    // chain's push reaches `a` (2); an explicit deepcopy stays independent (1).
    for(int n:{199,201,500}) {
        const auto aliased=rt_vm_tool::run(chain_program(n,
            "a := [1]\nb := a\nb.push(2)\nprint(a.length())\n"));
        CHECK(aliased.reason.empty());CHECK(aliased.result.reason==StopReason::None);
        CHECK(aliased.output=="2\n");
        const auto copied=rt_vm_tool::run(chain_program(n,
            "a := [1]\nb := deepcopy(a)\nb.push(2)\nprint(a.length())\n"));
        CHECK(copied.reason.empty());CHECK(copied.result.reason==StopReason::None);
        CHECK(copied.output=="1\n");
    }
    // Convergence cost: a 500-function chain needs O(n) walks (each unit a
    // few times), not O(n) passes over all n functions.
    {
        const std::string src = chain_program(500, "print(g499(7))\n");
        Ast ast(src);
        const ParseResult parsed = parse_script(ast);
        CHECK(parsed.ok);
        const UnitPlan plan = plan_unit(ast, parsed.root);
        CHECK(plan.ok);
        const UnitKinds kinds = infer_unit_kinds(ast, parsed.root, plan);
        CHECK(kinds.converged && kinds.walks <= 4 * 501);
        if (kinds.walks > 4 * 501) std::fprintf(stderr, "  chain 500: %zu walks\n", kinds.walks);
        const rt_vm_tool::Run r = rt_vm_tool::run(src);
        CHECK(r.reason.empty() && r.output == "7\n");
        // Out of budget: not converged, and the unit is refused before
        // execution with an explicit reason (never compiled with weakened checks).
        CHECK(!infer_unit_kinds(ast, parsed.root, plan, 3).converged);
        CompileLimits limits;
        limits.kind_walks = 3;
        const CompileResult refused = compile_unit(ast, parsed.root, limits);
        CHECK(!refused.program && refused.reason == "analysis-limit:kinds");
    }
}

void check_nested_path_argument() {
    // A scalar element path nested in a larger argument expression is read as
    // an ordinary value (benchmark adapters pass p[i].to_int()).
    const auto r = rt_vm_tool::run(
        "fn(take(x)) { return x + 1 }\n"
        "p := [\"1\", \"2\"]\n"
        "print(take(p[1].to_int()))\n");
    CHECK(r.reason.empty());
    CHECK(r.result.reason == StopReason::None);
    CHECK(r.output == "3\n");
}

void check_benchmark_compat() {
    // G3: conventional `!` precedence; the receiver side effect runs once.
    const auto prefix = rt_vm_tool::run(
        "fn(side()) { print(\"S\"); return \"a.md\" }\n"
        "print(!side().ends_with(\".md\") && true)\n");
    CHECK(prefix.reason.empty());
    CHECK(prefix.result.reason == StopReason::None);
    CHECK(prefix.output == "S\nfalse\n");
    // G4: computed member/method receivers in loop-called code.
    const auto computed = rt_vm_tool::run(
        "fn(fo()) { return {\"k\": 1} }\n"
        "i := 0\nwhile(i < 1) { print(fo().k); i += 1 }\n");
    CHECK(computed.reason.empty());
    CHECK(computed.result.reason == StopReason::None);
    CHECK(computed.output == "1\n");
    // G8: the same string/integral number conversion in loop code.
    const auto convert = rt_vm_tool::run(
        "i := 0\nwhile(i < 1) { print(\"42\".to_int()); x := 7.0; print(x.to_int()); i += 1 }\n");
    CHECK(convert.reason.empty());
    CHECK(convert.result.reason == StopReason::None);
    CHECK(convert.output == "42\n7\n");
    // G9: an unproved element store reaches SetIndex's runtime protocol.
    const auto dynamic_store = rt_vm_tool::run(
        "fn(set(s)) { b := s[\"buf\"]; b[1] = 9 }\n"
        "s := {\"buf\":[1,2]}\nset(s)\nprint(s[\"buf\"][1])\n");
    CHECK(dynamic_store.reason.empty());
    CHECK(dynamic_store.result.reason == StopReason::None);
    CHECK(dynamic_store.output == "9\n");
    // A computed receiver and key evaluate once, receiver then value then key.
    // Owner decision (2026-12-13): this is a deliberate forward extension;
    // legacy refuses `make()[...] = ...` as assignment to an undefined binding.
    const auto computed_store = rt_vm_tool::run(
        "fn(make()) { print(\"R\"); return [0] }\n"
        "fn(key()) { print(\"K\"); return 0 }\n"
        "fn(val()) { print(\"V\"); return 7 }\n"
        "make()[key()] = val()\nprint(\"done\")\n");
    CHECK(computed_store.reason.empty());
    CHECK(computed_store.result.reason == StopReason::None);
    CHECK(computed_store.output == "R\nV\nK\ndone\n");
    // A nested computed path mutates the reached aggregate, not a copy.
    const auto nested_store = rt_vm_tool::run(
        "fn(make()) { return [[0]] }\na := make()\na[0][0] = 5\nprint(a[0][0])\n");
    CHECK(nested_store.reason.empty());
    CHECK(nested_store.result.reason == StopReason::None);
    CHECK(nested_store.output == "5\n");
    // Invalid reached key: a runtime failure, never a silent success.
    const auto invalid_store = rt_vm_tool::run(
        "fn(set(v)) { v[\"x\"] = 1 }\n"
        "if (1 > 0) { set([1]) } else { set({\"x\":0}) }\n");
    CHECK(invalid_store.reason.empty());
    CHECK(invalid_store.result.reason == StopReason::Error);
    CHECK(invalid_store.result.message.find("assignment index") != std::string::npos);
    // Owner 2026-12-13 (B5): aggregates keep identity through ordinary,
    // indexed, member and nested paths; copy/deepcopy are explicit; parameter
    // rebinding never replaces the caller's binding or storage location.
    const auto aggregate_refs = rt_vm_tool::run(
        "fn(push3(a)) { a.push(3) }\n"
        "outer := [[1, 2]]\npush3(outer[0])\nprint(outer.stringify())\n"
        "o := {\"k\": [1, 2]}\npush3(o.k)\nprint(o.k.stringify())\n"
        "n := {\"k\": [[1, 2]]}\npush3(n.k[0])\nprint(n.k[0].stringify())\n"
        "a := [1]\nb := a\npush3(b)\nprint(a.stringify())\n"
        "c := [1]\nd := copy(c)\npush3(d)\nprint(c.stringify())\n"
        "e := [1]\nf := deepcopy(e)\npush3(f)\nprint(e.stringify())\n"
        "fn(rebind(x)) { x = [9] }\nz := [1]\nrebind(z)\nprint(z.stringify())\n"
        "struct(S) { fn(mut(p)) { p.push(9) } }\ns := S()\nsa := [1]\ns.mut(sa)\nprint(sa.stringify())\n");
    CHECK(aggregate_refs.reason.empty());
    CHECK(aggregate_refs.result.reason == StopReason::None);
    CHECK(aggregate_refs.output == "[[1,2,3]]\n[1,2,3]\n[1,2,3]\n[1,3]\n[1]\n[1]\n[1]\n[1,9]\n");
    // A zero-argument `.join()` on an open union in a coroutine unit is still
    // dynamic task join; an ordinary array join with a separator keeps the
    // array builtin even with an async declaration present.
    const auto array_join = rt_vm_tool::run(
        "@fn[async](af(n)) { return n }\n"
        "fn(mk(c)) { if (c) { return [1, 2] } return {\"a\": 1} }\n"
        "a := mk(1)\nprint(a.join(\",\"))\n");
    CHECK(array_join.reason.empty());
    CHECK(array_join.result.reason == StopReason::None);
    CHECK(array_join.output == "1,2\n");
}

void check_r8_dispatch() {
    // R8: a later schema version's presentation method wins through a function
    // parameter; the first textual declaration must not be used.
    const std::string source =
        "struct(P){v:=1;fn(stringify()){return \"one\"}}\n"
        "p1:=P()\n"
        "struct(P){v:=2;fn(stringify()){return \"two\"}}\n"
        "p2:=P()\n"
        "fn(f(p)){return p.stringify()}\n"
        "print(f(p1))\nprint(f(p2))\n";
    const auto r = rt_vm_tool::run(source);
    CHECK(r.reason.empty());
    CHECK(r.result.reason == StopReason::None);
    CHECK(r.output == "one\ntwo\n");
    // Privacy still follows the instance descriptor on a dynamic field read.
    const auto private_field = rt_vm_tool::run(
        "struct(P){private n:=1}\np:=P()\nstruct(P){private n:=2}\n"
        "fn(reader(x)){return x.n}\nprint(reader(p))\n");
    CHECK(private_field.reason.empty());
    CHECK(private_field.result.reason == StopReason::Error);
    CHECK(private_field.result.message.find("private struct field: n") != std::string::npos);
}

int main() {
    check_outputs();
    check_fallbacks();
    check_errors();
    check_literals();
    check_rendering();
    check_frame_budget();
    check_no_native_recursion();
    check_streaming();
    check_memory_budget();
    check_legacy_names();
    check_r8_dispatch();
    check_benchmark_compat();
    check_nested_path_argument();
    check_code_shape();
    check_round3_fallbacks();
    check_deep_inputs();
    check_depth_boundaries();
    check_integer_bounds();
    check_kind_inference();
    return rt_test::finish("rt vm unit");
}
