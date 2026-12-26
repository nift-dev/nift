#include "rt/template_lexer.h"
#include "rt/template_expression.h"

#include "ParserHelpers.h"
#include "SourceView.h"

#include <cctype>
#include <set>
#include <string>
#include <vector>

// rt-lint: cold-file template scanning, once per source content identity
namespace nift::rt::template_detail {
namespace {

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
    if (name == "script" && (p >= source.size() || std::isspace(static_cast<unsigned char>(source[p])) || source[p] == '{')) return true;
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

struct Scanner {
    std::string_view source;
    const std::vector<std::uint32_t>* origins = nullptr;
    Lowered* out = nullptr;
    bool website = false;
    std::string text;
    std::size_t text_origin = 0;
    std::size_t open_pre = 0;
    int pre = 0, comment = 0;

    std::size_t origin_of(std::size_t local) const {
        if (!origins) return local;
        if (origins->empty()) return 0;
        if (local >= origins->size()) return origins->back();
        return (*origins)[local];
    }

    void append_text(std::size_t at, std::string_view bytes) {
        if (bytes.empty()) return;
        if (text.empty()) text_origin = at;
        text.append(bytes.data(), bytes.size());
    }

    void flush_text() {
        if (text.empty()) return;
        out->literal(text, origin_of(text_origin));
        text.clear();
    }

    void refuse(std::string why, std::size_t at) {
        if (out->reason.empty()) out->refuse(std::move(why), origin_of(at));
    }

    bool html(std::size_t& at) {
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

    bool rewrite_metadata(std::string_view expr, std::size_t expr_start,
                          std::set<std::string>& variables, std::string& rewritten) {
        if (expr.find("page.") == std::string_view::npos &&
            expr.find("name") == std::string_view::npos &&
            expr.find("title") == std::string_view::npos) return false;
        static constexpr std::string_view keys[] = {
            "page.output_path", "page.title", "page.name", "page.path", "name", "title"
        };
        rewritten.assign(expr.data(), expr.size());
        bool changed = false;
        char quote = 0;
        std::set<std::string> bound;
        std::unordered_map<std::string, std::string> variables_for_key;
        for (std::size_t i = 0; i < expr.size();) {
            const char c = expr[i];
            if (quote) {
                if (c == '\\' && i + 1 < expr.size()) { i += 2; continue; }
                if (c == quote) quote = 0;
                ++i;
                continue;
            }
            if (c == '\'' || c == '"') { quote = c; ++i; continue; }
            bool matched = false;
            for (const auto key : keys) {
                if (expr.substr(i, key.size()) != key) continue;
                const auto ident = [](char ch) { return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_'; };
                if (i > 0 && (ident(expr[i - 1]) || expr[i - 1] == '.')) continue;
                if (i + key.size() < expr.size() && ident(expr[i + key.size()])) continue;
                if (key.find('.') == std::string_view::npos) {
                    if (variables.count(std::string(key))) continue;
                    if (i + key.size() < expr.size() && expr[i + key.size()] == '(') continue;
                }
                auto found = variables_for_key.find(std::string(key));
                std::string variable;
                if (found != variables_for_key.end()) variable = found->second;
                else {
                    if (!out->value_binding(TemplateSlotKind::Metadata, std::string(key),
                                            origin_of(expr_start + i), key.size(), variable, &variables)) return false;
                    variables_for_key.emplace(std::string(key), variable);
                    variables.insert(variable);
                }
                rewritten.replace(i, key.size(), variable);
                i += key.size();
                matched = true;
                changed = true;
                break;
            }
            if (!matched) ++i;
        }
        return changed;
    }

    bool special(std::size_t& at, std::set<std::string>& variables) {
        if (starts(source, at, "@/*")) {
            const auto end = source.find("*/", at + 3);
            if (end == std::string_view::npos) { refuse("template-comment-open", at); return true; }
            at = end + 2;
            return true;
        }
        if (starts(source, at, "@//")) {
            const auto end = source.find('\n', at);
            at = end == std::string_view::npos ? source.size() : end;
            return true;
        }
        if (!starts(source, at, "$[")) return false;
        const auto end = value_end(source, at + 2);
        if (end == source.size()) { refuse("template-value-open", at); return true; }
        const auto expression_view = source.substr(at + 2, end - at - 2);
        const std::string key = trim_string(expression_view);
        if (key == "...") {
            append_text(at, source.substr(at, end - at + 1));
            at = end + 1;
            return true;
        }
        // Template-local declaration `name := expression` (no output).
        const auto assignment = top_level_find(expression_view, ":=");
        if (assignment != std::string_view::npos) {
            const std::string name = trim_string(expression_view.substr(0, assignment));
            const auto rhs_view = expression_view.substr(assignment + 2);
            const std::size_t rhs_leading = rhs_view.find_first_not_of(" \t\r\n");
            flush_text();
            std::string expression_owned(expression_view.data(), expression_view.size());
            if (rhs_leading != std::string_view::npos) {
                std::string rewritten;
                if (!rewrite_metadata(rhs_view, at + 2 + assignment + 2 + rhs_leading, variables, rewritten)) {
                    if (!out->reason.empty()) { at = end + 1; return true; }
                } else {
                    expression_owned.replace(assignment + 2, rhs_view.size(), rewritten);
                }
            }
            const auto expr_view_owned = std::string_view(expression_owned);
            const auto rhs_view_now = expr_view_owned.substr(assignment + 2);
            const std::string rhs = trim_string(rhs_view_now);
            bool host_effects = false;
            if (!identifier_text(name) || rhs.empty() || !expression_allowed(rhs, variables, &host_effects)) {
                refuse("template-value-unadmitted", at);
                return true;
            }
            out->host_expressions = out->host_expressions || host_effects;
            const std::size_t first = expr_view_owned.find_first_not_of(" \t\r\n");
            const std::size_t last = expr_view_owned.find_last_not_of(" \t\r\n");
            if (first != std::string::npos) {
                std::string statement_text(expr_view_owned.substr(first, last - first + 1));
                // Template-local declarations live in the invocation-shared
                // template-variable slots so included partials can read them.
                const std::size_t colon = statement_text.find(":=");
                if (colon != std::string::npos) statement_text[colon] = ' ';
                out->template_variables.insert(name);
                out->declares_template_variables = true;
                out->mapped(statement_text, origin_of(at + 2 + first));
                out->append(";\n", origin_of(at + 2 + last));
            }
            variables.insert(name);
            at = end + 1;
            return true;
        }
        flush_text();
        if (website && metadata_slot_key(key)) {
            if (!out->binding(TemplateSlotKind::Metadata, key, origin_of(at), &variables)) return true;
            at = end + 1;
            return true;
        }
        std::string rewritten_expression;
        const bool had_meta = rewrite_metadata(expression_view, at + 2, variables, rewritten_expression);
        if (!out->reason.empty()) { at = end + 1; return true; }
        const std::string_view effective_expression = had_meta
            ? std::string_view(rewritten_expression.data(), rewritten_expression.size()) : expression_view;
        bool host_effects = false;
        if (!expression_allowed(effective_expression, variables, &host_effects)) {
            refuse("template-value-unadmitted", at);
            return true;
        }
        out->host_expressions = out->host_expressions || host_effects;
        out->expressions = true;
        out->display.push_back({static_cast<std::uint32_t>(origin_of(at + 2)),
                                static_cast<std::uint32_t>(origin_of(end)),
                                static_cast<std::uint32_t>(origin_of(at))});
        out->expression(effective_expression, origin_of(at + 2));
        at = end + 1;
        return true;
    }

    bool insertion(std::size_t& at, std::set<std::string>& variables) {
        const bool content = starts(source, at, "@content");
        const bool input = starts(source, at, "@input(");
        const bool pathtofile = starts(source, at, "@pathtofile(");
        const bool pathto = starts(source, at, "@pathto(");
        const bool path_directive = starts(source, at, "@path(") || pathto || pathtofile;
        if (!content && !input && !path_directive) return false;
        std::size_t end = at + (content ? 8 : (input ? 6 : (pathtofile ? 11 : (pathto ? 7 : 5))));
        if (content && end < source.size() && source[end] >= 'a' && source[end] <= 'z') return false;
        if (pre || comment) { refuse("template-insertion-html-context", at); return true; }
        std::string name;
        if (end < source.size() && source[end] == '(') {
            const auto close = source.find(')', end + 1);
            if (close == std::string_view::npos) { refuse("template-insertion-parameters", at); return true; }
            auto arg = source.substr(end + 1, close - end - 1);
            while (!arg.empty() && std::isspace(static_cast<unsigned char>(arg.front()))) arg.remove_prefix(1);
            while (!arg.empty() && std::isspace(static_cast<unsigned char>(arg.back()))) arg.remove_suffix(1);
            if (content && !arg.empty()) { refuse("template-content-parameters", at); return true; }
            if (input || path_directive) {
                if (arg.size() < 2 || (arg.front() != '\'' && arg.front() != '"') || arg.back() != arg.front()) {
                    refuse("template-input-static-path", at);
                    return true;
                }
                arg.remove_prefix(1); arg.remove_suffix(1);
                if (arg.empty() || arg.find_first_of("\\\"'\n\r") != std::string_view::npos) {
                    refuse("template-input-static-path", at);
                    return true;
                }
                for (std::size_t k = 0; k < arg.size(); ++k) {
                    if (arg[k] != '$') continue;
                    if (arg.substr(k, 2) != "$[") { refuse("template-input-static-path", at); return true; }
                    const auto close_bracket = arg.find(']', k + 2);
                    if (close_bracket == std::string_view::npos) { refuse("template-input-static-path", at); return true; }
                    const auto key = arg.substr(k + 2, close_bracket - k - 2);
                    if (!metadata_slot_key(key) && key != "page.name" && key != "page.title" &&
                        key != "page.path" && key != "page.output_path") {
                        refuse("template-input-path-expression-unadmitted", at);
                        return true;
                    }
                    k = close_bracket;
                }
                name = std::string(arg);
            }
            end = close + 1;
            if (end < source.size() && source[end] == ';') ++end;
        } else if (input) { refuse("template-input-parameters", at); return true; }
        flush_text();
        const auto kind = content ? TemplateSlotKind::Content
                        : path_directive ? TemplateSlotKind::Path : TemplateSlotKind::Input;
        if (!out->binding(kind, std::move(name), origin_of(at), &variables)) return true;
        at = end;
        return true;
    }

    void lower_fragment(std::string_view fragment, const std::vector<std::uint32_t>& map,
                        std::set<std::string> variables) {
        Scanner nested;
        nested.source = fragment;
        nested.origins = &map;
        nested.out = out;
        nested.website = website;
        if (fragment.empty()) return;
        nested.run(variables);
    }

    bool parse_block(std::size_t after_header, std::size_t& block_open, std::size_t& block_close) {
        std::size_t p = after_header;
        while (p < source.size() && std::isspace(static_cast<unsigned char>(source[p]))) ++p;
        if (p >= source.size() || source[p] != '{') return false;
        const auto close = balanced_end(source, p, '{', '}');
        if (close == std::string_view::npos) return false;
        block_open = p;
        block_close = close;
        return true;
    }

    // Normalize one control block body with the legacy structural-line rules
    // and return the offset map back to this scanner's source coordinates.
    void normalized_body(std::size_t body_begin, std::size_t body_end, std::string& normalized,
                         std::vector<std::uint32_t>& map, bool& multiline) {
        const std::string raw(source.substr(body_begin, body_end - body_begin));
        auto body = nift::detail::normalize_control_block_body(raw, nift::detail::SourceView::identity({}, raw));
        multiline = body.multiline;
        normalized = std::move(body.text);
        map.resize(normalized.size());
        for (std::size_t i = 0; i < normalized.size(); ++i) {
            const auto range = body.view.original_range(static_cast<std::uint32_t>(i), 1);
            map[i] = static_cast<std::uint32_t>(origin_of(body_begin + range.first));
        }
    }

    bool control(std::size_t& at, std::set<std::string>& variables) {
        if (!website) return false;
        if (starts(source, at, "@if(")) {
            if (pre || comment) { refuse("template-insertion-html-context", at); return true; }
            flush_text();
            struct CondBranch {
                std::size_t keyword_at = 0, open_paren = 0, close_paren = 0;
                std::size_t block_open = 0, block_close = 0;
                std::size_t cond_origin = 0;
                std::string_view cond_view;
                std::string cond;
                bool is_else_if = false;
            };
            std::vector<CondBranch> branches;
            bool has_else = false;
            std::size_t else_look = 0, else_open = 0, else_close = 0, end_at = 0;
            std::size_t keyword_at = at, open_paren = at + 3;
            bool is_else_if = false;
            while (true) {
                if (open_paren >= source.size() || source[open_paren] != '(') {
                    refuse("template-condition-unadmitted", keyword_at);
                    return true;
                }
                const auto close_paren = balanced_end(source, open_paren, '(', ')');
                if (close_paren == std::string_view::npos) { refuse("template-condition-unadmitted", keyword_at); return true; }
                std::size_t block_open = 0, block_close = 0;
                if (!parse_block(close_paren + 1, block_open, block_close)) {
                    refuse("template-control-block-unadmitted", keyword_at);
                    return true;
                }
                CondBranch branch;
                branch.keyword_at = keyword_at;
                branch.open_paren = open_paren;
                branch.close_paren = close_paren;
                branch.block_open = block_open;
                branch.block_close = block_close;
                branch.cond_view = source.substr(open_paren + 1, close_paren - open_paren - 1);
                branch.is_else_if = is_else_if;
                branches.push_back(branch);
                std::size_t look = block_close + 1;
                while (look < source.size() && std::isspace(static_cast<unsigned char>(source[look]))) ++look;
                if (!starts(source, look, "else") ||
                    (look + 4 < source.size() &&
                     (std::isalnum(static_cast<unsigned char>(source[look + 4])) || source[look + 4] == '_'))) {
                    end_at = block_close + 1;
                    break;
                }
                std::size_t after_else = look + 4;
                while (after_else < source.size() && std::isspace(static_cast<unsigned char>(source[after_else]))) ++after_else;
                const bool next_if = starts(source, after_else, "if") &&
                    (after_else + 2 >= source.size() ||
                     !(std::isalnum(static_cast<unsigned char>(source[after_else + 2])) || source[after_else + 2] == '_'));
                if (next_if) {
                    std::size_t next_open = after_else + 2;
                    while (next_open < source.size() && std::isspace(static_cast<unsigned char>(source[next_open]))) ++next_open;
                    if (next_open >= source.size() || source[next_open] != '(') {
                        refuse("template-condition-unadmitted", after_else);
                        return true;
                    }
                    keyword_at = after_else;
                    open_paren = next_open;
                    is_else_if = true;
                    continue;
                }
                if (!parse_block(after_else, else_open, else_close)) {
                    refuse("template-control-block-unadmitted", after_else);
                    return true;
                }
                has_else = true;
                else_look = look;
                end_at = else_close + 1;
                break;
            }
            for (auto& branch : branches) {
                const auto first = branch.cond_view.find_first_not_of(" \t\r\n");
                std::string cond = trim_string(branch.cond_view);
                branch.cond_origin = branch.open_paren + 1 + (first == std::string_view::npos ? 0 : first);
                if (first != std::string_view::npos) {
                    std::string rewritten;
                    if (rewrite_metadata(cond, branch.cond_origin, variables, rewritten))
                        cond = std::move(rewritten);
                    if (!out->reason.empty()) { at = end_at; return true; }
                }
                bool host_effects = false;
                if (cond.empty() || !expression_allowed(cond, variables, &host_effects)) {
                    refuse("template-condition-unadmitted", branch.keyword_at);
                    return true;
                }
                out->host_expressions = out->host_expressions || host_effects;
                branch.cond = std::move(cond);
            }
            std::set<std::string> branch_vars = variables;
            for (const auto& branch : branches) {
                out->append(branch.is_else_if ? " else if (" : "if (", origin_of(branch.keyword_at));
                out->mapped(branch.cond, origin_of(branch.cond_origin));
                out->append(") {\n", origin_of(branch.close_paren));
                out->marker(TemplateMarkerKind::BlockBegin, origin_of(branch.keyword_at));
                std::string body_text; std::vector<std::uint32_t> body_map; bool multiline = false;
                normalized_body(branch.block_open + 1, branch.block_close, body_text, body_map, multiline);
                lower_fragment(body_text, body_map, branch_vars);
                out->marker(TemplateMarkerKind::BlockEnd, origin_of(branch.block_close));
                out->append("}", origin_of(branch.block_close));
            }
            if (has_else) {
                out->append(" else {\n", origin_of(else_look));
                out->marker(TemplateMarkerKind::BlockBegin, origin_of(else_look));
                std::string else_text; std::vector<std::uint32_t> else_map; bool else_multiline = false;
                normalized_body(else_open + 1, else_close, else_text, else_map, else_multiline);
                lower_fragment(else_text, else_map, branch_vars);
                out->marker(TemplateMarkerKind::BlockEnd, origin_of(else_close));
                out->append("}", origin_of(else_close));
            }
            at = end_at;
            return true;
        }
        if (starts(source, at, "@for(")) {
            if (pre || comment) { refuse("template-insertion-html-context", at); return true; }
            const auto open_paren = at + 4;
            const auto close_paren = balanced_end(source, open_paren, '(', ')');
            if (close_paren == std::string_view::npos) { refuse("template-for-header-unadmitted", at); return true; }
            const auto header = source.substr(open_paren + 1, close_paren - open_paren - 1);
            const auto colon = top_level_find(header, ":");
            if (colon == std::string_view::npos) { refuse("template-for-header-unadmitted", at); return true; }
            const std::string binding = trim_string(header.substr(0, colon));
            const auto collection_view = header.substr(colon + 1);
            const std::size_t c_first = collection_view.find_first_not_of(" \t\r\n");
            std::string collection = trim_string(collection_view);
            flush_text();
            if (c_first != std::string_view::npos) {
                std::string rewritten;
                if (rewrite_metadata(collection, open_paren + 1 + colon + 1 + c_first, variables, rewritten))
                    collection = std::move(rewritten);
                if (!out->reason.empty()) return true;
            }
            bool collection_host = false;
            if (!identifier_text(binding) || collection.empty() ||
                !expression_allowed(collection, variables, &collection_host)) {
                refuse("template-for-header-unadmitted", at);
                return true;
            }
            out->host_expressions = out->host_expressions || collection_host;
            std::size_t block_open = 0, block_close = 0;
            if (!parse_block(close_paren + 1, block_open, block_close)) {
                refuse("template-control-block-unadmitted", at);
                return true;
            }
            out->marker(TemplateMarkerKind::LoopInit, origin_of(at));
            out->append("for (", origin_of(at));
            const std::size_t b_first = header.find_first_not_of(" \t\r\n");
            const std::string loop_local = "__tl" + std::to_string(out->script.size());
            out->append(loop_local, origin_of(open_paren + 1 + b_first));
            out->append(" : ", origin_of(open_paren + 1 + colon));
            out->mapped(collection, origin_of(open_paren + 1 + colon + 1 + c_first));
            out->append(") {\n", origin_of(close_paren));
            std::string body_text; std::vector<std::uint32_t> body_map; bool multiline = false;
            normalized_body(block_open + 1, block_close, body_text, body_map, multiline);
            if (multiline) out->marker(TemplateMarkerKind::LoopIter, origin_of(at));
            out->marker(TemplateMarkerKind::BlockBegin, origin_of(block_open));
            // Export the loop binding through the shared template-variable
            // slots so partials/conditionals inside the body can read it.
            out->template_variables.insert(binding);
            out->declares_template_variables = true;
            out->mapped(binding, origin_of(open_paren + 1 + b_first));
            out->append(" = ", origin_of(open_paren + 1 + b_first));
            out->append(loop_local, origin_of(open_paren + 1 + b_first));
            out->append(";\n", origin_of(open_paren + 1 + b_first));
            std::set<std::string> body_vars = variables;
            body_vars.insert(binding);
            body_vars.insert("loop");
            lower_fragment(body_text, body_map, body_vars);
            out->marker(TemplateMarkerKind::BlockEnd, origin_of(block_close));
            out->append("}\n", origin_of(block_close));
            out->marker(TemplateMarkerKind::LoopDone, origin_of(at));
            at = block_close + 1;
            return true;
        }
        return false;
    }

    bool json_directive(std::size_t& at, std::set<std::string>& variables) {
        if (!starts(source, at, "@json(")) return false;
        flush_text();
        const auto open_paren = at + 5;
        const auto close_paren = balanced_end(source, open_paren, '(', ')');
        if (close_paren == std::string_view::npos) { refuse("template-json-directive-unadmitted", at); return true; }
        const auto inner = source.substr(open_paren + 1, close_paren - open_paren - 1);
        const auto comma = top_level_find(inner, ",");
        if (comma == std::string_view::npos || top_level_find(inner.substr(comma + 1), ",") != std::string_view::npos) {
            refuse("template-json-directive-unadmitted", at);
            return true;
        }
        const std::string name = trim_string(inner.substr(0, comma));
        std::string path = trim_string(inner.substr(comma + 1));
        if (!identifier_text(name) || variables.count(name) || name == "loop" || name == "page" ||
            path.size() < 2 || (path.front() != '\'' && path.front() != '"') || path.back() != path.front()) {
            refuse("template-json-directive-unadmitted", at);
            return true;
        }
        path = path.substr(1, path.size() - 2);
        if (path.empty() || path.find_first_of("\\\"\n\r") != std::string::npos) {
            refuse("template-json-directive-unadmitted", at);
            return true;
        }
        out->template_variables.insert(name);
        out->declares_template_variables = true;
        variables.insert(name);
        std::string statement = name + " := inject(\"" + path + "\");\n";
        out->mapped(statement, origin_of(at));
        at = close_paren + 1;
        if (at < source.size() && source[at] == ';') ++at;
        return true;
    }

    void run(std::set<std::string> variables) {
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
};

} // namespace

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
