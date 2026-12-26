#include "rt/template_lexer.h"
#include "rt/template_lexer_scanner.h"

// rt-lint: cold-file template scanning, once per source content identity
#include "rt/template_expression.h"
#include "ParserHelpers.h"
#include "SourceView.h"
#include <cctype>
#include <set>
#include <string>
#include <vector>
namespace nift::rt::template_detail {
bool starts(std::string_view source, std::size_t at, std::string_view word) {
    return at <= source.size() && source.substr(at, word.size()) == word;
}

std::size_t value_end(std::string_view source, std::size_t at) {
    std::size_t brackets = 0;
    char quote = 0;
    for (std::size_t k = at; k < source.size(); ++k) {
        const char c = source[k];
        if (quote) {
            if (c == '\\' && k + 1 < source.size()) ++k;
            else if (c == quote) quote = 0;
        } else if (c == '\'' || c == '"') quote = c;
        else if (c == '[') ++brackets;
        else if (c == ']' && brackets == 0) return k;
        else if (c == ']') --brackets;
    }
    return source.size();
}

bool control_word(std::string_view source, std::size_t at) {
    for (auto word : {std::string_view("break"), std::string_view("continue")}) {
        if (!starts(source, at, word)) continue;
        const auto end = at + word.size();
        if (end == source.size() || source[end] == ';' || source[end] == '\n' || source[end] == '\r')
            return true;
    }
    return false;
}

bool unsupported_directive_at(std::string_view source, std::size_t at) {
    if (at >= source.size() || source[at] != '@') return false;
    std::size_t p = at + 1;
    while (p < source.size() && std::isalpha(static_cast<unsigned char>(source[p]))) ++p;
    if (p == at + 1) return false;
    const auto name = source.substr(at + 1, p - at - 1);
    static constexpr std::string_view names[] = {
        "content", "input", "path", "pathto", "pathtofile", "pathtopage", "markup", "json", "dep",
        "getenv", "ent", "substr", "join", "filter", "map", "sort", "slice", "find", "some", "every",
        "distinct", "reverse", "sum", "prod", "min", "max", "reduce", "return", "fn", "fragment",
        "struct", "enum", "import", "if", "for", "while", "paginate", "item", "script"
    };
    bool known = false;
    for (const auto candidate : names) if (name == candidate) { known = true; break; }
    if (!known) return false;
    std::size_t q = p;
    if (q < source.size() && source[q] == '[') {
        const auto close = source.find(']', q + 1);
        if (close != std::string_view::npos) q = close + 1;
    }
    if (q < source.size() && source[q] == '(') return true;
    if ((name == "paginate" || name == "content") &&
        (p >= source.size() || !std::isalnum(static_cast<unsigned char>(source[p])))) return true;
    if (name == "script" &&
        (p >= source.size() || std::isspace(static_cast<unsigned char>(source[p])) || source[p] == '{')) return true;
    return false;
}

std::size_t balanced_end(std::string_view source, std::size_t open, char opening, char closing) {
    if (open >= source.size() || source[open] != opening) return std::string_view::npos;
    int depth = 0;
    char quote = 0;
    for (std::size_t k = open; k < source.size(); ++k) {
        const char c = source[k];
        if (quote) {
            if (c == '\\' && k + 1 < source.size()) ++k;
            else if (c == quote) quote = 0;
            continue;
        }
        if (c == '\'' || c == '"') { quote = c; continue; }
        if (c == opening) ++depth;
        else if (c == closing && --depth == 0) return k;
    }
    return std::string_view::npos;
}

std::string trim_string(std::string_view value) {
    std::size_t begin = 0, end = value.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
    return std::string(value.substr(begin, end - begin));
}

bool identifier_text(std::string_view value) {
    if (value.empty()) return false;
    const auto start = [](unsigned char c) { return std::isalpha(c) || c == '_'; };
    const auto rest = [](unsigned char c) { return std::isalnum(c) || c == '_'; };
    if (!start(static_cast<unsigned char>(value[0]))) return false;
    for (char c : value) if (!rest(static_cast<unsigned char>(c))) return false;
    return true;
}

bool metadata_slot_key(std::string_view key) {
    return key == "title" || key == "name" || key == "content-path" ||
           key == "output-path" || key == "template-path" ||
           key == "page.title" || key == "page.name" || key == "page.path" ||
           key == "page.output_path";
}

// Find a top-level operator occurrence (outside quotes and bracket nesting).
std::size_t top_level_find(std::string_view text, std::string_view token) {
    int parens = 0, brackets = 0, braces = 0;
    char quote = 0;
    for (std::size_t k = 0; k + token.size() <= text.size(); ++k) {
        const char c = text[k];
        if (quote) {
            if (c == '\\' && k + 1 < text.size()) ++k;
            else if (c == quote) quote = 0;
            continue;
        }
        if (c == '\'' || c == '"') { quote = c; continue; }
        if (c == '(') { ++parens; continue; }
        if (c == ')') { if (parens) --parens; continue; }
        if (c == '[') { ++brackets; continue; }
        if (c == ']') { if (brackets) --brackets; continue; }
        if (c == '{') { ++braces; continue; }
        if (c == '}') { if (braces) --braces; continue; }
        if (!parens && !brackets && !braces && text.substr(k, token.size()) == token) return k;
    }
    return std::string_view::npos;
}

    std::size_t Scanner::origin_of(std::size_t local) const {
        if (!origins) return local;
        if (origins->empty()) return 0;
        if (local >= origins->size()) return origins->back();
        return (*origins)[local];
    }

    void Scanner::append_text(std::size_t at, std::string_view bytes) {
        if (bytes.empty()) return;
        if (text.empty()) text_origin = at;
        text.append(bytes.data(), bytes.size());
    }

    void Scanner::flush_text() {
        if (text.empty()) return;
        out->literal(text, origin_of(text_origin));
        text.clear();
    }

    void Scanner::refuse(std::string why, std::size_t at) {
        if (out->reason.empty()) out->refuse(std::move(why), origin_of(at));
    }

    bool Scanner::html(std::size_t& at) {
        if (starts(source, at, "<!--")) ++comment;
        if (starts(source, at, "-->") && comment > 0) {
            --comment;
            append_text(at, "-->");
            at += 3;
            return true;
        }
        if (source[at] != '<' || comment) return false;
        const bool closes = starts(source, at, "</pre>");
        const auto after = at + 4;
        const bool opens = starts(source, at, "<pre") && after < source.size() &&
            (source[after] == '>' || source[after] == ' ' || source[after] == '\t' ||
             source[after] == '\r' || source[after] == '\n');
        if (closes && --pre < 0) { refuse("template-pre-close", at); return true; }
        const bool code = starts(source, at, "<code") || starts(source, at, "</code");
        append_text(at, pre > 0 && !code ? "&lt;" : "<");
        if (opens) { if (pre == 0) open_pre = at; ++pre; }
        ++at;
        return true;
    }

    void Scanner::run(std::set<std::string> variables) {
        for (std::size_t at = 0; at < source.size() && out->reason.empty();) {
            const unsigned char c = static_cast<unsigned char>(source[at]);
            if (c < 0x20 && c != '\n' && c != '\r' && c != '\t') {
                refuse("template-control-byte", at);
                break;
            }
            if (c == '\\' && at + 1 < source.size() &&
                (source[at + 1] == '@' || source[at + 1] == '$' || source[at + 1] == '#')) {
                append_text(at, source.substr(at + 1, 1));
                at += 2;
                continue;
            }
            if (special(at, variables)) continue;
            if (website && (insertion(at, variables) || !out->reason.empty())) continue;
            if (website && (control(at, variables) || !out->reason.empty())) continue;
            if (website && json_directive(at, variables)) continue;
            if (c == '@') {
                if (unsupported_directive_at(source, at)) {
                    refuse("template-directive-unadmitted", at);
                    break;
                }
                append_text(at, source.substr(at, 1));
                ++at;
                continue;
            }
            if (control_word(source, at)) {
                refuse("template-directive-unadmitted", at);
                break;
            }
            if (html(at) || !out->reason.empty()) continue;
            append_text(at, source.substr(at, 1));
            ++at;
        }
        if (out->reason.empty() && pre > 0) out->refuse("template-pre-open", origin_of(open_pre));
        if (out->reason.empty()) flush_text();
    }

Lowered lower(std::string_view source, bool website,
              const std::vector<std::string>& inherited_variables) {
    Lowered out;
    std::set<std::string> variables(inherited_variables.begin(), inherited_variables.end());
    out.template_variables = variables;
    Scanner scanner;
    scanner.source = source;
    scanner.out = &out;
    scanner.website = website;
    scanner.run(variables);
    return out;
}
} // namespace nift::rt::template_detail
