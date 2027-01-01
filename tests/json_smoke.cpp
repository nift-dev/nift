#include "Json.h"

#include <cassert>
#include <iostream>
#include <string>

static void expect_invalid(const std::string& source) {
    json::Document document;
    std::string error;
    assert(!json::Document::parse(source, document, error));
    assert(!error.empty());
}

int main() {
    json::Document document;
    std::string error;

    const std::string source =
        R"({"title":"A \"quoted\" title","emoji":"\uD83D\uDE00","items":[1,true,null,{"text":"line\nnext"}]})";

    assert(json::Document::parse(source, document, error));
    assert(document.is_object());
    assert(document["title"].string == "A \"quoted\" title");
    assert(document["emoji"].string == "😀");
    assert(document["items"][3]["text"].string == "line\nnext");

    document["extra"] = "value";
    const std::string serialized = document.dump();
    json::Document reparsed;
    assert(json::Document::parse(serialized, reparsed, error));
    assert(reparsed["extra"].string == "value");

    // Structural errors and ambiguous objects.
    {
        json::Document duplicate;
        json::ParseOptions strict;
        strict.duplicate_keys = json::DuplicateKeyPolicy::Reject;
        assert(!json::Document::parse(R"({"a":1,"a":2})", duplicate, error, strict));
    }
    expect_invalid(R"([1,])");
    expect_invalid(R"({"a":1,})");
    expect_invalid(R"({"a" 1})");
    expect_invalid(R"({a:1})");

    // Number grammar and finite-range handling.
    expect_invalid("01");
    expect_invalid("-01");
    expect_invalid("1.");
    expect_invalid("1e");
    expect_invalid("1e+");
    expect_invalid("1e309");
    assert(json::Document::parse("-0.25e+2", document, error));
    assert(document.is_number() && document.num == -25.0);

    // String escapes / Unicode surrogate handling.
    expect_invalid(R"("\x")");
    expect_invalid(R"("\uDE00")");
    expect_invalid(R"("\uD83D")");
    expect_invalid(R"("\uD83D\u0041")");
    expect_invalid(std::string("\"line\nraw\""));
    assert(json::Document::parse(R"("\/\b\f\n\r\t")", document, error));

    // Malformed UTF-8 sequences (raw bytes inside strings) are rejected.
    expect_invalid(std::string("\"\xC0\xAF\""));
    expect_invalid(std::string("\"\xC1\xBF\""));
    expect_invalid(std::string("\"\x80\""));
    expect_invalid(std::string("\"\xED\xA0\x80\""));
    expect_invalid(std::string("\"\xF4\x90\x80\x80\""));
    expect_invalid(std::string("\"\xE2\x82\""));
    expect_invalid(std::string("\"\xE2\x28\xA1\""));
    // Valid UTF-8 at every length and around escapes/control bytes.
    assert(json::Document::parse(std::string("\"\xC2\xA2 \xE2\x82\xAC \xF0\x9F\x98\x80\""), document, error));
    assert(document.string == "\xC2\xA2 \xE2\x82\xAC \xF0\x9F\x98\x80");
    assert(json::Document::parse("\"pre\\n\xC3\xA9\\tpost\"", document, error));
    assert(document.string == "pre\n\xC3\xA9\tpost");
    // Control characters, lone low surrogate, truncated escape/string.
    expect_invalid(std::string("\"a\x00b\""));
    expect_invalid(std::string("\"a\x1f" "b\""));
    expect_invalid(std::string("\"\\uDC00\""));
    expect_invalid(std::string("\"\\uD800\\uD800\""));
    expect_invalid(std::string("\"\\uD800\\u0041\""));
    expect_invalid(std::string("\"unterminated"));
    expect_invalid(std::string("\"escape\\"));
    expect_invalid(std::string("\"\\u12"));
    // Embedded NUL escape is valid and preserved.
    assert(json::Document::parse(std::string("\"a\\u0000b\""), document, error));
    assert(document.string.size() == 3 && document.string[1] == '\0');
    // Large escaped/unescaped strings survive intact (bulk-copy path and slow path).
    {
        std::string huge_plain(250000, 'a');
        for (int i = 0; i < 4000; ++i) huge_plain += "\xC3\xA9";
        std::string source = "\"" + huge_plain + "\"";
        assert(json::Document::parse(source, document, error));
        assert(document.string == huge_plain);
        std::string huge_escaped;
        huge_escaped.reserve(200000);
        for (int i = 0; i < 20000; ++i) huge_escaped += "ab\\n\\u20AC\\t\"";
        // Escape the embedded quotes for JSON source.
        std::string escaped_source = "\"";
        for (char c : huge_escaped) {
            if (c == '"') escaped_source += "\\\"";
            else escaped_source += c;
        }
        escaped_source += "\"";
        assert(json::Document::parse(escaped_source, document, error));
        std::string expected;
        for (int i = 0; i < 20000; ++i) expected += "ab\n\xE2\x82\xAC\t\"";
        assert(document.string == expected);
    }
    // Truncated structures at every prefix of a valid document fail safely.
    {
        const std::string valid = R"({"k":[1,true,null,{"s":"x\u20ac"}]})";
        for (std::size_t cut = 0; cut + 1 < valid.size(); ++cut)
            expect_invalid(valid.substr(0, cut));
        assert(json::Document::parse(valid, document, error));
    }
    // Large duplicate-key rejection.
    {
        json::Document duplicate;
        json::ParseOptions strict;
        strict.duplicate_keys = json::DuplicateKeyPolicy::Reject;
        std::string big = "{";
        for (int i = 0; i < 5000; ++i) {
            if (i) big += ",";
            big += "\"k" + std::to_string(i) + "\":" + std::to_string(i);
        }
        assert(json::Document::parse(big + "}", duplicate, error, strict));
        assert(!json::Document::parse(big + ",\"k2500\":9}", duplicate, error, strict));
    }

    // Duplicate-key rejection past the small-object linear threshold must
    // grow the hash table before it is full and never spin on insertion.
    {
        json::Document object;
        json::ParseOptions strict;
        strict.duplicate_keys = json::DuplicateKeyPolicy::Reject;
        std::string body = "{";
        for (int i = 0; i < 70; ++i) {
            if (i) body += ",";
            body += "\"k" + std::to_string(i) + "\":" + std::to_string(i);
        }
        assert(json::Document::parse(body + "}", object, error, strict));
        assert(!json::Document::parse(body + ",\"k35\":9}", object, error, strict));
    }

    // Streaming named-array reader should reject duplicate root keys too.
    bool callback_called = false;
    assert(!json::Document::for_each_array_item(
        R"({"tracked":[],"tracked":[]})", "tracked",
        [&](json::Document&&) { callback_called = true; return true; }, error,
        [] { json::ParseOptions o; o.duplicate_keys = json::DuplicateKeyPolicy::Reject; return o; }()));
    assert(!callback_called);

    std::cout << "JSON smoke test passed\n";
}
