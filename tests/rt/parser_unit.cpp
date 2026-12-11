// CP10 unit tests for the Runtime 2.0 script lexer and parser (src/rt).
// Expected diagnostics are the legacy translator's (src/ParserScript.cpp);
// tests/runtime2/rt_parser_corpus.py checks them against legacy at scale.
#include "rt_parser_tool.h"
#include "rt/lexer.h"

#include <iostream>

using namespace nift::rt;

namespace {

int failures = 0;

void expect(bool ok, const std::string& what) {
    if (ok) return;
    ++failures;
    std::cerr << "FAIL " << what << '\n';
}

std::string dump_of(const std::string& source) {
    Ast ast(source);
    const auto result = parse_script(ast);
    return result.ok ? dump(ast, result.root) : "error " + rt_tool::rt_verdict(source).str();
}

void verdict(const std::string& source, const std::string& expected) {
    const auto got = rt_tool::rt_verdict(source).str();
    expect(got == expected, "verdict of [" + source + "]: got '" + got + "', want '" + expected + "'");
}

void contains(const std::string& source, const std::string& fragment) {
    const auto text = dump_of(source);
    expect(text.find(fragment) != std::string::npos, "dump of [" + source + "] lacks '" + fragment + "':\n" + text);
}

void lexer_tests() {
    const std::string text = "a := 1.5e-2 ?? b?.c ?[0] ... => \"s\\\"q\" 'x' 0x1";
    Lexer lex(text, 0, static_cast<std::uint32_t>(text.size()));
    const Tok want[] = {Tok::Ident, Tok::Declare, Tok::Number, Tok::Coalesce, Tok::Ident, Tok::QuestionDot,
                        Tok::Ident, Tok::QuestionBracket, Tok::Number, Tok::RBracket, Tok::Ellipsis, Tok::Arrow,
                        Tok::String, Tok::String, Tok::Bad, Tok::End};
    for (Tok kind : want) {
        const Token token = lex.next();
        expect(token.kind == kind, std::string("token ") + token_name(token.kind) + " != " + token_name(kind));
    }
    Lexer open("\"abc", 0, 4);
    expect(open.next().kind == Tok::Bad, "unterminated string is Bad");
}

void statement_errors() {
    verdict("fn bad", "1:1: fn requires '(name(args))'");
    contains("fn f() { return 1 }", "FnDecl");
    contains("fn(f()) { return 1 }", "FnDecl");
    contains("fn vsum(a, ...xs) { return a }", "Param flags=8");
    const auto same_verdict = [](const std::string& a, const std::string& b) {
        return rt_tool::rt_verdict(a).str() == rt_tool::rt_verdict(b).str();
    };
    expect(same_verdict("fn if(a) { return a }", "fn(if(a)) { return a }"),
           "reserved name differs between function spellings");
    expect(same_verdict("fn 1bad(a) { return a }", "fn(1bad(a)) { return a }"),
           "malformed name differs between function spellings");
    verdict("fn(f()) x", "1:1: fn requires a block");
    verdict("x := 1\nwhile(true) {", "2:1: function while requires a block");
    verdict("while x {}", "1:1: function while requires '(...)'");
    verdict("if x {}", "1:1: function if requires '(...)'");
    verdict("if (x {}", "1:1: function if has no matching ')'");
    verdict("if (x) y", "1:1: function if requires a block");
    verdict("if (x) {} else if x {}", "1:10: function else if malformed");
    verdict("if (x) {} else if (x) y", "1:10: function else if requires block");
    verdict("if (x) {}\nelse y", "1:10: function else requires block");
    verdict("for x {}", "1:1: function for requires '(...)'");
    verdict("for (x : y) z", "1:1: function for requires a block");
    verdict("try {", "1:1: try requires a balanced block");
    verdict("try {} x", "1:1: try requires catch(identifier)");
    verdict("try {} catch e {}", "1:1: catch requires '(identifier)'");
    verdict("try {} catch (1) {}", "1:1: catch requires one valid identifier");
    verdict("try {} catch (e) x", "1:1: catch(identifier) requires a block");
    verdict("enum {}", "1:1: enum requires 'Name { members }'");
    verdict("struct S {}", "1:1: struct requires '(name)'");
    verdict("struct(S) x", "1:1: struct requires a block");
    verdict("export x", "1:1: export requires '(binding)'");
    verdict("x := 1 /* open", "ok");
    verdict("/* open", "1:1: open comment '/*' has no close '*/'");
    verdict("@/* open", "1:1: open comment '@/*' has no close '*/'");
    verdict("throw ;", "1:1: throw requires an Error expression");
    verdict("fn(f()) {\n  if (x) {\n    while y {}\n  }\n}", "3:5: function while requires '(...)'");
    verdict("x := [1,\n 2]\n  if (a) { } else\n", "3:13: function else requires block");
    // find_balanced skips <!-- --> and @/* */ (review mutation: removing them)
    verdict("while (x) { <!-- } -->", "1:1: function while requires a block");
    verdict("while (x) { @/* } */", "1:1: function while requires a block");
}

void accepted_forms() {
    contains("x := 1 + 2 * 3", "Binary + @5..14");
    contains("x := 1 + 2 * 3", "Binary * @9..14");
    contains("const x := 1", "Declare flags=1");
    contains("immut x := 1", "Declare flags=2");
    contains("x += 2", "CompoundAssign +=");
    contains("x++", "IncDec ++post");
    contains("++x", "IncDec ++pre");
    contains("a[0][1] = 9", "Assign");
    contains("o.f.g = 1", "Assign");
    contains("y := a ?? b ?? c", "Coalesce @5..16\n      Ident @5..6 `a`\n      Coalesce @10..16");
    contains("y := 1 == 1 == true", "Binary == @5..19\n      Number @5..6 `1`\n      Binary == @10..19");
    contains("y := a - b - c", "Binary - @5..14\n      Binary - @5..10");
    contains("y := -a.b", "Unary neg @5..9\n      Member @6..9");
    contains("print(c ? 1 : 2)", "Ternary");
    contains("return c ? 1 : 2", "Ternary");
    contains("f := (a, ...r) => a", "Param flags=8 @12..13 `r`");
    contains("f := a => a + 1", "Lambda @5..15");
    contains("f := async () => 1", "Lambda flags=4");
    contains("f := (a) => {\n return a\n}", "Lambda flags=16");
    contains("fn[async](g()) { return 1 }", "FnDecl flags=4");
    contains("print(...xs)", "Spread");
    contains("x := await f()", "Await");
    contains("await f()", "Await");
    contains("s := \"a $[x + 1] b\"", "StringPart @6..8 `a `");
    contains("for((k, v) : o) { break }", "ForBinding flags=256");
    contains("for(i : range(3)) { continue }", "Continue");
    contains("struct(P) {\n  x := 1\n  private y := 2\n  fn(m(a)) { return a }\n}", "StructField flags=32");
    contains("enum Color { Red, Green }", "EnumDecl");
    contains("import(\"m.f\")", "Import");
    contains("export(x)", "Export");
    contains("git status", "Command @0..10");
    contains("./tool --x", "Command");
    contains("@print(1)", "TemplateStmt");
    contains("x := 1 // trailing", "Opaque [legacy-runtime-error]");
    contains("x := true ? 1 : 2", "Opaque [irregular-legacy-parse]");
    contains("o := {a: 1}", "Opaque [legacy-runtime-error]");
    contains("x := 0x10", "Opaque [legacy-runtime-error]");
    contains("for(i := 0; i < 3; i++) { }", "Opaque [legacy-runtime-error]");
    contains("f := (a) => { while x {} }", "Opaque [deferred-translation]");
    contains("fn(f(a, a)) { }", "Opaque [legacy-runtime-error]");
    contains("throw := 1", "Declare");
    contains("break x", "Command @0..7");
    contains("#! comment", "Comment");
    contains("x := atomic<int>(10)", "Ident @5..16 `atomic<int>`");
    contains("print(x++)", "IncDec ++post @6..9");
    contains("f := () => n--", "IncDec --post");
    contains("y := x++ + 1", "Opaque [irregular-legacy-parse]");
    contains("x &= 6", "CompoundAssign &=");
    contains("x ^= 3", "CompoundAssign ^=");
    contains("[a, b] := pair", "Pattern @0..6");
    contains("{a, b} = o", "Pattern flags=2048");
    contains("[a, a] := pair", "Opaque [legacy-runtime-error]");
    contains("print(\"abc\".length())", "Member @6..18");
    contains("@fn[async](g(n)) {\n  return n\n}", "FnDecl flags=4100");
    contains("@fn(h()) { while x {} }", "Opaque [deferred-translation]");
    contains("@struct(P) { x := 1 }", "StructDecl");
    contains("@import(\"m.f\")", "Import");
    contains("$[x := 1]", "Declare @2..8");
    contains("@fn(h()) { } trailing", "TemplateStmt");
    contains("f := (x) => { <i>$[x]</i> }", "Opaque [template-text]");
    contains("x := " + std::string(500, '(') + "1" + std::string(500, ')'), "Number @505..506 `1`");
}

// Adversarial review of CP10 (cp10-parser.md, Reviews): every construct legacy
// rejects or reads differently at run time is Opaque.
void review_findings() {
    const std::string lre = "Opaque [legacy-runtime-error]", irr = "Opaque [irregular-legacy-parse]";
    // D1/D2 await
    contains("print(await f() + 1)", irr);
    contains("x := await f() * 2", irr);
    // B28 (combined-b3-b5.md section 80): since a5179308 (CP23) the removed call form `await(...)`
    // parses as a call of the name `await`; the compiler refuses it with legacy's run-time message
    // (compiler_thread.cpp), so it is still never run on the VM.
    contains("print(await(f()))", "Ident @6..11 `await`");
    contains("x := await\tf()", lre);
    contains("await := 1", "Opaque");
    contains("print(1 + await f())", "Await");
    contains("print(!await f())", "Await");
    contains("x := await f()", "Await @5..14");
    // D3 multi-line #! statement
    contains("#! note (\n$[print(1)]\n)", "Opaque [template-text]");
    contains("#! note", "Comment");
    // D4 escapes and $ in one string; naive `]` matching in $[...]
    contains("print(\"\\\\$[1+1]\")", irr);
    contains("print(\"\\n$[1]\")", irr);
    contains("print(\"a\\$b\")", irr);
    contains("print('$[\"]\"]')", lre);
    contains("print(\"\\q\")", "String @6..10");
    contains(R"(print("SELECT $1, $10, \"id $1\""))", "String @6..");
    contains(R"(print("\$1"))", irr);
    contains(R"(print("$\[1]"))", irr);
    // D5 postfix and call shapes
    for (const char* text : {"print(x [0])", "print(o . a)", "print(o.a .b)", "print(o?. a)", "print(o.a\n.b)",
                             "print(\"abc\"[1])", "print('r'.k)", "print(1e2[0])", "print(true.k)",
                             "print(true.length())", "print(((x) => x)(1))", "print((f)(1))", "print(mk()(1))",
                             "print(g[0](false))", "print(xs[0].f(5))", "print(o.a[0](3))", "print(f (1))",
                             "print(xs[xs[0]])", "print(f( ))", "print(s.split(1).stringify(1))",
                             "print(\"a\".stringify( ))",
                             "print(1 + x => x)", "print((x) => {x} + 1)"})
        contains(text, "Opaque");
    contains("print(o.f(3))", "Call @6..12");
    contains("print(o?.m.g(3))", "Call");
    contains("print(xs[0].to_string())", "Call");
    contains("print((1 + 2).to_string())", "Call @6..25");
    contains("print(g(o).a)", "Member");
    contains("print({\"a\": 1}.a)", "Member @6..16");
    contains("print([1][0])", "Index @6..12");
    contains("print((xs)[0])", "Index @6..13");
    contains("print(s.split(\"-\").stringify())", "Member @6..28");
    contains("print(\"a\".prettify())", "Call");
    // D6 trailing commas
    for (const char* text : {"print([1, 2,])", "print({\"a\": 1,})", "print(f(1,))", "[a,] := xs",
                             "f := (a,) => a"})
        contains(text, lre);
    // D7 declaration checks
    for (const char* text : {"enum E { A, A }", "enum E { }", "struct (P) { fn(P(...a)) { } }",
                             "struct (P) {\nfn(P()) { }\nfn(P(a)) { }\n}", "fn(f( )) { }", "f := ( ) => 1",
                             "o := {\"a\": 1, \"a\": 2}"})
        contains(text, "Opaque");
    contains("enum E { A, }", "EnumDecl");
    // D8 nesting: bounded at legacy's generative limit (96 levels including
    // the statement unit); 70 nested arrays and postfix calls are inside it.
    contains("x := " + std::string(40, '[') + "1" + std::string(40, ']'), "Array");
    contains("x := " + std::string(70, '[') + "1" + std::string(70, ']'), "Array @5..146");
    contains("x := s" + [] { std::string t; for (int i = 0; i < 70; ++i) t += ".to_string()"; return t; }(),
             "Call @5..846");
    // D9 spans cover closing parentheses
    contains("x := 2 * (1 + 3)", "Binary * @5..16");
    contains("y := -(1)", "Unary neg @5..9");
    // D10 @import vs import
    contains("@import(\"m.f\")", "Import flags=8192");
    contains("import(\"m.f\")", "Import @0..13");
    // R2 escapes and interpolation in object keys and verbatim values
    contains("o := {\"a\\tb\": 1}", lre);
    contains("o := {\"a\": \"$[x]\"}", lre);
    contains("o := [\"$[x]\"]", lre);
    // `!` binds looser than arithmetic in legacy
    contains("print(!1 + 1)", irr);
    contains("print(!a == b)", "Binary ==");
    // equality chains in conditions
    contains("while (a != b == c) { }", irr);
    contains("while (a != (b == c)) { }", "While");
    // lambdas in if conditions
    contains("if ((p) => 1) { }", irr);
    // CP11 review round 2, M4: a vertical tab or form feed inside a statement
    // is not whitespace to legacy's textual evaluator (malformed expression);
    // between statements it is skipped like any other isspace byte.
    for (const char* text : {"print(1)\f", "x := 2.5\v\nprint(x)", "print(1 +\f2)", "x\v := 1",
                             "if (x\f== 1) { }", "while (i < 3) { i += 1\v }", "return 5\f"})
        contains(text, lre);
    contains("x := 1\n\fprint(x)", "Call");
    contains("\v\nprint(1)", "Call");
    // Other bytes legacy treats differently from the lexer stay as before:
    // CR is whitespace; NEL, NBSP, U+2028/9, BOM, NUL, DEL and other C0
    // controls are `Other` bytes (Opaque) inside a statement.
    contains("x := 1\r\nprint(x)\r\n", "Call");
    for (const char* text : {"x := 1\xc2\x85", "x := 1\xc2\xa0", "x := 1\xe2\x80\xa8", "x := 1\xe2\x80\xa9",
                             "x :=\xef\xbb\xbf 1", "x := 1\x7f", "x := 1\x1c", "x := 1\x1f", "x := 1\x01"})
        contains(text, "Opaque");
    contains(std::string("x := 1") + '\0', "Opaque");
}

void depth_boundaries() {
    auto admits = [](const std::string& source) {
        return dump_of(source).find("Opaque [nesting-limit]") == std::string::npos;
    };
    auto nested_limit = [&](const std::string& source, bool want, const std::string& what) {
        const bool got = !admits(source);
        expect(got == want, what + (want ? " must be Opaque [nesting-limit]" : " must be admitted"));
    };
    auto flat = [](int terms) {
        std::string text = "x := 1";
        for (int i = 1; i < terms; ++i) text += " + 1";
        return text;
    };
    // Flat left-nested chains do not consume parser depth (the unit tree
    // bound at compile time refuses beyond 256 nodes; see vm_unit).
    for (int n : {47, 48, 49, 255, 256, 257})
        expect(admits(flat(n)), "flat " + std::to_string(n) + " must be admitted by the parser");
    // Arrays consume one parse level each; a call argument's level is not
    // charged twice, so nested calls match legacy (95 fit, 96 do not).
    auto arrays = [](int n) { return "x := " + std::string(n, '[') + "1" + std::string(n, ']'); };
    for (int n : {94, 95}) nested_limit(arrays(n), false, "arrays " + std::to_string(n));
    for (int n : {96, 97}) nested_limit(arrays(n), true, "arrays " + std::to_string(n));
    auto calls = [](int n) {
        std::string text = "fn(id(x)) { return x }\nprint(";
        for (int i = 0; i < n; ++i) text += "id(";
        text += "1";
        for (int i = 0; i < n; ++i) text += ")";
        return text + ")\n";
    };
    for (int n : {94, 95}) nested_limit(calls(n), false, "calls " + std::to_string(n));
    for (int n : {96, 97}) nested_limit(calls(n), true, "calls " + std::to_string(n));
    auto method = [](int n) {
        return "s := \"a\"\nprint(s" + [] (int k) {
            std::string links; for (int i = 0; i < k; ++i) links += ".to_string()"; return links;
        }(n) + ")\n";
    };
    for (int n : {94, 95}) nested_limit(method(n), false, "method " + std::to_string(n));
    for (int n : {96, 97}) nested_limit(method(n), true, "method " + std::to_string(n));
    // Mixed depth 97 (a call argument + 94 arrays + a signed literal) matches
    // legacy; 98 is the first opaque level.
    auto mixed = [](int depth) {
        const int arrays_n = depth - 3;
        return "x := id(" + std::string(arrays_n, '[') + "-1" + std::string(arrays_n, ']') + ")";
    };
    nested_limit(mixed(96), false, "mixed depth 96");
    nested_limit(mixed(97), false, "mixed depth 97");
    nested_limit(mixed(98), true, "mixed depth 98");
    // Only a whole top-level output call gets the legacy baseline; the same
    // call under an assignment, array or argument is charged normally.
    auto id_calls = [](int n) {
        std::string text;
        for (int i = 0; i < n; ++i) text += "id(";
        text += "1";
        for (int i = 0; i < n; ++i) text += ")";
        return text;
    };
    contains("fn(id(x)) { return x }\nx := print(" + id_calls(95) + ")", "Opaque [nesting-limit]");
    contains("fn(id(x)) { return x }\nx := [print(" + id_calls(94) + ")]", "Opaque [nesting-limit]");
    contains("fn(id(x)) { return x }\nfn(f(x)) { return x }\nf(print(" + id_calls(95) + "))",
             "Opaque [nesting-limit]");
    contains("fn(id(x)) { return x }\nprint(" + id_calls(95) + ") + 1", "Opaque [nesting-limit]");
    expect(admits(calls(95)), "top-level output call at the limit must be admitted");
    // Pure grouping is stripped without consuming a level per pair.
    for (int n : {500, 5000, 8000}) {
        const std::string source = "x := " + std::string(n, '(') + "1" + std::string(n, ')');
        expect(admits(source), "grouping " + std::to_string(n) + " must be admitted");
        expect(dump_of(source).find("Number @") != std::string::npos,
               "grouping " + std::to_string(n) + " keeps the inner number");
    }
}

void grouped_targets() {
    auto source = [](int n, const std::string& target, const std::string& op) {
        return "x := 1\na := [0]\no := {\"k\": 1}\n" + std::string(n, '(') + target +
               std::string(n, ')') + op + "\n";
    };
    const char* targets[] = {"x", "a[0]", "o.k"};
    const char* ops[] = {" = 5", "++", " += 2"};
    for (int n : {1, 65, 100})
        for (const char* target : targets)
            for (const char* op : ops)
                contains(source(n, target, op), "Opaque [legacy-runtime-error]");
    // Grouped receivers in expression position stay regular (R7).
    contains("print((xs)[0])", "Index @6..13");
    contains("print((o).k)", "Member");
}

void locations() {
    const auto loc = locate("ab\ncd\n", 4);
    expect(loc.line == 2 && loc.column == 2, "locate line/column");
    expect(locate("", 0).line == 1, "locate empty");
}

} // namespace

int main() {
    lexer_tests();
    statement_errors();
    accepted_forms();
    review_findings();
    depth_boundaries();
    grouped_targets();
    locations();
    if (failures) {
        std::cerr << failures << " rt parser unit failure(s)\n";
        return 1;
    }
    std::cout << "PASS rt parser unit\n";
    return 0;
}
