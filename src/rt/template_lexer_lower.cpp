#include "rt/template_lexer_lower.h"

// rt-lint: cold-file template scanning, once per source content identity
#include "rt/template_expression.h"
#include <cctype>
#include <set>
#include <string>
#include <vector>
namespace nift::rt::template_detail {

    bool Scanner::rewrite_metadata(std::string_view expr, std::size_t expr_start,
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

    bool Scanner::special(std::size_t& at, std::set<std::string>& variables) {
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
            const bool reserved_name = name == "page" || name == "loop" || metadata_slot_key(name) ||
                name == "build-timezone" || name == "build-time" || name == "build-UTC-time" ||
                name == "build-date" || name == "build-UTC-date" || name == "build-YYYY" ||
                name == "build-YY" || name == "build-OS";
            if (!identifier_text(name) || rhs.empty() || reserved_name ||
                !expression_allowed(rhs, variables, &host_effects)) {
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
            local_variables.insert(name);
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

    bool Scanner::insertion(std::size_t& at, std::set<std::string>& variables) {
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
                    if (close_bracket == std::string_view::npos) {
                        refuse("template-input-static-path", at);
                        return true;
                    }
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
        if (!out->binding(kind, std::move(name), origin_of(at), &variables, deferred_context)) return true;
        at = end;
        return true;
    }

    void Scanner::lower_fragment(std::string_view fragment, const std::vector<std::uint32_t>& map,
                        std::set<std::string> variables, int loop_increment) {
        Scanner nested;
        nested.source = fragment;
        nested.origins = &map;
        nested.deferred_context = true;
        nested.loop_depth = loop_depth + loop_increment;
        nested.local_variables = local_variables;
        nested.out = out;
        nested.website = website;
        if (fragment.empty()) return;
        nested.run(variables);
    }
} // namespace nift::rt::template_detail
