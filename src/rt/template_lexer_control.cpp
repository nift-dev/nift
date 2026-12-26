#include "rt/template_lexer_control.h"

// rt-lint: cold-file template scanning, once per source content identity
#include "rt/template_expression.h"
#include "ParserHelpers.h"
#include "SourceView.h"
#include <cctype>
#include <set>
#include <string>
#include <vector>
namespace nift::rt::template_detail {

    bool Scanner::parse_block(std::size_t after_header, std::size_t& block_open, std::size_t& block_close) {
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
    void Scanner::normalized_body(std::size_t body_begin, std::size_t body_end, std::string& normalized,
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

static bool lower_if_chain(Scanner& s, std::size_t& at, std::set<std::string>& variables) {
    if (s.pre || s.comment) { s.refuse("template-insertion-html-context", at); return true; }
    s.flush_text();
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
        if (open_paren >= s.source.size() || s.source[open_paren] != '(') {
            s.refuse("template-condition-unadmitted", keyword_at);
            return true;
        }
        const auto close_paren = balanced_end(s.source, open_paren, '(', ')');
        if (close_paren == std::string_view::npos) {
            s.refuse("template-condition-unadmitted", keyword_at);
            return true;
        }
        std::size_t block_open = 0, block_close = 0;
        if (!s.parse_block(close_paren + 1, block_open, block_close)) {
            s.refuse("template-control-block-unadmitted", keyword_at);
            return true;
        }
        CondBranch branch;
        branch.keyword_at = keyword_at;
        branch.open_paren = open_paren;
        branch.close_paren = close_paren;
        branch.block_open = block_open;
        branch.block_close = block_close;
        branch.cond_view = s.source.substr(open_paren + 1, close_paren - open_paren - 1);
        branch.is_else_if = is_else_if;
        branches.push_back(branch);
        std::size_t look = block_close + 1;
        while (look < s.source.size() &&
               std::isspace(static_cast<unsigned char>(s.source[look]))) ++look;
        if (!starts(s.source, look, "else") ||
            (look + 4 < s.source.size() &&
             (std::isalnum(static_cast<unsigned char>(s.source[look + 4])) || s.source[look + 4] == '_'))) {
            end_at = block_close + 1;
            break;
        }
        std::size_t after_else = look + 4;
        while (after_else < s.source.size() &&
               std::isspace(static_cast<unsigned char>(s.source[after_else]))) ++after_else;
        const bool next_if = starts(s.source, after_else, "if") &&
            (after_else + 2 >= s.source.size() ||
             !(std::isalnum(static_cast<unsigned char>(s.source[after_else + 2])) ||
               s.source[after_else + 2] == '_'));
        if (next_if) {
            std::size_t next_open = after_else + 2;
            while (next_open < s.source.size() &&
                   std::isspace(static_cast<unsigned char>(s.source[next_open]))) ++next_open;
            if (next_open >= s.source.size() || s.source[next_open] != '(') {
                s.refuse("template-condition-unadmitted", after_else);
                return true;
            }
            keyword_at = after_else;
            open_paren = next_open;
            is_else_if = true;
            continue;
        }
        if (!s.parse_block(after_else, else_open, else_close)) {
            s.refuse("template-control-block-unadmitted", after_else);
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
            if (s.rewrite_metadata(cond, branch.cond_origin, variables, rewritten))
                cond = std::move(rewritten);
            if (!s.out->reason.empty()) { at = end_at; return true; }
        }
        bool host_effects = false;
        if (cond.empty() || !expression_allowed(cond, variables, &host_effects)) {
            s.refuse("template-condition-unadmitted", branch.keyword_at);
            return true;
        }
        s.out->host_expressions = s.out->host_expressions || host_effects;
        branch.cond = std::move(cond);
    }
    std::set<std::string> branch_vars = variables;
    for (const auto& branch : branches) {
        s.out->append(branch.is_else_if ? " else if (" : "if (", s.origin_of(branch.keyword_at));
        s.out->mapped(branch.cond, s.origin_of(branch.cond_origin));
        s.out->append(") {\n", s.origin_of(branch.close_paren));
        s.out->marker(TemplateMarkerKind::BlockBegin, s.origin_of(branch.keyword_at));
        std::string body_text; std::vector<std::uint32_t> body_map; bool multiline = false;
        s.normalized_body(branch.block_open + 1, branch.block_close, body_text, body_map, multiline);
        s.lower_fragment(body_text, body_map, branch_vars);
        s.out->marker(TemplateMarkerKind::BlockEnd, s.origin_of(branch.block_close));
        s.out->append("}", s.origin_of(branch.block_close));
    }
    if (has_else) {
        s.out->append(" else {\n", s.origin_of(else_look));
        s.out->marker(TemplateMarkerKind::BlockBegin, s.origin_of(else_look));
        std::string else_text; std::vector<std::uint32_t> else_map; bool else_multiline = false;
        s.normalized_body(else_open + 1, else_close, else_text, else_map, else_multiline);
        s.lower_fragment(else_text, else_map, branch_vars);
        s.out->marker(TemplateMarkerKind::BlockEnd, s.origin_of(else_close));
        s.out->append("}", s.origin_of(else_close));
    }
    at = end_at;
    return true;
}

static bool lower_for_control(Scanner& s, std::size_t& at, std::set<std::string>& variables) {
    if (s.pre || s.comment) { s.refuse("template-insertion-html-context", at); return true; }
    const auto open_paren = at + 4;
    const auto close_paren = balanced_end(s.source, open_paren, '(', ')');
    if (close_paren == std::string_view::npos) { s.refuse("template-for-header-unadmitted", at); return true; }
    const auto header = s.source.substr(open_paren + 1, close_paren - open_paren - 1);
    const auto colon = top_level_find(header, ":");
    if (colon == std::string_view::npos) { s.refuse("template-for-header-unadmitted", at); return true; }
    const std::string binding = trim_string(header.substr(0, colon));
    const auto collection_view = header.substr(colon + 1);
    const std::size_t c_first = collection_view.find_first_not_of(" \t\r\n");
    std::string collection = trim_string(collection_view);
    s.flush_text();
    if (c_first != std::string_view::npos) {
        std::string rewritten;
        if (s.rewrite_metadata(collection, open_paren + 1 + colon + 1 + c_first, variables, rewritten))
            collection = std::move(rewritten);
        if (!s.out->reason.empty()) return true;
    }
    bool collection_host = false;
    if (!identifier_text(binding) || collection.empty() || binding == "loop" ||
        s.local_variables.count(binding) || binding == "page" || metadata_slot_key(binding) ||
        !expression_allowed(collection, variables, &collection_host)) {
        s.refuse("template-for-header-unadmitted", at);
        return true;
    }
    s.out->host_expressions = s.out->host_expressions || collection_host;
    std::size_t block_open = 0, block_close = 0;
    if (!s.parse_block(close_paren + 1, block_open, block_close)) {
        s.refuse("template-control-block-unadmitted", at);
        return true;
    }
    unsigned long long source_hash = 1469598103934665603ull;
    for (const unsigned char c : s.source) { source_hash ^= c; source_hash *= 1099511628211ull; }
    const std::string loop_save = "__nift_loop_save_" + std::to_string(source_hash) + "_" +
                                  std::to_string(s.loop_depth);
    const bool has_outer_loop = s.loop_depth > 0 || variables.count("loop");
    if (has_outer_loop) {
        s.out->template_variables.insert(loop_save);
        s.out->mapped(loop_save, s.origin_of(at));
        s.out->append(" = loop;\n", s.origin_of(at));
    }
    s.out->marker(TemplateMarkerKind::LoopInit, s.origin_of(at));
    s.out->append("for (", s.origin_of(at));
    const std::size_t b_first = header.find_first_not_of(" \t\r\n");
    const std::string loop_local = "__tl" + std::to_string(s.out->script.size());
    s.out->append(loop_local, s.origin_of(open_paren + 1 + b_first));
    s.out->append(" : ", s.origin_of(open_paren + 1 + colon));
    s.out->mapped(collection, s.origin_of(open_paren + 1 + colon + 1 + c_first));
    s.out->append(") {\n", s.origin_of(close_paren));
    std::string body_text; std::vector<std::uint32_t> body_map; bool multiline = false;
    s.normalized_body(block_open + 1, block_close, body_text, body_map, multiline);
    if (multiline) s.out->marker(TemplateMarkerKind::LoopIter, s.origin_of(at));
    s.out->marker(TemplateMarkerKind::BlockBegin, s.origin_of(block_open));
    // Export the loop binding through the shared template-variable
    // slots so partials/conditionals inside the body can read it.
    s.out->template_variables.insert(binding);
    s.out->declares_template_variables = true;
    s.out->mapped(binding, s.origin_of(open_paren + 1 + b_first));
    s.out->append(" = ", s.origin_of(open_paren + 1 + b_first));
    s.out->append(loop_local, s.origin_of(open_paren + 1 + b_first));
    s.out->append(";\n", s.origin_of(open_paren + 1 + b_first));
    s.out->template_variables.insert("loop");
    s.out->template_variables.insert("__nift_loop_export");
    s.out->mapped("__nift_loop_export", s.origin_of(open_paren + 1 + b_first));
    s.out->append(" = loop;\n", s.origin_of(open_paren + 1 + b_first));
    std::set<std::string> body_vars = variables;
    body_vars.insert(binding);
    body_vars.insert("loop");
    const auto saved_locals = s.local_variables;
    s.local_variables.insert(binding);
    s.local_variables.insert("loop");
    s.lower_fragment(body_text, body_map, body_vars, 1);
    s.local_variables = saved_locals;
    s.out->marker(TemplateMarkerKind::BlockEnd, s.origin_of(block_close));
    s.out->append("}\n", s.origin_of(block_close));
    if (has_outer_loop) {
        s.out->mapped("__nift_loop_export", s.origin_of(block_close));
        s.out->append(" = ", s.origin_of(block_close));
        s.out->append(loop_save, s.origin_of(block_close));
        s.out->append(";\n", s.origin_of(block_close));
    }
    s.out->marker(TemplateMarkerKind::LoopDone, s.origin_of(at));
    at = block_close + 1;
    return true;
}

bool Scanner::control(std::size_t& at, std::set<std::string>& variables) {
    if (!website) return false;
    if (starts(source, at, "@if(")) return lower_if_chain(*this, at, variables);
    if (starts(source, at, "@for(")) return lower_for_control(*this, at, variables);
    return false;
}

    bool Scanner::json_directive(std::size_t& at, std::set<std::string>& variables) {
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
        local_variables.insert(name);
        std::string statement = name + " := inject(\"" + path + "\");\n";
        out->mapped(statement, origin_of(at));
        at = close_paren + 1;
        if (at < source.size() && source[at] == ';') ++at;
        return true;
    }
} // namespace nift::rt::template_detail
